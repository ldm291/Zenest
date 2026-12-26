#include "../components/h717_cpu_c/h717_cpu.h"
extern void h717_c_machine_copy_display(const H717Machine *,uint16_t *);
extern const uint8_t scene_begin[] asm("_binary_scene_chk_start");
extern const uint8_t scene_end[] asm("_binary_scene_chk_end");
extern int h717_region_place(H717Machine *,bool);
extern void h717_region_start(bool);
extern void h717_region_counts(unsigned *);
static inline uint32_t region_count(void) {
    uint32_t c;
    __asm__ volatile("rsr.ccount %0":"=a"(c)::"memory");
    return c;
}
static bool region_run(const char *path,unsigned trial)
{
    bool on=trial==1||trial==2||trial==5;
    int64_t begin=esp_timer_get_time();
    ParadiseAdapter core={0};
    FILE *rom=fopen(path,"rb");
    struct stat st;
    uint16_t *frame=heap_caps_malloc(32768,MALLOC_CAP_SPIRAM);
    bool success=false;
    if(!frame||!rom||fstat(fileno(rom),&st)||!paradise_adapter_create(&core,paradise_read,rom,st.st_size)) goto done;
    H717Machine *m=core.machine;
    if(!h717_checkpoint_restore(m,scene_begin,scene_end-scene_begin))goto done;
    int64_t restore=esp_timer_get_time()-begin;
    int internal=h717_region_place(m,on);
    unsigned te=h717_glacier_te_setup(m,true,true);
    if(!te)goto done;
    H717Stats s;
    h717_stats(m,&s);
    if(s.cycles!=1024002702)goto done;
    uint64_t initial=s.instructions,cc=0,wait=0;
    h717_region_start(false);
    h717_buttons(m,0);
    accessory_profile_begin("Paradise");
    bool clear=true;
    int64_t start=esp_timer_get_time(),resume=start,press=0;
    unsigned n=0;
    struct { unsigned time,delta; uint64_t hash,cycles; } images[16];
    const uint64_t goals[]={1026002702,1026602702,1034002702};
    for(unsigned i=0;i<3;i++){
        uint64_t target=goals[i];
        h717_c_machine_set_te_deadline(m,target-64);
        while(s.cycles<target){
            uint32_t old=s.frames;
            int64_t now=esp_timer_get_time();
            if(now-start>15000000)goto report;
            uint32_t a=region_count();
            ++s_acc_prof.calls; int rc=h717_step(m,target-s.cycles>32768?4096:1);
            cc+=(uint32_t)(region_count()-a);
            s_acc_prof.core_us+=esp_timer_get_time()-now;
            if(rc)goto report;
            h717_stats(m,&s);
            uint8_t uart[256]; h717_uart_tx(m,uart,sizeof uart);
            if(old!=s.frames){
                if(n>=16||s.frames!=old+1)goto report;
                images[n].hash=h717_c_machine_frame_hash(m);
                images[n].cycles=s.cycles;
                h717_c_machine_copy_display(m,frame);
                unsigned delta=0;
                if(s_acc_prof.previous_valid)for(int j=0;j<16384;j++)delta+=s_acc_prof.previous[j]!=frame[j];
                para_previous=s_acc_prof.previous_valid?s_acc_prof.previous:NULL;
                bool sent=accessory_draw_frame(frame,clear);
                para_previous=NULL;
                if(!sent)goto report;
                images[n].time=esp_timer_get_time()-start;
                images[n++].delta=delta;
                accessory_profile_frame(frame);
                clear=false;
            }
            now=esp_timer_get_time();
            if(now-resume>=4000){vTaskDelay(1);resume=esp_timer_get_time();wait+=resume-now;}
        }
        if(s.cycles!=target+(i==0))goto report;
        if(i==0)press=esp_timer_get_time()-start;
        h717_buttons(m,i==0&&trial!=6?2:0);
    }
    success=true;
report:;
    int64_t wall=esp_timer_get_time()-start;
    unsigned v[3];h717_region_counts(v);
    accessory_profile_report(true);
    printf("PLACE internal=%d te=%u restore=%lld\n", internal,te,(long long)restore);
    printf("REG trial=%u on=%d input=%d ok=%d load=%lld wall=%lld wait=%llu cc=%llu ins=%llu probes=%u hits=%u steps=%u press=%lld frames=%u dma=%u pc=%x cycles=%llu\n",trial,on,trial!=6,success,begin*-1LL+start,(long long)wall,(unsigned long long)wait,(unsigned long long)cc,(unsigned long long)(s.instructions-initial),v[0],v[1],v[2],(long long)press,n,(unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),(unsigned)s.pc,(unsigned long long)s.cycles);
    for(unsigned i=0;i<n;i++)printf("PIC %u %u %u %llu %016llx\n",trial,images[i].time,images[i].delta,(unsigned long long)images[i].cycles,(unsigned long long)images[i].hash);
done:
    paradise_adapter_destroy(&core);free(frame);if(rom)fclose(rom);return success;
}
static void gameplay_bench_run(void)
{
    esp_pm_lock_handle_t lock=NULL;esp_pm_config_t pm={.max_freq_mhz=240,.min_freq_mhz=240,.light_sleep_enable=false};
    if(esp_pm_configure(&pm)!=ESP_OK||esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX,0,"playbench",&lock)!=ESP_OK||esp_pm_lock_acquire(lock)!=ESP_OK){puts("PLAYBENCH PM_FAIL");return;}
    colour_workspace_release();s_emu_running=true;esp_lv_adapter_set_dummy_draw(s_disp,true);accessory_shell_image("");
    static char para[24][192];
    if(paradise_find(para,NULL)){
        for(int i=0;i<6;i++)if(!region_run(para[0],i))break;
    }
    accessory_audio_reset(false);skin_shell_free();s_emu_running=false;esp_lv_adapter_set_dummy_draw(s_disp,false);esp_pm_lock_release(lock);esp_pm_lock_delete(lock);
    puts("PLAYBENCH DONE");
}
