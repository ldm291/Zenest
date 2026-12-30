#include "paradise_adapter.h"
#include <unistd.h>
#include <errno.h>

/* Accept the organised SD layout and the earlier root-level folder. */
static void paradise_prepare_folder(uint32_t id, const char *path)
{
    char game[9];
    snprintf(game, sizeof game, "%08lx", (unsigned long)id);
    prepare_save_folder("Paradise", game, path);
}
static int paradise_scan(char paths[][192], char names[][64], bool prepare)
{
    const char *dirs[] = {"/sdcard/roms/COLOUR TMGC/Paradise", "/sdcard/roms/Paradise", "/sdcard/Paradise"};
    static EXT_RAM_BSS_ATTR char seen[24][64];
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
            const uint32_t id = (uint32_t)magic[16] | ((uint32_t)magic[17] << 8) |
                                ((uint32_t)magic[18] << 16) | ((uint32_t)magic[19] << 24);
            if (prepare) paradise_prepare_folder(id, path);
            if (names) {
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
static int paradise_find(char paths[][192], char names[][64])
{
    return paradise_scan(paths, names, false);
}
static void prepare_accessory_folders(void)
{
    paradise_scan(NULL, NULL, true);
    const char *paths[2];
    int count = pix_find(paths);
    for (int i = 0; i < count; ++i) accessory_prepare_folder(paths[i], false);
    count = smart_find(paths, NULL);
    for (int i = 0; i < count; ++i) accessory_prepare_folder(paths[i], true);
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
/* The UI task owns the panel. The guest owns the machine and may replace
 * a queued image, but never the image being sent or the last presented one. */
typedef struct {
    const char *path;
    SemaphoreHandle_t wake, mutex, idle;
    uint16_t *queued, *drawing, *previous;
    bool ready, busy, full, finished, error, benchmark, baseline;
    unsigned submitted, presented, dropped;
    unsigned strips, full_strips;
    unsigned progress;
    bool loading;
    bool menu_pending, menu_finished, menu_has_frame, menu_restored;
    AccessoryAction menu_action;
    int64_t draw_us, start_us;
} ParaSimpleRun;

static void para_present(ParaSimpleRun *run)
{
    xSemaphoreTake(run->mutex, portMAX_DELAY);
    if (run->menu_pending) {
        run->menu_pending = false;
        const bool has_frame = run->menu_has_frame;
        xSemaphoreGive(run->mutex);
        const AccessoryAction action = accessory_quick_settings(NULL, false);
        const bool restored = action == ACCESSORY_RESUME && has_frame &&
                              accessory_draw_strips(run->previous, true, NULL);
        xSemaphoreTake(run->mutex, portMAX_DELAY);
        run->menu_action = action;
        run->menu_restored = restored;
        run->menu_finished = true;
        xSemaphoreGive(run->mutex);
        xSemaphoreGive(run->idle);
        return;
    }
    if (run->loading) {
        unsigned progress = run->progress;
        run->loading = false;
        run->busy = true;
        xSemaphoreGive(run->mutex);
        draw_loading(progress);
        xSemaphoreTake(run->mutex, portMAX_DELAY);
        run->busy = false;
        xSemaphoreGive(run->mutex);
        xSemaphoreGive(run->idle);
        return;
    }
    if (!run->ready) {
        xSemaphoreGive(run->mutex);
        return;
    }
    uint16_t *swap = run->drawing;
    run->drawing = run->queued;
    run->queued = swap;
    const bool full = run->full;
    run->ready = run->full = false;
    run->busy = true;
    xSemaphoreGive(run->mutex);

    int64_t start = esp_timer_get_time();
    unsigned strips = 0;
    bool ok = accessory_draw_counted(run->drawing, full, full ? NULL : run->previous, &strips, false);
    if (!ok) ESP_LOGE(TAG, "Paradise panel blit failed after %u frames", run->presented);
    if (ok) {
        accessory_border_tick();
    }
    int64_t end = esp_timer_get_time();
    xSemaphoreTake(run->mutex, portMAX_DELAY);
    run->draw_us += end - start;
    if (ok) {
        /* Keep ownership of the completed image without a 32 KiB copy. */
        uint16_t *old = run->previous;
        run->previous = run->drawing;
        run->drawing = old;
        run->strips += strips;
        run->full_strips += (s_area + 7) / 8;
        ++run->presented;
    } else {
        run->error = true;
        run->ready = false;
    }
    run->busy = false;
    xSemaphoreGive(run->mutex);
    xSemaphoreGive(run->idle);
}

/* Drain before screenshots, menu ownership changes, restart and teardown. */
static bool para_drain(ParaSimpleRun *run)
{
    for (;;) {
        xSemaphoreTake(run->mutex, portMAX_DELAY);
        bool idle = !run->busy && !run->ready && !run->loading;
        bool ok = !run->error;
        xSemaphoreGive(run->mutex);
        if (idle) return ok;
        xSemaphoreTake(run->idle, portMAX_DELAY);
    }
}

static AccessoryAction para_quick_settings(ParaSimpleRun *run, bool has_frame, bool *restored)
{
    xSemaphoreTake(run->mutex, portMAX_DELAY);
    run->menu_pending = true;
    run->menu_finished = false;
    run->menu_has_frame = has_frame;
    xSemaphoreGive(run->mutex);
    xSemaphoreGive(run->wake);
    for (;;) {
        xSemaphoreTake(run->mutex, portMAX_DELAY);
        const bool finished = run->menu_finished;
        const AccessoryAction action = run->menu_action;
        *restored = run->menu_restored;
        xSemaphoreGive(run->mutex);
        if (finished) return action;
        xSemaphoreTake(run->idle, portMAX_DELAY);
    }
}

static bool para_submit(ParaSimpleRun *run, ParadiseAdapter *core, bool redraw, bool full)
{
    xSemaphoreTake(run->mutex, portMAX_DELAY);
    bool ok = !run->error;
    bool fresh = ok && paradise_adapter_frame(core, run->queued);
    if (ok && (fresh || redraw)) {
        /* A redraw after a menu keeps the last displayed image. */
        if (!fresh && !run->ready) memcpy(run->queued, run->previous, 32768);
        if (run->ready) ++run->dropped;
        run->ready = true;
        run->full |= full;
        ++run->submitted;
        xSemaphoreGive(run->wake);
    }
    xSemaphoreGive(run->mutex);
    return ok;
}
static void paradise_play(ParaSimpleRun *run)
{
    const char *path = run->path;
    const bool test = run->benchmark;
    const int64_t opened = esp_timer_get_time();
    colour_workspace_release();

    FILE *rom = fopen(path, "rb");
    struct stat st;
    uint8_t header[64];
    ParadiseAdapter core = {0};

    char save[96], backup[96], pending[96];
    bool display = false, failed = true, power_off = false, profile_active = false;
    if (!rom || fstat(fileno(rom), &st) || st.st_size < 64 ||
        st.st_size > 12 * 1024 * 1024 || !paradise_read(rom, 0, header, 64) ||
        memcmp(header, "H717ROM1", 8)) goto done;
    uint32_t id = (uint32_t)header[16] | ((uint32_t)header[17] << 8) |
                  ((uint32_t)header[18] << 16) | ((uint32_t)header[19] << 24);
    paradise_save_path(id, ".sav", save, sizeof save, false);
    paradise_save_path(id, ".bak", backup, sizeof backup, false);
    if (!test && mkdir("/sdcard/saves", 0777) && errno != EEXIST) goto done;
    if (!test && mkdir("/sdcard/saves/Paradise", 0777) && errno != EEXIST) goto done;
    if (!paradise_adapter_create(&core, paradise_read, rom, (size_t)st.st_size)) goto done;
    FILE *sf = test ? NULL : fopen(save, "rb");
    if (!test && !sf && errno == ENOENT) sf = fopen(backup, "rb");
    if (sf) {
        long n = fseek(sf, 0, SEEK_END) == 0 ? ftell(sf) : -1;
        uint8_t *buf = n > 0 && n <= 1024 * 1024 ? heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        bool ok = buf && fseek(sf, 0, SEEK_SET) == 0 && fread(buf, 1, n, sf) == (size_t)n &&
                  paradise_adapter_restore_save(&core, buf, n);
        free(buf); fclose(sf);
        if (!ok) goto done;
    } else if (!test && errno != ENOENT) goto done;
    if (!test) {
        paradise_prepare_folder(id, path);
        paradise_save_path(id, ".sav", save, sizeof save, true);
        paradise_save_path(id, ".bak", backup, sizeof backup, true);
        paradise_save_path(id, ".tmp", pending, sizeof pending, true);
    }
#ifdef TAMANEST_PARA_AB
    if (test && !run->baseline) {
        if (!h717_pram_window_ab(core.machine, true)) {
            ESP_LOGE(TAG, "PARA_CACHE B unavailable");
            goto done;
        }
    }
#endif
    h717_log_execution(core.machine);
    const int64_t load_us = esp_timer_get_time() - opened;
    /* The initial dirty framebuffer only contains the reset colour. */

    s_time_warp = 1;
    accessory_audio_reset(true);
    if (test) {
        if (medium_shell_game()) menu_shell_prepare();
        if (esp_lv_adapter_set_dummy_draw(s_disp, true) != ESP_OK) goto done;
        display = true;
    }
    int64_t exit_since = 0;
    bool have_frame = false, redraw = false;
    bool clear_border = true;
    bool jade = strcasestr(path, "jade") != NULL;
    int64_t next_audio = 0;
    s_emu_running = true;
    accessory_profile_begin("Paradise");
    profile_active=true;
    bool capture_chord = false;
    int64_t slice_start = esp_timer_get_time();
    run->start_us = slice_start;
    H717Stats stats = {0};
    uint32_t last_frame = 0;
    unsigned last_keys = 0;
    int64_t key_time = 0;
    int64_t last_image = slice_start, first_complete = 0, last_report = slice_start;
    unsigned last_progress = 0;
    uint64_t last_cycles = 0, core_us = 0;
    pm_hold(s_pm_emu, true);
    ESP_LOGW(TAG, "PARA %s id=%08x core=%d load_us=%lld dma=%u", test ? (run->baseline ? "A" : "B") : "play",
             (unsigned)id, xPortGetCoreID(), (long long)load_us, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    while (true) {
        if (!test) keys_poll();
        unsigned keys = test ? (stats.cycles >= 2000000 && (stats.cycles - 2000000) % 4000000 < 800000 ? 2 : 0) : s_keys & 7;
        const bool capture = keys == 3;
        if (capture && !capture_chord && have_frame) {
            if (!para_drain(run)) goto done;
            accessory_screenshot(path, run->previous);
        }
        capture_chord = capture;
        if (capture) keys = 0;
        int64_t now = esp_timer_get_time();
        if (!test && (s_quit_req || (keys & 5) == 5)) {
            if (!para_drain(run)) goto done;
            s_quit_req = false;
            ESP_LOGI(TAG, "Save & Quit via shortcut");
            if (paradise_save_session(&core, save, backup, pending)) {
                save_label(save, path);
                failed = false;
                break;
            }
            ui_session_error("SESSION", "SAVE FAILED", "");
            do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
            redraw = have_frame; clear_border = true; continue;
        }
        if (!test && display && (keys == 4 || s_quick_key_req)) {
            if (!exit_since) exit_since = now;
            if (s_quick_key_req || now - exit_since >= MENU_HOLD_MS * 1000LL) {
                if (!para_drain(run)) goto done;
                s_quick_key_req = false;
                paradise_adapter_buttons(&core, 0);
                accessory_audio_reset(false);
                bool restored;
                const AccessoryAction action = para_quick_settings(run, have_frame, &restored);
                if (action != ACCESSORY_RESUME) {
                    if (paradise_save_session(&core, save, backup, pending)) {
                        save_label(save, path);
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
                            last_frame = 0;
                        } else {
                            power_off = action == ACCESSORY_POWER;
                            failed = false; break;
                        }
                    } else {
                        ui_session_error("SESSION", "SAVE FAILED", "");
                        vTaskDelay(pdMS_TO_TICKS(650));
                    }
                }
                accessory_audio_reset(true);
                exit_since = 0;
                redraw = have_frame && !restored;
                clear_border = !restored;
                continue;
            }
        } else exit_since = 0;
        if (!test && (keys & ~last_keys)) key_time = now;
        last_keys = keys;
        paradise_adapter_buttons(&core, keys);
        if (test) h717_clock_rebase(core.machine);
        else if (s_accessory_clock_sync) paradise_adapter_clock(&core, (uint32_t)(now / 1000000));
        else h717_clock_rebase(core.machine);
        ACC_TIME_START(core_started);
        const int64_t step_started = test ? esp_timer_get_time() : 0;
        int core_result=paradise_adapter_step(&core, 4096u * s_time_warp);
        ACC_TIME_ADD(core_us,core_started);
        if (test) core_us += esp_timer_get_time() - step_started;
        ACC_COUNT(calls);
        if (core_result) {
            xSemaphoreTake(run->mutex, portMAX_DELAY);
            unsigned strips = run->strips, full_strips = run->full_strips;
            int64_t draw_us = run->draw_us;
            xSemaphoreGive(run->mutex);
            ESP_LOGW(TAG, "PARA strips=%u full=%u draw_us=%lld", strips, full_strips, (long long)draw_us);
            h717_log_execution(core.machine);
            break;
        }
        if (!test && now >= next_audio) {
            s_accessory_buzzer_hz = h717_audio_frequency(core.machine, jade);
            next_audio = now + 8000;
        }
        h717_stats(core.machine, &stats);
        pm_hold(s_pm_emu, !stats.sleeping);
        const int64_t tick = esp_timer_get_time();
        const unsigned progress = h717_display_progress(core.machine);
        if (!display && progress > last_progress) {
            last_progress = progress;
            xSemaphoreTake(run->mutex, portMAX_DELAY);
            run->progress = progress;
            run->loading = true;
            xSemaphoreGive(run->mutex);
            xSemaphoreGive(run->wake);
        }
        if (tick - last_report >= 5000000) {
            ESP_LOGW(TAG, "PARA status cycles=%llu delta=%llu pc=%08x guest_frames=%u progress=%u sleep=%u sent=%u",
                     (unsigned long long)stats.cycles, (unsigned long long)(stats.cycles - last_cycles),
                     (unsigned)stats.pc, (unsigned)stats.frames, progress, (unsigned)stats.sleeping, run->submitted);
            xSemaphoreTake(run->mutex, portMAX_DELAY);
            unsigned strips = run->strips, full_strips = run->full_strips;
            int64_t draw_us = run->draw_us;
            xSemaphoreGive(run->mutex);
            ESP_LOGW(TAG, "PARA strips=%u full=%u draw_us=%lld", strips, full_strips, (long long)draw_us);
            h717_log_execution(core.machine);
            last_report = tick;
            last_cycles = stats.cycles;
        }
        if (!display && (progress == 100 || (progress && stats.sleeping))) {
            if (!para_drain(run)) goto done;
            s_load_t0 = 0;
            s_load_pet_on = false;
            if (medium_shell_game()) menu_shell_prepare(); else menu_shell_release();
            if (esp_lv_adapter_set_dummy_draw(s_disp, true) != ESP_OK) goto done;
            display = true;
        }
        if (display && (redraw || h717_frame_due(core.machine, last_frame, tick - last_image))) {
            unsigned submitted = run->submitted;
            if (!para_submit(run, &core, redraw, clear_border)) goto done;
            if (run->submitted != submitted) {
                if (key_time) {
                    ESP_LOGW(TAG, "PARA key_next_submit_us=%lld", (long long)(tick - key_time));
                    key_time = 0;
                }
                have_frame = true;
                clear_border = redraw = false;
                last_image = tick;
                last_frame = stats.frames;
            }
        }
        if (display && !first_complete && stats.frames) {
            if (!para_drain(run)) goto done;
            first_complete = esp_timer_get_time() - run->start_us;
            ESP_LOGW(TAG, "PARA first_complete_us=%lld cycles=%llu", (long long)first_complete,
                     (unsigned long long)stats.cycles);
        }
        if (test && (stats.cycles >= 65000000 || tick - run->start_us >= 115000000)) {
            if (!para_drain(run)) goto done;
            size_t size = paradise_adapter_save(&core, NULL, 0);
            uint8_t *data = size && size <= 1024 * 1024 ? heap_caps_malloc(size, MALLOC_CAP_SPIRAM) : NULL;
            uint8_t *copy = data ? heap_caps_malloc(size, MALLOC_CAP_SPIRAM) : NULL;
            bool saved = copy && paradise_adapter_save(&core, data, size) == size;
            int64_t wall = esp_timer_get_time() - run->start_us;
            ESP_LOGW(TAG, "PARA_CACHE %c core_us=%llu dispatches=%u dma_largest=%u",
                     run->baseline ? 'A' : 'B', (unsigned long long)core_us,
                     h717_pram_window_dispatches(core.machine),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
            paradise_adapter_destroy(&core);
            saved = saved && paradise_adapter_create(&core, paradise_read, rom, (size_t)st.st_size) &&
                    paradise_adapter_restore_save(&core, data, size) &&
                    paradise_adapter_save(&core, copy, size) == size && !memcmp(data, copy, size);
            free(copy);
            free(data);
            uint32_t hash = 2166136261u;
            for (unsigned i = 0; i < 16384; ++i) hash = (hash ^ run->previous[i]) * 16777619u;
            failed = !saved || stats.cycles < 65000000 || !first_complete;
            ESP_LOGW(TAG, "PARA_AB %s id=%08x ok=%d save=%d wall=%lld complete=%lld draw=%lld submit=%u shown=%u drop=%u cycles=%llu pc=%x hash=%08x",
                     run->baseline ? "A" : "B", (unsigned)id, !failed, saved, (long long)wall,
                     (long long)first_complete, (long long)run->draw_us, run->submitted, run->presented,
                     run->dropped, (unsigned long long)stats.cycles, (unsigned)stats.pc, (unsigned)hash);
            break;
        }
        if (para_should_yield(esp_timer_get_time() - slice_start, stats.sleeping)) {
            vTaskDelay(1);
            slice_start = esp_timer_get_time();
        }
    }
done:
    para_drain(run);
    pm_hold(s_pm_emu, false);
    if (!display) s_load_t0 = 0;
    if(profile_active) accessory_profile_report(true);
    accessory_audio_reset(false);
    skin_shell_free();
    s_emu_running = false;
    s_quit_req = s_quick_key_req = s_care_key_req = false;
    s_medium_fb_valid = s_direct_strip_valid = false;
    if (display) s_accessory_menu_pending = true;
    paradise_adapter_destroy(&core);
    if (rom) fclose(rom);

    if (failed) ESP_LOGE(TAG, "Paradise ROM, memory or guest error");
    if (power_off) s_power_req = true;
}
#ifdef H717_THUMB_BENCH
static void thumb_trial(ParaSimpleRun *run);
#endif
static void paradise_worker_simple(void *arg)
{
    ParaSimpleRun *r = arg;
    s_accessory_settings_task = xTaskGetCurrentTaskHandle();
#ifdef H717_THUMB_BENCH
    if (r->benchmark) thumb_trial(r);
    else
#endif
    paradise_play(r);
    s_accessory_settings_task = NULL;
    xSemaphoreTake(r->mutex, portMAX_DELAY);
    r->finished = true;
    xSemaphoreGive(r->mutex);
    xSemaphoreGive(r->wake);
    vTaskSuspend(NULL);
}
static bool para_launch(const char *path, bool benchmark, bool baseline)
{
    ParaSimpleRun run = {.path = path, .benchmark = benchmark, .baseline = baseline};
    run.wake = xSemaphoreCreateBinary();
    run.idle = xSemaphoreCreateBinary();
    run.mutex = xSemaphoreCreateMutex();
    run.queued = heap_caps_calloc(16384, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    run.drawing = heap_caps_malloc(32768, MALLOC_CAP_SPIRAM);
    run.previous = heap_caps_malloc(32768, MALLOC_CAP_SPIRAM);
    /* Draw loading on the UI owner. Do not run the shared animated loader
     * concurrently with the H717 worker on core 1. */
    if (!benchmark) {
        loading_anim_stop();
        rom_display_name(path, s_loading_name, sizeof s_loading_name);
        s_loading_tip = NULL;
        s_load_pet_on = false;
        draw_loading(0);
    }
    bool started = false;
    TaskHandle_t task;
    const bool ready = run.wake && run.idle && run.mutex && run.queued && run.drawing && run.previous;
#ifdef H717_V2_TRIAL
    extern unsigned h717_trial_mode;
    if (ready && benchmark && h717_trial_mode==7 &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)>=98304 &&
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA)>=65536) {
        started = xTaskCreatePinnedToCoreWithCaps(paradise_worker_simple, "paradise", 16*1024,
            &run, uxTaskPriorityGet(NULL)-1, &task, 1,
            MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)==pdPASS;
    }
#endif
    if (started || (ready &&
        xTaskCreatePinnedToCoreWithCaps(paradise_worker_simple, "paradise", 96 * 1024,
            &run, uxTaskPriorityGet(NULL) - 1, &task, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)) {
        started = true;
        for (;;) {
            xSemaphoreTake(run.wake, portMAX_DELAY);
            xSemaphoreTake(run.mutex, portMAX_DELAY);
            bool finished = run.finished;
            xSemaphoreGive(run.mutex);
            if (finished) break;
            para_present(&run);
        }
        while (eTaskGetState(task) != eSuspended) vTaskDelay(1);
        vTaskDeleteWithCaps(task);
    } else ESP_LOGE(TAG, "Cannot allocate Paradise task or frame buffers");
    free(run.queued);
    free(run.drawing);
    free(run.previous);
    if (run.wake) vSemaphoreDelete(run.wake);
    if (run.idle) vSemaphoreDelete(run.idle);
    if (run.mutex) vSemaphoreDelete(run.mutex);
    return started;
}

#ifdef TAMANEST_PARA_AB
static void para_accessory_check(bool smart)
{
    const char *paths[2];
    int n = smart ? smart_find(paths, NULL) : pix_find(paths);
    if (!n) {
        ESP_LOGW(TAG, "PARA_CHECK %s no ROM", smart ? "Smart" : "Pix");
        return;
    }
    uint16_t *frame = heap_caps_calloc(16384, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    bool ok = frame && (smart ? smart_session_open(paths[0]) : pix_session_open(paths[0], 12345));
    if (ok) ok = accessory_restore_session(paths[0], smart);
    unsigned count = 0;
    while (ok && count < 12) {
        int rc = smart ? smart_session_frame(0, frame) : pix_session_frame(0, frame);
        ok = rc == 0 && accessory_draw_frame(frame, count == 0);
        if (ok) ++count;
        vTaskDelay(1);
    }
    if (smart) smart_session_close(); else pix_session_close();
    free(frame);
    ESP_LOGW(TAG, "PARA_CHECK %s frames=%u ok=%d", smart ? "Smart" : "Pix", count, ok);
}

static void para_ab_run(void)
{
    static char paths[24][192];
    int n = paradise_find(paths, NULL);
    if (!n) { ESP_LOGW(TAG, "PARA_AB no ROM"); return; }
    unsigned selected = 0;
    for (int i = 0; i < n; ++i) if (strcasestr(paths[i], "glacier")) selected = i;
    ESP_LOGW(TAG, "PARA_AB start %s", paths[selected]);
    if (para_launch(paths[selected], true, true)) para_launch(paths[selected], true, false);
    para_accessory_check(false);
    para_accessory_check(true);
    ESP_LOGW(TAG, "PARA_AB end");
}
#endif

static void paradise_menu(void)
{
    static EXT_RAM_BSS_ATTR char paths[24][192], names[24][64];
    const char *labels[24];
    int n = paradise_find(paths, names);
    if (!n) return;
    for (int i = 0; i < n; ++i) labels[i] = names[i];
    const char *list_paths[24];
    for(int i=0;i<n;++i)list_paths[i]=paths[i];
    int selected = accessory_rom_list("\x02 PARADISE", labels, list_paths, n, 0);
    if (selected < 0 || selected >= n) return;
    accessory_visual_begin(paths[selected]);
    if (para_launch(paths[selected], false, false)) {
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
    }
    accessory_visual_end();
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
