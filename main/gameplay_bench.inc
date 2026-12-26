/* Fixed, bounded workloads. Read existing saves into RAM, never commit them. */
#ifdef TAMANEST_GAMEPLAY_BENCH
#include "../components/pix_core/port/pix_machine.h"
#include "../components/smart_core/port/smart_if.h"
static __attribute__((unused)) void gameplay_bench_accessory(const char *path,bool smart)
{
    int64_t opened=esp_timer_get_time();
    uint16_t *frame=heap_caps_calloc(16384,2,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    bool ok=frame && (smart?smart_session_open(path):pix_session_open(path,12345));
    if(ok)ok=accessory_restore_session(path,smart);
    uint64_t load_us=esp_timer_get_time()-opened;
    if(!ok){if(smart)smart_session_close();else pix_session_close();free(frame);printf("PLAYBENCH OPEN_FAIL smart=%d path=%s\n",smart,path);return;}
    if(smart)smart_session_clock_sync(false);
    uint64_t first_cycles=smart?sm_cycles():pix_stat(PIX_STAT_CYCLES);
    int64_t guest0=smart?0:pix_clock();
    accessory_profile_begin(smart?"Smart":"Pix");
    accessory_audio_reset(true);bool clear=true;
    uint32_t n=0,limit=smart?60:90;int64_t start=esp_timer_get_time();
    for(;n<limit && esp_timer_get_time()-start<9000000;n++){
        unsigned buttons=n%40>=10&&n%40<13?(smart?16:2):0;
        ACC_TIME_START(cstart);
        int rc=smart?smart_session_frame(buttons,frame):pix_session_frame(buttons,frame);
        ACC_TIME_ADD(core_us,cstart);ACC_COUNT(calls);
        if(rc){ok=false;break;}
        accessory_profile_frame(frame);
        ACC_TIME_START(astart);int16_t pcm[256];int k;
        while((k=smart?smart_session_audio(pcm,256):pix_session_audio(pcm,256))>0)accessory_audio_push(pcm,k);
        ACC_TIME_ADD(audio_us,astart);
        bool present=true;
#ifdef TAMANEST_PIX_SKIP_UNCHANGED
        present=smart||clear||pix_session_picture_changed();
#endif
        if(present&&!accessory_draw_frame(frame,clear)){ok=false;break;}
        clear=false;accessory_border_tick();vTaskDelay(1);
    }
    uint64_t wall=esp_timer_get_time()-start,cycles=(smart?sm_cycles():pix_stat(PIX_STAT_CYCLES))-first_cycles;
    double guest_s=smart?(double)cycles/48e6:(double)(pix_clock()-guest0)/PIX_TICKS_PER_SECOND;
    uint64_t perf[5];if(smart)smart_session_perf(perf);else pix_session_perf(perf);
    printf("PLAYBENCH STAGES smart=%d cpu_inclusive_us=%llu renderer_us=%llu rom_read_nested_us=%llu rom_misses=%llu\n",smart,(unsigned long long)perf[0],(unsigned long long)perf[1],(unsigned long long)perf[3],(unsigned long long)perf[4]);
    accessory_profile_report(true);accessory_audio_reset(false);
    printf("PLAYBENCH RESULT smart=%d ok=%d frames=%u target=%u complete=%d load_us=%llu wall_us=%llu guest_s=%.6f ratio=%.6f path=%s\n",smart,ok,n,limit,n==limit,(unsigned long long)load_us,(unsigned long long)wall,guest_s,wall?guest_s*1e6/wall:0,path);
    if(smart)smart_session_close();else pix_session_close();free(frame);
}
#ifdef TAMANEST_PARA_DAMAGE_AB
#ifdef H717_REGION_AB
#include "region_bench.inc"
#else
#include "../components/h717_cpu_c/h717_cpu.h"
extern void h717_trial_chain(bool);
extern unsigned h717_trial_hits(void);
extern uint32_t h717_slice_snapshot(H717Machine *);
typedef struct {unsigned wall,guest,pc,status,irq,tick,frames,wait,core,changed;} ParaPoint;
static unsigned pi_irq,pi_tick;
static void para_irq(void *ctx,uint64_t t,uint32_t id,uint32_t from,uint32_t to){
    ++pi_irq;
    if(id==15)++pi_tick;
}
static void gameplay_bench_paradise(const char *path, int trial, bool damage)
{
    int64_t begin=esp_timer_get_time();FILE *rom=fopen(path,"rb");struct stat st;uint8_t header[64];ParadiseAdapter core={0};uint16_t *frame=NULL;bool ok=false;
    if(!rom||fstat(fileno(rom),&st)||fread(header,1,64,rom)!=64)goto done;
    if(!paradise_adapter_create(&core,paradise_read,rom,st.st_size))goto done;
    uint32_t id=(uint32_t)header[16]|((uint32_t)header[17]<<8)|((uint32_t)header[18]<<16)|((uint32_t)header[19]<<24);char save[96];snprintf(save,sizeof save,"/sdcard/saves/Paradise/%08lx.sav",(unsigned long)id);FILE *f=fopen(save,"rb");
    bool saved=f!=NULL;
    if(f){if(!fseek(f,0,SEEK_END)){long len=ftell(f);uint8_t*b=len>0&&len<=1048576?heap_caps_malloc(len,MALLOC_CAP_SPIRAM):NULL;if(b&&!fseek(f,0,SEEK_SET)&&fread(b,1,len,f)==(size_t)len)ok=paradise_adapter_restore_save(&core,b,len);free(b);}fclose(f);if(!ok)goto done;}
    frame=heap_caps_calloc(16384,2,MALLOC_CAP_SPIRAM);if(!frame)goto done;
    uint64_t load=esp_timer_get_time()-begin;H717Stats first={0},last={0};h717_stats(core.machine,&first);last=first;
    bool trace=false;
    h717_trial_chain(trial==1||trial==2||trial==5);
    static ParaPoint pts[192];
    unsigned np=0;
    pi_irq=pi_tick=0;
    if(trace)h717_c_machine_set_exception_trace(core.machine,para_irq,NULL);
    accessory_profile_begin("Paradise");bool clear=true;int64_t start=esp_timer_get_time();ok=true;
    int64_t resumed=start, wait_us=0, press=-1, response=-1;
    unsigned yields=0, samples=0;
    static uint32_t intervals[256];
    int64_t previous_time=0;
    uint32_t digest=2166136261u;
    while(last.cycles-first.cycles<30100000 && esp_timer_get_time()-start<12000000){
        uint64_t diff=last.cycles-first.cycles;if(diff>=2000000 && press<0)press=esp_timer_get_time();paradise_adapter_buttons(&core,trial<6 && diff>=2000000&&diff<2600000?2:0);
        ACC_TIME_START(cstart);int rc=paradise_adapter_step(&core,4096);ACC_TIME_ADD(core_us,cstart);ACC_COUNT(calls);if(rc){ok=false;break;}
        unsigned delta=0;
        if(paradise_adapter_frame(&core,frame)){
            if(trace && s_acc_prof.previous_valid)
                for(int j=0;j<16384;j++)delta+=frame[j]!=s_acc_prof.previous[j];
            uint64_t before=s_acc_prof.frames;
            para_previous=damage && s_acc_prof.previous_valid ? s_acc_prof.previous : NULL;
            bool sent=accessory_draw_frame(frame,clear);
            para_previous=NULL;
            if(!sent){ok=false;break;}
            accessory_profile_frame(frame);
            if(before!=s_acc_prof.frames){
                int64_t t=esp_timer_get_time();
                if(previous_time && samples<256) intervals[samples++]=t-previous_time;
                previous_time=t;
                for(unsigned k=0;k<16384;k++) digest=(digest^frame[k])*16777619u;
            }
            if(press>=0 && response<0 && before && before!=s_acc_prof.frames)response=esp_timer_get_time()-press;
            clear=false;}
        h717_stats(core.machine,&last);
        if(trace && np<192 && (delta || s_acc_prof.calls%64==1))
            pts[np++]=(ParaPoint){esp_timer_get_time()-start,last.cycles-first.cycles,last.pc,
                h717_slice_snapshot(core.machine),pi_irq,pi_tick,last.frames,wait_us,s_acc_prof.core_us,delta};
        // Change host yielding only. Keep all guest input and event boundaries.
        int64_t now=esp_timer_get_time();
        if(now-resumed>=4000){
            vTaskDelay(1);
            resumed=esp_timer_get_time();
            wait_us+=resumed-now;
            ++yields;
        }
    }
    uint64_t wall=esp_timer_get_time()-start;accessory_profile_report(true);
    printf("CHAIN hits=%u\n",h717_trial_hits());
    printf("SESSION trial=%d saved=%d trace=%d input=%d\n",trial,saved,trace,trial<6);
    for(unsigned j=0;j<np;j++){
        ParaPoint a=pts[j];
        printf("PT,%u,%u,%x,%x,%u,%u,%u,%u,%u,%u\n",a.wall,a.guest,a.pc,a.status,a.irq,a.tick,a.frames,a.wait,a.core,a.changed);
    }
    printf("INTERVAL hash=%08x n=%u us", (unsigned)digest,samples);
    for(unsigned k=0;k<samples;k++) printf(" %u",(unsigned)intervals[k]);
    puts("");
    printf("SCHEDULE trial=%d damage=%d yields=%u wait_us=%lld response_us=%lld pc=%08x dma=%u\n",
        trial,damage,yields,(long long)wait_us,(long long)response,(unsigned)last.pc,(unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA));
    printf("PLAYBENCH PARA ok=%d complete=%d load_us=%llu wall_us=%llu cycles=%llu ratio=%.6f path=%s\n",ok,last.cycles-first.cycles>=30100000,(unsigned long long)load,(unsigned long long)wall,(unsigned long long)(last.cycles-first.cycles),wall?(last.cycles-first.cycles)/96.0/wall:0,path);
done:
    paradise_adapter_destroy(&core);free(frame);if(rom)fclose(rom);if(!ok)puts("PLAYBENCH PARA FAILED");
}
static void gameplay_bench_run(void)
{
    esp_pm_lock_handle_t lock=NULL;esp_pm_config_t pm={.max_freq_mhz=240,.min_freq_mhz=240,.light_sleep_enable=false};
    if(esp_pm_configure(&pm)!=ESP_OK||esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX,0,"playbench",&lock)!=ESP_OK||esp_pm_lock_acquire(lock)!=ESP_OK){puts("PLAYBENCH PM_FAIL");return;}
    colour_workspace_release();s_emu_running=true;esp_lv_adapter_set_dummy_draw(s_disp,true);accessory_shell_image("");
    static char para[24][192];
    if(paradise_find(para,NULL)){
        for(int i=0;i<6;i++)gameplay_bench_paradise(para[0],i,true);
    }
    accessory_audio_reset(false);skin_shell_free();s_emu_running=false;esp_lv_adapter_set_dummy_draw(s_disp,false);esp_pm_lock_release(lock);esp_pm_lock_delete(lock);
    puts("PLAYBENCH DONE");
}
#endif
#else
static void gameplay_bench_paradise(const char *path)
{
    int64_t begin=esp_timer_get_time();FILE *rom=fopen(path,"rb");struct stat st;uint8_t header[64];ParadiseAdapter core={0};uint16_t *frame=NULL;bool ok=false;
    if(!rom||fstat(fileno(rom),&st)||fread(header,1,64,rom)!=64)goto done;
    if(!paradise_adapter_create(&core,paradise_read,rom,st.st_size))goto done;
    uint32_t id=(uint32_t)header[16]|((uint32_t)header[17]<<8)|((uint32_t)header[18]<<16)|((uint32_t)header[19]<<24);char save[96];snprintf(save,sizeof save,"/sdcard/saves/Paradise/%08lx.sav",(unsigned long)id);FILE *f=fopen(save,"rb");
    if(f){if(!fseek(f,0,SEEK_END)){long len=ftell(f);uint8_t*b=len>0&&len<=1048576?heap_caps_malloc(len,MALLOC_CAP_SPIRAM):NULL;if(b&&!fseek(f,0,SEEK_SET)&&fread(b,1,len,f)==(size_t)len)ok=paradise_adapter_restore_save(&core,b,len);free(b);}fclose(f);if(!ok)goto done;}
    frame=heap_caps_calloc(16384,2,MALLOC_CAP_SPIRAM);if(!frame)goto done;
    uint64_t load=esp_timer_get_time()-begin;H717Stats first={0},last={0};h717_stats(core.machine,&first);last=first;
    accessory_profile_begin("Paradise");bool clear=true;int64_t start=esp_timer_get_time();ok=true;
    while(last.cycles-first.cycles<10000204 && esp_timer_get_time()-start<28000000){
        uint64_t diff=last.cycles-first.cycles;paradise_adapter_buttons(&core,diff>=2000000&&diff<2600000?2:0);
        ACC_TIME_START(cstart);int rc=paradise_adapter_step(&core,4096);ACC_TIME_ADD(core_us,cstart);ACC_COUNT(calls);if(rc){ok=false;break;}
        if(paradise_adapter_frame(&core,frame)){accessory_profile_frame(frame);if(!accessory_draw_frame(frame,clear)){ok=false;break;}clear=false;}
        h717_stats(core.machine,&last);vTaskDelay(1);
    }
    uint64_t wall=esp_timer_get_time()-start;accessory_profile_report(true);
    printf("PLAYBENCH PARA ok=%d complete=%d load_us=%llu wall_us=%llu cycles=%llu ratio=%.6f path=%s\n",ok,last.cycles-first.cycles>=10000204,(unsigned long long)load,(unsigned long long)wall,(unsigned long long)(last.cycles-first.cycles),wall?(last.cycles-first.cycles)/96.0/wall:0,path);
done:
    paradise_adapter_destroy(&core);free(frame);if(rom)fclose(rom);if(!ok)puts("PLAYBENCH PARA FAILED");
}
static void gameplay_bench_run(void)
{
    esp_pm_lock_handle_t lock=NULL;esp_pm_config_t pm={.max_freq_mhz=240,.min_freq_mhz=240,.light_sleep_enable=false};
    if(esp_pm_configure(&pm)!=ESP_OK||esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX,0,"playbench",&lock)!=ESP_OK||esp_pm_lock_acquire(lock)!=ESP_OK){puts("PLAYBENCH PM_FAIL");return;}
    colour_workspace_release();s_emu_running=true;esp_lv_adapter_set_dummy_draw(s_disp,true);accessory_shell_image("");
    const char*paths[2];int count=pix_find(paths);for(int i=0;i<count;i++)gameplay_bench_accessory(paths[i],false);
    count=smart_find(paths,NULL);for(int i=0;i<count;i++)gameplay_bench_accessory(paths[i],true);
    static char para[24][192];count=paradise_find(para,NULL);if(count)gameplay_bench_paradise(para[0]);
    accessory_audio_reset(false);skin_shell_free();s_emu_running=false;esp_lv_adapter_set_dummy_draw(s_disp,false);esp_pm_lock_release(lock);esp_pm_lock_delete(lock);
    puts("PLAYBENCH DONE");
}
#endif
#endif
