/* SPDX-License-Identifier: GPL-3.0-only
 * Single outstanding request. Same worker and panel functions as play.
 * Synchronous join isolates each phase and deliberately excludes overlap. */
extern void pix_sys_select(int);
extern void h717_cfg_reset(bool);
extern void h717_cfg_read(uint64_t *);
static __attribute__((unused)) void region_pix(const char *path, unsigned variant, unsigned round)
{
    AccessoryRunner cpu={0};
    uint16_t *previous=heap_caps_malloc(32768,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    pix_sys_select(variant);
    if (!previous || !pix_session_open(path,12345)) { free(previous); puts("PXFAIL open"); return; }
    accessory_runner_start(&cpu);
    if (!cpu.task) { puts("PXFAIL task"); goto done; }
    accessory_profile_begin("Pix");
    accessory_audio_reset(true);
    uint64_t total=0,audio=0,steps=0;
    unsigned sent=0,strips=0,hash=2166136261u;
    int64_t start=esp_timer_get_time(),guest=pix_clock(),last=start;
    uint64_t ins=pix_stat(PIX_STAT_INSTRUCTIONS);
    for (;steps<180;steps++) {
        cpu.buttons=steps%42>=9 && steps%42<15 ? 1 : 0;
        xTaskNotifyGive(cpu.task);
        xSemaphoreTake(cpu.ready,portMAX_DELAY);
        if(cpu.result) break;
        total+=cpu.step_us;
        int64_t t=esp_timer_get_time();
        int16_t pcm[256]; int n;
        while((n=pix_session_audio(pcm,256))>0) accessory_audio_push(pcm,n);
        audio+=esp_timer_get_time()-t;
        if(!steps || pix_session_picture_changed()) {
            if(!accessory_draw_counted(cpu.back,!steps,steps?previous:NULL,&strips,true)) break;
            unsigned diff=0;
            for(unsigned i=0;i<16384;i++){
                diff+=!steps || previous[i]!=cpu.back[i];
                hash=(hash^cpu.back[i])*16777619u;
            }
            if(steps && diff>=1024) {
                int64_t now=esp_timer_get_time();
                printf("PXFRAME n=%u diff=%u us=%lld\n",(unsigned)steps,diff,now-last);
                last=now;
            }
            memcpy(previous,cpu.back,32768);
            ++sent;
        }
        if(!(steps%16)) vTaskDelay(1);
    }
    uint64_t perf[5]; pix_session_perf(perf);
    printf("PXRESULT rom=%s v=%u round=%u cpu=%d ui=%d steps=%u wall=%lld worker=%llu guest=%lld ins=%llu cpu_us=%llu ppu=%llu rom_us=%llu misses=%llu scale=%llu qspi=%llu audio=%llu sent=%u strips=%u hash=%08x stack=%u heap=%u dma=%u psram=%u\n",
        strrchr(path,'/')+1,variant,round,cpu.cpu_core,xPortGetCoreID(),(unsigned)steps,esp_timer_get_time()-start,
        total,(long long)(pix_clock()-guest),(unsigned long long)(pix_stat(PIX_STAT_INSTRUCTIONS)-ins),
        perf[0],perf[1],perf[3],perf[4],s_acc_prof.scale_us,s_acc_prof.qspi_us,audio,sent,strips,hash,
        (unsigned)uxTaskGetStackHighWaterMark(cpu.task),(unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    accessory_audio_reset(false);
    free(s_acc_prof.previous); s_acc_prof.previous=NULL;
    accessory_runner_stop(&cpu);
done:
    pix_session_close();
    free(previous);
}
