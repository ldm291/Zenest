/* SPDX-License-Identifier: GPL-3.0-only
 * On Fairy reference. Test build with fixture_guard, no store updates.
 * Look up immutable SD blocks in an existing read-only mapping by content.
 * Missing blocks are retained in PSRAM. All emulated writes stay in COW. */
#include "h717_cpu.h"
#include "esp_rom_crc.h"
static const uint8_t *fairy_blk[128];
static uint8_t *fairy_owned[128];
static SemaphoreHandle_t fairy_ready;
static bool fairy_external, fairy_ok, fairy_pack;
static unsigned fairy_round;


static FILE *fairy_find(const char *dir,unsigned level)
{
    char p[240];
    DIR *d=opendir(dir);
    if (!d) return NULL;
    struct dirent *e;
    FILE *f=NULL;
    while (!f && (e=readdir(d))) {
        if (e->d_name[0]=='.') continue;
        if (snprintf(p,sizeof p,"%s/%s",dir,e->d_name)>=(int)sizeof p) continue;
        if (!strcasecmp(e->d_name,"On_fairy.bin") && t18g_is_rom(p)) {
            printf("FAIRY path=%s\n",p);
            f=fopen(p,"rb");
        } else if (level) {
            struct stat st;
            if (e->d_type==DT_DIR || (e->d_type==DT_UNKNOWN && !stat(p,&st) && S_ISDIR(st.st_mode)))
                f=fairy_find(p,level-1);
        }
    }
    closedir(d);
    return f;
}
/* Bound the test to 128 immutable blocks. The serial source is never
 * accepted on its own. Check all bytes against the card before execution.
 * Keep USB, control SD read, and decoder timings separate. */
static bool fairy_rx(void *out,size_t size)
{
    uint8_t *ptr=out;
    while (size) {
        int n=usb_serial_jtag_read_bytes(ptr,size>1024?1024:size,pdMS_TO_TICKS(3000));
        if(n<=0 || n>(int)size) return false;
        ptr+=n;
        size-=n;
    }
    return true;
}
static void fairy_release(void)
{
    for(unsigned i=0;i<128;i++) {
        free(fairy_owned[i]);
        fairy_owned[i]=NULL;
        fairy_blk[i]=NULL;
    }
}
static bool fairy_load(FILE *f,const uint8_t *map,unsigned mapped)
{
    unsigned hits=0,ram=0,blank=0,sd_us=0,decode_us=0,crc_us=0,rx_us=0;
    uint32_t offset=2048*12;
    uint8_t *buf=NULL;
    bool usb=false,ok=false;
    if (fairy_pack) {
        usb_serial_jtag_driver_config_t cfg=USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        cfg.rx_buffer_size=4096;
        buf=heap_caps_malloc(2*RS_BLK,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!buf || usb_serial_jtag_driver_install(&cfg)!=ESP_OK) goto out;
        usb=true;
    }
    for (unsigned i=0;i<128;i++) {
        uint8_t *p=heap_caps_malloc(RS_BLK,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
        if (!p) goto out;
        fairy_owned[i]=p;
        int64_t stamp=esp_timer_get_time();
        if (fread(fairy_pack?buf:p,1,RS_BLK,f)!=RS_BLK) goto out;
        sd_us+=(unsigned)(esp_timer_get_time()-stamp);
        if (fairy_pack) {
            uint32_t idx[16][3];
            char req[40];
            int n=snprintf(req,sizeof req,"\nFAIRYRX %u %u\n",fairy_round,i);
            stamp=esp_timer_get_time();
            if(usb_serial_jtag_write_bytes(req,n,pdMS_TO_TICKS(500))!=n ||
               !fairy_rx(idx,sizeof idx)) goto out;
            unsigned size=0;
            for(unsigned a=0;a<16;a++) {
                if(idx[a][0]!=offset+size || !idx[a][1] || idx[a][1]>4096) goto out;
                size+=idx[a][1];
            }
            if(!fairy_rx(buf+RS_BLK,size)) goto out;
            rx_us+=(unsigned)(esp_timer_get_time()-stamp);
            for(unsigned a=0;a<16;a++) {
                const uint8_t *src=buf+RS_BLK+(idx[a][0]-offset);
                uint8_t *dst=p+4096*a;
                stamp=esp_timer_get_time();
                if(idx[a][1]==4096) memcpy(dst,src,4096);
                else if(!h717_c_rom_decode(src,idx[a][1],dst,4096)) goto out;
                decode_us+=(unsigned)(esp_timer_get_time()-stamp);
                stamp=esp_timer_get_time();
                if(esp_rom_crc32_le(0,dst,4096)!=idx[a][2]) goto out;
                crc_us+=(unsigned)(esp_timer_get_time()-stamp);
            }
            offset+=size;
            if(memcmp(p,buf,RS_BLK)) goto out;
        }
        unsigned k=0;
        while(k<RS_BLK && p[k]==0xff) ++k;
        if(k==RS_BLK) ++blank;
        else {
            for (unsigned j=0;j<mapped;j++) {
                const uint8_t *q=map+j*RS_BLK;
                if (q[k]==p[k] && !memcmp(p,q,RS_BLK)) {fairy_blk[i]=q;break;}
            }
            if(fairy_blk[i]) ++hits;
            else {++ram;fairy_blk[i]=p;}
        }
        if(fairy_blk[i]!=p) { free(p); fairy_owned[i]=NULL; }
        if (!(i%4)) vTaskDelay(1);
    }
    ok=true;
out:
    if(usb) usb_serial_jtag_driver_uninstall();
    free(buf);
    printf("FAIRYMAP round=%u pack=%u ok=%u hits=%u ram=%u blank=%u state_bytes=%u sd_us=%u decode_us=%u crc_us=%u rx_us=%u bytes=%u\n",
        fairy_round,fairy_pack,ok,hits,ram,blank,(unsigned)t18g_state_bytes(),sd_us,decode_us,crc_us,rx_us,
        fairy_pack?(unsigned)offset:8388608u);
    return ok;
}
static void fairy_worker(void *unused)
{
    (void)unused;
    extern int t18_xjit_on;
    extern uint32_t t18_hle_q,t18_fp_q,t18_hle_done,t18_xj_blocks,t18_xj_runs;
    extern uint8_t *t18_sram;
    uint32_t hash=2166136261u, pictures=0, tones=0, first_us=0;
    uint64_t host_cc=0, guest=t18g_cycles(), idle=t18g_idle_ticks();
    uint32_t fills=t18_hle_done, blocks=t18_xj_blocks, runs=t18_xj_runs;
    t18g_set_cpu_k(4); t18g_set_draw_mode(2);
    t18_hle_q=16; t18_fp_q=16;
    int64_t start=esp_timer_get_time(), then=start;
    for (unsigned ms=0;ms<2400;ms+=2) {
        unsigned b=fairy_round && ms%560>=120 && ms%560<200 ? 2 : 0;
        uint32_t stamp=esp_cpu_get_cycle_count();
        t18g_run_us(2000,b);
        host_cc+=(uint32_t)(esp_cpu_get_cycle_count()-stamp);
        tones+=t18g_tone_hz()!=0;
        bool repeat=false;
        const uint16_t *pic=t18g_take_view(&repeat);
        if (pic && !repeat) {
            unsigned diff=0;
            for(unsigned i=0;i<16384;i++) {
                hash=(hash^pic[i])*16777619u;
                diff+=pic[i]!=pic[0];
            }
            ++pictures;
            if (diff>=128 && !first_us) first_us=esp_timer_get_time()-start;
        }
        if (esp_timer_get_time()-then>20000) {vTaskDelay(1);then=esp_timer_get_time();}
    }
    int64_t wall=esp_timer_get_time()-start;
    uint64_t ticks=t18g_cycles()-guest;
    printf("FAIRYRUN round=%u pack=%u ext=%u cpu=%d local=%u sram_int=%u jit=%d blocks=%u runs=%u fills=%u wall=%lld cc=%llu guest=%llu idle=%llu pictures=%u first=%u hash=%08x tones=%u stack=%u heap=%u dma=%u psram=%u\n",
        fairy_round,fairy_pack,fairy_external,xPortGetCoreID(),esp_ptr_internal(&hash),esp_ptr_internal(t18_sram),t18_xjit_on,
        (unsigned)(t18_xj_blocks-blocks),(unsigned)(t18_xj_runs-runs),(unsigned)(t18_hle_done-fills),wall,
        (unsigned long long)host_cc,(unsigned long long)ticks,(unsigned long long)(t18g_idle_ticks()-idle),pictures,
        first_us,hash,tones,(unsigned)uxTaskGetStackHighWaterMark(NULL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    fairy_ok=ticks>0;
    xSemaphoreGive(fairy_ready);
    vTaskDeleteWithCaps(NULL);
}
static void gameplay_bench_run(void)
{
    extern int t18_xjit_on;
    extern int t18_xjit_cache_ready(void);
    extern void t18_xjit_set_cache(void *,uint32_t),t18_xjit_free(void);
    esp_pm_lock_handle_t lock=NULL;
    esp_pm_config_t pm={.max_freq_mhz=240,.min_freq_mhz=240,.light_sleep_enable=false};
    esp_partition_mmap_handle_t handle=0;
    const void *map=NULL;
    const esp_partition_t *part=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,0x40,"rom_cache");
    FILE *f=NULL;
    bool ok=false;
    if (esp_pm_configure(&pm)!=ESP_OK || esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX,0,"fairy",&lock)!=ESP_OK ||
        esp_pm_lock_acquire(lock)!=ESP_OK) { puts("FAIRYFAIL PM");return; }
    colour_workspace_release();
    int64_t t0=esp_timer_get_time();
    f=fairy_find("/sdcard/roms",2);
    if(!f) { puts("FAIRYFAIL missing ROM"); goto done; }
    if(part && esp_partition_mmap(part,0,part->size,ESP_PARTITION_MMAP_DATA,&map,&handle)!=ESP_OK) map=NULL;
    if(!fairy_load(f,map,map ? part->size/RS_BLK : 0)) { puts("FAIRYFAIL read or PSRAM");goto done; }

    fairy_ready=xSemaphoreCreateBinary();
    if(!fairy_ready) goto done;
    bool eligible=s_emu_buf && !s_emu_lent && esp_ptr_in_diram_dram(s_emu_buf);
    printf("FAIRYOPEN us=%lld ui=%d diram=%u\n",esp_timer_get_time()-t0,xPortGetCoreID(),eligible);
    for(unsigned i=0;i<14;i++) {
        fairy_round=i/2;
        fairy_external=i<8 && ((i&1)^(fairy_round==2));
        if(i>=8) {
            fairy_pack=(i&1)^(fairy_round==5);
            fairy_release();
            if(fseek(f,0,SEEK_SET) || !fairy_load(f,map,map ? part->size/RS_BLK : 0)) {
                puts("FAIRYFAIL load mismatch");goto done;
            }
        }
        fairy_ok=false;
        t18_xjit_free();
        if (eligible) t18_xjit_set_cache(s_emu_buf,sizeof(Emu));
        t18_xjit_on=eligible && t18_xjit_cache_ready();
        if(!t18_xjit_on) t18_xjit_free();
        int64_t t=esp_timer_get_time();
        char fairy_save[160];
        struct stat state;
        if (!grouped_save_path(fairy_save, sizeof fairy_save, "COLOUR TMGC/ON", "On_fairy.bin", ".sav", false) ||
            stat(fairy_save, &state) != 0)
            legacy_save_path(fairy_save, sizeof fairy_save, "On_fairy.bin", ".sav");
        if (!t18g_open(fairy_blk,NULL) || !t18g_load(fairy_save)) {
            puts("FAIRYFAIL save or allocation"); goto done;
        }
        printf("FAIRYLOAD us=%lld\n",esp_timer_get_time()-t);
        TaskHandle_t task=NULL;
        if(xTaskCreatePinnedToCoreWithCaps(fairy_worker,"fairy_cpu",8192,NULL,7,&task,1,
              (fairy_external?MALLOC_CAP_SPIRAM:MALLOC_CAP_INTERNAL)|MALLOC_CAP_8BIT)!=pdPASS) {
            puts("FAIRYFAIL task"); goto done;
        }
        xSemaphoreTake(fairy_ready,portMAX_DELAY);
        vTaskDelay(2);
        t18g_close();
        if(!fairy_ok) goto done;
    }
    ok=true;
done:
    t18g_close();
    t18_xjit_on=0;t18_xjit_free();
    if(fairy_ready) vSemaphoreDelete(fairy_ready);
    if(f) fclose(f);
    if(map) esp_partition_munmap(handle);
    fairy_release();
    esp_pm_lock_release(lock);esp_pm_lock_delete(lock);
    if(!ok) puts("FAIRYFAIL incomplete");
    puts("THDONE");
}
