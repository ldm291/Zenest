/* SPDX-License-Identifier: GPL-3.0-only
 * Guarded benchmark. Same worker, UI, scale and synchronous blit as play.
 * No filesystem writes. The embedded checkpoint is private to this bench. */
#include "../components/h717_cpu_c/h717_cpu.h"
extern const uint8_t thumb_begin[] asm("_binary_thumb_scene_start");
extern const uint8_t thumb_end[] asm("_binary_thumb_scene_end");
extern void h717_bench_variant(unsigned id);
#ifdef REGION_TRIAL
#include "region_pix.inc"
static const struct { uint32_t cycle, kind, value; } region_events[] = {
#include "region_events.inc"
};
#endif
static unsigned thumb_id, thumb_round;
static bool thumb_ok, thumb_control;
#if H717_V2_INNER
static bool play_slices;
#endif

#ifdef H717_JQ_TRIAL
extern void h717_jq_select(unsigned);
extern void h717_jq_counts(unsigned *);
static unsigned jq_reads,jq_bytes,jq_read_us,jq_variant;
static bool jq_read(void *f,uint32_t offset,uint8_t *out,size_t len)
{
    int64_t t=esp_timer_get_time();
    bool ok=paradise_read(f,offset,out,len);
    jq_read_us+=(uint32_t)(esp_timer_get_time()-t);
    jq_reads++; jq_bytes+=len;
    return ok;
}
static void jq_point(H717Machine *m,unsigned *v)
{
    uint32_t counts[7];
    h717_lab_metrics(m,counts);
    h717_jq_counts(v);
    v[4]=jq_reads; v[5]=jq_bytes; v[6]=jq_read_us;
    v[7]=counts[1]; v[8]=counts[3]; v[9]=counts[0];
}
static void jq_log(const char *part,unsigned *v)
{
    printf("JQIO part=%s fill=%u chain=%u setup=%u crc_cc=%u reads=%u bytes=%u sd_us=%u misses=%u decode_cc=%u lookups=%u\n",
        part,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9]);
}
#endif
static void thumb_trial(ParaSimpleRun *run)
{
    const bool scene = !run->baseline;
    const int64_t opened = esp_timer_get_time();
    FILE *rom = fopen(run->path, "rb");
    struct stat st;
    ParadiseAdapter core = {0};
    H717Stats stats = {0}, initial;
    uint64_t clocks = 0, core_us = 0, cycles_at_key = 0;
    int64_t key = 0, first = 0, after_key = 0;
    uint32_t frames = 0, changed = 0;
    uint64_t hash = 0;
    uint8_t uart[256];
    thumb_ok = false;
#ifdef H717_JQ_TRIAL
    unsigned loaded[10],played[10];
    jq_reads=jq_bytes=jq_read_us=0;
    H717Read read_cb=jq_read;
#else
    H717Read read_cb=paradise_read;
#endif
    if (!rom || fstat(fileno(rom), &st) || st.st_size <= 0 ||
        !paradise_adapter_create(&core, read_cb, rom, st.st_size)) goto done;
    H717Machine *m = core.machine;
#if H717_NR_PLAYER
    /* The full app doesn't link the TE scanner. Keep its real polling loop. */
    if (scene && !h717_checkpoint_restore(m,thumb_begin,thumb_end-thumb_begin)) goto done;
#else
    if (scene && (!h717_checkpoint_restore(m, thumb_begin, thumb_end-thumb_begin) ||
                  h717_glacier_te_setup(m, true, false) != 1)) goto done;
#endif
#ifdef H717_JQ_TRIAL
    jq_point(m,loaded);
#endif
    h717_stats(m, &initial);
#ifdef REGION_TRIAL
    if (scene && initial.cycles != region_events[0].cycle) goto done;
#ifdef SPEED_TRIAL
    extern void h717_speed_select(unsigned);
    h717_cfg_reset(true);
#ifdef H717_NEXT_TRIAL
    extern void h717_next_select(unsigned);
    h717_speed_select(4); /* EU */
#ifdef H717_BLOCK_TRIAL
    extern void h717_block_select(unsigned);
#ifdef H717_V2_TRIAL
    h717_next_select(4);
    h717_block_select(2);
    extern void h717_bench_cost_enable(bool);
    h717_bench_cost_enable(false);
#else
    h717_next_select(thumb_id==4 ? 0 : 4); /* E=EU, A=EQ */
    h717_block_select(thumb_id & 3);
    extern void h717_bench_cost_enable(bool);
    h717_bench_cost_enable(thumb_round==4);
#endif
#else
    h717_next_select(thumb_id);
#endif
#else
    h717_speed_select(thumb_id);
#endif
#else
    h717_cfg_reset(thumb_id>=4);
#endif
#else
    if (scene && initial.cycles != 1024002702ULL) goto done;
#endif
    stats = initial;
    frames = stats.frames;
    hash = h717_c_machine_frame_hash(m);
    accessory_profile_begin("Thumb");
    int64_t start = esp_timer_get_time(), last_yield = start;
    /* First press and release of scene-long, bounded at the next press. */
#ifndef REGION_TRIAL
    const unsigned events[] = {2000000,2600000,10000000};
#endif
    unsigned index = 0;
    h717_buttons(m,0);
    while (esp_timer_get_time()-start < 150000000) {
        unsigned budget = 4096;
        if (scene) {
#ifdef REGION_TRIAL
            if(index>=sizeof region_events/sizeof region_events[0]) goto done;
            uint64_t target=region_events[index].cycle;
            if(stats.cycles>=target){
                if(region_events[index].kind==2) break;
                if(!index) { key=esp_timer_get_time(); cycles_at_key=stats.cycles; }
                if(region_events[index].kind==1) h717_clock(m,region_events[index].value);
                else h717_buttons(m,thumb_control?0:region_events[index].value);
                ++index;
                continue;
            }
#else
            uint64_t target = initial.cycles + events[index];
            if (stats.cycles >= target) {
                if (index == 2) break;
                if (!index) { key = esp_timer_get_time(); cycles_at_key = stats.cycles; }
                h717_buttons(m, !index && !thumb_control ? 2 : 0);
                ++index;
                continue;
            }
#endif
#if H717_V2_INNER
            /* Separate protocol. Deliver queued events at the next normal
             * slice boundary, never at an earlier guest cycle. */
            if (!play_slices)
#endif
            {
                h717_c_machine_set_te_deadline(m,target-64);
                if (target-stats.cycles <= 32768) budget = 1;
            }
        } else {
            h717_buttons(m, stats.cycles>=2000000 && stats.cycles<2600000 ? 2 : 0);
        }
        int64_t t = esp_timer_get_time();
        uint32_t cc = esp_cpu_get_cycle_count();
        int result = h717_step(m,budget);
        clocks += (uint32_t)(esp_cpu_get_cycle_count()-cc);
        core_us += esp_timer_get_time()-t;
        if (result) goto done;
        h717_stats(m,&stats);
        h717_uart_tx(m,uart,sizeof uart);
        if (stats.frames != frames) {
            uint64_t now_hash = h717_c_machine_frame_hash(m);
            if (now_hash != hash) {
                ++changed;
                if (!para_submit(run,&core,!run->submitted,!run->submitted) || !para_drain(run)) goto done;
                int64_t shown = esp_timer_get_time();
                /* Never label a uniform LCD clear or a handful of pixels
                 * as startup artwork. This reads the drained UI buffer. */
                unsigned contrast = 0;
                for (unsigned i=1;i<16384;i++)
                    contrast += run->previous[i]!=run->previous[0];
                if (!first && (scene || contrast >= 128)) first = shown-opened;
                if (!scene) printf("THBOOT %c lcd=%u non_background=%u elapsed=%lld\n",
                                   'A'+thumb_id,(unsigned)stats.frames,contrast,shown-opened);
                if (key && !after_key) after_key = shown-key;
                printf("THFRAME %c f=%u cycles=%llu hash=%016llx key_delta=%llu\n",
                       'A'+thumb_id,(unsigned)stats.frames,stats.cycles,now_hash,
                       key ? stats.cycles-cycles_at_key : 0);
            }
            frames=stats.frames;
            hash=now_hash;
            if (!scene && first) break;
        }
        if (esp_timer_get_time()-last_yield >= 10000) {
            vTaskDelay(1);
            last_yield=esp_timer_get_time();
        }
    }
    int64_t elapsed=esp_timer_get_time()-start;
#ifdef H717_JQ_TRIAL
    jq_point(m,played);
    for(unsigned z=0;z<10;z++) played[z]-=loaded[z];
    jq_log("load",loaded); jq_log("guest",played);
#endif
#ifdef REGION_TRIAL
    thumb_ok = scene ? stats.cycles>=region_events[sizeof region_events/sizeof region_events[0]-1].cycle : first!=0;
#ifdef SPEED_TRIAL
    extern void h717_speed_read(uint64_t *);
#ifdef H717_NEXT_TRIAL
    extern void h717_next_read(uint64_t *);
#ifdef H717_BLOCK_TRIAL
    extern void h717_block_read(uint64_t *);
    extern uint32_t h717_bench_loop_take(size_t);
#ifdef H717_V2_TRIAL
#if H717_V2_INNER
    extern unsigned h717_inner_ins;
    printf("PAIR inner_ins=%u slices=%d\n",h717_inner_ins,play_slices);
    h717_inner_ins=0;
#endif
    extern unsigned h717_v2_pixels;
    printf("V2 pixels=%u internal_stack=%d free8=%u largest8=%u\n",
        h717_v2_pixels,esp_ptr_internal(&clocks),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    h717_v2_pixels=0;
#endif
    uint64_t v2[10];h717_block_read(v2);
    printf("LINK links=%llu unpack=%llu unpack_ins=%llu unpack_cc=%llu pram=%llu pram_cc=%llu xip=%llu xip_cc=%llu other=%llu other_cc=%llu\n",
        v2[0],v2[1],v2[2],v2[3],v2[4],v2[5],v2[6],v2[7],v2[8],v2[9]);
    if (thumb_round==4) {
        for(unsigned i=0;i<10;i++)printf("SECTION scene=%d id=%u total=%u\n",scene,i,h717_bench_loop_take(i));
    }
#endif
    uint64_t nx[8]; h717_next_read(nx);
    printf("NEXT gpio=%llu gpio_ins=%llu gpio_cc=%llu rgb=%llu rgb_ins=%llu rgb_cc=%llu direct=%llu\n",
           nx[0],nx[1],nx[2],nx[3],nx[4],nx[5],nx[6]);
#endif
    uint64_t v[13]; h717_speed_read(v);
#ifdef ADDRESS_TRIAL
    printf("ADRCOST address=%llu address_ins=%llu address_cc=%llu\n",v[10],v[11],v[12]);
#endif
    printf("SPCOST mmio=%llu mmio_cc=%llu dispatch=%llu dispatch_cc=%llu boot=%llu boot_ins=%llu boot_cc=%llu color=%llu color_ins=%llu color_cc=%llu\n",
           v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9]);
#endif
    uint64_t metrics[7]; h717_cfg_read(metrics);
    printf("CFGCOST tries=%llu ins=%llu hit_cc=%llu miss_cc=%llu miss=%llu slow=%llu slow_cc=%llu min_heap=%u\n",
       metrics[0],metrics[1],metrics[2],metrics[3],metrics[4],metrics[5],metrics[6],
       (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
#else
    thumb_ok = scene ? stats.cycles >= initial.cycles+10000000 : first!=0;
#endif
    printf("THRESULT mode=%c round=%u scene=%d ctrl=%d ok=%d core=%d load=%lld wall=%lld cpu=%llu cc=%llu ins=%llu guest=%llu first=%lld key=%lld lcd=%u changed=%u draw=%lld scale=%llu qspi=%llu strips=%u pc=%08x hash=%016llx stack=%u heap=%u dma=%u psram=%u\n",
        'A'+thumb_id,thumb_round,scene,thumb_control,thumb_ok,xPortGetCoreID(),start-opened,
        elapsed,core_us,clocks,stats.instructions-initial.instructions,stats.cycles-initial.cycles,
        first,after_key,(unsigned)(stats.frames-initial.frames),changed,run->draw_us,
        s_acc_prof.scale_us,s_acc_prof.qspi_us,run->strips,(unsigned)stats.pc,hash,
        (unsigned)uxTaskGetStackHighWaterMark(NULL),(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
done:
    if(!thumb_ok) printf("THFAIL mode=%c cycle=%llu pc=%08x\n",'A'+thumb_id,stats.cycles,(unsigned)stats.pc);
    if(s_acc_prof.previous){ free(s_acc_prof.previous); s_acc_prof.previous=NULL; }
    paradise_adapter_destroy(&core);
    if(rom) fclose(rom);
}

static void gameplay_bench_run(void)
{
    esp_pm_lock_handle_t lock=NULL;
    esp_pm_config_t pm={.max_freq_mhz=240,.min_freq_mhz=240,.light_sleep_enable=false};
    if (esp_pm_configure(&pm)!=ESP_OK || esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX,0,"thumb",&lock)!=ESP_OK ||
        esp_pm_lock_acquire(lock)!=ESP_OK) { puts("THFAIL PM"); return; }
    static char paths[24][192];
    int n=paradise_find(paths,NULL), selected=-1;
    for(int i=0;i<n;i++) if(strcasestr(paths[i],"glacier")) selected=i;
    if(selected<0 || esp_lv_adapter_set_dummy_draw(s_disp,true)!=ESP_OK) {puts("THFAIL SD/UI");goto end;}
    colour_workspace_release();
    s_emu_running=true;
    size_tables();
    bsp_display_brightness_set(s_brightness);
    printf("THSTART ui=%d area=%d path=%s\n",xPortGetCoreID(),s_area,paths[selected]);
#ifdef REGION_TRIAL
#ifdef H717_NEXT_TRIAL
#ifdef H717_BLOCK_TRIAL
#ifdef H717_V2_TRIAL
#if H717_V2_INNER
#ifdef H717_JQ_TRIAL
    int neon=-1;
    for (int i=0;i<n;i++) if (strcasestr(paths[i],"neon")) neon=i;
    /* Use the J executor for every comparison. A, C and D are independent.
     * E is measured for interactions only. Never restore Glacier on Neon. */
    play_slices=true;
#if H717_NR_PROFILE
    extern bool nr_begin(void);
    extern void nr_finish(void);
    if(neon<0) { puts("THFAIL missing Neon"); goto end; }
    for(unsigned phase=0;phase<3;phase++) {
        int game=phase==2 ? neon : selected;
        thumb_id=9; thumb_round=1; thumb_control=false;
        h717_bench_variant(thumb_id);
        h717_jq_select(5);
        if(!nr_begin()) { puts("THFAIL profile alloc"); goto end; }
        printf("JQRUN phase=%u v=A round=1 path=%s\n",phase,paths[game]);
        bool ok=para_launch(paths[game],true,phase!=0);
        nr_finish();
        if (!ok || !thumb_ok) goto end;
    }
#elif H717_NR
    if(!H717_NR_PLAYER && neon<0) { puts("THFAIL missing Neon"); goto end; }
    for(unsigned phase=0;phase<(H717_NR_PLAYER?1:3);phase++) {
        int game=phase==2 ? neon : selected;
        for(unsigned round=phase?1:0;round<=3;round++) for(unsigned j=0;j<2;j++) {
            bool candidate=(j==1)^(round==2);
            thumb_id=9; thumb_round=round; thumb_control=!round;
            jq_variant=candidate?13:5;
            h717_bench_variant(thumb_id);
            h717_jq_select(jq_variant);
            printf("JQRUN phase=%u v=%c round=%u path=%s\n",phase,candidate?'B':'A',round,paths[game]);
            if (!para_launch(paths[game],true,phase!=0) || !thumb_ok) goto end;
        }
    }
#elif H717_JQ_NEON
    if(neon<0) { puts("THFAIL missing Neon"); goto end; }
    for(unsigned j=0;j<6;j++) {
        thumb_id=9; thumb_round=1+j/2; thumb_control=false;
        jq_variant=((j&1)^(thumb_round==2))?5:1;
        h717_bench_variant(thumb_id);
        h717_jq_select(jq_variant);
        printf("JQRUN phase=3 v=%c round=%u path=%s\n",
               jq_variant==1?'C':'N',thumb_round,paths[neon]);
        if (!para_launch(paths[neon],true,true) || !thumb_ok) goto end;
    }
#else
    for(unsigned phase=0;phase<3;phase++) {
        bool cold=phase!=0;
        int game=phase==2 ? neon : selected;
        if(game<0){ puts("JQ_NO_NEON"); continue; }
        for(unsigned round=cold?1:0;round<=3;round++) {
            unsigned variants=cold ? 3 : 4;
            for(unsigned index=0;index<variants;index++) {
                jq_variant=round==2 ? variants-1-index : index;
                thumb_id=9; thumb_round=round; thumb_control=!round;
                h717_bench_variant(thumb_id);
                h717_jq_select(jq_variant);
                printf("JQRUN phase=%u v=%c round=%u path=%s\n",phase,"ACDE"[jq_variant],round,paths[game]);
                if (!para_launch(paths[game],true,cold) || !thumb_ok) goto end;
            }
        }
    }
#endif
#else
    /* Same original A and two new candidates in one diagnostic build. */
    static const unsigned char order[]={0,8,9,0,8,9,9,8,0,0,8,9, 0,9,0,9,9,0,0,9};
    for(unsigned j=0;j<sizeof order;j++){
        play_slices=j>=12;
        thumb_control=play_slices ? j<14 : j<3;
        thumb_round=play_slices ? (j-12)/2 : j/3;
        thumb_id=order[j];
        h717_bench_variant(thumb_id);
        printf("THRUN %u variant=%c cold=0\n",j,'A'+thumb_id);
        if (!para_launch(paths[selected],true,false) || !thumb_ok) break;
    }
#endif
#else
    /* G: retain internal PRAM after restore. H: internal worker stack.
     * No checkpoint on boot, no 64a4 hits there in the CX trace. */
    static const uint8_t ids[]={0,1,2,3,7,5, 0,1,2,3,4,6,7,5};
    for (unsigned j=0;j<2+3*sizeof ids;j++) {
        thumb_control=j<2;
        unsigned idx=thumb_control ? 0 : j-2, k=idx%sizeof ids;
        bool cold=!thumb_control && k<6;
        thumb_round=thumb_control ? 0 : idx/sizeof ids+1;
        thumb_id=thumb_control ? 5*j : ids[thumb_round==2 ? (cold?5:19)-k : k];
        h717_bench_variant(thumb_id);
        printf("THRUN %u variant=%c cold=%d\n",j,'A'+thumb_id,cold);
        if(!para_launch(paths[selected],true,cold) || !thumb_ok) break;
    }
#endif
#elif defined(H717_LINK_PAIRS)
    /* With zero unpack attempts through first LCD content, compare
     * A/B cold and C/D on B-key. Extra D control, no button. */
    for (unsigned j=0;j<13;j++) {
        unsigned idx = j ? j-1 : 0;
        thumb_control = !j;
        thumb_round = j ? 1+idx/4 : 0;
        bool cold = j && (idx%4 < 2);
        thumb_id = !j ? 3 : (idx%4) ^ (thumb_round == 2);
        h717_bench_variant(3);
        printf("THRUN %u variant=%c cold=%d\n",j,'A'+thumb_id,cold);
        if (!para_launch(paths[selected],true,cold) || !thumb_ok) break;
    }
#else
    /* A: EQ, B: re-entry, C: unpack, D: both, E: EU.
     * Round four measures only the baseline instrumentation overhead. */
    for (unsigned j=0;j<34;j++) {
        thumb_control=j<2;
        unsigned idx=thumb_control ? 0 : j-2;
        bool cold=j>=32 ? j==32 : !thumb_control && idx%10<5;
        thumb_round=thumb_control ? 0 : idx/10+1;
        thumb_id=j>=32 ? 0 : thumb_control ? 3*j : thumb_round==2 ? 4-idx%5 : idx%5;
        h717_bench_variant(3);
        printf("THRUN %u variant=%c cold=%d\n",j,'A'+thumb_id,cold);
        if(!para_launch(paths[selected],true,cold) || !thumb_ok) break;
    }
#endif
#else
    /* Paired controls and three replications per workload. */
    for (unsigned j=0;j<32;j++) {
        thumb_control=j<2;
        unsigned idx=thumb_control ? 0 : j-2;
        bool cold=!thumb_control && idx%10<5;
        thumb_round=thumb_control ? 0 : idx/10+1;
        thumb_id=thumb_control ? 4*j : thumb_round==2 ? 4-idx%5 : idx%5;
        h717_bench_variant(3);
        printf("THRUN %u variant=%c cold=%d\n",j,'A'+thumb_id,cold);
        if(!para_launch(paths[selected],true,cold) || !thumb_ok) break;
    }
#endif
#elif defined(ADDRESS_TRIAL)
    /* Three A/E pairs plus a separate C/A pair for boot corroboration. */
    static const uint8_t order[] = {0,4,4,0,0,4,2,0};
    for(unsigned j=0;j<sizeof order;j++) {
        thumb_round=j/2+1;
        thumb_control=false;
        thumb_id=order[j];
        h717_bench_variant(3);
        printf("THRUN %u variant=%c cold=1\n",j,'A'+thumb_id);
        if(!para_launch(paths[selected],true,true) || !thumb_ok) break;
    }
#elif defined(SPEED_TRIAL)
    /* One no-key control and three counterbalanced rounds per workload. */
    for(unsigned j=0;j<25;j++){
        thumb_control=j==0;
        bool cold=j>0 && (j-1)%8<4;
        thumb_round=j?(j-1)/8+1:0;
        unsigned pos=j?(j-1)%4:0;
        thumb_id=thumb_round==2?3-pos:pos;
        h717_bench_variant(3);
        printf("THRUN %u variant=%c cold=%d\n",j,'A'+thumb_id,cold);
        if(!para_launch(paths[selected],true,cold) || !thumb_ok) break;
    }
#elif defined(REGION_EXTENDED)
    /* D/F on the same checkpoint. Controls and boot belong to the D/E run. */
    for(unsigned j=0;j<6;j++) {
        thumb_round=j/2+1;
        thumb_control=false;
        thumb_id=((j&1)^(thumb_round==2))?5:3;
        h717_bench_variant(3);
        printf("THRUN %u variant=%c cold=0\n",j,'A'+thumb_id);
        if(!para_launch(paths[selected],true,false) || !thumb_ok) break;
    }
#else
    const char *pix[2];
    int np=pix_find(pix);
    printf("PXSTART found=%d\n",np);
    for (int game=0;game<np;game++)
        for(unsigned j=0;j<6;j++) region_pix(pix[game],(j&1)^((j/2)&1),j/2+1);
    for(unsigned trial=0;trial<10;trial++){
        bool cold=trial>=8;
        thumb_control=trial<2;
        thumb_round=thumb_control||cold?0:trial/2;
        thumb_id=3+((trial&1)^(thumb_round==2));
        h717_bench_variant(3);
        printf("THRUN %u variant=%c cold=%d\n",trial,'A'+thumb_id,cold);
        if(!para_launch(paths[selected],true,cold) || !thumb_ok) break;
    }
#endif
#else
    /* No-key control, then reverse the order for the middle replicate. */
#ifdef H717_THUMB_BOOT_ONLY
    const unsigned begin=13;
#else
    const unsigned begin=0;
#endif
    for(unsigned trial=begin;trial<17;trial++){
        bool cold = trial>=13;
        thumb_control = !trial;
        thumb_round = !trial || cold ? 0 : (trial-1)/4+1;
        unsigned pos = trial ? (trial-1)%4 : 0;
        thumb_id = thumb_round==2 ? 3-pos : pos;
        h717_bench_variant(thumb_id);
        printf("THRUN %u variant=%c cold=%d\n",trial,'A'+thumb_id,cold);
        if(!para_launch(paths[selected],true,cold) || !thumb_ok) break;
    }
#endif
    h717_bench_variant(0);
    s_emu_running=false;
    esp_lv_adapter_set_dummy_draw(s_disp,false);
end:
    esp_pm_lock_release(lock);
    esp_pm_lock_delete(lock);
    puts("THDONE");
}
