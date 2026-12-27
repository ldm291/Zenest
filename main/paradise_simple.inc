#include "paradise_adapter.h"
#include <unistd.h>
#include <errno.h>

/* Accept the organised SD layout and the earlier root-level folder. */
static int paradise_find(char paths[][192], char names[][64])
{
    const char *dirs[] = {"/sdcard/roms/COLOUR TMGC/Paradise", "/sdcard/roms/Paradise", "/sdcard/Paradise"};
    static char seen[24][64];
    int count = 0;
    for (unsigned d = 0; d < sizeof dirs / sizeof dirs[0]; ++d) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *e;
        while (count < 24 && (e = readdir(dir))) {
            size_t len = strlen(e->d_name);
            if (e->d_name[0] == '.' || len < 5 || len >= 64 ||
                strcasecmp(e->d_name + len - 4, ".bin")) continue;
            char path[192]; uint8_t magic[20];
            int n = snprintf(path, sizeof path, "%s/%s", dirs[d], e->d_name);
            if (n < 0 || n >= sizeof path) continue;
            FILE *f = fopen(path, "rb");
            bool valid = f && fread(magic, 1, sizeof magic, f) == sizeof magic && !memcmp(magic, "H717ROM1", 8);
            if (f) fclose(f);
            if (!valid) continue;
            bool duplicate = false;
            for (int i = 0; i < count; ++i)
                if (!strcasecmp(seen[i], e->d_name)) duplicate = true;
            if (duplicate) continue;
            memcpy(seen[count], e->d_name, len + 1);
            if (paths) snprintf(paths[count], 192, "%s", path);
            if (names) {
                uint32_t id = (uint32_t)magic[16] | ((uint32_t)magic[17] << 8) |
                              ((uint32_t)magic[18] << 16) | ((uint32_t)magic[19] << 24);
                const char *title = NULL;
                switch (id) {
                case 0x6d7bd5a6: title = "GLACIER"; break;
                case 0x4a953968: title = "JADE FOREST"; break;
                case 0x4397fcef: title = "LAND"; break;
                case 0xa1ef7a40: title = "NEON PLANETS"; break;
                case 0x050ea4bc: title = "SKY"; break;
                case 0x954dedee: title = "TROPICAL"; break;
                case 0x99a16575: title = "WATER"; break;
                }
                snprintf(names[count], 64, "%s", title ? title : e->d_name);
                if (!title) {
                    char *ext = strcasestr(names[count], ".h717rom1.bin");
                    if (!ext) ext = strrchr(names[count], '.');
                    if (ext) *ext = 0;
                }
            }
            ++count;
        }
        closedir(dir);
    }
    return count;
}
static int paradise_rom_count(void) { return paradise_find(NULL, NULL); }
static bool paradise_read(void *context, uint32_t offset, uint8_t *out, size_t len)
{
    FILE *f = context;
    return fseek(f, (long)offset, SEEK_SET) == 0 && fread(out, 1, len, f) == len;
}

static bool paradise_save_session(ParadiseAdapter *core, const char *save, const char *backup, const char *pending)
{
        size_t n = paradise_adapter_save(core, NULL, 0);
        uint8_t *buf = n && n <= 1024 * 1024 ? heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        bool ok = buf && paradise_adapter_save(core, buf, n) == n;
        FILE *sf = ok ? fopen(pending, "wb") : NULL;
        if (sf) {
            ok = fwrite(buf, 1, n, sf) == n && fflush(sf) == 0 && fsync(fileno(sf)) == 0;
            if (fclose(sf)) ok = false;
            struct stat old;
            if (ok && stat(save, &old) == 0) {
                if (unlink(backup) && errno != ENOENT) ok = false;
                if (ok && rename(save, backup)) ok = false;
            } else if (ok && errno != ENOENT) ok = false;
            if (ok && rename(pending, save)) ok = false;
        } else ok = false;
        free(buf);
    return ok;
}
static void paradise_play(const char *path)
{
    colour_workspace_release();
    accessory_loading(path);
    FILE *rom = fopen(path, "rb");
    struct stat st;
    uint8_t header[64];
    ParadiseAdapter core = {0};
    uint16_t *frame = NULL;
    char save[96], backup[96], pending[96];
    bool display = false, failed = true, power_off = false, profile_active = false;
    if (!rom || fstat(fileno(rom), &st) || st.st_size < 64 ||
        st.st_size > 12 * 1024 * 1024 || !paradise_read(rom, 0, header, 64) ||
        memcmp(header, "H717ROM1", 8)) goto done;
    uint32_t id = (uint32_t)header[16] | ((uint32_t)header[17] << 8) |
                  ((uint32_t)header[18] << 16) | ((uint32_t)header[19] << 24);
    snprintf(save, sizeof save, "/sdcard/saves/Paradise/%08lx.sav", (unsigned long)id);
    snprintf(backup, sizeof backup, "/sdcard/saves/Paradise/%08lx.bak", (unsigned long)id);
    snprintf(pending, sizeof pending, "/sdcard/saves/Paradise/%08lx.tmp", (unsigned long)id);
    if (mkdir("/sdcard/saves", 0777) && errno != EEXIST) goto done;
    if (mkdir("/sdcard/saves/Paradise", 0777) && errno != EEXIST) goto done;
    if (!paradise_adapter_create(&core, paradise_read, rom, (size_t)st.st_size)) goto done;
    frame = heap_caps_calloc(128 * 128, sizeof *frame, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame) goto done;
    FILE *sf = fopen(save, "rb");
    if (!sf && errno == ENOENT) sf = fopen(backup, "rb");
    if (sf) {
        long n = fseek(sf, 0, SEEK_END) == 0 ? ftell(sf) : -1;
        uint8_t *buf = n > 0 && n <= 1024 * 1024 ? heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        bool ok = buf && fseek(sf, 0, SEEK_SET) == 0 && fread(buf, 1, n, sf) == (size_t)n &&
                  paradise_adapter_restore_save(&core, buf, n);
        free(buf); fclose(sf);
        if (!ok) goto done;
    } else if (errno != ENOENT) goto done;
    loading_finish();
    if (medium_shell_game()) menu_shell_prepare();
    s_time_warp = 1;
    accessory_audio_reset(true);
    esp_lv_adapter_set_dummy_draw(s_disp, true); display = true;
    int64_t exit_since = 0;
    bool have_frame = false, redraw = false;
    bool clear_border = true;
    bool jade = strcasestr(path, "jade") != NULL;
    int64_t next_audio = 0;
    s_emu_running = true;
    accessory_profile_begin("Paradise");
    profile_active=true;
    bool capture_chord = false;
    while (true) {
        keys_poll();
        unsigned keys = s_keys & 7;
        const bool capture = keys == 3;
        if (capture && !capture_chord && have_frame)
            accessory_screenshot(path, frame);
        capture_chord = capture;
        if (capture) keys = 0;
        int64_t now = esp_timer_get_time();
        if (s_quit_req || (keys & 5) == 5) {
            s_quit_req = false;
            ESP_LOGI(TAG, "Save & Quit via shortcut");
            if (paradise_save_session(&core, save, backup, pending)) { failed = false; break; }
            vlcd_clear(0); vlcd_text_center(90, "SAVE FAILED", 2); vlcd_present();
            do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
            redraw = have_frame; clear_border = true; continue;
        }
        if (keys == 4 || s_quick_key_req) {
            if (!exit_since) exit_since = now;
            if (s_quick_key_req || now - exit_since >= MENU_HOLD_MS * 1000LL) {
                s_quick_key_req = false;
                paradise_adapter_buttons(&core, 0);
                accessory_audio_reset(false);
                AccessoryAction action = accessory_quick_settings();
                if (action != ACCESSORY_RESUME) {
                    if (paradise_save_session(&core, save, backup, pending)) {
                        if (action == ACCESSORY_RESTART) {
                            paradise_adapter_destroy(&core);
                            if (!paradise_adapter_create(&core, paradise_read, rom, (size_t)st.st_size)) break;
                            FILE *saved = fopen(save, "rb");
                            if (!saved) break;
                            long size = fseek(saved, 0, SEEK_END) == 0 ? ftell(saved) : -1;
                            uint8_t *buf = size > 0 && size <= 1024 * 1024 ? heap_caps_malloc(size, MALLOC_CAP_SPIRAM) : NULL;
                            bool ok = buf && fseek(saved, 0, SEEK_SET) == 0 && fread(buf, 1, size, saved) == (size_t)size &&
                                paradise_adapter_restore_save(&core, buf, size);
                            free(buf); fclose(saved);
                            if (!ok) break;
                            have_frame = false;
                        } else {
                            power_off = action == ACCESSORY_POWER;
                            failed = false; break;
                        }
                    } else {
                        vlcd_clear(0); vlcd_text_center(90, "SAVE FAILED", 2); vlcd_present();
                        vTaskDelay(pdMS_TO_TICKS(650));
                    }
                }
                accessory_audio_reset(true);
                exit_since = 0;
                redraw = have_frame;
                clear_border = true;
                continue;
            }
        } else exit_since = 0;
        paradise_adapter_buttons(&core, keys);
        if (s_accessory_clock_sync) paradise_adapter_clock(&core, (uint32_t)(now / 1000000));
        else h717_clock_rebase(core.machine);
        ACC_TIME_START(core_started);
        int core_result=paradise_adapter_step(&core, 4096u * s_time_warp);
        ACC_TIME_ADD(core_us,core_started);
        ACC_COUNT(calls);
        if (core_result) break;
        if (now >= next_audio) {
            s_accessory_buzzer_hz = h717_audio_frequency(core.machine, jade);
            next_audio = now + 8000;
        }
        if (paradise_adapter_frame(&core, frame) || redraw) {
            accessory_profile_frame(frame);
            have_frame = true;
            redraw = false;
            if (!accessory_draw_frame(frame, clear_border)) goto done;
            clear_border = false;
        }
        if (have_frame) accessory_border_tick();
        accessory_profile_report(false);
        vTaskDelay(1);
    }
done:
    loading_anim_stop();
    if(profile_active) accessory_profile_report(true);
    accessory_audio_reset(false);
    skin_shell_free();
    s_emu_running = false;
    s_quit_req = s_quick_key_req = s_care_key_req = false;
    s_medium_fb_valid = s_direct_strip_valid = false;
    if (display) s_accessory_menu_pending = true;
    paradise_adapter_destroy(&core);
    if (rom) fclose(rom);
    free(frame);
    if (failed) ESP_LOGE(TAG, "Paradise ROM, memory or guest error");
    if (power_off) s_power_req = true;
}
typedef struct { const char *path; SemaphoreHandle_t done; } ParaSimpleRun;
static void paradise_worker_simple(void *arg)
{
    ParaSimpleRun *r = arg;
    s_accessory_settings_task = xTaskGetCurrentTaskHandle();
    border_profile_begin(r->path);
    paradise_play(r->path);
    border_profile_end();
    s_accessory_settings_task = NULL;
    xSemaphoreGive(r->done);
    vTaskSuspend(NULL);
}
static void paradise_menu(void)
{
    static char paths[24][192], names[24][64];
    const char *labels[24];
    int n = paradise_find(paths, names);
    if (!n) return;
    for (int i = 0; i < n; ++i) labels[i] = names[i];
    const char *list_paths[24];
    for(int i=0;i<n;++i)list_paths[i]=paths[i];
    int selected = accessory_rom_list("\x02 PARADISE", labels, list_paths, n, 0);
    if (selected < 0 || selected >= n) return;
    ParaSimpleRun run = {.path = paths[selected], .done = xSemaphoreCreateBinary()};
    if (!run.done) return;
    TaskHandle_t task;
    if (xTaskCreatePinnedToCoreWithCaps(paradise_worker_simple, "paradise", 96 * 1024,
            &run, uxTaskPriorityGet(NULL) - 1, &task, xPortGetCoreID(),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        xSemaphoreTake(run.done, portMAX_DELAY);
        vTaskDeleteWithCaps(task);
        unsigned dirty = s_accessory_settings_dirty;
        s_accessory_settings_dirty = 0;
        if (dirty & 1) save_flag("bright", s_brightness);
        if (dirty & 2) save_flag("size", s_sharp ? 16 : s_size_q);
        if (dirty & 4) save_flag("colour", s_colour);
        if (dirty & 8) save_flag("lcdcol", s_lcd_colours);
        if (dirty & 16) save_flag("lcdfx", s_lcd_fx);
        if (dirty & 32) save_flag("pix_strength", s_filter_strength);
        if (dirty & 64) save_flag("sound", s_sound);
        if (dirty & 128) save_flag("corners", s_round_corners);
        if (dirty & 16384) save_flag("bordercol", s_border_ui_col);
        if (dirty & 256) save_flag("accsync", s_accessory_clock_sync);
        if (dirty & 512) save_flag("acctone", s_accessory_tone);
        if (dirty & 1024) save_flag("gclock", s_game_clock);
        if (dirty & 2048) { save_flag("batshow", s_battery_on); save_flag("bat_sk", s_bat_sk); save_flag("batpct", s_bat_pct_on); save_flag("baticon", s_bat_icon_on); }
        if (dirty & 4096) save_flag("bars", s_bars_on);
        if (dirty & 32768) save_flag("bordfx", s_border_fx);
        if (dirty & 8192) save_flag("bordink", s_border_ink);
    } else ESP_LOGE(TAG, "Cannot allocate Paradise task");
    vSemaphoreDelete(run.done);
}

static void accessory_family_status(int family,char *sub,size_t size)
{
    static char paradise_paths[24][192];
    const char *paths[24];
    int count;
    if(family==0) {
        count=paradise_find(paradise_paths,NULL);
        for(int i=0;i<count;++i)paths[i]=paradise_paths[i];
    } else count=family==1?pix_find(paths):smart_find(paths,NULL);
    time_t newest=0;
    bool played=false;
    char candidate[64];
    snprintf(sub,size,"NOT PLAYED YET\n");
    for(int i=0;i<count;++i) {
        time_t when;
        accessory_status(paths[i],family,candidate,sizeof candidate,&when);
        if(when>newest || (!played && strncmp(candidate,"NOT PLAYED YET",14))) { newest=when; played=true; snprintf(sub,size,"%s",candidate); }
    }
}
