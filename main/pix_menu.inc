#include "pix_session.h"
#include "smart_session.h"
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

/* The guest is paused while the settings menu owns the display. */
static void accessory_picture_menu(void)
{
    int selected = 0;
    for (;;) {
        char size[24], colours[24], saturation[24], effect[24], intensity[24], value[12];
        list_item(size, sizeof size, IC_SIZE " SIZE", SIZE_NAME[size_index()]);
        list_item(colours, sizeof colours, IC_SCREEN " LCD COLOURS", s_lcd_colours ? "ON" : "OFF");
        snprintf(value, sizeof value, "%d%%", s_colour);
        list_item(saturation, sizeof saturation, IC_SATUR " SATURATION", value);
        list_item(effect, sizeof effect, IC_GRID " LCD EFFECT", LCD_FX_NAME[fx_index()]);
        list_item(intensity, sizeof intensity, IC_CHILD " INTENSITY", FILTER_STRENGTH_NAME[s_filter_strength - 1]);
        const char *items[] = {size, colours, saturation, effect, intensity};
        int count = lcd_fx_has_pattern() ? 5 : 4;
        if (selected >= count) selected = count - 1;
        selected = run_list(IC_SCREEN " PICTURE", items, count, selected);
        if (selected < 0) return;
        if (selected == 0) size_pick();
        else if (selected == 1) lcd_colours_toggle();
        else if (selected == 2) saturation_edit(false);
        else if (selected == 3) lcd_fx_pick();
        else pixel_strength_step();
    }
}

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

static void accessory_shell_store(void)
{
    if (s_accessory_settings_task && xTaskGetCurrentTaskHandle() == s_accessory_settings_task) {
        s_accessory_settings_dirty |= 16384;
        return;
    }
    nvs_handle_t nvs;
    if (nvs_open("settings", NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_str(nvs, "accshellimg", s_accessory_custom_shell);
        nvs_commit(nvs); nvs_close(nvs);
    }
}

static bool accessory_shell_image(const char *name)
{
    if (medium_shell_game()) { skin_shell_free(); menu_shell_prepare(); return true; }
    menu_shell_release();
    if (!name[0]) { skin_shell_free(); return true; }
    char path[160], err[64];
    snprintf(path, sizeof path, SHELLS_DIR "/%s", name);
    uint16_t *img = heap_caps_malloc(SCR_W * SCR_H * 2, MALLOC_CAP_SPIRAM);
    uint8_t *alpha = heap_caps_malloc(SCR_W * SCR_H, MALLOC_CAP_SPIRAM);
    int w=0,h=0;
    if (!img || !alpha || !img_load(path, SCR_W, SCR_H, img, alpha, &w, &h, err, sizeof err)) {
        free(img); free(alpha); return false;
    }
    skin_shell_free();
    s_shell_raw = img; s_shell_raw_a = alpha;
    s_prep_custom = true;
    s_shell_rom_col = s_accessory_shell > 1 ? SHELLS[s_accessory_shell - 2].c : 0;
    skin_shell_load("");
    s_shell_pic = s_shell_img != NULL;
    return s_shell_pic;
}

static void accessory_custom_shell_pick(void)
{
    enum { MAXF=40 };
    static EXT_RAM_BSS_ATTR char files[MAXF][64], rows[MAXF][24];
    const char *items[MAXF+1];
    int n = shell_files(files, MAXF), selected=0;
    items[0]="NONE";
    for (int i=0;i<n;++i) {
        shell_file_title(files[i], rows[i], sizeof rows[i]);
        items[i+1]=rows[i];
        if (!strcmp(files[i], s_accessory_custom_shell)) selected=i+1;
    }
    int r=run_list(IC_PICSHELL " CUSTOM SHELLS",items,n+1,selected);
    if (r<0) return;
    const char *name=r?files[r-1]:"";
    if (accessory_shell_image(name)) {
        snprintf(s_accessory_custom_shell,sizeof s_accessory_custom_shell,"%s",name);
        accessory_shell_store();
    } else {
        vlcd_clear(0); vlcd_text_center(90,"SHELL LOAD FAILED",2); vlcd_present();
        vTaskDelay(pdMS_TO_TICKS(650));
    }
}

static void accessory_shell_menu(void)
{
    int selected=0;
    for (;;) {
        char clock[24], battery[24], bars[24], ink[24];
        static const char *const inks[]={"AUTO","DARK","LIGHT"};
        list_item(clock,sizeof clock, IC_CLOCK " CLOCK",clock_shown()?"ON":"OFF");
        list_item(battery,sizeof battery,IC_BATT " BATTERY",battery_shown()?"ON":"OFF");
        list_item(bars,sizeof bars,IC_HEART " STATUS BARS",s_bars_on?"ON":"OFF");
        list_item(ink,sizeof ink,IC_TEXTCOL " TEXT",inks[s_border_ink]);
        const char *items[]={IC_SHELL " SHELL COLOURS >",IC_PICSHELL " CUSTOM SHELLS >",ink,bars,clock,battery};
        selected=run_list(IC_SHELL " SHELL",items,6,selected);
        if(selected<0)return;
        if(selected==0) {
            if (medium_shell_game()) { medium_colour_pick(); continue; }
            const char *colours[SHELL_NB-1];
            colours[0]="OFF";
            for(int i=2;i<SHELL_NB;++i) colours[i-1]=SHELLS[i-2].n;
            int r=run_list(IC_SHELL " SHELL COLOURS",colours,SHELL_NB-1,s_accessory_shell-1);
            if(r>=0) {
                s_accessory_shell=r+1; save_flag("accshell",s_accessory_shell);
                s_accessory_custom_shell[0]=0; accessory_shell_image(""); accessory_shell_store();
            }
        } else if(selected==1) { if (medium_shell_game()) menu_shell_pick(); else accessory_custom_shell_pick(); }
        else if(selected==2) { s_border_ink=(s_border_ink+1)%3; save_flag("bordink",s_border_ink); }
        else if(selected==3) {
            bars_toggle();
            if(s_bars_on) {
                vlcd_clear(0); vlcd_text_center(82,"PET STATS UNAVAILABLE",2);
                vlcd_text_center(106,"FOR THIS CORE",1); vlcd_present(); vTaskDelay(pdMS_TO_TICKS(850));
            }
        } else if(selected==4) {
            if(s_shell_pic) { s_gclock_sk=!s_gclock_sk; save_flag("gclock_sk",s_gclock_sk); }
            else { s_game_clock=!s_game_clock; save_flag("gclock",s_game_clock); }
        } else battery_toggle();
    }
}

static void accessory_game_menu(void)
{
    int selected = 0;
    static const char *const tones[]={"ORIGINAL","FILTERED","ENHANCED"};
    for (;;) {
        char speed[24], clock[24], tone[24], value[12];
        snprintf(value, sizeof value, "X%d", s_time_warp);
        list_item(speed, sizeof speed, IC_SPEED " GAME SPEED", value);
        list_item(clock,sizeof clock,IC_CLOCK " CLOCK SYNC",s_accessory_clock_sync?"ON":"OFF");
        list_item(tone,sizeof tone,IC_AUDIO " TONE",tones[s_accessory_tone]);
        const char *items[] = {speed,clock,tone};
        selected = run_list(IC_EXTRAS " GAME", items, 3, selected);
        if (selected < 0) return;
        if(selected==0) s_time_warp = s_time_warp >= 8 ? 1 : s_time_warp * 2;
        else if(selected==1) { s_accessory_clock_sync=!s_accessory_clock_sync; save_flag("accsync",s_accessory_clock_sync); }
        else {
            int r=run_list(IC_AUDIO " TONE",tones,3,s_accessory_tone);
            if(r>=0) { s_accessory_tone=r; save_flag("acctone",r); }
        }
    }
}

static AccessoryAction accessory_quick_settings(const char *path, const uint16_t *frame)
{
    const bool was_quick = s_in_quick, was_direct = s_vlcd_direct;
    s_in_quick = true;
    s_vlcd_direct = true;
    do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
    int selected = 0;
    AccessoryAction action = ACCESSORY_RESUME;
    bool restart_armed = false, power_armed = false;
    for (;;) {
        char brightness[24], sound[24], value[12];
        snprintf(value, sizeof value, "%d%%", s_brightness);
        list_item(brightness, sizeof brightness, IC_SUN " BRIGHTNESS", value);
        if (s_sound) snprintf(value, sizeof value, "%d%%", s_sound); else snprintf(value, sizeof value, "OFF");
        list_item(sound, sizeof sound, IC_SOUND " SOUND", value);
        const char *items[] = {brightness, sound, IC_SCREEN " PICTURE >",
            IC_SHELL " SHELL >", IC_EXTRAS " GAME >", IC_CAMERA " SCREENSHOT",
            IC_QUIT " SAVE & QUIT",
            power_armed ? IC_POWER " SAVE+OFF: B AGAIN" : IC_POWER " SAVE & POWER OFF",
            restart_armed ? IC_RESTART " RESTART: B AGAIN" : IC_RESTART " RESTART ROM", "RESUME"};
        s_list_sep = 6;
        selected = run_list(IC_QUICK " QUICK MENU", items, 10, selected);
        s_list_sep = -1;
        if (selected < 0 || selected == 9) break;
        if (selected == 7) {
            if (power_armed) { action = ACCESSORY_POWER; break; }
            power_armed = true; restart_armed = false; continue;
        }
        if (selected == 8) {
            if (restart_armed) { action = ACCESSORY_RESTART; break; }
            restart_armed = true; power_armed = false; continue;
        }
        restart_armed = power_armed = false;
        if (selected == 0) brightness_edit();
        else if (selected == 1) sound_edit();
        else if (selected == 2) accessory_picture_menu();
        else if (selected == 3) accessory_shell_menu();
        else if (selected == 4) accessory_game_menu();
        else if (selected == 5) {
            bool ok = accessory_screenshot(path, frame);
            vlcd_clear(0);
            vlcd_text_center(90, ok ? "SCREENSHOT SAVED" : "SCREENSHOT FAILED", 2);
            vlcd_present();
            vTaskDelay(pdMS_TO_TICKS(650));
        } else if (selected == 6) { action = ACCESSORY_QUIT; break; }
    }
    do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
    s_vlcd_direct = was_direct;
    s_in_quick = was_quick;
    return action;
}

/* Scale exactly to the selected square and leave the surrounding AMOLED black. */
#ifdef TAMANEST_GAMEPLAY_BENCH
#include "para_damage.h"
static const uint16_t *para_previous;
#endif
static bool accessory_draw_frame(const uint16_t *frame, bool clear_border)
{
    const int area = s_area, start = s_ax, end = start + area;
    if (clear_border && area < SCR_W) {
        uint16_t shell = s_accessory_shell > 1 ? SHELLS[s_accessory_shell - 2].c : 0;
        s_bezel_col = s_shell_pic && s_shell_img ? s_shell_img_avg : shell;
        for (int y = 0; y < SCR_H; y += 8) {
            int bottom = y + 8 < SCR_H ? y + 8 : SCR_H;
            for (int i=0;i<(bottom-y)*SCR_W;++i) {
                uint16_t pixel = (s_shell_pic || medium_shell_game()) ? shell_at(i % SCR_W, y + i / SCR_W) : shell;
                s_strip[i]=__builtin_bswap16(pixel);
            }
            if (esp_lv_adapter_dummy_draw_blit(s_disp, 0, y, SCR_W, bottom, s_strip, true) != ESP_OK) return false;
        }
    }
    const bool colours = colour_fx_on() && s_col_lut;
#if !CONFIG_TAMANEST_BOARD_LCD154
    const int filter = area > 128 ? s_pixel_filter : 0;
#endif
    for (int y = start; y < end; y += 8) {
        int bottom = y + 8 < end ? y + 8 : end;
#ifdef TAMANEST_GAMEPLAY_BENCH
        if (!clear_border && para_strip_same(para_previous, frame,
                s_srcx[y-start], s_srcx[bottom-start-1])) continue;
#endif
        ACC_TIME_START(scale_started);
        for (int row = y; row < bottom; ++row) {
            const int sy = s_srcx[row - start];
            const uint16_t *src = frame + sy * 128;
            for (int x = 0; x < area; ++x) {
                const int sx = s_srcx[x];
                uint16_t pixel = src[sx];
                if (colours) pixel = s_col_lut[pixel];
#if !CONFIG_TAMANEST_BOARD_LCD154
                if (filter == 1) {
                    if (x == s_pstart[sx] || x + 1 == s_pstart[sx + 1])
                        pixel = r02_lcd_mask(pixel, x == s_pstart[sx], 0, 1, s_filter_strength);
                } else if (filter == 2) {
                    pixel = r02_lcd_mask(pixel, x + 1 == s_pstart[sx + 1],
                                       row - start + 1 == s_pstart[sy + 1], 2, s_filter_strength);
                }
#endif
                s_strip[(row-y)*area+x] = __builtin_bswap16(pixel);
            }
        }
        ACC_TIME_ADD(scale_us,scale_started);
        ACC_TIME_START(blit_started);
        if (esp_lv_adapter_dummy_draw_blit(s_disp, start, y, end, bottom, s_strip, true) != ESP_OK)
            return false;
        ACC_TIME_ADD(qspi_us,blit_started);
        ACC_COUNT(transfers);
    }
    if (clear_border && area <= 384) {
        if(clock_shown()) game_clock_draw();
        if(battery_shown()) battery_draw();
    }
    return true;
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
static void accessory_save_path(const char *path, bool smart, char *out, size_t n)
{
    uint32_t hash = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
        hash = (hash ^ *p) * 16777619u;
    snprintf(out, n, "/sdcard/saves/%s/%08lx.sav", smart ? "Smart" : "Pix", (unsigned long)hash);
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
    accessory_save_path(path, smart, save, sizeof save);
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

static void accessory_play(const char *path, bool smart)
{
    colour_workspace_release();
    uint16_t *frame = heap_caps_calloc(128 * 128, sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!frame || !(smart ? smart_session_open(path) : pix_session_open(path, (int64_t)time(NULL)))) {
        free(frame);
        vlcd_clear(0); vlcd_title(smart ? "SMART" : "PIX"); vlcd_text_center(90, "ROM OR RAM ERROR", 2);
        vlcd_text_center(134, "C:BACK", 1); vlcd_present();
        while (!(keys_poll() & 4)) vTaskDelay(pdMS_TO_TICKS(10));
        return;
    }
    if (!accessory_restore_session(path, smart)) {
        if (smart) smart_session_close(); else pix_session_close();
        free(frame);
        vlcd_clear(0); vlcd_text_center(90, "SAVE LOAD FAILED", 2); vlcd_present();
        while (!(keys_poll() & 4)) vTaskDelay(1);
        return;
    }
    if (smart) {
        s_touch_game = true;
        touch_enable(true);
    }
    esp_lv_adapter_set_dummy_draw(s_disp, true);
    int64_t exit_since = 0;
    TickType_t next = xTaskGetTickCount();
    bool clear_border = true;
    accessory_shell_image(s_accessory_custom_shell);
    s_time_warp = 1;
    s_emu_running = true;
    accessory_profile_begin(smart?"Smart":"Pix");
    accessory_audio_reset(true);
    bool power_off = false;
    int64_t next_clock_sync = 0;
    bool touch_blocked = false;
    while (1) {
        keys_poll();
        unsigned keys = s_keys & 7;
        int64_t now = esp_timer_get_time();
        if ((keys & 5) == 5) {
            if (accessory_save_session(path, smart)) break;
            vlcd_clear(0); vlcd_text_center(90, "SAVE FAILED", 2); vlcd_present();
            do { keys_poll(); if (s_keys & 7) vTaskDelay(1); } while (s_keys & 7);
            next = xTaskGetTickCount();
            continue;
        }
        if (keys == 4) {
            if (!exit_since) exit_since = now;
            if (now - exit_since >= MENU_HOLD_MS * 1000LL) {
                accessory_audio_reset(false);
                AccessoryAction action = accessory_quick_settings(path, frame);
                touch_blocked = smart;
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
                        vlcd_clear(0); vlcd_text_center(90, "SAVE FAILED", 2); vlcd_present();
                        vTaskDelay(pdMS_TO_TICKS(650));
                    }
                }
                accessory_audio_reset(true);
                clear_border = true;
                exit_since = 0;
                next = xTaskGetTickCount();
                continue;
            }
        } else exit_since = 0;
        if (smart) smart_session_clock_sync(s_accessory_clock_sync);
        else if (s_accessory_clock_sync && now >= next_clock_sync) {
            uint32_t seconds;
            if (shared_time(&seconds)) {
                pix_session_clock_sync(seconds);
            }
            next_clock_sync = now + 60000000;
        } else if (!s_accessory_clock_sync) next_clock_sync = 0;
        unsigned buttons = keys;
        if ((keys & 3) == 3) buttons = 8; /* A+B: shutter */
        if (smart) {
            buttons = ((keys & 1) ? 8 : 0) | ((keys & 2) ? 16 : 0) | ((keys & 4) ? 1 : 0);
        }
        if (smart) {
            int x, y;
            bool down = touch_panel(&x, &y);
            if (!down) touch_blocked = false;
            if (down && !touch_blocked && x >= s_ax && y >= s_ax && x < s_ax + s_area && y < s_ax + s_area) {
                unsigned quadrant = x < SCR_W / 2 ? (y < SCR_H / 2 ? 2 : 3)
                                                   : (y < SCR_H / 2 ? 1 : 0);
                buttons |= 1u << quadrant;
            }
        }
        ACC_TIME_START(core_started);
        int result = smart ? smart_session_frame(buttons, frame) : pix_session_frame(buttons, frame);
        ACC_TIME_ADD(core_us,core_started);
        ACC_COUNT(calls);
        if (result) {
            ESP_LOGW(TAG, "%s session exited with core error %d", smart ? "Smart" : "Pix", result);
            break;
        }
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
        if (present && !accessory_draw_frame(frame, clear_border)) break;
        clear_border = false;
        accessory_border_tick();
        accessory_profile_report(false);
        vTaskDelayUntil(&next, pdMS_TO_TICKS((smart ? 29 : 13) / s_time_warp) + 1);
    }
    accessory_audio_reset(false);
    if (smart) {
        touch_enable(false);
        s_touch_game = false;
    }
    accessory_profile_report(true);
    skin_shell_free();
    s_emu_running = false;
    s_medium_fb_valid = false;
    esp_lv_adapter_set_dummy_draw(s_disp, false);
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
        snprintf(save,n,"/sdcard/saves/Paradise/%08lx.sav",(unsigned long)id);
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
    if(!accessory_save_stat(path,family,save,sizeof save,&st)) {
        snprintf(sub,n,"NOT PLAYED YET\n"); return;
    }
    *when=st.st_mtime;
    played_text(*when,played,sizeof played);
    if(!*when) snprintf(played,sizeof played,"PLAYED BEFORE");
    AccessoryStage meta;
    if(family==1 && accessory_stage_load(save,&st,&meta))
        snprintf(sub,n,"%s\nSTAGE %u",played,meta.stage);
    else snprintf(sub,n,"%s\nAGE -- GEN --",played);
}

static int accessory_rom_list(const char *title,const char *const *labels,
                              const char *const *paths,int count,int family)
{
    static char rows[24][96];
    const char *items[24], *years[24];
    for(int i=0;i<count;++i) {
        const char *variant=family==1 ? (strcasestr(paths[i],"party")?"PARTY":"V3")
            : game_variant_ui_name(labels[i],family==0?"PARADISE":"SMART");
        snprintf(rows[i],sizeof rows[i],"%s",variant);
        items[i]=rows[i];
        years[i]=family==0?"2025":family==2?"2021":strcasestr(paths[i],"party")?"2022":"2021";
    }
    s_list_right=years;
    s_list_rows=4;
    s_tmgc_simple=true;
    int selected=run_list(title,items,count,0);
    s_list_right=NULL;
    s_list_rows=0;
    s_tmgc_simple=false;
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
    if (choice >= 0 && choice < n) accessory_play(paths[choice], false);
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
    if (choice >= 0 && choice < n) accessory_play(paths[choice], true);
}
