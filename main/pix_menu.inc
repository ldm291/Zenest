#include "pix_session.h"
#include "pix_machine.h"
#include "smart_session.h"
#include "smart_touch.h"
#include "accessory_profile.h"

/* Read-only source paths. Pix flash changes remain in PSRAM for this session. */
/* Keep one row per supported ROM, regardless of its SD folder or case.
 * PIX_ROM_UNKNOWN is still rejected by the core when opening. */
static char pix_found[2][192], smart_found[2][192];
static int find_accessory(const char *const *dirs, size_t nd, bool smart, const char **paths)
{
    bool found[2] = {false, false};
    for (size_t d = 0; d < nd; ++d) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            const char *name = entry->d_name;
            int slot = -1;
            if (smart) {
                if (!strcasecmp(name, "TMGC_Smart_FW_RAW_[ENG].bin")) slot = 0;
                if (!strcasecmp(name, "TMGC_Smart_FW_SmacardVer_[ENG].bin")) slot = 1;
            } else {
                if (!strcasecmp(name, "pix_party.bin") || !strcasecmp(name, "fw_pix_party.BIN")) slot = 0;
                if (!strcasecmp(name, "pix_v3.bin") || !strcasecmp(name, "fw_pix_wave2_v3.BIN")) slot = 1;
            }
            if (slot < 0 || found[slot]) continue;
            char path[192]; struct stat st;
            int n = snprintf(path, sizeof path, "%s/%s", dirs[d], name);
            if (n < 0 || n >= sizeof path || stat(path, &st) ||
                st.st_size != (smart ? 0x1000000 : 0x800000)) continue;
            snprintf(smart ? smart_found[slot] : pix_found[slot], 192, "%s", path);
            found[slot] = true;
        }
        closedir(dir);
    }
    int count = 0;
    for (int i = 0; i < 2; ++i) if (found[i]) {
        if (paths) paths[count] = smart ? smart_found[i] : pix_found[i];
        ++count;
    }
    return count;
}
static int pix_find(const char **paths)
{
    const char *const dirs[] = {"/sdcard/roms/COLOUR TMGC/Pix", "/sdcard/roms/Pix", "/sdcard/Pix", "/sdcard/roms", "/sdcard"};
    return find_accessory(dirs, sizeof dirs / sizeof dirs[0], false, paths);
}
static int pix_rom_count(void) { return pix_find(NULL); }

static bool accessory_screenshot(const char *path, const uint16_t *frame)
{
    if (!frame) return false;
    if (!s_shot) s_shot = heap_caps_malloc(128 * 128 * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!s_shot) return false;
    memcpy(s_shot, frame, 128 * 128 * sizeof(uint16_t));
    s_shot_ok = true;
    s_shot_bgr = s_shot_inv = false;
    char old_name[sizeof s_game_file], name[96];
    memcpy(old_name, s_game_file, sizeof old_name);
    const char *base = strrchr(path, '/');
    snprintf(s_game_file, sizeof s_game_file, "%s", base ? base + 1 : path);
    bool ok = shot_save(name, sizeof name);
    memcpy(s_game_file, old_name, sizeof old_name);
    s_shot_ok = false;
    return ok;
}

typedef enum { ACCESSORY_RESUME, ACCESSORY_QUIT, ACCESSORY_POWER, ACCESSORY_RESTART } AccessoryAction;

static void accessory_game_menu(void)
{
    int selected = 0;
    static const char *const tones[]={"ORIGINAL","FILTERED","ENHANCED"};
    for (;;) {
        char sound[24], speed[24], clock[24], tone[24], value[12];
        snprintf(value, sizeof value, "%d%%", s_sound);
        list_item(sound, sizeof sound, IC_SOUND " SOUND", s_sound ? value : "OFF");
        snprintf(value, sizeof value, "X%d", s_time_warp);
        list_item(speed, sizeof speed, IC_SPEED " GAME SPEED", value);
        list_item(clock,sizeof clock,IC_CLOCK " CLOCK SYNC",s_accessory_clock_sync?"ON":"OFF");
        list_item(tone,sizeof tone,IC_AUDIO " TONE",tones[s_accessory_tone]);
        const char *items[] = {sound, speed, clock, tone};
        selected = run_list(IC_EXTRAS " GAME", items, 4, selected);
        if (selected < 0) return;
        if (selected == 0) sound_edit();
        else if (selected == 1) s_time_warp = s_time_warp >= 8 ? 1 : s_time_warp * 2;
        else if (selected == 2) { s_accessory_clock_sync=!s_accessory_clock_sync; save_flag("accsync",s_accessory_clock_sync); }
        else {
            int r=run_list(IC_AUDIO " TONE",tones,3,s_accessory_tone);
            if(r>=0) { s_accessory_tone=r; save_flag("acctone",r); }
        }
    }
}

static __attribute__((noinline, optimize("Os"))) void accessory_loading(const char *path)
{
    rom_display_name(path, s_loading_name, sizeof s_loading_name);
    s_loading_tip = NULL;
    loading_begin();
    loading_step(0, 80);
}

static void accessory_save_path(const char *path, bool smart, char *out, size_t n);

/* The frame worker has joined before the menu opens. Never infer pet data from filenames. */
static void accessory_status_readonly(const char *path, bool smart)
{
    char save[256], pet[32];
    struct stat st;
    accessory_save_path(path, smart, save, sizeof save);
    const char *model = "SMART 16 MB";
    const char *status = "PET DATA UNAVAILABLE";
    if (!smart) {
        int version = pix_rom();
        model = version == PIX_ROM_PARTY ? "PIX PARTY" : version == PIX_ROM_V3 ? "PIX V3" : "PIX";
        uint16_t id;
        uint8_t stage;
        if (pix_session_pet_stage(&id, &stage)) {
            snprintf(pet, sizeof pet, "ID %u  STAGE %u", (unsigned)id, (unsigned)stage);
            status = pet;
        }
    }
    const char *items[] = { model, status, !stat(save, &st) && st.st_size > 0 ? "SAVE FILE FOUND" : "NO SAVE FOUND" };
    run_list("EZTOOLS / STATUS", items, 3, 0);
}

static bool accessory_visual_active;
static int accessory_shell_flags[sizeof GFLAG / sizeof GFLAG[0]];
static int accessory_previous_bar_game;
static uint32_t accessory_previous_flags_key;
static char accessory_previous_game[sizeof s_game_file];

static void accessory_visual_begin(const char *path)
{
    memcpy(accessory_previous_game, s_game_file, sizeof s_game_file);
    const char *base = strrchr(path, '/');
    snprintf(s_game_file, sizeof s_game_file, "%s", base ? base + 1 : path);
    game_flags_defaults();
    for (unsigned i = 0; i < sizeof GFLAG / sizeof GFLAG[0]; ++i)
        accessory_shell_flags[i] = GFLAG[i].b ? *GFLAG[i].b : *GFLAG[i].i;
    accessory_previous_flags_key = s_gflag_fnv;
    border_profile_begin(path);
    accessory_previous_bar_game = s_bar_game;
    s_bar_game = 0;
    pic_game_load(s_game_file);
    game_flags_read(s_game_file, true);
    s_shell_rom_col = s_border_ui_col;
    skin_shell_prepare(s_game_file, 1);
    shell_style_load(s_game_file);
    accessory_visual_active = true;
}

static void accessory_visual_end(void)
{
    skin_shell_free();
    pic_game_end();
    for (unsigned i = 0; i < sizeof GFLAG / sizeof GFLAG[0]; ++i) {
        if (GFLAG[i].b) *GFLAG[i].b = accessory_shell_flags[i] != 0;
        else *GFLAG[i].i = accessory_shell_flags[i];
    }
    s_bar_game = accessory_previous_bar_game;
    s_gflag_fnv = accessory_previous_flags_key;
    border_profile_end();
    memcpy(s_game_file, accessory_previous_game, sizeof s_game_file);
    accessory_visual_active = false;
}

static AccessoryAction accessory_quick_settings(const char *path, bool smart)
{
    const bool was_quick = s_in_quick, was_direct = s_vlcd_direct;
    s_in_quick = true;
    s_vlcd_direct = true;
    s_game_shell_preview = true;
    s_direct_strip_valid = s_medium_fb_valid = false;
    do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
    int selected = 0;
    AccessoryAction action = ACCESSORY_RESUME;
    for (;;) {
        const char *items[] = { IC_SUN " LIGHT >", IC_EXTRAS " GAME >", IC_EXTRAS " OTHERS >", IC_EXTRAS " EZTOOLS / STATUS" };
        selected = run_list(IC_QUICK " QUICK MENU", items, path ? 4 : 3, selected);
        if (selected < 0) break;
        if (selected == 3) accessory_status_readonly(path, smart);
        else if (selected == 0) brightness_edit();
        else if (selected == 1) accessory_game_menu();
        else {
            static const char *const other[] = {
                IC_SCREEN " PICTURE >", IC_SHELL " SHELL >", IC_POWER " SESSION >"
            };
            int current = 0;
            while ((current = run_list(IC_EXTRAS " OTHERS", other, 3, current)) >= 0) {
                if (current == 0) screen_menu(true);
                else if (current == 1) border_menu();
                else {
                    const int choice = quick_session_pick();
                    if (choice < 0) continue;
                    action = choice == SESSION_QUIT ? ACCESSORY_QUIT :
                             choice == SESSION_OFF ? ACCESSORY_POWER : ACCESSORY_RESTART;
                    break;
                }
            }
            if (action != ACCESSORY_RESUME) break;
        }
    }
    do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
    shell_menu_preview_end();
    s_vlcd_direct = was_direct;
    s_in_quick = was_quick;
    return action;
}

/* Scale exactly to the selected square and leave the surrounding AMOLED black. */
#include "para_damage.h"
#ifdef TAMANEST_GAMEPLAY_BENCH
static const uint16_t *para_previous;
#endif
/* 384px viewport: exactly three panel pixels per source pixel. */
static void accessory_matrix_row(uint16_t *out, const uint16_t *src, bool colours,
                                 bool edge_y, unsigned first, unsigned last)
{
    for (unsigned col = first; col < last; ++col) {
        uint16_t value = colours ? s_col_lut[src[col]] : src[col];
        uint16_t body = edge_y ? r02_lcd_mask(value, 0, 1, 2, s_filter_strength) : value;
        uint16_t edge = r02_lcd_mask(value, 1, edge_y, 2, s_filter_strength);
        out[0] = out[1] = __builtin_bswap16(body);
        out[2] = __builtin_bswap16(edge);
        out += 3;
    }
}

/* UI task only. Preserve a debounced A tap until the next Pix step. */
static int64_t pix_a_pending;
static void pix_poll_input(void)
{
    keys_poll();
    if ((s_keys & 7) == PIX_BUTTON_A && !(s_keys_prev & PIX_BUTTON_A))
        pix_a_pending = esp_timer_get_time();
}

static SmartTouch smart_touch;
static int64_t smart_sample_us;

static void smart_poll_input(void)
{
    keys_poll();
    int64_t now = esp_timer_get_time();
    if (now - smart_sample_us < 12000) return;
    smart_sample_us = now;
    int x, y;
    bool down = touch_panel(&x, &y);
    uint8_t mask = down ? smart_touch_mask(x, y, s_ax, s_area) : 0;
    if (mask && mask != smart_touch.active && !smart_touch.blocked)
        ESP_LOGI(TAG, "SMART touch x=%d y=%d mask=%u", x, y, (unsigned)mask);
    smart_touch_sample(&smart_touch, mask, down);
}

static bool accessory_draw_counted(const uint16_t *frame, bool clear_border,
                                  const uint16_t *previous, unsigned *strips, bool poll_pix)
{
    const int area = s_area, start = s_ax, end = start + area;
    if (clear_border) {
        if (!accessory_visual_active) s_bezel_col = area <= 384 ? s_border_ui_col : 0;
        if (!game_border_restore()) return false;
    }
    const bool colours = colour_fx_on() && s_col_lut;
    const int filter = area > 128 ? s_pixel_filter : 0;
    const bool grid = colours && s_grid_lut && s_lcd_fx == FX_GRID;
    for (int y = start; y < end; ) {
        int bottom = y + 8 < end ? y + 8 : end;
        if (!clear_border && para_strip_same(previous, frame,
                s_srcx[y-start], s_srcx[bottom-start-1])) {
            y = bottom;
            continue;
        }
        /* Preserve 8-row damage granularity. Batch two consecutive dirty
         * strips in one DMA transfer only when the existing buffer fits. */
        if (strips && area <= 384 && bottom + 8 <= end &&
            (clear_border || !para_strip_same(previous, frame,
                s_srcx[bottom-start], s_srcx[bottom-start+7]))) {
            bottom += 8;
        }
        int left = start, right = end;
        /* A Pix matrix row expands every source pixel to three columns.
         * Use aligned 8-pixel groups and keep corner rows on the full path. */
        if (poll_pix && previous && !clear_border && area == 384 && filter == 2 &&
            (!s_round_corners || (y-start >= 27 && end-bottom >= 27))) {
            unsigned first = 128, last = 0;
            for (unsigned sy = s_srcx[y-start]; sy <= s_srcx[bottom-start-1]; ++sy) {
                const uint16_t *a = previous + 128 * sy;
                const uint16_t *b = frame + 128 * sy;
                unsigned lo = 0, hi = 128;
                while (lo < hi && !memcmp(a + lo, b + lo, 16)) lo += 8;
                if (lo == hi) continue;
                while (hi > lo && !memcmp(a + hi - 8, b + hi - 8, 16)) hi -= 8;
                if (lo < first) first = lo;
                if (hi > last) last = hi;
            }
            if (first < last) {
                left = start + 3 * first;
                right = start + 3 * last;
            }
        }
        ACC_TIME_START(scale_started);
        for (int row = y; row < bottom; ++row) {
            const int sy = s_srcx[row - start];
            const uint16_t *src = frame + sy * 128;
            if (area == 384 && filter == 2) {
                const bool edge_y = row - start + 1 == s_pstart[sy + 1];
                const int width = right - left;
                uint16_t *out = s_strip + (row-y)*width;
                if (!edge_y && row > y && s_srcx[row-start-1] == sy &&
                    (!s_round_corners || (row-start >= 27 && end-row > 27))) {
                    memcpy(out, out-width, width * sizeof(*out));
                } else {
                    accessory_matrix_row(out, src, colours, edge_y,
                                         (left-start)/3, (right-start)/3);
                    if (width == area) rounded_game_row(out, row, start, end, start, area);
                }
                continue;
            }
            /* Reuse the scaled row only when neither the filter nor the
             * rounded corners can make it depend on the panel row. */
            if (previous && !filter && !grid && !s_round_corners &&
                row > y && s_srcx[row-start-1] == sy) {
                memcpy(s_strip + (row-y)*area, s_strip + (row-y-1)*area, area * 2);
                continue;
            }
            for (int x = 0; x < area; ++x) {
                const int sx = s_srcx[x];
                uint16_t pixel = src[sx];
                if (colours) pixel = s_col_lut[pixel];
                if (filter == 1) {
                    if (x == s_pstart[sx] || x + 1 == s_pstart[sx + 1])
                        pixel = r02_lcd_mask(pixel, x == s_pstart[sx], 0, 1, s_filter_strength);
                } else if (filter == 2) {
                    pixel = r02_lcd_mask(pixel, x + 1 == s_pstart[sx + 1],
                                       row - start + 1 == s_pstart[sy + 1], 2, s_filter_strength);
                } else if (grid && (s_edge[x] || s_edge[row - start])) {
                    pixel = s_grid_lut[src[sx]];
                }
                s_strip[(row-y)*area+x] = __builtin_bswap16(pixel);
            }
            rounded_game_row(s_strip + (row-y)*area, row, start, end, start, area);
        }
        ACC_TIME_ADD(scale_us,scale_started);
        ACC_TIME_START(blit_started);
        if (esp_lv_adapter_dummy_draw_blit(s_disp, left, y, right, bottom, s_strip, true) != ESP_OK)
            return false;
        ACC_TIME_ADD(qspi_us,blit_started);
        ACC_COUNT(transfers);
        if (strips) *strips += (bottom - y + 7) / 8;
        y = bottom;
        if (poll_pix) pix_poll_input();
        else if (s_smart_touch && strips) smart_poll_input();
    }
    return true;
}

static bool accessory_draw_strips(const uint16_t *frame, bool clear_border, const uint16_t *previous)
{
    return accessory_draw_counted(frame, clear_border, previous, NULL, false);
}

static bool accessory_draw_frame(const uint16_t *frame, bool clear_border)
{
#ifdef TAMANEST_GAMEPLAY_BENCH
    return accessory_draw_strips(frame, clear_border, para_previous);
#else
    return accessory_draw_strips(frame, clear_border, NULL);
#endif
}

static void accessory_border_tick(void)
{
    static int64_t last;
    int64_t now=esp_timer_get_time();
    if (s_area > 384 || now-last < 1000000) return;
    last=now;
    if(clock_shown()) game_clock_draw();
    if(battery_shown()) battery_draw();
}

/* The original ROM path identifies the save. Existing saves are retained on failure. */
static bool save_or_backup_exists(const char *path, const char *suffix)
{
    struct stat st;
    if (stat(path, &st) == 0 || errno != ENOENT) return true;
    char backup[168];
    snprintf(backup, sizeof backup, "%s%s", path, suffix);
    return stat(backup, &st) == 0 || errno != ENOENT;
}
static uint32_t accessory_save_key(const char *path, char game[48])
{
    uint32_t hash = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
        hash = (hash ^ *p) * 16777619u;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    int length = dot ? (int)(dot - base) : (int)strlen(base);
    snprintf(game, 48, "%.*s-%08lx", length > 36 ? 36 : length, base, (unsigned long)hash);
    return hash;
}
static void accessory_prepare_folder(const char *path, bool smart)
{
    char game[48];
    accessory_save_key(path, game);
    prepare_save_folder(smart ? "Smart" : "Pix", game, path);
}
static void accessory_save_path_mode(const char *path, bool smart, char *out, size_t n, bool write)
{
    const char *group = smart ? "Smart" : "Pix";
    char game[48];
    const uint32_t hash = accessory_save_key(path, game);
    if (grouped_save_path(out, n, group, game, ".sav", write) &&
        (write || save_or_backup_exists(out, ".bak"))) return;
    snprintf(out, n, "/sdcard/saves/%s/%08lx.sav", group, (unsigned long)hash);
}
static void accessory_save_path(const char *path, bool smart, char *out, size_t n)
{
    accessory_save_path_mode(path, smart, out, n, false);
}
static void paradise_save_path(uint32_t id, const char *ext, char *out, size_t n, bool write)
{
    char game[9], state[96];
    snprintf(game, sizeof game, "%08lx", (unsigned long)id);
    if (grouped_save_path(state, sizeof state, "Paradise", game, ".sav", write)) {
        struct stat st;
        const bool have_state = stat(state, &st) == 0 || errno != ENOENT;
        if (grouped_save_path(out, n, "Paradise", game, ".bak", false) &&
            (write || have_state || stat(out, &st) == 0 || errno != ENOENT) &&
            grouped_save_path(out, n, "Paradise", game, ext, false)) return;
    }
    snprintf(out, n, "/sdcard/saves/Paradise/%s%s", game, ext);
}

typedef struct {
    char magic[4];
    uint32_t save_size;
    int64_t save_time;
    uint16_t id;
    uint8_t stage;
    uint8_t reserved;
} AccessoryStage;

static void accessory_stage_save(const char *save)
{
    char path[104], temp[108];
    snprintf(path,sizeof path,"%s",save);
    char *ext=strrchr(path,'.');
    if(!ext)return;
    strcpy(ext,".stg");
    snprintf(temp,sizeof temp,"%s",path);
    strcpy(strrchr(temp,'.'),".sgt");
    struct stat st;
    AccessoryStage meta={.magic={'P','S','T','1'}};
    if(stat(save,&st) || !pix_session_pet_stage(&meta.id,&meta.stage)) return;
    meta.save_size=(uint32_t)st.st_size; meta.save_time=st.st_mtime;
    FILE *f=fopen(temp,"wb");
    if(!f)return;
    bool ok=fwrite(&meta,1,sizeof meta,f)==sizeof meta && fflush(f)==0 && fsync(fileno(f))==0;
    if(fclose(f))ok=false;
    if(ok) rename(temp,path);
}

static bool accessory_stage_load(const char *save, const struct stat *st, AccessoryStage *meta)
{
    char path[104];
    snprintf(path,sizeof path,"%s",save);
    char *ext=strrchr(path,'.');
    if(!ext || strcmp(ext,".sav"))return false;
    strcpy(ext,".stg");
    FILE *f=fopen(path,"rb");
    if(!f)return false;
    bool ok=fread(meta,1,sizeof *meta,f)==sizeof *meta;
    fclose(f);
    return ok && !memcmp(meta->magic,"PST1",4) && meta->save_size==(uint32_t)st->st_size &&
           meta->save_time==st->st_mtime && meta->stage>=1 && meta->stage<=4;
}

static bool accessory_save_session(const char *path, bool smart)
{
    char save[96], temp[100], backup[100];
    accessory_save_path_mode(path, smart, save, sizeof save, true);
    snprintf(temp, sizeof temp, "%s.tmp", save);
    snprintf(backup, sizeof backup, "%s.bak", save);
    if (mkdir("/sdcard/saves", 0777) && errno != EEXIST) return false;
    if (mkdir(smart ? "/sdcard/saves/Smart" : "/sdcard/saves/Pix", 0777) && errno != EEXIST) return false;
    FILE *f = fopen(temp, "wb");
    if (!f) return false;
    bool ok = fwrite("TNAS001", 1, 8, f) == 8 &&
              (smart ? smart_session_save(f) : pix_session_save(f)) &&
              fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f)) ok = false;
    if (!ok) return false;
    struct stat st;
    if (stat(save, &st) == 0) {
        if (unlink(backup) && errno != ENOENT) return false;
        if (rename(save, backup)) return false;
    } else if (errno != ENOENT) return false;
    if (rename(temp, save)) return false;
    save_label(save, path);
    if (!smart) accessory_stage_save(save);
    return true;
}

static bool accessory_restore_session(const char *path, bool smart)
{
    char save[96], backup[100], magic[8];
    accessory_save_path(path, smart, save, sizeof save);
    snprintf(backup, sizeof backup, "%s.bak", save);
    FILE *f = fopen(save, "rb");
    if (!f && errno == ENOENT) f = fopen(backup, "rb");
    if (!f) return errno == ENOENT;
    bool ok = fread(magic, 1, sizeof magic, f) == sizeof magic &&
              !memcmp(magic, "TNAS001", sizeof magic) &&
              (smart ? smart_session_restore(f) : pix_session_restore(f));
    fclose(f);
    return ok;
}

/* One outstanding accessory step. The worker only owns guest state and the
 * back buffer until done. Input, audio, menu and panel stay on the UI task. */
typedef struct {
    TaskHandle_t task;
    SemaphoreHandle_t ready;
    uint16_t *back;
    unsigned buttons;
    int result;
    bool stop, smart;
    int cpu_core;
    int64_t step_us;
} AccessoryRunner;

static void accessory_cpu_task(void *arg)
{
    AccessoryRunner *runner = arg;
    runner->cpu_core = xPortGetCoreID();
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (runner->stop) break;
        int64_t begin = esp_timer_get_time();
        runner->result = runner->smart ? smart_session_frame(runner->buttons, runner->back)
                                       : pix_session_frame(runner->buttons, runner->back);
        runner->step_us = esp_timer_get_time() - begin;
        xSemaphoreGive(runner->ready);
    }
    vTaskSuspend(NULL);
}

static __attribute__((unused)) void accessory_runner_start(AccessoryRunner *runner)
{
    runner->back = heap_caps_calloc(16384, sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    runner->ready = xSemaphoreCreateBinary();
    if (!runner->back || !runner->ready ||
        xTaskCreatePinnedToCoreWithCaps(accessory_cpu_task, runner->smart ? "smart_cpu" : "pix_cpu", 32768, runner, 5,
                                      &runner->task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        runner->task = NULL;
        free(runner->back);
        runner->back = NULL;
        if (runner->ready) vSemaphoreDelete(runner->ready);
        runner->ready = NULL;
    }
}

static void accessory_runner_stop(AccessoryRunner *runner)
{
    if (!runner->task) return;
    runner->stop = true;
    xTaskNotifyGive(runner->task);
    while (eTaskGetState(runner->task) != eSuspended) vTaskDelay(1);
    vTaskDeleteWithCaps(runner->task);
    vSemaphoreDelete(runner->ready);
    free(runner->back);
}

#ifdef PIX_FULL_TRIAL
static unsigned px_mode, px_round;
#endif
static void accessory_play(const char *path, bool smart)
{
    colour_workspace_release();
    accessory_loading(path);
#ifdef PIX_FULL_TRIAL
#ifdef PIX_UMULL_TRIAL
    extern void pix_dispatch_metrics(uint64_t *);
    uint64_t px_before[10],px_after[10];
#ifdef PIX_BRANCH_TRIAL
    static struct { uint32_t us,hash; unsigned step; } px_frames[180];
    uint32_t px_key_at=0;
#endif
#endif
    unsigned px_steps=0;
    const int64_t px_seconds=12345;
#endif
    uint16_t *frame = heap_caps_calloc(128 * 128, sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#ifdef PIX_FULL_TRIAL
    if (!frame || !(smart ? smart_session_open(path) : pix_session_open(path, px_seconds))) {
#else
    if (!frame || !(smart ? smart_session_open(path) : pix_session_open(path, (int64_t)time(NULL)))) {
#endif
        loading_anim_stop();
        free(frame);
        ui_session_error(smart ? "SMART" : "PIX", "ROM OR RAM ERROR", "C:BACK");
        while (!(keys_poll() & 4)) vTaskDelay(pdMS_TO_TICKS(10));
        return;
    }
    accessory_prepare_folder(path, smart);
    if (!accessory_restore_session(path, smart)) {
        if (smart) smart_session_close(); else pix_session_close();
        loading_anim_stop();
        free(frame);
        ui_session_error("SESSION", "SAVE LOAD FAILED", "");
        while (!(keys_poll() & 4)) vTaskDelay(1);
        return;
    }
    loading_finish();
    if (smart) {
        s_smart_touch = s_touch_game = true;
        touch_enable(true);
    }
    esp_lv_adapter_set_dummy_draw(s_disp, true);
    int64_t exit_since = 0;
    TickType_t next = xTaskGetTickCount();
    bool clear_border = true;
    if (medium_shell_game()) menu_shell_prepare();
    s_time_warp = 1;
    s_emu_running = true;
    accessory_profile_begin(smart?"Smart":"Pix");
    accessory_audio_reset(true);
    bool power_off = false;
    int64_t next_clock_sync = 0;
    smart_touch = (SmartTouch){0};
    smart_sample_us = 0;
    AccessoryRunner runner = {.smart = smart};
#if defined(TAMANEST_PIX_DUAL)
    accessory_runner_start(&runner);
#endif
    uint16_t *last_sent = NULL;
#if defined(TAMANEST_PIX_DUAL)
    last_sent = heap_caps_malloc(32768, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    unsigned strips = 0, full_strips = 0;
    unsigned last_buttons = 0;
    int64_t key_us = 0, queued_key_us = 0;
    unsigned key_id = 0, queued_key_id = 0;
    bool queued_picture = false;
    bool prev_cycles_logged = false;
    unsigned pix_phase = 0, steps = 0, submitted = 0, overlaps = 0;
    int64_t window_start = esp_timer_get_time(), guest_us = 0, screen_us = 0, join_us = 0;
    uint64_t prev_cycles = smart ? 0 : pix_stat(PIX_STAT_CYCLES);
    ESP_LOGW(TAG, "%s start ui=%d worker=%d heap=%u dma=%u", smart ? "SMART" : "PIX",
        xPortGetCoreID(), runner.task != NULL, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
#ifdef PIX_FULL_TRIAL
    int64_t px_start=esp_timer_get_time(), px_clock=smart?0:pix_clock();
#ifdef PIX_UMULL_TRIAL
    pix_dispatch_metrics(px_before);
    uint64_t dropped_start=pix_stat(PIX_STAT_AUDIO_DROPPED);
#endif
    uint64_t px_sent=0,px_worker=0;
    uint32_t px_hash=2166136261u;
#endif
    bool capture_chord = false, have_frame = false;
    pix_a_pending = 0;
    while (1) {
        if (smart) smart_poll_input(); else pix_poll_input();
        unsigned keys = s_keys & 7;
        if (!smart && !keys && pix_a_pending) keys = PIX_BUTTON_A;
#ifdef PIX_FULL_TRIAL
        if (!smart) {
            if (px_steps==180) break;
#ifdef PIX_SAMPLE
            extern void pix_sample_phase(unsigned);
            if (!px_steps || px_steps==9 || px_steps==32)
                pix_sample_phase(px_steps==0 ? 0 : px_steps==9 ? 1 : 2);
#endif
            keys=px_steps%42>=9 && px_steps%42<15 ? PIX_BUTTON_A : 0;
#ifdef PIX_BRANCH_TRIAL
            if (!px_round) keys=0;
            if (px_steps==9) px_key_at=esp_timer_get_time()-px_start;
#endif
            ++px_steps;
        }
#endif
        const bool capture = smart && keys == 3;
        if (capture && !capture_chord && have_frame)
            accessory_screenshot(path, frame);
        capture_chord = capture;
        if (capture) keys = 0;
        int64_t now = esp_timer_get_time();
        if (s_quit_req || (keys & 5) == 5) {
            s_quit_req = false;
            ESP_LOGI(TAG, "Save & Quit via shortcut");
            if (accessory_save_session(path, smart)) break;
            ui_session_error("SESSION", "SAVE FAILED", "");
            queued_picture = false;
            pix_a_pending = 0;
            key_us = queued_key_us = 0;
            clear_border = true; /* SAVE FAILED replaced the game viewport. */
            do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
            next = xTaskGetTickCount();
            continue;
        }
        if (keys == 4 || s_quick_key_req) {
            if (!exit_since) exit_since = now;
            if (s_quick_key_req || now - exit_since >= MENU_HOLD_MS * 1000LL) {
                s_quick_key_req = false;
                accessory_audio_reset(false);
                AccessoryAction action = accessory_quick_settings(path, smart);
                smart_touch = (SmartTouch){.blocked = smart};
                if (action != ACCESSORY_RESUME) {
                    if (accessory_save_session(path, smart)) {
                        if (action == ACCESSORY_RESTART) {
                            if (!(smart ? smart_session_restart() : pix_session_restart())) break;
                            memset(frame, 0, 128 * 128 * sizeof(*frame));
                        } else {
                            power_off = action == ACCESSORY_POWER;
                            break;
                        }
                    } else {
                        ui_session_error("SESSION", "SAVE FAILED", "");
                        vTaskDelay(pdMS_TO_TICKS(650));
                    }
                }
                accessory_audio_reset(true);
                queued_picture = false;
                pix_a_pending = 0;
                key_us = queued_key_us = 0;
                clear_border = true;
                if (action == ACCESSORY_RESUME && have_frame &&
                    accessory_draw_counted(frame, true, NULL, &strips, false)) {
                    if (last_sent) memcpy(last_sent, frame, 32768);
                    clear_border = false;
                }
                exit_since = 0;
                next = xTaskGetTickCount();
                continue;
            }
        } else exit_since = 0;
        if (smart) smart_session_clock_sync(s_accessory_clock_sync);
#ifndef PIX_FULL_TRIAL
        else if (s_accessory_clock_sync && now >= next_clock_sync) {
            uint32_t seconds;
            if (shared_time(&seconds)) {
                pix_session_clock_sync(seconds);
            }
            next_clock_sync = now + 60000000;
        } else if (!s_accessory_clock_sync) next_clock_sync = 0;
#else
        (void)next_clock_sync;
#endif
        unsigned buttons = keys;
        if ((keys & 3) == 3) buttons = 8; /* A+B: shutter */
        if (smart) {
            buttons = ((keys & 1) ? 8 : 0) | ((keys & 2) ? 16 : 0) | ((keys & 4) ? 1 : 0);
        }
        if (smart) buttons |= smart_touch_take(&smart_touch);
        if (!smart && (buttons & ~last_buttons & (PIX_BUTTON_A | PIX_BUTTON_B))) {
            key_id = buttons & PIX_BUTTON_A ? PIX_BUTTON_A : PIX_BUTTON_B;
            key_us = key_id == PIX_BUTTON_A && pix_a_pending ? pix_a_pending : esp_timer_get_time();
        }
        pix_a_pending = 0;
        last_buttons = buttons;
        ACC_TIME_START(core_started);
        int result;
        if (runner.task) {
            runner.buttons = buttons;
            xTaskNotifyGive(runner.task);
            /* Do not hold the display bus or a session mutex while joining. */
            bool drawn = true;
            if (queued_picture) {
                int64_t draw_start = esp_timer_get_time();
                drawn = accessory_draw_counted(frame, false, last_sent, &strips, !smart);
                if (drawn && last_sent) memcpy(last_sent, frame, 32768);
                full_strips += (s_area + 7) / 8;
                screen_us += esp_timer_get_time() - draw_start;
                ++submitted;
                ++overlaps;
                if (drawn && queued_key_us) {
                    ESP_LOGW(TAG, "PIX %c next_submit_us=%llu", queued_key_id == PIX_BUTTON_A ? 'A' : 'B',
                             (unsigned long long)(esp_timer_get_time()-queued_key_us));
                    queued_key_us = 0;
                }
            }
            queued_picture = false;
            int64_t join_start = esp_timer_get_time();
            /* Debounce while the worker is busy, including short taps
             * that would otherwise fall between two guest steps. */
            while (xSemaphoreTake(runner.ready, pdMS_TO_TICKS(2)) != pdTRUE)
                if (smart) smart_poll_input(); else pix_poll_input();
            join_us += esp_timer_get_time() - join_start;
            guest_us += runner.step_us;
            if (!drawn) break;
            result = runner.result;
            if (!result && (smart || pix_session_picture_changed())) {
                uint16_t *old = frame;
                frame = runner.back;
                runner.back = old;
            }
        } else {
            int64_t begin = esp_timer_get_time();
            result = smart ? smart_session_frame(buttons, frame) : pix_session_frame(buttons, frame);
            guest_us += esp_timer_get_time() - begin;
        }
        ACC_TIME_ADD(core_us,core_started);
        ACC_COUNT(calls);
        if (result) {
            ESP_LOGW(TAG, "%s session exited with core error %d", smart ? "Smart" : "Pix", result);
            break;
        }
#ifdef PIX_FULL_TRIAL
        if (!smart) {
            px_worker+=runner.step_us;
            if (pix_session_picture_changed() || px_steps==1) {
                for(unsigned i=0;i<16384;i++) px_hash=(px_hash^frame[i])*16777619u;
#ifdef PIX_BRANCH_TRIAL
                px_frames[px_sent].us=esp_timer_get_time()-px_start;
                px_frames[px_sent].hash=px_hash;
                px_frames[px_sent].step=px_steps;
#endif
                ++px_sent;
            }
        }
#endif
        have_frame = true;
        accessory_profile_frame(frame);
        ACC_TIME_START(audio_started);
        int16_t samples[256];
        int n;
        while ((n = smart ? smart_session_audio(samples, 256) : pix_session_audio(samples, 256)) > 0)
            accessory_audio_push(samples, (unsigned)n);
        ACC_TIME_ADD(audio_us,audio_started);
        bool present = true;
#ifdef TAMANEST_PIX_SKIP_UNCHANGED
        present = smart || clear_border || pix_session_picture_changed();
#endif
        /* Compare with the last successful transfer, even if the guest
         * produced a new buffer. An invalidated viewport always redraws. */
        if (smart && last_sent && !clear_border && !memcmp(last_sent, frame, 32768))
            present = false;
        /* Send the first image, redraws and on-time frames immediately.
         * Overlap a late image with the next guest step, without dropping it. */
        TickType_t period;
        if (smart) period = pdMS_TO_TICKS(29 / s_time_warp) + 1;
        else {
            /* Carry fractional ticks across steps. One Pix step is 1/75 s. */
            unsigned rate = 75 * s_time_warp;
            pix_phase += configTICK_RATE_HZ;
            period = pix_phase / rate;
            pix_phase %= rate;
            if (!period) period = 1;
        }
        queued_picture = runner.task && present && !clear_border &&
            (int32_t)(xTaskGetTickCount() - next) >= (int32_t)period;
        if (queued_picture) {
            queued_key_id = key_id;
            queued_key_us = key_us;
            key_us = 0;
        }
        if (present && !queued_picture) {
            int64_t draw_start = esp_timer_get_time();
            if (!accessory_draw_counted(frame, clear_border, last_sent, &strips, !smart)) break;
            if (last_sent) memcpy(last_sent, frame, 32768);
            full_strips += (s_area + 7) / 8;
            screen_us += esp_timer_get_time() - draw_start;
            ++submitted;
        }
        if (!smart) {
            if (key_us && present && !queued_picture && !clear_border) {
                ESP_LOGW(TAG, "PIX %c next_submit_us=%llu", key_id == PIX_BUTTON_A ? 'A' : 'B', (unsigned long long)(esp_timer_get_time()-key_us));
                key_us = 0;
            }
            ++steps;
            int64_t stamp = esp_timer_get_time();
            if (!prev_cycles_logged || stamp - window_start >= 5000000) {
                uint32_t reads, hits, bytes;
                pix_session_io(&reads, &hits, &bytes);
                uint64_t cycles = pix_stat(PIX_STAT_CYCLES);
                ESP_LOGW(TAG, "PIX ui=%d cpu=%d steps=%u wall_us=%llu guest_cycles=%llu core_us=%llu draw_us=%llu join_us=%llu sent=%u overlap=%u reads=%u hits=%u bytes=%u stack=%u",
                    xPortGetCoreID(), runner.task ? runner.cpu_core : xPortGetCoreID(), steps,
                    (unsigned long long)(stamp-window_start), (unsigned long long)(cycles-prev_cycles),
                    (unsigned long long)guest_us, (unsigned long long)screen_us, (unsigned long long)join_us,
                    submitted, overlaps, (unsigned)reads, (unsigned)hits, (unsigned)bytes,
                    (unsigned)uxTaskGetStackHighWaterMark(runner.task));
                ESP_LOGW(TAG, "PIX strips=%u full=%u cache=%d", strips, full_strips, last_sent != NULL);
                strips = full_strips = 0;
                prev_cycles_logged = true;
                prev_cycles = cycles;
                window_start = stamp;
                guest_us = screen_us = join_us = 0;
                submitted = overlaps = steps = 0;
            }
        }
        if (smart) {
            ++steps;
            int64_t stamp = esp_timer_get_time();
            if (!prev_cycles_logged || stamp - window_start >= 5000000) {
                ESP_LOGW(TAG, "SMART ui=%d cpu=%d steps=%u wall_us=%lld core_us=%lld draw_us=%lld sent=%u overlap=%u strips=%u full=%u stack=%u",
                         xPortGetCoreID(), runner.task ? runner.cpu_core : xPortGetCoreID(),
                         steps, (long long)(stamp-window_start), (long long)guest_us,
                         (long long)screen_us, submitted, overlaps, strips, full_strips,
                         (unsigned)uxTaskGetStackHighWaterMark(runner.task));
                prev_cycles_logged = true;
                window_start = stamp;
                guest_us = screen_us = join_us = 0;
                submitted = overlaps = steps = strips = full_strips = 0;
            }
        }
        clear_border = false;
        accessory_border_tick();
        accessory_profile_report(false);
        {
            /* Keep the fractional guest deadline even when polling input. */
            next += period;
            int32_t remaining;
            while ((remaining = (int32_t)(next - xTaskGetTickCount())) > 0) {
                vTaskDelay(remaining > 2 ? 2 : remaining);
                if (smart) smart_poll_input(); else pix_poll_input();
            }
        }
    }
#ifdef PIX_FULL_TRIAL
    if(!smart) {
        uint64_t perf[5]; uint32_t rd,hits,bytes;
        pix_session_perf(perf); pix_session_io(&rd,&hits,&bytes);
        portENTER_CRITICAL(&s_accessory_audio_mux);
        unsigned empty=pix_pcm_empty,total=pix_pcm_total;
        unsigned zero=pix_pcm_zero,nonzero=pix_pcm_nonzero,gap=pix_pcm_gap,overflow=pix_pcm_overflow;
        portEXIT_CRITICAL(&s_accessory_audio_mux);
#ifdef PIX_UMULL_TRIAL
        printf("PXAUDIO zero=%u nonzero=%u gap=%u overflow=%u\n",zero,nonzero,gap,overflow);
        pix_dispatch_metrics(px_after);
        for(unsigned i=0;i<10;i++) px_after[i]-=px_before[i];
        printf("PXCACHE lookup=%llu cache_hit=%llu evict=%llu page_of=%llu\n",
            px_after[6],px_after[7],px_after[8],px_after[9]);
        printf("PXDISPATCH fast_cc=%llu calls=%llu umull=%llu fast=%llu general=%llu slow=%llu dropped=%llu\n",
               px_after[0],px_after[1],px_after[2],px_after[3],px_after[4],px_after[5],
               (unsigned long long)(pix_stat(PIX_STAT_AUDIO_DROPPED)-dropped_start));
#endif
        printf("PXFULL rom=%s v=%u round=%u cpu=%d ui=%d steps=%u wall=%lld guest=%lld worker=%llu cpu_us=%llu ppu=%llu rom_us=%llu reads=%u hits=%u bytes=%u scale=%llu qspi=%llu audio=%llu sent=%llu hash=%08x stack=%u heap=%u dma=%u psram=%u empty=%u samples=%u\n",
          strrchr(path,'/')+1,px_mode,px_round,runner.cpu_core,xPortGetCoreID(),px_steps,esp_timer_get_time()-px_start,
          (long long)(pix_clock()-px_clock),px_worker,perf[0],perf[1],perf[3],rd,hits,bytes,s_acc_prof.scale_us,
          s_acc_prof.qspi_us,s_acc_prof.audio_us,px_sent,px_hash,(unsigned)uxTaskGetStackHighWaterMark(runner.task),
          (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL),
          (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),empty,total);
#ifdef PIX_BRANCH_TRIAL
        for(unsigned i=0;i<px_sent;i++)
            printf("PXSTEP step=%u us=%u hash=%08x key_at=%u\n",px_frames[i].step,
                   px_frames[i].us,px_frames[i].hash,px_key_at);
#endif
    }
#endif
    accessory_runner_stop(&runner);
    free(last_sent);
    accessory_audio_reset(false);
    if (smart) {
        touch_enable(false);
        s_smart_touch = s_touch_game = false;
    }
    accessory_profile_report(true);
    skin_shell_free();
    s_emu_running = false;
    s_quit_req = s_quick_key_req = s_care_key_req = false;
    s_medium_fb_valid = s_direct_strip_valid = false;
    s_accessory_menu_pending = true;
    if (smart) smart_session_close(); else pix_session_close();
    free(frame);
    if (power_off) s_power_req = true;
}

/* Metadata is read from the same save locations used by the three adapters.
 * Existing saves work without any migration, and unknown values stay unknown. */
static bool accessory_save_stat(const char *path, int family, char *save, size_t n, struct stat *st)
{
    if (family == 0) {
        uint8_t header[20];
        FILE *f=fopen(path,"rb");
        if(!f)return false;
        bool ok=fread(header,1,sizeof header,f)==sizeof header && !memcmp(header,"H717ROM1",8);
        fclose(f);
        if(!ok)return false;
        uint32_t id=(uint32_t)header[16]|((uint32_t)header[17]<<8)|((uint32_t)header[18]<<16)|((uint32_t)header[19]<<24);
        paradise_save_path(id, ".sav", save, n, false);
    } else accessory_save_path(path,family==2,save,n);
    if(stat(save,st)==0) return S_ISREG(st->st_mode);
    char backup[104];
    if(family==0) {
        snprintf(backup,sizeof backup,"%s",save);
        char *ext=strrchr(backup,'.');
        if(ext) memcpy(ext,".bak",5);
    } else snprintf(backup,sizeof backup,"%s.bak",save);
    if(stat(backup,st))return false;
    snprintf(save,n,"%s",backup);
    return S_ISREG(st->st_mode);
}

static void accessory_status(const char *path,int family,char *sub,size_t n,time_t *when)
{
    char save[104], played[40];
    struct stat st;
    *when=0;
    if(!accessory_save_stat(path,family,save,sizeof save,&st) || st.st_size <= 0) {
        snprintf(sub,n,"NOT PLAYED YET\n"); return;
    }
    *when=st.st_mtime;
    played_text(*when,played,sizeof played);
    if(!*when) snprintf(played,sizeof played,"PLAYED BEFORE");
    AccessoryStage meta;
    if(family==1 && accessory_stage_load(save,&st,&meta))
        snprintf(sub,n,"%s\nSTAGE %u",played,meta.stage);
    else snprintf(sub,n,"%s\n",played);
}

static int accessory_rom_list(const char *title,const char *const *labels,
                              const char *const *paths,int count,int family)
{
    static EXT_RAM_BSS_ATTR char rows[24][96];
    static const ListPic icons[24];
    const char *items[24], *years[24];
    for(int i=0;i<count;++i) {
        const char *variant=family==1 ? (strcasestr(paths[i],"party")?"PARTY":"V3")
            : game_variant_ui_name(labels[i],family==0?"PARADISE":"SMART");
        char stats[64];
        time_t played;
        accessory_status(paths[i], family, stats, sizeof stats, &played);
        char *stage = strchr(stats, '\n');
        if (stage) *stage++ = 0;
        snprintf(rows[i], sizeof rows[i], "%s\n%s", labels[i] ? labels[i] : variant,
                 stage && *stage ? stage : stats);
        items[i]=rows[i];
        years[i]=family==0?"2025":family==2?"2021":strcasestr(paths[i],"party")?"2022":"2021";
    }
    s_list_right=years;
    s_list_rows=5;
    s_list_pics = icons;
    s_game_leaf = true;
    int selected=run_list(title,items,count,0);
    s_list_right=NULL;
    s_list_rows=0;
    s_list_pics = NULL;
    s_game_leaf = false;
    return selected;
}

static void pix_menu(void)
{
    const char *paths[2], *names[2], *labels[2];
    int n = pix_find(paths);
    for (int i = 0; i < n; ++i) {
        names[i] = strcasestr(paths[i], "party") ? "PIX PARTY" : "PIX V3";
        labels[i] = names[i];
    }
    if (!n) return;
    int choice = accessory_rom_list("\x02 PIX", labels, paths, n, 1);
    if (choice >= 0 && choice < n) {
        accessory_visual_begin(paths[choice]);
        accessory_play(paths[choice], false);
        accessory_visual_end();
    }
}

static int smart_find(const char **paths, const char **labels)
{
    const char *const dirs[] = {"/sdcard/roms/COLOUR TMGC/Smart", "/sdcard/roms/Smart", "/sdcard/Smart", "/sdcard/roms", "/sdcard"};
    const char *local[2];
    int n = find_accessory(dirs, sizeof dirs / sizeof dirs[0], true, local);
    for (int i = 0; i < n; ++i) {
        if (paths) paths[i] = local[i];
        if (labels) labels[i] = strcasestr(local[i], "Smacard") ? "SMACARD EN" : "SMART EN";
    }
    return n;
}

static void smart_menu(void)
{
    const char *paths[2], *labels[2];
    int n = smart_find(paths, labels);
    if (!n) return;
    int choice = accessory_rom_list("\x02 SMART", labels, paths, n, 2);
    if (choice >= 0 && choice < n) {
        accessory_visual_begin(paths[choice]);
        accessory_play(paths[choice], true);
        accessory_visual_end();
    }
}
