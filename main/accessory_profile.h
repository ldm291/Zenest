#pragma once
/* Owner-task diagnostics. core_us includes the guest renderer. qspi_us measures
 * the synchronous adapter call, whose completion semantics must be checked. */
#ifdef TAMANEST_ACCESSORY_PROFILE
static struct {
    const char *name;
    int64_t start, report;
    uint64_t core_us, scale_us, qspi_us, audio_us, calls, frames, repeated, transfers;
    uint16_t *previous;
    bool previous_valid;
} s_acc_prof;
static int64_t accessory_profile_now(void) { return esp_timer_get_time(); }
static void accessory_profile_begin(const char *name)
{
    free(s_acc_prof.previous);
    memset(&s_acc_prof,0,sizeof s_acc_prof);
    s_acc_prof.name=name;
    s_acc_prof.start=s_acc_prof.report=esp_timer_get_time();
    s_acc_prof.previous=heap_caps_malloc(32768,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
}
static void accessory_profile_frame(const uint16_t *pixels)
{
    if(!s_acc_prof.previous)return;
    bool changed=!s_acc_prof.previous_valid || memcmp(s_acc_prof.previous,pixels,32768);
    if(changed){++s_acc_prof.frames;memcpy(s_acc_prof.previous,pixels,32768);}
    else ++s_acc_prof.repeated;
    s_acc_prof.previous_valid=true;
}
static void accessory_profile_report(bool end)
{
    int64_t now=esp_timer_get_time();
    if(!end && now-s_acc_prof.report<5000000)return;
    s_acc_prof.report=now;
    ESP_LOGI(TAG,"GAMEPERF core=%s wall_us=%llu core_inclusive_us=%llu scale_us=%llu blit_call_us=%llu audio_push_us=%llu calls=%llu changed=%llu repeated=%llu transfers=%llu frame_compare=%d internal=%u largest=%u psram=%u psram_largest=%u stack=%u",
        s_acc_prof.name?s_acc_prof.name:"?",(unsigned long long)(now-s_acc_prof.start),
        (unsigned long long)s_acc_prof.core_us,(unsigned long long)s_acc_prof.scale_us,
        (unsigned long long)s_acc_prof.qspi_us,(unsigned long long)s_acc_prof.audio_us,
        (unsigned long long)s_acc_prof.calls,(unsigned long long)s_acc_prof.frames,
        (unsigned long long)s_acc_prof.repeated,(unsigned long long)s_acc_prof.transfers,s_acc_prof.previous!=NULL,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
        (unsigned)uxTaskGetStackHighWaterMark(NULL));
    if(end){free(s_acc_prof.previous);s_acc_prof.previous=NULL;}
}
#define ACC_TIME_START(v) int64_t v=accessory_profile_now()
#define ACC_TIME_ADD(field,v) (s_acc_prof.field+=(uint64_t)(accessory_profile_now()-(v)))
#define ACC_COUNT(field) (++s_acc_prof.field)
#else
#define accessory_profile_begin(name) ((void)0)
#define accessory_profile_frame(pixels) ((void)0)
#define accessory_profile_report(end) ((void)0)
#define ACC_TIME_START(v) ((void)0)
#define ACC_TIME_ADD(field,v) ((void)0)
#define ACC_COUNT(field) ((void)0)
#endif
