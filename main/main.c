Y™Áäx-ÆÈ‹j◊ù¢Îi∫⁄+äßj[hëÈ‹¢ÈÌﬂﬁ9Á~v˜≠˜o+^≤â¢∂◊ù/* TamaLauncher: multi-ROM colour Tamagotchi emulator for the Waveshare ESP32-S3-Touch-AMOLED-2.16.
 *
 * Layout of the program:
 *   ui_task    (core 0) owns the screen and the three hardware keys. It runs the launcher menu, the
 *              "PLEASE WAIT" loading screen, and while a game runs it copies the game picture to the screen.
 *   emu_task   (core 1) runs the emulated Tamagotchi CPU at its real clock speed (paced by wall time).
 *   audio_task (core 0) turns the emulated buzzer tone into sound.
 *
 * The whole 480x480 screen is one image (s_fb) that we draw ourselves; LVGL is only used to send it to the display.
 * Menus are drawn on a 160x160 "virtual LCD" with an 8x8 pixel font and scaled 3x, for an LCD look. */
#include <stdio.h>
#include <stdlib.h>
#include "dmc.h"
#include <string.h>
#include <math.h>
#include <dirent.h>
#include "ff.h"
#include "diskio_sdmmc.h"
#include <ctype.h>
#include "t18_game.h"
#include "wg_panel.h"
#include "classic_game.h"
#include "classic/pokemini/pmmini_core.h"   /* (Pokemon mini: its sample sound, BIOS size / CRC) */
#include "classic/dpower/dpower_input.h"   /* (D-Power touch helpers, Rurounik) */
#include "classic/friends_link.h"
#include "classic/cls_pet.h"   /* (the classic pet's picture from the dot matrix) */
#include "skin_img.h"
#include "jpg_thumb.h"
#include "t18_ble.h"
#include "t18_nest_link.h"
#include "mix_now.h"
#include "tn4u_ble.h"                       /* (Rurounik: 4U/4U+ NFC over Bluetooth, BUMP) */
#include "irlink.h"                         /* (2026-12-20: infrared between boards over ESP-NOW) */
#include <strings.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#if CONFIG_ESP_SYSTEM_MEMPROT || CONFIG_ESP_SYSTEM_MEMPROT_FEATURE
#include "esp_memprot.h"
#include "esp_private/esp_memprot_internal.h"
#endif
#include "esp_partition.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "motion.h"
#include "driver/i2c_master.h"
#include "driver/usb_serial_jtag.h"
#include <sys/stat.h>
#include "esp_codec_dev.h"
#include "tc.h"
#include "food_icons.h"
#include "food_rom.h"                             /* the food icons read from the player's own ROM (2026-12-21) */                           /* original food icons (replaced the game-cut ones, 2026-11-23) */
#include "loading_eggs.h"
#include <sys/time.h>
#include <time.h>
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "wifi_update.h"
#include "file_server.h"
#include "esp_random.h"
#include "psa/crypto.h"
#include "update_key.h"
#include "dlc.h"
#include "libs/qrcode/qrcodegen.h"            /* LVGL's copy of Nayuki's QR code generator (MIT) */
#include "tinyusb.h"
#include "tusb.h"                                  /* tud_mounted(): USB DRIVE connected */
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "esp_private/usb_phy.h"
#include "font_small.h"
#include "font_monocraft.h"

#include "font_menu.h"                             /* Press Start 2P, 8x8 bitmap (OFL); font8x8.h = the old thin font */
#include "esp_lcd_panel_io.h"
#include "rtc_pcf85063.h"
#include "battery_axp2101.h"
#include "esp_pm.h"
#include "esp_sleep.h"

static bool shared_time(uint32_t *secs);   /* board clock as local seconds since 1970 (false if unset) */
static int clock_minute(void);

static const char *TAG = "TamaNest";

/* ------------------------------------------------------------------------------------------------ */
/* Settings                                                                                          */
/* ------------------------------------------------------------------------------------------------ */

/* Hardware keys on the top edge, seen from the screen side: left = A, middle = B, right = C.
 * (The schematic's board drawing is the back view, so its left/right are mirrored.) */
#if CONFIG_TAMANEST_BOARD_LCD154   /* Waveshare ESP32-S3-Touch-LCD-1.54: BOOT, PWR, PLUS (all pressed = low) */
#define KEY_A_GPIO 0    /* "BOOT" */
#define KEY_B_GPIO 5    /* "PWR" */
#define KEY_C_GPIO 4    /* "PLUS" */
#define KEY_IDLE_LEVELS { 1, 1, 1 }
#else
#define KEY_A_GPIO 0    /* "BOOT" */
#define KEY_B_GPIO 16   /* "PWR": also the power button, so never use a long hold on B */
#define KEY_C_GPIO 18   /* "IO18" */
#define KEY_IDLE_LEVELS { 1, 0, 1 }
#endif
#define MENU_HOLD_MS 1000   /* in a game: C held this long = quick menu; C tap then C held = back to the ROM menu */
#define DOUBLE_TAP_MS 500   /* the tap before the hold must be shorter than this, and the gap too */

/* Start-up benchmark: run the first BENCH_CYCLES of the Plus Color ROM with idle skipping off and log
 * ESP cycles per guest cycle plus a fingerprint of the guest state (to catch behaviour changes). */
#define TL_BENCH 0
#define TL_EXPORT_TEST 0               /* ONE-OFF: copy the newest Plus Color export into roms/ at start-up (2026-11-22) */
#define TL_ROMRECV 0                   /* ONE-OFF: receive a ROM file from the computer over USB into /sdcard/roms (2026-11-22) */
#define TL_WIFITEST 0                  /* ONE-OFF: Wi-Fi scan at start-up + memory before/after (2026-11-22) */
#define TL_ROMXFER 0                   /* ONE-OFF: send ROMs over USB at start-up (2026-11-21) */
/* Guest code profiler: run in short, varying chunks and record where the guest CPU is (only while it is
 * awake), then print the busiest addresses and the code around them every PROF_REPORT_S seconds. */
#define TL_PROFILE 0
/* Print the game RAM over USB when a save is loaded (finding where a game keeps its date). */
#define TL_DIAG 0      /* 1 = extra 3 s log lines: screen updates, game drawing, game clock */
#ifndef TL_RAMDUMP
#define TL_RAMDUMP 0   /* 1 = print RAM when a save loads, 2 = also run the midnight test, 3 = RAM snapshot when the quick menu opens (SNAPSHOT items) */
#endif
#ifndef TL_AUTOSAV
#define TL_AUTOSAV 0                               /* (dev) 1 = extra saves every 15 s to saves/<rom>_auto_N.sav */
#endif
#ifndef TL_AUTOTEST
#define TL_AUTOTEST 0
#endif
#ifndef TL_MENUSHOT
#define TL_MENUSHOT 0   /* -DTAMANEST_MENUSHOT=1: README screenshots of the menus (see menushot_poll) */
#endif
#ifndef TL_FRAMECAPTURE
#define TL_FRAMECAPTURE 0   /* development build: save actual 480x480 menu framebuffer after a key release */
#endif
static volatile bool s_autotest, s_autotest_noscreen;   /* (TL_AUTOTEST) */
#ifndef TL_T18BENCH             /* T18 (Meets/On) speed test at start-up: idf.py -DTAMANEST_T18BENCH=1 (ROM in SD:/t18/) */
#define TL_T18BENCH 0
#endif
#ifndef TL_MPTEST               /* one-time memory protection test: idf.py -DTAMANEST_MPTEST=1 (main/CMakeLists.txt) */
#define TL_MPTEST 0
#endif
#ifndef TL_DEVLOG               /* developer builds: idf.py -DTAMANEST_DEV=1 (main/CMakeLists.txt) */
#define TL_DEVLOG 0    /* 1 = developer logs: battery diary + power locks + games' flash saves on the SD card (printed at start-up), press traces */
#endif
#define PROF_REPORT_S 10
#define BENCH_CYCLES 5000000ULL
#define BENCH_HLE_MODE 1      /* compositor HLE during the benchmark: 0 off, 1 replace, 2 verify */
#define BENCH_HLE_MODE_8MB 1  /* same, for the cached 8 MB ROM (iD L / P's) */

/* Volume: buzzer wave amplitude (max 32767) and ES8311 codec output volume (0-100). The SOUND setting
 * scales the amplitude: OFF, 25, 50, 75, 100 % (100 % = these values). */
#define BUZZER_AMPLITUDE 10000   /* 2026-11-18: was 4000, too quiet outdoors */
#define CODEC_VOLUME     78       /* was 60 */
static int s_brightness = 40;                     /* screen brightness in percent (5..100, 5% steps) */
#if CONFIG_TAMANEST_BOARD_LCD154
#define SAT_MAX 120
static int s_colour = 100;                        /* (1.54 LCD: maximum 120%; default 100% since 2026-12-06, owner) */
#else
#define SAT_MAX 100
static int s_colour = 80;                         /* game colour strength, 0 = grey, 100 = original */
#endif
static uint16_t *s_col_lut;                       /* RGB565 -> softened RGB565 (PSRAM, 128 KB), NULL = off */
#if CONFIG_TAMANEST_BOARD_LCD154
static bool s_lcd_look = true;                    /* (1.54: on by default since 2026-12-06, owner) */
#else
static bool s_lcd_look = true;                    /* LCD SHADER setting */
#endif
static volatile bool s_skin_hi_dirty;              /* classic screen picture: build it at the game's size again (shell / colours changed) */
/* DISPLAY: 0 AUTHENTIC (big areas appear row by row, like the real LCD), 1 BALANCED (each finished area
 * at once), 2 SMOOTH (complete screens: after a big area changed, wait until the game is idle again;
 * small things like sprites are shown at once, so busy arcade games stay smooth) */
static int s_draw_mode = 2;
/* Optional host presentation limit (all cores); never changes guest clocks or input.
 * New pixel effects are restricted to the colour game renderer. */
static volatile int s_display_hz = 60;      /* (Rurounik R01 used 40; 60 = as before his TIMING option) */
static volatile int s_colour_timing_hz = 40;       /* (Rurounik R19, 2026-12-15) colour / Meets-On pictures at most 40 a second; 0 = no cap */
#if CONFIG_TAMANEST_BOARD_LCD154
static int s_pixel_filter = 0, s_filter_strength = 1;
#else
static int s_pixel_filter = 2, s_filter_strength = 1;   /* (2.16 default LCD EFFECT = MATRIX 1X, owner 2026-12-11) */
#endif
/* LCD EFFECT (2026-12-11, owner: replaces LCD SHADER + FILTER). Every choice except OFF uses the LCD colours (s_lcd_look);
 * the pattern drawn over colour and Meets/On games: GRID = thin darker line right/below each game pixel (the old LCD SHADER),
 * MATRIX / STRIPES = Rurounik's masks (R01/R02), SHARP (1.54) = his 4 panel pixels per game pixel, unmasked.
 * s_lcd_look and s_pixel_filter are derived from it (lcd_fx_apply). Saved as NVS settings/lcdfx. */
enum { FX_OFF, FX_GRID, FX_MATRIX, FX_STRIPES, FX_SHARP /* (old 1.54 value, now SIZE SHARP) */ };
static bool s_sharp;                               /* 1.54 SIZE SHARP (2026-12-11): 2 x 2 panel pixels per game pixel, edges cut */
/* LCD COLOURS (2026-12-15, owner): the LCD colours are their own ON/OFF setting (NVS settings/lcdcol); LCD EFFECT only
 * chooses the pattern. The 1.54's old COLOUR choice became OFF + LCD COLOURS ON. The list shows FX_VAL[] (NVS keeps the
 * FX_ value). */
#if CONFIG_TAMANEST_BOARD_LCD154
static bool s_lcd_colours = false;                 /* (1.54 default OFF, owner 2026-12-15) */
#else
static bool s_lcd_colours = true;
#endif
static bool s_fx_chosen;                           /* (1.54) the player picked an LCD EFFECT (else SIZE SHARP turns MATRIX on) */
#if CONFIG_TAMANEST_BOARD_LCD154
#define FX_N 3
static int s_lcd_fx = FX_OFF;
static const int FX_VAL[FX_N] = { FX_OFF, FX_MATRIX, FX_STRIPES };
static const char *const LCD_FX_NAME[FX_N] = { "OFF", "MATRIX", "STRIPE" };
#else
#define FX_N 4
static int s_lcd_fx = FX_MATRIX;                   /* (owner 2026-12-11: MATRIX at 1X is the default) */
static const int FX_VAL[FX_N] = { FX_OFF, FX_GRID, FX_MATRIX, FX_STRIPES };
static const char *const LCD_FX_NAME[FX_N] = { "OFF", "GRID", "MATRIX", "STRIPE" };   /* (6 letters at most: "LCD EFFECT" + a 7-letter value squeezed the icon) */
#endif
static int fx_index(void) { for (int i = 0; i < FX_N; i++) if (FX_VAL[i] == s_lcd_fx) return i; return 0; }
/* colour tables needed: saturation, LCD colours, or the GRID (its darker line comes from s_grid_lut) */
static inline bool colour_fx_on(void)
{
#if CONFIG_TAMANEST_BOARD_LCD154
    return s_colour != 100 || s_lcd_look;
#else
    return true;                                   /* (2.16: the menus always have their LCD grid, also with LCD COLOURS off - owner 2026-12-15) */
#endif
}
/* menus: the darker grid line from s_grid_lut (2.16: always; 1.54: only with LCD COLOURS, its grid table has no darkening) */
#if CONFIG_TAMANEST_BOARD_LCD154
#define MENU_GRID_LUT s_lcd_look
#else
#define MENU_GRID_LUT 1
#endif
static inline bool lcd_fx_has_pattern(void)
{
#if CONFIG_TAMANEST_BOARD_LCD154
    return s_sharp && (s_lcd_fx == FX_MATRIX || s_lcd_fx == FX_STRIPES);   /* (patterns need whole pixels: SIZE SHARP) */
#else
    return s_lcd_fx != FX_OFF;
#endif
}
static inline void lcd_fx_derive(void)             /* s_lcd_look / s_pixel_filter from LCD EFFECT (and SIZE SHARP on the 1.54) */
{
    s_lcd_look = s_lcd_colours;
#if CONFIG_TAMANEST_BOARD_LCD154
    s_pixel_filter = !s_sharp ? 0 : s_lcd_fx == FX_MATRIX ? 2 : s_lcd_fx == FX_STRIPES ? 1 : 3;   /* (3 = 4x, no pattern) */
#else
    s_pixel_filter = s_lcd_fx == FX_MATRIX ? 2 : s_lcd_fx == FX_STRIPES ? 1 : 0;
#endif
}
static const char *const FILTER_STRENGTH_NAME[] = { "1X", "2X", "3X" };
static const char *const DRAW_MODE_NAME[3] = { "AUTHENTIC", "BALANCED", "SMOOTH" };
static volatile bool s_ready_big;                 /* a big window (2048+ pixels) finished since the last frame */
static char s_accessory_custom_shell[64];
static bool s_accessory_clock_sync = true;
static int s_accessory_tone = 0;
static int s_accessory_shell = 1; /* OFF by default */
static int s_size_q = 12;                         /* SIZE: game scale in quarters: 12 = 3x (default), 13, 14, 15 = 3.75x (fullscreen) */
static bool s_round_corners = true;
static uint16_t s_border_ui_col;
static int s_area, s_ax;                          /* game area width/height on the panel and its left/top edge */
#define FRAME_EDGE_PX 3
static __attribute__((noinline,optimize("Os"))) int screen_corner_inset_at(int y,int ax,int area)
{
    const int radius=!s_round_corners?0:area==384?27:area==448?59:
        area==384+2*FRAME_EDGE_PX?27+FRAME_EDGE_PX:
        area==448+2*FRAME_EDGE_PX?59+FRAME_EDGE_PX:0;
    int d=y-ax;
    if(d>=area-radius) d=area-1-d;
    if(radius<=0 || d>=radius || d<0) return 0;
    const int rise=radius-d, limit=radius*radius-rise*rise;
    int x=0;
    while(x<radius && x*x<limit) ++x;
    return radius-x;
}
static int screen_corner_inset(int y) { return screen_corner_inset_at(y,s_ax,s_area); }
static __attribute__((noinline,optimize("Os"))) void rounded_game_row(uint16_t *line,int y,int x0,int x1,int ax,int area)
{
    if(!s_round_corners || (area!=384 && area!=448)) return;
    const int cut=screen_corner_inset_at(y,ax,area);
    const int left=ax+cut,right=ax+area-cut;
    const int outer_cut=screen_corner_inset_at(y,ax-FRAME_EDGE_PX,area+2*FRAME_EDGE_PX);
    const int outer_left=ax-FRAME_EDGE_PX+outer_cut;
    const int outer_right=ax+area+FRAME_EDGE_PX-outer_cut;
    const uint16_t outer=area==384?__builtin_bswap16(s_border_ui_col):0;
    for(int x=x0;x<x1;++x)
        if(x<left || x>=right)
            line[x-x0]=(x>=outer_left && x<outer_right)?0:outer;
}
static __attribute__((noinline,optimize("Os"))) void rounded_menu_edge(uint16_t *row,int y,bool swap)
{
    if(!s_round_corners || s_area==480 || y<s_ax-FRAME_EDGE_PX || y>=s_ax+s_area+FRAME_EDGE_PX) return;
    const int cut=screen_corner_inset(y);
    const int outer_cut=screen_corner_inset_at(y,s_ax-FRAME_EDGE_PX,s_area+2*FRAME_EDGE_PX);
    const int outer_left=s_ax-FRAME_EDGE_PX+outer_cut;
    const int outer_right=s_ax+s_area+FRAME_EDGE_PX-outer_cut;
    uint16_t outer=s_area==384?s_border_ui_col:0;
    if(swap) outer=__builtin_bswap16(outer);
    int left=s_ax+cut,right=s_ax+s_area-cut;
    for(int x=s_ax-FRAME_EDGE_PX;x<s_ax+s_area+FRAME_EDGE_PX;++x)
        if(y<s_ax || y>=s_ax+s_area || x<left || x>=right)
            row[x]=(x>=outer_left && x<outer_right)?0:outer;
}
static uint8_t s_srcx[480], s_edge[480];          /* panel pixel -> game pixel; 1 = last panel pixel of a game pixel (LCD grid) */
static uint16_t s_pstart[GRAM_W + 1];             /* first panel pixel of each game pixel */
static bool s_cls;                                 /* (declared again below with its note) */
static int pix_rom_count(void);
static int smart_find(const char **paths, const char **labels);
static void pix_menu(void);
static int paradise_rom_count(void);
static void paradise_menu(void);
static void smart_menu(void);
static void accessory_family_status(int family, char *sub, size_t size);
static void size_tables(void)
{
    s_area = GRAM_W * s_size_q / 4; s_area &= ~1; s_ax = ((480 - s_area) / 2) & ~1;   /* 480 = SCR_W */
    if (s_cls && cls_is_pmini()) {
        /* Pokemon mini (2026-12-13): its 96x64 screen at a whole number of panel pixels each - 4 (PERFECT, LARGE) or
         * 5 (FULL) - in the middle of the game square; classic_game.c places it in the picture to match */
        const int sc = s_area >= 480 ? 5 : s_area >= 384 ? 4 : s_area >= 256 ? 2 : 1, n = s_area / sc;
        for (int p = 0; p < s_area; p++) s_srcx[p] = (uint8_t)(p / sc < GRAM_W ? p / sc : GRAM_W - 1);
        cls_pm_layout(n);
    } else
    for (int p = 0; p < s_area; p++) s_srcx[p] = (uint8_t)(p * GRAM_W / s_area);
    for (int p = 0; p < s_area; p++) s_edge[p] = (p + 1 == s_area) || s_srcx[p + 1] != s_srcx[p];
    for (int sx = 0, p = 0; sx <= GRAM_W; sx++) { while (p < s_area && s_srcx[p] < sx) p++; s_pstart[sx] = (uint16_t)p; }
}
static bool s_shell_on = true;                    /* SHELL: coloured border around the game */
static bool s_battery_on = true;                  /* BATTERY: indicator during play */
static uint16_t s_shell_rom_col;                  /* this ROM's shell colour */
static int s_shell_sel;                           /* this game's SHELL choice: 0 AUTO (s_shell_rom_col), 1 OFF, 2.. SHELLS[] then
                                                   * the player's own colours (SD:/shells.txt); -1 = own colour s_shell_col no longer in the file */
static uint16_t s_shell_col;
static void shell_load(const char *filename);     /* (2026-12-06, issue #12) per-game shell colour */
static void clock_sync_load(const char *filename);   /* (2026-12-16) per-game CLOCK SYNC */
#include "classic/classic_audio.h"
#include "dmc_piezo.h"            /* (Rurounik R26) Digimon Color / Pendulum Color buzzer */
/* AUDIO (2026-12-08, Rurounik's sound modes): CL_AUDIO_ORIGINAL (TamaNest's square wave / Meets-On piezo model),
 * CL_AUDIO_FILTERED, CL_AUDIO_ENHANCED (classic_audio.h). Per game in NVS settings "au<fnv of file name>", default
 * PIEZO on ON/Meets and M!X, ENHANCED on other games. Menus return to ORIGINAL. */
static volatile uint8_t s_audio_mode;
static volatile bool s_dmc_active;  /* (Rurounik R26) a Digimon Color / Pendulum Color game: GPCE4 owns its CPU, so s_emu stays NULL */
/* (Rurounik DigiNOW2.4) the DMC/PenC worker is paused throughout the Quick Menu. These hooks
 * only read the last complete panel image and the Digimon colour profile. */
static bool dc_has_frame, dc_show_sample;
static void dc_menu_ink(uint16_t colour, uint16_t *ink, uint16_t *gap);
static void dc_sample_row(uint16_t *row, int y);
static void dc_shell_preview(void);
/* CLOCK SYNC (2026-12-16, owner): per game, ON by default. ON = the game's clock follows the board's date and time (set
 * at start, put back when the game changes it); OFF = the game keeps its own clock (it stops while the game is not
 * running, like the toy with flat batteries). s_clk_resync: switched back ON in a game - put the board time back now. */
static volatile bool s_clock_sync = true, s_clk_resync;
#define AU_PIEZO CL_AUDIO_COUNT                   /* (Rurounik R19, 2026-12-15) colour games: the Meets/On buzzer sound */
static void skin_shell_free(void);                 /* (2026-12-06) players' own pictures, SD:/skins */
static __attribute__((noinline, optimize("Os"))) void skin_shell_prepare(const char *filename, int mode);
static void skin_classic_load(const char *filename);
static void cpal_load(const char *filename);        /* (2026-12-08) classic PALETTE, per game */
static void skin_classic_free(void);
static bool s_touch_game;                          /* a game uses the touch screen (Yasashii's buttons) */
static void touch_enable(bool on);
static bool touch_panel(int *px, int *py);
enum { TG_TL, TG_TR, TG_BL, TG_BR, TG_LEFT, TG_RIGHT,
       TG_L_UP, TG_L_DOWN, TG_R_UP, TG_R_DOWN,
       TG_SWIPE_UP, TG_SWIPE_DOWN, TG_SWIPE_L, TG_SWIPE_R, TG_DOUBLE,
       TG_TOP, TG_BOTTOM, TG_HOLD, TG_TOP_L, TG_TOP_R, TG_BOT_L, TG_BOT_R, TG_COUNT };
enum { TA_OFF, TA_A, TA_B, TA_C, TA_AB, TA_AC, TA_BC, TA_ABC,
       TA_VOL_UP, TA_VOL_DOWN, TA_BRIGHT_UP, TA_BRIGHT_DOWN, TA_CARE, TA_QUICK,
       TA_DEFAULT, TA_COUNT };
static bool s_touch_controls = true;               /* global touch switch; gestures are unbound until assigned */
static bool s_touch_keyboard;
static bool s_touch_list_active;
static uint8_t s_touch_bind[TG_COUNT] = {
    [TG_L_UP] = TA_VOL_UP, [TG_L_DOWN] = TA_VOL_DOWN,
    [TG_R_UP] = TA_BRIGHT_UP, [TG_R_DOWN] = TA_BRIGHT_DOWN,
    [TG_SWIPE_DOWN] = TA_QUICK, [TG_DOUBLE] = TA_CARE
};
static uint8_t s_key_bind[3] = { TA_DEFAULT, TA_DEFAULT, TA_DEFAULT };
static uint8_t s_combo_bind[4] = { TA_OFF, TA_AC, TA_OFF, TA_OFF };
static volatile bool s_quick_key_req, s_care_key_req;
static void control_feature_trigger(uint8_t action);
static uint8_t control_key_mask(uint8_t action)
{
    static const uint8_t masks[] = { 0, 1, 2, 4, 3, 5, 6, 7 };
    return action < sizeof masks ? masks[action] : 0;
}
static int control_combo_index(uint8_t physical)
{
    switch (physical) {
    case 3: return 0; case 5: return 1; case 6: return 2; case 7: return 3;
    default: return -1;
    }
}
static uint8_t touch_control_poll(void);
static void pad_reset(void);
static volatile bool s_pad_redraw;                /* Yasashii's buttons must be drawn again (display task) */
static void pad_border_draw(void);
static int s_loader = 1;                           /* loading animation: 0 ROLL (end over end), 1 SPIN (default, owner 2026-11-23), 2 PET (the game's pet walks, 2026-12-14); NVS settings/loader */
static int s_menu_bar = 2;                         /* launcher top bar: 0 plain, 1 light band, 2 dark band (default), 3 light band + line,
                                                    * 4 mid band with light text, 5 a line only */
static int s_rom_order;                            /* ROM list: 0 oldest, 1 newest, 2 A-Z, 3 most, 4 recent */
static int s_rom_sort = 1;                         /* Automatically sort loose ROMs into their model folders. */
static const bool s_heart_out = false;             /* status bars: heart inside the 4-bowl height (IN, owner's pick 2026-11-22) */
static bool s_bars_on = true;                     /* STATUS BARS: hunger bowls left, happiness gauge right (Plus Color) */
static volatile bool s_bars_redraw;
#define OSC3_4U 30000000u                          /* 4U / 4U+ crystal (Paramix-Studio: "the 4U runs at 30 MHz"); was 18.432 MHz
                                                    * like the iD L until 2026-11-22, so 4U+ ran at ~61% speed */
static bool s_hexa;                                /* Hexagontchi: no date copy / clock put-back (it writes its clock every
                                                    * 1.5 s; the put-back made the time jump), no status bars (own stats) */
static bool s_date_plus;                          /* the running game is Plus Color (date copy address, status bars) */
static uint32_t s_pet_shift;                       /* Hexagontchi: its pet block (save 0x84128) and date copy (0x84173) sit 4 bytes
                                                    * later than Plus Color's (0x84124 / 0x8416f) - from its save and date code */
static volatile int s_bar_hunger = -1, s_bar_happy = -1, s_bar_loc = -1;
static volatile int s_bar_game;                    /* status bars for: 0 none, 1 Plus Color, 2 P's, 3 iD L, 4 4U/4U+, 5 Meets/On */
static volatile bool s_bars_wait_frame;            /* home <-> away: switch the bars with the first big screen update */
static volatile int s_bars_shown_loc = 0;          /* the location the bars currently follow (1 = away: hidden) */
static int64_t s_bars_wait_since;
static bool s_game_clock = true;                  /* GAME CLOCK: time in the top-left border during play */
static bool s_bat_sk;                              /* battery while a shell picture is used */
static volatile bool s_fast_menus = true;          /* ON/Meets: accelerate native fills during a short menu transition */
static volatile bool s_clock_redraw;
/* SCREENSHOT countdown (owner 2026-11-23): quick menu -> 3, 2, 1 in the border clock -> picture -> camera + OK */
static volatile int64_t s_shot_at;                 /* when to take it (0 = no countdown) */
static volatile int s_shot_show;                   /* border clock shows: 0 the time, 1..3 countdown, -1 OK, -2 failed */
static volatile bool s_shot_req_grab, s_shot_grabbed;   /* ui -> display task: copy the picture; display -> ui: done */
static void shot_grab(void);
/* SCREENSHOT BUTTON (owner 2026-12-22): instead of the 3 s timer, the quick menu can put a camera button and an X in the
 * border under the game (2.16, normal size, games that do not use the touch screen themselves). A tap on the camera takes
 * the picture at once; the X (or the game's screen going off, or leaving the game) closes it and switches touch off again.
 * The keys stay with the game the whole time. */
static volatile bool s_shotbar_on, s_shotbar_redraw, s_shotbar_req, s_in_quick;   /* (s_in_quick: the quick menu or a live picker is up) */
static volatile int s_shotbar_state;               /* 0 idle, 1 camera pressed, 2 X pressed, 3 "SAVED", 4 "FAILED" */
static void shotbar_draw(void);
static bool shotbar_possible(void);
static bool shot_save(char *name, size_t n);
static volatile bool s_usb_drive;
static volatile int64_t s_ui_poke;                 /* last touch on the screen (counts as activity for menu sleep) */
static bool s_sd_ok;                               /* the SD card mounted (FAT32) */
static esp_err_t s_sd_err;                         /* why not: ESP_FAIL = a card that is not FAT32, else no card */
/* SDMMC otherwise allocates a DMA bounce buffer for every unaligned FAT read.
 * Reserve one while RAM is available so Wi-Fi/UI fragmentation cannot make
 * ROM directory reads fail later with ESP_ERR_NO_MEM. */
static void *s_sd_dma_buf;
static void sd_dma_attach(void)
{
    if (!bsp_sdcard) return;
    if (!s_sd_dma_buf) s_sd_dma_buf=heap_caps_malloc(4096,MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL);
    if (s_sd_dma_buf) bsp_sdcard->host.dma_aligned_buffer=s_sd_dma_buf;
    else ESP_LOGW(TAG,"SD DMA buffer unavailable; card reads may fail under memory pressure");
}
static bool s_game_restored;                       /* the running game came from a save (not a fresh start) */                 /* USB DRIVE mode: the computer owns the SD card - no SD writes, no menu sleep */
/* BUTTONS: where the three keys are when the picture is upright (default BOTTOM, owner 2026-11-22; LEFT / RIGHT for
 * one-handed play added 2026-12-05 after a player's request). NVS settings/flip keeps the old 0 = top, 1 = bottom. */
enum { OR_TOP, OR_BOTTOM, OR_LEFT, OR_RIGHT };
static int s_flip = OR_BOTTOM;
/* raw key bits (A = GPIO left key with the buttons on top) -> A B C in reading order: left to right, or top to bottom
 * on a side. Buttons at the bottom or on the left: the left key with the buttons on top is now on the far end. */
static inline uint8_t key_orient(uint8_t raw)
{
    if (s_flip == OR_BOTTOM || s_flip == OR_LEFT) raw = (uint8_t)((raw & 2) | ((raw & 1) << 2) | ((raw & 4) >> 2));
    return raw;
}
static volatile bool s_vlcd_direct;               /* menus drawn straight to the panel (quick menu over a running game) */
static uint16_t *s_grid_lut;                      /* same, for the gaps between LCD pixels */
static volatile int s_sound = 50;                  /* percent (OFF, 5..100 in 5% steps); default 50 (owner 2026-11-22) */
static volatile bool s_chime_req;                  /* play the Tamagotchi "select" chime (menu preview) */

#define SCR_W 480
#define SCR_H 480
#define GAME_SCALE 3                                   /* 128x128 game screen -> 384x384 */
#define GAME_X ((SCR_W - GRAM_W * GAME_SCALE) / 2)
#define GAME_Y ((SCR_H - GRAM_H * GAME_SCALE) / 2)
#define IC_COG      "\x01"   /* cog: ring with teeth, round hole */
#define IC_EGG      "\x02"   /* egg with a screen and a button */
#define IC_SUN      "\x03"   /* brightness: sun */
#define IC_SOUND    "\x04"   /* sound: speaker */
#define IC_SCREEN   "\x05"   /* screen: rounded display (B) */
#define IC_EXTRAS   "\x06"   /* extras: outlined star with curved sides (E7) */
#define IC_CLOCK    "\x07"   /* date/time, game clock */
#define IC_SIZE     "\x08"   /* size: corner arrows */
#define IC_SATUR    "\x09"   /* saturation: half-filled circle (A) */
#define IC_GRID     "\x0b"   /* LCD shader: pixel grid */
#define IC_ROWS     "\x0c"   /* display: drawing rows */
#define IC_ORIENT   "\x0e"   /* orientation: up/down (D) */
#define IC_HEART    "\x0f"   /* status bars: heart */
#define IC_SHELL    "\x10"   /* shell: frame (B) */
#define IC_BATT     "\x11"   /* battery: upright (C) */
#define IC_SPEED    "\x12"   /* game speed: fast forward */
#define IC_RESTART  "\x13"   /* restart ROM */
#define IC_EXPORT   "\x14"   /* export save */
#define IC_MENUBAR  "\x15"   /* menu bar: window with a top bar */
#define IC_ORDER    "\x16"   /* ROM order: sort */
#define IC_QUICK    "\x17"   /* quick menu: sliders */
#define IC_COIN     "\x18"   /* gotchi points: coin */
#define IC_GMARK    "\x19"   /* Gotchi Points mark (after a number) */
#define IC_TOOLS    "\x1a"   /* EZTOOLS: heart flower */
#define IC_HOME     "\x1b"   /* TamaNest (top menu): egg in a nest */
#define IC_QUIT     "\x1c"   /* save & quit: door with a knob */
#define IC_USB      "\x1d"   /* USB drive: USB trident */
#define IC_POWER    "\x1e"   /* power off: power symbol */
#define IC_UPDATE   "\x1f"   /* update: turning arrows */
#define IC_WIFI     "\x7f"   /* Wi-Fi: arcs (character 127; 1..31 are all used) */
#define IC_FAST     "\x81"   /* fast load: lightning bolt */
#define IC_ABOUT    "\x82"   /* about: i in a circle */
#define IC_DLC      "\x83"   /* DLC: gift box */
#define IC_ZONE     "\x84"   /* time zone: globe */
#define IC_CAMERA   "\x85"   /* screenshot: camera */
#define IC_KSHIFT   "\x86"   /* keyboard: shift (capital letters) */
#define IC_KSPACE   "\x87"   /* keyboard: space */
#define IC_KDEL     "\x88"   /* keyboard: delete */
#define IC_KEYE     "\x89"   /* keyboard: show / hide the password */
#define IC_XFER     "\x8a"   /* FILE TRANSFER: up and down arrows (owner 2026-11-24) */
#define IC_PLAY     "\x8b"   /* SET THE TIME?: CONTINUE FROM / KEEP (play arrow, owner 2026-12-05) */
#define IC_LATER    "\x8c"   /* SET THE TIME?: LATER (hourglass, owner 2026-12-05) */
#define IC_FOLDER   "\x8d"   /* SETTINGS > ROM FOLDERS (2026-12-06) */
#define IC_CLASSIC  "\x8f"   /* CLASSIC TMGC: a round pet face (2026-12-07; was an egg toy on a keychain ring) */
#define IC_THEME    "\x8e"   /* SETTINGS > MENUS > THEME: paint palette (2026-12-06) */
#define IC_AUDIO    "\x90"   /* quick menu > AUDIO: two beamed notes (2026-12-08) */
#define IC_PALETTE  "\x91"   /* quick menu > PALETTE (classics): paint brush (2026-12-08) */
#define IC_TEXTCOL "\x96"    /* SHELL > TEXT COLOUR (2026-12-21) */
#define IC_GROW "\x97"       /* EZTOOLS > EZGROW (2026-12-21) */
#define IC_DEKA "\x98"       /* EZTOOLS > VIRTUAL DEKA (2026-12-21) */
#define IC_PLUS "\x99"
#define IC_INTRAY "\x9a"
#define IC_EJECT "\x9b"
#define IC_PHONE "\x9c"
#define IC_KEYB "\x9d"
#define IC_BIN "\x9e"
#define IC_SCAN "\x9f"          /* (friends_link.c writes "\x9f" / "\xa0" / "\xa1" itself) */
#define IC_FRIENDS "\xa0"
#define IC_CANCEL "\xa1"
#define IC_BACK "\xa2"
#define IC_DIGI "\xa3"      /* CLASSIC DIGIMON: a baby blob with two tufts (2026-12-22, our own drawing, B2) */
#define IC_CDIGI "\xa4"     /* COLOUR DIGIMON: a little d-pet device (2026-12-22, our own drawing) */
#define IC_OTHER "\xa5"     /* CLASSIC OTHER: four squares (2026-12-22) */
#define IC_NFC "\x95"        /* quick menu > GAME > BUMP (4U / 4U+): contactless waves (2026-12-19) */
#define IC_MOON "\x94"       /* SETTINGS > MENUS > DARK MODE: a crescent moon (2026-12-18) */
#define IC_CHILD "\x93"      /* a setting that belongs to the one above (INTENSITY under LCD EFFECT): a down-right arrow (2026-12-15) */
#define IC_PICSHELL "\x92"   /* quick menu > SHELL > CUSTOM SHELLS: a framed picture (2026-12-14) */
#define IC_LOADING  "\x80"   /* loading animation: egg over a progress bar (characters from 128 on are icons too) */
#define VL 160                                          /* virtual LCD for menus: 160x160, scaled 3x */

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

/* Menu palette (green LCD). Index: 0 background, 1 faded text, 2 dark text/lines, 3 highlight bar.
 * MENU COLOUR themes (2026-12-06, player request) replace these four and the three menu-coloured extras (XYEAR,
 * XSHINE, XSPOTSH) - see THEMES[] / theme_apply(). */
static uint16_t PAL[4] = {
    RGB565(0xA8, 0xD4, 0x7C),
    RGB565(0x80, 0xA8, 0x62),
    RGB565(0x1C, 0x2A, 0x14),
    RGB565(0x8E, 0xBA, 0x68),
};
/* Same colours, slightly darker: the thin gaps between LCD pixels (PAL_GRID, defined with the themes below) */
/* Extra colours for the virtual LCD (indices 4..): full-colour screens such as the low-battery screen.
 * They go through the same SATURATION / LCD SHADER tables as the games. */
enum { XN = 4, XW, XY, XLY, XDY, XPK, XBL, XLB, XRD, XGR, XLG, XOR, XCY, XST, XTN, XCE, XGN, XYEAR, XSHINE, XSPOTSH, XDKBAR,
       XSW0, XCP0 = XSW0 + 64, XPAL_END = XCP0 + 4 };   /* (classic PALETTE: 64 swatches, 4 custom tones) */
static uint16_t XPAL[XPAL_END - 4] = {
    RGB565(0, 0, 98), RGB565(255, 255, 255), RGB565(255, 226, 60), RGB565(255, 248, 170), RGB565(236, 170, 20),
    RGB565(255, 150, 190), RGB565(90, 170, 255), RGB565(200, 230, 255), RGB565(255, 70, 70), RGB565(150, 150, 160),
    RGB565(210, 210, 220), RGB565(255, 150, 30), RGB565(120, 220, 230), RGB565(255, 194, 255), RGB565(255, 230, 140),
    RGB565(0, 200, 210), RGB565(60, 190, 90),
    RGB565(0x46, 0x5e, 0x34),                      /* XYEAR: mid-dark menu green (year on the highlighted row) */
    RGB565(0xD2, 0xEC, 0xB0),                      /* XSHINE: loading egg's shine (lighter than the menu's lightest green) */
    RGB565(0x70, 0x96, 0x56),                      /* XSPOTSH: loading egg's spots in its shadow */
    RGB565(0x0A, 0x0B, 0x0E) };                    /* XDKBAR: DARK menu bar under the DARK theme (darker than its background) */
/* MENU COLOUR themes: background, faded, dark text, highlight bar, then XYEAR, XSHINE, XSPOTSH. Each keeps the green's
 * brightness steps (light background, mid shades, near-black text) so every screen stays readable. Listed in colour order
 * (greens, blues, purples, pinks light to dark, warm, neutral). NVS settings/themename stores the NAME, so themes can be
 * reordered or added anywhere; renaming one resets players who chose it to GREEN. */
typedef struct { const char *n; uint16_t c[7]; } MenuTheme;
static const MenuTheme THEMES[] = {
    { "GREEN",    { RGB565(0xA8, 0xD4, 0x7C), RGB565(0x80, 0xA8, 0x62), RGB565(0x1C, 0x2A, 0x14), RGB565(0x8E, 0xBA, 0x68),
                    RGB565(0x46, 0x5E, 0x34), RGB565(0xD2, 0xEC, 0xB0), RGB565(0x70, 0x96, 0x56) } },
    { "MINT",     { RGB565(0xB4, 0xE6, 0xCC), RGB565(0x86, 0xBA, 0xA0), RGB565(0x12, 0x34, 0x26), RGB565(0x9C, 0xD4, 0xB8),
                    RGB565(0x3E, 0x6E, 0x58), RGB565(0xDC, 0xF6, 0xE8), RGB565(0x74, 0xA8, 0x8E) } },
    { "SEA GLASS", { RGB565(0x9E, 0xDC, 0xD0), RGB565(0x72, 0xAE, 0xA2), RGB565(0x0E, 0x30, 0x2C), RGB565(0x86, 0xCA, 0xBC),
                    RGB565(0x34, 0x66, 0x5E), RGB565(0xCE, 0xF0, 0xEA), RGB565(0x60, 0x9C, 0x90) } },
    { "BLUE",     { RGB565(0x9C, 0xC8, 0xE8), RGB565(0x74, 0x9E, 0xC2), RGB565(0x10, 0x22, 0x3A), RGB565(0x84, 0xB2, 0xD8),
                    RGB565(0x34, 0x52, 0x74), RGB565(0xCC, 0xE4, 0xF6), RGB565(0x62, 0x8C, 0xB0) } },
    { "LAVENDER", { RGB565(0xC8, 0xB8, 0xEC), RGB565(0x9C, 0x8C, 0xC6), RGB565(0x26, 0x18, 0x42), RGB565(0xB4, 0xA2, 0xDE),
                    RGB565(0x56, 0x46, 0x80), RGB565(0xE4, 0xDA, 0xF8), RGB565(0x8A, 0x78, 0xB8) } },
    { "PASTEL PINK", { RGB565(0xF8, 0xD4, 0xE0), RGB565(0xD4, 0xA4, 0xB6), RGB565(0x46, 0x24, 0x32), RGB565(0xEC, 0xBC, 0xCE),
                    RGB565(0x86, 0x52, 0x66), RGB565(0xFC, 0xEA, 0xF0), RGB565(0xC0, 0x8E, 0xA2) } },
    { "PINK",     { RGB565(0xF2, 0xB6, 0xCC), RGB565(0xC8, 0x88, 0xA2), RGB565(0x3A, 0x14, 0x26), RGB565(0xE0, 0x9C, 0xB8),
                    RGB565(0x7A, 0x3A, 0x56), RGB565(0xFA, 0xDA, 0xE6), RGB565(0xB0, 0x70, 0x8A) } },
    { "BERRY",    { RGB565(0xE2, 0x9A, 0xB6), RGB565(0xB6, 0x6C, 0x8A), RGB565(0x3E, 0x0C, 0x20), RGB565(0xD0, 0x80, 0xA0),
                    RGB565(0x7C, 0x2A, 0x4A), RGB565(0xF2, 0xC8, 0xD8), RGB565(0xA4, 0x5A, 0x78) } },
    { "AMBER",    { RGB565(0xF0, 0xC8, 0x70), RGB565(0xC4, 0x9C, 0x4C), RGB565(0x3A, 0x24, 0x08), RGB565(0xE0, 0xB4, 0x5C),
                    RGB565(0x7A, 0x56, 0x1C), RGB565(0xF8, 0xE4, 0xB0), RGB565(0xB4, 0x8A, 0x40) } },
    { "GREY",     { RGB565(0xC4, 0xC8, 0xBC), RGB565(0x98, 0x9C, 0x90), RGB565(0x22, 0x24, 0x20), RGB565(0xB0, 0xB4, 0xA8),
                    RGB565(0x52, 0x56, 0x4E), RGB565(0xE2, 0xE4, 0xDC), RGB565(0x88, 0x8C, 0x80) } },
};
#define THEME_N ((int)(sizeof THEMES / sizeof THEMES[0]))
static int s_theme;
static bool s_theme_dark;                          /* DARK MODE (2026-12-18, Discord request): light text on a dark background */
static uint16_t PAL_GRID[4];
static __attribute__((noinline, optimize("Os"))) void theme_apply(void)
{
    if (s_theme < 0 || s_theme >= THEME_N) s_theme = 0;
    const uint16_t *t = THEMES[s_theme].c;
    uint16_t c[8];
    memcpy(c, t, 7 * sizeof c[0]);
    if (s_theme_dark) {                            /* DARK MODE: the same colour, the steps the other way round - background */
        const int R = ((t[0] >> 11) & 31) << 3, G = ((t[0] >> 5) & 63) << 2, B = (t[0] & 31) << 3;   /* and bars dark, */
        #define DK(k)    RGB565(R * (k) / 100, G * (k) / 100, B * (k) / 100)                           /* text light */
        #define LT(k)    RGB565(R + (255 - R) * (k) / 100, G + (255 - G) * (k) / 100, B + (255 - B) * (k) / 100)
        c[0] = RGB565(0, 0, 0); c[1] = DK(60); c[2] = LT(60); c[3] = DK(28);
        c[4] = DK(85);                             /* XYEAR: between the faded and the light text */
        c[5] = DK(78); c[6] = DK(44);              /* the loading egg is light here: its shade and spot-in-shade */
        XPAL[XDKBAR - 4] = RGB565(0, 0, 0);
        #undef DK
        #undef LT
    }
    for (int i = 0; i < 4; i++) {
        PAL[i] = c[i];
        uint32_t r = (c[i] >> 11) & 31, g = (c[i] >> 5) & 63, b = c[i] & 31;
        PAL_GRID[i] = (uint16_t)(((r * 7 / 8) << 11) | ((g * 7 / 8) << 5) | (b * 7 / 8));
    }
    XPAL[XYEAR - 4] = c[4]; XPAL[XSHINE - 4] = c[5]; XPAL[XSPOTSH - 4] = c[6];
}

/* ------------------------------------------------------------------------------------------------ */
/* State                                                                                             */
/* ------------------------------------------------------------------------------------------------ */

static Emu *s_emu = NULL;
static Emu *s_emu_buf = NULL;
static bool s_t18;                                 /* the running game is a Tamagotchi Meets / On (T18 core, t18_game.c); s_emu is NULL then */
static volatile bool s_t18_scr_on;                 /* its screen is lit (emulator task) */
static bool s_cls;                                 /* the running game is a classic (CLASSIC TMGC, classic_game.c); s_emu is NULL then */
static volatile bool s_cls_scr_on;
/* SCREEN OFF (classic toys; see cls_off_step) */
static int s_cls_off_s = 50;                       /* seconds, 0 = never (2026-12-21, owner: default 50 s, was 2 min) */
static bool s_bump_free;                          /* Friends: the game's daily bump limit off (BUMP LIMIT OFF) */
static volatile bool s_cls_dark;                  /* blanked by SCREEN OFF (not by the game) */
static int64_t s_cls_act;                         /* last button press / sound (ESP time) */
static uint8_t s_cls_wake_hide;                   /* keys that woke the screen: hidden from the game until released */
static bool s_emu_lent;                            /* emulator memory lent to Wi-Fi (phone setup) */   /* allocated once at boot, in fast internal RAM */
static uint8_t *s_ovl_pool = NULL;
static volatile bool s_emu_running = false;
static volatile bool s_emu_task_alive = false;
static volatile uint8_t s_btn_mask = 0;          /* bit0 A, bit1 B, bit2 C, as the game sees them */
/* 2026-12-03 BUTTON QUEUE for Meets/On (idea and design: Rurounik's tg18_input.h; this is TamaNest's own version): every
 * change of the buttons goes into a queue (UI task) and reaches the game in order, each held for at least 32 ms (press) /
 * 16 ms (release) of the game's time - quick taps and taps while the emulator catches up after a busy moment were lost
 * or too short for the game's debounce. Full queue: back to the current state (no stale presses replayed). */
#define KQ_N 64
#define KQ_PRESS_NS 32000000ULL
#define KQ_RELEASE_NS 16000000ULL
static volatile uint8_t s_kq[KQ_N]; static volatile uint32_t s_kq_head, s_kq_tail, s_kq_lost; static volatile uint8_t s_kq_last, s_kq_over;
static void kq_reset(void) { s_kq_tail = s_kq_head; s_kq_last = 0; s_kq_over = 0; }
static void kq_push(uint8_t m)        /* UI task */
{
    if (m == s_kq_last) return;
    s_kq_last = m;
    if (s_kq_head - s_kq_tail >= KQ_N) { s_kq_over = 1; s_kq_lost++; return; }
    s_kq[s_kq_head % KQ_N] = m;
    __asm__ volatile("memw");
    s_kq_head = s_kq_head + 1;
}
/* Shared M!X button latch, driven by executed guest time. */
static inline void mix_key_step(uint64_t ns,uint8_t *mask,uint64_t *until)
{
    if (s_kq_over) { s_kq_tail=s_kq_head; s_kq_over=0; *until=0; }
    if (ns<*until) return;
    uint8_t next=s_btn_mask;
    if (s_kq_tail!=s_kq_head) {
        next=s_kq[s_kq_tail%KQ_N]; s_kq_tail++;
    }
    if (next!=*mask) {
        *until=ns+((next&~*mask) ? KQ_PRESS_NS:KQ_RELEASE_NS);
        *mask=next;
    }
}
static esp_partition_mmap_handle_t s_mmap_handle = 0;
static bool s_rom_is_mmap = false;

static uint16_t *s_fb = NULL;                     /* the whole screen, 480x480 RGB565, in PSRAM */
static lv_image_dsc_t s_fb_dsc;
static lv_obj_t *s_fb_img = NULL;
static uint8_t *s_vlcd;                           /* virtual LCD for menus (palette indices), VL x VL, in PSRAM */

static esp_codec_dev_handle_t s_spk_dev = NULL;
static volatile uint32_t s_tone_hz = 0;

/* ------------------------------------------------------------------------------------------------ */
/* ROM names and device types                                                                       */
/* ------------------------------------------------------------------------------------------------ */

static void str_lower(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; src[i] && i + 1 < n; i++) dst[i] = (char)tolower((unsigned char)src[i]);
    dst[i] = 0;
}

static bool ends_with_ci(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && strcasecmp(s + a - b, suffix) == 0;
}
static bool name_has(const char *filename, const char *what)
{
    char low[128];
    str_lower(low, filename, sizeof low);
    return strstr(low, what) != NULL;
}


/* Friendly menu name for a ROM file, like the tamagotchi.vn launcher */
static __attribute__((noinline, optimize("Os"))) void rom_name_guess(const char *file, char *out, size_t n)   /* (fallback for unknown ROMs) */
{
    if (name_has(file, "hexa"))                         snprintf(out, n, "HEXAGONTCHI");
    else if (name_has(file, "color") || name_has(file, "plus")) snprintf(out, n, "PLUS COLOR");
    else if (name_has(file, "4u"))                      snprintf(out, n, "TMGC 4U(+)");
    else if (name_has(file, "idl") || name_has(file, "id l") || name_has(file, "id_l")) snprintf(out, n, "TMGC iDL");
    else if (name_has(file, "ps") || name_has(file, "p's")) snprintf(out, n, "TMGC P's");
    else if (name_has(file, "id"))                      snprintf(out, n, "TMGC iD");
    else {
        size_t i = 0;
        for (; file[i] && file[i] != '.' && i + 1 < n; i++) out[i] = (char)toupper((unsigned char)file[i]);
        out[i] = 0;
    }
    if (strlen(out) > 19) out[19] = 0;      /* 20 characters fit on a line */
}

/* ---- Identifying a ROM by its content (2026-11-21) ----
 * Family from the start-up vector: Plus Color family ROMs start at 0xC0xxxx (the 4 MB ROM, often stored twice
 * in an 8 MB file), iD family ROMs at 0x024xxxxx (8 MB, code 4 MB in), M!X at 0x021xxxxx (vectors at offset zero).
 * Exact model from an FNV-1a fingerprint
 * of the 64 KB of code at that start (KNOWN_ROMS; add new dumps here). Unknown ROMs fall back to their family
 * and then to the file name. Everything per game (CPU profile, 4U NFC chip, name, year, shell colour, date
 * handling, status bars) follows the model. */
typedef enum { M_UNKNOWN = 0, M_PLUS, M_HEXA, M_ID, M_IDL, M_PS, M_4U, M_4UP, M_IDM, M_IDL15, M_IDLSP, M_ON, M_MEETS, M_SOME, M_MIX, M_DMC, M_PENC } RomModel;
typedef struct { RomModel m; int family; uint32_t fp, rv; bool known, unsupported; } RomInfo;   /* unsupported: a file in no family we can run (2026-12-21) */
static __attribute__((noinline, optimize("Os"))) void rom_path(char *out, size_t n, const char *file);   /* /sdcard/roms[/<folder>]/<file> (ROM folders, 2026-12-06) */   /* family: 0 unknown, 1 Plus Color, 2 iD, 3 TG18 (Meets / On, T18 core) */
static const struct { RomModel m; const char *name, *year; } MODEL_INFO[] = {
    { M_UNKNOWN, "", "" },                { M_PLUS, "PLUS COLOR", "2008" },  { M_HEXA, "HEXAGONTCHI", "2009" },
    { M_ID, "TMGC iD", "2009" },          { M_IDL, "TMGC iDL", "2011" },     { M_PS, "TMGC P's", "2012" },
    { M_4U, "TMGC 4U", "2014" },          { M_4UP, "TMGC 4U+", "2015" },
    /* editions (grouped under their base model by rom_base) */
    { M_IDM, "iD LOVELY MELODY", "2010" }, { M_IDL15, "iDL 15TH ANNIV.", "2011" }, { M_IDLSP, "iDL PRINCESS SPACY", "2012" },
    /* Tamagotchi Meets (Japan 2018) / On (2019): TG18 firmware, T18 core (2026-11-26) */
    { M_ON, "TMGC ON", "2019" },          { M_MEETS, "TMGC MEETS", "2018" },
    { M_SOME, "TMGC SOME", "2019" },     { M_MIX, "TMGC M!X", "2016" },
    { M_DMC, "DIGIMON COLOR", "2023" }, { M_PENC, "PENDULUM COLOR", "2024" } };

/* Retail M!X editions have their vectors at offset zero. Match the image,
 * not a substring like "mix" (also common in tool and export names). */
static const char *mix_edition(uint32_t rv)
{
    switch (rv) {
    case 0x02112D94u: return "MELODY";
    case 0x02112D78u: return "SPACY";
    case 0x02119334u: return "20TH ANNIV.";
    case 0x0211D2D8u: return "SANRIO";
    case 0x0211C794u: return "DREAM";
    case 0x0211DC7Cu: return "DREAM PURPLE";
    case 0x02131190u: return "GIFT";
    default: return NULL;
    }
}
/* Model by the game's reset vector (the first word of its vector table) - the same in every language and dump, so
 * translations are recognised too (2026-11-22; vectors from tamaemu's device map and Paramix Studio's tables). */
static const struct { uint32_t rv; RomModel m; } RV_ROMS[] = {
    { 0x00C2F0ECu, M_PLUS }, { 0x00C4215Eu, M_HEXA }, { 0x00C907FAu, M_ID }, { 0x00C939EAu, M_IDM },
    { 0x024CA8FEu, M_IDL }, { 0x024CA942u, M_IDL }, { 0x024CAA72u, M_IDL }, { 0x024BD18Au, M_IDL15 }, { 0x024C14F6u, M_IDLSP },
    { 0x024FDFE6u, M_PS }, { 0x024C680Au, M_4U }, { 0x024F6256u, M_4UP } };
static const struct { uint32_t fp; RomModel m; const char *what; } KNOWN_ROMS[] = {
    { 0xf15b2166u, M_PLUS, "Plus Color (English)" },
    { 0xa7355d44u, M_HEXA, "Hexagontchi (English)" },
    { 0x7827443bu, M_IDL,  "iD L (English)" },
    { 0x0add38edu, M_PS,   "P's (English)" },
    { 0xdbdde4d4u, M_4UP,  "4U+ (English)" },
};
static RomModel model_from_name(const char *file, int family)
{
    if (family != 2 && name_has(file, "hexa")) return M_HEXA;
    if (family != 2 && (name_has(file, "color") || name_has(file, "plus"))) return M_PLUS;
    if (family == 1) return M_PLUS;
    if (name_has(file, "4u+") || name_has(file, "4uplus") || name_has(file, "4u_plus")) return M_4UP;
    if (name_has(file, "4u")) return M_4U;
    if (name_has(file, "idl") || name_has(file, "id l") || name_has(file, "id_l")) return M_IDL;
    if (name_has(file, "ps") || name_has(file, "p's")) return M_PS;
    if (name_has(file, "id")) return M_ID;
    return M_UNKNOWN;
}
/* (2026-12-16, owner: the first COLOUR TMGC opening after a restart felt slow) what each ROM file's identification
 * read (start words, size, code fingerprint) is remembered per file (path, size, date) in SD:/saves/rom_index.bin,
 * so after a restart only new or changed files are read (was 64 KB per ROM, every restart). */
static uint32_t rs_fnv(const uint8_t *p, size_t n);
#define ROM_IDX_PATH "/sdcard/saves/rom_index.bin"
#define ROM_IDX_MAX 96
typedef struct { uint32_t key, size, mtime, v0, v4, fp; } RomIdx;
static EXT_RAM_BSS_ATTR RomIdx s_ridx[ROM_IDX_MAX];
static int s_ridx_n = -1; static bool s_ridx_dirty; static int s_ridx_reads;
static void rom_idx_load(void)
{
    if (s_ridx_n >= 0) return;
    s_ridx_n = 0;
    FILE *f = fopen(ROM_IDX_PATH, "rb");
    if (!f) return;
    uint32_t hd[2];
    if (fread(hd, 4, 2, f) == 2 && hd[0] == 0x31584952u && hd[1] <= ROM_IDX_MAX && fread(s_ridx, sizeof s_ridx[0], hd[1], f) == hd[1])
        s_ridx_n = (int)hd[1];
    fclose(f);
}
static void rom_idx_save(void)
{
    if (!s_ridx_dirty) return;
    s_ridx_dirty = false;
    FILE *f = fopen(ROM_IDX_PATH ".tmp", "wb");
    if (!f) return;
    const uint32_t hd[2] = { 0x31584952u, (uint32_t)s_ridx_n };   /* "RIX1" */
    bool ok = fwrite(hd, 4, 2, f) == 2 && fwrite(s_ridx, sizeof s_ridx[0], (size_t)s_ridx_n, f) == (size_t)s_ridx_n;
    if (fclose(f) != 0) ok = false;
    if (ok) { remove(ROM_IDX_PATH); rename(ROM_IDX_PATH ".tmp", ROM_IDX_PATH); } else remove(ROM_IDX_PATH ".tmp");
}
static void tool_msg(const char *title, const char *text, const uint8_t *pic);
static void rom_identify(const char *file, RomInfo *ri)
{
    memset(ri, 0, sizeof *ri);
    char path[160]; rom_path(path, sizeof path, file);
    rom_idx_load();
    struct stat st; const bool have = stat(path, &st) == 0;
    const uint32_t key = rs_fnv((const uint8_t *)path, strlen(path));
    int hit = -1;
    for (int i = 0; have && i < s_ridx_n; i++)
        if (s_ridx[i].key == key) { if (s_ridx[i].size == (uint32_t)st.st_size && s_ridx[i].mtime == (uint32_t)st.st_mtime) hit = i; break; }
    /* An older RIX1 entry knew the header but never hashed this CPU family. */
    if (hit >= 0 && dmc_header(s_ridx[hit].v0, s_ridx[hit].size) && !dmc_title(s_ridx[hit].fp)) hit = -1;
    FILE *f = have && hit < 0 ? fopen(path, "rb") : NULL;
    if (f || hit >= 0) {
        long size; uint32_t v0 = 0, v4 = 0;
        if (hit >= 0) { size = (long)s_ridx[hit].size; v0 = s_ridx[hit].v0; v4 = s_ridx[hit].v4; }
        else {
            s_ridx_reads++;
            fseek(f, 0, SEEK_END); size = ftell(f);
            fseek(f, 0, SEEK_SET); if (fread(&v0, 4, 1, f) != 1) v0 = 0;
            if (size >= 0x400004) { fseek(f, 0x400000, SEEK_SET); if (fread(&v4, 4, 1, f) != 1) v4 = 0; }
        }
        long code = -1;
        /* (2026-12-22, players' iD L English dump: 8,386,560 bytes = 2 KB short of 8 MB; the missing end is blank flash)
         * 8 MB layouts accept files up to 64 KB short - the loaders fill the rest with 0xFF */
        const bool size8 = size >= 0x7F0000 && size <= 0x800000;
        if (dmc_header(v0, size)) {             /* (Rurounik R26) Digimon Color / Pendulum Color cartridge */
            ri->family = 4; ri->m = M_DMC; code = 0;
        } else if (v0 == 0x49495053u && size8) {      /* "SPII": a TG18 image (Meets / On); the name tells which */
            ri->family = 3; ri->known = true;
            ri->m = name_has(file, "some") || name_has(file, "_ko") ? M_SOME : name_has(file, "meets") || name_has(file, "_jp") ? M_MEETS : M_ON;
            {   /* (2026-12-21) the file name can be anything (owner's "pastel_player" was listed as an On): once the game has
                 * run, its pet data address told which model it is (t18_model_learn), remembered per file name */
                char k[16]; snprintf(k, sizeof k, "tg%08lx", (unsigned long)rs_fnv((const uint8_t *)file, strlen(file)));
                nvs_handle_t h; int32_t v = 0;
                if (nvs_open("settings", NVS_READONLY, &h) == ESP_OK) { if (nvs_get_i32(h, k, &v) == ESP_OK && (v == M_ON || v == M_MEETS || v == M_SOME)) ri->m = (RomModel)v; nvs_close(h); }
            }
        } else if (size8 && mix_edition(v0)) {  /* (Rurounik R26) Tamagotchi M!X: its reset vector names the edition */
            ri->family = 2; ri->known = true; ri->m = M_MIX; ri->rv = v0;
        } else if ((v0 & 0xFFC00000u) == 0x00C00000u) { ri->family = 1; code = 0; }
        else if (size8 && (v4 & 0xFF000000u) == 0x02000000u) { ri->family = 2; code = 0x400000; }
        if (code >= 0) {
            uint32_t h = 2166136261u;
            if (hit >= 0) h = s_ridx[hit].fp;
            else {
                uint8_t *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
                fseek(f, code, SEEK_SET);
                for (int k = 0; buf && k < 16; k++) {
                    size_t n = fread(buf, 1, 4096, f);
                    for (size_t j = 0; j < n; j++) h = (h ^ buf[j]) * 16777619u;
                }
                free(buf);
            }
            ri->fp = h;
            if (ri->family == 4) {
                ri->known = dmc_title(h) != NULL;
                if (dmc_is_penc(h)) ri->m = M_PENC;
                ri->rv = v0;
            } else {
                for (size_t i = 0; i < sizeof KNOWN_ROMS / sizeof KNOWN_ROMS[0]; i++)
                    if (KNOWN_ROMS[i].fp == h) { ri->m = KNOWN_ROMS[i].m; ri->known = true; }
                ri->rv = ri->family == 1 ? v0 : v4;
                for (size_t i = 0; i < sizeof RV_ROMS / sizeof RV_ROMS[0]; i++)
                    if (RV_ROMS[i].rv == ri->rv) { ri->m = RV_ROMS[i].m; ri->known = true; }
            }
        }
        if (f) {
            fclose(f);
            int i = 0;
            while (i < s_ridx_n && s_ridx[i].key != key) i++;
            if (i == s_ridx_n) { if (s_ridx_n == ROM_IDX_MAX) { memmove(s_ridx, s_ridx + 1, sizeof s_ridx[0] * (ROM_IDX_MAX - 1)); i = ROM_IDX_MAX - 1; } else s_ridx_n++; }
            s_ridx[i] = (RomIdx){ key, (uint32_t)size, (uint32_t)st.st_mtime, v0, v4, ri->fp };
            s_ridx_dirty = true;
        }
    }
    /* (2026-12-21, owner's m!x test: it started, stopped at once and was not saved, after a 40 s copy into the ROM store that
     * pushed another game out) a file that is none of our families - no TG18 mark, no colour-game start address - is
     * not offered: the list says NOT SUPPORTED YET and choosing it shows why */
    /* (1.14.1: off - players' iD L English dumps 2 KB short of 8 MB were flagged. 2026-12-22: short dumps accepted
     * above; a file in no family is never blocked: choosing it asks whether to START ANYWAY, by its file name as before) */
    ri->unsupported = have && ri->family == 0;
    if (ri->unsupported) ESP_LOGW(TAG, "ROM %s: no known start address (size %ld) - asks before starting", file, (long)st.st_size);
    if (!ri->known && ri->family != 4) {
        ri->m = model_from_name(file, ri->family);
        if (ri->family == 0) ri->family = (ri->m == M_PLUS || ri->m == M_HEXA) ? 1 : 2;   /* no file: as before */
    }
    if (ri->family == 3) { ESP_LOGI(TAG, "ROM %s: %s (TG18 firmware)", file, MODEL_INFO[ri->m].name); return; }
    ESP_LOGI(TAG, "ROM %s: %s (%s layout, start %08lx, fingerprint %08lx%s)", file, MODEL_INFO[ri->m].name[0] ? MODEL_INFO[ri->m].name : "unknown model",
             ri->family == 1 ? "4 MB" : "8 MB", (unsigned long)ri->rv, (unsigned long)ri->fp, ri->known ? ", known" : ", not in the table");
}
#define MAX_ROMS_ID 64
static EXT_RAM_BSS_ATTR char s_ri_file[MAX_ROMS_ID][64];
static EXT_RAM_BSS_ATTR RomInfo s_ri[MAX_ROMS_ID];
static int s_ri_n;
static const RomInfo *rom_info(const char *file)          /* cached per file name */
{
    for (int i = 0; i < s_ri_n; i++) if (!strcmp(s_ri_file[i], file)) return &s_ri[i];
    int k = s_ri_n < MAX_ROMS_ID ? s_ri_n++ : MAX_ROMS_ID - 1;
    snprintf(s_ri_file[k], sizeof s_ri_file[k], "%s", file);
    rom_identify(file, &s_ri[k]);
    return &s_ri[k];
}
/* (2026-12-21) choosing a file TamaNest cannot run: say so instead of starting it (true = not started) */
static __attribute__((noinline, optimize("Os"))) bool rom_unsupported_msg(const char *file);
/* Plus Color family = Plus Color and its editions. iD and iD Melody share their 4 MB memory layout (family 1)
 * but are iD-family games: their own profile (rom_profile). */
static bool rom_is_idc(const char *file) { RomModel m = rom_info(file)->m; return m == M_ID || m == M_IDM; }
static bool rom_is_plus(const char *file) { return rom_info(file)->family == 1 && !rom_is_idc(file); }
static bool rom_is_4u(const char *file) { RomModel m = rom_info(file)->m; return m == M_4U || m == M_4UP; }
static void rom_profile(const char *file, DeviceProfile *d)   /* the device profile for a ROM */
{
    /* (2026-12-11, issue #1) Plus Color and its editions: 2 clock cycles per instruction word. Measured against a real
     * Plus Color's apple game (fall speed and apple spacing): with 1 its CPU-bound minigames ran about twice too fast.
     * Every other game keeps 1 (they run right). */
    tc_cyc_word = rom_is_plus(file) ? 2 : 1;
    if (rom_info(file)->m == M_MIX) tc_profile_mix(d);
    else if (rom_is_idc(file)) tc_profile_id(d, rom_info(file)->m == M_IDM);
    else if (rom_is_plus(file)) {
        tc_profile_plus_color(d);
        /* Hexagontchi reads the debug strap (port P06) the other way round: with Plus Color's setting it started
         * in its debug/test mode (character select instead of the egg, clock settable). tamaemu's profile
         * "plus-color-hexa"; owner's tests 2026-11-22. */
        if (rom_info(file)->m == M_HEXA) d->debug_strap_high = false;
    } else {
        tc_profile_idl(d);
        if (rom_is_4u(file)) { d->nfc_pn512 = true; d->osc3_hz = OSC3_4U; }
    }
}
/* Base model for grouping the ROM list (2026-11-22): editions sit under their base model (Hexagontchi is a Plus
 * Color edition; later iD L 15th / Princess Spacy under iD L, etc.). Unknown ROMs are never grouped. */
static __attribute__((noinline, optimize("Os"))) RomModel rom_base(const char *file)
{
    RomModel m = rom_info(file)->m;
    return m == M_HEXA ? M_PLUS : m == M_IDM ? M_ID : (m == M_IDL15 || m == M_IDLSP) ? M_IDL : m;
}
static __attribute__((noinline, optimize("Os"))) void rom_display_name(const char *file, char *out, size_t n)
{
    const RomInfo *ri = rom_info(file);
    if (ri->family == 4) {
        const char *title = dmc_title(ri->fp);
        snprintf(out, n, "%s", title ? title : "DMC UNKNOWN");
    } else if (ri->m != M_UNKNOWN && (name_has(file, "export") || ends_with_ci(file, ".sav")))   /* an imported export (TamaNest, TamaEmu, Paramix) */
        snprintf(out, n, "%s EXP", MODEL_INFO[ri->m].name);
    else if (ri->m == M_MIX) snprintf(out, n, "M!X %s", mix_edition(ri->rv));
    else if (ri->m == M_ON || ri->m == M_MEETS || ri->m == M_SOME) {   /* the edition from the file name: ON MAGIC, MEETS SWEETS, SOME FAIRY ... */
        static const char *const ED[] = { "magic", "fairy", "wondergarden", "sanrio", "pastel", "sweets", "fantasy" };
        const char *ed = NULL;
        for (size_t i = 0; i < sizeof ED / sizeof ED[0]; i++) if (name_has(file, ED[i])) ed = ED[i];
        if (ed) { snprintf(out, n, "%s %s", ri->m == M_ON ? "ON" : ri->m == M_SOME ? "SOME" : "MEETS", ed); for (char *q = out; *q; q++) *q = (char)toupper((unsigned char)*q); }
        else snprintf(out, n, "%s", MODEL_INFO[ri->m].name);
    }
    else if (ri->m != M_UNKNOWN) snprintf(out, n, "%s", MODEL_INFO[ri->m].name);
    else rom_name_guess(file, out, n);
}

/* ------------------------------------------------------------------------------------------------ */
/* Screen drawing                                                                                    */
/* ------------------------------------------------------------------------------------------------ */

static void screen_flush(void)
{
    lv_obj_invalidate(s_fb_img);
}

static int s_ovpic_n;
static volatile int64_t s_scr_on_t;               /* when the game last switched its screen on */
static volatile bool s_anim_on;                    /* the loading screen draws itself (loading_anim_task) */
static TaskHandle_t s_anim_task;
static void loading_anim_stop(void);
typedef struct { int16_t x,y,w,h; uint8_t colour; } NativeRect;
static NativeRect s_native_rects[48];
static uint8_t s_native_rect_count;
static bool s_capture_native_rects;
/* Third row of the 384 px menu: 35 px of ink in a 56 px row. */
enum { NATIVE_BAR_X = 13, NATIVE_BAR_Y = 48 + 2 * 56 + 10,
       NATIVE_BAR_W = 358, NATIVE_BAR_H = 35, NATIVE_BAR_EDGE = 2,
       NATIVE_BAR_INSET = 2 * NATIVE_BAR_EDGE };
static int s_native_progress = -1;
static bool s_level_partial;
static void vlcd_clear(uint8_t c)                  /* (a new screen: no pictures yet) */
{
    if (s_anim_on && xTaskGetCurrentTaskHandle() != s_anim_task) loading_anim_stop();   /* (another screen: an error, a question) */
    memset(s_vlcd, c, VL * VL); s_ovpic_n = 0;
}

static void vlcd_rect(int x, int y, int w, int h, uint8_t c)
{
    if(s_capture_native_rects && s_native_rect_count<48 && w>0 && h>0)
        s_native_rects[s_native_rect_count++]=(NativeRect){x,y,w,h,c};
    for (int yy = y; yy < y + h; yy++) {
        if (yy < 0 || yy >= VL) continue;
        for (int xx = x; xx < x + w; xx++)
            if (xx >= 0 && xx < VL) s_vlcd[yy * VL + xx] = c;
    }
}

static void vlcd_frame(int x, int y, int w, int h, uint8_t c)
{
    vlcd_rect(x, y, w, 1, c); vlcd_rect(x, y + h - 1, w, 1, c);
    vlcd_rect(x, y, 1, h, c); vlcd_rect(x + w - 1, y, 1, h, c);
}

static int s_clip_l = 0, s_clip_r = VL;           /* text is drawn only in these columns (sliding list lines) */
#include "font_monocraft_grid.h"
static __attribute__((noinline, optimize("Os"))) void vlcd_text(int x, int y, const char *s, uint8_t c)
{
    /* little icons for menu items (8x8), as control characters - see the IC_ names (2026-11-22) */
    static const uint8_t ICONS[68][8] = {
        { 0x18, 0x7E, 0x66, 0xC3, 0xC3, 0x66, 0x7E, 0x18 },   /* \x01 cog: ring with teeth, round hole */
        { 0x3C, 0x7E, 0xC3, 0xC3, 0xC3, 0xFF, 0x5A, 0x3C },   /* \x02 COLOUR TMGC: solid egg with a screen and two buttons (owner's pick E1, 2026-12-22) */
        { 0x18, 0x42, 0x3C, 0xBD, 0xBD, 0x3C, 0x42, 0x18 },   /* \x03 brightness: sun */
        { 0x12, 0x31, 0xF5, 0xF5, 0xF5, 0x31, 0x12, 0x00 },   /* \x04 sound: speaker */
        { 0x7E, 0x81, 0xB1, 0xA1, 0x81, 0x81, 0x7E, 0x00 },   /* \x05 screen: rounded display (B) */
        { 0x10, 0x10, 0x28, 0xC6, 0x28, 0x10, 0x10, 0x00 },   /* \x06 extras: outlined star with curved sides (E7, owner 2026-11-22) */
        { 0x3C, 0x52, 0x91, 0x9D, 0x81, 0x42, 0x3C, 0x00 },   /* \x07 date/time, game clock */
        { 0xE7, 0xC3, 0xA5, 0x00, 0x00, 0xA5, 0xC3, 0xE7 },   /* \x08 size: corner arrows */
        { 0x3C, 0x4E, 0x8F, 0x8F, 0x8F, 0x8F, 0x4E, 0x3C },   /* \x09 saturation: half-filled circle (A) */
        { 0xDB, 0xDB, 0x00, 0xDB, 0xDB, 0x00, 0xDB, 0xDB },   /* \x0b LCD shader: pixel grid */
        { 0xFF, 0x00, 0xFC, 0x00, 0xF0, 0x00, 0xC0, 0x00 },   /* \x0c display: drawing rows */
        { 0x10, 0x38, 0x7C, 0x00, 0x00, 0x7C, 0x38, 0x10 },   /* \x0e orientation: up/down (D) */
        { 0x6C, 0xFE, 0xFE, 0x7C, 0x38, 0x10, 0x00, 0x00 },   /* \x0f status bars: heart */
        { 0xFF, 0xC3, 0x81, 0x81, 0x81, 0x81, 0xC3, 0xFF },   /* \x10 shell: frame (B) */
        { 0x38, 0x7C, 0x44, 0x7C, 0x7C, 0x7C, 0x7C, 0x00 },   /* \x11 battery: upright (C) */
        { 0x00, 0x88, 0xCC, 0xEE, 0xCC, 0x88, 0x00, 0x00 },   /* \x12 game speed: fast forward */
        { 0x3A, 0x46, 0x8E, 0x80, 0x81, 0x42, 0x3C, 0x00 },   /* \x13 restart ROM */
        { 0x10, 0x10, 0x10, 0x7C, 0x38, 0x10, 0x82, 0xFE },   /* \x14 export save */
        { 0xFF, 0xFF, 0x81, 0xBD, 0x81, 0xB9, 0x81, 0xFF },   /* \x15 menu bar: window with a top bar */
        { 0x5E, 0x40, 0x5C, 0x40, 0xEC, 0x40, 0x00, 0x00 },   /* \x16 ROM order: sort */
        { 0x00, 0x60, 0xFE, 0x60, 0x0C, 0xFE, 0x0C, 0x00 },   /* \x17 quick menu: two sliders */
        { 0x3C, 0x42, 0x99, 0x99, 0x99, 0x99, 0x42, 0x3C },   /* \x18 gotchi points: coin */
        { 0x08, 0x3E, 0x60, 0xCE, 0xC6, 0x66, 0x3E, 0x08 },   /* \x19 Gotchi Points mark: G with ticks above and below (our own, M3) */
        { 0x6C, 0xFE, 0x7C, 0x38, 0x10, 0xD6, 0x7C, 0x38 },   /* \x1a EZTOOLS: heart flower (T8, owner 2026-11-22) */
        { 0x18, 0x2C, 0x34, 0xBD, 0x81, 0x7E, 0x3C, 0x00 },   /* \x1b TamaNest (top menu): cracked egg in a nest (N6, for now) */
        { 0x7C, 0x44, 0x44, 0x4C, 0x44, 0x44, 0xFE, 0x00 },   /* \x1c save & quit: door with a knob (D7, owner 2026-11-22) */
        { 0x10, 0x38, 0x93, 0x93, 0x54, 0x38, 0x10, 0x38 },   /* \x1d USB drive: USB trident */
        { 0x10, 0x54, 0x92, 0x82, 0x82, 0x44, 0x38, 0x00 },   /* \x1e power off: power symbol (Q5) */
        { 0x3C, 0x43, 0x87, 0x80, 0x01, 0xE1, 0xC2, 0x3C },   /* \x1f update: two turning arrows */
        { 0x7E, 0x81, 0x3C, 0x42, 0x18, 0x24, 0x00, 0x18 },   /* \x7f Wi-Fi: arcs over a dot (no control characters left) */
        { 0x18, 0x24, 0x42, 0x42, 0x42, 0x3C, 0x00, 0xF5 },   /* \x80 loading: egg over a progress bar */
        { 0x0C, 0x18, 0x30, 0x7E, 0x0C, 0x18, 0x30, 0x20 },   /* \x81 fast load: lightning bolt */
        { 0x3C, 0x5A, 0xFF, 0xE7, 0xE7, 0xE7, 0x7E, 0x3C },   /* \x82 about: i in a circle */
        { 0x66, 0x3C, 0xFF, 0x99, 0xFF, 0x99, 0x99, 0xFF },   /* \x83 DLC: gift box with a bow */
        { 0x3C, 0x5A, 0xA5, 0xFF, 0xA5, 0x5A, 0x3C, 0x00 },   /* \x84 time zone: globe, curved meridians (G1) */
        { 0x00, 0x38, 0xFF, 0xE7, 0xDB, 0xE7, 0xFF, 0x00 },   /* \x85 screenshot: camera with a lens */
        { 0x18, 0x3C, 0x7E, 0xFF, 0x3C, 0x3C, 0x3C, 0x00 },   /* \x86 keyboard: shift arrow */
        { 0x00, 0x00, 0x00, 0x00, 0x81, 0x81, 0xFF, 0x00 },   /* \x87 keyboard: space */
        { 0x10, 0x30, 0x7F, 0xFF, 0x7F, 0x30, 0x10, 0x00 },   /* \x88 keyboard: delete (left arrow) */
        { 0x00, 0x3C, 0x42, 0x99, 0x99, 0x42, 0x3C, 0x00 },   /* \x89 keyboard: eye */
        { 0x20, 0x74, 0x24, 0x24, 0x24, 0x24, 0x2E, 0x04 },   /* \x8a file transfer: up and down arrows */
        { 0x40, 0x60, 0x70, 0x78, 0x78, 0x70, 0x60, 0x40 },   /* \x8b play arrow: continue / keep the time */
        { 0xFF, 0x42, 0x24, 0x18, 0x18, 0x24, 0x7E, 0xFF },   /* \x8c hourglass: later (sand at the bottom) */
        { 0x00, 0x70, 0x88, 0xFF, 0x81, 0x81, 0x81, 0xFF },   /* \x8d folder: ROM FOLDERS */
        { 0x3C, 0x7E, 0xDB, 0xFF, 0xF9, 0xF1, 0x7E, 0x3C },   /* \x8e paint palette: MENU COLOUR */
        { 0x3C, 0x7E, 0xDB, 0xFF, 0xE7, 0xFF, 0x7E, 0x3C },   /* \x8f CLASSIC TMGC: solid pet face, open mouth (owner's pick F2, 2026-12-22) */
        { 0x3F, 0x21, 0x21, 0x21, 0x63, 0xE7, 0x42, 0x00 },   /* \x90 AUDIO: two beamed notes */
        { 0x03, 0x07, 0x0E, 0x1C, 0x68, 0xF0, 0xF0, 0xE0 },   /* \x91 PALETTE: paint brush */
        { 0xFF, 0x81, 0x85, 0x81, 0x91, 0xA9, 0xC5, 0xFF },   /* \x92 CUSTOM SHELLS: framed picture (sun, hills) */
        { 0x40, 0x40, 0x40, 0x44, 0x7E, 0x04, 0x00, 0x00 },   /* \x93 child setting: down, then right (INTENSITY under LCD EFFECT) */
        { 0x3C, 0x70, 0xE0, 0xE0, 0xE0, 0x70, 0x3C, 0x00 },   /* \x94 DARK MODE: crescent moon */
        { 0x02, 0x09, 0x25, 0xD5, 0xD5, 0x25, 0x09, 0x02 },   /* \x95 BUMP (4U): contactless waves */
        { 0x38, 0x6C, 0xC6, 0xFE, 0xC6, 0x00, 0xFE, 0xFE },   /* \x96 TEXT COLOUR: an A over a colour bar as wide (T1, 2026-12-21) */
        { 0xC0, 0xE6, 0x7F, 0x1E, 0x18, 0x18, 0x18, 0x7E },   /* \x97 EZGROW: a sprout (G1) */
        { 0x66, 0xFF, 0xFF, 0xFF, 0x7E, 0x3C, 0x18, 0x00 },   /* \x98 VIRTUAL DEKA: a big heart (D1) */
        { 0x18, 0x18, 0x18, 0xFF, 0xFF, 0x18, 0x18, 0x18 },   /* \x99 ADD ALL NEW: plus (2026-12-21, owner's picks) */
        { 0x18, 0x18, 0x18, 0x7E, 0x3C, 0x18, 0x81, 0xFF },   /* \x9a ADD FROM SD: arrow down into a tray */
        { 0x18, 0x3C, 0x7E, 0xFF, 0x00, 0xFF, 0xFF, 0x00 },   /* \x9b TAKE FIGURE OFF: eject */
        { 0x7E, 0x42, 0x42, 0x42, 0x42, 0x7E, 0x66, 0x7E },   /* \x9c SET UP BY PHONE: phone */
        { 0x00, 0xFF, 0xAB, 0xFF, 0xD5, 0xFF, 0x81, 0xFF },   /* \x9d OTHER (TYPE NAME): keyboard */
        { 0x18, 0xFF, 0x5A, 0x5A, 0x5A, 0x5A, 0x7E, 0x00 },   /* \x9e FORGET WI-FI: bin */
        { 0x70, 0x88, 0x88, 0x88, 0x78, 0x0C, 0x06, 0x03 },   /* \x9f SCAN (Friends): magnifying glass */
        { 0x66, 0x66, 0x00, 0xE7, 0xE7, 0xE7, 0xE7, 0x00 },   /* \xa0 KNOWN FRIENDS: two people */
        { 0xC3, 0xE7, 0x7E, 0x3C, 0x3C, 0x7E, 0xE7, 0xC3 },   /* \xa1 CANCEL: cross */
        { 0x10, 0x30, 0x7F, 0xFF, 0x7F, 0x30, 0x10, 0x00 },   /* \xa2 BACK: left arrow */
        { 0x24, 0x7E, 0xFF, 0xBD, 0xFF, 0xFF, 0x7E, 0x00 },   /* \xa3 CLASSIC DIGIMON: baby blob with two tufts (owner's pick B2, 2026-12-22) */
        { 0x7E, 0xFD, 0xC7, 0xC5, 0xC7, 0xFD, 0x7E, 0x00 },   /* \xa4 COLOUR DIGIMON: a d-pet, screen left, three buttons right (owner's pick, P1 moved) */
        { 0xEE, 0xEE, 0xEE, 0x00, 0xEE, 0xEE, 0xEE, 0x00 },   /* \xa5 CLASSIC OTHER: four squares (2026-12-22, O2) */
    };
    for (; *s; s++, x += 8) {
        unsigned ch = (unsigned char)*s;
        const uint8_t *g;
        int ic = ch >= 1 && ch < 10 ? (int)ch - 1 : ch >= 11 && ch < 13 ? (int)ch - 2 : ch >= 14 && ch < 32 ? (int)ch - 3 : ch == 127 ? 29 : ch == 128 ? 30 : ch == 129 ? 31 : ch == 130 ? 32 : ch == 131 ? 33 : ch == 132 ? 34 : ch == 133 ? 35 : ch >= 134 && ch <= 165 ? (int)ch - 98 : -1;   /* (extend the end when an icon is added) */
        if (ic < 0 || ic >= (int)(sizeof ICONS / sizeof ICONS[0])) {
            if (ch < 32 || ch > 126) ch='?';
            for(int r=0;r<8;++r) for(int b=0;b<6;++b) {
                int xx=x+1+b, yy=y+r;
                if((mc_grid[ch-32][r+1] & (1u<<b)) && xx>=s_clip_l && xx<s_clip_r && yy>=0 && yy<VL)
                    s_vlcd[yy*VL+xx]=c;
            }
            continue;
        }
        g=ICONS[ic];
        for (int r = 0; r < 8; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80 >> b)) {
                    int xx = x + b, yy = y + r;
                    if (xx >= s_clip_l && xx < s_clip_r && yy >= 0 && yy < VL) s_vlcd[yy * VL + xx] = c;
                }
    }
}

/* Compact UI text uses the same Monocraft cells as the menu headings. */
static __attribute__((noinline, optimize("Os"))) int vlcd_text_small(int x, int y, const char *s, uint8_t c, bool measure)
{
    int w=0;
    for(;*s;++s) {
        unsigned ch=(unsigned char)*s; if(ch<32 || ch>126) ch='?';
        unsigned bits=0;
        for(int r=1;r<=8;++r) bits|=mc_grid[ch-32][r];
        int lo=0,hi=5;
        if(!bits) {w+=3;continue;}
        while(!(bits & (1u<<lo))) ++lo;
        while(!(bits & (1u<<hi))) --hi;
        if(!measure) for(int r=0;r<8;++r) for(int b=lo;b<=hi;++b) {
            int xx=x+w+b-lo, yy=y+r;
            if((mc_grid[ch-32][r+1] & (1u<<b)) && xx>=s_clip_l && xx<s_clip_r && yy>=0 && yy<VL)
                s_vlcd[yy*VL+xx]=c;
        }
        w+=hi-lo+2;
    }
    return w?w-1:0;
}
static __attribute__((noinline, optimize("Os"))) void vlcd_text_small_center(int y, const char *s, uint8_t c)
{
    vlcd_text_small((VL - vlcd_text_small(0, 0, s, c, true)) / 2, y, s, c, false);
}

static __attribute__((noinline, optimize("Os"))) void vlcd_text_center(int y, const char *s, uint8_t c)
{
    vlcd_text((VL - (int)strlen(s) * 8) / 2, y, s, c);
}

/* Power saving (2026-11-18): the CPU runs at 80 MHz unless someone holds a "max speed" lock: the emulator
 * while it runs guest code, the display task while it sends a frame, and the menus (ui lock). Nothing
 * that matters runs slower; the idle time (most of it) costs less. */
static esp_pm_lock_handle_t s_pm_emu, s_pm_disp, s_pm_ui;
static esp_pm_lock_handle_t s_pm_peer;            /* (Rurounik R26) NO_LIGHT_SLEEP while a nest-to-nest link runs */
/* Light sleep (2026-11-19): allowed only while the pet sleeps (the game switched its LCD off). Then the
 * LVGL worker and its 1 ms tick are paused, the emulator naps until the game's next timer event (at most
 * the next clock second), the keys and audio check less often, and the chip light-sleeps in between
 * (FreeRTOS tickless idle). Buttons wake it (GPIO wakeup). Not while USB is connected (keeps the log). */
static esp_pm_lock_handle_t s_pm_awake;           /* NO_LIGHT_SLEEP: held except while the pet sleeps */
static volatile bool s_pet_asleep;
static bool s_awake_released;                     /* low_power released the no-light-sleep lock */
static TaskHandle_t s_ui_task_h, s_emu_task_h, s_audio_task_h;
#define WAKE_PULSE_MS 2                            /* length of the press the game gets while its screen is off (wake only) */
static int64_t s_btn_defer_t;
static uint8_t s_btn_hide, s_pulse_keys;           /* emu task: keys hidden after a wake blip; keys in a blip */
static uint64_t s_pulse_end;                      /* emu task: a button change waiting for the catch-up */
static volatile uint32_t s_nap_n, s_nap_ms;       /* emulator naps while asleep (statistics) */
static void low_power(bool on);
#define GAME_SPEED_MAX 64                          /* "MAX": more than the board can keep up with, so it runs flat out (the 2 s catch-up limit) */
static volatile int s_time_warp = 1;               /* GAME SPEED (EXTRAS, in a game): game time runs this many times faster; reset on game start */

static __attribute__((noinline, optimize("Os"))) void screen_menu(bool in_game);
static __attribute__((noinline, optimize("Os"))) void border_menu(void);
static __attribute__((noinline, optimize("Os"))) bool game_menu(void);
static bool s_pm_on[3];                           /* held or not (the locks count, so never take one twice) */
static inline void pm_hold(esp_pm_lock_handle_t l, bool on)
{
    if (!l) return;
    int i = l == s_pm_emu ? 0 : l == s_pm_disp ? 1 : 2;
    if (on == s_pm_on[i]) return;
    s_pm_on[i] = on;
    if (on) esp_pm_lock_acquire(l); else esp_pm_lock_release(l);
}
static void pm_init(void)
{
    esp_pm_config_t c = { .max_freq_mhz = 240, .min_freq_mhz = 80, .light_sleep_enable = true };
    esp_err_t err = esp_pm_configure(&c);
    if (err != ESP_OK) { c.light_sleep_enable = false; err = esp_pm_configure(&c); }
    else {
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "awake", &s_pm_awake);
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "peer", &s_pm_peer);
        if (s_pm_awake) esp_pm_lock_acquire(s_pm_awake);
    }
    if (err == ESP_OK) {
        esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "emu", &s_pm_emu);
        esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "disp", &s_pm_disp);
        esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ui", &s_pm_ui);
        pm_hold(s_pm_ui, true);                   /* menus at full speed */
    }
    ESP_LOGI(TAG, "Power management (240/80 MHz, light sleep %s): %s", s_pm_awake ? "while the pet sleeps" : "off", esp_err_to_name(err));
}

static __attribute__((noinline, optimize("Os"))) void vlcd_panel_present(const uint16_t *pal, const uint16_t *grid);
/* ---- Pet pictures (2026-12-14) and full-colour pictures over the menu screens ----
 * saves/<rom>.pet: "PET1", width, height, x, y (bytes), then width x height RGB565 pixels, PET_KEY = see-through. */
#define PET_MAX 64
#define PET_KEY 0xF81Fu                            /* see-through */
#define PET_MAGIC 0x31544550u                      /* "PET1" */
typedef struct { uint32_t magic; uint8_t w, h, x, y; uint16_t px[PET_MAX * PET_MAX]; } PetPic;
/* Pictures drawn over the next vlcd_present at panel resolution, each pixel k x k panel pixels; through the same
 * SATURATION / LCD colour tables as the games. vlcd_present uses them up (the next screen adds its own). */
typedef struct { const uint16_t *px; int16_t x, y; uint8_t w, h; uint16_t dw, dh; bool own; } OvPic;   /* w x h pixels shown dw x dh */
static bool s_ovpic_own;                           /* (2026-12-20) pictures added now keep their own grid (classic pets) */
static OvPic s_ovpic[16];
static PetPic *s_load_pet;                         /* the pet shown on the loading screen (L1), s_load_pet_on = loaded */
static volatile int s_walk_tick = -1;              /* loading task redraws (walking pet frame clock); -1 = by time */
#define WALK_DRAWS 3                               /* redraws per walking frame (one redraw every WALK_MS) */
#define WALK_MS 85
#define LOAD_BAR_Y_PET 98                          /* loading bar top with LOADING PET (92 with the eggs) */
#define PET_FRAMES 4                               /* walking frames kept per pet (LOADING PET) */
static PetPic *s_load_fr[PET_FRAMES];              /* LOADING PET: the walking frames of the game being loaded */
static int s_load_fr_n;
static bool s_load_pet_on;
static bool s_load_pet_cls;                        /* (the loading screen's pet belongs to a classic toy) */
static void ovpic_add(const uint16_t *px, int w, int h, int x, int y, int dw, int dh)
{
    if (px && s_ovpic_n < 16 && w > 0 && h > 0 && w <= 255 && h <= 255 && dw > 0 && dh > 0 && dw <= SCR_W && dh <= SCR_W)
        s_ovpic[s_ovpic_n++] = (OvPic){ px, (int16_t)x, (int16_t)y, (uint8_t)w, (uint8_t)h, (uint16_t)dw, (uint16_t)dh, s_ovpic_own };
}
/* panel row Y of every picture onto row[]. Like the menu's own pixels (owner 2026-12-14: the pets had no LCD effect) the
 * last panel column and row of each picture pixel are a grid line, like the menu's own pixels (pixels only one panel
 * pixel wide stay plain). */
static void ovpic_row(uint16_t *row, int Y, bool fx, bool swap)
{
#if !CONFIG_TAMANEST_BOARD_LCD154
    for (int i = 0; i < s_ovpic_n; ++i) {
        const OvPic *o = &s_ovpic[i];
        const int ry = Y - o->y;
        if (ry < 0 || ry >= o->dh) continue;
        const uint16_t *src = o->px + (ry * o->h / o->dh) * o->w;
        for (int X = o->x < 0 ? 0 : o->x; X < o->x + o->dw && X < SCR_W; ++X) {
            uint16_t c = src[(X - o->x) * o->w / o->dw];
            if (c == PET_KEY) continue;
            if (fx) c = s_col_lut[c];
            row[X] = swap ? __builtin_bswap16(c) : c;
        }
    }
#else
    /* (2026-12-20, owner) every pet picture is seen through the MENU's own LCD grid: the right column and bottom row of
     * each 3x3 panel block (X % 3 == 2, Y % 3 == 2) in the grid colour, exactly as vlcd_present draws the menu. Before,
     * a pet at exactly 2x had its own grid (half of each pet pixel a line: thicker and brighter-looking than the menu)
     * and shrunk pets none, so pictures in the same list looked different. */
    const bool glut = fx && MENU_GRID_LUT && s_grid_lut;
    const bool ey = Y % 3 == 2;
    for (int i = 0; i < s_ovpic_n; i++) {
        const OvPic *o = &s_ovpic[i];
        const int ry = Y - o->y;
        if (ry < 0 || ry >= o->dh) continue;
        const int sy = ry * o->h / o->dh;
        const uint16_t *src = o->px + sy * o->w;
        if (o->own) {                              /* classic pets (owner 2026-12-20: they looked better with their own grid):
                                                    * a grid line on the last panel row/column of each pet pixel at whole
                                                    * sizes, else plain but as dark on average as a gridded pet */
            const bool grid = !(o->dw % o->w) && !(o->dh % o->h) && o->dw >= 2 * o->w;
            const bool oy = grid && (ry + 1) * o->h / o->dh != sy && ry && (ry - 1) * o->h / o->dh == sy;
            for (int X = o->x < 0 ? 0 : o->x, xe = o->x + o->dw; X < xe && X < SCR_W; X++) {
                const int rx = X - o->x, sx = rx * o->w / o->dw;
                uint16_t c = src[sx];
                if (c == PET_KEY) continue;
                const bool e = oy || (grid && (rx + 1) * o->w / o->dw != sx && rx && (rx - 1) * o->w / o->dw == sx);
                const uint16_t n = fx ? s_col_lut[c] : c;
                const uint16_t g = glut ? s_grid_lut[c] : (uint16_t)((((n >> 11) * 13 / 16) << 11) | ((((n >> 5) & 63) * 13 / 16) << 5) | ((n & 31) * 13 / 16));
                if (grid) c = e ? g : n;
                else c = (uint16_t)(((((n >> 11) + 3 * (g >> 11)) / 4) << 11) |
                                    (((((n >> 5) & 63) + 3 * ((g >> 5) & 63)) / 4) << 5) | (((n & 31) + 3 * (g & 31)) / 4));
                row[X] = swap ? (uint16_t)((c >> 8) | (c << 8)) : c;
            }
            continue;
        }
        for (int X = o->x < 0 ? 0 : o->x, xe = o->x + o->dw; X < xe && X < SCR_W; X++) {
            uint16_t c = src[(X - o->x) * o->w / o->dw];
            if (c == PET_KEY) continue;
            if (ey || X % 3 == 2) {
                if (glut) c = s_grid_lut[c];
                else {
                    c = (uint16_t)(((((c >> 11) & 31) * 7 / 8) << 11) | ((((c >> 5) & 63) * 7 / 8) << 5) | ((c & 31) * 7 / 8));
                    if (fx) c = s_col_lut[c];
                }
            } else if (fx) c = s_col_lut[c];
            row[X] = swap ? (uint16_t)((c >> 8) | (c << 8)) : c;
        }
    }
#endif
}
/* A line of menu-font text drawn at full panel resolution, 4 panel pixels per font pixel (menu text is 3, double
 * size 6): the loading screen's title (2026-11-22). 0 = no text here, 1 = ink, 2 = grid line of an ink pixel. */
static const char *s_ov_text;
static int s_ov_y;                                 /* panel y of its top */
static int s_ov_x = -1;                            /* panel x of its left edge, -1 = centred (TamaNest title: left) */
#if TL_MENUSHOT
static const char *s_mshot_ov; static int s_mshot_ox = -1, s_mshot_oy;   /* README screenshots: the last title */
#endif
static inline int ov_pixel(int X, int Y)
{
    /* each glyph is 7 font pixels + 1 blank column, so advance 8 (was 7: wide letters touched, owner 2026-11-22);
     * long lines drop to 3 panel pixels per font pixel so they stay inside the screen */
    int n = (int)strlen(s_ov_text);
    const int sc = n * 32 - 4 <= 440 ? 4 : 3, adv = 8 * sc;
    int x0 = s_ov_x >= 0 ? s_ov_x : (SCR_W - (n * adv - sc)) / 2;
    if (Y < s_ov_y || Y >= s_ov_y + 8 * sc || X < x0 || X >= x0 + n * adv) return 0;
    int k = (X - x0) / adv, cx = ((X - x0) % adv) / sc, cy = (Y - s_ov_y) / sc;
    unsigned ch = (unsigned char)s_ov_text[k];
    if (ch < 32 || ch > 126) return 0;
    if (cx < 1 || cx > 6 || !(mc_grid[ch-32][cy+1] & (1u << (cx-1)))) return 0;
    return 1;
}
/* Scale the virtual LCD 3x onto the screen. Each LCD pixel becomes a 3x3 block whose right column and
 * bottom row are a touch darker, which gives the fine pixel grid of a real LCD. */
static bool s_boot_dark = true;                   /* (2026-12-06) the panel stays dark until TamaNest's first frame is on it: it keeps
                                                   * its old picture through a reset and showed it for a moment (green flash) */
/* (2026-12-15) the loading screen's frames only redraw the rows with the bar and the egg / walking pet: a whole-screen
 * redraw cost the screen library ~90 ms on the core that reads the game, and loads took noticeably longer */
static int s_present_y0 = 0, s_present_y1 = VL;   /* menu rows vlcd_present sends (LVGL path) */
/* A centered 256x256 viewport on the 480px AMOLED. The two shell regions
 * use the user's geometric layout. Art is optional and loaded from SD. */
#define MEDIUM_VIEW 256
#define MEDIUM_ORIGIN ((SCR_W - MEDIUM_VIEW) / 2)
static bool s_medium_menu_shell = false;
static uint16_t s_medium_inside = 0xFC71, s_medium_outside = 0xFFFF;

typedef struct { char text[40]; int16_t x, y; uint8_t scale, ink, advance; bool align_right; } MonoLine;
static MonoLine s_mono_lines[44];
static unsigned s_mono_count;
static bool s_keyboard_grid;
static int s_keyboard_page;
static int s_keyboard_cur, s_keyboard_pressed;
static bool s_keyboard_show;
static bool s_keyboard_shift;
static char s_keyboard_heading[40], s_keyboard_field[20], s_keyboard_labels[35][6];
static int s_grid_sel_y=-1;
static int s_grid_mark_x, s_grid_mark_y, s_grid_mark_w, s_grid_mark_h;
static bool s_grid_heading, s_grid_medium;
static int s_grid_heading_end;
static bool s_grid_footer;
static int s_grid_swatch_start, s_grid_swatch_end, s_grid_swatch_selected, s_grid_swatch_confirmed;
static bool s_grid_swatch_theme;
#define COMPACT_ROWS 5
#define COMPACT_PITCH 70                 /* 35 panel px per menu row; virtual coordinates are 2x */
#define COMPACT_SELECT 35
#define ZONE_ROWS 7
#define ZONE_PITCH 48                   /* Small-text rows: 24 panel px */
static uint16_t heading_shade(uint16_t bg, uint16_t ink)
{
    /* Blend toward the text colour for both light and dark themes. */
    unsigned r=(((bg>>11)&31)*3+((ink>>11)&31))/4;
    unsigned g=(((bg>>5)&63)*3+((ink>>5)&63))/4;
    unsigned b=((bg&31)*3+(ink&31))/4;
    return (uint16_t)((r<<11)|(g<<5)|b);
}
static __attribute__((noinline, optimize("Os"))) void nunito_row(uint16_t *row,int y,const uint16_t *pal,bool swap) {
    int vy=y, x0=0, x1=480;
    if(s_grid_medium) {
        x0=MEDIUM_ORIGIN+8;x1=x0+240;
        /* The text column is 240px wide, but the menu viewport is 256px
         * tall. Its last keyboard row must remain drawable through y=375. */
        if(y<x0 || y>=MEDIUM_ORIGIN+MEDIUM_VIEW) return;
        vy=(y-x0)*2;
    }
    int gy=vy/4+4;
    if(s_grid_heading && gy>=(s_grid_medium ? 4 : 16) && gy<s_grid_heading_end) {
        uint16_t shade=s_theme_dark ? pal[2] : heading_shade(pal[2],pal[3]);
        uint16_t c=swap?__builtin_bswap16(shade):shade;
        for(int x=x0;x<x1;++x) row[x]=c;
    }
    if(s_grid_footer && gy>=117) {
        uint16_t c=swap?__builtin_bswap16(pal[3]):pal[3];
        for(int x=x0;x<x1;++x) row[x]=c;
    }
    if(s_grid_sel_y>=0 && (s_grid_medium ? (y>=s_grid_sel_y && y<s_grid_sel_y+COMPACT_SELECT)
                                  : (gy>=s_grid_sel_y && gy<s_grid_sel_y+18))) {
        uint16_t c=swap?__builtin_bswap16(pal[3]):pal[3];
        for(int x=x0;x<x1;++x) row[x]=c;
    }
    if(s_grid_mark_w>0 && (s_grid_medium ? (y>=x0+s_grid_mark_y/2 && y<x0+(s_grid_mark_y+s_grid_mark_h)/2)
                                   : (gy>=s_grid_mark_y/4+4 && gy<(s_grid_mark_y+s_grid_mark_h)/4+4))) {
        int left=x0+(s_grid_medium?s_grid_mark_x/2:s_grid_mark_x);
        int right=x0+(s_grid_medium?(s_grid_mark_x+s_grid_mark_w)/2:s_grid_mark_x+s_grid_mark_w);
        if(left<x0) left=x0;
        if(right>x1) right=x1;
        uint16_t c=swap?__builtin_bswap16(pal[3]):pal[3];
        for(int x=left;x<right;++x) row[x]=c;
    }
    for(unsigned i=0;i<s_mono_count;++i) {
        const MonoLine *line=&s_mono_lines[i];
        int scale=line->scale;
        int dy;
        if (scale == 2) {
            const int unit = s_grid_medium ? 3 : 6;
            const int origin = s_grid_medium ? x0 + line->y / 2 : line->y;
            const int pixel_row = y - origin;
            if (pixel_row < 0 || pixel_row >= 10 * unit) continue;
            dy = pixel_row / unit;
        } else {
            dy=gy-(line->y/4+4);
            if(dy<0 || dy>=10*scale) continue;
            dy/=scale;
        }
        int gx0=line->x/4+4;
        unsigned fg=line->ink == 254 ? (s_theme_dark ? 0 : pal[0]) : pal[line->ink == 255 ? 2 : line->ink];
        if(line->ink == 255) {
            unsigned bg=pal[0];
            fg=((((fg>>11)&31)*7+((bg>>11)&31)*3)/10<<11)
              | ((((fg>>5)&63)*7+((bg>>5)&63)*3)/10<<5)
              | (((fg&31)*7+(bg&31)*3)/10);
        }
        uint16_t color=swap?__builtin_bswap16(fg):fg;
        for(unsigned j=0;line->text[j];++j) {
            int gx=gx0+(int)(j*line->advance*scale)/2;
            unsigned ch=(unsigned char)line->text[j];
            if(ch<32 || ch>126) ch='?';
            unsigned bits=mc_grid[ch-32][dy];
            /* Compact headings leave one blank column between glyphs. */
            for(int k=0;k<6;++k,gx+=scale) if(bits & (1u<<k)) {
                int left, right;
                if (scale == 2) {
                    const int unit = s_grid_medium ? 3 : 6;
                    left = (s_grid_medium ? x0 + line->x / 2 : line->x) + (j * 6 + k) * unit;
                    right = left + unit;
                } else {
                    left=(gx-4)*4; right=(gx+scale-4)*4;
                    if(s_grid_medium) {
                        /* Right-aligned small labels may need a one-panel-pixel
                         * offset to land exactly three 3px cells from the edge. */
                        int subpixel=(line->x&3)/2;
                        left=x0+left/2+subpixel;right=x0+right/2+subpixel;
                    }
                }
                for(int px=left;px<right;++px) if(px>=x0 && px<x1) row[px]=color;
            }
        }
    }
}
static void grid_swatch_row(uint16_t *row, int y, const uint16_t *pal, bool swap)
{
    if (s_grid_swatch_end <= s_grid_swatch_start || y < 156 || y >= 276) return;
    for (int i = s_grid_swatch_start; i < s_grid_swatch_end; ++i) {
        const int j = i - s_grid_swatch_start;
        /* Seven ink cells (21px) in an 11-cell row, with two-cell margins. */
        const int x0 = 128 + (j % 4) * 58, y0 = 156 + (j / 4) * COMPACT_SELECT;
        if (y < y0 || y >= y0 + 21) continue;
        for (int x = x0; x < x0 + 52; ++x) {
            uint16_t c;
            if (i == s_grid_swatch_selected &&
                (x < x0 + 2 || x >= x0 + 50 || y < y0 + 2 || y >= y0 + 19)) c = pal[2];
            else if (i == s_grid_swatch_confirmed &&
                (x == x0 + 1 || x == x0 + 50 || y == y0 + 1 || y == y0 + 19)) c = pal[1];
            else if (x >= x0 + 2 && x < x0 + 50 && y >= y0 + 2 && y < y0 + 19) {
                const int base = XSW0 + (s_grid_swatch_theme ? i * 3 : i);
                const int tone = s_grid_swatch_theme && y >= y0 + 14 ? (x < x0 + 36 ? 1 : 2) : 0;
                c = pal[base + tone];
            } else continue;
            row[x] = swap ? __builtin_bswap16(c) : c;
        }
    }
}
static bool s_launcher_cards, s_drawing_cards;
static bool s_native_list_cards;
static bool s_native_ui_screen;
static int s_native_scroll_count, s_native_scroll_visible, s_native_scroll_top;
static bool s_medium_tight, s_medium_fb_valid, s_medium_center_invalid;
static uint16_t s_border_ui_col = RGB565(226, 218, 220);
#define MEDIUM_CLOCK_X 40
#define MEDIUM_BAT_RIGHT (SCR_W - 40)
#define MEDIUM_STATUS_Y 12
#define MEDIUM_STATUS_SCALE 2
static uint16_t border_ink(uint16_t bg);
static void medium_colour_pick(void);
static void menu_shell_pick(void);
static char s_menu_shell_file[64];
static char s_menu_shell_outside_file[64];
static uint16_t *s_menu_shell_art;
static bool s_menu_shell_attempted;
static bool s_menu_shell_suspended;
static __attribute__((noinline, optimize("Os"))) void menu_shell_prepare(void);
static __attribute__((noinline, optimize("Os"))) void menu_shell_release(void)
{
    free(s_menu_shell_art);
    s_menu_shell_art = NULL;
    s_menu_shell_attempted = false;
    s_medium_fb_valid = false;
}
static __attribute__((noinline, optimize("Os"))) bool medium_menu_active(void)
{
    #if CONFIG_TAMANEST_BOARD_LCD154
    return false;
#else
    return true; /* Keep the 256px menu layout without the optional shell artwork. */
#endif
}
static inline bool sized_menu_active(void)
{
#if CONFIG_TAMANEST_BOARD_LCD154
    return false;
#else
    return medium_menu_active() && s_area > 0 && s_area != MEDIUM_VIEW;
#endif
}
static __attribute__((noinline, optimize("Os"))) bool medium_shell_game(void)
{
    return s_medium_menu_shell && medium_menu_active() && s_area == MEDIUM_VIEW;
}
/* A scanline has at most six intersections in either polygon. Cache them
 * in PSRAM once per shape, replacing repeated edge tests for every pixel. */
static EXT_RAM_BSS_ATTR uint16_t s_medium_edges[960][6];
static EXT_RAM_BSS_ATTR uint8_t s_medium_edge_count[960];
static bool s_medium_edges_valid, s_medium_edges_tight;
static __attribute__((noinline, optimize("Os"))) void medium_edges_prepare(void)
{
    if (s_medium_edges_valid && s_medium_edges_tight == s_medium_tight) return;
    /* Wide reference traced around the 256px screen, independently of Compact. */
    static const int16_t wide[][2] = {
        {70,67},{150,67},{200,25},{289,67},{341,33},{439,111},
        {414,179},{463,268},{408,341},{393,423},{296,416},{246,445},
        {171,406},{129,422},{69,389},{68,336},{17,271},{70,164}
    };
    /* Outline from the supplied compact shell, normalized to 480x480. */
    static const int16_t tight[][2] = {
        {101,100},{166,103},{199,82},{300,103},{331,89},{398,120},
        {383,186},{419,257},{398,290},{368,392},{285,386},{238,409},
        {188,381},{142,397},{90,367},{101,329},{64,277},{97,180}
    };
    const int16_t (*outline)[2] = s_medium_tight ? tight : wide;
    enum { CORNER_RADIUS = 6, ARC_STEPS = 6, VERTICES = sizeof wide / sizeof wide[0] };
    int16_t polygon[VERTICES * (ARC_STEPS + 1)][2];
    unsigned count = 0;
    for (unsigned i = 0; i < VERTICES; ++i) {
        const int16_t *v = outline[i], *prev = outline[(i + VERTICES - 1) % VERTICES];
        const int16_t *next = outline[(i + 1) % VERTICES];
        int dx = prev[0] - v[0], dy = prev[1] - v[1];
        float before = CORNER_RADIUS / sqrtf(dx * dx + dy * dy);
        int ex = next[0] - v[0], ey = next[1] - v[1];
        float after = CORNER_RADIUS / sqrtf(ex * ex + ey * ey);
        for (int j = 0; j <= ARC_STEPS; ++j) {
            float t = (float)j / ARC_STEPS, u = 1 - t;
            polygon[count][0] = lroundf(v[0] + u * u * dx * before + t * t * ex * after);
            polygon[count++][1] = lroundf(v[1] + u * u * dy * before + t * t * ey * after);
        }
    }
    for (int y = 0; y < SCR_H * 2; ++y) {
        unsigned n = 0;
        for (unsigned i = 0, j = count - 1; i < count; j = i++) {
            int x0=polygon[j][0], y0=polygon[j][1], x1=polygon[i][0], y1=polygon[i][1];
            /* 2x2 sample centers in quarter-pixel coordinates. */
            int cy = 2*y + 1;
            if ((4*y0 > cy) == (4*y1 > cy)) continue;
            int x = 4*x0 + (x1 - x0) * (cy - 4*y0) / (y1 - y0);
            if (n >= 6) break;
            unsigned k = n++;
            while (k && s_medium_edges[y][k-1] > x) {
                s_medium_edges[y][k] = s_medium_edges[y][k-1];
                --k;
            }
            s_medium_edges[y][k] = x;
        }
        s_medium_edge_count[y] = n;
    }
    s_medium_edges_tight = s_medium_tight;
    s_medium_edges_valid = true;
}
static __attribute__((noinline, optimize("Os"))) unsigned medium_shell_coverage(int x, int y)
{
    if ((unsigned)x >= SCR_W || (unsigned)y >= SCR_H) return 0;

    if (!s_medium_edges_valid || s_medium_edges_tight != s_medium_tight) medium_edges_prepare();
    if (!s_medium_edge_count[2*y] && !s_medium_edge_count[2*y+1]) return 400u<<10;
    unsigned inside = 0, light = 0;
    for (int row = 2*y; row < 2*y+2; ++row) {
        for (int dx = 1; dx <= 3; dx += 2) {
            int cx = 4*x + dx;
            for (unsigned i = 0; i + 1 < s_medium_edge_count[row]; i += 2) {
                int left = cx - s_medium_edges[row][i];
                int right = s_medium_edges[row][i+1] - cx;
                if (left < 0 || right <= 0) continue;
                unsigned edge = (left < right ? left : right) / 4;
                light += edge < 5 ? 80 + 4*edge : 100;
                ++inside;
                break;
            }
        }
    }
    return light | ((4-inside)*100u<<10);
}
static inline uint16_t medium_shell_mix(uint16_t a, uint16_t b, unsigned weights)
{
    unsigned light=weights&1023u, outside=weights>>10;
    if (!light && outside==400) return b;
    if (light==400) return a;
    unsigned r = ((a>>11)*light + (b>>11)*outside + 200)/400;
    unsigned g = (((a>>5)&63)*light + ((b>>5)&63)*outside + 200)/400;
    unsigned blue = ((a&31)*light + (b&31)*outside + 200)/400;
    return (r<<11) | (g<<5) | blue;
}
static __attribute__((noinline, optimize("Os"))) uint16_t medium_shell_pixel(int x, int y)
{
    return medium_shell_mix(s_medium_inside,s_medium_outside,medium_shell_coverage(x,y));
}
static __attribute__((noinline, optimize("Os"))) uint16_t medium_background(int x, int y)
{
    if ((unsigned)x >= SCR_W || (unsigned)y >= SCR_H) return 0;
    const int edge = MEDIUM_ORIGIN;
    if (x >= edge - 2 && x < edge + MEDIUM_VIEW + 2 &&
        y >= edge - 2 && y < edge + MEDIUM_VIEW + 2 &&
        (x < edge || x >= edge + MEDIUM_VIEW ||
         y < edge || y >= edge + MEDIUM_VIEW)) return 0;
    if (!s_medium_menu_shell) {
        return s_border_ui_col;
    }
    return s_menu_shell_art ? s_menu_shell_art[y * SCR_W + x] : medium_shell_pixel(x, y);
}
static __attribute__((noinline, optimize("Os"))) void medium_menu_row(uint16_t *row, int y,
                            const uint16_t *pal, const uint16_t *grid, bool swap, bool full)
{
    if (full || (y >= MEDIUM_STATUS_Y && y < MEDIUM_STATUS_Y + 24)) for (int x = 0; x < SCR_W; ++x) {
        uint16_t c = medium_background(x, y);
        row[x] = swap ? __builtin_bswap16(c) : c;
    }
    /* Clock and battery use the same baseline, scale and anchors in both
     * launcher and game. Transparent ink leaves the shell colour visible. */
    if (y >= MEDIUM_STATUS_Y && y < MEDIUM_STATUS_Y + 24) {
        int sy = 2 + (y - MEDIUM_STATUS_Y) / MEDIUM_STATUS_SCALE;
        for (int side = 0; side < 2; ++side) {
            int start = side ? MEDIUM_BAT_RIGHT - 128 : MEDIUM_CLOCK_X;
            int width = side ? 128 : 112;
            int vx = side ? 92 : 12;
            uint16_t ink = border_ink(medium_background(start + width / 2, MEDIUM_STATUS_Y + 12));
            for (int x = 0; x < width; ++x)
                if (s_vlcd[sy * VL + vx + x / MEDIUM_STATUS_SCALE])
                    row[start + x] = swap ? __builtin_bswap16(ink) : ink;
        }
        return;
    }

    if (y < MEDIUM_ORIGIN || y >= MEDIUM_ORIGIN + MEDIUM_VIEW) return;
    /* Source menu uses 160 logical pixels with 3x source blocks. Resample
     * the clean 480px image with identical 8/15 scale on X and Y, preserving
     * glyph proportions. Eight subunits per source pixel, 15 per output.
     * The 16-row status bar is outside the square, so the bottom is padded. */
    (void)grid;
    enum { SOURCE_UNIT = 8, OUTPUT_UNIT = 15, AREA = OUTPUT_UNIT * OUTPUT_UNIT };
    const int y0 = 48 * SOURCE_UNIT + (y - MEDIUM_ORIGIN) * OUTPUT_UNIT;
    bool overlay = s_ov_text && y0 < (s_ov_y + 32) * SOURCE_UNIT &&
                   y0 + OUTPUT_UNIT > s_ov_y * SOURCE_UNIT;
    for (int i = 0; !s_drawing_cards && !overlay && i < s_ovpic_n; ++i)
        overlay = y0 < (s_ovpic[i].y + s_ovpic[i].dh) * SOURCE_UNIT &&
                  y0 + OUTPUT_UNIT > s_ovpic[i].y * SOURCE_UNIT;
    if (!overlay) {
        const int sy = y0 / 24, wy = y0 % 24 + OUTPUT_UNIT > 24 ? 24 - y0 % 24 : OUTPUT_UNIT;
        const uint8_t *r0 = sy < VL ? s_vlcd + sy * VL : NULL;
        const uint8_t *r1 = sy + 1 < VL ? s_vlcd + (sy + 1) * VL : NULL;
        for (int x = 0; x < MEDIUM_VIEW; ++x) {
            const int sx = x * 5 / 8;
            const int wx = x * 5 % 8 + 5 > 8 ? 8 - x * 5 % 8 : 5;
            uint16_t c0 = pal[r0 ? r0[sx] : 0];
            uint16_t c1 = wx == 5 ? c0 : pal[r0 ? r0[sx+1] : 0];
            uint16_t c = c0;
            if (s_drawing_cards) {
                const int nx = (x*15+7)/24;
                const int ny = 16 + (y-MEDIUM_ORIGIN)*(VL-16)/MEDIUM_VIEW;
                c = pal[ny < VL ? s_vlcd[ny*VL+nx] : 0];
            } else if (wx != 5 || wy != OUTPUT_UNIT) {
                uint16_t c2 = wy == OUTPUT_UNIT ? c0 : pal[r1 ? r1[sx] : 0];
                uint16_t c3 = wx == 5 ? c2 : wy == OUTPUT_UNIT ? c1 : pal[r1 ? r1[sx+1] : 0];
                unsigned w0 = wx * wy, w1 = (5-wx)*wy;
                unsigned w2 = wx*(OUTPUT_UNIT-wy), w3 = (5-wx)*(OUTPUT_UNIT-wy);
                unsigned g = ((c0>>5)&63)*w0 + ((c1>>5)&63)*w1 +
                             ((c2>>5)&63)*w2 + ((c3>>5)&63)*w3;
                unsigned red = (c0>>11)*w0 + (c1>>11)*w1 + (c2>>11)*w2 + (c3>>11)*w3;
                unsigned blue = (c0&31)*w0 + (c1&31)*w1 + (c2&31)*w2 + (c3&31)*w3;
                c = ((red+37)/75<<11) | ((g+37)/75<<5) | ((blue+37)/75);
            }
            row[MEDIUM_ORIGIN+x] = swap ? __builtin_bswap16(c) : c;
        }
        goto draw_mono;
    }
    uint16_t sums[MEDIUM_VIEW][3] = {0};
    uint16_t source[480];
    for (int sy = y0 / SOURCE_UNIT; sy * SOURCE_UNIT < y0 + OUTPUT_UNIT; ++sy) {
        int top = sy * SOURCE_UNIT > y0 ? sy * SOURCE_UNIT : y0;
        int bottom = (sy + 1) * SOURCE_UNIT < y0 + OUTPUT_UNIT ? (sy + 1) * SOURCE_UNIT : y0 + OUTPUT_UNIT;
        if (sy < SCR_H) {
            const uint8_t *src = s_vlcd + (sy / 3) * VL;
            for (int x = 0; x < SCR_W; ++x)
                source[x] = s_ov_text && ov_pixel(x, sy) ? pal[2] : pal[src[x / 3]];
        if (s_ovpic_n && !s_drawing_cards) ovpic_row(source, sy, colour_fx_on() && s_col_lut, false);
        } else {
            for (int x = 0; x < SCR_W; ++x) source[x] = pal[0];
        }
        for (int x = 0; x < MEDIUM_VIEW; ++x) {
            const int x0 = x * OUTPUT_UNIT, x1 = x0 + OUTPUT_UNIT;
            for (int sx = x0 / SOURCE_UNIT; sx * SOURCE_UNIT < x1; ++sx) {
                const int left = sx * SOURCE_UNIT > x0 ? sx * SOURCE_UNIT : x0;
                const int right = (sx + 1) * SOURCE_UNIT < x1 ? (sx + 1) * SOURCE_UNIT : x1;
                const int weight = (right - left) * (bottom - top);
                const uint16_t c = source[sx];
                sums[x][0] += (c >> 11) * weight;
                sums[x][1] += ((c >> 5) & 63) * weight;
                sums[x][2] += (c & 31) * weight;
            }
        }
    }
    for (int x = 0; x < MEDIUM_VIEW; ++x) {
        const uint16_t c = ((sums[x][0] + AREA / 2) / AREA << 11) |
                           ((sums[x][1] + AREA / 2) / AREA << 5) |
                           ((sums[x][2] + AREA / 2) / AREA);
        row[MEDIUM_ORIGIN + x] = swap ? __builtin_bswap16(c) : c;
    }
draw_mono:
    if (s_drawing_cards) {
        nunito_row(row,y,pal,swap);
        grid_swatch_row(row,y,pal,swap);
        if (s_ovpic_n) ovpic_row(row,y,colour_fx_on() && s_col_lut,swap);
    }
}

/* Use the 256px menu framebuffer as the source for every other SIZE.
 * Only the centred viewport is copied, so shell artwork stays at 256px. */
typedef struct {
    int source_y;
    int native_y;
    uint16_t pixels[SCR_W];
    uint16_t native[SCR_W];
} SizedMenuRowCache;
static int grid_last_ink_row(const char *text);

/* Card menus use a native 384px grid. The 256px menu renderer is not an
 * intermediate for heading, rows, labels or footer at any selected Size. */
static __attribute__((noinline, optimize("Os"))) void native_card_row(uint16_t *row, int ly,
                                                    const uint16_t *pal)
{
    const int vy=ly*5/4;
    uint16_t bg=pal[0];
    if (ly<48 && s_grid_heading)
        bg=s_theme_dark ? pal[2] : heading_shade(pal[2],pal[3]);
    if (s_grid_mark_w && vy>=s_grid_mark_y && vy<s_grid_mark_y+s_grid_mark_h)
        bg=pal[3];
    if (s_grid_sel_y>=150) {
        int top=48+(s_grid_sel_y-150)*8/5;
        if (ly>=top && ly<top+56) bg=pal[3];
    }
    for (int x=48;x<432;++x) row[x]=bg;
    if(s_native_ui_screen) for(unsigned i=0;i<s_native_rect_count;++i) {
        const NativeRect *r=&s_native_rects[i];
        /* grid_virtual_y() maps the 480-unit layout to the old 160-unit
         * buffer. Undo that mapping before drawing on the native 384 grid. */
        int top=(r->y-20)*128/45, bottom=(r->y+r->h-20)*128/45;
        if(ly<top || ly>=bottom) continue;
        int left=(r->x-5)*64/25, right=(r->x+r->w-5)*64/25;
        if(left<0) left=0;
        if(right>384) right=384;
        for(int x=left;x<right;++x) row[48+x]=pal[r->colour];
    }
    if (s_native_progress >= 0 && ly >= NATIVE_BAR_Y && ly < NATIVE_BAR_Y + NATIVE_BAR_H) {
        const int y = ly - NATIVE_BAR_Y;
        const int inner_width = NATIVE_BAR_W - 2 * NATIVE_BAR_INSET;
        const int fill = NATIVE_BAR_INSET + (inner_width * s_native_progress + 50) / 100;
        for (int x = 0; x < NATIVE_BAR_W; ++x)
            if (y < NATIVE_BAR_EDGE || y >= NATIVE_BAR_H - NATIVE_BAR_EDGE ||
                x < NATIVE_BAR_EDGE || x >= NATIVE_BAR_W - NATIVE_BAR_EDGE ||
                (y >= NATIVE_BAR_INSET && y < NATIVE_BAR_H - NATIVE_BAR_INSET &&
                 x >= NATIVE_BAR_INSET && x < fill))
                row[48 + NATIVE_BAR_X + x] = pal[2];
    }
    if (s_native_scroll_count>s_native_scroll_visible && ly>=50 && ly<328) {
        const int x0=428, h=278;
        int thumb=h*s_native_scroll_visible/s_native_scroll_count;
        if(thumb<12) thumb=12;
        int travel=h-thumb;
        int max_top=s_native_scroll_count-s_native_scroll_visible;
        int y0=50+travel*s_native_scroll_top/max_top;
        row[x0]=row[x0+1]=(ly>=y0 && ly<y0+thumb) ? pal[2] : pal[1];
    }
    if (s_grid_swatch_end>s_grid_swatch_start) {
        for(int i=s_grid_swatch_start;i<s_grid_swatch_end;++i) {
            const int j=i-s_grid_swatch_start, x0=54+(j%4)*96;
            /* A capital is seven 5 px cells, centered in the 56 px menu row.
             * The selection outline sits outside the 35 px colour sample. */
            const int y0=58+(j/4)*56;
            if(ly<y0-2 || ly>=y0+37) continue;
            for(int x=x0-2;x<x0+86;++x) {
                const bool edge=x<x0 || x>=x0+84 || ly<y0 || ly>=y0+35;
                if(i==s_grid_swatch_selected && edge) row[x]=pal[2];
                else if(i==s_grid_swatch_confirmed && edge) row[x]=pal[1];
                else if(!edge) {
                    int base=XSW0+(s_grid_swatch_theme?i*3:i);
                    int tone=s_grid_swatch_theme && ly>=y0+23 ? (x<x0+63?1:2) : 0;
                    row[x]=pal[base+tone];
                }
            }
        }
    }
    for (unsigned i=0;i<s_mono_count;++i) {
        const MonoLine *line=&s_mono_lines[i];
        const int unit=line->scale==2 ? 5 : 3;
        int first=10,last=-1;
        for (const char *p=line->text;*p;++p) {
            unsigned ch=(unsigned char)*p;
            if(ch<32 || ch>126) ch='?';
            for(int r=0;r<10;++r) if(mc_grid[ch-32][r]) {
                if(r>7 && (ch=='g'||ch=='j'||ch=='p'||ch=='q'||ch=='y')) continue;
                if(r<first) first=r;
                if(r>last) last=r;
            }
        }
        if(last<first) continue;
        int oy;
        if(line->ink==254) oy=(48-(last-first+1)*unit)/2-first*unit;
        else if(line->ink==255 && line->y>=400) oy=346;
        else if(line->scale==2 && (s_native_list_cards || s_native_progress>=0)) {
            int idx=(line->y-60)/COMPACT_PITCH;
            if(idx<0) idx=0;
            int top=48+idx*56;
            oy=top+(56-(last-first+1)*unit)/2-first*unit;
        } else if(s_native_list_cards && i && s_mono_lines[i-1].scale==2 &&
                  line->y-s_mono_lines[i-1].y<70) {
            const MonoLine *primary=&s_mono_lines[i-1];
            int idx=(primary->y-60)/COMPACT_PITCH;
            if(idx<0) idx=0;
            int pf=10,pl=-1;
            for(const char *p=primary->text;*p;++p) {
                unsigned ch=(unsigned char)*p;
                if(ch<32 || ch>126) ch='?';
                for(int r=0;r<10;++r) if(mc_grid[ch-32][r]) {
                    if(r>7 && (ch=='g'||ch=='j'||ch=='p'||ch=='q'||ch=='y')) continue;
                    if(r<pf) pf=r;
                    if(r>pl) pl=r;
                }
            }
            int py=48+idx*56+(56-(pl-pf+1)*5)/2-pf*5;
            oy=py+(pl+1)*5-(last+1)*unit;
        } else if(s_grid_mark_h==ZONE_PITCH && line->scale==1) {
            int idx=(line->y-60)/ZONE_PITCH;
            if(idx<0) idx=0;
            int top=48+(idx*ZONE_PITCH*4+2)/5;
            int bottom=48+((idx+1)*ZONE_PITCH*4+2)/5;
            oy=top+(bottom-top-(last-first+1)*unit)/2-first*unit;
        } else oy=(line->y*4+2)/5;
        int glyph_row=(ly-oy)/unit;
        if(ly<oy || glyph_row>=10) continue;
        unsigned fg=line->ink==254 ? (s_theme_dark ? pal[0] : pal[0])
                                    : pal[line->ink==255 ? 2 : line->ink];
        if(line->ink==255) {
            unsigned b=pal[0];
            fg=((((fg>>11)&31)*7+((b>>11)&31)*3)/10<<11)
              | ((((fg>>5)&63)*7+((b>>5)&63)*3)/10<<5)
              | (((fg&31)*7+(b&31)*3)/10);
        }
        int advance=line->scale==2 ? 6*unit : line->advance*unit/2;
        int x0=48+(line->x*4+2)/5;
        if(line->align_right || (line->ink==255 && line->text[0]=='B' &&
                                  line->text[1]==':')) {
            int last_x=0;
            for(unsigned j=0;line->text[j];++j) {
                unsigned ch=(unsigned char)line->text[j];
                if(ch<32 || ch>126) ch='?';
                unsigned bits=0;
                for(int r=0;r<10;++r) bits|=mc_grid[ch-32][r];
                for(int k=0;k<6;++k)
                    if(bits&(1u<<k)) last_x=(int)j*advance+(k+1)*unit;
            }
            x0=line->align_right ? 432-13-last_x : 240-last_x/2;
        }
        if(s_size_q==15) {
            /* Fullscreen's rounded corners reach farther into the first and
             * last bands. Keep heading and footer text inside their safe area. */
            if(line->ink==254 || (line->ink==255 && line->text[0]=='A')) x0+=20;
            else if(line->ink==255 && line->align_right) x0-=20;
        } else if(s_size_q==14 && s_round_corners) {
            if(line->ink==254 || (line->ink==255 && line->text[0]=='A')) x0+=10;
            else if(line->ink==255 && line->align_right) x0-=10;
        }
        for(unsigned j=0;line->text[j];++j) {
            unsigned ch=(unsigned char)line->text[j];
            if(ch<32 || ch>126) ch='?';
            unsigned bits=mc_grid[ch-32][glyph_row];
            for(int k=0;k<6;++k) if(bits&(1u<<k)) {
                int left=x0+(int)j*advance+k*unit;
                for(int x=left;x<left+unit;++x)
                    if(x>=48 && x<432) row[x]=(uint16_t)fg;
            }
        }
    }
    if(s_size_q>12 && ly<48) {
        int top=s_size_q==15?6:5, lo=12, hi=91;
        if(ly>=26) { top=26; lo=92; hi=155; }
        if(ly>=top && ly<top+16) {
            int first=hi+1,last=lo-1;
            for(int sy=4;sy<12;++sy)
                for(int sx=lo;sx<=hi;++sx) if(s_vlcd[sy*VL+sx]) {
                    if(sx<first) first=sx;
                    if(sx>last) last=sx;
                }
            if(last>=first) {
                int right=s_size_q==15?(lo==12?396:414):s_size_q==14 && lo==12?400:420;
                int left=right-2*(last-first+1);
                int sy=4+(ly-top)/2;
                for(int x=left;x<right;++x)
                    if(x>=48 && x<432 && s_vlcd[sy*VL+first+(x-left)/2]) row[x]=pal[0];
            }
        }
    }
}

/* Password, network name and other text entry share one native 384px grid. */
static void native_keyboard_text(uint16_t *row, int ly, int x, int top,
                                 const char *label, uint16_t ink)
{
    static const uint8_t dong[10]={0,16,56,22,25,17,30,0,31,0};
    static const uint8_t euro[10]={0,12,18,7,2,7,18,12,0,0};
    static const uint8_t pound[10]={0,12,18,2,15,2,2,31,0,0};
    static const uint8_t bullet[10]={0,0,0,0,6,6,0,0,0,0};
    static const uint8_t quote[10]={0,4,4,2,0,0,0,0,0,0};
    static const uint8_t dquote[10]={0,10,10,5,0,0,0,0,0,0};
    int gy=ly-top;
    if(gy<0 || gy>=30) return;
    for(int i=0,cell=0;label[i];++cell) {
        unsigned ch=(unsigned char)label[i++];
        const uint8_t *special=ch==0x7f?dong:ch==0x80?euro:ch==0x81?pound:
            ch==0x82?bullet:ch==0x83?quote:ch==0x84?dquote:NULL;
        if(ch==0xe2 && (unsigned char)label[i]==0x82) {
            unsigned tail=(unsigned char)label[i+1];
            special=tail==0xab?dong:tail==0xac?euro:tail==0xa2?bullet:NULL;
            if(special) i+=2;
        } else if(ch==0xc2 && (unsigned char)label[i]==0xa3) {special=pound;++i;}
        if(ch==0xe2 && !special && (unsigned char)label[i]==0x80) {
            unsigned tail=(unsigned char)label[i+1];
            special=tail==0x99?quote:tail==0x9d?dquote:NULL;
            if(special) i+=2;
        }
        if(ch<32 || ch>126) ch='?';
        unsigned bits=special?special[gy/3]:mc_grid[ch-32][gy/3];
        for(int col=0;col<6;++col) if(bits&(1u<<col)) {
            int px=48+x+cell*18+col*3;
            for(int dx=0;dx<3;++dx) if(px+dx>=56 && px+dx<424) row[px+dx]=ink;
        }
    }
}
/* All keyboard geometry is native 384px. The 448/480 sizes scale this
 * finished framebuffer; touch uses these same rectangles. */
static void native_kb_rect(int k,int *x,int *y,int *w,int *h)
{
    static const short edge[8]={0,55,110,165,220,275,330,384};
    static const short line[6]={109,165,220,275,330,384};
    if(k==33) {*x=330;*y=48;*w=54;*h=61;return;}
    if(k==29 || k==30 || k==31 || k==34) {
        *y=330;*h=54;
        int a,b;
        if(s_keyboard_page<2) {
            a=k==29?0:k==30?82:k==31?165:275;
            b=k==29?82:k==30?165:k==31?275:384;
        } else {
            a=k==29?0:k==31?110:275;
            b=k==29?110:k==31?275:384;
        }
        *x=a;*w=b-a;return;
    }
    if(k==28 || k==32 || (s_keyboard_page<2 && k>=22 && k<=26) ||
       (s_keyboard_page>=2 && k>=21 && k<=24)) {
        int col=k==28?0:k==32?6:s_keyboard_page<2?k-21:k-19;
        *x=edge[col];*y=275;*w=edge[col+(k==28 && s_keyboard_page>=2?2:1)]-edge[col];*h=55;
        return;
    }
    int col=k%7,row=k/7;
    *x=edge[col];*y=line[row];*w=edge[col+1]-edge[col];*h=line[row+1]-line[row];
}
static int native_kb_label_x(const char *label,int x,int w)
{
    int first=999,last=-1;
    for(int i=0;label[i];++i) {
        unsigned ch=(unsigned char)label[i],bits=0;
        if(ch>=32 && ch<=126) for(int r=0;r<10;++r) bits|=mc_grid[ch-32][r];
        else bits=31;
        for(int c=0;c<6;++c) if(bits&(1u<<c)) {
            int at=i*18+c*3;
            if(at<first) first=at;
            if(at+3>last) last=at+3;
        }
    }
    return last<0?x+w/2:x+(w-(last-first))/2-first;
}
static int native_kb_label_top(const char *label,int y,int h)
{
    int first=10,last=-1;
    for(const char *p=label;*p;++p) {
        unsigned ch=(unsigned char)*p;
        if(ch<32 || ch>126) ch='?';
        for(int r=0;r<10;++r) if(mc_grid[ch-32][r]) {
            if(r<first) first=r;
            if(r>last) last=r;
        }
    }
    return last<0?y:y+(h-(last-first+1)*3)/2-first*3;
}
static void native_keyboard_row(uint16_t *row, int ly, const uint16_t *pal)
{
    /* Use the same heading renderer as every native menu card. */
    if(ly<48) { native_card_row(row,ly,pal); return; }
    for(int x=48;x<432;++x) row[x]=pal[0];
    uint16_t ink=pal[2], selected=pal[3];
    const int active=s_keyboard_pressed>=0?s_keyboard_pressed:s_keyboard_cur;
    for(int k=0;k<35;++k) if(s_keyboard_labels[k][0]) {
        int x,y,w,h; native_kb_rect(k,&x,&y,&w,&h);
        int x0=48+x,x1=x0+w,y0=y,y1=y+h;
        if(ly>=y0 && ly<y1) {
            uint16_t fill=k==active?selected:pal[0];
            for(int px=x0;px<x1;++px) if(px>=48 && px<432)
                row[px]=(k!=33 && (ly==109 || (y1<384 && ly==y1-1) ||
                    (x1<432 && px==x1-1)))?ink:fill;
        }
        if(k==28 && s_keyboard_page<2) {
            static const uint8_t up[7]={0,0,4,14,31,0,0};
            static const uint8_t on[7]={0,4,14,31,0,31,0};
            int iy=(ly-(y0+(y1-y0-21)/2))/3;
            if(iy>=0 && iy<7) for(int c=0;c<5;++c)
                if((s_keyboard_shift?on:up)[iy]&(1u<<c)) {
                    int px=x0+(x1-x0-15)/2+c*3;
                    for(int dx=0;dx<3;++dx) row[px+dx]=ink;
                }
        } else if(k==31 || k==32 || k==33 || k==34) {
            static const uint8_t erase[8]={0,8,12,14,12,8,0,0};
            static const uint8_t space[8]={0,0,0,0,129,129,255,0};
            static const uint8_t eye[8]={0,60,66,153,153,66,60,0};
            static const uint8_t check[8]={0,1,3,134,204,120,48,0};
            if(k==33 && !s_keyboard_show) {
                /* Rotate the Monocraft ')' glyph clockwise: its arc now
                 * bends down, with exactly the same 3px cells as the text. */
                const int left=x0+(w-21)/2,top=y0+(h-9)/2;
                for(int r=1;r<=7;++r) for(int c=1;c<=3;++c)
                    if((mc_grid[')'-32][r]&(1u<<c)) && ly>=top+(c-1)*3 && ly<top+c*3) {
                        int px=left+(7-r)*3;
                        for(int dx=0;dx<3;++dx) row[px+dx]=ink;
                    }
                continue;
            }
            const uint8_t *icon=k==31?space:k==32?erase:k==33?eye:check;
            int cols=k==32?5:8, iy=(ly-(y0+(y1-y0-24)/2))/3;
            if(iy>=0 && iy<8) for(int c=0;c<cols;++c) {
                bool dot=(icon[iy]&(k==32?(1u<<c):(0x80u>>c)))!=0;
                if(dot) {
                    int px=x0+(x1-x0-cols*3)/2+c*3;
                    for(int dx=0;dx<3;++dx) row[px+dx]=ink;
                }
            }
        } else native_keyboard_text(row,ly,native_kb_label_x(s_keyboard_labels[k],x,w),
                                    native_kb_label_top(s_keyboard_labels[k],y,h),
                                    s_keyboard_labels[k],ink);
    }
    /* Match the menu heading inset after the native 384px view is scaled. */
    native_keyboard_text(row,ly,10,61,s_keyboard_field,ink);
}

static void sized_heading_status_row(uint16_t *row, int y, const uint16_t *pal, bool swap)
{
    if(s_size_q<=12) return;
    const int heading_top=s_ax+8*s_area/MEDIUM_VIEW;
    const int heading_h=30*s_area/MEDIUM_VIEW;
    const int gap=(heading_h-32)/3;
    const int top_clock=heading_top+gap+(s_size_q==15?1:0);
    const int top_bat=heading_top+gap+16+gap;
    const bool clock=y>=top_clock && y<top_clock+16;
    if(!clock && (y<top_bat || y>=top_bat+16)) return;
    const int top=clock?top_clock:top_bat;
    const int src_lo=clock?12:92,src_hi=clock?91:155;
    int first=src_hi+1,last=src_lo-1;
    for(int sy=4;sy<12;++sy) for(int sx=src_lo;sx<=src_hi;++sx)
        if(s_vlcd[sy*VL+sx]) {
            if(sx<first) first=sx;
            if(sx>last) last=sx;
        }
    if(last<first) return;
    /* At 480 the clock sits a little to the left of the battery. */
    const int inset=s_size_q==15?(clock?58:36):s_size_q==14 && clock?24:8;
    const int right=s_ax+248*s_area/MEDIUM_VIEW-inset;
    const int left=right-2*(last-first+1);
    if(left<s_ax || right>s_ax+s_area) return;
    uint16_t ink=s_theme_dark?0:pal[0];
    if(swap) ink=__builtin_bswap16(ink);
    const int sy=4+(y-top)/2;
    for(int x=left;x<right;++x)
        if(s_vlcd[sy*VL+first+(x-left)/2]) row[x]=ink;
}

static void sized_menu_row(uint16_t *row, int y, const uint16_t *pal, const uint16_t *grid,
                           bool swap, SizedMenuRowCache *cache)
{
    if (s_size_q <= 12 && y < s_ax && y >= MEDIUM_STATUS_Y && y < MEDIUM_STATUS_Y + 24) {
        medium_menu_row(row, y, pal, grid, swap, true);
        return;
    }
    if (s_keyboard_grid || (s_drawing_cards && (s_native_list_cards || s_native_ui_screen))) {
        const uint16_t outer=s_size_q>12 ? 0 : (swap?__builtin_bswap16(s_border_ui_col):s_border_ui_col);
        for(int x=0;x<SCR_W;++x) row[x]=outer;
        if(s_ax>0 && (!s_round_corners || s_area==480) && y>=s_ax-FRAME_EDGE_PX && y<s_ax+s_area+FRAME_EDGE_PX)
            for(int x=s_ax-FRAME_EDGE_PX;x<s_ax+s_area+FRAME_EDGE_PX;++x)
                if((unsigned)x<SCR_W && (x<s_ax || x>=s_ax+s_area ||
                   y<s_ax || y>=s_ax+s_area)) row[x]=0;
        if(y<s_ax || y>=s_ax+s_area) { rounded_menu_edge(row,y,swap); return; }
        const int ny=(y-s_ax)*384/s_area;
        if(cache->native_y!=ny) {
            if(s_keyboard_grid) native_keyboard_row(cache->native,ny,pal);
            else native_card_row(cache->native,ny,pal);
            cache->native_y=ny;
        }
        for(int x=s_ax;x<s_ax+s_area;++x) {
            uint16_t c=cache->native[48+(x-s_ax)*384/s_area];
            row[x]=swap?__builtin_bswap16(c):c;
        }
        rounded_menu_edge(row,y,swap);
        return;
    }
    const uint16_t bg = s_size_q>12 ? 0 : (swap ? __builtin_bswap16(s_border_ui_col) : s_border_ui_col);
    for (int x = 0; x < SCR_W; ++x) row[x] = bg;
    if (s_ax > 0 && (!s_round_corners || s_area==480) && y >= s_ax - FRAME_EDGE_PX && y < s_ax + s_area + FRAME_EDGE_PX)
        for (int x = s_ax - FRAME_EDGE_PX; x < s_ax + s_area + FRAME_EDGE_PX; ++x)
            if ((unsigned)x < SCR_W && (x < s_ax || x >= s_ax + s_area ||
                y < s_ax || y >= s_ax + s_area)) row[x] = 0;
    if(y<s_ax || y>=s_ax+s_area) { rounded_menu_edge(row,y,swap); return; }
    int sy=MEDIUM_ORIGIN+(y-s_ax)*MEDIUM_VIEW/s_area;
    if (cache->source_y != sy) {
        /* Sized menus rasterize Monocraft at the destination below. Scaling
         * the 256px glyphs by 1.5 made some strokes 4px and others 5px. */
        unsigned saved_mono_count = s_mono_count;
        if (s_drawing_cards) s_mono_count = 0;
        medium_menu_row(cache->pixels, sy, pal, grid, false, false);
        s_mono_count = saved_mono_count;
        cache->source_y = sy;
    }
    for(int x=s_ax;x<s_ax+s_area;x++) {
        uint16_t c=cache->pixels[MEDIUM_ORIGIN+(x-s_ax)*MEDIUM_VIEW/s_area];
        row[x]=swap?__builtin_bswap16(c):c;
    }
    if (s_drawing_cards) {
        for (unsigned i=0; i<s_mono_count; ++i) {
            const MonoLine *line=&s_mono_lines[i];
            const int source_unit=line->scale==2 ? 3 : 2;
            const int unit=(source_unit*s_area+MEDIUM_VIEW/2)/MEDIUM_VIEW;
            int origin_y=s_ax+((8+line->y/2)*s_area+MEDIUM_VIEW/2)/MEDIUM_VIEW;
            if (line->scale==1 && i>0 && s_mono_lines[i-1].scale==2 &&
                line->y-s_mono_lines[i-1].y<70) {
                const MonoLine *primary=&s_mono_lines[i-1];
                const int primary_y=s_ax+((8+primary->y/2)*s_area+MEDIUM_VIEW/2)/MEDIUM_VIEW;
                const int primary_unit=(3*s_area+MEDIUM_VIEW/2)/MEDIUM_VIEW;
                origin_y=primary_y+(grid_last_ink_row(primary->text)+1)*primary_unit
                          -(grid_last_ink_row(line->text)+1)*unit;
            }
            const int dy=y-origin_y;
            if (dy<0 || dy>=10*unit) continue;
            const int glyph_row=dy/unit;
            unsigned fg=line->ink==254 ? (s_theme_dark ? 0 : pal[0])
                                        : pal[line->ink==255 ? 2 : line->ink];
            if (line->ink==255) {
                unsigned bg=pal[0];
                fg=((((fg>>11)&31)*7+((bg>>11)&31)*3)/10<<11)
                  | ((((fg>>5)&63)*7+((bg>>5)&63)*3)/10<<5)
                  | (((fg&31)*7+(bg&31)*3)/10);
            }
            const uint16_t ink=swap?__builtin_bswap16(fg):fg;
            const int origin_x=s_ax+((8+line->x/2)*s_area+MEDIUM_VIEW/2)/MEDIUM_VIEW;
            int safe_x=origin_x;
            if(s_size_q==15) {
                if(line->ink==254 || (line->ink==255 && line->text[0]=='A')) safe_x+=25;
                else if(line->ink==255 && line->align_right) safe_x-=25;
            }
            const int advance=line->scale==2 ? 6*unit : line->advance*unit/2;
            for (unsigned j=0;line->text[j];++j) {
                unsigned ch=(unsigned char)line->text[j];
                if(ch<32 || ch>126) ch='?';
                unsigned bits=mc_grid[ch-32][glyph_row];
                for(int k=0;k<6;++k) if(bits&(1u<<k)) {
                    int left=safe_x+(int)j*advance+k*unit;
                    int right=left+unit;
                    if(left<s_ax) left=s_ax;
                    if(right>s_ax+s_area) right=s_ax+s_area;
                    for(int x=left;x<right;++x) row[x]=ink;
                }
            }
        }
    }
    sized_heading_status_row(row,y,pal,swap);
    rounded_menu_edge(row,y,swap);
}

#ifdef TAMANEST_UI_TRACE
static void ui_trace_flush(lv_event_t *event)
{
    static unsigned strips, bytes;
    static int64_t started;
    const lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_REFR_START) {
        started = esp_timer_get_time();
        strips = bytes = 0;
    } else if (code == LV_EVENT_FLUSH_START) {
        const lv_area_t *area = lv_event_get_param(event);
        ++strips;
        bytes += lv_area_get_width(area) * lv_area_get_height(area) * sizeof(uint16_t);
    } else if (code == LV_EVENT_REFR_READY && strips) {
        ESP_LOGI(TAG, "UI_LVGL,%lld,%lld,%u,%u", (long long)started,
                 (long long)esp_timer_get_time(), strips, bytes);
    }
}
#endif

static __attribute__((noinline, optimize("Os"))) void vlcd_present(void)
{
    /* with LCD LOOK / COLOUR on, the menu goes through the same colour tables as the games */
    uint16_t pal[XPAL_END], grid[XPAL_END];
    const bool fx = colour_fx_on() && s_col_lut && s_grid_lut;
    const bool digimon = s_dmc_active && s_vlcd_direct;
    for (int i = 0; i < XPAL_END; i++) {
        const uint16_t c = i < 4 ? PAL[i] : XPAL[i - 4];
        if (s_theme_dark && i == 0) {
            /* LCD Look lifts black to blue-grey. The dark menu background
             * stays true AMOLED black for every theme and game core. */
            pal[i] = grid[i] = 0;
            continue;
        }
        if (digimon) {
            dc_menu_ink(c, &pal[i], &grid[i]);
#if !CONFIG_TAMANEST_BOARD_LCD154
            grid[i] = pal[i];
#endif
            continue;
        }
        uint16_t d = i < 4 ? PAL_GRID[i] : (uint16_t)(((((c >> 11) & 31) * 7 / 8) << 11) | ((((c >> 5) & 63) * 7 / 8) << 5) | ((c & 31) * 7 / 8));
        pal[i] = fx ? s_col_lut[c] : c;
#if CONFIG_TAMANEST_BOARD_LCD154
        grid[i] = fx && MENU_GRID_LUT ? s_grid_lut[c] : fx ? s_col_lut[d] : d;
#else
        (void)d;
        grid[i] = pal[i];
#endif
    }
#if TL_MENUSHOT
    if (s_vlcd_direct) { extern int64_t s_mshot_t; s_mshot_t = esp_timer_get_time(); }   /* (the quick menu draws directly) */
#endif
    if (s_vlcd_direct) { vlcd_panel_present(pal, grid); if (s_boot_dark) { s_boot_dark = false; bsp_display_brightness_set(s_brightness); } return; }
    if (!s_fb_img || TL_T18BENCH) return;          /* (bench builds draw nothing: their ROM load at start-up crashed in LVGL) */
    bsp_display_lock(-1);
#ifdef TAMANEST_UI_TRACE
    ESP_LOGI(TAG, "UI_RENDER,%lld,main,%s", (long long)esp_timer_get_time(),
             !(medium_menu_active() || sized_menu_active()) ? "legacy" :
             !s_medium_fb_valid ? "frame-invalid" :
             s_medium_center_invalid ? "center-invalid" : "pixel-compare");
#endif
    if (medium_menu_active() && !sized_menu_active()) {
        if (!s_emu_running && !s_menu_shell_suspended) menu_shell_prepare();
        bool full = !s_medium_fb_valid;
        if (full) {
            for (int y = 0; y < SCR_H; ++y) medium_menu_row(s_fb + y * SCR_W, y, pal, grid, false, true);
            screen_flush();
            s_medium_fb_valid = true;
        } else {
            uint16_t line[480];
            lv_area_t dirty[5];
            for (int i = 0; i < 5; ++i)
                dirty[i] = (lv_area_t){.x1=SCR_W, .y1=SCR_H, .x2=-1, .y2=-1};
            for (int y = 0; y < SCR_H; ++y) {
                bool status = y >= MEDIUM_STATUS_Y && y < MEDIUM_STATUS_Y + 24;
                bool body = y >= MEDIUM_ORIGIN && y < MEDIUM_ORIGIN + MEDIUM_VIEW;
                if (!status && !body) continue;
                medium_menu_row(line, y, pal, grid, false, false);
                int lo = status ? MEDIUM_CLOCK_X : MEDIUM_ORIGIN;
                int hi = status ? MEDIUM_BAT_RIGHT : MEDIUM_ORIGIN + MEDIUM_VIEW;
                uint16_t *dst = s_fb + y * SCR_W;
                /* Most rows are identical on a cursor move. */
                if (!s_medium_center_invalid && !memcmp(dst + lo, line + lo, (hi-lo)*sizeof(uint16_t))) continue;
                for (int x = lo; x < hi; ++x) if (s_medium_center_invalid || dst[x] != line[x]) {
                    dst[x] = line[x];
                    lv_area_t *area = &dirty[y < 40 ? 0 : 1 + (y - 40) / 112];
                    if (x < area->x1) area->x1 = x;
                    if (x > area->x2) area->x2 = x;
                    if (y < area->y1) area->y1 = y;
                    if (y > area->y2) area->y2 = y;
                }
            }
            for (int i = 0; i < 5; ++i)
                if (dirty[i].x1 <= dirty[i].x2)
                    lv_obj_invalidate_area(s_fb_img, &dirty[i]);
            s_medium_center_invalid = false;
        }
        goto menu_present_done;
    }
    if (sized_menu_active()) {
        SizedMenuRowCache cache = {.source_y = -1, .native_y = -1};
        if (!s_medium_fb_valid) {
            for (int y = 0; y < SCR_H; ++y) sized_menu_row(s_fb + y * SCR_W, y, pal, grid, false, &cache);
            screen_flush();
            s_medium_fb_valid = true;
        } else {
            uint16_t line[SCR_W];
            lv_area_t dirty[5];
            for (int i = 0; i < 5; ++i)
                dirty[i] = (lv_area_t){.x1=SCR_W, .y1=SCR_H, .x2=-1, .y2=-1};
            for (int y = 0; y < SCR_H; ++y) {
                sized_menu_row(line, y, pal, grid, false, &cache);
                uint16_t *dst = s_fb + y * SCR_W;
                for (int x = 0; x < SCR_W; ++x) {
                    if (dst[x] == line[x] && !(s_medium_center_invalid &&
                            x >= s_ax && x < s_ax + s_area && y >= s_ax && y < s_ax + s_area)) continue;
                    dst[x] = line[x];
                    lv_area_t *area = &dirty[y < 40 ? 0 : 1 + (y - 40) / 112];
                    if (x < area->x1) area->x1 = x;
                    if (x > area->x2) area->x2 = x;
                    if (y < area->y1) area->y1 = y;
                    if (y > area->y2) area->y2 = y;
                }
            }
            for (int i = 0; i < 5; ++i)
                if (dirty[i].x1 <= dirty[i].x2)
                    lv_obj_invalidate_area(s_fb_img, &dirty[i]);
        }
        s_medium_center_invalid = false;
        goto menu_present_done;
    }
    s_medium_fb_valid = false;
    const int py0 = s_present_y0 * 3, py1 = s_present_y1 * 3;   /* panel rows */
    for (int vy = s_present_y0; vy < s_present_y1; vy++) {
        uint16_t *r0 = s_fb + (vy * 3) * SCR_W, *r1 = r0 + SCR_W, *r2 = r1 + SCR_W;
        const uint8_t *src = s_vlcd + vy * VL;
        for (int vx = 0; vx < VL; vx++) {
            uint16_t c = pal[src[vx]], g = grid[src[vx]];
            int x = vx * 3;
            r0[x] = c; r0[x + 1] = c; r0[x + 2] = g;
            r1[x] = c; r1[x + 1] = c; r1[x + 2] = g;
            r2[x] = g; r2[x + 1] = g; r2[x + 2] = g;
        }
    }
    if (s_ov_text)                                 /* full-resolution title line */
        for (int Y = s_ov_y > py0 ? s_ov_y : py0; Y < s_ov_y + 32 && Y < py1; Y++)
            for (int X = 0; X < SCR_W; X++) { int o = ov_pixel(X, Y); if (o) s_fb[Y * SCR_W + X] = o == 1 ? pal[2] : grid[2]; }
    if (s_ovpic_n) for (int Y = py0; Y < py1; Y++) ovpic_row(s_fb + Y * SCR_W, Y, fx, false);
    if(s_drawing_cards) for(int y=py0;y<py1;++y)nunito_row(s_fb+y*SCR_W,y,pal,false);
    /* (the pictures stay until the next vlcd_clear: a redraw of the same screen, e.g. after the menu woke up, shows
     * them again - they were missing after a menu sleep, owner 2026-12-14) */
    if (py0 > 0 || py1 < SCR_H) {
        lv_area_t a = { .x1 = 0, .y1 = py0, .x2 = SCR_W - 1, .y2 = py1 - 1 };
        lv_obj_invalidate_area(s_fb_img, &a);
    } else screen_flush();
menu_present_done:
#if TL_MENUSHOT
    { extern int64_t s_mshot_t; s_mshot_t = esp_timer_get_time(); }
#endif
    if (s_boot_dark) lv_refr_now(NULL);           /* first frame: draw it now (normally LVGL's task draws it later) */
    bsp_display_unlock();
    if (s_boot_dark) {                             /* first frame at start-up: let the last strip reach the panel, then light it */
        vTaskDelay(pdMS_TO_TICKS(40));
        s_boot_dark = false;
        bsp_display_brightness_set(s_brightness);
    }
}

/* ---- Game screen: drawn straight to the panel, bypassing LVGL ("dummy draw" mode of the LVGL adapter).
 * Only the rectangle that changed since the last frame is sent, scaled 3x, in small strips from an internal
 * DMA buffer. Much less data than letting LVGL redraw the whole 384x384 area through PSRAM. */
#define STRIP_BYTES 12288
static lv_display_t *s_disp;
static uint16_t *s_strip;                         /* internal, DMA capable */
static uint16_t (*s_shown)[GRAM_W];               /* last picture sent to the panel (PSRAM) */
/* Finished picture: the game's screen memory copied only when the game finishes writing a window, so a
 * half-written window is never shown (Plus Color writes its windows slowly, pixel by pixel). */
static uint16_t (*s_ready)[GRAM_W];
static SemaphoreHandle_t s_ready_mtx;
static volatile bool s_ready_new;
static volatile int64_t s_ready_t;                /* time of the last finished window */
static volatile bool s_r02_frame_valid;            /* (Rurounik R19) a committed colour picture exists for this wake */
static uint8_t s_r02_frame_madctl, s_r02_frame_inv; /* its colour order / inversion (under s_ready_mtx) */
static uint16_t (*s_gram)[GRAM_W];
static bool s_show_all;

/* The menu's virtual LCD sent straight to the panel (while a game owns the screen), 8 panel rows at a time. */
static bool s_direct_strip_valid;
static int s_direct_strip_first, s_direct_strip_last, s_direct_strip_area;
static bool s_menu_size_changed;
static __attribute__((noinline, optimize("Os"))) void vlcd_panel_present(const uint16_t *pal, const uint16_t *grid)
{
    /* A size change must repaint the entire panel once. Otherwise the quick
     * menu's centre-only transfer leaves pixels from the old, larger frame. */
    const bool whole_once = s_menu_size_changed;
    s_menu_size_changed = false;
    const bool centre_only = !whole_once && medium_menu_active() && s_area > 0 && s_area < SCR_W && !dc_show_sample;
    const int domain_first = centre_only ? s_ax : 0;
    const int domain_last = centre_only ? s_ax + s_area : SCR_H;
    if (domain_first != s_direct_strip_first || domain_last != s_direct_strip_last || s_area != s_direct_strip_area) {
        s_direct_strip_valid = false;
        s_direct_strip_first = domain_first; s_direct_strip_last = domain_last; s_direct_strip_area = s_area;
    }
    const int first = s_level_partial && s_direct_strip_valid ? s_ax + 104 * s_area / 384 : domain_first;
    const int last = s_level_partial && s_direct_strip_valid ? s_ax + 240 * s_area / 384 : domain_last;
#ifdef TAMANEST_UI_TRACE
    const int64_t render_start_us = esp_timer_get_time();
    const bool shadow_valid = s_direct_strip_valid;
    int64_t blit_us = 0;
    unsigned submitted = 0, bytes = 0, errors = 0;
#endif
    enum { rows_per_strip = 12 };
    struct { uint16_t x0, y0, x1, y1; } dirty[(SCR_H + rows_per_strip - 1) / rows_per_strip];
    unsigned dirty_count = 0;
    SizedMenuRowCache cache = {.source_y = -1, .native_y = -1};
    for (int Y = first; Y < last; Y += rows_per_strip) {
        uint16_t *o = s_strip;
        const int end = Y + rows_per_strip < last ? Y + rows_per_strip : last;
        for (int yy = Y; yy < end; yy++) {
            if (medium_menu_active() && !sized_menu_active() && !dc_show_sample) {
                medium_menu_row(o, yy, pal, grid, true, true);
                o += SCR_W;
                continue;
            }
            if (sized_menu_active() && !dc_show_sample) {
                sized_menu_row(o, yy, pal, grid, true, &cache);
                o += SCR_W;
                continue;
            }
            const uint8_t *src = s_vlcd + (yy / 3) * VL;
            bool grow = (yy % 3) == 2;
            for (int vx = 0; vx < VL; vx++) {
                uint16_t c = pal[src[vx]], g = grid[src[vx]];
                c = (uint16_t)((c >> 8) | (c << 8)); g = (uint16_t)((g >> 8) | (g << 8));
                *o++ = grow ? g : c; *o++ = grow ? g : c; *o++ = g;
            }
            if (s_ov_text && yy >= s_ov_y && yy < s_ov_y + 32) {   /* full-resolution title line */
                uint16_t *row = o - SCR_W, ci = (uint16_t)((pal[2] >> 8) | (pal[2] << 8)), gi = (uint16_t)((grid[2] >> 8) | (grid[2] << 8));
                for (int X = 0; X < SCR_W; X++) { int ov = ov_pixel(X, yy); if (ov) row[X] = ov == 1 ? ci : gi; }
            }
            if (s_ovpic_n) ovpic_row(o - SCR_W, yy, colour_fx_on() && s_col_lut, true);
            if (dc_show_sample) dc_sample_row(o - SCR_W, yy);
            if(s_drawing_cards)nunito_row(o-SCR_W,yy,pal,true);
        }
        /* s_fb is idle while a game owns the panel. Use it as a shadow of the
         * quick menu's last frame, then send only the changed rectangle. */
        const int xfirst = centre_only ? s_ax : 0;
        const int xlast = centre_only ? s_ax + s_area : SCR_W;
        int x0 = xlast, x1 = xfirst - 1, y0 = end, y1 = Y - 1;
        for (int yy = Y; yy < end; ++yy) {
            uint16_t *src = s_strip + (yy - Y) * SCR_W;
            uint16_t *old = s_fb + yy * SCR_W;
            if (!s_direct_strip_valid) { x0 = xfirst; x1 = xlast - 1; y0 = Y; y1 = end - 1; }
            else if (memcmp(src + xfirst, old + xfirst, (size_t)(xlast - xfirst) * 2)) {
                if (yy < y0) y0 = yy;
                if (yy > y1) y1 = yy;
                for (int x = xfirst; x < xlast; ++x) if (src[x] != old[x]) {
                    if (x < x0) x0 = x;
                    if (x > x1) x1 = x;
                }
            }
            memcpy(old + xfirst, src + xfirst, (size_t)(xlast - xfirst) * 2);
        }
        if (x1 < x0) continue;
        x0 &= ~1; y0 &= ~1;
        x1 = (x1 + 2) & ~1; y1 = (y1 + 2) & ~1; /* exclusive, even panel coordinates */
        if (x1 > xlast) x1 = xlast;
        if (y1 > end) y1 = end;
        dirty[dirty_count++] = (typeof(dirty[0])){x0, y0, x1, y1};
    }
    /* Finish composition before the first transfer so rendering cost does
     * not leave the display showing half of the previous screen. */
    bool all_sent = true;
    for (unsigned i = 0; i < dirty_count;) {
        const int x0 = dirty[i].x0, x1 = dirty[i].x1;
        int y0 = dirty[i].y0, y1 = dirty[i].y1;
        const int w = x1 - x0;
        ++i;
        while (i < dirty_count && dirty[i].x0 == x0 &&
               dirty[i].x1 == x1 && dirty[i].y0 == y1) {
            y1 = dirty[i++].y1;
        }
        /* Split an adjacent run at DMA capacity, never widening the region. */
        const int rows = (STRIP_BYTES / (w * sizeof(*s_strip))) & ~1;
        for (int top = y0; top < y1; top += rows) {
            const int bottom = top + rows < y1 ? top + rows : y1;
            for (int yy = top; yy < bottom; ++yy)
                memcpy(s_strip + (yy - top) * w, s_fb + yy * SCR_W + x0, (size_t)w * 2);
#ifdef TAMANEST_UI_TRACE
#ifdef TAMANEST_UI_TRACE_REGIONS
        const int64_t submit_us = esp_timer_get_time();
        ESP_LOGI(TAG, "UI_FLUSH,%lld,direct,%d,%d,%d,%d",
                 (long long)submit_us, x0, top, x1, bottom);
#endif
        const int64_t blit_start_us = esp_timer_get_time();
        const esp_err_t result = esp_lv_adapter_dummy_draw_blit(s_disp, x0, top, x1, bottom, s_strip, true);
        blit_us += esp_timer_get_time() - blit_start_us;
        ++submitted;
        bytes += w * (bottom - top) * sizeof(uint16_t);
        if (result != ESP_OK) ++errors;
#else
        const esp_err_t result = esp_lv_adapter_dummy_draw_blit(s_disp, x0, top, x1, bottom, s_strip, true);
#endif
        if (result != ESP_OK) all_sent = false;
    }
    }
    s_direct_strip_valid = all_sent;
#ifdef TAMANEST_UI_TRACE
    const int64_t end_us = esp_timer_get_time();
    ESP_LOGI(TAG, "UI_DIRECT,%lld,%lld,%s,%u,%u,%u,%lld",
             (long long)render_start_us, (long long)end_us,
             shadow_valid ? "compare" : "invalidated", submitted, bytes, errors,
             (long long)blit_us);
#endif
}

static void panel_fill_black(int x0, int y0, int x1, int y1)   /* [x0,x1) x [y0,y1), even coordinates */
{
    int w = x1 - x0, rows = STRIP_BYTES / (w * 2);
    rows &= ~1;
    memset(s_strip, 0, (size_t)w * rows * 2);
    for (int y = y0; y < y1; y += rows) {
        int ye = y + rows < y1 ? y + rows : y1;
        esp_lv_adapter_dummy_draw_blit(s_disp, x0, y, x1, ye, s_strip, true);
    }
}

/* The AMOLED panel is far more vivid than the real toys' LCDs.
 * COLOUR: blend each colour towards its own grey (luma) by s_colour percent (100 = untouched).
 * LCD LOOK: like a backlit colour LCD: black glows a little (cool dark grey), white is a touch dimmer and
 * warmer, and a faint darker line between the pixels (the LCD's pixel grid; s_grid_lut).
 * Two lookup tables of all 65536 colours, rebuilt when a setting changes. */

static __attribute__((noinline, optimize("Os"))) void colour_lut_build(void)
{
    s_skin_hi_dirty = true;                        /* (the classic screen picture is kept with the tables applied) */
    if (!colour_fx_on()) return;
    if (!s_col_lut) s_col_lut = heap_caps_malloc(65536 * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!s_grid_lut) s_grid_lut = heap_caps_malloc(65536 * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (!s_col_lut || !s_grid_lut) return;
    const int k = s_colour;                        /* percent */
    /* levels: black -> lo, white -> hi (per channel, 0..255) */
    const int lo[3] = { 18, 20, 26 }, hi[3] = { 244, 240, 230 };
    for (uint32_t c = 0; c < 65536; c++) {
        int v[3] = { (int)((c >> 11) & 31) * 255 / 31, (int)((c >> 5) & 63) * 255 / 63, (int)(c & 31) * 255 / 31 };
        int y = (v[0] * 77 + v[1] * 150 + v[2] * 29) >> 8;
        int gv[3];
        for (int i = 0; i < 3; i++) {
            v[i] = y + (v[i] - y) * k / 100;
            if (v[i] < 0) v[i] = 0; else if (v[i] > 255) v[i] = 255;   /* (above 100% on the 1.54) */
            if (s_lcd_look) v[i] = lo[i] + v[i] * (hi[i] - lo[i]) / 255;
#if CONFIG_TAMANEST_BOARD_LCD154
            gv[i] = v[i];                       /* (1.54-inch board: no LCD grid - halving the picture would smear its thin lines) */
#else
            gv[i] = v[i] * ((s_size_q == 12 ? 13 : 15) - 2 * (s_filter_strength - 1)) / 16;   /* (used for the GRID, and the menus' grid with LCD COLOURS) */   /* INTENSITY 1X/2X/3X */   /* the gap between LCD pixels: a little darker (softer at the larger sizes, where pixels are 3 or 4 wide) */
#endif   /* the gap between LCD pixels: a little darker (softer at the larger sizes, where pixels are 3 or 4 wide) */
        }
        s_col_lut[c] = (uint16_t)(((v[0] * 31 + 127) / 255) << 11 | ((v[1] * 63 + 127) / 255) << 5 | ((v[2] * 31 + 127) / 255));
        s_grid_lut[c] = (uint16_t)(((gv[0] * 31 + 127) / 255) << 11 | ((gv[1] * 63 + 127) / 255) << 5 | ((gv[2] * 31 + 127) / 255));
    }
}

/* ---- Battery indicator. Icon: 17x10 pixels, a battery outline with up to 3 bars.
 * In a game: icon only, chunky 3x3 pixels in the free space above the game, top right.
 * In the launcher: percentage + icon in the LCD colours, top right of the virtual LCD. */
#define BAT_VW 28                                 /* in-game icon size in icon pixels (3x3 on the panel) */
#define BAT_VH 12
#ifdef CONFIG_TAMANEST_BOARD_LCD154
/* LCD 1.54: square corners, so the clock and battery sit near the corners (owner 2026-12-05): clock at x 4 (in line
 * with the menu text), battery ending at x 156 of the 160-pixel menu screen */
#define BAT_X 387                                 /* icon at 411 = menu LCD x 137 */
#define CLK_VX 4                                  /* clock: menu LCD x */
#else
#define BAT_X 360                                 /* panel position of the area: bolt, then the icon at 384 = menu LCD x 128 */
#define CLK_VX 13                                 /* clock: menu LCD x (clear of the AMOLED's rounded corners) */
#endif
#define BAT_Y 6                                   /* same place in menu and game (virtual LCD y 2) */
static volatile int s_bat_pct = -2;               /* -2 = not read yet, -1 = no battery */
static volatile bool s_bat_chg, s_bat_redraw;
static bool s_lcd_off_shown;                      /* the game has switched its LCD off; the whole panel is dark */
static uint16_t s_bezel_col;                      /* shell colour around the game, 0 = none */
/* Skins (2026-12-06): a player's own shell picture, SD:/skins/<game>/shell.png (480x480 panel pixels, RGB565). Used
 * while SHELL is AUTO (then called PICTURE); s_bezel_col is its average colour (clock / battery ink are shades of it). */
static uint16_t *s_shell_img;
static uint16_t s_shell_img_avg;
static bool s_shell_pic;                           /* the picture is in use */
/* CUSTOM SHELLS (2026-12-14, owner): shell pictures for any colour game in SD:/skins/TMGC COLOUR SHELLS/, chosen per
 * game in the quick menu (BORDER > CUSTOM SHELLS; NVS settings "sp<fnv of file name>" = the picture's file name). The
 * chosen one wins over the game's own skins/<game>/shell.png; SHELL COLOURS gives it up again. */
#define SHELLS_DIR "/sdcard/skins/TMGC COLOUR SHELLS"
#define MENU_SHELLS_DIR "/sdcard/skins/MENU SHELLS"
static char s_shell_file[64];                      /* this game's chosen picture ("" = none) */
static bool s_shell_custom, s_prep_custom;          /* s_shell_img is that picture / the picture being read is one */
static inline bool clock_shown(void) { return s_game_clock; }
static inline bool battery_shown(void) { return s_shell_pic ? s_bat_sk : s_battery_on; }
/* classics with a screen picture: drawn at the panel's resolution behind the dots (game_present) */
static uint8_t *s_skin_scr_a480;                   /* its transparency (NULL: none): transparent parts show the shell */
static uint16_t *s_skin_scr480, *s_skin_scr128;   /* the picture over the paper colour: 480x480 source, 128x128 (screenshots) */
static uint16_t *s_skin_hl, *s_skin_ghl;           /* the same, ready for the panel: colour tables applied, byte-swapped */
static uint16_t *s_skin_hi, *s_skin_hi_gh;         /* at the game's size on the panel: plain, and darkened (segments that are off) */
static bool s_dev_icons_off;                       /* developer builds: quick menu SKIN ICONS OFF = our built-in icons */
static uint8_t *s_skin_ic64;                       /* the 8 (V3/Uratama: 10) icons as coverage (0..255), 64x64 each (NULL: built-in icons) */
static int s_skin_ic_n;                            /* how many icons s_skin_ic64 holds */
static uint8_t *s_skin_icm;                        /* icon coverage at the game's size on the panel */
static int s_skin_hi_n;
static uint16_t *s_shell_raw; static uint8_t *s_shell_raw_a;   /* shell picture read during the loading screen */
static bool s_shell_nomem;                         /* the last shell picture could not be read: not enough memory */
static inline uint16_t mixa565(uint16_t fg, uint16_t bg, int a)   /* a/255 of fg over bg */
{
    int r = ((fg >> 11) * a + (bg >> 11) * (255 - a)) / 255, g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (255 - a)) / 255;
    int b = ((fg & 31) * a + (bg & 31) * (255 - a)) / 255;
    return (uint16_t)(r << 11 | g << 5 | b);
}
static inline uint16_t shell_at(int x, int y)      /* the shell at panel x, y (native RGB565, before the colour tables) */
{
    if (s_size_q > 12) return 0;
    if (medium_shell_game()) return medium_background(x, y);
    return s_shell_pic && (unsigned)x < SCR_W && (unsigned)y < SCR_H ? s_shell_img[y * SCR_W + x] : s_bezel_col;
}
static inline uint16_t r02_lcd_mask(uint16_t c, unsigned ex, unsigned ey, int mode, int strength);
/* A border pixel (shell, gap, battery, clock, status bars) at panel x, y with the LCD EFFECT on it, in the same
 * 3-pixel cells as the game next to it (owner 2026-12-11: the effect covers the whole screen). Native RGB565 in
 * and out. Only at PERFECT size (the only size with a border); the 1.54 has no pattern on its border. */
static bool s_border_fx = false;                    /* PICTURE > ON THE SHELL (2026-12-21, owner): OFF = the LCD effect's pattern
                                                    * only on the game, not on the shell / clock / battery / status bars.
                                                    * The LCD colours stay. NVS settings/bordfx. */
static uint16_t dc_border_px(uint16_t c, int x, int y);
static uint16_t dc_shell_px(uint16_t c, int x, int y);
static bool dc_gap(int x, int y);
static inline uint16_t lcd_fx_px(uint16_t c, int x, int y)
{
    if (s_dmc_active) return dc_shell_px(c, x, y);
    if (!s_col_lut) return c;
    const uint16_t n = colour_fx_on() ? s_col_lut[c] : c;
#if !CONFIG_TAMANEST_BOARD_LCD154
    if (s_lcd_fx == FX_STRIPES && s_size_q == 12 && !s_cls && s_border_fx) {   /* (classics draw their own dots: no pattern) */
        const int px = ((x - s_ax) % 3 + 3) % 3, py = ((y - s_ax) % 3 + 3) % 3;
        if (s_pixel_filter == 1) return px == 1 ? n : r02_lcd_mask(n, px == 0, 0, 1, s_filter_strength);
        if (s_pixel_filter == 2) return r02_lcd_mask(n, px == 2, py == 2, 2, s_filter_strength);
        if (s_grid_lut && colour_fx_on() && (px == 2 || py == 2)) return s_grid_lut[c];
    }
#endif
    return n;
}
/* (2026-12-21, owner) a status-bar food icon pixel: no pattern lines across the icons (the effect's 3-pixel cells fell
 * unevenly across their 2-pixel pixels), instead the whole icon darkened by the pattern's average over one 3x3 cell, so it
 * sits at the same tone as the grid round it. */
static const uint8_t r02_half_1[64], r02_half_2[64], r02_half_3[64], r02_edge_1[64], r02_edge_2[64], r02_edge_3[64], r02_green_1[64], r02_green_2[64], r02_green_3[64];
/* (2026-12-21, owner: the icons looked darker than the patterned gauge) the average is taken in LIGHT, not in colour
 * numbers: a screen's light grows ~ number^2.2, so a plain average of the numbers came out darker than the eye sees the
 * pattern. s_lin5/6 = light (0..4095) of a 5/6-bit number, s_inv5/6 = the number for light>>2. */
EXT_RAM_BSS_ATTR static uint16_t s_lin5[32], s_lin6[64];
EXT_RAM_BSS_ATTR static uint8_t s_inv5[1024], s_inv6[1024];
static void lin_tables(void)
{
    if (s_lin6[63]) return;
    for (int v = 0; v < 32; v++) s_lin5[v] = (uint16_t)(powf(v / 31.0f, 2.2f) * 4095.0f + 0.5f);
    for (int v = 0; v < 64; v++) s_lin6[v] = (uint16_t)(powf(v / 63.0f, 2.2f) * 4095.0f + 0.5f);
    for (int i = 0; i < 1024; i++) {
        const float l = powf((i * 4 + 2) / 4095.0f, 1.0f / 2.2f);
        s_inv5[i] = (uint8_t)(l * 31.0f + 0.5f); s_inv6[i] = (uint8_t)(l * 63.0f + 0.5f);
    }
}
static inline unsigned mix5(unsigned sum, unsigned n) { unsigned l = sum / n >> 2; return s_inv5[l > 1023 ? 1023 : l]; }
static inline unsigned mix6(unsigned sum, unsigned n) { unsigned l = sum / n >> 2; return s_inv6[l > 1023 ? 1023 : l]; }
static inline uint16_t lcd_fx_icon(uint16_t c)
{
    if (!s_col_lut) return c;
    lin_tables();
    const uint16_t n = colour_fx_on() ? s_col_lut[c] : c;
#if !CONFIG_TAMANEST_BOARD_LCD154
    if (s_lcd_fx == FX_STRIPES && s_size_q == 12 && !s_cls && s_border_fx) {
        unsigned r = n >> 11, g = (n >> 5) & 63u, b = n & 31u;
        const int st = s_filter_strength;
        if (s_pixel_filter == 2) {                     /* MATRIX: 4 plain, 4 edge, 1 corner of 9 */
            const uint8_t *half = st == 3 ? r02_half_3 : st == 2 ? r02_half_2 : r02_half_1;
            const uint8_t *edge = st == 3 ? r02_edge_3 : st == 2 ? r02_edge_2 : r02_edge_1;
            r = mix5(4u * s_lin5[r] + 4u * s_lin5[edge[r]] + s_lin5[half[r]], 9); g = mix6(4u * s_lin6[g] + 4u * s_lin6[edge[g]] + s_lin6[half[g]], 9);
            b = mix5(4u * s_lin5[b] + 4u * s_lin5[edge[b]] + s_lin5[half[b]], 9);
        } else if (s_pixel_filter == 1) {              /* STRIPE: columns warm / plain / cool */
            const uint8_t *half = st == 3 ? r02_half_3 : st == 2 ? r02_half_2 : r02_half_1;
            const uint8_t *green = st == 3 ? r02_green_3 : st == 2 ? r02_green_2 : r02_green_1;
            r = mix5(2u * s_lin5[r] + s_lin5[half[r]], 3); b = mix5(2u * s_lin5[b] + s_lin5[half[b]], 3); g = mix6(s_lin6[g] + 2u * s_lin6[green[g]], 3);
        } else if (s_grid_lut && colour_fx_on()) {     /* GRID: right column + bottom row (5 of 9) in the grid shade */
            const uint16_t q = s_grid_lut[c];
            r = mix5(4u * s_lin5[r] + 5u * s_lin5[q >> 11], 9); g = mix6(4u * s_lin6[g] + 5u * s_lin6[(q >> 5) & 63u], 9); b = mix5(4u * s_lin5[b] + 5u * s_lin5[q & 31u], 9);
        } else return n;
        return (uint16_t)(r << 11 | g << 5 | b);
    }
#endif
    return n;
}
static int64_t s_bat_time;

/* Battery diary (2026-11-21): every 5 minutes a line in /sdcard/batlog.csv - date/time from the board clock,
 * %, mV, charging, menu/game, the share of the 5 minutes the game's screen was off (pet asleep or idle), the
 * emulator's naps - so unplugged runs can be measured (the serial log only works while plugged in). */
static char s_game_file[64];                       /* ROM file of the running game */
/* Power-mode times from the ESP-IDF profiler (CONFIG_PM_PROFILING): cumulative microseconds in SLEEP (light
 * sleep), APB_MIN (idle, 80 MHz), APB_MAX, CPU_MAX (240 MHz), plus light-sleep counts. */
typedef struct { long long t[4]; long cnt, rej; } PmStats;
static const char *s_pm_dump;                      /* text of the last profiler dump (locks + modes) */
static bool pm_stats_read(PmStats *o)
{
    static EXT_RAM_BSS_ATTR char buf[4096];
    memset(o, 0, sizeof *o);
    FILE *m = fmemopen(buf, sizeof buf - 1, "w");
    if (!m) return false;
    esp_pm_dump_locks(m);
    long len = ftell(m);
    fclose(m);
    buf[len > 0 && len < (long)sizeof buf ? len : 0] = 0;
    s_pm_dump = buf;
    static const char *const NM[4] = { "SLEEP", "APB_MIN", "APB_MAX", "CPU_MAX" };
    for (char *l = buf; l && *l; ) {
        char *nl = strchr(l, '\n'); if (nl) *nl = 0;
        char name[16]; unsigned mhz; long long us;
        if (sscanf(l, "%15s %u M %lld", name, &mhz, &us) == 3)   /* "SLEEP     80 M  123" / "CPU_MAX   240M  123" */
            for (int k = 0; k < 4; k++) if (!strcmp(name, NM[k])) o->t[k] = us;
        sscanf(l, "light_sleep_counts:%ld light_sleep_reject_counts:%ld", &o->cnt, &o->rej);
        if (nl) *nl = '\n';                       /* keep the text whole (s_pm_dump is saved/printed later) */
        l = nl ? nl + 1 : NULL;
    }
    return true;
}

static volatile bool s_menu_asleep;               /* menu_sleep is waiting for a key (screen off) */
static volatile bool s_auto_menu_wake_redraw;      /* automatic idle wake must rebuild the active menu list */
static void batlog_tick(int64_t now)
{
    if (s_usb_drive) return;                       /* the computer owns the SD card */
    static int64_t prev, last_write, off_us, tot_us;
    static uint32_t naps0;
    if (prev) {
        int64_t dt = now - prev;
        tot_us += dt;
        if ((s_emu_running && s_lcd_off_shown) || s_menu_asleep) off_us += dt;
    }
    prev = now;
    if (!last_write) { last_write = now; return; }
    if (now - last_write < 300000000) return;
    last_write = now;
    int pct; bool chg;
    if (!battery_read(&pct, &chg)) return;
    rtc_time_t t; bool lost = false;
    if (!rtc_read(&t, &lost)) memset(&t, 0, sizeof t);
    FILE *f = fopen("/sdcard/logs/batlog.csv", "a");
    if (!f) return;
    static PmStats pm0; static bool pm0_ok;
    PmStats pm; bool pm_ok = pm_stats_read(&pm);
    int pp[4] = { -1, -1, -1, -1 }; long sl = -1, rj = -1;
    if (pm_ok && pm0_ok) {
        long long tot = 0, d[4];
        for (int k = 0; k < 4; k++) { d[k] = pm.t[k] - pm0.t[k]; tot += d[k]; }
        for (int k = 0; k < 4 && tot > 0; k++) pp[k] = (int)(d[k] * 100 / tot);
        sl = pm.cnt - pm0.cnt; rj = pm.rej - pm0.rej;
    }
    if (pm_ok) { pm0 = pm; pm0_ok = true; }
    if (pm_ok && s_pm_dump && tot_us && off_us * 100 / tot_us >= 90) {   /* pet asleep: which locks keep the chip awake? */
        FILE *g = fopen("/sdcard/logs/pmlocks.txt", "w");
        if (g) { fprintf(g, "%04d-%02d-%02d %02d:%02d\n%s", t.year, t.month, t.day, t.hour, t.minute, s_pm_dump); fclose(g); }
    }
    if (ftell(f) == 0) fprintf(f, "date,time,percent,mV,charging,where,screen_off_percent,naps,rom,asleep_pct,idle80_pct,apbmax_pct,cpu240_pct,sleeps,sleep_refused\n");
    fprintf(f, "%04d-%02d-%02d,%02d:%02d,%d,%d,%s,%s,%d,%lu,%s,%d,%d,%d,%d,%ld,%ld\n", t.year, t.month, t.day, t.hour, t.minute, pct, battery_mv(),
            chg ? "yes" : "no", s_emu_running ? "game" : "menu", tot_us ? (int)(off_us * 100 / tot_us) : 0,
            (unsigned long)(s_nap_n >= naps0 ? s_nap_n - naps0 : s_nap_n), s_emu_running ? s_game_file : "-",
            pp[0], pp[1], pp[2], pp[3], sl, rj);
    fclose(f);
    naps0 = s_nap_n; off_us = tot_us = 0;
}

/* Read the power chip at most every 10 s. Returns true if the value changed. */
static bool battery_update(void)
{
    int64_t now = esp_timer_get_time();
#if TL_DEVLOG
    batlog_tick(now);
#endif
    {   /* once a minute: a line for measuring battery drain (minutes since boot, %, mV, charging, screen) */
        static int64_t last_log;
        if (now - last_log >= 60000000) {
            last_log = now;
            int p2; bool c2;
            if (battery_read(&p2, &c2))
                ESP_LOGI(TAG, "BATLOG %lld min | %d%% | %d mV | %s | %s | naps %lu (%lu ms)", now / 60000000, p2, battery_mv(),
                         c2 ? "charging" : "on battery", s_emu_running ? (s_lcd_off_shown ? "game, screen off" : "game") : "menu",
                         (unsigned long)s_nap_n, (unsigned long)s_nap_ms);
        }
    }
    if (s_bat_time && now - s_bat_time < 10000000) return false;
    s_bat_time = now;
    int pct; bool chg;
    if (!battery_read(&pct, &chg)) return false;
#if TL_MENUSHOT
    pct = 87; chg = false;                         /* README screenshots: the same values as the older pictures */
#endif
    if (pct == s_bat_pct && chg == s_bat_chg) return false;
    if (s_bat_pct == -2) ESP_LOGI(TAG, "Battery %d%%%s", pct, chg ? " (charging)" : "");
    s_bat_pct = pct; s_bat_chg = chg;
    return true;
}

/* Draw the icon into a grid of colour indices: outline o, bars by level (green/yellow/red or all `mono`). */
/* Draw the icon into a grid of colour indices (1 outline, 2/3/4 green/yellow/red bars, 5/6/7 their light
 * highlight). Rounded body and terminal, bars with a light top row like the shine on a toy's icons.
 * mono != 0: everything in that one colour (launcher LCD). phase >= 0 animates: charging fills the bars up
 * one by one, nearly empty blinks. */
static void bat_icon(uint8_t *px, int stride, int pct, uint8_t o, uint8_t mono, int phase)
{
#define P(x, y) px[(y) * stride + (x)]
    const bool low = pct >= 0 && pct <= 10;
    if (low && !mono) o = 4;                      /* nearly empty: red outline */
    if (low && !s_bat_chg && phase >= 0 && (phase & 1)) return;   /* blink */
    /* body 17x12 with round corners (radius 3), then a flat 2x4 terminal */
    for (int x = 3; x <= 13; x++) { P(x, 0) = o; P(x, 11) = o; }
    P(1, 1) = o; P(2, 1) = o; P(14, 1) = o; P(15, 1) = o;
    P(1, 10) = o; P(2, 10) = o; P(14, 10) = o; P(15, 10) = o;
    P(1, 2) = o; P(15, 2) = o; P(1, 9) = o; P(15, 9) = o;
    for (int y = 3; y <= 8; y++) { P(0, y) = o; P(16, y) = o; }
    for (int y = 4; y <= 7; y++) { P(17, y) = o; P(18, y) = o; }
    /* 0-30 %: one red bar, 31-70 %: two yellow, 71-100 %: three green. Charging (in game): the last bar
     * blinks slowly (1 s on, 1 s off; phase counts half seconds). */
    int level = pct < 0 ? 0 : pct > 70 ? 3 : pct > 30 ? 2 : 1;
    uint8_t bc = mono ? mono : level >= 3 ? 2 : level == 2 ? 3 : 4;   /* green / yellow / red */
    int bars = level;
    if (s_bat_chg && phase >= 0 && level > 0 && pct < 90 && ((phase >> 1) & 1)) bars = level - 1;   /* 90%+: solid (owner) */
    /* three bars 3 wide with 1-pixel gaps (x 3..13), full height (y 2..9); the outer corners of the first
     * and last bar are rounded like the body. Light top row (shine) and darker bottom row (shade). */
    static const int bx[3] = { 3, 7, 11 };
    for (int i = 0; i < bars; i++)
        for (int y = 2; y <= 9; y++)
            for (int x = bx[i]; x < bx[i] + 3; x++) {
                if ((y == 2 || y == 9) && ((i == 0 && x == 3) || (i == 2 && x == 13))) continue;
                P(x, y) = mono ? bc : y == 2 ? (uint8_t)(bc + 3) : y == 9 ? (uint8_t)(bc + 6) : bc;
            }
#undef P
}

static bool s_bat_pct_on = true, s_bat_icon_on = true;
/* BORDER TEXT (2026-12-20, player request): the border clock and battery outline are printed in a darker shade of the
 * shell, hard to read on a dark shell colour or picture. AUTO = light ink when the shell (or the picture's average)
 * is dark; DARK / LIGHT force one. NVS settings/bordink. */
static int s_border_ink;                           /* 0 AUTO, 1 DARK, 2 LIGHT */
static uint16_t border_ink(uint16_t bg)
{
    const int r = (bg >> 11) & 31, g = (bg >> 5) & 63, b = bg & 31;
    const uint16_t dk = (uint16_t)(((r * 9 / 16) << 11) | ((g * 9 / 16) << 5) | (b * 9 / 16));
    const uint16_t lt = (uint16_t)(((r + (31 - r) * 11 / 16) << 11) | ((g + (63 - g) * 11 / 16) << 5) | (b + (31 - b) * 11 / 16));
    if (s_border_ink == 1) return dk;
    if (s_border_ink == 2) return lt;
    /* AUTO: the ink with the higher contrast ratio against the shell ((L1 + 0.05) / (L2 + 0.05), L = linear brightness):
     * the pastel default shells keep the dark ink, mid and dark shells (e.g. SLATE) get the light one */
    #define BI_L(c) ({ const float _y = ((((c) >> 11) & 31) * 255.0f / 31 * 0.299f + (((c) >> 5) & 63) * 255.0f / 63 * 0.587f + \
                                     ((c) & 31) * 255.0f / 31 * 0.114f) / 255.0f; powf(_y, 2.2f); })
    const float lb = BI_L(bg), ld = BI_L(dk), ll = BI_L(lt);
    #undef BI_L
    return (ll + 0.05f) / (lb + 0.05f) >= 0.9f * (lb + 0.05f) / (ld + 0.05f) ? lt : dk;   /* (near-ties: light - the owner found SLATE hard to read) */
}
#define BAT_PW 64                                 /* 256px status width, shared by menu and game */
static void battery_label(char out[16], int pct)
{
    if (pct<0) snprintf(out,16,"--%%");
    else snprintf(out,16,"%d%%",pct);
}
static void battery_content_draw(int x0, int y, int width, int pct, uint8_t ink)
{
    char txt[16]; battery_label(txt, pct);
    if (!s_bat_pct_on) txt[strlen(txt) - 1] = 0;  /* PERCENT controls only the suffix; the charge number stays visible. */
    const int tw = (int)strlen(txt) * 8;
    const int iw = s_bat_icon_on ? 13 : 0;
    const int gap = tw && iw ? 2 : 0;
    int x = x0 + width - tw - gap - iw;
    vlcd_text(x, y, txt, ink); x += tw + gap;
    if (s_bat_icon_on) {
        /* Draw at the final pixel size. Scaling the old 19x12 bitmap dropped
         * parts of the outline and terminal on the 256px status line. */
        const int bars = pct < 0 ? 0 : pct >= 68 ? 3 : pct >= 34 ? 2 : pct > 0 ? 1 : 0;
        for (int yy = 0; yy < 8; ++yy)
            for (int xx = 0; xx < 13; ++xx)
                if (((yy == 0 || yy == 7) && xx >= 1 && xx <= 10) ||
                    ((xx == 0 || xx == 11) && yy >= 1 && yy <= 6) ||
                    (xx == 12 && yy >= 3 && yy <= 4) ||
                    (yy >= 2 && yy <= 5 && ((xx >= 2 && xx <= 3 && bars >= 1) ||
                                           (xx >= 5 && xx <= 6 && bars >= 2) ||
                                           (xx >= 8 && xx <= 9 && bars >= 3))))
                    s_vlcd[(y + yy) * VL + x + xx] = ink;
    }
}
static void battery_draw(void)                    /* in game, from the display task */
{
    if (s_bat_pct == -2 || !battery_shown() ||
        (medium_menu_active() && s_size_q > 12) ||
        (!medium_menu_active() && !s_dmc_active && s_size_q > 12)) return;
    if (s_cls && cls_pad_count()) return;          /* (Yasashii: its top buttons sit in the border) */
    const int VW = BAT_PW;
    const bool medium = medium_menu_active() && s_size_q <= 12;
    const int scale = medium ? MEDIUM_STATUS_SCALE : 3;
    const int X0 = medium ? MEDIUM_BAT_RIGHT - VW * scale : BAT_X - (VW - BAT_VW) * 3;
    const int status_y = medium ? MEDIUM_STATUS_Y + 4 : BAT_Y;
    static EXT_RAM_BSS_ATTR uint8_t px[BAT_VH][BAT_PW];
    memset(px, 0, sizeof px);
    vlcd_rect(0, 10, BAT_PW, 8, 0);
    battery_content_draw(0, 10, BAT_PW, s_bat_pct, 2);
    for (int r = 0; r < 8; ++r) for (int c = 0; c < BAT_PW; ++c)
        if (s_vlcd[(10 + r) * VL + c]) px[(medium ? 0 : 2) + r][c] = 1;
    /* Soft toy-like colours (not pure primaries), then the same COLOUR / LCD LOOK treatment as the game,
     * pixel grid included, so the icon matches the game screen. The background stays the border's black. */
    uint16_t col[11] = { 0x0000, RGB565(232, 226, 210) /* outline */,
                                     RGB565(112, 192, 92) /* green */, RGB565(242, 200, 72) /* yellow */, RGB565(226, 88, 72) /* red */,
                                     RGB565(176, 228, 150) /* light green */, RGB565(252, 232, 150) /* light yellow */, RGB565(244, 158, 140) /* light red */,
                                     RGB565(72, 146, 64) /* dark green */, RGB565(204, 152, 44) /* dark yellow */, RGB565(176, 58, 48) /* dark red */ };
    if (s_bezel_col || medium) {                            /* sits on the border */
        uint16_t b = medium ? medium_background(X0 + VW * scale / 2, status_y + 12) : s_bezel_col;
        col[0] = b;
        col[1] = border_ink(b);                   /* (darker shade, or light on a dark shell: BORDER TEXT) */
    }
    const int W = VW * scale, H = (medium ? 8 : BAT_VH) * scale;
    const int rows = (STRIP_BYTES / 2) / W;        /* (the wide area does not fit one strip: in row pieces) */
    for (int y0 = 0; y0 < H; y0 += rows) {
        const int n = y0 + rows < H ? rows : H - y0;
        uint16_t *o = s_strip;
        for (int y = y0; y < y0 + n; y++)
            for (int x = 0; x < W; x++) {
                uint8_t i = px[y / scale][x / scale];
                uint16_t c = col[i];
                if (!i && (s_shell_pic || medium)) c = medium ? medium_background(X0 + x, status_y + y) : shell_at(X0 + x, status_y + y);
                if (!medium && (i || s_bezel_col)) c = lcd_fx_px(c, X0 + x, status_y + y);   /* (no shell: true black stays black) */
                *o++ = (uint16_t)((c >> 8) | (c << 8));
            }
        esp_lv_adapter_dummy_draw_blit(s_disp, X0, status_y + y0, X0 + W, status_y + y0 + n, s_strip, true);
    }
}

/* Small "AM"/"PM" (5 pixels tall) for the 12 h clock, drawn at the bottom of an 8x8 text cell. */
static int vlcd_ampm(int x,int y,bool pm,uint8_t c)
{
    return 1+vlcd_text_small(x+1,y,pm?"PM":"AM",c,false);
}
static __attribute__((noinline, optimize("Os"))) int vlcd_small_digits(int x,int y,const char *s,uint8_t c,bool measure)
{
    return vlcd_text_small(x,y,s,c,measure);
}
/* Release year of a ROM (by file name, like rom_display_name); "" if unknown. */
static const char *rom_year(const char *file) { return MODEL_INFO[rom_info(file)->m].year; }
static const char *const *s_list_right;           /* ROM list: small text at the right of each row (release year) */
static int s_list_swatch;                          /* (classic PALETTE > CUSTOM) the first N rows get a colour sample */
static bool s_list_swatch_two;                     /*   ... of XCP0 + 0 / + 3 (paper, ink) instead of XCP0 + row */
/* CLOCK 12H / 24H (2026-12-20, owner): TamaNest's own clocks (menus, border clock, editor, time texts); NVS settings/clock24 */
static bool s_clock24;
static void fmt_hm(char *o, size_t n, int hour, int minute)   /* "3:20 PM" or "15:20" */
{
    if (s_clock24) snprintf(o, n, "%02d:%02d", hour, minute);
    else snprintf(o, n, "%d:%02d %s", (hour + 11) % 12 + 1, minute, hour >= 12 ? "PM" : "AM");
}
/* "h:mm" in the 8x8 font, then a small AM/PM 2 pixels after the last digit (24 h: "hh:mm"). Returns the total width. */
static __attribute__((noinline, optimize("Os"))) int vlcd_time12(int x, int y, int hour, int minute, uint8_t c)
{
    char txt[8];
    if (s_clock24) snprintf(txt, sizeof txt, "%02d:%02d", hour, minute);
    else snprintf(txt, sizeof txt, "%d:%02d", (hour + 11) % 12 + 1, minute);
    vlcd_text(x, y, txt, c);
    int w = (int)strlen(txt) * 8;
    return s_clock24 ? w : w + vlcd_ampm(x + w, y, hour >= 12, c);
}

static __attribute__((noinline, optimize("Os"))) void vlcd_clock(void);
/* Top bar of the launcher screens (clock + battery), owner testing 2026-11-22: a band behind it. */
/* (DARK theme: the DARK bar is darker than the background with light text, not a light band) */
static inline uint8_t topbar_ink(void) { if (medium_menu_active()) return 2; return ((s_menu_bar == 2 && !s_theme_dark) || s_menu_bar == 4) ? 0 : 2; }
static __attribute__((noinline, optimize("Os"))) void vlcd_topbar(void)
{
    if (medium_menu_active()) { vlcd_rect(0, 0, VL, 16, 0); return; }
    if (s_menu_bar == 1 || s_menu_bar == 3) vlcd_rect(0, 0, VL, 16, 3);
    else if (s_menu_bar == 2) vlcd_rect(0, 0, VL, 16, s_theme_dark ? XDKBAR : 2);
    else if (s_menu_bar == 4) vlcd_rect(0, 0, VL, 16, 1);
    if (s_menu_bar == 3 || s_menu_bar == 5) vlcd_rect(0, 16, VL, 1, 2);
}
/* Launcher battery: percentage and three text cells, aligned at the right. */
static __attribute__((noinline, optimize("Os"))) void vlcd_battery(void)
{
    const uint8_t ink = topbar_ink();
    battery_update();
    if (s_bat_pct == -2) return;
    const int y=BAT_Y/3;
    battery_content_draw(VL - BAT_PW - 4, y + 2, BAT_PW, s_bat_pct, ink);
}

static SemaphoreHandle_t s_present_req;
static volatile bool s_present_on, s_presenting;
static volatile bool s_live_hold;                  /* shell picker open: a game that switches its screen off keeps its last picture */
extern esp_lcd_panel_io_handle_t bsp_display_get_io(void);
/* (2026-11-18: reading the panel - ID 0x04, scanline 0x45 - returns only zeros on this board, so there is
 * no software way to sync to the panel refresh; LCD_TE goes only to test pad TP3.) */
/* In-game clock: the menu clock's look and place (virtual LCD 13,4 = panel 39,12), drawn on the shell in
 * the battery outline's darker shade, with the LCD grid. Region panel x 36..204, y 12..36. */
#define GCLK_X ((medium_menu_active() && s_size_q <= 12) ? MEDIUM_CLOCK_X : CLK_VX * 3 - 3)
#define GCLK_Y ((medium_menu_active() && s_size_q <= 12) ? MEDIUM_STATUS_Y + 4 : 12)
#define GCLK_VW 56
#define GCLK_VH 8
static void game_clock_draw(void)
{
    if ((medium_menu_active() && s_size_q > 12) ||
        (!medium_menu_active() && !s_dmc_active && s_size_q > 12)) return;
    if (s_cls && cls_pad_count()) return;          /* (Yasashii: its top buttons sit in the border) */
    int m = clock_shown() ? clock_minute() : -1;
    vlcd_rect(0, 0, GCLK_VW, GCLK_VH, 0);         /* s_vlcd is free while a game runs: use its corner */
    if (s_shot_show) {                             /* screenshot countdown / result instead of the time */
        char t[8];
        if (s_shot_show > 0) snprintf(t, sizeof t, IC_CAMERA " %d", s_shot_show);
        else snprintf(t, sizeof t, IC_CAMERA " %s", s_shot_show == -1 ? "OK" : "--");
        vlcd_text(1, 0, t, 2);
    } else if (m >= 0) vlcd_time12(1, 0, m / 60, m % 60, 2);
    const bool medium = medium_menu_active() && s_size_q <= 12;
    const int scale = medium ? MEDIUM_STATUS_SCALE : 3;
    uint16_t bg = medium ? medium_background(GCLK_X + GCLK_VW * scale / 2, MEDIUM_STATUS_Y + 12) : s_bezel_col, ink;
    if (!bg) ink = RGB565(232, 226, 210);         /* no shell: off-white on black, like the battery */
    else ink = border_ink(bg);                    /* (BORDER TEXT) */
    uint16_t *o = s_strip;
    for (int y = 0; y < GCLK_VH * scale; y++)
        for (int x = 0; x < GCLK_VW * scale; x++) {
            uint16_t c = bg;                       /* (no shell: true black like the rest of the border - the LCD colours lift black) */
            if (s_shell_pic || medium) c = medium ? medium_background(GCLK_X + x, GCLK_Y + y) : shell_at(GCLK_X + x, GCLK_Y + y);
            const bool on = s_vlcd[(y / scale) * VL + x / scale];
            if (on) c = ink;
            if (!medium && (on || bg)) c = lcd_fx_px(c, GCLK_X + x, GCLK_Y + y);
            *o++ = (uint16_t)((c >> 8) | (c << 8));
        }
    esp_lv_adapter_dummy_draw_blit(s_disp, GCLK_X, GCLK_Y, GCLK_X + GCLK_VW * scale, GCLK_Y + GCLK_VH * scale, s_strip, true);
}

/* Status bars (Plus Color, 2026-11-19). Left border: rice bowls cut from the game's status screen (2x), one
 * per hunger point (DSTRAM 0x84125) incl. overfed ones, at least 4 slots (empty ones faded). Right border:
 * the game's happiness gauge (navy box, white inside, pink fill; DSTRAM 0x8412c, 0..10) standing upright. */
#define BARS_Y (medium_shell_game() ? s_ax + (s_area - BARS_H) / 2 : GAME_Y)
#define BARS_H (GRAM_H * GAME_SCALE)
#define BOWLS_X (medium_shell_game() && !s_medium_tight ? s_ax - BOWLS_W - 4 : 3)                               /* (2026-12-21: x 3..44, wide enough for 3x food: 14 game pixels = 42) */
#define BOWLS_W 42
#define BOWLS_OFF ((BOWLS_W - 32) / 2)          /* where a 2x (32-pixel) icon starts in the column */
#define GAUGE_X (medium_shell_game() && !s_medium_tight ? s_ax + s_area + 4 : 444)
#define GAUGE_W 24
#define BARS_BOTTOM ((BARS_H + 140) / 2)       /* bottom line shared by bowl 1 and the gauge (4 bowls centred) */
static uint16_t *s_bars_buf;                       /* PSRAM: one column, native RGB565 (bars_blit adds the LCD EFFECT) */
static uint8_t *s_bars_tag;                        /* (2026-12-21) per pixel: 0 border, 1..4 = food icon pixel (1 + dx + 2*dy) */
static inline uint16_t bars_px(uint16_t c, bool fx) { (void)fx; return c; }   /* (native: bars_blit adds the LCD EFFECT) */
static uint16_t blend565(uint16_t a, uint16_t b, int pa)   /* pa% of a, rest b */
{
    int r = (((a >> 11) & 31) * pa + ((b >> 11) & 31) * (100 - pa)) / 100;
    int g = (((a >> 5) & 63) * pa + ((b >> 5) & 63) * (100 - pa)) / 100;
    int bl = ((a & 31) * pa + (b & 31) * (100 - pa)) / 100;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}
static void bars_blit(int X, int W)
{
    const bool medium = medium_shell_game();
    int rows = ((STRIP_BYTES / 2) / W) & ~1;
    for (int y = 0; y < BARS_H; y += rows) {
        int n = y + rows < BARS_H ? rows : BARS_H - y;
        for (int i = 0; i < n * W; i++) {          /* LCD EFFECT at each pixel's panel position (no shell: black stays black) */
            uint16_t c = s_bars_buf[y * W + i];
            const uint8_t tg = (W == BOWLS_W && s_bars_tag) ? s_bars_tag[y * W + i] : 0;
            if (tg) c = lcd_fx_icon(c);
            else if (!medium && c != s_border_ui_col && (c || s_bezel_col))
                c = lcd_fx_px(c, X + i % W, BARS_Y + y + i / W);
            s_strip[i] = (uint16_t)((c >> 8) | (c << 8));
        }
        esp_lv_adapter_dummy_draw_blit(s_disp, X, BARS_Y + y, X + W, BARS_Y + y + n, s_strip, true);
    }
}
/* Pet data per firmware, from Paramix-Studio's TamaEmu (emu/src/emu/main.c, table CARE, GPL-3.0; "found in the simulation
 * and checked on the game's status pages"). Found by the reset vector (word at the start of the code). Addresses with
 * 0x8000 set are DSTRAM 0x84xxx, others A0RAM. pts = Gotchi Points (32-bit, up to 99999); the happiness maximum grows
 * with the medals: mul * (number of bits of med & mask) + add (Plus Color HAPPY! 10 per Happy Symbol, P's ring,
 * iD L friend level); 4U+ (mask 0): 100 once the stage byte med is above 2, else 30. hunmax = full hunger. */
typedef struct { uint32_t rv; uint16_t hun, hap, pts, med; uint8_t hunmax, mul, add, mask, sk; } CareInfo;   /* sk: sick flag offset from hun (0 = none) */
static const CareInfo CARE[] = {
    { 0x00C2F0ECu, 0x8125, 0x812C, 0x8138, 0x815E, 4, 10, 10, 0x7F, 0x0C },   /* Plus Color v040 */
    { 0x024CA8FEu, 0x8221, 0x8228, 0x8234, 0x826C, 4, 20, 19, 0x0F, 0x0C },   /* iD L v050 JP (2011-01-14: block 4 bytes lower; Paramix's sick-flag table) */
    { 0x024CA942u, 0x8225, 0x822C, 0x8238, 0x8270, 4, 20, 19, 0x0F, 0x0C },   /* iD L v050 (2011-02-24) */
    { 0x024CAA72u, 0x8225, 0x822C, 0x8238, 0x8270, 4, 20, 19, 0x0F, 0x0C },   /* iD L v053 (English) */
    { 0x024BD18Au, 0x8201, 0x8208, 0x8214, 0x8250, 4, 20, 19, 0x0F, 0x0C },   /* iD L v054 (15th Anniversary) */
    { 0x024C14F6u, 0x8201, 0x8208, 0x8214, 0x8250, 4, 20, 19, 0x0F, 0x0C },   /* iD L v055 (Princess Spacy) */
    { 0x024FDFE6u, 0x12AC, 0x12B4, 0x12C0, 0x12FA, 4, 4, 4, 0x0F, 0 },     /* P's */
    { 0x024F6256u, 0x11A1, 0x11A8, 0x11B4, 0x11E2, 6, 0, 0, 0, 0 },        /* 4U+ */
    { 0x024C680Au, 0x12A9, 0x12B0, 0x12BC, 0x12EA, 6, 0, 0, 0, 0 },        /* 4U v001 */
    /* Found from the owner's snapshots (2026-12-05), not from Paramix. Hexagontchi = Plus Color's block 4 bytes later
     * (hunger 1/2/0 on its status screen; its WORK! box fills 1 px per point, 10 px); kept at a fixed maximum of 10
     * (whether it grows like Plus Color's HAPPY! meter is not known). iD and iD Lovely Melody = iD L's layout 0x80
     * lower (hunger, friend level in the same 17 px box, Gotchi Points 20 / 320 as shown); maximum 19 like iD L.
     * Sickness flags not known for these (EZCARE leaves sickness alone). med is unused when mul is 0. */
    { 0x00C4215Eu, 0x8129, 0x8130, 0x813C, 0x8129, 4, 0, 10, 0xFF, 0x0C },   /* Hexagontchi */
    { 0x00C907FAu, 0x81A5, 0x81AC, 0x81B8, 0x81A5, 4, 0, 19, 0xFF, 0 },      /* iD */
    { 0x00C939EAu, 0x81A5, 0x81AC, 0x81B8, 0x81A5, 4, 0, 19, 0xFF, 0 },      /* iD Lovely Melody */
};
static const CareInfo *care_find(Emu *e)
{
    if (!e) return NULL;
    uint32_t v = mem_read32(e, e->dev.ttbr_reset);
    for (size_t i = 0; i < sizeof CARE / sizeof CARE[0]; i++) if (CARE[i].rv == v) return &CARE[i];
    return NULL;
}
static uint8_t *care_p(Emu *e, uint16_t a) { return (a & 0x8000) ? e->dstram + (a & 0x7FFF) : e->a0ram + a; }
static int care_happy_max(Emu *e, const CareInfo *c)
{
    uint8_t m = *care_p(e, c->med);
    if (!c->mask) return m > 2 ? 100 : 30;
    return c->mul * __builtin_popcount(m & c->mask) + c->add;
}
/* The pet's stats for the status bars and EZTOOLS (2026-12-05): colour games from the CARE table, Meets / On from
 * the game's Param block (t18_game.c; Paramix Studio's T18Emu: hunger +0x05 full at 6, mood +0x11 up to 30, 100 as an
 * adult (stage +0x52 >= 4), Tamapoints +0x20 16 bit). Meets / On before hatching or after the pet left: not known. */
typedef struct { int hun, hunmax, hap, hapmax; uint32_t pts, ptsmax; } PetNow;
#include "mix_pet.h"
/* M!X away from home (2026-12-22, owner: the bars went away in the food menu). The room flag (mix_room) is off in every
 * menu too, so - as with Meets/On - the bars hide only inside the outing and connection calls of the icon menu: their
 * return address sits at A0RAM 0x4edc. Found with the Mac harness (tools/mixcheck EXPLORE) in five editions: icon menu
 * M, food M+0x11c, connection M+0x1ae, own town M+0x226, friends' town M+0x256. Gift is laid out differently (its own
 * events, code elsewhere): there the room flag alone, as before. */
static bool mix_away(Emu *e, const MixPet *m)
{
    /* the icon menu's return address (its stack slot) is the connection (+0x1ae), own town (+0x226) or friends' town
     * (+0x256) call while the pet is out. Gift (2026-12-22, found on the Mac): the same menu code, one slot lower. */
    static const struct { uint32_t reset, menu, slot; } MENU[] = {
        { 0x02119334, 0x0212a9ac, 0x4edc },   /* 20th */
        { 0x0211c794, 0x0212e016, 0x4edc },   /* Dream */
        { 0x0211dc7c, 0x0212f4fe, 0x4edc },   /* Dream Purple */
        { 0x02112d94, 0x0212438e, 0x4edc },   /* Melody */
        { 0x0211d2d8, 0x0212ea9c, 0x4edc },   /* Sanrio */
        { 0x02112d78, 0x02124372, 0x4edc },   /* Spacy */
        { 0x02131190, 0x0214290c, 0x4ed8 },   /* Gift */
    };
    for (size_t i = 0; i < sizeof MENU / sizeof MENU[0]; i++) if (MENU[i].reset == m->reset) {
        const uint32_t w = mem_read32(e, MENU[i].slot), b = MENU[i].menu;
        return w == b + 0x1ae || w == b + 0x226 || w == b + 0x256;
    }
    return !mix_room(e, m);
}
static bool pet_now(PetNow *o)
{
    if (mix_pet) {
        if (!mix_pet_valid(s_emu,mix_pet)) return false;
        o->hun=mix_read_param(s_emu,mix_pet,5,1); o->hunmax=6;
        o->hap=mix_read_param(s_emu,mix_pet,0x11,1);
        o->hapmax=mix_read_param(s_emu,mix_pet,0x52,1)>=4?100:30;
        o->pts=(uint32_t)mix_read_param(s_emu,mix_pet,0x20,2); o->ptsmax=65535;
        return true;
    }
    if (s_t18) {
        int st = t18g_param_rd(0x52, 1), fl = t18g_param_rd(0x16, 1);
        if (st < 1 || fl < 0 || (fl & 0x10)) return false;
        o->hun = t18g_param_rd(0x05, 1); o->hunmax = 6;
        o->hap = t18g_param_rd(0x11, 1); o->hapmax = st >= 4 ? 100 : 30;
        o->pts = (uint32_t)t18g_param_rd(0x20, 2); o->ptsmax = 65535;
        return true;
    }
    const CareInfo *c = care_find(s_emu);
    if (!c) return false;
    const uint8_t *pp = care_p(s_emu, c->pts);
    o->hun = *care_p(s_emu, c->hun); o->hunmax = c->hunmax;
    o->hap = *care_p(s_emu, c->hap); o->hapmax = care_happy_max(s_emu, c);
    o->pts = pp[0] | pp[1] << 8 | pp[2] << 16 | (uint32_t)pp[3] << 24; o->ptsmax = 99999;
    return true;
}
static bool pet_known(void) { PetNow p; return (s_t18 || s_emu) && pet_now(&p); }
static volatile int s_bar_hmax = -1;
static volatile bool s_care_redraw;                /* EZCARE cured the pet: a short C after the quick menu makes the game redraw */               /* the game's current happiness maximum (-1 = not known) */

/* Status-bar food icons from the player's own ROM (2026-12-21): found at colour game start (food_rom.c); FOOD ICONS in
 * quick menu > SHELL > FOOD ICONS picks GAME (default) or OWN (TamaNest's own drawings, food_icons.h). */
EXT_RAM_BSS_ATTR static FoodRom s_food;
static bool s_food_game = true;

static void bars_draw(void)                        /* display task */
{
    if (!s_bars_on || !s_bar_game || s_size_q > 12) return;
    const bool ps = s_bar_game == 2, idl = s_bar_game == 3, u4 = s_bar_game == 4, on = s_bar_game == 5;
    const uint16_t (*icons)[16][16] = (ps || u4 || on) ? FOOD_BALL : FOOD_BOWL;   /* Meets / On: rice balls too */   /* rice balls: P's, 4U; rice bowls: Plus Color, iD L */
    const int hmax = s_bar_hmax > 0 ? s_bar_hmax : ps ? 4 : idl ? 19 : (u4 || on) ? 30 : 10;           /* happiness: P's 0..4 (quarters), iD L friend level 0..19 (the game's own
                                                        * maximum: 19 after candies and toys; its box looks full there), Plus Color 0..10 */
    const FoodRom *fr = (s_food_game && s_food.n) ? &s_food : NULL;   /* the game's own icons */
    const bool here = s_bars_shown_loc != 1;   /* hidden while away (switched with the screen change, see display_task) */
    if (!s_bars_buf) s_bars_buf = heap_caps_malloc(BOWLS_W * BARS_H * 2, MALLOC_CAP_SPIRAM);
    if (!s_bars_buf) return;
    if (!s_bars_tag) s_bars_tag = heap_caps_malloc(BOWLS_W * BARS_H, MALLOC_CAP_SPIRAM);
    if (s_bars_tag) memset(s_bars_tag, 0, BOWLS_W * BARS_H);
    const bool fx = colour_fx_on() && s_col_lut;
    const uint16_t bg = s_border_ui_col, bgp = bars_px(bg, fx);
    int hunger = s_bar_hunger, happy = s_bar_happy;
    /* left: bowls */
    for (int i = 0; i < BOWLS_W * BARS_H; i++) s_bars_buf[i] = (s_shell_pic || medium_shell_game()) ? bars_px(shell_at(BOWLS_X + i % BOWLS_W, BARS_Y + i / BOWLS_W), fx) : bgp;
    if (here && hunger >= 0 && hunger <= 20) {
        /* 4 slots, then overfed bowls (up to 2: the 2 hidden hearts) after a gap with a small "+" mark.
         * Kept neutral: overfeeding is not a bonus (fan wikis: it can count as overfeeding / affect evolution). */
        const int norm = (u4 || on) ? 6 : 4;           /* 4U+, Meets / On: six food slots, no overfed ones shown */
        int slots = hunger < norm ? norm : hunger > 6 ? 6 : hunger;
        int total = slots * 36 - 4 + (slots > norm ? 10 : 0), y0 = (BARS_H - total) / 2;   /* centred (owner prefers this to a fixed bottom line) */
        uint16_t ink = bg ? (uint16_t)(((((bg >> 11) & 31) * 9 / 16) << 11) | ((((bg >> 5) & 63) * 9 / 16) << 5) | ((bg & 31) * 9 / 16))
                          : RGB565(232, 226, 210);
        /* one slot's picture, 16x16 RGB565 (0 = nothing): the game's food / empty circle, or ours */
        EXT_RAM_BSS_ATTR static uint16_t comp[16][16];   /* (display task: small stack) */
        #define FOOD_COMP(full_, k_) do { \
            for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) { \
                uint16_t c; \
                if (fr && ((full_) || fr->empty_ok)) { \
                    c = (full_) ? fr->ic[(k_) % fr->n][y][x] : 0; \
                    if (!c && (!(full_) || fr->under) && fr->empty_ok) c = fr->empty[y][x];   /* the game's empty circle (P's, 4U: under the food) */ \
                } \
                else if (full_) c = icons[(k_) & 3][y][x]; \
                else {                                 /* empty slot: a small plate in shades of the shell */ \
                    uint8_t m = FOOD_PLATE[y][x]; \
                    c = !m ? 0 : !bg ? (m == 1 ? RGB565(110, 110, 110) : RGB565(60, 60, 60)) \
                      : (uint16_t)(((((bg >> 11) & 31) * (m == 1 ? 10 : 14) / 16) << 11) | ((((bg >> 5) & 63) * (m == 1 ? 10 : 14) / 16) << 5) | ((bg & 31) * (m == 1 ? 10 : 14) / 16)); \
                    if (!c && m) c = 1; \
                } \
                comp[y][x] = c; \
            } } while (0)
        /* (2026-12-21, owner: the icons were not sharp next to the game's own status screen) when every picture this bar can
         * show is at most 14x11 game pixels (Meets/On/Some and 4U rice balls, their empty slots, our plate), it is drawn at 3x
         * on the game's own 3-pixel grid with the same LCD EFFECT as the game picture: it looks like the status screen. Wider
         * food (Plus Color, iD, iD L, P's: 16 pixels = 48, more than the border) stays 2x, darkened to the effect's tone. */
        bool big = true;
        for (int st = 0; st < 2 && big; st++) {
            const int nk = st ? 1 : fr ? fr->n : 4;
            for (int kk = 0; kk < nk && big; kk++) {
                FOOD_COMP(!st, kk);
                int x0 = 16, x1 = -1, y0b = 16, y1 = -1;
                for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) if (comp[y][x]) {
                    x0 = x < x0 ? x : x0; x1 = x > x1 ? x : x1; y0b = y < y0b ? y : y0b; y1 = y > y1 ? y : y1; }
                if (x1 >= 0 && ((x1 - x0 + 1) * 3 > BOWLS_W || (y1 - y0b + 1) * 3 > 34)) big = false;
            }
        }
        for (int k = 0; k < slots; k++) {
            bool full = k < hunger, over = k >= norm;
            int by = y0 + total - 32 - k * 36 - (over ? 10 : 0);   /* bottom-up: bowl 1 lowest, overfed ones on top */
            FOOD_COMP(full, k);
            if (big) {
                int x0 = 16, x1 = -1, ya = 16, yb = -1;
                for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) if (comp[y][x]) {
                    x0 = x < x0 ? x : x0; x1 = x > x1 ? x : x1; ya = y < ya ? y : ya; yb = y > yb ? y : yb; }
                if (x1 < 0) continue;
                const int w = (x1 - x0 + 1) * 3, h = (yb - ya + 1) * 3;
                /* centred in the column and the slot, then onto the game's grid (cells start at s_ax on both axes) */
                int ax = BOWLS_X + (BOWLS_W - w) / 2, ay = BARS_Y + by + (32 - h) / 2;
                ax -= ((ax - s_ax) % 3 + 3) % 3; ay += (3 - ((ay - s_ax) % 3 + 3) % 3) % 3;
                for (int y = ya; y <= yb; y++) for (int x = x0; x <= x1; x++) {
                    const uint16_t c = comp[y][x];
                    if (!c) continue;
                    const uint16_t p = bars_px(c, fx);
                    const int px = ax - BOWLS_X + (x - x0) * 3, py = ay - BARS_Y + (y - ya) * 3;
                    for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) {
                        const int X = px + i, Y = py + j;
                        if (X >= 0 && X < BOWLS_W && Y >= 0 && Y < BARS_H) s_bars_buf[Y * BOWLS_W + X] = p;   /* (no tag: the LCD EFFECT as the game) */
                    }
                }
                continue;
            }
            for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
                const uint16_t c = comp[y][x];
                if (!c) continue;
                uint16_t p = bars_px(c, fx);
                int py = by + y * 2, px = BOWLS_OFF + x * 2;
                s_bars_buf[py * BOWLS_W + px] = p; s_bars_buf[py * BOWLS_W + px + 1] = p;
                s_bars_buf[(py + 1) * BOWLS_W + px] = p; s_bars_buf[(py + 1) * BOWLS_W + px + 1] = p;
                if (s_bars_tag) { uint8_t *t = s_bars_tag + py * BOWLS_W + px; t[0] = 1; t[1] = 2; t[BOWLS_W] = 3; t[BOWLS_W + 1] = 4; }
            }
            if (k == 4 && norm == 4) {                 /* "+" between the normal and the overfed bowls */
                static const char *const SP[3] = { ".#.", "###", ".#." };
                uint16_t p = bars_px(ink, fx);
                for (int y = 0; y < 3; y++) for (int x = 0; x < 3; x++) if (SP[y][x] == '#') {
                    int py = by + 34 + y * 2, px = BOWLS_OFF + 13 + x * 2;
                    if (py >= 0 && px + 1 < BOWLS_W) { s_bars_buf[py * BOWLS_W + px] = p; s_bars_buf[py * BOWLS_W + px + 1] = p;
                                                       s_bars_buf[(py + 1) * BOWLS_W + px] = p; s_bars_buf[(py + 1) * BOWLS_W + px + 1] = p; }
                }
            }
        }
        #undef FOOD_COMP
    }
    bars_blit(BOWLS_X, BOWLS_W);
    /* right: happiness gauge 17 px wide (4 px navy edge, rounded corners, white inside, pink fill in 2 px steps)
     * with a heart (11 x 10 blocks of 2 px; middle column 3 px so the tip centres on the gauge). IN: heart + 4 px
     * gap + gauge = the 4-bowl height (140 px). OUT: gauge 140 px, heart above it. Gauge x 448..464, centre 456. */
    for (int i = 0; i < GAUGE_W * BARS_H; i++) s_bars_buf[i] = (s_shell_pic || medium_shell_game()) ? bars_px(shell_at(GAUGE_X + i % GAUGE_W, BARS_Y + i / GAUGE_W), fx) : bgp;
    if (happy > hmax) {                                /* never seen: show full, and say so in the log */
        static int logged;
        if (!logged) { logged = 1; ESP_LOGW(TAG, "happiness above %d: %d", hmax, happy); }
        happy = hmax;
    }
    if (here && happy >= 0) {
        const uint16_t navy = u4 ? RGB565(180, 0, 106) : RGB565(0, 0, 98), white = RGB565(255, 255, 255);   /* 4U+: its fan's magenta frame */
        /* Plus Color: pink like its happiness block; P's: its gauge's blue (dark at the bottom, cyan at the top) */
        /* iD L: the yellow of its FRIEND LEVEL box */
        /* 4U+: its status screen's blue fan behind a pink heart */
        const uint16_t pink = ps ? RGB565(70, 200, 255) : idl ? RGB565(232, 255, 0) : u4 ? RGB565(255, 72, 180) : RGB565(255, 68, 255),
                       lpink = ps ? RGB565(190, 240, 255) : idl ? RGB565(250, 255, 170) : u4 ? RGB565(255, 125, 205) : RGB565(255, 170, 255);
        const int gx = 4, gw = 17;
        int ht = s_heart_out ? BARS_BOTTOM - 164 : BARS_BOTTOM - 140;   /* heart top */
        int gt = s_heart_out ? BARS_BOTTOM - 140 : BARS_BOTTOM - 116;   /* gauge top */
        int gh = BARS_BOTTOM - gt;
        int fill = (happy * (gh - 8) / hmax + 1) & ~1;
        for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++) {
            if ((y < 2 || y >= gh - 2) && (x < 2 || x >= gw - 2)) continue;
            uint16_t c = navy;
            if (x >= 4 && x < gw - 4 && y >= 4 && y < gh - 4) {
                int up = gh - 5 - y;                   /* 0 at the bottom of the inside */
                if (up >= fill) c = white;
                else if (u4) {                         /* 4U / 4U+: the game's happiness wheel */
                    /* From the owner's 4U snapshots (2026-12-05: a full wheel at 100 of 100): 39 shades round the wheel,
                     * filled clockwise from 12 o'clock - blue, cyan, green, yellow, orange, red, magenta, purple - and
                     * coloured by the value itself (out of 100): a pet with a maximum of 30 only reaches green (the
                     * earlier 29-of-30 snapshot showed exactly the first 13). Here: blue at the bottom, upwards.
                     * 4U+: assumed the same (owner). Values are the game's RGB565. */
                    static const uint16_t FAN[39] = {
                        0x081f, 0x00bf, 0x021f, 0x035f, 0x04bf, 0x061f, 0x075f, 0x07fd, 0x07f7, 0x07f2, 0x07ed, 0x07e7, 0x07e2,
                        0x17e0, 0x57e0, 0x77e0, 0x97e0, 0xb7e0, 0xd7e0, 0xf7e0, 0xff40, 0xfde0, 0xfc80, 0xfb40, 0xf9e0, 0xf8a0,
                        0xf802, 0xf807, 0xf80d, 0xf812, 0xf817, 0xf81d, 0xe81f, 0xc81f, 0xa81f, 0x881f, 0x681f, 0x481f, 0x281f };
                    int i = up * hmax / (gh - 8) * 39 / 100;
                    c = FAN[i < 0 ? 0 : i > 38 ? 38 : i];
                }
                else if (on) {                         /* Meets / On: its HAPPY bar's colours */
                    /* Status screens (owner's snapshots): 6 px blocks, 18 in the box. A child at 30 of 30 shows the first
                     * 8 blocks, an adult at 100 of 100 (Some, 2026-12-06; the same in Meets / On) all 18, in these colours
                     * (game RGB565): orange, yellow, green, cyan, blue, purple, magenta, pink, red. Here the full gauge
                     * height shows as many blocks as the game shows at the pet's maximum. */
                    static const uint16_t ONC[18] = {
                        0xfb40, 0xfde0, 0xf7e0, 0xb7e0, 0x57e0, 0x17e0, 0x07f2, 0x07fd, 0x075f,
                        0x04bf, 0x021f, 0x081f, 0x681f, 0xa81f, 0xc81f, 0xe81f, 0xf80d, 0xf8a0 };
                    const int nb = hmax >= 100 ? 18 : 8;
                    int i = up * nb / (gh - 8);
                    c = ONC[i < 0 ? 0 : i > 17 ? 17 : i];
                }
                else if (!ps && !idl) {         /* Plus Color: one colour per 10 points, the game's own rainbow */
                    /* (ROM 0x21cfe4: fa3f fb75 fc60 fe4a 07ef 05df 041f 001f, BGR panel -> these RGB colours) */
                    static const uint16_t SEG[8] = { RGB565(255, 68, 255), RGB565(172, 109, 255), RGB565(0, 141, 255), RGB565(82, 202, 255),
                                                     RGB565(123, 255, 0), RGB565(255, 186, 0), RGB565(255, 129, 0), RGB565(255, 0, 0) };
                    int seg = up * hmax / (gh - 8) / 10;
                    c = SEG[seg < 0 ? 0 : seg > 7 ? 7 : seg];
                }
                else if (!ps) c = pink;
                else {                                 /* P's: gradient dark blue -> cyan over the full height */
                    int t = up * 256 / (gh - 8);
                    c = RGB565(0, 40 + t * 190 / 256, 200 + t * 55 / 256);
                }
            }
            s_bars_buf[(gt + y) * GAUGE_W + gx + x] = bars_px(c, fx);
        }
        static const char *const HEART[10] = {
            "..NNN.NNN..", ".NPPPNPPPN.", "NPLLPPPPPPN", "NPLPPPPPPPN", "NPPPPPPPPPN",
            ".NPPPPPPPN.", "..NPPPPPN..", "...NPPPN...", "....NPN....", ".....N....." };
        for (int r = 0; r < 10; r++) {
            int px = 1;              /* 23 px wide: 445..467 */
            for (int col = 0; col < 11; col++) {
                int w = col == 5 ? 3 : 2;
                char ch = HEART[r][col];
                if (ch != '.') {
                    uint16_t p = bars_px(ch == 'N' ? navy : ch == 'L' ? lpink : pink, fx);
                    for (int dy = 0; dy < 2; dy++) for (int dx = 0; dx < w; dx++) {
                        int yy = ht + r * 2 + dy, xx = px + dx;
                        if (yy >= 0 && yy < BARS_H && xx >= 0 && xx < GAUGE_W) s_bars_buf[yy * GAUGE_W + xx] = p;
                    }
                }
                px += w;
            }
        }
    }
    bars_blit(GAUGE_X, GAUGE_W);
}

static void game_present(void);
static void skin_hi_build(void);
static volatile uint32_t s_t18_wake_pic0;  /* counter BEFORE the first lit slice */
static volatile uint32_t s_t18_pic_n;   /* Meets/On: pictures handed to the display */
/* screen update timing (tearing investigation): updates, total/max send time, panel rows sent */
static volatile uint32_t s_pr_n, s_pr_us, s_pr_max, s_pr_rows;
#if TL_DEVLOG
/* (developer builds, 2026-12-13) classic picture rhythm: pictures passed on, the gaps between them (wall clock),
 * how many reached the screen and the send times - printed with the 3 s "classic" line */
static volatile uint32_t s_cpd_n, s_cpd_gmin = ~0u, s_cpd_gmax, s_cpd_sent, s_cpd_smax, s_cpd_sus, s_cpd_xfer, s_cpd_px;
static int64_t s_cpd_t;
#endif
static uint32_t s_sm_n, s_sm_us, s_sm_blit_us, s_sm_strips, s_sm_px, s_sm_max;
static WgDisplay wg_disp;
#if !CONFIG_TAMANEST_BOARD_LCD154
static uint16_t *s_strip2;                         /* second strip, only while a game is shown */
/* R22. Precompute the scaled image before the first panel write.
 * A game row produces at most two distinct panel rows (normal and
 * shaded). Repeated lines reuse the same entry, even at 3.75x. This
 * storage never goes to SPI, and belongs solely to the display task. */
typedef struct {
    uint8_t row[SCR_H];
    uint16_t pixels[2*GRAM_H][SCR_W];
} WgLines;
_Static_assert(2*GRAM_H<=256,"WG row index");
static WgLines *wg_lines;
static bool wg_try_lines;
static bool wg_prepare_lines(void)
{
    if (wg_lines) return true;
    if (!wg_try_lines) return false;
    wg_try_lines=false;
    const size_t reserve=s_game_restored ? 1152u*1024u : 44u*65536u+1200u*1024u;
    if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM)>=sizeof(WgLines)+reserve)
        wg_lines=heap_caps_malloc(sizeof(WgLines),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    ESP_LOGI(TAG,"WG22 | prepared lines %u | internal DMA",(unsigned)(wg_lines!=NULL));
    return wg_lines!=NULL;
}
static inline void wg_line(int y,int sy,bool shade,const uint16_t *src,int width)
{
    const uint8_t index=(uint8_t)(sy*2+(int)shade);
    /* The first line of a rectangle need not be the top of a game pixel. */
    if (!y || wg_lines->row[y-1]!=index)
        memcpy(wg_lines->pixels[index],src,(size_t)width*2);
    wg_lines->row[y]=index;
}
static void wg_retry_frame(void)
{
    /* s_shown was changed before transport. Invalidate it even if the
     * emulator produces no further changes while the page is static. */
    s_show_all=true;
    s_ready_new=true;
    if (wg_failed(&wg_disp) && s_present_on && !s_vlcd_direct)
        xSemaphoreGive(s_present_req);
}
/* Copy already composed lines into the two internal DMA buffers.
 * No panel command is issued until the complete rectangle is available. */
static esp_err_t panel_cmd(uint8_t c);
static bool wg_send_lines(int x0,int y0,int x1,int y1,int rows,bool dual)
{
    const int w=x1-x0;
    int flip=0;
    for (int y=y0;y<y1;y+=rows) {
        const int end=y+rows<y1 ? y+rows : y1;
        uint16_t *dma=flip?s_strip2:s_strip;
        uint16_t *dst=dma;
        for (int yy=y;yy<end;yy++,dst+=w) {
            int i=yy-y0;
            uint8_t id=wg_lines->row[i];
            const uint16_t *src=(yy>y && id==wg_lines->row[i-1]) ? dst-w : wg_lines->pixels[id];
            memcpy(dst,src,(size_t)w*2);
        }
        const int64_t t=esp_timer_get_time();
        esp_err_t rc=esp_lv_adapter_dummy_draw_blit(s_disp,x0,y,x1,end,dma,!dual);
        if (rc!=ESP_OK) {
            if (dual) panel_cmd(0x00);
            wg_retry_frame();
            return false;
        }
        s_sm_blit_us+=(uint32_t)(esp_timer_get_time()-t);
        s_sm_strips++; s_sm_px+=(uint32_t)(w*(end-y));
        if (dual) flip^=1;
    }
    return true;
}
/* 2.16: the picture goes out in two strips that take turns - the next strip is built while the panel
 * receives the last one. Sends are not waited for: the panel driver itself holds the next send until the last
 * one is out (and wakes at once), while waiting through the display library cost ~0.6 ms per strip (its done
 * signal only woke the task at the next system tick). panel_sync() at the end makes sure the last strip is out
 * before anything else uses the strip buffers. Measured 2026-12-11: ~1.3 ms of every 12 KB strip was overhead. */
static uint16_t *s_strip2;                         /* second strip, only while a game is shown */
static volatile bool s_strip2_off;                 /* (2026-12-20) the infrared link's radio needs its 12 KB: one strip meanwhile */

static uint16_t *game_second_strip(void)
{
    const uint32_t caps=MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL;
    /* Peer startup needs one contiguous 16 KiB block. If possible, keep
     * that block together while using its first 12 KiB for the extra strip.
     * Always leave room for the 8 KiB menu draw buffer. */
    if ((s_dmc_active || s_t18 || (s_emu && tc_is_mix(s_emu))) && heap_caps_get_largest_free_block(caps)>=16384u) {
        uint16_t *p=heap_caps_malloc(16384u,caps);
        if (p && heap_caps_get_largest_free_block(caps)>=8192u) return p;
        free(p);
    }
    return heap_caps_malloc(STRIP_BYTES,caps);
}
#endif   /* (dev) send measurement: game_present time / panel wait */
/* Release the optional DMA strip between completed blits. */
static volatile bool peer_strip_request,peer_strip_released;
static volatile uint32_t s_why[3], s_middraw;
/* PRESS TRACE (hiccup investigation, 2026-11-20): after a key press in a game, note when the game finished
 * drawing (lcd_done_hook), when frames were sent to the panel and how far the emulator fell behind real
 * time. One summary per burst of presses (TRACE lines, ms after the first press). */
#define TR_N 64
static volatile int64_t s_tr_t0, s_tr_until;
static volatile uint16_t s_tr_press[TR_N], s_tr_draw[TR_N], s_tr_sent[TR_N];
static volatile int s_tr_np, s_tr_nd, s_tr_ns;
static volatile int32_t s_tr_behind_max, s_tr_send_max, s_tr_behind_at;
static volatile uint64_t s_tr_host, s_tr_exec, s_tr_g2, s_tr_h2;   /* ESP cycles / executed guest cycles during the trace */
static void tr_add(volatile uint16_t *a, volatile int *n, int64_t t)
{
    if (!s_tr_t0 || *n >= TR_N) return;
    int64_t d = (t - s_tr_t0) / 1000;
    if (d < 0) d = 0;
    a[(*n)++] = d > 65535 ? 65535 : (uint16_t)d;
}   /* frame sent because: slept / 40 ms quiet / 120 ms max; game still drawing */
static void display_task(void *arg)
{
    int64_t last_picture = 0;
    while (1) {
        xSemaphoreTake(s_present_req, portMAX_DELAY);
        s_presenting = true;
#if !CONFIG_TAMANEST_BOARD_LCD154
        /* (2026-12-20) the infrared link's radio, and (Rurounik R26) the ESP-NOW peer links, borrow the second strip */
        if (s_strip2_off && s_strip2) { free(s_strip2); s_strip2 = NULL; }
        else if (s_present_on && peer_strip_request != peer_strip_released) {
            if (peer_strip_request) {
                free(s_strip2); s_strip2 = NULL;
                peer_strip_released = true;
            } else {
                if (!s_strip2 && !s_strip2_off) s_strip2 = game_second_strip();
                peer_strip_released = false;
            }
        }
        else if (!s_strip2_off && !peer_strip_request && !s_strip2 && s_present_on) s_strip2 = game_second_strip();
#endif
        /* Rate-limit finished gameplay pictures, not LCD wake/off or forced redraws.
         * Wait only on demand, outside the display power lock; the binary semaphore
         * coalesces pending requests. Leave the UI/keys and guest timing untouched. */
        if (s_present_on && s_ready_new && !s_show_all && !s_lcd_off_shown &&
            !(s_t18 && wg_disp.active && __atomic_load_n(&wg_disp.pending,__ATOMIC_ACQUIRE)) &&
            (s_cls ? s_cls_scr_on : s_t18 ? s_t18_scr_on :
             s_emu && s_emu->lcd.disp_on && s_emu->lcd.sleep_out)) {
            const bool colour = !s_cls;            /* (colour games and Meets/On: 40 a second, Rurounik R19; classics 60) */
            const int hz = colour && s_colour_timing_hz ? s_colour_timing_hz : s_display_hz;
            const int64_t period = (1000000LL + hz - 1) / hz;
            int64_t left;
            while (s_present_on && !s_show_all &&
                   !(s_t18 && wg_disp.active && __atomic_load_n(&wg_disp.pending,__ATOMIC_ACQUIRE)) &&
                   (!colour || (s_t18 ? s_t18_scr_on : s_emu && s_emu->lcd.disp_on && s_emu->lcd.sleep_out)) &&
                   (left = last_picture + period - esp_timer_get_time()) > 0) {
                if (s_t18 && wg_disp.active) vTaskDelay(1);
                else vTaskDelay(pdMS_TO_TICKS((left + 999) / 1000));
            }
        }
        pm_hold(s_pm_disp, true);
        if (s_present_on && (s_emu || s_t18 || s_cls)) {
            if (s_bat_redraw) { s_bat_redraw = false; if (!s_lcd_off_shown) battery_draw(); }
            if (s_clock_redraw) { s_clock_redraw = false; if (!s_lcd_off_shown) game_clock_draw(); }
            if (s_bars_redraw) { s_bars_redraw = false; if (!s_lcd_off_shown) bars_draw(); }
            if (s_shotbar_redraw && !s_in_quick) { s_shotbar_redraw = false; if (!s_lcd_off_shown) shotbar_draw(); }
            if (s_shot_req_grab) { s_shot_req_grab = false; shot_grab(); s_shot_grabbed = true; }   /* what is on screen now */
            if (s_pad_redraw && s_cls && cls_pad_count() && !s_lcd_off_shown) {   /* Yasashii's buttons changed */
                s_pad_redraw = false; pad_border_draw(); s_show_all = true;
            }
            int64_t t0 = esp_timer_get_time();
            uint32_t r0 = s_pr_rows;
            uint64_t w0 = s_emu ? s_emu->lcd_writes : 0;
            game_present();
            if (s_pr_rows != r0 && s_emu && s_emu->lcd_writes != w0) s_middraw++;   /* the game drew more while we sent */
            if (s_pr_rows != r0) {
                last_picture = t0;
                uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
                if (s_tr_t0) { tr_add(s_tr_sent, &s_tr_ns, esp_timer_get_time()); if ((int32_t)us > s_tr_send_max) s_tr_send_max = (int32_t)us; }
                if (s_bars_wait_frame && s_pr_rows - r0 >= 150) {   /* the new screen (home / destination menu) is up */
                    s_bars_wait_frame = false; s_bars_shown_loc = s_bar_loc; bars_draw();
                }
                s_pr_n++; s_pr_us += us; if (us > s_pr_max) s_pr_max = us;
#if TL_DEVLOG
                if (s_cls) { s_cpd_sent++; s_cpd_sus += us; if (us > s_cpd_smax) s_cpd_smax = us; }
#endif
                s_sm_n++; s_sm_us += us; if (us > s_sm_max) s_sm_max = us;
            }
        }
        pm_hold(s_pm_disp, false);
        s_presenting = false;
    }
}

/* Bezel: a thin rounded frame around the game in a soft shell colour per ROM, drawn in the same 3x3 pixel
 * steps as the game (one pixel line, one pixel gap). Units are game pixels: the game covers 16..143. */
static inline bool in_rrect(int u, int v, int x0, int y0, int x1, int y1, int r)
{
    if (u < x0 || u > x1 || v < y0 || v > y1) return false;
    int dx = u < x0 + r ? x0 + r - u : u > x1 - r ? u - (x1 - r) : 0;
    int dy = v < y0 + r ? y0 + r - v : v > y1 - r ? v - (y1 - r) : 0;
    return dx * dx + dy * dy <= r * r + r;        /* "+ r": rounder pixel circles */
}
#define GAP_SHADE 20                               /* % of the shell's brightness in the gap around the game */
static inline bool bezel_at(int u, int v)         /* shell colour up to the screen edge, 1 pixel black gap */
{
    const int g = s_ax / (s_size_q / 4);           /* the game's edge in game pixels (16 at 3x; 56 at 2x on the 1.54) */
    return !in_rrect(u, v, g - 1, g - 1, g + GRAM_W, g + GRAM_H, 2);
}

/* The gap around the game (2026-12-07): a very dark shade of the shell, not pure black - a long black column on the
 * AMOLED made the shell above and below it look lighter (vertical lines from the gap's corners to the screen edge,
 * owner's report; the panel's column crosstalk). c: the shell as sent (colour tables applied, not swapped). */
static inline uint16_t gap_col(uint16_t c)
{
    return (uint16_t)(((c >> 11) * GAP_SHADE / 100) << 11 | (((c >> 5) & 63) * GAP_SHADE / 100) << 5 | ((c & 31) * GAP_SHADE / 100));
}
static __attribute__((noinline,optimize("Os"))) void bezel_rect(int x0, int y0, int x1, int y1)    /* render [x0,x1)x[y0,y1) of the bezel band */
{
    const int rows = (STRIP_BYTES / 2 / (x1 - x0)) & ~1;
    for (int ys = y0; ys < y1; ys += rows) {     /* in strips that fit the DMA buffer */
        int ye = ys + rows < y1 ? ys + rows : y1;
        uint16_t *o = s_strip;
        for (int y = ys; y < ye; y++) {
            const bool ring=s_round_corners && s_area<480 &&
                y>=s_ax-FRAME_EDGE_PX && y<s_ax+s_area+FRAME_EDGE_PX;
            const int cut=ring?screen_corner_inset_at(y,s_ax-FRAME_EDGE_PX,
                s_area+2*FRAME_EDGE_PX):0;
            const int ring_left=s_ax-FRAME_EDGE_PX+cut;
            const int ring_right=s_ax+s_area+FRAME_EDGE_PX-cut;
            for (int x = x0; x < x1; x++) {
                uint16_t p = s_size_q > 12 ? 0 : medium_shell_game() ? medium_background(x, y) :
                    s_shell_pic ? lcd_fx_px(shell_at(x, y), x, y) : s_border_ui_col;
                if (s_size_q <= 12 && !s_round_corners && !s_shell_pic && !medium_shell_game() && (s_dmc_active ? dc_gap(x, y) : !bezel_at(x / (s_size_q / 4), y / (s_size_q / 4)))) p = gap_col(p);
                if (ring && x>=ring_left && x<ring_right) p=0;
                /* These four calls cover only the bands outside the game
                 * square, so the expanded rectangle is precisely its rim. */
                if (!s_round_corners &&
                    x >= s_ax-FRAME_EDGE_PX && x < s_ax+s_area+FRAME_EDGE_PX &&
                    y >= s_ax-FRAME_EDGE_PX && y < s_ax+s_area+FRAME_EDGE_PX) p = 0;
                *o++ = (uint16_t)((p >> 8) | (p << 8));
            }
        }
        esp_lv_adapter_dummy_draw_blit(s_disp, x0, ys, x1, ye, s_strip, true);
    }
}

static void bezel_draw(void)
{
    s_pad_redraw = true;
    if (s_shotbar_on) s_shotbar_redraw = true;
    if (s_ax == 0) return;                         /* no outer area at 480px */
    const int g0 = s_ax, ge = s_ax + s_area;      /* the game area (48..432 at 3x) */
    bezel_rect(0, 0, SCR_W, g0);                   /* top */
    bezel_rect(0, ge, SCR_W, SCR_H);               /* bottom */
    bezel_rect(0, g0, g0, ge);                     /* left */
    bezel_rect(ge, g0, SCR_W, ge);                 /* right */
}

/* Panel sleep (battery, 2026-11-20): while the game's LCD is off the AMOLED is put to sleep (display off 0x28,
 * sleep in 0x10), which stops its scanning and its built-in power supply; brightness 0 alone kept them running.
 * The panel's supply is shared with the ESP32 (no separate switch on this board). Waking: sleep out 0x11, the
 * picture can be written after 5 ms, display on 0x29 once PANEL_WAKE_MS have passed. */
#define PANEL_WAKE_MS 120
static bool s_panel_asleep, s_panel_standby;
static int64_t s_panel_t;                          /* when it went to sleep / was told to wake */
static esp_err_t panel_cmd(uint8_t c) { return esp_lcd_panel_io_tx_param(bsp_display_get_io(), (int)((0x02u << 24) | ((uint32_t)c << 8)), NULL, 0); }
static void panel_sleep(void)
{
    if (s_panel_asleep) return;
    panel_cmd(0x28);
    panel_cmd(0x10);
    s_panel_asleep = true;
    s_panel_t = esp_timer_get_time();
}
/* Games wake on short input bursts. Display Off keeps GRAM and avoids the
 * mandatory Sleep Out delay. The menu still uses full panel sleep. */
static __attribute__((noinline)) void panel_game_sleep(void)
{
    if (panel_cmd(0x28) == ESP_OK) s_panel_standby = true;
}
static bool panel_wake_begin(void)                 /* true if it was asleep: call panel_wake_end after drawing */
{
    if (s_panel_standby) {
        if (panel_cmd(0x29) == ESP_OK) s_panel_standby = false;
        return false;
    }
    if (!s_panel_asleep) return false;
    int64_t since = esp_timer_get_time() - s_panel_t;
    if (since < 120000) vTaskDelay(pdMS_TO_TICKS((120000 - since) / 1000 + 1));   /* sleep in -> out needs 120 ms */
    esp_err_t e = panel_cmd(0x11);
    if (e != ESP_OK) ESP_LOGW(TAG, "Panel sleep-out failed: %s", esp_err_to_name(e));
    s_panel_t = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(6));
    return true;
}
static void panel_wake_end(void)
{
    if (!s_panel_asleep) return;
    int64_t w = PANEL_WAKE_MS * 1000LL - (esp_timer_get_time() - s_panel_t);
    if (w > 0) vTaskDelay(pdMS_TO_TICKS(w / 1000 + 1));
    esp_err_t e = panel_cmd(0x29);
    if (e != ESP_OK) ESP_LOGW(TAG, "Panel display-on failed: %s", esp_err_to_name(e));
    s_panel_asleep = false;
}
static void panel_wake_now(void) { if (panel_wake_begin()) panel_wake_end(); }

/* Yasashii's six buttons at the panel's full resolution (owner 2026-12-07: smoother, and out of the way of a screen
 * picture): 64x64 sprites from classic_game.c (built again only when a button's state changes), centred at
 * PADX_k / PADY in the shell border - top row above the game, bottom row below it, reaching a little into the game
 * square. Rows in the border are sent by pad_border_draw; rows inside the game are laid over each game row in
 * game_present (pad_overlay). Touch: the third of the screen above / below (pad_hit). */
#define PAD_R 32
static inline int pad_x(int k) { return 100 + 140 * (k % 3); }
static inline int pad_y(int k) { return k < 3 ? 36 : SCR_H - 36; }
static uint16_t *s_pad_spr; static uint8_t *s_pad_sa;   /* PSRAM: 6 sprites of 64x64 */
static uint8_t s_pad_key[6];
static void pad_sprites_invalidate(void) { memset(s_pad_key, 0xFF, sizeof s_pad_key); s_pad_redraw = true; }
static void pad_sprites_free(void) { heap_caps_free(s_pad_spr); heap_caps_free(s_pad_sa); s_pad_spr = NULL; s_pad_sa = NULL; }
static bool pad_sprites_update(void)
{
    if (!s_pad_spr) {
        s_pad_spr = heap_caps_malloc(6 * 64 * 64 * 2, MALLOC_CAP_SPIRAM); s_pad_sa = heap_caps_malloc(6 * 64 * 64, MALLOC_CAP_SPIRAM);
        if (!s_pad_spr || !s_pad_sa) { pad_sprites_free(); return false; }
        memset(s_pad_key, 0xFF, sizeof s_pad_key);
    }
    uint8_t lamps, held; int cur;
    cls_pad_state(&lamps, &held, &cur);
    for (int k = 0; k < 6; k++) {
        const uint8_t key = (uint8_t)(((lamps >> k) & 1) | (((held >> k) & 1) << 1) | ((cur == k) << 2));
        if (key == s_pad_key[k]) continue;
        cls_pad_sprite(k, key & 1, key & 2, key & 4, s_pad_spr + k * 4096, s_pad_sa + k * 4096);
        s_pad_key[k] = key;
    }
    return true;
}
static inline uint16_t pad_mix(int k, int sx, int sy, uint16_t under_sw)   /* sprite pixel over a sent (swapped) pixel */
{
    const int i = k * 4096 + sy * 64 + sx, a = s_pad_sa[i];
    if (!a) return under_sw;
    uint16_t c = s_pad_spr[i];
    if (colour_fx_on() && s_col_lut) c = s_col_lut[c];
    if (a < 255) c = mixa565(c, (uint16_t)((under_sw >> 8) | (under_sw << 8)), a);
    return (uint16_t)((c >> 8) | (c << 8));
}
static void pad_overlay(int Y, uint16_t *line, int lx0, int w)   /* game row Y: line[p] = panel x s_ax + p */
{
    if (!s_pad_spr) return;
    for (int k = 0; k < 6; k++) {
        const int sy = Y - (pad_y(k) - PAD_R);
        if (sy < 0 || sy >= 64) continue;
        const int bx = pad_x(k) - PAD_R;
        for (int sx = 0; sx < 64; sx++) {
            const int p = bx + sx - s_ax;
            if (p >= lx0 && p < lx0 + w) line[p] = pad_mix(k, sx, sy, line[p]);
        }
    }
}
static inline uint16_t border_px(int x, int y)     /* the border at panel x, y as bezel_rect sends it (swapped) */
{
    if (s_size_q > 12) return 0;
    if (s_ax == 0 || (!s_bezel_col && !medium_shell_game())) return 0;
    uint16_t p = medium_shell_game() ? medium_background(x, y) :
                    s_shell_pic ? lcd_fx_px(shell_at(x, y), x, y) : s_border_ui_col;
    if (s_size_q <= 12 && !s_shell_pic && !medium_shell_game() && (s_dmc_active ? dc_gap(x, y) : !bezel_at(x / (s_size_q / 4), y / (s_size_q / 4)))) p = gap_col(p);
    return (uint16_t)((p >> 8) | (p << 8));
}
static void pad_border_draw(void)                  /* display task (or before the game's first picture) */
{
    if (!pad_sprites_update()) return;
    for (int k = 0; k < 6; k++) {
        const int x0 = pad_x(k) - PAD_R, y0 = pad_y(k) - PAD_R;
        for (int Y = y0; Y < y0 + 64;) {           /* blocks of rows outside the game square */
            if (Y >= s_ax && Y < s_ax + s_area) { Y++; continue; }
            int Ye = Y;
            while (Ye < y0 + 64 && !(Ye >= s_ax && Ye < s_ax + s_area) && Ye - Y < 32) Ye++;
            uint16_t *o = s_strip;
            for (int y = Y; y < Ye; y++)
                for (int sx = 0; sx < 64; sx++) *o++ = pad_mix(k, sx, y - y0, border_px(x0 + sx, y));
            esp_lv_adapter_dummy_draw_blit(s_disp, x0, Y, x0 + 64, Ye, s_strip, true);
            Y = Ye;
        }
    }
}
static int pad_hit(int px, int py)                 /* the button under a touch at panel px, py (-1 = none) */
{
    const int row = py < SCR_H / 6 + 4 ? 0 : py >= SCR_H - SCR_H / 6 - 4 ? 3 : -1;
    if (row < 0 || px < 0 || px >= SCR_W) return -1;
    return row + (px < 170 ? 0 : px < 310 ? 1 : 2);
}

/* the screenshot bar: two boxes in the menu look (camera SB_CW, X SB_XW virtual px wide), rendered once per change into
 * s_sb_buf (panel pixels, swapped; s_sb_a 0 = see-through). PERFECT size: sent into the border under the game; bigger
 * sizes: laid over the bottom of the game picture by game_present (owner 2026-12-22). */
enum { SB_H = 14, SB_CW = 40, SB_XW = 16, SB_GAP = 6, SB_W = (SB_CW + SB_GAP + SB_XW) * 3 };
#define SB_X0 (((SCR_W - SB_W) / 2) & ~1)          /* (even panel coordinates: the AMOLED wants them) */
#define SB_X1 (SB_X0 + (SB_CW + SB_GAP) * 3)
static uint16_t *s_sb_buf; static uint8_t *s_sb_a;  /* PSRAM, SB_W x SB_H*3 */
static volatile bool s_sb_over;                     /* the bar is laid over the game picture (bigger sizes) */
static inline int sb_y(void) { return s_size_q <= 12 ? 436 : ((s_ax + s_area - SB_H * 3 - 8) & ~1); }
static bool shotbar_possible(void)
{
#if CONFIG_TAMANEST_BOARD_LCD154
    return false;                                  /* (1.54: keys only, the touch chip stays off) */
#else
    return !s_touch_game && !(s_cls && cls_pad_count());
#endif
}
static void shotbar_box(int bx, int w, bool pressed, const char *icon, const char *text)   /* into s_sb_buf at bx */
{
    vlcd_rect(0, 0, w, SB_H, pressed ? 2 : 0);
    vlcd_rect(1, 0, w - 2, 1, 2); vlcd_rect(1, SB_H - 1, w - 2, 1, 2);
    vlcd_rect(0, 1, 1, SB_H - 2, 2); vlcd_rect(w - 1, 1, 1, SB_H - 2, 2);
    const uint8_t ink = pressed ? 0 : 2;
    if (text) vlcd_text_small((w - vlcd_text_small(0, 0, text, 0, true)) / 2 + 1, 4, text, ink, false);
    else vlcd_text((w - 8) / 2, 3, icon, ink);
    uint16_t pal[4], grid[4];
    const bool fx = colour_fx_on() && s_col_lut && s_grid_lut;
    for (int i = 0; i < 4; i++) {
        pal[i] = fx ? s_col_lut[PAL[i]] : PAL[i];
        grid[i] = fx && MENU_GRID_LUT ? s_grid_lut[PAL[i]] : fx ? s_col_lut[PAL_GRID[i]] : PAL_GRID[i];
        pal[i] = (uint16_t)((pal[i] >> 8) | (pal[i] << 8)); grid[i] = (uint16_t)((grid[i] >> 8) | (grid[i] << 8));
    }
    for (int yy = 0; yy < SB_H * 3; yy++)
        for (int X = 0; X < w * 3; X++) {
            const int x = X / 3, y = yy / 3, i = yy * SB_W + bx + X;
            if ((x == 0 || x == w - 1) && (y == 0 || y == SB_H - 1)) { s_sb_a[i] = 0; continue; }   /* rounded corners */
            const uint8_t c = s_vlcd[y * VL + x] & 3;
            s_sb_buf[i] = (X % 3 == 2 || yy % 3 == 2) ? grid[c] : pal[c];
            s_sb_a[i] = 1;
        }
}
static bool shotbar_render(void)
{
    if (!s_sb_buf) {
        s_sb_buf = heap_caps_malloc(SB_W * SB_H * 3 * 2, MALLOC_CAP_SPIRAM);
        s_sb_a = heap_caps_malloc(SB_W * SB_H * 3, MALLOC_CAP_SPIRAM);
        if (!s_sb_buf || !s_sb_a) { heap_caps_free(s_sb_buf); heap_caps_free(s_sb_a); s_sb_buf = NULL; s_sb_a = NULL; return false; }
    }
    memset(s_sb_a, 0, SB_W * SB_H * 3);
    const int st = s_shotbar_state;
    shotbar_box(0, SB_CW, st == 1, IC_CAMERA, st == 3 ? "SAVED" : st == 4 ? "FAILED" : NULL);
    shotbar_box(SB_X1 - SB_X0, SB_XW, st == 2, IC_CANCEL, NULL);
    return true;
}
static void shotbar_free(void) { heap_caps_free(s_sb_buf); heap_caps_free(s_sb_a); s_sb_buf = NULL; s_sb_a = NULL; s_sb_over = false; }
static void shotbar_overlay(int X0, int X1, int Y, int Ye, uint16_t *sb)   /* game_present: the bar over a strip */
{
    if (!s_sb_over || !s_sb_buf) return;
    const int y0 = sb_y(), w = X1 - X0;
    for (int yy = Y > y0 ? Y : y0; yy < Ye && yy < y0 + SB_H * 3; yy++)
        for (int x = X0 > SB_X0 ? X0 : SB_X0; x < X1 && x < SB_X0 + SB_W; x++) {
            const int i = (yy - y0) * SB_W + (x - SB_X0);
            if (s_sb_a[i]) sb[(yy - Y) * w + (x - X0)] = s_sb_buf[i];
        }
}
static void shotbar_draw(void)                     /* display task */
{
    if (s_size_q > 12) {                           /* bigger sizes: over the picture, sent with the next full redraw */
        s_sb_over = s_shotbar_on && shotbar_render();
        s_show_all = true;
        return;
    }
    s_sb_over = false;
    const int y0 = sb_y();
    if (!s_shotbar_on || !shotbar_render()) {      /* closed: the shell back */
        if (s_bezel_col || medium_shell_game()) bezel_rect(SB_X0, y0, SB_X0 + SB_W, y0 + SB_H * 3);
        else panel_fill_black(SB_X0, y0, SB_X0 + SB_W, y0 + SB_H * 3);
        return;
    }
    const int rows = (STRIP_BYTES / 2 / SB_W) & ~1;
    for (int Y = 0; Y < SB_H * 3; Y += rows) {
        const int ye = Y + rows < SB_H * 3 ? Y + rows : SB_H * 3;
        uint16_t *o = s_strip;
        for (int yy = Y; yy < ye; yy++)
            for (int X = 0; X < SB_W; X++) {
                const int i = yy * SB_W + X;
                *o++ = s_sb_a[i] ? s_sb_buf[i] : ((s_bezel_col || medium_shell_game()) ? border_px(SB_X0 + X, y0 + yy) : 0);
            }
        esp_lv_adapter_dummy_draw_blit(s_disp, SB_X0, y0 + Y, SB_X0 + SB_W, y0 + ye, s_strip, true);
    }
}

static void game_display_begin(void)
{
#if !CONFIG_TAMANEST_BOARD_LCD154
    if (!s_strip2 && !peer_strip_request) s_strip2 = game_second_strip();   /* (none: one strip, as before) */
#endif
    esp_lv_adapter_set_dummy_draw(s_disp, true);
#if !CONFIG_TAMANEST_BOARD_LCD154
    memset(&wg_disp,0,sizeof wg_disp);
    wg_disp.active=s_t18 && t18g_wonder();
    wg_try_lines=wg_disp.active;
    if (wg_disp.active) ESP_LOGI(TAG,"WG22 | first frame on internal strips | double=%u",(unsigned)(s_strip2!=NULL));
#endif
    if (medium_menu_active() && s_area < SCR_W && !s_shell_pic &&
        s_border_ui_col == s_bezel_col) {
        /* Keep the border and loading picture until the first game frame
         * replaces the inner square. Clearing it first caused a black scan. */
        s_pad_redraw = true;
    } else {
        panel_fill_black(0, 0, SCR_W, SCR_H);
        bezel_draw();
    }
    if (s_emu && !s_t18) s_r02_frame_valid = false;
    s_lcd_off_shown = false;
    s_clock_redraw = true;
    s_bars_redraw = true;
    s_show_all = true;
    s_bat_redraw = true;
    /* A paused game may not write another LCD frame for a while. Repaint its
     * current picture now, including any SIZE change made in this menu. */
    xSemaphoreTake(s_ready_mtx, portMAX_DELAY);
    s_ready_new = true;
    s_ready_t = 0;
    xSemaphoreGive(s_ready_mtx);
    s_present_on = true;
}

/* (2026-12-20) the infrared link (irlink.c) frees the second screen strip while its radio is on */
void irl_strip_release(bool off)
{
#if !CONFIG_TAMANEST_BOARD_LCD154                  /* (the 1.54 has no second strip: its board code draws the picture) */
    s_strip2_off = off;
    if (!off) return;                              /* (taken again at the next picture) */
    for (int i = 0; i < 60 && s_strip2; i++) { xSemaphoreGive(s_present_req); vTaskDelay(pdMS_TO_TICKS(5)); }
#else
    (void)off;
#endif
}
static void game_display_end(void)
{
    s_present_on = false;
    while (s_presenting) vTaskDelay(pdMS_TO_TICKS(2));
    if (s_lcd_off_shown) { low_power(false); s_lcd_off_shown = false; panel_wake_now(); bsp_display_brightness_set(s_brightness); }   /* left while asleep */
    /* The quick menu reuses s_fb as a byte-swapped panel shadow. LVGL may
     * briefly flush that image as soon as dummy draw ends, showing false
     * colours before the ROM list paints. Give it a neutral frame instead. */
    if (!s_medium_fb_valid && s_fb) memset(s_fb, 0, SCR_W * SCR_H * sizeof(*s_fb));
    s_medium_fb_valid = false;
    s_direct_strip_valid = false;
    esp_lv_adapter_set_dummy_draw(s_disp, false);     /* LVGL takes over again and redraws the menu */
#if !CONFIG_TAMANEST_BOARD_LCD154
    wg_disp.active=false;
    heap_caps_free(wg_lines); wg_lines=NULL; wg_try_lines=false;
    peer_strip_released=peer_strip_request=false;
    free(s_strip2); s_strip2 = NULL;                  /* (game_present is not running: s_presenting is clear) */
#endif
}

/* TEMP (2026-11-21): how does each game save to its flash? First operation of a burst: guest PC, SP and the
 * stack above it (return addresses = the routine that started the save); summary in the 3 s log line. */
static struct { volatile int state; uint32_t pc, sp, stack[48], n_prog, n_erase, lo, hi; uint64_t last_cyc; } s_fs;
static volatile uint32_t s_flash_prog_n, s_flash_erase_n;
static int64_t s_erase_t[8];                       /* times of the last 8 flash erases */
static volatile uint32_t s_erase_i;
static int64_t s_patch_until;                      /* status bars hidden until then: the game is rewriting its flash */   /* all flash program / erase operations (forced save check) */
static void flash_hook(Emu *e, int kind, uint32_t off)            /* emulator task */
{
    if (kind) s_flash_prog_n++;
    else {                                         /* erases: remember when (patch detection for the status bars) */
        s_flash_erase_n++;
        s_erase_t[s_erase_i++ & 7] = esp_timer_get_time();
    }
    if (s_fs.state != 1) {                         /* a new burst */
        if (s_fs.state == 2) return;               /* previous one not printed yet */
        s_fs.state = 1; s_fs.pc = e->pc; s_fs.sp = e->sp; s_fs.n_prog = s_fs.n_erase = 0; s_fs.lo = 0xFFFFFFFFu; s_fs.hi = 0;
        for (int i = 0; i < 48; i++) s_fs.stack[i] = mem_read32(e, e->sp + (uint32_t)i * 4);
    }
    if (kind) s_fs.n_prog++; else s_fs.n_erase++;
    if (off < s_fs.lo) s_fs.lo = off;
    if (off > s_fs.hi) s_fs.hi = off;
    s_fs.last_cyc = e->cycles;
}
/* Native28 family: complete-window grouping in SMOOTH, on the producer.
 * No copy of a half-written LCD window; display task owns the host rate cap. */
/* (Rurounik R19, 2026-12-15) The emulator task hands over whole pictures itself: only when the game's current LCD window
 * is complete (never a half-written one), after 6 ms (small changes) / 12 ms (big) without drawing, or at the latest after
 * a short deadline while it draws non-stop (16 / 40 ms at no cap, 25 / 50 ms at the 40 a second cap). The first version
 * waited up to 300 ms and Plus Color arcade games dropped to ~5 pictures a second (off since 1.7.0). */
static uint32_t r02_colour_area;
static inline bool r02_colour_active(const Emu *e)
{
    return e && s_draw_mode == 2;
}
static inline bool r02_lcd_complete(const Lcd *l)
{
    return l->cmd != 0x2C || (!l->pix_n && l->cx == l->xs && l->cy == l->ys);
}
#include "colour_window.h"
static r02_colour_gate_t r02_gate;                 /* (emulator task only) */
static inline uint64_t guest_ns_at(uint64_t cycles);
static inline uint64_t r02_colour_deadline(void)
{
    return colour_deadline_ns(r02_colour_area,s_colour_timing_hz!=0);
}
static void r02_colour_step(r02_colour_gate_t *g, Emu *e, uint64_t ns)
{
    if (!r02_colour_active(e) || !e->lcd.disp_on || !e->lcd.sleep_out) {
        g->entered=false; g->pending=false; r02_colour_area=0;
        s_r02_frame_valid=false; return;
    }
    const Lcd *l=&e->lcd;
    const bool complete=r02_lcd_complete(l);
    if (!colour_window_ready(g,ns,e->lcd_writes,complete,r02_colour_area,
                             s_colour_timing_hz!=0,l->madctl,l->inverted)) return;
    xSemaphoreTake(s_ready_mtx,portMAX_DELAY);
    const bool different=colour_publish(s_ready,s_gram,GRAM_W*GRAM_H*sizeof(uint16_t));
    const bool first=!s_r02_frame_valid;
    s_r02_frame_madctl=l->madctl; s_r02_frame_inv=l->inverted;
    s_r02_frame_valid=true;
    if (different || g->meta_pending || first || s_show_all) {
        s_ready_new=true; s_ready_big=false; s_ready_t=esp_timer_get_time();
    }
    const bool pending=s_ready_new;
    xSemaphoreGive(s_ready_mtx);
    g->madctl=l->madctl; g->inv=l->inverted; g->pending=false; g->meta_pending=false; r02_colour_area=0;
    if (pending && s_present_on && !s_vlcd_direct) xSemaphoreGive(s_present_req);
}
static void lcd_done_hook(Emu *e, int x0, int y0, int x1, int y1)   /* emulator task, inside tc_run */
{
    if (s_tr_t0) {                                 /* trace: windows finish in groups, note each group once */
        int64_t t = esp_timer_get_time();
        static int64_t last;
        if (t - last > 4000) tr_add(s_tr_draw, &s_tr_nd, t);
        last = t;
    }
    if (r02_colour_active(e)) {
        if (!e->lcd.disp_on || !e->lcd.sleep_out) return;
        if (r02_colour_area < 2048u) r02_colour_area += (uint32_t)(x1-x0+1)*(uint32_t)(y1-y0+1);
        /* a game drawing non-stop finishes windows inside tc_run, never at a chunk end: take the picture here once the
         * deadline is due (only a complete window, never an abandoned half-written one) */
        if (r02_gate.entered && r02_gate.pending && r02_lcd_complete(&e->lcd)) {
            const uint64_t ns=guest_ns_at(e->cycles);
            if (ns >= r02_gate.since_ns && ns-r02_gate.since_ns >= r02_colour_deadline())
                r02_colour_step(&r02_gate,e,ns);
        }
        return;
    }
    xSemaphoreTake(s_ready_mtx, portMAX_DELAY);
    for (int y = y0; y <= y1; y++) memcpy(&s_ready[y][x0], &s_gram[y][x0], (size_t)(x1 - x0 + 1) * 2);
    s_ready_new = true;
    if ((x1 - x0 + 1) * (y1 - y0 + 1) >= 2048) s_ready_big = true;
    s_ready_t = esp_timer_get_time();
    xSemaphoreGive(s_ready_mtx);
}

static void lcd_row_hook(Emu *e, int x0, int x1, int y)   /* emulator task */
{
    if (s_draw_mode != 0) return;
    const Lcd *l = &e->lcd;
    if ((l->xe - l->xs + 1) * (l->ye - l->ys + 1) < 2048) return;   /* sprites and icons: whole only */
    xSemaphoreTake(s_ready_mtx, portMAX_DELAY);
    memcpy(&s_ready[y][x0], &s_gram[y][x0], (size_t)(x1 - x0 + 1) * 2);
    s_ready_new = true;
    s_ready_t = esp_timer_get_time();
    xSemaphoreGive(s_ready_mtx);
}

static void ready_take_all(void)                  /* fallback: the whole screen memory counts as finished */
{
    xSemaphoreTake(s_ready_mtx, portMAX_DELAY);
    memcpy(s_ready, s_gram, GRAM_W * GRAM_H * sizeof(uint16_t));
    s_ready_new = true;
    xSemaphoreGive(s_ready_mtx);
}

/* R02 LCD52: exact historical gains and 2x physical cell on LCD154.
 * AMOLED uses the same pair of complementary half-cell phases at 4x.
 * Uniform source cells, clipped centered viewport, no interpolation. */
static const uint8_t r02_half_1[64] = { 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18, 19, 19, 20, 20, 21, 21, 22, 22, 23, 23, 24, 24, 25, 25, 26, 26, 27, 27, 28, 28, 29, 29, 30, 30, 31, 31, 32 };
static const uint8_t r02_green_1[64] = { 0, 1, 2, 2, 3, 4, 5, 5, 6, 7, 8, 8, 9, 10, 11, 11, 12, 13, 14, 14, 15, 16, 17, 17, 18, 19, 20, 20, 21, 22, 23, 23, 24, 25, 26, 26, 27, 28, 29, 29, 30, 31, 32, 32, 33, 34, 35, 35, 36, 37, 38, 38, 39, 40, 41, 41, 42, 43, 44, 44, 45, 46, 47, 47 };
static const uint8_t r02_edge_1[64] = { 0, 1, 1, 2, 3, 3, 4, 4, 5, 6, 6, 7, 8, 8, 9, 9, 10, 11, 11, 12, 13, 13, 14, 14, 15, 16, 16, 17, 18, 18, 19, 19, 20, 21, 21, 22, 23, 23, 24, 24, 25, 26, 26, 27, 28, 28, 29, 29, 30, 31, 31, 32, 33, 33, 34, 34, 35, 36, 36, 37, 38, 38, 39, 39 };
static const uint8_t r02_half_2[64] = { 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15, 16, 16 };
static const uint8_t r02_green_2[64] = { 0, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 10, 10, 11, 11, 12, 12, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 19, 19, 20, 20, 21, 21, 22, 23, 23, 24, 24, 25, 25, 26, 26, 27, 28, 28, 29, 29, 30, 30, 31, 32, 32, 33, 33, 34, 34, 35, 35 };
static const uint8_t r02_edge_2[64] = { 0, 0, 1, 1, 2, 2, 2, 3, 3, 4, 4, 4, 5, 5, 5, 6, 6, 7, 7, 7, 8, 8, 9, 9, 9, 10, 10, 11, 11, 11, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 16, 16, 16, 17, 17, 18, 18, 18, 19, 19, 20, 20, 20, 21, 21, 21, 22, 22, 23, 23, 23, 24, 24, 25 };
static const uint8_t r02_half_3[64] = { 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 7, 7, 7, 7, 7, 7, 7, 8, 8, 8, 8 };
static const uint8_t r02_green_3[64] = { 0, 0, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 5, 6, 6, 7, 7, 8, 8, 8, 9, 9, 10, 10, 11, 11, 11, 12, 12, 13, 13, 14, 14, 14, 15, 15, 16, 16, 16, 17, 17, 18, 18, 19, 19, 19, 20, 20, 21, 21, 22, 22, 22, 23, 23, 24, 24, 24, 25, 25, 26, 26, 27 };
static const uint8_t r02_edge_3[64] = { 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15 };
static inline uint16_t r02_lcd_mask(uint16_t c, unsigned ex, unsigned ey, int mode, int strength)
{
    const uint8_t *half = strength == 3 ? r02_half_3 : strength == 2 ? r02_half_2 : r02_half_1;
    const uint8_t *green = strength == 3 ? r02_green_3 : strength == 2 ? r02_green_2 : r02_green_1;
    const uint8_t *edge = strength == 3 ? r02_edge_3 : strength == 2 ? r02_edge_2 : r02_edge_1;
    unsigned r=c>>11, g=(c>>5)&63u, b=c&31u;
    if (mode == 1) {
        if (ex) b=half[b]; else r=half[r];
        g=green[g];
    } else if (mode == 2) {
        if (!ex && !ey) return c;
        const uint8_t *gain = ex && ey ? half : edge;
        r=gain[r]; g=gain[g]; b=gain[b];
    }
    return (uint16_t)((r<<11)|(g<<5)|b);
}
#if CONFIG_TAMANEST_BOARD_LCD154
void bsp_r02_frame_begin(void);
void bsp_r02_frame_stage(int x0,int y0,int x1,int y1,const uint16_t *src);
bool bsp_r02_frame_end(int x0,int y0,int x1,int y1,bool native_pixels);
#endif

static void game_present(void)
{
#if TL_AUTOTEST
    if (s_autotest_noscreen) return;
#endif
    /* The game keeps running while the physical panel is off. */
    static bool waiting_for_wake_picture;
    const bool lcd_on = s_cls ? s_cls_scr_on : s_t18 ? s_t18_scr_on : s_emu->lcd.disp_on && s_emu->lcd.sleep_out;
    if (!lcd_on) {
        if (s_live_hold) return;                  /* (shell picker: the last picture stays while the player chooses) */
        if (!s_lcd_off_shown) {                   /* whole screen dark: game, bezel and battery */
            ESP_LOGI(TAG, "Game switched its screen off");
            bsp_display_brightness_set(0);
            panel_game_sleep();
            s_lcd_off_shown = true;
            low_power(true);
        }
        return;
    }
    if (s_lcd_off_shown) {
        low_power(false);
        ESP_LOGI(TAG, "Game switched its screen on");
        s_scr_on_t = esp_timer_get_time();         /* (pet picture: no look for 3 s, the room is still being drawn) */
        s_lcd_off_shown = false;
        /* The panel retained its last picture while asleep. Show it as soon
         * as Sleep Out permits, then refresh only the current game frame. */
        panel_wake_now();
        bsp_display_brightness_set(s_brightness);
        /* The panel still has the bezel and last frame. Preserve the shadow
         * buffer so the next picture can update only its changed region. */
        waiting_for_wake_picture = s_t18;
        s_bat_redraw = s_clock_redraw = s_bars_redraw = true;
    }
    /* Keep the retained image until On/Meets publishes a frame for this wake. */
    if (s_t18 && s_t18_wake_pic0 && s_t18_pic_n == s_t18_wake_pic0) return;
    if (r02_colour_active(s_emu) && !s_r02_frame_valid) return;   /* wait for the first complete guest picture */
    if (s_cls && s_skin_scr480 && (s_skin_hi_n != s_area || s_skin_hi_dirty)) skin_hi_build();   /* (new SIZE / shell) */
    static uint8_t last_madctl = 0xFF, last_inv = 0xFF;
    /* colour games: pixels, colour order and inversion all from the same handed-over picture (Rurounik R19) */
    const bool r02_committed = r02_colour_active(s_emu);
    if (r02_committed) xSemaphoreTake(s_ready_mtx, portMAX_DELAY);
    if (r02_committed && !s_r02_frame_valid) { xSemaphoreGive(s_ready_mtx); return; }
    const uint8_t madctl = r02_committed ? s_r02_frame_madctl : (s_t18 || s_cls ? 0 : s_emu->lcd.madctl),
                  inv = r02_committed ? s_r02_frame_inv : (s_t18 || s_cls ? 0 : s_emu->lcd.inverted);   /* T18, classics: plain RGB565 */
    if (madctl != last_madctl || inv != last_inv) {
        ESP_LOGI(TAG, "LCD settings: MADCTL 0x%02x (colour order %s), COLMOD 0x%02x, inverted %d",
                 madctl, (madctl & 0x08) ? "BGR" : "RGB", s_t18 || s_cls ? 0x55 : s_emu->lcd.colmod, inv);
        last_madctl = madctl; last_inv = inv;
        s_show_all = true;
    }
    const bool bgr = (madctl & 0x08) != 0;
    const int pixel_filter = s_cls ? 0 : s_pixel_filter;
    const int filter_strength = s_filter_strength;
    const int crop = (GRAM_W * 4 - s_area) / 2;
#if CONFIG_TAMANEST_BOARD_LCD154
    const int filter4x = pixel_filter, filter_n = 0;   /* 1.54: 4 panel pixels per game pixel, edges cropped (its 1.5x is not whole) */
#else
    /* 2.16 (2026-12-11): the filters follow SIZE (PERFECT = exactly 3x3 per game pixel), nothing is cropped. Each game
     * pixel is split by its own width: 3 wide = left / centre / right, 4 wide = two halves (as on the 1.54). */
    const int filter4x = 0, filter_n = s_size_q == 4 ? 0 : pixel_filter;
#endif

    /* 1. what changed since the last frame (in the finished picture) */
    if (!r02_committed) xSemaphoreTake(s_ready_mtx, portMAX_DELAY);
    if (s_t18 && waiting_for_wake_picture) {
        const uint16_t *pixels = (const uint16_t *)s_ready;
        int i = 0;
        while (i < GRAM_W * GRAM_H && !pixels[i]) ++i;
        if (i == GRAM_W * GRAM_H) {
            xSemaphoreGive(s_ready_mtx);
            return;
        }
        waiting_for_wake_picture = false;
    }
    s_ready_new = false;
#if !CONFIG_TAMANEST_BOARD_LCD154
    const bool wonder=s_t18 && wg_disp.active;
    const bool first_visible=wonder && wg_first_visible(&wg_disp,(const uint16_t *)s_ready,GRAM_W*GRAM_H);
    const bool dual=s_strip2 && !(wonder && wg_disp.retry);
    /* Keep the proven startup/wake, recovery, and Bluetooth loan paths. */
    const bool wg_can_stage=wonder && !s_show_all && !wg_disp.retry && !peer_strip_request &&
        __atomic_load_n(&wg_disp.first,__ATOMIC_ACQUIRE);
    if (wonder) {
        __atomic_store_n(&wg_disp.pending,0,__ATOMIC_RELEASE);
        if (first_visible || wg_disp.retry) s_show_all=true;
    }
#endif
    int x0 = GRAM_W, x1 = -1, y0 = GRAM_H, y1 = -1;
    for (int y = 0; y < GRAM_H; y++) {
        if (!s_show_all && memcmp(s_ready[y], s_shown[y], sizeof s_shown[y]) == 0) continue;
        int a = 0, b = GRAM_W - 1;
        if (!s_show_all) {
            while (s_ready[y][a] == s_shown[y][a]) a++;
            while (s_ready[y][b] == s_shown[y][b]) b--;
        }
        if (a < x0) x0 = a;
        if (b > x1) x1 = b;
        if (y < y0) y0 = y;
        y1 = y;
    }
    s_show_all = false;
    if (x1 < 0) { xSemaphoreGive(s_ready_mtx); return; }
    if (s_cls) {                                   /* (segment shadows fall a little right of / below a change) */
        x1 = x1 + 2 < GRAM_W ? x1 + 2 : GRAM_W - 1;
        y1 = y1 + 2 < GRAM_H ? y1 + 2 : GRAM_H - 1;
    }

#if !CONFIG_TAMANEST_BOARD_LCD154
    WgTicket wg_ticket={0};
    uint32_t wg_begin=0;
    if (wonder) {
        wg_ticket=wg_disp.ticket; wg_disp.ticket.token=0;
        wg_begin=(uint32_t)esp_timer_get_time();
    }
#endif
    /* Snapshot the changed rectangle first and send exactly that. */
    for (int y = y0; y <= y1; y++) memcpy(&s_shown[y][x0], &s_ready[y][x0], (size_t)(x1 - x0 + 1) * 2);
    xSemaphoreGive(s_ready_mtx);

    /* 2. panel rectangle (the panel wants even start and end coordinates). The game area is s_area square
     * at (s_ax, s_ax); s_srcx / s_edge map panel pixels to game pixels (3x, or 3.25x..3.75x with mixed widths). */
    int X0 = (s_ax + s_pstart[x0]) & ~1, X1 = (s_ax + s_pstart[x1 + 1] + 1) & ~1;
    int Y0 = (s_ax + s_pstart[y0]) & ~1, Y1 = (s_ax + s_pstart[y1 + 1] + 1) & ~1;
    if (filter4x) {
        X0 = s_ax + x0 * 4 - crop; X1 = s_ax + (x1 + 1) * 4 - crop;
        Y0 = s_ax + y0 * 4 - crop; Y1 = s_ax + (y1 + 1) * 4 - crop;
        if (X0 < s_ax) X0 = s_ax;
        if (Y0 < s_ax) Y0 = s_ax;
    }
    if (X1 > s_ax + s_area) X1 = s_ax + s_area;
    if (Y1 > s_ax + s_area) Y1 = s_ax + s_area;
    if (X1 <= X0 || Y1 <= Y0) return; /* change entirely outside the LCD52 crop */
    int w = X1 - X0, rows = (STRIP_BYTES / (w * 2)) & ~1;

#if !CONFIG_TAMANEST_BOARD_LCD154
    const bool stage=wg_can_stage && !s_cls && !filter4x &&
        !(s_round_corners && s_area<480) && w*(Y1-Y0)>=24576 && wg_prepare_lines();
    if (stage) rows=Y1-Y0;
#endif
    s_pr_rows += (uint32_t)(Y1 - Y0);
    /* 3. Scale the frozen picture into the internal DMA strips. Each game row is converted once into two ready-made panel lines (colour order,
     * inversion, COLOUR / LCD SHADER tables, scaled, byte-swapped): the normal line (last panel pixel of each
     * game pixel darker with the LCD shader) and the grid line (all darker). Panel rows are copies. */
    static uint16_t lineN[SCR_W], lineG[SCR_W];
    const bool fx = colour_fx_on() && s_col_lut && s_grid_lut;
    /* A custom spatial mask replaces the original grid; OFF retains the original path. */
#if CONFIG_TAMANEST_BOARD_LCD154
    const bool grid = fx && s_lcd_look && !s_cls && !pixel_filter;   /* (1.54: its grid table equals the colour table) */
#else
    const bool grid = fx && s_lcd_fx == FX_GRID && !s_cls && !pixel_filter;
#endif
    const int lx0 = X0 - s_ax;                         /* slice of the lines that is sent */
    int built = -1, flip = 0;
#if CONFIG_TAMANEST_BOARD_LCD154
    bsp_r02_frame_begin();
#endif
    for (int Y = Y0; Y < Y1; Y += rows) {
        int Ye = Y + rows < Y1 ? Y + rows : Y1;
#if !CONFIG_TAMANEST_BOARD_LCD154
        uint16_t *const sb = flip ? s_strip2 : s_strip;
#else
        uint16_t *const sb = s_strip;
#endif
        uint16_t *o = sb;
        for (int yy = Y; yy < Ye; yy++) {
            int py = yy - s_ax;
            int sy = s_srcx[py];
            if (filter4x) {
                sy = (py + crop) / 4;
                if (sy != built) {
                    built = sy;
                    const uint16_t *src = s_shown[sy];
                    int last_sx = -1; uint16_t c = 0;
                    uint16_t n[2] = {0,0}, g[2] = {0,0};
                    for (int p = lx0; p < lx0 + w; p++) {
                        const unsigned pos = (unsigned)(p + crop), sx = pos / 4;
                        const unsigned ex = (pos & 2u) == 0u;
                        if ((int)sx != last_sx) {
                            last_sx = (int)sx; c = src[sx];
                            if (bgr) c = (uint16_t)((c >> 11) | (c & 0x07E0) | ((c & 0x1F) << 11));
                            if (inv) c = (uint16_t)~c;
                            if (fx) c = s_col_lut[c];
                            for (unsigned e = 0; e < 2; e++) {
                                n[e] = __builtin_bswap16(r02_lcd_mask(c,e,0,pixel_filter,filter_strength));
                                g[e] = __builtin_bswap16(r02_lcd_mask(c,e,1,pixel_filter,filter_strength));
                            }
                        }
                        lineN[p] = n[ex]; lineG[p] = g[ex];
                    }
                }
                memcpy(o, (((py + crop) & 2) == 0 ? lineG : lineN) + lx0, (size_t)w * 2);
                o += w;
                goto row_composed;
            }
            if (s_cls && s_skin_hi && s_skin_hl && s_skin_hi_n == s_area) {   /* classic with a screen picture: every panel row */
                const uint16_t *src = s_shown[sy], *bg = s_skin_hi + py * s_area, *gh = s_skin_hi_gh + py * s_area;
                const uint16_t *bgl = s_skin_hl + py * s_area, *ghl = s_skin_ghl + py * s_area;
                const uint8_t *icm = s_skin_icm ? s_skin_icm + py * s_area : NULL;
                /* lit segments cast a faint shadow on the print behind the LCD (as BrickEmuPy draws it):
                 * 10% darker, SH panel pixels down and right (4 at 3x) */
                const int SH = (4 * s_area + 192) / 384;
                const uint16_t *ssrc = py >= SH ? s_shown[s_srcx[py - SH]] : NULL;
                const uint8_t *sicm = py >= SH && s_skin_icm ? s_skin_icm + (py - SH) * s_area : NULL;
                const uint16_t INKC = cls_ink();
                uint16_t inkp = fx ? s_col_lut[INKC] : INKC; inkp = (uint16_t)((inkp >> 8) | (inkp << 8));
                /* (2026-12-13, faster: a Digimon scroll redraws ~75,000 panel pixels per picture) rows without icon
                 * cells: one decision per game pixel, its run of panel pixels copied from the ready-made picture rows;
                 * then the shadows only where a lit dot falls. Gives the same pixels as the loop below. */
                const int g0 = s_srcx[lx0], g1 = s_srcx[lx0 + w - 1], gs0 = s_srcx[lx0 > SH ? lx0 - SH : 0];
                bool icons = false;
                for (int g = g0; g <= g1 && !icons; g++) icons = src[g] == CLS_KEY_ION || src[g] == CLS_KEY_IOFF;
                if (ssrc) for (int g = gs0; g <= g1 && !icons; g++) icons = ssrc[g] == CLS_KEY_ION || ssrc[g] == CLS_KEY_IOFF;
                if (!icons) {
                    const int pe = lx0 + w;
                    for (int g = g0, p = lx0; g <= g1; g++) {
                        const uint16_t k = src[g];
                        while (g < g1 && src[g + 1] == k) g++;    /* a stretch of the same kind: one copy */
                        int e = s_pstart[g + 1]; if (e > pe) e = pe;
                        if (k == INKC) for (int q = p; q < e; q++) lineN[q] = inkp;
                        else if (k == CLS_KEY_BG) memcpy(lineN + p, bgl + p, (size_t)(e - p) * 2);
                        else if (k == CLS_KEY_GH) memcpy(lineN + p, ghl + p, (size_t)(e - p) * 2);
                        else { uint16_t c = fx ? s_col_lut[k] : k; c = (uint16_t)((c >> 8) | (c << 8)); for (int q = p; q < e; q++) lineN[q] = c; }
                        p = e;
                    }
                    if (ssrc) for (int g = gs0; g <= g1; g++) {
                        if (ssrc[g] != INKC) continue;
                        int q = s_pstart[g] + SH, e = s_pstart[g + 1] + SH;
                        if (q < lx0) q = lx0;
                        if (e > pe) e = pe;
                        for (; q < e; q++) {
                            const uint16_t k = src[s_srcx[q]];
                            if (k != CLS_KEY_BG && k != CLS_KEY_GH) continue;
                            uint16_t c = (uint16_t)((lineN[q] >> 8) | (lineN[q] << 8));
                            c = mixa565(0, c, 26);
                            lineN[q] = (uint16_t)((c >> 8) | (c << 8));
                        }
                    }
                    if (s_pad_spr) pad_overlay(yy, lineN, lx0, w);
                    memcpy(o, lineN + lx0, (size_t)w * 2);
                    o += w;
                    built = -1;
                    goto row_composed;
                }
                for (int p = lx0; p < lx0 + w; p++) {
                    const uint16_t k = src[s_srcx[p]];
                    uint16_t out; int a = 0;
                    if (k == INKC) { lineN[p] = inkp; continue; }
                    if (k == CLS_KEY_BG) out = bgl[p];
                    else if (k == CLS_KEY_GH) out = ghl[p];
                    else if (k == CLS_KEY_ION || k == CLS_KEY_IOFF) {   /* icon cell: blend by coverage */
                        const int cov = icm ? icm[p] : 0;
                        if (!cov) out = bgl[p];
                        else {
                            uint16_t c;
                            if (k == CLS_KEY_ION) { a = cov; c = mixa565(INKC, bg[p], cov); } else c = mixa565(gh[p], bg[p], cov);
                            if (fx) c = s_col_lut[c];
                            out = (uint16_t)((c >> 8) | (c << 8));
                        }
                    } else { uint16_t c = fx ? s_col_lut[k] : k; lineN[p] = (uint16_t)((c >> 8) | (c << 8)); continue; }
                    if (ssrc && p >= SH && a < 255) {        /* shadow from the pixel up-left */
                        const uint16_t sk = ssrc[s_srcx[p - SH]];
                        const int ink = sk == INKC ? 255 : sk == CLS_KEY_ION && sicm ? sicm[p - SH] : 0;
                        if (ink) {
                            uint16_t c = (uint16_t)((out >> 8) | (out << 8));
                            c = mixa565(0, c, 26 * ink * (255 - a) / (255 * 255));
                            out = (uint16_t)((c >> 8) | (c << 8));
                        }
                    }
                    lineN[p] = out;
                }
                if (s_pad_spr) pad_overlay(yy, lineN, lx0, w);   /* Yasashii's buttons reaching into the game */
                memcpy(o, lineN + lx0, (size_t)w * 2);
                o += w;
                built = -1;
                goto row_composed;
            }
            if (s_cls) {   /* classic, plain look (owner 2026-12-07): the same faint shadow as with a screen picture -
                            * lit dots and icons darken the LCD 10% SH panel pixels down and right. (A classic with a
                            * screen picture took the path above and never gets here, so no double shadow.) */
                const int SH = (4 * s_area + 192) / 384;
                const uint16_t INKC = cls_ink();
                const uint16_t *src = s_shown[sy], *ssrc = py >= SH ? s_shown[s_srcx[py - SH]] : NULL;
                for (int p = lx0; p < lx0 + w; p++) {
                    const uint16_t k = src[s_srcx[p]];
                    uint16_t c = k;
                    if (bgr) c = (uint16_t)((c >> 11) | (c & 0x07E0) | ((c & 0x1F) << 11));
                    if (inv) c = (uint16_t)~c;
                    if (fx) c = s_col_lut[c];
                    if (k != INKC && ssrc && p >= SH && ssrc[s_srcx[p - SH]] == INKC) c = mixa565(0, c, 26);
                    lineN[p] = (uint16_t)((c >> 8) | (c << 8));
                }
                if (s_pad_spr) pad_overlay(yy, lineN, lx0, w);   /* Yasashii's buttons reaching into the game */
                memcpy(o, lineN + lx0, (size_t)w * 2);
                o += w;
                built = -1;
                goto row_composed;
            }
            if (filter_n) {                            /* 2.16 pixel filter at the chosen SIZE */
                const int wy = s_pstart[sy + 1] - s_pstart[sy], posy = py - s_pstart[sy];
                const bool dimy = posy == wy - 1;          /* bottom panel row of the game pixel (MATRIX): 1 wide at every SIZE */
                if (sy != built) {
                    built = sy;
                    const uint16_t *src = s_shown[sy];
                    for (int p = lx0; p < lx0 + w; p++) {
                        const int sx = s_srcx[p], wx = s_pstart[sx + 1] - s_pstart[sx], pos = p - s_pstart[sx];
                        uint16_t c = src[sx];
                        if (bgr) c = (uint16_t)((c >> 11) | (c & 0x07E0) | ((c & 0x1F) << 11));
                        if (inv) c = (uint16_t)~c;
                        if (fx) c = s_col_lut[c];
                        uint16_t n, g;
                        if (filter_n == 1) {               /* STRIPES: left column warm, right column cool, the middle plain
                                                            * (1 panel pixel each side at every SIZE, so 3- and 4-wide pixels match) */
                            if (pos != 0 && pos != wx - 1) n = g = c;
                            else n = g = r02_lcd_mask(c, pos == 0, 0, 1, filter_strength);
                        } else {                           /* MATRIX: bright block, darker right column / bottom row */
                            const unsigned dimx = pos == wx - 1;
                            n = r02_lcd_mask(c, dimx, 0, filter_n, filter_strength);
                            g = r02_lcd_mask(c, dimx, 1, filter_n, filter_strength);
                        }
                        lineN[p] = __builtin_bswap16(n); lineG[p] = __builtin_bswap16(g);
                    }
                }
#if !CONFIG_TAMANEST_BOARD_LCD154
                if (stage) {
                    wg_line(yy-Y0,sy,dimy,(dimy ? lineG : lineN)+lx0,w);
                    continue;
                }
#endif
                memcpy(o, (dimy ? lineG : lineN) + lx0, (size_t)w * 2);
                o += w;
                goto row_composed;
            }
            if (sy != built) {
                built = sy;
                const uint16_t *src = s_shown[sy];
                int last_sx = -1; uint16_t out = 0, out_g = 0;
                for (int p = lx0; p < lx0 + w; p++) {
                    int sx = s_srcx[p];
                    if (sx != last_sx) {
                        last_sx = sx;
                        uint16_t c = src[sx];
                        if (bgr) c = (uint16_t)((c >> 11) | (c & 0x07E0) | ((c & 0x1F) << 11));
                        if (inv) c = (uint16_t)~c;
                        uint16_t g = c;
                        if (fx) { g = grid ? s_grid_lut[c] : s_col_lut[c]; c = s_col_lut[c]; }
                        out = (uint16_t)((c >> 8) | (c << 8)); out_g = (uint16_t)((g >> 8) | (g << 8));
                    }
                    lineN[p] = (grid && s_edge[p]) ? out_g : out;
                    lineG[p] = out_g;
                }
            }
#if !CONFIG_TAMANEST_BOARD_LCD154
            if (stage) {
                const bool shade=grid && s_edge[py];
                wg_line(yy-Y0,sy,shade,(shade ? lineG : lineN)+lx0,w);
                continue;
            }
#endif
            memcpy(o, ((grid && s_edge[py]) ? lineG : lineN) + lx0, (size_t)w * 2);
            o += w;
row_composed:
            rounded_game_row(o-w,yy,X0,X1,s_ax,s_area);
        }
        shotbar_overlay(X0, X1, Y, Ye, sb);             /* (screenshot bar at the bigger sizes) */
        const int64_t tb = esp_timer_get_time();
#if CONFIG_TAMANEST_BOARD_LCD154
        bsp_r02_frame_stage(X0, Y, X1, Ye, sb);        /* (Rurounik R02: staged, sent as one batch at the end) */
#else
        if (stage) {
            const int lines=(STRIP_BYTES/(w*2))&~1;
            if (!wg_send_lines(X0,Y0,X1,Y1,lines,dual)) return;
            __atomic_store_n(&wg_disp.compose_us,(uint32_t)tb-wg_begin,__ATOMIC_RELAXED);
            __atomic_store_n(&wg_disp.send_us,(uint32_t)(esp_timer_get_time()-tb),__ATOMIC_RELAXED);
            __atomic_add_fetch(&wg_disp.staged,1u,__ATOMIC_RELAXED);
            break;
        }
        /* R19 transport. Only the two existing internal buffers enter
         * the panel driver. A retry uses one buffer and waits per strip. */
        esp_err_t rc=esp_lv_adapter_dummy_draw_blit(s_disp,X0,Y,X1,Ye,sb,!dual);
        if (wonder && rc!=ESP_OK) {
            if (dual) panel_cmd(0x00);
            wg_retry_frame();
            return;
        }
        if (dual) flip^=1;
#endif
#if TL_DEVLOG
        if (s_cls) s_cpd_xfer += (uint32_t)(esp_timer_get_time() - tb);
#endif
        s_sm_blit_us += (uint32_t)(esp_timer_get_time() - tb); s_sm_strips++; s_sm_px += (uint32_t)(w * (Ye - Y));
    }
#if CONFIG_TAMANEST_BOARD_LCD154
    const int64_t te_ = esp_timer_get_time();
    const bool fe_ok = bsp_r02_frame_end(X0, Y0, X1, Y1, filter4x != 0 && !(crop & 1));
#if TL_DEVLOG
    if (s_cls) { s_cpd_xfer += (uint32_t)(esp_timer_get_time() - te_); s_cpd_px += (uint32_t)((X1 - X0) * (Y1 - Y0)); }
#endif
    (void)te_;
    if (!fe_ok) {
        s_show_all = true; s_ready_new = true;
        ESP_LOGW(TAG, "LCD transfer failed: redraw pending");
    }
#else
    if (dual) {
        const int64_t tb=esp_timer_get_time();
        const esp_err_t rc=panel_cmd(0x00);
        s_sm_blit_us+=(uint32_t)(esp_timer_get_time()-tb);
        if (wonder && rc!=ESP_OK) { wg_retry_frame(); return; }
    }
    if (wonder) wg_completed(&wg_disp,wg_ticket,first_visible,wg_begin,(uint32_t)esp_timer_get_time());
#endif
}

static void screen_fill(uint16_t c)
{
    bsp_display_lock(-1);
    s_medium_fb_valid = false;
    for (int i = 0; i < SCR_W * SCR_H; i++) s_fb[i] = c;
    screen_flush();
    bsp_display_unlock();
}

static void screen_init(void)
{
    for (int i = 0; i < 4; i++) {
        uint16_t c = PAL[i];
        uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
        PAL_GRID[i] = (uint16_t)(((r * 7 / 8) << 11) | ((g * 7 / 8) << 5) | (b * 7 / 8));
    }
    s_fb = heap_caps_calloc(SCR_W * SCR_H, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    s_vlcd = heap_caps_calloc(VL * VL, 1, MALLOC_CAP_SPIRAM);
    memset(&s_fb_dsc, 0, sizeof s_fb_dsc);
    s_fb_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_fb_dsc.header.w = SCR_W;
    s_fb_dsc.header.h = SCR_H;
    s_fb_dsc.header.stride = SCR_W * 2;
    s_fb_dsc.data_size = SCR_W * SCR_H * 2;
    s_fb_dsc.data = (const uint8_t *)s_fb;

    bsp_display_lock(-1);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_scrollbar_mode(scr, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    s_fb_img = lv_image_create(scr);
    lv_image_set_src(s_fb_img, &s_fb_dsc);
    lv_obj_set_pos(s_fb_img, 0, 0);
    lv_obj_remove_flag(s_fb_img, LV_OBJ_FLAG_CLICKABLE);
    bsp_display_unlock();
}

/* ------------------------------------------------------------------------------------------------ */
/* Hardware keys                                                                                     */
/* ------------------------------------------------------------------------------------------------ */

static const int s_key_gpio[3] = { KEY_A_GPIO, KEY_B_GPIO, KEY_C_GPIO };
static void key_isr(void *arg);
static int s_key_idle[3];          /* level of each key when not pressed, measured at start-up */
static uint8_t s_keys, s_keys_prev;

static void keys_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << KEY_A_GPIO) | (1ULL << KEY_B_GPIO) | (1ULL << KEY_C_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);
    vTaskDelay(pdMS_TO_TICKS(5));
    /* Resting levels come from the board's wiring (schematic): A (BOOT, GPIO0) and C (GPIO18) are pulled up, B (PWR,
     * GPIO16) is low until pressed (transistor). They used to be MEASURED here - but TamaNest is switched on by
     * holding B, so a B still held at this moment was learned as "resting" and B then read as held whenever it was
     * NOT pressed: the level editors kept counting up, and B's wake-up level was wrong (no light sleep). Owner
     * 2026-11-25. The measurement stays as a log hint only. */
    static const int IDLE[3] = KEY_IDLE_LEVELS;
    int held = 0;
    for (int k = 0; k < 3; k++) {
        int ones = 0;
        for (int i = 0; i < 8; i++) { ones += gpio_get_level(s_key_gpio[k]); esp_rom_delay_us(200); }
        s_key_idle[k] = IDLE[k];
        if ((ones >= 4) != IDLE[k]) held |= 1 << k;
    }
    if (held) ESP_LOGI(TAG, "Keys held at start-up:%s%s%s (fine: resting levels are fixed)", held & 1 ? " A" : "",
                       held & 2 ? " B" : "", held & 4 ? " C" : "");
    for (int k = 0; k < 3; k++)                   /* a press wakes the chip from light sleep */
        gpio_wakeup_enable(s_key_gpio[k], s_key_idle[k] ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    esp_log_level_set("gpio", ESP_LOG_NONE);     /* the board support code may have installed it already: */
    gpio_install_isr_service(0);                   /* that is fine, so no red "already installed" line at boot */
    esp_log_level_set("gpio", ESP_LOG_INFO);
    for (int k = 0; k < 3; k++) { gpio_isr_handler_add(s_key_gpio[k], key_isr, NULL); gpio_intr_disable(s_key_gpio[k]); }
    ESP_LOGI(TAG, "Keys: resting levels A(GPIO%d)=%d B(GPIO%d)=%d C(GPIO%d)=%d", KEY_A_GPIO, s_key_idle[0],
             KEY_B_GPIO, s_key_idle[1], KEY_C_GPIO, s_key_idle[2]);
}

/* While the pet sleeps, a key press must wake the ui task at once (it only looks every 100 ms then):
 * the keys' wake-up level interrupt notifies it. The interrupt switches itself off (level type would keep
 * firing while held) and the ui task switches it on again once the keys are released. */
static volatile bool s_key_irq_on;
static void key_isr(void *arg)
{
    for (int k = 0; k < 3; k++) gpio_intr_disable(s_key_gpio[k]);
    s_key_irq_on = false;
    BaseType_t hp = pdFALSE;
    if (s_ui_task_h) vTaskNotifyGiveFromISR(s_ui_task_h, &hp);
    if (s_emu_task_h) vTaskNotifyGiveFromISR(s_emu_task_h, &hp);
    portYIELD_FROM_ISR(hp);
}
static void key_irq(bool on)
{
    if (on == s_key_irq_on) return;
    s_key_irq_on = on;
    for (int k = 0; k < 3; k++) { if (on) gpio_intr_enable(s_key_gpio[k]); else gpio_intr_disable(s_key_gpio[k]); }
}

/* MENU SLEEP (2026-11-22): in the launcher menus (no game running) the screen switches off after
 * MENU_SLEEP_S without a key, and the chip light-sleeps like when a pet sleeps. Any key wakes it; that
 * press only wakes (it is not passed on to the menu). Done inside keys_poll, which every menu calls. */
#define MENU_SLEEP_S 60                         /* owner 2026-11-23: was 180 */
static void audio_power(bool on);
/* Menu battery drain (player report 2026-12-22, ~6 %/h asleep in the menu): log which power locks are held
 * (anything but the expected ones keeps the chip out of light sleep) and, on wake, how the time was spent. */
static void menu_sleep_report(const PmStats *p0, bool woke, int64_t t0)
{
    PmStats p; if (!pm_stats_read(&p) || !s_pm_dump) return;
    char held[200] = ""; size_t n = 0;
    for (const char *l = s_pm_dump; l && *l; ) {
        const char *nl = strchr(l, '\n');
        char name[32], type[32]; int arg, active;
        if (sscanf(l, "%31s %31s %d %d", name, type, &arg, &active) == 4 && active > 0 && n < sizeof held - 40)
            n += snprintf(held + n, sizeof held - n, "%s%s(%s)", n ? " " : "", name, type);
        l = nl ? nl + 1 : NULL;
    }
    char line[360];
    if (woke && p0) {
        long long d[4], tot = 0;
        for (int k = 0; k < 4; k++) { d[k] = p.t[k] - p0->t[k]; tot += d[k]; }
        if (tot <= 0) tot = 1;
        snprintf(line, sizeof line, "Menu sleep %lld s: light sleep %lld%%, idle80 %lld%%, apbmax %lld%%, cpu240 %lld%% | sleeps %ld refused %ld | on battery %d | locks held now: %s",
                 (esp_timer_get_time() - t0) / 1000000, d[0] * 100 / tot, d[1] * 100 / tot, d[2] * 100 / tot, d[3] * 100 / tot,
                 p.cnt - p0->cnt, p.rej - p0->rej, s_awake_released ? 1 : 0, n ? held : "none");
    } else
        snprintf(line, sizeof line, "Menu sleep 20 s in: on battery %d, locks held: %s", s_awake_released ? 1 : 0, n ? held : "none");
    ESP_LOGI(TAG, "%s", line);
#if TL_DEVLOG
    FILE *g = fopen("/sdcard/logs/menusleep.txt", "a");   /* unplugged runs: printed at start-up (MENUSLEEP) */
    if (g) { rtc_time_t t; bool lost; if (!rtc_read(&t, &lost)) memset(&t, 0, sizeof t);
             fprintf(g, "%04d-%02d-%02d %02d:%02d %s\n", t.year, t.month, t.day, t.hour, t.minute, line); fclose(g); }
#endif
}
static void menu_sleep(void)
{
    ESP_LOGI(TAG, "Menu idle %d s: screen off, sleeping until a key", MENU_SLEEP_S);
    bsp_display_brightness_set(0);
    low_power(true);                               /* pauses LVGL, allows light sleep */
    bool ui_held = s_pm_on[2];
    pm_hold(s_pm_ui, false);
    panel_sleep();
    s_menu_asleep = true;                          /* (before the speaker goes off: the audio task must not switch it on again) */
    vTaskDelay(pdMS_TO_TICKS(30));
    audio_power(false);
    int base[3];                                   /* wake on a CHANGE from the levels now (a key that reads as */
    for (int k = 0; k < 3; k++) {                  /* held must not wake it straight away) */
        base[k] = gpio_get_level(s_key_gpio[k]);
        gpio_wakeup_enable(s_key_gpio[k], base[k] ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
    }
    PmStats pm0; bool pm0_ok = pm_stats_read(&pm0);   /* 2026-12-22: what the board did while asleep in the menu */
    const int64_t t_sleep0 = esp_timer_get_time();
    bool locks_logged = false;
    while (1) {                                    /* wait for any key (GPIO interrupt wakes the task) */
        key_irq(true);
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        if (!locks_logged && esp_timer_get_time() - t_sleep0 > 20000000) { locks_logged = true; menu_sleep_report(NULL, false, t_sleep0); }
        bool any = false;
        for (int k = 0; k < 3; k++) if (gpio_get_level(s_key_gpio[k]) != base[k]) any = true;
        if (any) break;
    }
    key_irq(false);
    s_menu_asleep = false;
    menu_sleep_report(pm0_ok ? &pm0 : NULL, true, t_sleep0);
    for (int k = 0; k < 3; k++)                    /* back to waking on a press */
        gpio_wakeup_enable(s_key_gpio[k], s_key_idle[k] ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
    if (ui_held) pm_hold(s_pm_ui, true);
    /* Draw the retained menu while the panel is still dark, then enable it.
     * The manual refresh works while LVGL's periodic task remains paused. */
    panel_wake_begin();
    s_medium_fb_valid = false;
    s_direct_strip_valid = false;
    vlcd_clock();
    vlcd_battery();
    vlcd_present();
    if (!s_vlcd_direct) {
        bsp_display_lock(-1);
        lv_refr_now(NULL);
        bsp_display_unlock();
    }
    panel_wake_end();
    low_power(false);
    /* Restore visibility only after the current page has reached the panel.
     * The brightness command is queued after any outstanding colour writes. */
    esp_err_t brightness = bsp_display_brightness_set(s_brightness);
    if (brightness != ESP_OK) {
        ESP_LOGW(TAG, "Menu wake brightness failed: %s", esp_err_to_name(brightness));
        brightness = bsp_display_brightness_set(s_brightness);
    }
    audio_power(true);
    ESP_LOGI(TAG, "Menu woke up, brightness restore: %s", esp_err_to_name(brightness));
}

/* Read the keys (call every ~10 ms). A key counts as pressed when its level differs from idle for two
 * reads in a row (debounce). Returns the keys that went down since last time. */
static uint64_t s_raw_hist;                       /* raw key readings, newest in the low 3 bits */
/* LCD 1.54 (owner 2026-12-05): the middle key (PWR) does not switch the board off by itself (it only holds the
 * power on while pressed). Holding it POWER_HOLD_S: a running game leaves (saved as usual), then TamaNest
 * releases the power latch; the board goes off when the key is let go. On USB power it stays on. */
#define POWER_HOLD_S 5
static volatile bool s_power_req;
static __attribute__((noinline, optimize("Os"))) void power_off_now(void)
{
    ESP_LOGI(TAG, "Power off (SAVE & POWER OFF, or the LCD 1.54's middle key held)");
    bsp_display_brightness_set(0);
    vTaskDelay(pdMS_TO_TICKS(200));                /* the screen goes dark first; SD files are closed in the menus */
    battery_power_off();
    vTaskDelay(pdMS_TO_TICKS(2000));
    s_power_req = false;                           /* (only reached on USB power: the board stays on) */
    bsp_display_brightness_set(s_brightness);
}

#if TL_MENUSHOT
/* README screenshots: 3 s after the last key press the menu on screen is printed over USB once: the virtual LCD's colour
 * numbers (160x160) and the full-resolution title band (ov_pixel), as hex lines. The Mac draws the PNG with the
 * base palette and LCD grid (tools/readme_shots). */
int64_t s_mshot_t;
static void menushot_poll(void)
{
    static int64_t key_t; static uint8_t kseen = 0xFF; static bool armed = true;
    const int64_t now = esp_timer_get_time();
    if (s_keys != kseen) { kseen = s_keys; key_t = now; armed = true; }   /* (the menu may animate: wait for the keys) */
    if (!armed || !s_mshot_t || now - key_t < 3000000 || now - s_mshot_t > 2000000) return;
    armed = false;
    static int n;
    const char *ot = s_ov_text; int ox = s_ov_x, oy = s_ov_y;   /* the list screens clear the title layer after drawing */
    if (!s_ov_text && s_mshot_ov) { s_ov_text = s_mshot_ov; s_ov_x = s_mshot_ox; s_ov_y = s_mshot_oy; }
    esp_log_level_set("*", ESP_LOG_WARN);         /* (a game's 3 s log lines broke into the picture's lines) */
    vTaskDelay(pdMS_TO_TICKS(50));
    printf("MSHOT BEGIN %d ov %d %d\n", ++n, s_ov_text ? 1 : 0, s_ov_y);
    for (int y = 0; y < VL; y++) {
        printf("MV %03d ", y);
        for (int x = 0; x < VL; x++) printf("%02x", s_vlcd[y * VL + x]);
        printf("\n");
        fflush(stdout); vTaskDelay(pdMS_TO_TICKS(4));   /* (the USB port drops bytes when its buffer is full) */
    }
    if (s_ov_text)
        for (int Y = s_ov_y; Y < s_ov_y + 32 && Y < SCR_H; Y++) {
            printf("MO %03d ", Y);
            for (int X = 0; X < SCR_W; X++) printf("%d", ov_pixel(X, Y));
            printf("\n");
            fflush(stdout); vTaskDelay(pdMS_TO_TICKS(6));
        }
    printf("MSHOT END %d\n", n);
    fflush(stdout);
    esp_log_level_set("*", ESP_LOG_INFO);
    s_ov_text = ot; s_ov_x = ox; s_ov_y = oy;
}
#endif
static uint8_t keys_poll(void)
{
#if TL_MENUSHOT
    menushot_poll();
#endif
    static uint8_t raw_prev;                       /* the previous raw reading (debounce) */
    static uint8_t phys_prev, phys_stable, phys_stable_prev;
    if (!s_emu_running && !s_usb_drive) {          /* menu sleep */
        static int64_t last_key;
        static uint8_t seen;                       /* only a CHANGE of the keys counts as activity, so a key that */
        int64_t now = esp_timer_get_time();        /* reads as held for any reason cannot keep the menu awake */
        if (s_keys != seen || !last_key || s_ui_poke > last_key) { seen = s_keys; last_key = now; }
        else if (now - last_key > MENU_SLEEP_S * 1000000LL) {
            menu_sleep();
            /* Unlike the manual Power > Sleep path, the active run_list stays
             * on this stack after wake. Ask it to rebuild its current page. */
            s_auto_menu_wake_redraw = true;
            uint8_t raw = 0;                       /* the waking key: held keys count as already down */
            for (int k = 0; k < 3; k++) if (gpio_get_level(s_key_gpio[k]) != s_key_idle[k]) raw |= (uint8_t)(1 << k);
            raw = key_orient(raw);
            phys_prev = phys_stable = phys_stable_prev = raw;
            uint8_t waking = 0;
            for (int k = 0; k < 3; ++k) if (raw & (1 << k))
                waking |= s_key_bind[k] == TA_DEFAULT ? (1 << k) : control_key_mask(s_key_bind[k]);
            int wake_combo = control_combo_index(raw);
            if (wake_combo >= 0) waking = s_combo_bind[wake_combo] == TA_DEFAULT ? raw : control_key_mask(s_combo_bind[wake_combo]);
            /* the keys held right now count as already down, so the waking press does nothing in the menu. (Was
             * raw | 7 = all three "held": a key's mark only cleared when that key was pressed again, so after the
             * first wake an unused key stayed "held" and the menu never slept again - owner 2026-11-23.) */
            s_keys = s_keys_prev = raw_prev = waking;
            last_key = esp_timer_get_time();
            return 0;
        }
    }
    uint8_t raw = 0;
    for (int k = 0; k < 3; k++)
        if (gpio_get_level(s_key_gpio[k]) != s_key_idle[k]) raw |= (uint8_t)(1 << k);
    raw = key_orient(raw);                         /* still A B C left to right (top to bottom on a side) */
    phys_stable_prev = phys_stable;
    phys_stable = (uint8_t)((phys_stable & ~(raw ^ phys_prev)) | (raw & phys_prev));
    phys_prev = raw;
    {   /* Keep a physical recovery path even if all three buttons were rebound to NULL or functions. */
        static int64_t all_since; static bool restored;
        if (!s_emu_running && phys_stable == 7) {
            if (!all_since) all_since = esp_timer_get_time();
            else if (!restored && esp_timer_get_time() - all_since > 4000000) {
                for (int k = 0; k < 3; k++) s_key_bind[k] = TA_DEFAULT;
                s_combo_bind[0] = TA_OFF; s_combo_bind[1] = TA_AC;
                s_combo_bind[2] = TA_OFF; s_combo_bind[3] = TA_OFF;
                nvs_handle_t h;
                if (nvs_open("settings", NVS_READWRITE, &h) == ESP_OK) {
                    for (int k = 0; k < 3; k++) {
                        char name[8]; snprintf(name, sizeof name, "pbind%d", k);
                        nvs_set_i32(h, name, s_key_bind[k]);
                    }
                    for (int k = 0; k < 4; k++) {
                        char name[8]; snprintf(name, sizeof name, "cbind%d", k);
                        nvs_set_i32(h, name, s_combo_bind[k]);
                    }
                    nvs_commit(h); nvs_close(h);
                }
                restored = true;
            }
        } else { all_since = 0; restored = false; }
    }
    uint8_t mapped = 0;
    int combo = control_combo_index(phys_stable);
    for (int k = 0; k < 3; ++k) {
        if (phys_stable & (1 << k))
            mapped |= s_key_bind[k] == TA_DEFAULT ? (1 << k) : control_key_mask(s_key_bind[k]);
        if (combo < 0 && ((phys_stable & ~phys_stable_prev) & (1 << k))) control_feature_trigger(s_key_bind[k]);
    }
    if (combo >= 0) {
        mapped = s_combo_bind[combo] == TA_DEFAULT ? phys_stable : control_key_mask(s_combo_bind[combo]);
        if (phys_stable != phys_stable_prev) control_feature_trigger(s_combo_bind[combo]);
    }
    raw = mapped | touch_control_poll();
#ifdef CONFIG_TAMANEST_BOARD_LCD154
    {   /* middle key held POWER_HOLD_S: save and switch off (once per hold) */
        static int64_t b_t0; static bool b_done;
        int64_t t = esp_timer_get_time();
        if (phys_stable == 2) {                    /* physical middle key remains the power hold after remapping */
            if (!b_t0) b_t0 = t;
            else if (!b_done && t - b_t0 > POWER_HOLD_S * 1000000LL) {
                b_done = true; s_power_req = true;
                ESP_LOGI(TAG, "Middle key held %d s: saving and switching off", POWER_HOLD_S);
            }
        } else { b_t0 = 0; b_done = false; }
        if (s_power_req && !s_emu_running && !s_usb_drive) power_off_now();
        static int64_t clk_saved;                  /* no clock chip: remember the time every 10 minutes */
        if (!clk_saved) clk_saved = t;
        else if (t - clk_saved > 600000000LL) { clk_saved = t; rtc_save_time(); }
    }
#endif
#ifndef CONFIG_TAMANEST_BOARD_LCD154
    /* (2026-12-22, owner) quick menu SAVE & POWER OFF: the game has left (saved as usual), now switch off */
    if (s_power_req && !s_emu_running && !s_usb_drive) power_off_now();
#endif
    s_raw_hist = (s_raw_hist << 3) | raw;          /* last readings, 3 bits each (developer diagnostics) */
    s_keys_prev = s_keys;
    s_keys = (uint8_t)((s_keys & ~(raw ^ raw_prev)) | (raw & raw_prev));   /* change only when 2 reads agree */
    raw_prev = raw;
#ifdef TAMANEST_UI_TRACE
    if (phys_stable != phys_stable_prev || s_keys != s_keys_prev)
        ESP_LOGI(TAG, "UI_KEY,%lld,%s,physical=%u,logical=%u,changed=%u",
                 (long long)esp_timer_get_time(),
                 s_vlcd_direct ? "direct" : s_emu_running ? "game" : "main",
                 phys_stable, s_keys, s_keys ^ s_keys_prev);
#endif
#if TL_FRAMECAPTURE
    {   static int64_t changed_at;
        static uint8_t seen = 0xff;
        static bool saved;
        static unsigned frame_no;
        int64_t now = esp_timer_get_time();
        if (s_keys != seen) { seen = s_keys; changed_at = now; saved = false; }
        if (!changed_at) changed_at = now;
        if (!saved && !s_keys && !s_emu_running && !s_usb_drive && s_sd_ok && s_fb &&
            now - changed_at >= 600000 && frame_no < 200) {
            saved = true;
            mkdir("/sdcard/framecapture", 0777);
            char path[64];
            snprintf(path, sizeof path, "/sdcard/framecapture/frame%03u.rgb565", frame_no++);
            FILE *f = fopen(path, "wb");
            if (f) {
                size_t bytes = fwrite(s_fb, sizeof(uint16_t), SCR_W * SCR_H, f);
                fclose(f);
                ESP_LOGI(TAG, "Frame capture %s: %u pixels", path, (unsigned)bytes);
            }
        }
    }
#endif
    uint8_t down = s_keys & ~s_keys_prev;
    if (down && s_emu_running && !s_vlcd_direct) {
        int64_t t = esp_timer_get_time();
        if (!s_tr_t0) { s_tr_np = s_tr_nd = s_tr_ns = 0; s_tr_behind_max = 0; s_tr_send_max = 0; s_tr_host = s_tr_exec = s_tr_g2 = s_tr_h2 = 0; s_tr_t0 = t; }
        tr_add(s_tr_press, &s_tr_np, t);
        s_tr_until = t + 1500000;
    }
    /* (per-key "keys:" log line removed 2026-11-22: suspected in the A-spam hiccups; the press trace covers it) */
    return down;
}

/* ------------------------------------------------------------------------------------------------ */
/* Audio                                                                                             */
/* ------------------------------------------------------------------------------------------------ */

/* Buzzer changes travel from the emulator (core 1) to the audio task (core 0) as timestamped events:
 * "at guest cycle C the tone became H Hz". The audio task plays them back on the guest's own clock,
 * about AUDIO_LATENCY_MS behind the emulator, so every note keeps its exact length and order even
 * though the emulator runs in bursts. If the emulator runs slower than real time, the sound plays
 * slowed down (but complete and at the right pitch). */
#define AUDIO_RATE        32000        /* (2026-12-03: 16000 -> 32000: the On's buzzer has strong sound up to ~8.5 kHz) */
#define AUDIO_CHUNK       256          /* samples per write, 8 ms */
#define AUDIO_LATENCY_MS  50
#define AUDIO_LATENCY_T18_MS 32  /* R16: short, completed chimes */
#define T18_NOTE_LOOK_MS     96  /* reserve while the first note is unfinished */
static volatile uint32_t t18_audio_starved, t18_audio_full;
#define COLOUR_NOTE_LOOK_MS 100
#define COLOUR_LATENCY_MS   100
#define MIX_LATENCY_MS       48   /* taps and short beeps */
#define MIX_LOOK_MS          96   /* reserve for an unfinished first note */
static volatile uint32_t mix_audio_starved, mix_audio_full;
static volatile bool mix_fast = true;
static volatile bool s_mix_audio;
static volatile bool s_mix_link_audio; /* set only during the M!X UART session */
static volatile bool s_wg_hybrid; /* Wonder only. The menus and BLE still belong to T18 */
/* (2026-12-06, owner: P1 presses not snappy) classics run in steady 2 ms steps and never fall behind: a short delay */
#define CLASSIC_NOTE_LOOK_MS 20
#define CLASSIC_LATENCY_MS   20
static volatile uint32_t s_t18_note_waits;
static uint64_t s_t18_grp_end;   /* guest ns where the last sound ended (a group: sounds less than 60 ms apart) */
#define T18_GROUP_GAP_NS 60000000ULL   /* chunks a sound waited for the emulator (log) */
#define TONE_Q            256          /* events in the queue (power of two) */

typedef struct { uint64_t ns; uint32_t hz; } ToneEvt;   /* at guest time ns the tone became hz */
#include "mix_tap.h"
static EXT_RAM_BSS_ATTR ToneEvt s_tone_q[TONE_Q];
/* Metadata follows the same producer/consumer protocol as the tone queue.
 * Only the emulator task reads the cartridge. The audio task copies the
 * validated cue before releasing its slot. */
typedef struct { uint16_t pitch[4]; } WgNotes;
static EXT_RAM_BSS_ATTR WgNotes s_wg_notes[TONE_Q];
static bool (*wg_score_read)(uint32_t,uint16_t *);
static volatile uint32_t wg_cues,wg_interrupted;
static uint32_t wg_attacked, wg_released;
static bool wg_armed;
/* Commit only the cue from this key edge. The DAC can consume its
 * first note on the first block after publication. No wait on video. */
static void wg_release_score(void)
{
    if (wg_armed) __atomic_store_n(&wg_released,wg_attacked,__ATOMIC_RELEASE);
    wg_armed=false;
}
static volatile uint32_t s_tone_head, s_tone_tail;   /* head: written by emulator, tail: by audio */
static uint32_t s_tone_last;                         /* emulator side: last tone pushed */
static volatile uint64_t s_pub_cycles;               /* guest time in ns reached by the emulator, published for audio */
static volatile uint32_t s_game_hz;                  /* nonzero while a game runs */
/* Guest time bookkeeping (emulator task only): guest time at the start of the current run chunk,
 * the cycle count there, and the guest clock speed (MCLK) during the chunk. */
static uint64_t s_chunk_ns0, s_chunk_c0;
static uint32_t s_chunk_hz = 1;
static inline uint64_t guest_ns_at(uint64_t cycles)
{
    return s_chunk_ns0 + (cycles - s_chunk_c0) * 1000000000ULL / s_chunk_hz;
}
static portMUX_TYPE s_pub_lock = portMUX_INITIALIZER_UNLOCKED;

static void publish_cycles(uint64_t c)
{
    portENTER_CRITICAL(&s_pub_lock); s_pub_cycles = c; portEXIT_CRITICAL(&s_pub_lock);
}
static uint64_t read_cycles(void)
{
    portENTER_CRITICAL(&s_pub_lock); uint64_t c = s_pub_cycles; portEXIT_CRITICAL(&s_pub_lock);
    return c;
}

/* Called by the core after every guest I/O write: if the buzzer tone changed, queue it. */
static void tone_hook(Emu *e)
{
    uint32_t hz = periph_tone_hz(e);
    if (hz == s_tone_last) return;
    if (s_pet_asleep && s_audio_task_h) xTaskNotifyGive(s_audio_task_h);   /* a sound while asleep: wake the audio task */
    uint32_t h = s_tone_head;
    if (h - s_tone_tail >= TONE_Q) return;           /* queue full (should not happen) */
    s_tone_q[h & (TONE_Q - 1)] = (ToneEvt){ guest_ns_at(e->cycles), hz };
    s_tone_head = h + 1;
    s_tone_last = hz;
    s_tone_hz = hz;
}

/* T18 games: the emulator task polls the tone and queues changes at its guest time (ns) */
static uint32_t s_tone_changes;                      /* (diagnostics) */
static void tone_push(uint64_t ns, uint32_t hz)
{
    if (hz == s_tone_last) return;
    s_tone_changes++;
    if (s_pet_asleep && s_audio_task_h) xTaskNotifyGive(s_audio_task_h);
    uint32_t h = s_tone_head;
    if (h - s_tone_tail >= TONE_Q) { if (s_mix_audio) mix_audio_full++; else if (s_t18) t18_audio_full++; return; }
    if (s_wg_hybrid) {
        WgNotes *notes=&s_wg_notes[h & (TONE_Q-1)];
        notes->pitch[0]=0;
        if (hz && !s_tone_last && wg_score_read && wg_score_read(hz,notes->pitch)) {
            wg_cues++;
            wg_attacked=h+1u; wg_armed=true;
        }
    }
    s_tone_q[h & (TONE_Q - 1)] = (ToneEvt){ ns, hz };
    __atomic_store_n(&s_tone_head,h+1,__ATOMIC_RELEASE);
    s_tone_last = hz;
    s_tone_hz = hz;
}

/* On M!X, pitch writes are split and the melody IRQ may restore a
 * previous pitch for less than a period before switching off. Confirm
 * a change for 1 ms of guest time, retaining its original timestamp.
 * A real rest always closes the note immediately. */
/* Each producer owns its pending pitch. Keep the start timestamp across
 * register updates. Silence cuts the previous note without a debounce. */
typedef struct { uint64_t since; uint32_t pitch; } StableNote;
static inline void stable_sample(StableNote *n,uint64_t ns,uint32_t hz)
{
    if (!hz || hz==s_tone_last) {
        n->pitch=0;
        if (!hz && s_tone_last) tone_push(ns,0);
    } else if (n->pitch!=hz) {
        n->pitch=hz;
        n->since=ns;
    } else if (ns-n->since>=1000000ULL) {
        tone_push(n->since,hz);
    }
}

/* Advance exclusively by time actually executed by the emulated CPU.
 * Never count a BLE hold, host catch-up discard or panel stall as a note. */
static inline void mix_sound_step(StableNote *note,uint64_t *ns,uint64_t elapsed,uint32_t hz)
{
    *ns+=elapsed;
    stable_sample(note,*ns,hz);
}
static void tone_reset(void)
{
    s_tone_tail = s_tone_head;
    s_tone_last = 0;
    s_tone_hz = 0;
}

static void low_power(bool on)                    /* the pet fell asleep (game LCD off) / woke up */
{
    if (on == s_pet_asleep) return;
    if (on) {
        esp_lv_adapter_pause(200);                /* also stops LVGL's 1 ms tick timer */
        s_nap_n = 0; s_nap_ms = 0;
        s_pet_asleep = true;
        /* on USB power the chip stays out of light sleep: otherwise the USB link (and the log) drops (2026-11-22) */
        s_awake_released = !battery_usb_power();
        if (s_pm_awake && s_awake_released) esp_pm_lock_release(s_pm_awake);
    } else {
        if (s_pm_awake && s_awake_released) esp_pm_lock_acquire(s_pm_awake);
        s_awake_released = false;
        s_pet_asleep = false;
        esp_lv_adapter_resume();
        ESP_LOGI(TAG, "Woke up: the emulator napped %lu times, %lu ms in total", (unsigned long)s_nap_n, (unsigned long)s_nap_ms);
    }
}

/* Power saving (2026-11-18): the speaker amplifier and the ES8311 codec are switched off after 1.5 s of
 * silence (esp_codec_dev_close: PA pin off, codec suspended, I2S stopped) and on again for the next sound
 * (~10 ms, well inside the 50 ms audio latency). */
#define AUDIO_OFF_AFTER_MS 10000                 /* in games; in the menus the speaker stays on */
static bool s_audio_open = true;                  /* opened at boot */
#define AUDIO_WAKE_MS 150                         /* codec + amplifier need this long before sound comes out (60 cut the start) */
static int64_t s_audio_on_at;                     /* when it was last switched on */
static void audio_power(bool on)
{
    if (!s_spk_dev || on == s_audio_open) return;
    if (on) {
        esp_codec_dev_sample_info_t fs = { .sample_rate = AUDIO_RATE, .channel = 1, .bits_per_sample = 16 };
        esp_codec_dev_open(s_spk_dev, &fs);
        esp_codec_dev_set_out_vol(s_spk_dev, CODEC_VOLUME);
        s_audio_on_at = esp_timer_get_time();
    } else {
        esp_codec_dev_close(s_spk_dev);
    }
    s_audio_open = on;
}

/* TamaNest 2026-12-03: the On's piezo buzzer sound. Measured from the owner's recordings of the same park visit on a
 * real Tamagotchi On and on TamaNest (same notes and timing; level differences per frequency): the buzzer barely gives
 * anything below ~1.5 kHz (-38 dB at 1.5 kHz, -50 dB at 1 kHz), -13 dB at 2.6 kHz, loudest 3.3..5 kHz, -6 dB at 7.5 kHz.
 * A tone = the square wave's odd harmonics (4/pi/k) weighted by that response, ONE level scale for all tones (so the
 * buzzer's balance stays: notes near 3.5 kHz are much louder than low beeps, as on the real toy). */
static float piezo_db(float f)
{
    if (f <= 1000.0f) return -50.0f;
    if (f < 1500.0f) return -50.0f + 12.0f * log2f(f / 1000.0f) / log2f(1.5f);
    if (f < 3300.0f) return -38.0f + 38.0f * log2f(f / 1500.0f) / log2f(2.2f);       /* ~33 dB per octave */
    if (f <= 5000.0f) return 0.0f;
    float d = -4.0f * (f - 5000.0f) / 2400.0f;                                      /* -4 dB at 7.4 kHz ... */
    float r = (f - 8100.0f) / 600.0f; d += 12.0f / (1.0f + r * r);                   /* ... and the second resonance near 8 kHz */
    if (f > 9000.0f) d -= 12.0f * log2f(f / 9000.0f);                               /* above: -12 dB per octave */
    return d;
}
/* harmonic amplitudes (1 = the square wave's full level) for a tone of hz at a sample rate */
static int piezo_harmonics(float hz, int rate, float *amp, int *kk, int max)
{
    int n = 0;
    for (int k = 1; k * hz < rate * 0.48f && n < max; k += 2) { amp[n] = (1.27324f / k) * powf(10.0f, piezo_db(k * hz) / 20.0f); kk[n] = k; n++; }
    return n;
}
/* PCM produced by the accessory core on its owner task, consumed by the existing codec task. */
static portMUX_TYPE s_accessory_audio_mux = portMUX_INITIALIZER_UNLOCKED;
static int16_t s_accessory_pcm[2048];
static unsigned s_accessory_pcm_read, s_accessory_pcm_count;
static volatile bool s_accessory_audio_active;
static volatile uint32_t s_accessory_buzzer_hz;

static void accessory_audio_reset(bool active)
{
    portENTER_CRITICAL(&s_accessory_audio_mux);
    s_accessory_pcm_read = s_accessory_pcm_count = 0;
    s_accessory_buzzer_hz = 0;
    s_accessory_audio_active = active;
    portEXIT_CRITICAL(&s_accessory_audio_mux);
}

static void accessory_audio_push(const int16_t *samples, unsigned count)
{
    portENTER_CRITICAL(&s_accessory_audio_mux);
    for (unsigned i = 0; i < count && s_accessory_pcm_count < 2048; ++i) {
        s_accessory_pcm[(s_accessory_pcm_read + s_accessory_pcm_count) % 2048] = samples[i];
        ++s_accessory_pcm_count;
    }
    portEXIT_CRITICAL(&s_accessory_audio_mux);
}

static void audio_task(void *arg)
{
    int16_t *pcm = malloc(AUDIO_CHUNK * sizeof(int16_t));
    uint64_t aclk = 0;          /* audio's position on the guest clock (ns) */
    bool started = false;
    uint32_t accessory_phase = 0;
    int32_t accessory_filtered = 0;
    static DmcPiezo dc_osc;
    uint32_t hz = 0;            /* tone being played */
    static MixTap tap;
    WgNotes score={{0}};
    uint64_t score_at=0;
    enum { WG_UNIT=AUDIO_RATE*8/1000, WG_BEAT=5*WG_UNIT, WG_LENGTH=4*WG_BEAT };
    unsigned score_pos=WG_LENGTH;
    bool score_events=false;
    uint32_t phase = 0;         /* square wave phase, 16.16 fixed point of half periods */
    int64_t last_sound = esp_timer_get_time();   /* when a sample was last not silent */

    while (1) {
        uint32_t ghz = s_game_hz;
        if (s_chime_req && s_spk_dev && (!s_emu_running || s_vlcd_direct)) {   /* menus, also the quick menu */
            /* The real device's select chime (measured from a Plus Color): C6, E6, G6, ~30 ms each. */
            s_chime_req = false;
            if (!s_audio_open) { audio_power(true); vTaskDelay(pdMS_TO_TICKS(AUDIO_WAKE_MS)); }   /* only from the quick menu now */
            last_sound = esp_timer_get_time();
            static const uint16_t notes[3] = { 1046, 1318, 1568 };
            const int per_note = AUDIO_RATE * 30 / 1000, tail = AUDIO_RATE * 40 / 1000;
            int amp = BUZZER_AMPLITUDE * s_sound / 100, n = 0;
            uint32_t ph = 0;
            (void)ph; (void)n;
            /* (2026-12-03, owner: less buzz) the square wave's odd harmonics only up to ~7 kHz (band-limited). Calculated once
             * into a buffer first: calculating while playing (double sin, no FPU for doubles) starved the speaker -> wobble */
            static int16_t *chime; static int chime_n, chime_amp = -1;
            if (!chime) chime = heap_caps_malloc((size_t)(per_note * 3 + tail) * 2, MALLOC_CAP_SPIRAM);
            if (chime && chime_amp != amp) {
                int m = 0;
                for (int k = 0; k < 3; k++)
                    for (int i = 0; i < per_note; i++) {
                        float t = (float)i / AUDIO_RATE, v = 0;
                        for (int h = 1; h * notes[k] < 7000; h += 2) v += sinf(2.0f * (float)M_PI * h * notes[k] * t) / h;
                        chime[m++] = (int16_t)(v * 1.27324f * amp * 0.85f);
                    }
                for (int i = 0; i < tail; i++) chime[m++] = 0;
                chime_n = m; chime_amp = amp;
            }
            if (chime) for (int o = 0; o < chime_n; o += AUDIO_CHUNK) esp_codec_dev_write(s_spk_dev, chime + o, (chime_n - o < AUDIO_CHUNK ? chime_n - o : AUDIO_CHUNK) * 2);
            continue;
        }
        if (s_accessory_audio_active && !s_vlcd_direct) {
            started = false;
            if (!s_spk_dev) { vTaskDelay(pdMS_TO_TICKS(8)); continue; }
            if (!s_audio_open) { audio_power(true); vTaskDelay(pdMS_TO_TICKS(AUDIO_WAKE_MS)); }
            portENTER_CRITICAL(&s_accessory_audio_mux);
            for (unsigned i = 0; i < AUDIO_CHUNK; ++i) {
                pcm[i] = 0;
                if (s_accessory_pcm_count) {
                    pcm[i] = s_accessory_pcm[s_accessory_pcm_read];
                    s_accessory_pcm_read = (s_accessory_pcm_read + 1) % 2048;
                    --s_accessory_pcm_count;
                }
            }
            portEXIT_CRITICAL(&s_accessory_audio_mux);
            uint32_t note = s_accessory_buzzer_hz;
            for (unsigned i = 0; i < AUDIO_CHUNK; ++i) {
                int32_t sample = pcm[i];
                if (note) {
                    accessory_phase += (uint32_t)(((uint64_t)note << 32) / AUDIO_RATE);
                    sample = accessory_phase & 0x80000000u ? 6000 : -6000;
                }
                if (s_accessory_tone == 1) {
                    accessory_filtered += (sample - accessory_filtered) / 4;
                    sample = accessory_filtered;
                } else if (s_accessory_tone == 2) {
                    accessory_filtered += (sample - accessory_filtered) / 2;
                    sample = (sample + accessory_filtered) / 2;
                } else accessory_filtered = sample;
                pcm[i] = (int16_t)(sample * s_sound / 100);
            }
            if (s_audio_open) esp_codec_dev_write(s_spk_dev, pcm, AUDIO_CHUNK * sizeof(int16_t));
            else vTaskDelay(pdMS_TO_TICKS(8));
            continue;
        }
        if (s_cls && cls_is_pmini() && s_emu_running && !s_vlcd_direct && pmm_audio_active()) {
            /* Pokemon mini (2026-12-13, Rurounik's design): the game's own sampled sound, made by PokeMini at 44.1 kHz,
             * turned into 32 kHz samples as the frames run (pmmini_core.c) and played from its ring here. AUDIO:
             * ORIGINAL = PokeMini's sound, FILTERED / ENHANCED = Rurounik's tone profiles from the game's timer. */
            started = false; hz = 0;
            pmm_audio_set_mode(s_audio_mode < CL_AUDIO_COUNT ? s_audio_mode : CL_AUDIO_ENHANCED);
            if (!s_spk_dev) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
            if (!s_audio_open && !pmm_audio_pending() && !s_cls_scr_on) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20)); continue; }
            if (!s_audio_open) {
                audio_power(true); last_sound = esp_timer_get_time();
                vTaskDelay(pdMS_TO_TICKS(AUDIO_WAKE_MS));
                if (!pmm_audio_active()) continue;
            }
            pmm_audio_read(pcm, AUDIO_CHUNK);
            bool loud = false;
            for (int i = 0; i < AUDIO_CHUNK; i++) { pcm[i] = (int16_t)((int32_t)pcm[i] * s_sound / 100); if (pcm[i]) loud = true; }
            const int64_t tnow = esp_timer_get_time();
            if (loud) last_sound = tnow;
            if (s_audio_open && tnow - last_sound > AUDIO_OFF_AFTER_MS * 1000LL && !pmm_audio_pending() && !s_cls_scr_on) audio_power(false);   /* (as the other classics: on while the screen is) */
            if (s_audio_open) esp_codec_dev_write(s_spk_dev, pcm, AUDIO_CHUNK * sizeof(int16_t));
            else vTaskDelay(pdMS_TO_TICKS(8));
            continue;
        }
        if (!s_spk_dev || !s_emu_running || !ghz) {
            started = false; hz = 0;
            if (dc_osc.voice) dc_osc = (DmcPiezo){0};
            if (s_menu_asleep) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000)); continue; }   /* (2026-12-22: the menu sleeps -
                                                  * the speaker stays off. Switching it straight back on here kept the I2S
                                                  * clock lock, so the board never light-slept in the menus: ~6 %/h) */
            if (!s_audio_open) audio_power(true);         /* menus: speaker stays on, so menu beeps are never cut */
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        uint64_t emu = read_cycles();                                   /* guest ns */
        const bool short_classic = s_cls;
        const bool wg_audio = s_t18 && s_wg_hybrid;
        if (!wg_audio || !started) { score_pos=WG_LENGTH; score_events=false; }
        const bool mix_guest=s_mix_audio;
        const bool link_audio=mix_guest && s_mix_link_audio;
        if (!started || !mix_guest) tap=(MixTap){0};
        else if (!link_audio) tap.match=tap.play=0;
        const bool mix_audio = mix_guest || wg_audio;
        const bool fast_audio = mix_audio || s_t18 || s_dmc_active;
        const uint32_t lat_ms = mix_audio ? MIX_LATENCY_MS : (s_t18 || s_dmc_active) ? AUDIO_LATENCY_T18_MS : short_classic ? CLASSIC_LATENCY_MS : COLOUR_LATENCY_MS;
        const uint64_t look = (uint64_t)(mix_audio ? MIX_LOOK_MS : s_dmc_active ? AUDIO_LATENCY_T18_MS : s_t18 ? T18_NOTE_LOOK_MS : short_classic ? CLASSIC_NOTE_LOOK_MS : COLOUR_NOTE_LOOK_MS) * 1000000ULL;
        uint64_t lat = (uint64_t)lat_ms * 1000000ULL;
        uint64_t chunk = (uint64_t)AUDIO_CHUNK * 1000000000ULL / AUDIO_RATE;   /* guest ns per chunk at real speed */
        if (emu < lat) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }
        uint64_t target = emu - lat;
        /* (2026-12-05, owner: the first notes of the Meets/On start-up melody were skipped or rushed: the emulator catches up in
         * a burst after loading, and a jump ahead at 0.5 s behind threw the first notes away. Meets/On catch up below by
         * skipping silences only, so they jump only when more than 3 s behind) */
        if (!started || target > aclk + 375 * chunk) { aclk = target > chunk ? target - chunk : 0; started = true; s_t18_grp_end = 0; }

        /* How much guest time this chunk covers: normally one chunk; less if the emulator is behind
         * (sound slows down with it), a little more if we are lagging (catch up gently). */
        uint64_t avail = target > aclk ? target - aclk : 0;
        uint64_t adv = avail < chunk ? avail : chunk;
        {
            /* 2026-12-03 (owner: Meets/On sounds sometimes stretched, sometimes too fast): tones always play at real
             * speed for their real length. Behind: wait (silence) rather than run ahead of the emulator; lagging:
             * catch up only by skipping silence (never inside a tone, never past a queued sound). */
            adv = avail < chunk ? avail : chunk;
            bool ingroup = score_pos<WG_LENGTH || hz != 0 || aclk < s_t18_grp_end + T18_GROUP_GAP_NS;
            if (avail > 2 * chunk && !ingroup) {
                /* (2026-12-03 v2: only a silence longer than 100 ms - melodies have ~7 ms gaps between notes, skipping
                 * them ran the notes together; the time is made up in the pause after the melody) */
                uint64_t to = target - chunk, gap = 100000000ULL;          /* skip the silence up to here ... */
                bool ok = true;
                if (s_tone_tail != s_tone_head) {
                    uint64_t ne = s_tone_q[s_tone_tail & (TONE_Q - 1)].ns;   /* ... but not past the next sound */
                    iÎmy⁄⁄$z{-ÆÈ‹j◊ùà›OõöH¬àZ[ù›
òùYàHX\ÿÿ\◊€X[ÿ LPS–◊––T‘‘TêSJN» à
YY]À”€àÿÿ][€ú»\ôHåÃà–äH
ã¬àõ‹à
[ùHH»H◊⁄⁄[ôÿ€›[ù
›Oô
H	âàHç»J  H¬à€€ú›“⁄[ô
ö»H◊⁄⁄[ôÿ]
›OôJN¬à›Où\ŸY⁄WHH¬àõ‹à
[ù»H»»ÀOõú€›Œ»   H¬àZ[ù›Ã◊N¬àYà
Y◊‹€›
◊Ÿ[]KÀÀ⁄^ô[Ÿà
JH€€ù[ùYN¬à›Où\ŸY⁄WJ Œ¬à⁄^ôW›[àH

⁄^ôW›
ZÃHç
H

⁄^ôW›
ZÃWHMäH

⁄^ôW›
ZÃWH
HÃóN¬àYà
ùYà	âà[àèHå	âà[àHÀOú€›ﬁà	âà[àHL	âà›Oõö◊”PV“Sî’
H¬à◊‹ôXY
◊Ÿ[]KÀÀùYã[äN¬à›Oö\⁄‹›Oõö
 ◊HHõùåÃäùYã[äN¬àBàBàBàúôYJùYäN¬üBù\YYà›ùX›»€€ú›“⁄[ô
öŒ»€€ú›Z[ù›
ú»⁄^ôW›[é»[ùã€›»H“õÿé¬ú›]X»õ⁄Yõÿó⁄[ú›[
õ⁄Y
òJH»“õÿà
öàHN»ãOúàH◊⁄[ú›[
◊Ÿ[]KãOöÀãOúãOõ[ã	öãOú€›
N»Bú›]X»õ⁄Yõÿó‹ô[[›ôJõ⁄Y
òJH»“õÿà
öàHN»ãOúàH◊‹ô[[›ôJ◊Ÿ[]KãOöÀãOú€›
N»BÇú›]X»õ€€ò[YWÿ\ÿ⁄ZJ€€ú›⁄\à
ú H»õ‹à
»
úŒ»   HYà

[ú⁄Y€ôY⁄\äJú»Ãà
[ú⁄Y€ôY⁄\äJú»àLçäHô]\õàò[ŸN»ô]\õàùYN»Bú›]X»õ⁄Y◊€Y\‹ÿYŸJ€€ú›⁄\à
õK€€ú›⁄\à
õäBû¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬à⁄\à\Ÿ÷ÃLéN»€úö[ùä\ŸÀ⁄^ô[Ÿà\ŸÀâ\…\…\»ãKè»àéààãè€éààäN¬à€€€\Ÿ P◊—»à»ã\ŸÀïS
N¬àô]\õé¬àBàõŸÿ€X\ä
N¬àõŸ›]JP◊—»à»äN¬àõŸ‹ôX›
ãLìHLãÕãJN¬àõŸ›^‹€X[ÿŸ[ù\äNKäN¬àYà
äHõŸ›^‹€X[ÿŸ[ù\äÃãäN¬àõŸ›^ÿŸ[ù\äLÕêŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬üBú›]X»õ€€◊ÿ\⁄◊€Ÿ
õ⁄Y
H àHôX€‹ô⁄]H‹õ€ô»⁄X⁄»›[NàY][û]ÿ^O»
ã¬û¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬à€€ú›⁄\à
ö][\÷◊O^»êQSñU–VHàãê–Sê—SàüN¬àô]\õàù[ó€\›
P◊—»à—íSHã][\ÀãJOOL¬àBàõŸÿ€X\ä
N¬àõŸ›]JP◊—»à»äN¬àõŸ‹ôX›
ããìHLãJN¬àõŸ›^‹€X[ÿŸ[ù\äMïT»íSI‘»“P“»ïSPëTàãäN¬àõŸ›^‹€X[ÿŸ[ù\äçãíT»‘ì”ë»
—ïSàHêSãSPQHãäN¬àõŸ›^‹€X[ÿŸ[ù\äŒíUSJKàQUSñU–VO»ãäN¬àõŸ›^ÿŸ[ù\äLÕêéñQT»Œìì»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬à⁄[H
JH¬à[ù»HŸ^\◊‹€

N¬àYà
»	àäHô]\õàùYN¬àYà
»	à
Hô]\õàò[ŸN¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBüBú›]X»õ⁄Y◊›ÿZ]‹ÿ‹ôY[ä€€ú›⁄\à
õJBû¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬àõŸÿ€X\ä
N»Ÿ][ô‹◊Ÿ‹öY‹›\ù
P◊—»à»äN¬à⁄\àXô[ÕN»‹öYŸö]Ÿ[\⁄\ Xô[KJN¬à‹öY›^
Xô[Mãéãçãò[ŸJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»Ÿ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
ïS
N¬àô]\õé¬àBàõŸÿ€X\ä
N»õŸ›]JP◊—»à»äN»õŸ‹ôX›
ãLìHLãçJN»õŸ›^‹€X[ÿŸ[ù\äNKäN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬üBÇã à€ôHõ€\éà›Xôõ€\úÀ[àö[\»
ò[YK›‹ôK›]JKàåçãLLãLL»
H^Y\à⁄]L
»	‹»][\ NàHõ€\à\¬à
à\›Yõ›Y⁄ò]ú»
⁄^ô\»[ô]\»€€YH⁄]H\›[ô KS›Xôõ€\ú»ö\ú›
ôYõ‹ôKôXY\à›‹Y]åà
à[ùöY\À€»õ€\ú»Yù\à[Hô]ô\à⁄›ŸY
K[ô⁄]XX⁄ö[H€»\»ô[Y[Xô\ôY[à—ã‹ÿ]ô\ÀŸ◊⁄[ô^òö[Çà
à
ûH]⁄^ôH[ô]JK€»€õHô]»‹à⁄[ôŸYö[\»\ôH‹[ôYYÿZ[ãà
ã¬àŸYö[ôH◊”PV—SïLàŸYö[ôH◊”êSQH à
åçãLLãLåJH⁄€Hö[Hò[Y\»
HY⁄Y⁄Yõ›»€Y\»[JH
ã¬ù\YYà›ùX›»⁄\àõò[YVÕçN»⁄\àò[YV—◊”êSQWN»õ€€\é»õ€€Ÿ»[ù⁄[ô»Z[ùÃó›\⁄»Z[ù››]N»H—[ù» àŸà‹õ€ô»⁄X⁄»›[H
ã¬ô[ù[H»◊”ëUÀ◊–QQ◊—ïS◊”ì‘’‘ëK◊–êQN¬ú›]X»—[ù
ú◊Ÿ[ù¬ú›]X»[ù◊Ÿ[ù€é¬Çù\YYà›ùX›»Z[ùÃó›Ÿ^K⁄^ôK⁄[ã\⁄»[ùMó›⁄[ô»Z[ù››]KõY‹Œ»⁄\àò[YV—◊”êSQWN»H“Y» àõY‹ŒàHŸàõ›H»ö[H
ã¬àŸYö[ôH◊“Q”PVMÇàŸYö[ôH◊“Q‘Uã‹Ÿÿ\ô‹ÿ]ô\ÀŸ◊⁄[ô^òö[àÇú›]X»“Y
ú◊ŸY¬ú›]X»[ù◊ŸY€é¬ú›]X»õ€€◊ŸYŸ\ùN¬ú›]X»õ⁄Y◊⁄Y€ÿY
õ⁄Y
Bû¬àYà
\◊ŸY
H◊ŸYHX\ÿÿ\◊€X[ÿ ⁄^ô[Ÿä“Y
H
à◊“Q”PVPS–◊––T‘‘TêSJN¬à◊ŸY€àH»◊ŸYŸ\ùHHò[ŸN¬àYà
\◊ŸY
Hô]\õé¬àíSH
ôàHõ‹[ä◊“Q‘UúòàäN¬àYà
YäHô]\õé¬à⁄\àY÷ŒN»Z[ùÃó›àHﬁàH¬àYà
úôXY
YÀKäHOH	âà[Y[X€\
YÀïë“VHã
H	âàúôXY
	úﬁãKäHOHH	âàﬁàOH⁄^ô[Ÿä“Y
Bà	âàúôXY
	õãKäHOHH	âààH◊“Q”PV	âàúôXY
◊ŸY⁄^ô[Ÿä“Y
KãäHOHäH◊ŸY€àH
[ù
[é¬àò€‹ŸJäN¬üBú›]X»õ⁄Y◊⁄Y‹ÿ]ôJõ⁄Y
Bû¬àYà
\◊ŸY\◊ŸYŸ\ùJHô]\õé¬àZŸ\äã‹Ÿÿ\ô‹ÿ]ô\»ãÕÕ N¬àíSH
ôàHõ‹[ä◊“Q‘Uãù\ãùÿàäN¬àYà
YäHô]\õé¬àZ[ùÃó›ﬁàH⁄^ô[Ÿä“Y
KàH
Z[ùÃó›
\◊ŸY€é¬àõ€€⁄»Hù‹ö]Jïë“VHãKäHOH	âàù‹ö]J	úﬁãKäHOHH	âàù‹ö]J	õãKäHOHBà	âàù‹ö]J◊ŸY⁄^ô[Ÿä“Y
KãäHOHé¬à⁄»Hò€‹ŸJäHOH	âà⁄Œ¬àYà
⁄ H»ô[[›ôJ◊“Q‘U
N»⁄»Hô[ò[YJ◊“Q‘Uãù\ã◊“Q‘U
HOH»BàYà
⁄ H◊ŸYŸ\ùHHò[ŸN»[ŸHô[[›ôJ◊“Q‘Uãù\äN¬üBú›]X»õ⁄Y◊⁄YŸúôYJõ⁄Y
H»◊⁄Y‹ÿ]ôJ
N»úôYJ◊ŸY
N»◊ŸYHïS»◊ŸY€àH»Bú›]X»“Y
ô◊⁄YŸö[ô
Z[ùÃó›Ÿ^JBû¬àõ‹à
[ùHH»◊ŸY	âàH◊ŸY€é»J  HYà
◊ŸY⁄WKöŸ^HOHŸ^JHô]\õà	ú◊ŸY⁄WN¬àô]\õàïS¬üBú›]X»“Y
ô◊⁄YÿY
Z[ùÃó›Ÿ^JBû¬àYà
\◊ŸY
Hô]\õàïS¬à“Y
ûH◊⁄YŸö[ô
Ÿ^JN¬àYà
^
H»Yà
◊ŸY€àèH◊“Q”PV
H◊ŸY€àH» àù[à›\ù›ô\à
]€õHÿ]ô\»[YJH
ã¬àH	ú◊ŸY‹◊ŸY€ä ◊N»BàY[\Ÿ]
⁄^ô[Ÿà
û
N»OöŸ^HHŸ^N»◊ŸYŸ\ùHHùYN¬àô]\õà¬üBÇù\YYà›ùX›»⁄\àò[YVÕçN»Z[ùÃó›⁄^ôK⁄[é»õ€€\é»H‘ò]Œ¬ú›]X»[ù◊€\›‹ò] €€ú›⁄\à
ô\ã‘ò]»
õ›][ùX^õ€€
ò›]
H àHõ€\â‹»[ùöY\»
Y[à€ô\»Yù›]
H
ã¬û¬à[ùàH»
ò›]Hò[ŸN¬à€€ú›⁄^ôW›[H›õ[äî‘‘—”S’Sï‘“Sï
N¬àñUHHú‹‹Ÿÿ\ô»ôóŸ\⁄⁄[◊ŸŸ]‹ùóÿÿ\ô
ú‹‹Ÿÿ\ô
Hàëé¬à›]X»V‘êSW–î‘◊–Uàëó—Tàô¬à›]X»V‘êSW–î‘◊–UàíSSëì»öN¬à⁄\àúÃåN¬àYà
OHëà	âà\›õò€\
\ãî‘‘—”S’Sï‘“Sï[
JH¬à€úö[ùäú⁄^ô[Ÿàúâ]Nâ\»ã
[ú⁄Y€ôY
\\à
»[
N¬àYà
ó€‹[ô\ä	ôôú
HOHîó”“ H¬à⁄[H
ó‹ôXY\ä	ôô	ôöJHOHîó”“»	âàöKôõò[YVÃJH¬àYà
öKôõò[YVÃHOH	Àâ»öKôõò[YVÃHOH	◊…»
öKôò]öXà	à
SW“QSW‘÷T JJH€€ù[ùYN» àY[ã‘ëPQSQH
ã¬àYà
›õ[äöKôõò[YJHèH⁄^ô[Ÿà›]ÃKõò[YJH€€ù[ùYN¬àYà
àèHX^
H»
ò›]HùYN»úôXZŒ»Bà‘ò]»
úàH	õ›]€ä ◊N¬à€úö[ùäãOõò[YK⁄^ô[ŸàãOõò[YKâ\»ãöKôõò[YJN¬àãOô\àH
öKôò]öXà	àSW—TäHOH¬àãOú⁄^ôHH
Z[ùÃó›
YöKôú⁄^ôN»ãOù⁄[àH
Z[ùÃó›
YöKôô]HMàöKôù[YN¬àBàóÿ€‹ŸY\ä	ôô
N¬àô]\õàé¬àBàBàTà
ôH‹[ô\ä\äN» à
õ›õ›Y⁄ò]úŒàõ»⁄^ô\ÀŸ]\À€»õ»[ô^
H
ã¬àYà
Y
Hô]\õà¬à›ùX›\ô[ù
ô[ù¬à⁄[H

[ùHôXY\ä
JJH¬àYà
[ùOô€ò[YVÃHOH	Àâ»[ùOô€ò[YVÃHOH	◊…»›õ[ä[ùOô€ò[YJHèH⁄^ô[Ÿà›]ÃKõò[YJH€€ù[ùYN¬àYà
àèHX^
H»
ò›]HùYN»úôXZŒ»Bà‘ò]»
úàH	õ›]€ä ◊N¬à€úö[ùäãOõò[YK⁄^ô[ŸàãOõò[YKâ\»ã[ùOô€ò[YJN¬àãOô\àH[ùOô›\HOH—Té»ãOú⁄^ôHHãOù⁄[àH¬àBà€‹ŸY\ä
N¬àô]\õàé¬üBú›]X»Z[ùÃó›◊Ÿ⁄Y €€ú›—]öXŸH
ô
H àH[ô^Ÿ^\»Z^[àHÿ[YH
]à\ H
ã¬û¬àô]\õà
◊⁄⁄[ôÿ]

H»◊⁄⁄[ôÿ]

KOòò\ŸHà
H
àÃ]H
»
Z[ùÃó›
Y◊⁄⁄[ôÿ€›[ù

H
à›H
»
◊›N»]HàJN¬üBú›]X»õ€€◊Ÿ◊€õ€Y[N» à
åçãLLãLåJHH\›õ€\àôXYõ›[ôõ»Y[[‹ûH»€‹ö»⁄]
ã¬ú›]X»õ⁄Y◊‹ôXYŸ\ä€€ú›—]öXŸH
ô€€ú›⁄\à
ô\äBû¬à◊Ÿ[ù€àH»◊Ÿ◊€õ€Y[HHò[ŸN¬à‘ò]»
úò]»HX\ÿÿ\◊€X[ÿ ⁄^ô[Ÿä‘ò] H
à◊”PV—SïPS–◊––T‘‘TêSJN¬àYà
\ò] H»◊Ÿ◊€õ€Y[HHùYN»T‘”—’ QÀëŒàõ»Y[[‹ûH»ôXY	\»
‘êSHúôYH	]H–äHã\ã
[ú⁄Y€ôY
JX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T‘‘TêSJH»Lç
JN»ô]\õé»Bàõ€€›]¬à€€ú›[ùúàH◊€\›‹ò] \ãò]À◊”PV—Sï	ò›]
N¬àYà
›]
HT‘”—’ QÀëŒà	\»\»[‹ôH[à	Y[ùöY\»H€õHHö\ú›	Y\ôH\›Yã\ã◊”PV—Sï◊”PV—Sï
N¬àõ‹à
[ùHH»Húé»J  HYà
ò]÷⁄WKô\äH» àõ€\ú»ö\ú›[Ÿà[H
ã¬à—[ù
ôHH	ú◊Ÿ[ù‹◊Ÿ[ù€ä ◊N¬àY[\Ÿ]
K⁄^ô[Ÿà
ôJN¬à€úö[ùäKOôõò[YK⁄^ô[ŸàKOôõò[YKâ\»ãò]÷⁄WKõò[YJN¬àKOô\àHùYN¬à€úö[ùäKOõò[YK⁄^ô[ŸàKOõò[YKâ\»ãò[YWÿ\ÿ⁄ZJò]÷⁄WKõò[YJH»ò]÷⁄WKõò[YHàëì”TàäN¬àBà[ùôö[\»HúôXYHŸ»H¬àõ‹à
[ùHH»Húé»J  HYà
\ò]÷⁄WKô\äHŸ  Œ¬à€€ú›Z[ùÃó›⁄Y»H◊Ÿ⁄Y 
N¬à[ùç›‹⁄›€àH\‹›[Y\óŸŸ]›[YJ
N¬àõ‹à
[ùHH»Húé»J  H¬àYà
ò]÷⁄WKô\äH€€ù[ùYN¬àôö[\  Œ¬à⁄\à]ÃNLóN»€úö[ùä]⁄^ô[Ÿà]â\À…\»ã\ãò]÷⁄WKõò[YJN¬à€€ú›Z[ùÃó›Ÿ^HHõùåÃä
€€ú›Z[ù›
ä\]›õ[ä]
JHà⁄YŒ¬à—[ù
ôHH	ú◊Ÿ[ù‹◊Ÿ[ù€óN¬àY[\Ÿ]
K⁄^ô[Ÿà
ôJN¬à€úö[ùäKOôõò[YK⁄^ô[ŸàKOôõò[YKâ\»ãò]÷⁄WKõò[YJN¬à“Y
ûHò]÷⁄WKù⁄[à»◊⁄YŸö[ô
Ÿ^JHàïS¬àYà
	âàOú⁄^ôHOHò]÷⁄WKú⁄^ôH	âàOù⁄[àOHò]÷⁄WKù⁄[äH» à€õ›€à[ô[ò⁄[ôŸY
ã¬àYà
OôõY‹»	àäH€€ù[ùYN¬à€úö[ùäKOõò[YK⁄^ô[ŸàKOõò[YKâ\»ãOõò[YJN¬àKOõŸH
OôõY‹»	àJHOH»KOö⁄[ôHOö⁄[ô»KOö\⁄HOö\⁄»KOú›]HHOú›]N¬à◊Ÿ[ù€ä Œ¬à€€ù[ùYN¬àBàYà
\‹›[Y\óŸŸ]›[YJ
HH‹⁄›€àà
H» àHö\ú›ôXYŸàHöY»õ€\àZŸ\»H⁄[H
ã¬à⁄\àÕN»€úö[ùä⁄^ô[ŸàîëPQSë»íSTÀããà	Y…Yãôö[\ÀŸ N¬à◊›ÿZ]‹ÿ‹ôY[ä
N»‹⁄›€àH\‹›[Y\óŸŸ]›[YJ
N¬àBàúôXY
 Œ¬à⁄\àõVÕçN»€úö[ùäõK⁄^ô[ŸàõKâ\»ãò]÷⁄WKõò[YJN¬à⁄\à
ô›H›úò⁄äõK	Àâ N»Yà
›
H
ô›H¬àZ[ù›
ú»⁄^ôW›[é»€€ú›⁄\à
ù⁄N¬àõ€€ŸHò[ŸN¬àYà
◊Ÿ^òX›
]	ú	õ[ã	ù⁄JJH¬à àHôX€‹ô⁄‹ŸH⁄X⁄»›[HŸ\»õ›Y\
Ÿù[àHò[ã[XYH»[ôYY]Y][JNà\›Y⁄]HàHà[ôà
àYY€õHYù\à\⁄⁄[ôŒ»[û][ô»[ŸH
X›\ô\Àõ›\ H›^\»Y[à
ã¬àYà
›ò€\
⁄KëSPQ—QíSHäHOH◊Ÿ^òX›ä]	ú	õ[ã	ù⁄KùYJJH¬àYà
ò]÷⁄WKù⁄[à	âà›ò€\
⁄Kì’U—àQSS‘ñHäH	âà›ò€\
⁄KîëPQTîì‘àäH	âà›ò€\
⁄Kê–Sìì’‘SàäJH¬à“Y
ûHH◊⁄YÿY
Ÿ^JN»Yà
JH»KOú⁄^ôHHò]÷⁄WKú⁄^ôN»KOù⁄[àHò]÷⁄WKù⁄[é»KOôõY‹»Hé»BàBà€€ù[ùYN¬àBàŸHùYN¬àT‘”—’ QÀëŒà	\ŒàHôX€‹ô	‹»⁄X⁄»›[H\»‹õ€ô»
ò[ã[XYO HHYY€õHYà⁄‹Ÿ[àã]
N¬àBàYà
◊›N
H»⁄\à€ñÃÃóN»Yà
◊€ò[YW›N
[ã€ã⁄^ô[Ÿà€äJH€úö[ùäõK⁄^ô[ŸàõKâ\»ã€äN»BàYà
[ò[YWÿ\ÿ⁄ZJõJH[õVÃJH»◊€ò[YJ[ãõK⁄^ô[ŸàõJN»Yà
[õVÃJH€úö[ùäõK⁄^ô[ŸàõKë»	Yãôö[\ N»Bà€úö[ùäKOõò[YK⁄^ô[ŸàKOõò[YKâ\»ãõJN¬àKOõŸHŸ¬à€€ú›⁄\à
õXô[¬à◊‹õ›]J[ã	ôKOö⁄[ô	õXô[
N¬àKOö\⁄HõùåÃä[äN¬à€€ú›“⁄[ô
ö»H◊⁄⁄[ô
KOö⁄[ô
N¬àKOú›]HHZ»»◊”ì‘’‘ëHà[ààÀOú€›ﬁà»◊–êQà◊”ëUŒ¬àúôYJ
N¬àYà
ò]÷⁄WKù⁄[äH¬à“Y
ûHH◊⁄YÿY
Ÿ^JN¬àYà
JH»KOú⁄^ôHHò]÷⁄WKú⁄^ôN»KOù⁄[àHò]÷⁄WKù⁄[é»KOö\⁄HKOö\⁄»KOö⁄[ôH
[ùMó›
YKOö⁄[ô»KOú›]HHKOú›]N¬àKOôõY‹»HŸ»Hà»€úö[ùäKOõò[YK⁄^ô[ŸàKOõò[YKâ\»ãKOõò[YJN»BàBà◊Ÿ[ù€ä Œ¬àBàúôYJò] N¬àYà
úôXY
H»T‘”—“JQÀëŒà	\Œà	Yö[\À	YôXY
Hô\›úõ€HH[ô^
Hã\ãôö[\ÀúôXY
N»◊⁄Y‹ÿ]ôJ
N»Bà àõ€\ú»ö\ú›[àûHò[YH
⁄[€‹ùàöY»õ€\ú H
ã¬àõ‹à
[ùÿ\H◊Ÿ[ù€à»é»ÿ\à»ÿ\œHäBàõ‹à
[ùHHÿ\»H◊Ÿ[ù€é»J  H¬à—[ùH◊Ÿ[ù⁄WN»[ùàHN¬à⁄[H
àèHÿ\
H¬à—[ù
òHH	ú◊Ÿ[ù⁄àHÿ\N¬àYà
KOô\ààô\à
KOô\àOHô\à	âà›òÿ\ŸX€\
KOõò[YKõò[YJHH
JHúôXZŒ¬à◊Ÿ[ù⁄óHH
òN»àOHÿ\¬àBà◊Ÿ[ù⁄óHH¬àBüBú›]X»õ⁄Y◊‹›]\ €€ú›—]öXŸH
ô
H àQQ»ïSúõ€H⁄]\»[ú›[Yõ›»
ã¬û¬àõ‹à
[ùHH»H◊Ÿ[ù€é»J  H¬à—[ù
ôHH	ú◊Ÿ[ù⁄WN¬àYà
KOô\àKOú›]HOH◊”ì‘’‘ëHKOú›]HOH◊–êQ
H€€ù[ùYN¬àKOú›]HH◊”ëUŒ¬àõ‹à
[ùH»◊Ÿ›Oõö»
  HYà
◊Ÿ›Oö\⁄⁄HOHKOö\⁄
HKOú›]HH◊–QQ¬àYà
KOú›]HOH◊”ëU Bàõ‹à
[ù»H»»◊⁄⁄[ôÿ€›[ù

N»   BàYà
◊⁄⁄[ôÿ]
 KOö⁄[ôOHKOö⁄[ô	âàKOö⁄[ôOHL»	âà◊Ÿ›Où\ŸY⁄◊HèH◊⁄⁄[ôÿ]
 KOõú€› BàKOú›]HH◊—ïS» à
YY]»»€àõ€€NàHô]»€ôHô\XŸ\»H€€ôJH
ã¬àBüBú›]X»[ù◊⁄[ú›[Ÿ[ù
€€ú›—]öXŸH
ô€€ú›⁄\à
ô\ã—[ù
ôJBû¬à⁄\à]ÃNLóN»€úö[ùä]⁄^ô[Ÿà]â\À…\»ã\ãKOôõò[YJN¬àZ[ù›
ú»⁄^ôW›[é»€€ú›⁄\à
ù⁄N¬àYà
◊Ÿ^òX›ä]	ú	õ[ã	ù⁄KKOõŸ
JH»KOú›]HH◊–êQ»ô]\õàLé»Bà“õÿààH»ö»H◊⁄⁄[ô
KOö⁄[ô
KúHõ[àH[ãúàHLàN¬àYà
ãö H[]Wÿÿ[
õÿó⁄[ú›[	öäN¬àúôYJ
N¬àT‘”—“JQÀëŒà	\»Oà	\»€›	Yà	Yã]ãö»»ãöÀOõXô[àè»ããú€›ãúäN¬àô]\õàãúé¬üBã à»ëUíQU‘»
åçãLLãLN\ÿ€‹ôô\]Y\›
Nà[‹›»ö[\»\ôHH€X[îQ»ŸàH][H
çãåLé^[ H⁄]Bà
à][I‹»ôX€‹ôYù\à]»YY]À”€àõ€€\»€€YH⁄]Húô»ŸàHÿ[YHò[YKà⁄›€à]HYùŸàHQîì”H—õ›‹Àà
àôXY⁄[àHõ›»ö\ú›⁄›‹»
Hõ€\àÿ[à€[ôôY»Ÿàö[\ KŸ\[àHô]»€›»\àõ€\ãà
ã¬àŸYö[ôH◊‘P»ç àX›\ôHŸ[àçç[ô[^[»
ZŸHHÿ[YH\›…»] H
ã¬ã àHZ[àòX⁄Ÿ‹õ›[ô][HX›\ô\»\ôHò]€à€àOàŸYK]õ›Y⁄
åçãLLãLNåäKàÿŸ[ô\»
LéÃàÿ[\\úÀÿ[Y\Àà
àÿÿ][€ú HŸY\Z\àX›\ô\»⁄€KàHŸ^H\»⁄X⁄]ô\àŸàY[›»
Q
H‹à⁄]H
	‹ÀJ H€›ô\ú»]X\›[Çà
àŸàHX›\ôI‹»YŸH
îQ»õ\àXZŸ\»⁄[ô€H€‹õô\ú»[úô[XXõJN»[à]ô\û][ô»Ÿà]⁄[ô€€õôX›Y»HYŸBà
à€Ÿ\»
][\»ŸY\Z\úŒà^H]ôH›][ô\ Kà⁄X⁄ŸY€àH⁄€HQ	‹»[ôJ»€€X›[€úÀà
ã¬ú›]X»[ù◊⁄Ÿ^W⁄⁄[ô
Z[ùMó›JH àH⁄]KàY[›ÀôZ]\à
ã¬û¬à€€ú›[ùàH
HèàLJHÀ»H

HèàJH	àå HãàH
H	àÃJHŒ¬àYà
àèHåH	âà»èHåH	âààèHåJHô]\õàN¬àYà
àèHNH	âà»èHNH	âààH
à»»àà HHå	âàXú àH HHL
Hô]\õàé¬àô]\õà¬üBú›]X»õ⁄Y◊⁄Ÿ^Wÿô Z[ùMó›
ú[ùÀ[ù
Bû¬àYà
»èHçèHç»àäHô]\õé¬à[ù€ùÃ◊HH»KòàH¬àõ‹à
[ùH»Œ»
  H»€ùŸ◊⁄Ÿ^W⁄⁄[ô
ﬁJWJ Œ»€ùŸ◊⁄Ÿ^W⁄⁄[ô
 HJH
à»
»JWJ Œ»òà
œHé»Bàõ‹à
[ùHHN»HHN»J  H»€ùŸ◊⁄Ÿ^W⁄⁄[ô
ﬁH
à◊JWJ Œ»€ùŸ◊⁄Ÿ^W⁄⁄[ô
ﬁH
à»
»»HWJWJ Œ»òà
œHé»Bà€€ú›[ù»H€ùÃóHà€ùÃWH»ààN¬àYà
€ù⁄◊H
ààòäHô]\õé¬à€€ú›[ùÿ\H»
à
à
»à
à
»
»
N» à
XX⁄^[\»\⁄Y][‹›€òŸHûHXX⁄ôZY⁄õ›\äH
ã¬àZ[ùMó›
ú›HX\ÿÿ\◊€X[ÿ 
⁄^ôW›
Xÿ\
à⁄^ô[ŸäZ[ùMó›
KPS–◊––T‘‘TêSJN¬àYà
\›
Hô]\õé¬à[ù‹H¬àõ‹à
[ùH»Œ»
  H»›‹‹
 ◊HH
Z[ùMó›
^»›‹‹
 ◊HH
Z[ùMó›
J
HJH
à»
»
N»Bàõ‹à
[ùHHN»HHN»J  H»›‹‹
 ◊HH
Z[ùMó›
JH
à N»›‹‹
 ◊HH
Z[ùMó›
JH
à»
»»HJN»Bà⁄[H
‹à
H» àõ€Ÿö[úõ€HHYŸ\»
ã¬à€€ú›[ùHH›ÀK\‹N¬àYà
⁄WHOHU“—VH◊⁄Ÿ^W⁄⁄[ô
⁄WJHOH H€€ù[ùYN¬à⁄WHHU“—VN¬à€€ú›[ùHH	HÀHHH»Œ¬àYà
à
H›‹‹
 ◊HH
Z[ùMó›
JHHJN¬àYà
»HJH›‹‹
 ◊HH
Z[ùMó›
JH
»JN¬àYà
Hà
H›‹‹
 ◊HH
Z[ùMó›
JHH N¬àYà
HHJH›‹‹
 ◊HH
Z[ùMó›
JH
» N¬àYà
‹àÿ\H
HúôXZŒ¬àBàúôYJ›
N¬üBú›]X»õ€€◊‹ô◊ÿô\⁄YJ€€ú›⁄\à
ú]
H àHX›\ôHŸàHÿ[YHò[YHô^»Hö[H
YY]»»€àõ€€\ H
ã¬û¬à⁄\àÃåN»€úö[ùä⁄^ô[Ÿàâ\»ã]
N¬à⁄\à
ô›H›úò⁄ä	Àâ K
ú€H›úò⁄ä	À… N¬àYà
Y›
€	âà›€
JHô]\õàò[ŸN¬à[ùÀ¬à›ò‹J›ãúô»äN»Yà
[Y◊‹⁄^ôJ	ùÀ	ö
JHô]\õàùYN¬à›ò‹J›ãîë»äN»ô]\õà[Y◊‹⁄^ôJ	ùÀ	ö
N¬üBã àYY]»»€àôX€‹ô»ÿ\úûHHÿ[YI‹»›€àX›\ô\»
õ»îQ NàH€›[ù[à\àX›\ôHH[ô›⁄YZY⁄€€›\Çà
à€›[ùH€€›\ú»
ë‘çMçN»€€›\à\ôH‹ôY[àHŸYK]õ›Y⁄
H[ôXö]^[Àà^[›]úõ€H\ò[Z^›Y[»ûBà
àX[YZ\ŸH
‹òÀŸ[]Köú»NTX‹À‘LÀå
Kà][\»]ôHHŸ]]å‹àYù\àHõÿ⁄»ŸàZ\à›€à\ôN»ÿÿ][€ú¬à
àù\ù\à[à
Z\à€›]ô[ö\äK€»HôX€‹ô\»ŸX\ò⁄Yõ‹àHö\ú›Ÿ]]⁄X⁄‹»›]à‹õ‹Y»Hò]€à\ùà
ã¬ú›]X»õ€€N‹X◊ÿ]
€€ú›Z[ù›
òã⁄^ôW›ã⁄^ôW›]Z[ùMó›
õ›][ù^À[ù
ùÀ[ù
ö
Bû¬àŸYö[ôHëLMä H

ñ€◊H
Hñ  H
»WJBàYà
]
»LàäHô]\õàò[ŸN¬à€€ú›[ù€ùHëLMä]
N¬àYà
€ùH€ùàÃäHô]\õàò[ŸN¬à€€ú›⁄^ôW›H]
»é¬à€€ú›[ùàHëLMä
K»Hñ‹
»óKHñ‹
»◊KôàHñ‹
»N¬àYà
»[ôàôààMà
»à
»
⁄^ôW›
[ààäHô]\õàò[ŸN¬à€€ú›⁄^ôW›úH
⁄^ôW›
J»
à
HèàKHH
»
»à
à
⁄^ôW›
[ôé¬àYà

»à
»
⁄^ôW›
[àú
Hô]\õàò[ŸN¬à€€ú›⁄^ôW›H
»à
»àHú¬àYà
HHHà
Hô]\õàò[ŸN¬à[ùHÀLHHHLKLHHLN» àHò]€à\ù
ã¬àõ‹à
[ùHH»H»
à»J  H¬à€€ú›[ùûHHñ‹
»
HèàJWK»H
H	àJH»ûHèààûH	àMN¬à€€ú›[ùàH»ôà»ëLMä
»
»à
à Hà¬àYà
»èHôà
»OH	âààOH—L
JH€€ù[ùYN¬à€€ú›[ùHH	HÀHHH»Œ¬àYà

HH¬àYà
àJHHH¬àYà
HL
HLHN¬àYà
HàLJHLHHN¬àBàYà
H
Hô]\õàò[ŸN¬à€€ú›[ùù»HHH
»KöHLHHL
»K^Hù»àö»ù»àöÿ»H
^
»^»HJH»^Œ» à
öY»õ€€\Œà
ã¬à€€ú›[ù›»Hù»»ÿÀ⁄Hö»ÿŒ» à]ô\ûHÿÀ]^[
H
ã¬àYà
›»H⁄JHô]\õàò[ŸN¬àõ‹à
[ùHH»H⁄»J  Bàõ‹à
[ùH»›Œ»
  H¬à€€ú›[ùHH
L
»H
àÿ H
à»
»
»
àÿÀûHHñ‹
»
HèàJWK»H
H	àJH»ûHèààûH	àMN¬à€€ú›[ùàH»ôà»ëLMä
»
»à
à Hà¬à›]ﬁH
à›»
»HH
»èHôà
»OH	âààOH—L
JH»
Z[ùMó›
TU“—VBàà
Z[ùMó›
J

à	àÃJHLJH
à	à—L
H

àèàLJH	àÃJJN» à
ë‘çMçHOàë–çMçJH
ã¬àBà
ù»H›Œ»
öH⁄¬àô]\õàùYN¬à›[ôYàëLMÇüBú›]X»õ€€N‹ôX€‹ô‹X €€ú›Z[ù›
òã⁄^ôW›ãZ[ùMó›
õ›][ù^[ù
ùÀ[ù
ö
Bû¬àYà
àåLY[X€\
ãïSPQ”»ãäJHô]\õàò[ŸN¬àYà
N‹X◊ÿ]
ããå›]^À
JHô]\õàùYN¬àYà
N‹X◊ÿ]
ããåà
»
⁄^ôW›
J
ñÃåH
HñÃåWJK›]^À
JHô]\õàùYN¬à à
åçãLLãLNà	‹ÀQ[ôJ»ôX€‹ô»ÿ\úûHHÿ[YHX›\ô\ÀŸù[àúõ€HLHŸX\ò⁄Yúõ€HYù\àHXY\äH
ã¬àõ‹à
⁄^ôW›]Hå»]
»Lé»]
œHäHYà
N‹X◊ÿ]
ãã]›]^À
JHô]\õàùYN¬àô]\õàò[ŸN¬üBú›]X»õ€€◊‹ô]öY] €€ú›⁄\à
ú]Z[ùMó›
õ›][ù^[ù
ùÀ[ù
ö
H à›]à^^
ã¬û¬àõ€€⁄»Hò[ŸKôX»Hò[ŸN¬àíSH
ôàHõ‹[ä]úòàäN¬àYà
äH¬àúŸYZ ã—QR◊—Së
N»€ô»ﬁàHù[
äN»úŸYZ ã—QR◊‘—U
N¬àYà
ﬁàà
H¬àYà
ﬁààçMà
àLç
HﬁàHçMà
àLç¬àZ[ù›
òàHX\ÿÿ\◊€X[ÿ 
⁄^ôW›
\ﬁãPS–◊––T‘‘TêSJN¬àYà
à	âàúôXY
ãK
⁄^ôW›
\ﬁãäHOH
⁄^ôW›
\ﬁäH¬àYà
ñÃHOHëà	âàñÃWHOH
H»⁄»Hú◊›[Xäã
⁄^ôW›
\ﬁã›]^^À
N»Yà
⁄ H◊⁄Ÿ^Wÿô ›]
ùÀ
ö
N»Bà[ŸHYà
Y◊‹ô◊ÿô\⁄YJ]
JH»⁄»HN‹ôX€‹ô‹X ã
⁄^ôW›
\ﬁã›]^À
N»ôX»HùYN»H à
Húô»ô\⁄YH]⁄[ú H
ã¬àBàúôYJäN¬àBàò€‹ŸJäN¬àBàYà
⁄»ôX Hô]\õà⁄Œ¬à⁄\àÃåN»€úö[ùä⁄^ô[Ÿàâ\»ã]
N» àHX›\ôHŸàHÿ[YHò[YH
YY]»»€àõ€€\ H
ã¬à⁄\à
ô›H›úò⁄ä	Àâ K
ú€H›úò⁄ä	À… N¬àYà
Y›
€	âà›€
H\›òÿ\ŸX€\
›ãúô»äJHô]\õàò[ŸN¬à›ò‹J›ãúô»äN¬à[ù›À⁄¬àYà
Z[Y◊‹⁄^ôJ	ú›À	ú⁄
H›»H⁄H
H»›ò‹J›ãîë»äN»Yà
Z[Y◊‹⁄^ôJ	ú›À	ú⁄
H›»H⁄H
Hô]\õàò[ŸN»Bà[ù»H›ÀH⁄¬àYà
»à^à^
H»Yà
›»èH⁄
H»»H^»H⁄
à^»›Œ»H[ŸH»H^»»H›»
à^»⁄»HBàYà
»JH»HN¬àYà
JHHN¬àZ[ù›
ò[HX\ÿÿ\◊€X[ÿ 
⁄^ôW›
]»
àPS–◊––T‘‘TêSJN¬à⁄\à\úñÕN¬àYà
[	âà[Y◊€ÿY
À›][ïSïS\úã⁄^ô[Ÿà\úäJH¬àõ‹à
[ùHH»H»
à»J  HYà
[⁄WHLé
H›]⁄WHHU“—VN¬à
ù»HŒ»
öH»⁄»HùYN¬àBàúôYJ[
N¬àô]\õà⁄Œ¬üBàŸYö[ôH◊‘P◊‘”’»åù\YYà›ùX›»€€ú›⁄\à
ô\é»€€ú›—[ù
ô[ùŒ»[ùö\ú›»\›X»
õ»Z[ù›
ùöYY»Z[ùMó›
òùYé»[ù›€ô\ñ—◊‘P◊‘”’◊N»[ùô^»H‘X‹Œ¬ú›]X»‘X‹»
ú◊ŸX‹Œ» àHõ€\àôZ[ô»⁄›€à
XX⁄õ€\à]ô[\»]»›€äH
ã¬ú›]X»õ⁄Y◊‹X◊Ÿõä[ùY
Bû¬à‘X‹»
ò»H◊ŸX‹Œ¬àYà
X»YÀOôö\ú›ÀOùöYY⁄YHÀOô[ù÷⁄YHÀOôö\ú›Kô\äHô]\õé¬àÀOùöYY⁄YHHN¬à€€ú›[ù€›HÀOõô^¬àZ[ùMó›
úHÀOòùYà
»
⁄^ôW›
\€›
à◊‘P»
à◊‘PŒ¬à⁄\à]ÃåN»€úö[ùä]⁄^ô[Ÿà]â\À…\»ãÀOô\ãÀOô[ù÷⁄YHÀOôö\ú›Kôõò[YJN¬à[ùÀ¬àYà
Y◊‹ô]öY] ]◊‘PÀ	ùÀ	ö
JHô]\õé¬àYà
ÀOõ›€ô\ñ‹€›HèH
H»ÀOõÿÀOõ›€ô\ñ‹€›WKúHïS»ÀOùöYYÿÀOõ›€ô\ñ‹€›WHH»H à
ôXYYÿZ[àYà]⁄›‹»YÿZ[äH
ã¬àÀOõ›€ô\ñ‹€›HHY»ÀOõô^H
€›
»JH	H◊‘P◊‘”’Œ¬à[ù»H◊‘P»»
»à»»à
N» à⁄€K[ù[Xô\à⁄^ôHYà]ö]»
‹ö\‹⁄]HY[ùI‹»‹öY
H
ã¬àYà
»JH»HN¬àÀOõ⁄YHH
\›X ^»
Z[ù›
]À
Z[ù›
Z
Z[ù›
J»
à K
Z[ù›
J
à HN¬üBã àUSHQ—H
åçãLLãLN›€ô\â‹»X⁄ Nàà€àH»ö[H⁄›‹»]»X›\ôH\ôŸH
HLéÃàÿ[\\àö[»[‹›ŸÇà
àH⁄Y
H⁄]]»ò[YKÿ]Y€‹ûH[ô›]N»àY»]
⁄[à]ÿ[àôHYY
K»€Ÿ\»òX⁄Àà
ã¬àŸYö[ôH◊–íQ»Léú›]X»õ€€◊⁄][W‹YŸJ€€ú›—]öXŸH
ô€€ú›⁄\à
ô\ã€€ú›—[ù
ôK€€ú›⁄\à
ù]JBû¬à⁄\à]ÃåN»€úö[ùä]⁄^ô[Ÿà]â\À…\»ã\ãKOôõò[YJN¬àZ[ùMó›
úHX\ÿÿ\◊€X[ÿ 
⁄^ôW›
Q◊–íQ»
à◊–íQ»
àãPS–◊––T‘‘TêSJN¬à[ù»HH¬à€€ú›õ€€X»H	âà◊‹ô]öY] ]◊–íQÀ	ùÀ	ö
N¬à€€ú›“⁄[ô
ö»H◊⁄⁄[ô
KOö⁄[ô
N¬à›]X»€€ú›⁄\à
ò€€ú›’◊HH»ìëU»ãêQQãê–UQ”‘ñHïSãìì»P—Hì‘àUãëSPQ—QàN¬à⁄\àVÕKñÕN¬à€úö[ùäK⁄^ô[ŸàKâ\…\…\»ã»	âàKOú›]HOH◊–êQ	âàKOú›]HOH◊”ì‘’‘ëH»ÀOõXô[ààãà»	âàKOú›]HOH◊–êQ	âàKOú›]HOH◊”ì‘’‘ëH»àHàààã’ŸKOú›]WJN¬àñÃHH¬àYà
KOú›]HOH◊—ïS
H€úö[ùäã⁄^ô[ŸàãîëSS’ëHSàUSHTëHíTî’äN¬à[ŸHYà
KOú›]HOH◊”ì‘’‘ëJH€úö[ùäã⁄^ô[ŸàãïT»–SQHT»ì»P—Hì‘àUäN¬à[ŸHYà
KOú›]HOH◊–êQ
H€úö[ùäã⁄^ô[ŸàãïHíSHT»SPQ—Q‘à”»íQ»äN¬à[ŸHYà
KOõŸ	âàKOú›]HOH◊”ëU H€úö[ùäã⁄^ô[Ÿàãì—íSH
—ïSàêSãSPQJHäN¬à€€ú›õ€€ÿ[àHKOú›]HOH◊”ëUŒ¬à àHò[YNà€ôŸ\à[àHÿ‹ôY[àOà]€Y\»
åçãLLãLåK›€ô\éà€ô»ö[Hò[Y\ KZŸHH\›»
ã¬à€€ú›[ùù»H
[ù
\›õ[äKOõò[YJH
à›ô\àHù»àìHMà»ù»H
ìHMäHà¬à◊€X\úW›H\‹›[Y\óŸŸ]›[YJ
N¬à[ùò]€àHLN¬àõ€€YHò[ŸN¬à⁄[H
JH¬à€€ú›[ùŸôàH›ô\à»X\úW€ŸôúŸ]
›ô\äHà¬àYà
ŸôàOHò]€äH¬àò]€àHŸôé¬àõŸÿ€X\ä
N¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬àŸ][ô‹◊Ÿ‹öY‹›\ù
P◊—»àQäN¬à⁄\àò[YVÕN»‹öYŸö]Ÿ[\⁄\ ò[YKKOõò[YKJN¬à‹öY›^
ò[YKMãéãçãò[ŸJN¬à‹öY›^
KMãMMãKçãò[ŸJN¬àYà
ñÃJH‹öY›^
ãMãçKçãò[ŸJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N¬àŸ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
ÿ[è»êéêYŒêòX⁄»éàêŒêòX⁄»äN¬àH[ŸH¬àõŸ›]J]JN¬à àX›\ôH\ôXNàY[ùHããåMMHÕããéN
[ô[NãçåàLãåéM
K⁄€K[ù[Xô\à⁄^ôH⁄[à]ö]»
ã¬à€€ú›[ùU»HRHNé¬àYà
X H¬à[ù»HU»»»R»»U»»»àR»À¬àYà
»èHJH»»H»
àŒ»H
àŒ»Bà[ŸHYà
»
àRà
àU H»»HUŒ»H
àU»»Œ»H[ŸH»HR»»H»
àR»»Bà›úX◊ÿY
ÀN
»
U»H H»ãL
»
RH
H»ãÀ
N¬àH[ŸHõŸ›^‹€X[ÿŸ[ù\äçìì»P’TëHãJN¬àYà
›ô\äH»◊ÿ€\€H»◊ÿ€\‹àHìH»õŸ›^
HŸôãLKOõò[YKäN»◊ÿ€\€H»◊ÿ€\‹àHì»Bà[ŸHõŸ›^ÿŸ[ù\äLKOõò[YKäN¬àõŸ›^‹€X[ÿŸ[ù\äLLKKäN¬àYà
ñÃJHõŸ›^‹€X[ÿŸ[ù\äLåãJN¬àõŸ›^ÿŸ[ù\äLÕÿ[à»êéêQŒêêP“»ààêŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬àBàBà€€ú›Z[ù›àHŸ^\◊‹€

N¬àYà
à	à
HúôXZŒ¬àYà
à	àäH»YHÿ[é»úôXZŒ»BàYà
◊‹›Ÿ\ó‹ô\JHúôXZŒ» à
—KçMà‘à[»›⁄]⁄ŸôäH
ã¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàõŸÿ€X\ä
N» à
HX›\ôI‹»ùYôô\à€Ÿ\»õ› H
ã¬àúôYJ
N¬àô]\õàY¬üBú›]X»õ€€◊ÿúõ›‹ŸJ€€ú›—]öXŸH
ô€€ú›⁄\à
ô\ã€€ú›⁄\à
ù]JH àùYHYà€€Y][ô»ÿ\»YY
ã¬û¬à◊›ÿZ]‹ÿ‹ôY[äîëPQSë»Hì”TãããàäN¬à◊‹ôXYŸ\ä\äN¬à◊Ÿ›OôH»[]Wÿÿ[
õÿó‹›]K◊Ÿ›
N»◊‹›]\ 
N¬à à\»õ€\â‹»[ùöY\»\ôH€‹YY€»€⁄[ô»[ù»H›Xôõ€\àÿ[àô]\ŸH◊Ÿ[ù
ã¬à—[ù
ô[ù»HX\ÿÿ\◊€X[ÿ ⁄^ô[Ÿä—[ù
H
à
◊Ÿ[ù€à»◊Ÿ[ù€ààJKPS–◊––T‘‘TêSJN¬àYà
Y[ù»◊Ÿ◊€õ€Y[JH»úôYJ[ù N»◊€Y\‹ÿYŸJì’»QSS‘ñHãê”‘—H’Tà–SQHUHäN»ô]\õàò[ŸN»Bà[ùàH◊Ÿ[ù€é»Y[X‹J[ùÀ◊Ÿ[ù⁄^ô[Ÿä—[ù
H
àäN¬àõ€€⁄[ôŸYHò[ŸN¬à[ùŸ[H¬à⁄\à

úõ›‹ VÃLLóHHX\ÿÿ\◊€X[ÿ LLà
à
à
»JKPS–◊––T‘‘TêSJN¬à€€ú›⁄\à
äö][\»HX\ÿÿ\◊€X[ÿ ⁄^ô[Ÿä⁄\à
äH
à
à
»JKPS–◊––T‘‘TêSJN¬àYà
\õ›‹»Z][\ H»úôYJ[ù N»úôYJõ›‹ N»úôYJ][\ N»◊€Y\‹ÿYŸJì’»QSS‘ñHãê”‘—H’Tà–SQHUHäN»ô]\õàò[ŸN»BàYà
àOH
H»⁄\àñÕN»€úö[ùäã⁄^ô[ŸàãíSà—â\»ã\à
» N»◊€Y\‹ÿYŸJìì»»íST»ãäN»úôYJ[ù N»úôYJõ›‹ N»úôYJ][\ N»ô]\õàò[ŸN»Bà‘X‹»X‹»H»ô\àH\ãô[ù»H[ù»N» àô]öY]‹»
ŸYH◊‹X◊ŸõäH
ã¬àõ‹à
[ùHH»H◊‘P◊‘”’Œ»J  HX‹Àõ›€ô\ñ⁄WHHLN¬àX‹ÀõHX\ÿÿ\◊ÿÿ[ÿ à
»K⁄^ô[Ÿä\›X KPS–◊––T‘‘TêSJN¬àX‹ÀùöYYHX\ÿÿ\◊ÿÿ[ÿ à
»KKPS–◊––T‘‘TêSJN¬àX‹ÀòùYàHX\ÿÿ\◊€X[ÿ 
⁄^ôW›
Q◊‘P◊‘”’»
à◊‘P»
à◊‘P»
àãPS–◊––T‘‘TêSJN¬à€€ú›õ€€⁄]‹X‹»HX‹Àõ	âàX‹ÀùöYY	âàX‹ÀòùYé¬à⁄[H
JH¬à[ùõô]»Hôö[\»H¬àõ‹à
[ùHH»Hé»J  HYà
Y[ù÷⁄WKô\äH»ôö[\  Œ»Yà
[ù÷⁄WKú›]HOH◊”ëU»	âàY[ù÷⁄WKõŸ	âà[ù÷⁄WKö⁄[ôOHL Hõô]  Œ»Bà[ùHHö\ú›H¬àYà
ôö[\ H»⁄\àñŒN»€úö[ùäã⁄^ô[ŸàãâYãõô] N»\›⁄][Jõ›‹÷€WKLLãP◊‘T»àQSëU»ãäN»][\÷€WHHõ›‹÷€WN»J Œ»ö\ú›HN»Bà€€ú›õ€€ÿ\ô‹õ›‹œ[YY][W€Y[ùWÿX›]ôJ
N¬à›]X»€€ú›⁄\à
ò€€ú›’◊HH»ìëU»ãêQQãëïSããHãêêQàN¬à à
åçãLLãLN
H⁄]ô]öY]‹Œà€À[[ôHõ›‹ÀHX›\ôH]HYùHò[YK[àìëU»HQPS»à
ã¬à›]X»€€ú›⁄\à
ò€€ú›’ñ◊HH»ìëU»ãêQQãê–UQ”‘ñHïSãìì»P—Hì‘àUãëSPQ—QàN¬àõ‹à
[ùHH»Hé»J  H¬àYà
⁄]‹X‹»	âàY[ù÷⁄WKô\à	âàXÿ\ô‹õ›‹ H¬à€€ú›“⁄[ô
ö»H◊⁄⁄[ô
[ù÷⁄WKö⁄[ô
N¬à€úö[ùäõ›‹÷€WKLLãâ\◊â\…\…\…\»ã[ù÷⁄WKõò[YK’ñŸ[ù÷⁄WKú›]WK»	âà[ù÷⁄WKú›]HOH◊–êQ	âà[ù÷⁄WKú›]HOH◊”ì‘’‘ëH»àHàààãà»	âà[ù÷⁄WKú›]HOH◊–êQ	âà[ù÷⁄WKú›]HOH◊”ì‘’‘ëH»ÀOõXô[ààã[ù÷⁄WKõŸ	âà[ù÷⁄WKú›]HOH◊–êQ»à
—íSJHàààäN¬àH[ŸH¬à⁄\àõVÃNN»€úö[ùäõK⁄^ô[ŸàõKâKäú»ã[ù÷⁄WKô\à»MààLÀ[ù÷⁄WKõò[YJN¬à⁄\à›ŒN»€úö[ùä›⁄^ô[Ÿà›â\…\»ã’Ÿ[ù÷⁄WKú›]WK[ù÷⁄WKõŸ	âà[ù÷⁄WKú›]HOH◊–êQ»àHàààäN¬à\›⁄][Jõ›‹÷€WKLLãõK[ù÷⁄WKô\à»èààà›
N¬àBà][\÷€WHHõ›‹÷€WN»J Œ¬àBàYà
⁄]‹X‹»	âàôö[\»	âàXÿ\ô‹õ›‹ H¬àX‹Àôö\ú›Hö\ú›»◊ŸX‹»H	úX‹Œ¬à◊€\›‹X‹»HX‹Àõ»◊€\›‹X◊ŸõàH◊‹X◊Ÿõé»◊€\›‹X◊ŸYŸ»Hò[ŸN»◊€\›‹õ›‹»HN¬àBà[ùàHù[ó€\›‹ôYúô\⁄
]K][\ÀK	úŸ[
N¬à◊€\›‹X‹»HïS»◊€\›‹X◊ŸõàHïS»◊€\›‹X◊ŸYŸ»HùYN»◊€\›‹õ›‹»H»◊ŸX‹»HïS¬àYà
à
HúôXZŒ¬àYà
ö\ú›	âààOH
H» àQSëU»[à\»õ€\à
ã¬à[ù⁄»Hù[H¬àõ‹à
[ùHH»Hé»J  HYà
Y[ù÷⁄WKô\à	âà[ù÷⁄WKú›]HOH◊”ëU»	âàY[ù÷⁄WKõŸ	âà[ù÷⁄WKö⁄[ôOHL H» à
õ€€\ÀŸö[\Œà€ôH]H[YJH
ã¬à[ùH◊⁄[ú›[Ÿ[ù
\ã	ô[ù÷⁄WJN¬àYà
OH
H⁄  Œ»[ŸHYà
OHLJHù[
 Œ¬àBàYà
⁄ H⁄[ôŸYHùYN¬à[]Wÿÿ[
õÿó‹›]K◊Ÿ›
N¬àY[X‹J◊Ÿ[ù[ùÀ⁄^ô[Ÿä—[ù
H
àäN»◊Ÿ[ù€àHé»◊‹›]\ 
N»Y[X‹J[ùÀ◊Ÿ[ù⁄^ô[Ÿä—[ù
H
àäN¬à⁄\àVÃÃóKñÕN»€úö[ùäK⁄^ô[ŸàKâYQQàã⁄ N»€úö[ùäã⁄^ô[ŸàãâYQì’íU
–UQ”‘ñHïS
Kàãù[
N¬à◊€Y\‹ÿYŸJKù[»ààïS
N¬à€€ù[ùYN¬àBà—[ù
ôHH	ô[ù÷‹àHö\ú›N¬àYà
KOô\äH¬à⁄\à›XñÃNLóN»€úö[ùä›Xã⁄^ô[Ÿà›Xãâ\À…\»ã\ãKOôõò[YJN¬à⁄\àÃçN»€úö[ùä⁄^ô[ŸàP◊—»à	KåM»ãKOõò[YJN¬àYà
◊ÿúõ›‹ŸJ›Xã
JH⁄[ôŸYHùYN¬à[]Wÿÿ[
õÿó‹›]K◊Ÿ›
N» àH›Xôõ€\àX^H]ôHYY[ô‹»
ã¬àY[X‹J◊Ÿ[ù[ùÀ⁄^ô[Ÿä—[ù
H
àäN»◊Ÿ[ù€àHé»◊‹›]\ 
N»Y[X‹J[ùÀ◊Ÿ[ù⁄^ô[Ÿä—[ù
H
àäN¬à€€ù[ùYN¬àBà€€ú›“⁄[ô
ö»H◊⁄⁄[ô
KOö⁄[ô
N¬àYà
⁄]‹X‹ H» à
åçãLLãLN
HH][HYŸHö\ú›àà\ôHY»]
ã¬àYà
Y◊⁄][W‹YŸJ\ãK]JJH€€ù[ùYN¬àBàYà
KOú›]HOH◊”ëU H¬àYà
KOõŸ	âàY◊ÿ\⁄◊€Ÿ

JH€€ù[ùYN¬à[ùH◊⁄[ú›[Ÿ[ù
\ãJN¬àYà
OH
H⁄[ôŸYHùYN¬à[]Wÿÿ[
õÿó‹›]K◊Ÿ›
N¬àY[X‹J◊Ÿ[ù[ùÀ⁄^ô[Ÿä—[ù
H
àäN»◊Ÿ[ù€àHé»◊‹›]\ 
N»Y[X‹J[ùÀ◊Ÿ[ù⁄^ô[Ÿä—[ù
H
àäN¬à◊€Y\‹ÿYŸJOH»êQQ»ààOHLH»ìì»ì””HQïSàààOHL»»ïT»–SQHëTî“S”à—QT»ààê”’Sì’Q»ãàOHL»»íU»UST»S—U“TëH
ì’QQ
Hàà»»ÀOõXô[ààäN¬àH[ŸHYà
KOú›]HOH◊–QQ
H◊€Y\‹ÿYŸJêSëPQHQQàã»»ÀOõXô[àïS
N¬à[ŸHYà
KOú›]HOH◊—ïS
H◊€Y\‹ÿYŸJê–UQ”‘ñHïSãîëSS’ëHSàUSHíTî’àäN¬à[ŸHYà
KOú›]HOH◊”ì‘’‘ëJH◊€Y\‹ÿYŸJë»ì’’T‘ïQãïS
N¬à[ŸH◊€Y\‹ÿYŸJêêQ‘à’ëTî“VëHíSHãïS
N¬àBàúôYJ[ù N»úôYJõ›‹ N»úôYJ][\ N»úôYJX‹Àõ
N»úôYJX‹ÀùöYY
N»úôYJX‹ÀòùYäN¬àô]\õà⁄[ôŸY¬üBÇù\YYà›ùX›»€€ú›“⁄[ô
öŒ»[ùé»[ù€›÷ÃçN»⁄\àò[Y\÷ÃçVÃåN»Z[ùÃó›\⁄ÃçN¬àZ[ùMó›
úX‹Œ»[ù÷ÃçKÃçN»H–ÿ]» àX‹Œàç◊‘P»◊‘P»
YY]À”€éàúõ€HHôX€‹ô H
ã¬ú›]X»õ⁄Yõÿó€\›
õ⁄Y
û
H àHÿÿ›\YY€›»ŸàH›‹ôK⁄]ò[Y\»
ã¬û¬à–ÿ]
ò»H¬àZ[ù›ÃN¬àÀOõàH¬àZ[ù›
òùYàHX\ÿÿ\◊€X[ÿ LPS–◊––T‘‘TêSJN¬àõ‹à
[ù»H»»ÀOöÀOõú€›»	âà»ç»   H¬àYà
Y◊‹€›
◊Ÿ[]KÀOöÀÀ⁄^ô[Ÿà
JH€€ù[ùYN¬à⁄\àõVÃÃóN¬àYà
J◊›N	âà◊€ò[YW›N
⁄^ô[ŸàõK⁄^ô[ŸàõJJJH◊€ò[YJ⁄^ô[ŸàõK⁄^ô[ŸàõJN¬àYà
[õVÃJH€úö[ùäõK⁄^ô[ŸàõKíUSH	Yã»
»JN¬à€úö[ùäÀOõò[Y\÷ÿÀOõóK⁄^ô[ŸàÀOõò[Y\÷ÃKâ\»ãõJN¬à à
åçãLLãLNX›\ô\»[àH›‹ôH\› H]»\⁄\»H—ö[\…»[ô^\»][ôõ‹àYY]À”€àHX›\ôH
ã¬àÀOö\⁄ÿÀOõóHH»ÀOú÷ÿÀOõóHH¬à€€ú›⁄^ôW›[àH

⁄^ôW›
ZÃHç
H

⁄^ôW›
ZÃWHMäH

⁄^ôW›
ZÃWH
HÃóN¬àYà
ùYà	âà[àèHå	âà[àHÀOöÀOú€›ﬁà	âà[àHL
H¬à◊‹ôXY
◊Ÿ[]KÀOöÀÀùYã[äN¬àÀOö\⁄ÿÀOõóHHõùåÃäùYã[äN¬à[ùÀ¬àYà
ÀOúX‹»	âàN‹ôX€‹ô‹X ùYã[ãÀOúX‹»
»
⁄^ôW›
XÀOõà
à◊‘P»
à◊‘PÀ◊‘PÀ	ùÀ	ö
JH»ÀOú÷ÿÀOõóHHŒ»ÀOúÿÀOõóHH»BàBàÀOú€›÷ÿÀOõä ◊HHŒ¬àBàúôYJùYäN¬üBã àH—ö[\»⁄‹ŸHôX€‹ô»\ôH[ú›[Y
ûHH»[ô^à]Ÿ^HOàôX€‹ô\⁄
Kõ‹àZ\àX›\ô\ÀàHõ€\Çà
àôYH\»ÿ[ŸY€òŸH⁄[àH›‹ôH\›‹[úŒ»ö[\»ô]ô\à\›Y[àQîì”H—\ôHõ›[àH[ô^
õ»X›\ôJKà
ã¬ú›]X»[ù◊Ÿö[ôŸö[\ €€ú›—]öXŸH
ô€€ú›⁄\à
úõ€›€€ú›Z[ùÃó›
ö\⁄[ùã⁄\à

ú]
VÃåK⁄\à

õò[YJV—◊”êSQWJBû¬àõ‹à
[ùHH»Hé»J  H]⁄WVÃHHò[YV⁄WVÃHH¬à[ùõ›[ôH¬à[ù[H»SPVHMàN¬à⁄\à

úJVÃåHHX\ÿÿ\◊€X[ÿ SPV
àåPS–◊––T‘‘TêSJN¬à‘ò]»
úò]»HX\ÿÿ\◊€X[ÿ ⁄^ô[Ÿä‘ò] H
à◊”PV—SïPS–◊––T‘‘TêSJN¬àYà
\H\ò] H»úôYJJN»úôYJò] N»ô]\õà»Bà[ùZH]H¬à€úö[ùäV‹]
 ◊Kåâ\»ãõ€›
N¬à€€ú›Z[ùÃó›⁄Y»H◊Ÿ⁄Y 
N¬à⁄[H
Z]	âàõ›[ôäH¬à⁄\à\ñÃåN»€úö[ùä\ã⁄^ô[Ÿà\ãâ\»ãV‹Z
 ◊JN¬àõ€€›]¬à€€ú›[ùúàH◊€\›‹ò] \ãò]À◊”PV—Sï	ò›]
N¬àõ‹à
[ùHH»Húà	âàõ›[ôé»J  H¬à⁄\àÃåN»€úö[ùä⁄^ô[Ÿàâ\À…\»ã\ãò]÷⁄WKõò[YJN¬àYà
ò]÷⁄WKô\äH»Yà
]SPV
H€úö[ùäV‹]
 ◊Kåâ\»ã
N»€€ù[ùYN»Bà€€ú›“Y
ûH◊⁄YŸö[ô
õùåÃä
€€ú›Z[ù›
ä\›õ[ä
JHà⁄Y N¬àYà
^
OôõY‹»	àäHOú⁄^ôHOHò]÷⁄WKú⁄^ôHOù⁄[àOHò]÷⁄WKù⁄[äH€€ù[ùYN¬àõ‹à
[ù»H»»é»   HYà
\⁄⁄◊H	âà\⁄⁄◊HOHOö\⁄	âà\]⁄◊VÃJH¬à€úö[ùä]⁄◊Kåâ\»ã
N»€úö[ùäò[YV⁄◊K◊”êSQKâ\»ãOõò[YJN»õ›[ô
 Œ»úôXZŒ»H à
]»ò[YH\»Qîì”H—⁄›‹»]
H
ã¬àBàBàúôYJJN»úôYJò] N¬àô]\õàõ›[ô¬üBú›]X»õ€€◊ÿÿ]Y€‹ûJ€€ú›—]öXŸH
ô€€ú›⁄\à
úõ€›€€ú›“⁄[ô
ö H àH][\»[à€ôH›‹ôN»à⁄XŸHô[[›ô\»€ôH
ã¬û¬à[ùŸ[H\õYYHLN¬àõ€€⁄[ôŸYHò[ŸN¬à›]X»V‘êSW–î‘◊–Uà–ÿ]Œ¬à›]X»V‘êSW–î‘◊–Uà⁄\àõ›‹÷ÃçV—◊”êSQH
»N¬à›]X»V‘êSW–î‘◊–Uà\›X»ÃçN¬à àX›\ô\»
åçãLLãLN›€ô\äNàúõ€HHôX€‹ô»[\Ÿ[ô\»
]ô\ûHÿ[YI‹»ôX€‹ô»ÿ\úûHHÿ[YI‹»›€àX›\ô\ N¬à
àH—ö[HXX⁄][Hÿ[YHúõ€H⁄]ô\»]»ò[YH
\»Qîì”H—⁄›‹»]
H[ôHX›\ôHYàHôX€‹ô\»õ€ôKà
ã¬àZ[ùMó›
úX‹»HX\ÿÿ\◊€X[ÿ 
⁄^ôW›
Lç
à◊‘P»
à◊‘P»
àãPS–◊––T‘‘TêSJN» à
úõ€HHôX€‹ôŒà[ÿ[Y\ H
ã¬àZ[ùMó›
òÿX⁄HH◊›N»ïSàX\ÿÿ\◊€X[ÿ 
⁄^ôW›
Lç
à◊‘P»
à◊‘P»
àãPS–◊––T‘‘TêSJN¬àZ[ùÃó›⁄ÃçHH»N»[ù›÷ÃçHH»K⁄ÃçHH»K€àH¬à›]X»V‘êSW–î‘◊–UàZ[ùÃó›öÃçN»›]X»V‘êSW–î‘◊–Uà⁄\àõñÃçV—◊”êSQWN»[ùõõàH» àò[Y\»úõ€HH—ö[\»
ã¬àõ€€ÿ[ŸYHò[ŸN¬à⁄[H
JH¬àÀö»HŒ»ÀúX‹»HX‹Œ¬à[]Wÿÿ[
õÿó€\›	ò N¬àYà
ÀõàOH
H»◊€Y\‹ÿYŸJìì’Së»QQTëHQUàãïS
N»úôXZŒ»BàYà
ÿX⁄H	âà]ÿ[ŸY
H» à€òŸNàö[ôHö[\»[ôôXYZ\àX›\ô\»
ã¬àÿ[ŸYHùYN¬à◊›ÿZ]‹ÿ‹ôY[äîëPQSëÀããàäN¬à›]X»V‘êSW–î‘◊–Uà⁄\à]÷ÃçVÃåKò[Y\÷ÃçV—◊”êSQWN¬à◊Ÿö[ôŸö[\ õ€›Àö\⁄Àõã]Àò[Y\ N¬àõ‹à
[ùHH»HÀõé»J  HYà
ò[Y\÷⁄WVÃH	âàõõàç
H»ö€õõóHHÀö\⁄⁄WN»€úö[ùäõñ€õõóK◊”êSQKâ\»ãò[Y\÷⁄WJN»õõä Œ»Bàõ‹à
[ùHH»HÀõà	âà€àç»J  H¬à[ùÀ¬àYà
Àú÷⁄WJH€€ù[ùYN» à
HôX€‹ô	‹»›€àX›\ôH\»\ôNàõ»ôYY»ôXYHö[JH
ã¬àYà
]÷⁄WVÃH	âà◊‹ô]öY] ]÷⁄WKÿX⁄H
»
⁄^ôW›
X€à
à◊‘P»
à◊‘PÀ◊‘PÀ	ùÀ	ö
JH»⁄ÿ€óHHÀö\⁄⁄WN»›÷ÿ€óHHŒ»⁄ÿ€óHH»€ä Œ»BàBàBà€€ú›⁄\à
ö][\÷ÃçN¬àõ‹à
[ùHH»HÀõé»J  H¬à€€ú›⁄\à
õõHHÀõò[Y\÷⁄WN¬àõ‹à
[ùàH»àõõé»ä  HYà
ö⁄óHOHÀö\⁄⁄WJHõHHõñ⁄óN¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬à⁄\àXô[ÃçN»€úö[ùäXô[⁄^ô[ŸàXô[âKåN»ãõJN¬à\›⁄][Jõ›‹÷⁄WK⁄^ô[Ÿàõ›‹÷⁄WKXô[OOX\õYY»îëSS’ëO»éààäN¬àH[ŸHYà
HOH\õYY
H€úö[ùäõ›‹÷⁄WK⁄^ô[Ÿàõ›‹÷⁄WKîëSS’ëO◊êàQ–RSà»ëSS’ëHUäN¬à[ŸH€úö[ùäõ›‹÷⁄WK⁄^ô[Ÿàõ›‹÷⁄WKâ\◊àãõJN¬à][\÷⁄WHHõ›‹÷⁄WN¬à€€ú›Z[ùMó›
úHïS»[ù»HH¬àYà
X‹»	âàÀú÷⁄WJH»HX‹»
»
⁄^ôW›
ZH
à◊‘P»
à◊‘PŒ»»HÀú÷⁄WN»HÀú⁄WN»Bàõ‹à
[ùàH»\	âàà€é»ä  HYà
⁄⁄óHOHÀö\⁄⁄WJH»HÿX⁄H
»
⁄^ôW›
Zà
à◊‘P»
à◊‘PŒ»»H›÷⁄óN»H⁄⁄óN»BàYà

H»[ùÃàH◊‘P»»
»à»»à
N»Yà
ÃàJHÃàHN»⁄WHH
\›X ^»
Z[ù›
]À
Z[ù›
Z
Z[ù›
J»
àÃäK
Z[ù›
J
àÃäHN»Bà[ŸH⁄WHH
\›X ^»N¬àBàYà
Ÿ[èHÀõäHŸ[HÀõàHN¬à⁄\à]VÃçN»€úö[ùä]K⁄^ô[Ÿà]KP◊—»à	\»ãÀOõXô[
N¬àYà
[YY][W€Y[ùWÿX›]ôJ
JH»◊€\›‹X‹»H»◊€\›‹X◊ŸYŸ»Hò[ŸN»◊€\›‹õ›‹»HN»Bà[ùàHù[ó€\›‹ôYúô\⁄
]K][\ÀÀõã	úŸ[
N¬à◊€\›‹X‹»HïS»◊€\›‹X◊ŸYŸ»HùYN»◊€\›‹õ›‹»H¬àYà
à
HúôXZŒ¬àYà
\õYYOHäH»\õYYHé»€€ù[ùYN»Bà\õYYHLN¬à“õÿààH»ö»HÀú€›HÀú€›÷‹óKúàHLHN¬à[]Wÿÿ[
õÿó‹ô[[›ôK	öäN¬àYà
ãúàOH
H⁄[ôŸYHùYN¬àT‘”—“JQÀëŒàô[[›ôY	\»€›	Yà	Y
‘êSHúôYH	]H–äHãÀOõXô[Àú€›÷‹óKãúã
[ú⁄Y€ôY
JX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T‘‘TêSJH»Lç
JN¬àYà
ãúàOH
H» à
åçãLLãLåJHÿ\»⁄[[ùàH][H⁄[\H›^YY
ã¬à€€ú›õ€€Y[HHX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T‘‘TêSJHMåH
àLçN¬à◊€Y\‹ÿYŸJê”’Sì’ëSS’ëHUãY[H»ìì’Sì’Q“QSS‘ñHààïH–SQI‘»ìT“ëQïT—QäN¬àBàBàõŸÿ€X\ä
N» à
HX›\ô\…»ùYôô\ú»€»õ› H
ã¬àúôYJX‹ N»úôYJÿX⁄JN¬àô]\õà⁄[ôŸY¬üBú›]X»õ⁄Y◊€Y[ùJõ⁄Y
Bû¬à€€ú›—]öXŸH
ôH◊›N»◊Ÿ]öXŸW›N

Hà◊Ÿ]öXŸJ◊Ÿ[]JN¬à€€ú›⁄\à
ôŸH◊Ÿÿ[YWŸ\ä
N¬àYà
YYŸ
H»◊€Y\‹ÿYŸJïT»–SQHT»ì»»ãî’‘ëT»—H”ì’»—à
QU
KàäN»ô]\õé»BàYà
\◊Ÿ[ù
H◊Ÿ[ùHX\ÿÿ\◊ÿÿ[ÿ ◊”PV—Sï⁄^ô[Ÿä—[ù
KPS–◊––T‘‘TêSJN¬àYà
\◊Ÿ›
H◊Ÿ›HX\ÿÿ\◊ÿÿ[ÿ K⁄^ô[Ÿä‘›]JKPS–◊––T‘‘TêSJN¬àYà
\◊Ÿ[ù\◊Ÿ›
Hô]\õé¬à◊⁄Y€ÿY

N¬à⁄\àõ€›ÕN»€úö[ùäõ€›⁄^ô[Ÿàõ€›ã‹Ÿÿ\ôŸÀ…\»ãŸ
N¬àZŸ\äã‹Ÿÿ\ôŸ»ãÕÕ N»ZŸ\äõ€›ÕÕ N¬à[ùŸ[H¬àõ€€⁄[ôŸYHò[ŸN¬à⁄[H
JH¬à◊Ÿ›OôH»[]Wÿÿ[
õÿó‹›]K◊Ÿ›
N¬à[ùö»H◊⁄⁄[ôÿ€›[ù

N¬à›]X»V‘êSW–î‘◊–Uà⁄\àõ›‹÷ÃçWVÃçN¬à€€ú›⁄\à
ö][\÷ÃçWN¬à⁄\àñÃçN¬à\›⁄][Jõ›‹÷ÃK⁄^ô[Ÿàõ›‹÷ÃKP◊“SïêVHàQãèàäN»][\÷ÃHHõ›‹÷ÃN¬àõ‹à
[ùHH»Hö»	âàHç»J  H¬à€€ú›“⁄[ô
ö»H◊⁄⁄[ôÿ]
JN¬à€úö[ùäã⁄^ô[ŸàãâY…Yã◊Ÿ›Où\ŸY⁄WKÀOõú€› N¬à\›⁄][Jõ›‹÷⁄H
»WK⁄^ô[Ÿàõ›‹÷⁄H
»WKÀOõXô[äN¬à][\÷⁄H
»WHHõ›‹÷⁄H
»WN¬àBà◊€\›‹Ÿ\HN¬à[ùàHù[ó€\›
P◊—»à»ã][\Àö»
»KŸ[
N¬à◊€\›‹Ÿ\HLN¬àYà
à
HúôXZŒ¬àŸ[Hé¬à⁄\àÃçN»€úö[ùä⁄^ô[ŸàP◊—»àÀ…\»ãŸ
N¬àYà
àOH
H»Yà
◊ÿúõ›‹ŸJõ€›
JH⁄[ôŸYHùYN»Bà[ŸHYà
◊ÿÿ]Y€‹ûJõ€›◊⁄⁄[ôÿ]
àHJJJH⁄[ôŸYHùYN¬àBà◊⁄YŸúôYJ
N¬àúôYJ◊Ÿ[ù
N»◊Ÿ[ùHïS» à
L[ùöY\Œàõ›Ÿ\⁄[H^Z[ô H
ã¬àYà
⁄[ôŸY
H»◊›ÿZ]‹ÿ‹ôY[äî–UíSëÀããàäN»ÿ[YW‹ÿ]ôW€õ› 
N»BüBÇã àíQ’TëT»Y[ùH
åçãLLãLYù\àù\õ›[öZ…‹»€\‹⁄X—ÃåN»ôXY[ôÀ‹ô[Y[Xô\ö[ôŒàöY◊‹ôXYöY◊‹ô[Y[Xô\àXõ›ôJH
ã¬àŸYö[ôHíQ◊—íST»ù\YYà›ùX›»Z[ù›
ú»Z[ùÃó›é»HöY“õÿé¬ú›]X»õ⁄YöY◊⁄õÿäõ⁄Y
òJH»öY“õÿà
öàHN»€◊ŸöY›\ôJãOúãOõäN»Bú›]X»õ⁄YöY◊€Y\‹ÿYŸJ€€ú›⁄\à
õK€€ú›⁄\à
õäBû¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬à⁄\à\Ÿ÷ŒMóN»€úö[ùä\ŸÀ⁄^ô[Ÿà\ŸÀâ\…\…\»ãKè»àéààãè€éààäN¬à€€€\Ÿ P◊—»àíQ’TëT»ã\ŸÀïS
N»ô]\õé¬àBàõŸÿ€X\ä
N»õŸ›]JP◊—»àíQ’TëT»äN»õŸ‹ôX›
ãLìHLãÕãJN¬àõŸ›^‹€X[ÿŸ[ù\äNKäN¬àYà
äHõŸ›^‹€X[ÿŸ[ù\äÃãäN¬àõŸ›^ÿŸ[ù\äLÕêŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬üBã àHöY›\ôI‹»ù[Xô\à\»û]HMŸà]»⁄\
⁄X⁄ŸYåçãLLãLYÿZ[ú›[MH[\»ŸH]ôNà]X]⁄\»Bà
àù[Xô\ú»[àZ\àö[Hò[Y\ K€»H\›⁄›‹»H⁄\òX›\â‹»ò[YH⁄]]ô\àHö[H\»ÿ[Yà
ã¬ú›]X»€€ú›⁄\à
ôöY◊ÿ⁄\ó€ò[YJ[ùY
Bû¬à›]X»€€ú›⁄\à
ò€€ú›ñ◊HH»ïSïSïSìPSQU“HãìQSQU“Hãí’P“TU“Hãê“SPSQU“HãïíS”U“HãàîíSë”’“Hãí’Tì”PSQU“Hãî—PíTëU“Hãî”ñU“HãíP“Q”’“Hãî“SPT“SPU“HãìPR“R”»àN¬àYà
YOHëJHô]\õàëPïQ»íQ’TëHé¬àô]\õàYèH	âàY
[ù
J⁄^ô[Ÿàà»⁄^ô[ŸàñÃJH»ñ⁄YHàïS¬üBù\YYà›ùX›»⁄\àô[ŒMóN»[ùY»Z[ùÃó›⁄^ôN»HöY—ö[N¬ú›]X»[ùöY◊‹ÿÿ[óŸ\äöY—ö[H
ôôã[ùôã€€ú›⁄\à
ú›XäH àòö[àö[\»[àíQ◊—TñÀ‹›XóN»ô]\õú»Hô]»€›[ù
ã¬û¬à⁄\à\ñÃMåN»€úö[ùä\ã⁄^ô[Ÿà\ã›Xà»íQ◊—Tàã…\»ààíQ◊—Tã›XäN¬àTà
ôH‹[ô\ä\äN»›ùX›\ô[ù
ôN¬à⁄[H
	âàôàíQ◊—íST»	âà
HHôXY\ä
JHOHïS
H¬àYà
KOô€ò[YVÃHOH	Àâ»KOô€ò[YVÃHOH	◊… H€€ù[ùYN¬à⁄\àô[ŒMóK]ÃåN¬àYà
€úö[ùäô[⁄^ô[Ÿàô[›Xà»â\À…\»ààâKå…\»ã›Xà»›XàààãKOô€ò[YJHèH
[ù
\⁄^ô[Ÿàô[
H€€ù[ùYN¬à€úö[ùä]⁄^ô[Ÿà]íQ◊—Tàã…\»ãô[
N¬à›ùX››]ÿé¬àYà
›]
]	úÿäHOH
H€€ù[ùYN¬àYà
◊“T—Täÿãú›€[ŸJJH»Yà
\›XäHôàHöY◊‹ÿÿ[óŸ\äôãôãKOô€ò[YJN»€€ù[ùYN»H à
€ôH]ô[Ÿàõ€\ú H
ã¬à€€ú›⁄^ôW›H›õ[äKOô€ò[YJN¬àYà
H›òÿ\ŸX€\
KOô€ò[YH
»Hãòö[àäJH€€ù[ùYN¬àZ[ù›ÃÃóN»[ùYHLN¬àíSH
ôàHõ‹[ä]úòàäN¬àYà
à	âàúôXY
K⁄^ô[ŸàäHOH⁄^ô[Ÿà	âàÃWHOHPH	âàÃóHOHMH	âàÃM◊HOHPH	âàÃNHOHMJHYHÃMN¬àYà
äHò€‹ŸJäN¬à[ùHHôä Œ» à€‹ùYûHöY›\ôHù[Xô\ã[àò[YN»›\àö[\»\›
ã¬à⁄[H
Hà
H¬à€€ú›öY—ö[H
úH	ôôñ⁄HHWN¬à€€ú›[ùHHOöY»NNHàOöYàHY»NNHàY¬àYà
Hà
HOHà	âà›òÿ\ŸX€\
Oúô[ô[
HH
JHúôXZŒ¬àôñ⁄WHHôñ⁄HHWN»KKN¬àBà€úö[ùäôñ⁄WKúô[⁄^ô[Ÿàôñ⁄WKúô[â\»ãô[
N»ôñ⁄WKöYHY»ôñ⁄WKú⁄^ôHH
Z[ùÃó›
\ÿãú›‹⁄^ôN¬àBàYà

H€‹ŸY\ä
N¬àô]\õàôé¬üBú›]X»õ€€öY◊ÿ€€ôö\õJ€€ú›⁄\à
õõ›◊€€ã€€ú›⁄\à
õô^
H ààY\À»õ»
ã¬û¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬àõŸÿ€X\ä
N»Ÿ][ô‹◊Ÿ‹öY‹›\ù
P◊—»àíQ’TëT»äN¬à‹öY›^
îëTP—HãMãéãçãò[ŸJN¬à‹öY›^
õ›◊€€ãMãMMãKçãò[ŸJN¬à‹öY›^
ô^MãçKçãò[ŸJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»Ÿ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
êéñY\»Œìõ»äN¬à[ùŸ^N»»»Ÿ^OZŸ^\◊‹€

N»ï\⁄—[^JT◊’◊’P“‘ L
JN»H⁄[H
JŸ^IçäJN¬àô]\õà
Ÿ^IåäHOL¬àBà⁄\àÃÃóN¬à€úö[ùä⁄^ô[Ÿàâ\œ»ãô^
N¬àõŸÿ€X\ä
N»õŸ›]JP◊—»àíQ’TëT»äN»õŸ‹ôX›
ãìHLãMJN¬àõŸ›^‹€X[ÿŸ[ù\äLë»S’H–Sï»Sì–QãäN¬àõŸ›^‹€X[ÿŸ[ù\äåKõ›◊€€ãäN¬àõŸ›^‹€X[ÿŸ[ù\äÕKï»–QãäN¬àõŸ›^‹€X[ÿŸ[ù\äãäN¬àõŸ›^ÿŸ[ù\äLÕêéñQT»Œìì»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬à⁄[H
JH¬àZ[ù›»HŸ^\◊‹€

N¬àYà
»	àäHô]\õàùYN¬àYà
»	à
Hô]\õàò[ŸN¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBüBú›]X»õ⁄YöY›\ô\◊€Y[ùJõ⁄Y
Bû¬à›]X»V‘êSW–î‘◊–UàöY—ö[Hö[\÷—íQ◊—íST◊N¬à›]X»V‘êSW–î‘◊–Uà⁄\àõ›‹÷—íQ◊—íST»
»WVÃçN¬àZŸ\äã‹Ÿÿ\ôŸ»ãÕÕ N»ZŸ\äíQ◊—TãÕÕ N¬à[ùŸ[H¬à⁄[H
JH¬à€€ú›[ùôàHöY◊‹ÿÿ[óŸ\äö[\ÀïS
N¬à€€ú›[ù›H€◊ŸöY›\ôW‹›]J
N¬à€€ú›⁄\à
ö][\÷—íQ◊—íST»
»WN»[ùàH¬àYà
›
H][\÷€ä ◊HHP◊—RëP’àR—HíQ’TëH—ëàé¬à€€ú›[ùö\ú›Hé¬àõ‹à
[ùHH»Hôé»J  H¬à⁄\àõVÃåN¬à€€ú›⁄\à
ò€àHöY◊ÿ⁄\ó€ò[YJö[\÷⁄WKöY
N¬à€€ú›õ€€ù[H€à	âàö[\÷⁄WKú⁄^ôHàLçH
àLçN» à
H⁄€KX⁄\[\àëïSã\»H[\õ€\ú»ÿ^JH
ã¬à[ùÿ[YHH» à
Hÿ[YHöY›\ôH⁄XŸH[àHÿ[YH⁄[ôŸà[\àHù[Xô\äH
ã¬àõ‹à
[ù»H»»N»   BàYà
ö[\÷⁄◊KöYOHö[\÷⁄WKöY	âà
öY◊ÿ⁄\ó€ò[YJö[\÷⁄◊KöY
H	âàö[\÷⁄◊Kú⁄^ôHàLçH
àLçJHOHù[
Hÿ[YJ Œ¬àYà
€äH€úö[ùäõK⁄^ô[ŸàõKâ\…\»ã€ãù[»àïSàààäN¬à[ŸHYà
ö[\÷⁄WKöYèH
H€úö[ùäõK⁄^ô[ŸàõKëíQ’TëH	Lôãö[\÷⁄WKöY
N¬à[ŸH» àõ›HöY›\ôH[\à]»ö[Hò[YH
ã¬à€€ú›⁄\à
òàH›úò⁄äö[\÷⁄WKúô[	À… N»àHà»à
»Hàö[\÷⁄WKúô[¬à⁄^ôW›H›õ[ääHH»Yà
àM HHMŒ¬àY[X‹JõKã
N»õV€HH¬àõ‹à
⁄\à
ò»HõN»
òŒ»   H»
ò»H
⁄\ä]›\\ä
[ú⁄Y€ôY⁄\äJò N»Yà

[ú⁄Y€ôY⁄\äJò»Ãà
[ú⁄Y€ôY⁄\äJò»àLçäH
ò»H	œ…Œ»BàBàYà
ÿ[YH	âàö[\÷⁄WKöYèH
H»⁄^ôW›H›õ[äõJN»Yà
àMJHHMN»€úö[ùäõH
»⁄^ô[ŸàõHHà	Yãÿ[YH
»JN»Bà€úö[ùäõ›‹÷⁄WK⁄^ô[Ÿàõ›‹÷⁄WKâ\…\»ã›	âà\›ò€\
ö[\÷⁄WKúô[◊ŸöY◊€ò[YJH»äààààãõJN¬à][\÷€ä ◊HHõ›‹÷⁄WN¬àBàYà
[ôà	âà\›
H»öY◊€Y\‹ÿYŸJìì»íQ’TëT»QUà”‘HíQ’TëHãëST»
êíSäH»—ã—À’SPQ”À»äN»ô]\õé»Bà◊€\›‹Ÿ\H›	âàôà»HàLN¬àYà
Ÿ[èHäHŸ[H¬à[ùàHù[ó€\›
P◊—»àíQ’TëT»ã][\ÀãŸ[
N¬à◊€\›‹Ÿ\HLN¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
›	âààOH
H¬à›]X»öY“õÿàé»ãúHïS»ãõàH»[]Wÿÿ[
öY◊⁄õÿã	öäN»◊ŸöY◊€ò[YVÃHH»öY◊‹ô[Y[Xô\äïS
N¬àT‘”—“JQÀëöY›\ôHZŸ[àŸôàäN¬àöY◊€Y\‹ÿYŸJëíQ’TëHR—Sà—ëãàãïS
N¬à€€ù[ùYN¬àBà€€ú›⁄\à
ôõàHö[\÷‹àHö\ú›Kúô[¬à€€ú›⁄\à
õô^€õHHõ›‹÷‹àHö\ú›VÃHOH	 â»»õ›‹÷‹àHö\ú›H
»Hàõ›‹÷‹àHö\ú›N¬àYà
›	âà\›ò€\
õã◊ŸöY◊€ò[YJJH»öY◊€Y\‹ÿYŸJïT»íQ’TëHT»ãêSëPQH”àH÷KàäN»€€ù[ùYN»BàYà
›
H» à
›€ô\àåçãLLãL
H\⁄»ôYõ‹ôH›ÿ\[ô»öY›\ô\»
ã¬à€€ú›⁄\à
ò›\ó€õHHïH’TîëSïíQ’TëHé¬àõ‹à
[ùHH»Hôé»J  HYà
\›ò€\
ö[\÷⁄WKúô[◊ŸöY◊€ò[YJJH›\ó€õHHõ›‹÷⁄WVÃHOH	 â»»õ›‹÷⁄WH
»Hàõ›‹÷⁄WN¬àYà
YöY◊ÿ€€ôö\õJ›\ó€õKô^€õJJH€€ù[ùYN¬àBàZ[ù›
òùYé»Z[ùÃó›[é¬à€€ú›[ùHHöY◊‹ôXY
õã	òùYã	õ[äN¬àYà
JH¬àöY◊€Y\‹ÿYŸJHOHH»ïT»íSHT»ì’ààHOHà»ìì’Sì’Q“QSS‘ñHààê”’Sì’ëPQãàHOHH»êHíQ’TëHSTàààHOHà»ëì‘àT»íQ’TëKàààïHíSKàäN¬à€€ù[ùYN¬àBà›]X»öY“õÿàé»ãúHùYé»ãõàH[é¬àYà
Y[]Wÿÿ[
öY◊⁄õÿã	öäJH»úôYJùYäN»€€ù[ùYN»H à
[]Wÿÿ[õ‹»Hõÿà]ÿ]ôH\€äH
ã¬à€úö[ùä◊ŸöY◊€ò[YK⁄^ô[Ÿà◊ŸöY◊€ò[YKâ\»ãõäN¬àöY◊‹ô[Y[Xô\äõäN¬àT‘”—“JQÀëöY›\ôH	\»€⁄[ô»€à
	[Hû]\»\ŸYŸà	[JHãõã
[ú⁄Y€ôY€ô [[ã
[ú⁄Y€ôY€ô Yö[\÷‹àHö\ú›Kú⁄^ôJN¬àöY◊€Y\‹ÿYŸJëíQ’TëH”“Së»”ãàãêêP“»»H–SQKàäN¬àô]\õé¬àBüBÇã àîíQSë»Sí»
åçãLLãLLKYù\àù\õ›[öZ…‹»úöY[ô»é
NàHÿ[YHÿZ]»]]»””ìëP’ÿ‹ôY[é»⁄€‹ŸHH\ùô\ãÇà
àHÿ[YH\»[›[YX[ù⁄[H
€\‹⁄XÀŸúöY[ô◊€[öÀò N»Yù\àHY[ùHHÿ[YI‹»›€àòY[»^⁄[ôŸHù[úÀà
ã¬ú›]X»õ€€õ›‹ö]W‹ÿ]ôJõ⁄Y
H»ô]\õàÿ]ôW›‹ö]W‹€ò\
◊Ÿÿ[YWŸö[JN»Bú›]X»õ⁄Yõ€Y\‹ÿYŸJ€€ú›⁄\à
õK€€ú›⁄\à
õäBû¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬à⁄\à\Ÿ÷ŒMóN»€úö[ùä\ŸÀ⁄^ô[Ÿà\ŸÀâ\…\…\»ãKè»àéààãè€éààäN¬à€€€\Ÿ P◊“PTïàîíQSë»ã\ŸÀïS
N»ô]\õé¬àBàõŸÿ€X\ä
N»õŸ›]JP◊“PTïàîíQSë»äN»õŸ‹ôX›
ãLìHLãÕãJN¬àõŸ›^‹€X[ÿŸ[ù\äNKäN¬àYà
äHõŸ›^‹€X[ÿŸ[ù\äÃãäN¬àõŸ›^ÿŸ[ù\äLÕêŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬üBú›]X»õ⁄YúöY[ô◊€[ö◊€Y[ùJõ⁄Y
Bû¬à€€ú›[ùàHõ›ZWÿôY⁄[ä
N¬àYà
àOHJHô]\õé» à
H]\éàHÿ[YH[ôXYH⁄‹ŸHHúöY[ôõ»Y[ùJH
ã¬àW⁄€
◊‹W›ZKùYJN¬à◊ÿùó€X\⁄»H¬à◊‹ô\Ÿ[ù€€àHò[ŸN¬à⁄[H
◊‹ô\Ÿ[ù[ô Hï\⁄—[^JT◊’◊’P“‘ äJN¬àYà
◊€Ÿ€Ÿôó‹⁄›€äH»›◊‹›Ÿ\äò[ŸJN»◊€Ÿ€Ÿôó‹⁄›€àHò[ŸN»[ô[›ÿZŸW€õ› 
N»ú‹Ÿ\‹^WÿúöY⁄ô\‹◊‹Ÿ]
◊ÿúöY⁄ô\‹ N»Bà◊›õŸŸ\ôX›HùYN¬àYà
YY][W€Y[ùWÿX›]ôJ
H	âà◊ÿ\ôXH–‘ó’ Bà[ô[Ÿö[ÿõX⁄ ◊ÿ^◊ÿ^◊ÿ^
»◊ÿ\ôXK◊ÿ^
»◊ÿ\ôXJN¬àYà
à
H¬àT‘”—’ QÀëúöY[ô»[öŒàÿ[õõ››\ù
	\ HãõŸ\úõ‹ä
JN¬àõ€Y\‹ÿYŸJïHîíQSëíST»”’Sì’ãêëHëPQàSí»–Sê—SQàäN¬àõ›ZWÿÿ[òŸ[

N¬àH[ŸH¬à[ùŸ[H¬à⁄[H
JH¬à›]X»V‘êSW–î‘◊–Uà⁄\àõ›‹÷ÃçVÃÃóN¬à›]X»Z[ù›⁄\ú÷ÃçN¬à⁄\à]VÃçK[ôõ÷ÃçKñÃÃóN¬à€€ú›[ùàHõ›ZW‹õ›‹ ]K⁄^ô[Ÿà]Kõ›‹À⁄\úÀç[ôõÀ⁄^ô[Ÿà[ôõ N¬à€€ú›⁄\à
ö][\÷ÃçN¬àõ‹à
[ùHH»Hé»J  H][\÷⁄WHHõ›‹÷⁄WN¬à€úö[ùäã⁄^ô[ŸàãP◊“PTïà	\»ã]JN¬àYà
Ÿ[èHäHŸ[H¬à◊›]W‹öY⁄H[ôõ÷ÃH»[ôõ»àïS¬àõ€€X‹»Hò[ŸN»õ‹à
[ùHH»Hé»J  HYà
⁄\ú÷⁄WJHX‹»HùYN¬à◊€\›ÿ⁄\ú»HX‹»»⁄\ú»àïS»◊€\›‹õ›‹»HX‹»»Hà» à
€À[[ôHõ›‹»⁄]X›\ô\ H
ã¬à€€ú›[ùàHù[ó€\›
ã][\ÀãŸ[
N¬à◊€\›ÿ⁄\ú»HïS»◊€\›‹õ›‹»H»◊›]W‹öY⁄HïS¬àYà
à
H»Yà
õ›ZWÿòX⁄ 
JHúôXZŒ»Ÿ[H»€€ù[ùYN»Bà€€ú›[ù»Hõ›ZWÿ⁄€‹ŸJäN¬àYà
»OHJHúôXZŒ¬àYà
»
H¬à€€ú›õ€€⁄YùH\›ò€\
õŸ\úõ‹ä
Kìì»“QïäN¬àõ€Y\‹ÿYŸJ⁄Yù»ìì»“Qï»’–Tì‘àT»ààïHîíQSëíST»”’Sì’ãà⁄Yù»ëîíQSëàSí»–Sê—SQàààêëH–UëQàSí»–Sê—SQàäN¬àõ›ZWÿÿ[òŸ[

N¬àúôXZŒ¬àBàŸ[H¬àBàBà◊›õŸŸ\ôX›Hò[ŸN¬àYà
YY][W€Y[ùWÿX›]ôJ
H	âà◊ÿ\ôXH–‘ó’ H[ô[Ÿö[ÿõX⁄ ◊ÿ^◊ÿ^◊ÿ^
»◊ÿ\ôXK◊ÿ^
»◊ÿ\ôXJN¬à[ŸH»[ô[Ÿö[ÿõX⁄ –‘ó’À–‘ó“
N»ô^ô[Ÿò] 
N»Bà◊ÿ€ÿ⁄◊‹ôYò]»HùYN¬à◊ÿò\ú◊‹ôYò]»HùYN¬à◊‹⁄›◊ÿ[HùYN¬à◊ÿò]‹ôYò]»HùYN¬à◊‹ô\Ÿ[ù€€àHùYN¬àŸ[X\‹ôQ⁄]ôJ◊‹ô\Ÿ[ù‹ô\JN¬àW⁄€
◊‹W›ZKò[ŸJN¬üBÇú›]X»õ⁄Y[óÿÿ\ôW⁄õÿäõ⁄Y
òJH à
]äH[][]‹à\⁄»
ã¬û¬à
õ⁄Y
XN¬àYà
◊›N
H¬à[ùHN◊‹\ò[W‹ô
KJKHHN◊‹\ò[W‹ô
LKJN¬àT‘”—“JQÀí[àÿ\ôH
]äNà[ôŸ\à	YOà	Y[€Ÿ	YOà	Yã»ãKH»äN¬àN◊‹\ò[W›‹äK
Z[ùÃó›
J»äKJN»N◊‹\ò[W›‹äLK
Z[ùÃó›
JH»äKJN¬àô]\õé¬àBà€€ú›ÿ\ôR[ôõ»
ò»Hÿ\ôWŸö[ô
◊Ÿ[]JN¬àYà
X Hô]\õé¬àZ[ù›
öHÿ\ôW‹
◊Ÿ[]KÀOö[äK
úHÿ\ôW‹
◊Ÿ[]KÀOö\
N¬àT‘”—“JQÀí[àÿ\ôH
]äNà[ôŸ\à	YOà	Y\[ô\‹»	YOà	Yã
ö
ö»ã
ú
ú»äN¬à
öœHé»
úœHé¬üBã à^X›]H[ôô\öYûHõ›€€»€àH[][]‹à\⁄ÀàHõ€€Hÿ[à⁄[ôŸBà
àô]ŸY[à‹[ö[ô»HY]‹à[ôXÿŸ\[ô»Hò[YKà\ŸHHYô\‹Ÿ\¬à
à\ÿ€›ô\ôYúõ€H\»ì”Kô]ô\àHVŸôúŸ]»‹à›Y\‹ŸYêSHYô\‹Ÿ\Àà
ã¬ú›]X»õ€€N⁄õÿó€⁄Œ¬ú›]X»õ⁄YN‹]⁄õÿäõ⁄Y
ò\ô Bû¬àN⁄õÿó€⁄»Hò[ŸN¬àYà
\◊›N]N◊‹\ò[WÿYä
H]N◊‹ÿ‹ôY[ó€€ä
HN[ö◊€€ä
HàN◊ÿõWŸ\ÿ€›ô\òXõJ
H^ô‹õ›◊‹›]J
HOQQ◊“QH◊›[YW›ÿ\úOLJHô]\õé¬à€€ú›Z[ùÃó›àHN◊⁄€YWÿû]J
N¬àYà
ZàN◊‹ò[W‹ô
äHOLHN◊ÿ]ÿ^J
HOL
Hô]\õé¬à€€ú›[ù›YŸHHN◊‹\ò[W‹ô
LãJKõY‹»HN◊‹\ò[W‹ô
MãJN¬àYà
›YŸOHõY‹œ
õY‹»	àL
H
N◊‹\ò[W‹ô
ÀJH	à
JHô]\õé¬à€€ú›[ù€Y\HN◊‹€Y\‹›]J
N¬àYà
€Y\€Y\èHäHô]\õé¬àYà
\ô H¬àZ[ùÃó›ò[YHH
Z[ùÃó›
JZ[ùó›
X\ô»H]N¬àYà
ò[YHàçMLÕ]JHô]\õé¬à◊⁄õÿä	ùò[YJN¬àN⁄õÿó€⁄»HN◊‹\ò[W‹ô
åäOOJ[ù
]ò[YN¬àH[ŸH¬àù[ÿÿ\ôW›N
ïS
N¬àN⁄õÿó€⁄»HN◊‹\ò[W‹ô
KJOèMà	âàN◊‹\ò[W‹ô
LKJOèJ›YŸOèM»LàÃ
N¬àBüBú›]X»õ€€Z^⁄õÿó€⁄Œ¬ú›]X»õ⁄YZ^⁄õÿäõ⁄Y
òJBû¬àZ^⁄õÿó€⁄œYò[ŸN¬àYà
[Z^ÿ]⁄€YJ◊Ÿ[]KZ^‹]
HZ^€õ›◊ÿù\ﬁJ
H^ô‹õ›◊‹›]J
HOQQ◊“QJHô]\õé¬àYà
XJH»Z^⁄õÿó€⁄œ[Z^ÿÿ\ôJ◊Ÿ[]KZ^‹]
N»ô]\õé»BàZ[ùÃó›èJZ[ùÃó›
JZ[ùó›
XKL]N¬à◊⁄õÿä	ùäN¬àZ^⁄õÿó€⁄œYY◊‹ôXY
åäOOJ[ù
]é¬üBú›]X»õ⁄Yù[ÿÿ\ôW⁄õÿäõ⁄Y
òJH»
õ⁄Y
XN»€€ú›ÿ\ôR[ôõ»
ò»Hÿ\ôWŸö[ô
◊Ÿ[]JN»Yà
 Hù[ÿÿ\ôJ N»Bã àíTïPSR–H
ù\õ›[öZ»çKö\ùX[ŸZÿW‹çKö»Vï”” NàHöY»X\ù€ò][€àŸàHZÿH[XY€›⁄K€ôHHÿ^Bà
àHÿ[YH]Ÿ[à›‹ô\»]HL€›⁄H⁄[ù»Ÿôà[ôHÿ[YI‹»›€àö\»HöY»X\ùàõY»€ã€õHõ‹à^X›à
à€õ›€àì”\À]€YH[ô]ÿZŸN»⁄X⁄ŸYYù\ùÿ\ô»[ô[ô€ôHYà]Yõ››X⁄Ààõ›[ô»ŸàHÿ[YI‹»\ù‹Çà
à][\»\»[à[XSô\›àHX\ù€€Y\»úõ€HH^Y\â‹»›€àì”Kà
ã¬à⁄[ò€YHùö\ùX[ŸZÿW‹çKöÇã à€òŸH\à]ZX⁄»Y[ùH‹[ã]Y\ûHHÿ[YHì”HY[ù]H\»Vë‘ì’»€àH›€ô\à\⁄Àà
ã¬ú›]X»õ€€ö\ùX[ŸZÿWÿ]òZ[XõJõ⁄Y
Bû¬àYà
\◊Ÿ[]H◊ÿ€»◊›N\◊Ÿ[]W‹ù[õö[ô»\◊Ÿ[]W›\⁄◊ÿ[]ôH◊‹›Ÿ\ó‹ô\JHô]\õàò[ŸN¬àYà
Y[]Wÿÿ[
€€‹óŸ‹õ›◊‹ôXY⁄õÿãïS
JHô]\õàò[ŸN¬àô]\õàŸ◊⁄[ôõÀú	âàŸ◊⁄[ôõÀò€ŸW€⁄»	âàçWŸZÿW‹õŸö[JŸ◊⁄[ôõÀúùãŸ◊⁄[ôõÀôú
HOSïS¬üBù\YYà›ùX›»õ€€€ò]N»çQZÿTô\›[ô\›[»Z[ùÃó›ò[[òŸN»HZÿRõÿé¬ú›]X»ZÿRõÿàZÿW⁄õÿóŸ]N¬ã àYà[]Wÿÿ[]ô\à[Y\»›]€â›ö\⁄»HŸX€€ôò[úÿX›[€à[à]Ÿ\‹⁄[€ãà
ã¬ú›]X»õ€€ZÿW⁄õÿó›[òŸ\ùZ[é¬ã àô]ô[ùH]Y]YYô\]Y\›úõ€H⁄\ô⁄[ô»Yù\à[à[]Wÿÿ[[Y[›]à
ã¬ú›]X»[ùZÿW⁄õÿó‹\ŸN» àYKH]Y]YYàù[õö[ôÀ»€ôKÿ[òŸ[Y
ã¬ú›]X»õ⁄Yö\ùX[ŸZÿW⁄õÿäõ⁄Y
ò\ô Bû¬à[ù]Y]YYLN¬àYà
W◊ÿ]€ZX◊ÿ€€\\ôWŸ^⁄[ôŸW€ä	ôZÿW⁄õÿó‹\ŸK	ú]Y]YYãò[ŸK◊–U”RP◊–P‘W‘ëS◊–U”RP◊–P‘URTëJJHô]\õé¬àZÿRõÿà
öèX\ôŒ¬àãOúô\›[QR–W–êQ‘’UN»ãOòò[[òŸOL¬àYà
\◊Ÿ[]W‹ù[õö[ô»\◊Ÿ[]W›\⁄◊ÿ[]ôH◊Ÿÿ[YWÿúõ⁄Ÿ[à\◊Ÿ[]Hà◊›[YW›ÿ\úOLH€€‹óŸ‹õ›◊‹›]J
HOP—◊“QH◊‹›Ÿ\ó‹ô\Hà◊Ÿ[]KOôõ\⁄€‹››‹ö]\»O\◊€‹›
H€›»€ôN¬à€€ú›çQZÿTõŸö[H
ú\ç◊ŸZÿW€ÿYY
◊Ÿ[]JN¬àãOúô\›[ZãOô€ò]O‹çWŸZÿWŸ€ò]J◊Ÿ[]K	öãOòò[[òŸJNúçWŸZÿW‹›]\ ◊Ÿ[]K	öãOòò[[òŸJN¬àYà
ãOúô\›[OQR–W—”ëJHT‘”—“JQÀïö\ùX[ZÿNà€ò]YLÀò[[òŸH	[Hã
[ú⁄Y€ôY€ô ZãOòò[[òŸJN¬ô€ôNÇà◊ÿ]€ZX◊‹›‹ôW€ä	ôZÿW⁄õÿó‹\ŸKÀ◊–U”RP◊‘ëSPT—JN¬üBú›]X»õ⁄Yö\ùX[ŸZÿW‹ÿ‹ôY[ä€€ú›⁄\à
òK€€ú›⁄\à
òã€€ú›⁄\à
òÀõ€€ÿZ]
Bû¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬àõŸÿ€X\ä
N»Ÿ][ô‹◊Ÿ‹öY‹›\ù
P◊“PTïàíQ»PTïäN¬à‹öY›^
KMãéKçãò[ŸJN¬àYà
äH‹öY›^
ãMãMMãKçãò[ŸJN¬àYà
 H‹öY›^
ÀMãçKçãò[ŸJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»Ÿ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
ÿZ]»êŒêòX⁄»éìïS
N¬àYà
ÿZ]
H⁄[H
\◊‹›Ÿ\ó‹ô\H	âàJŸ^\◊‹€

Iç
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBàõŸÿ€X\ä
N»õŸ›]JP◊“PTïàíQ»PTïäN¬àõŸ‹ôX›
ãìLLãçãJN¬à à^[X\ù[àH^\›[ô»Y[ùH[]Kõ›H›Y\›\‹Ÿ]à
ã¬à›]X»€€ú›Z[ù›X\ùÕ◊O^ÃÕãŸãŸãŸãŸKXÀN¬àõ‹à
[ùOLﬁOŒ  ﬁJHõ‹à
[ùLﬁŒ  ﬁ
BàYà
X\ùﬁWIä]O
ã^
JJHõŸ‹ôX›

ìLåJKÃäﬁ
åÀ
ﬁJåÀÀÀäN¬àõŸ›^‹€X[ÿŸ[ù\äçÀKäN¬àYà
äHõŸ›^‹€X[ÿŸ[ù\äŒKãäN¬àYà
 HõŸ›^‹€X[ÿŸ[ù\äLKÀäN¬àYà
ÿZ]
HõŸ›^ÿŸ[ù\äLÕêŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬àYà
ÿZ]
H¬à⁄[H
\◊‹›Ÿ\ó‹ô\H	âàJŸ^\◊‹€

Iç
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àBüBú›]X»õ€€ö\ùX[ŸZÿWÿÿ[
õ€€€ò]JBû¬àYà
ZÿW⁄õÿó›[òŸ\ùZ[à\◊Ÿ[]W›\⁄◊ÿ[]ôH◊‹›Ÿ\ó‹ô\JHô]\õàò[ŸN¬àZÿW⁄õÿóŸ]OJZÿRõÿä^Àô€ò]OY€ò]Kúô\›[QR–W–êQ‘’U_N¬à◊ÿ]€ZX◊‹›‹ôW€ä	ôZÿW⁄õÿó‹\ŸKK◊–U”RP◊‘ëSPT—JN¬àYà
Y[]Wÿÿ[
ö\ùX[ŸZÿW⁄õÿã	ôZÿW⁄õÿóŸ]JJH¬à[ù]Y]YYLN¬à
õ⁄Y
W◊ÿ]€ZX◊ÿ€€\\ôWŸ^⁄[ôŸW€ä	ôZÿW⁄õÿó‹\ŸK	ú]Y]YYò[ŸK◊–U”RP◊–P‘W‘ëS◊–U”RP◊–P‘URTëJN¬àZÿW⁄õÿó›[òŸ\ùZ[è]ùYN»ô]\õàò[ŸN¬àBàô]\õà◊ÿ]€ZX◊€ÿY€ä	ôZÿW⁄õÿó‹\ŸK◊–U”RP◊–P‘URTëJOOLŒ¬üBú›]X»€€ú›Z[ù›R–W“PTïÕ◊HH»ÕãŸãŸãŸãŸKXÀN» à
›\à›€à^[X\ù
H
ã¬ú›]X»õ⁄Yö\ùX[ŸZÿWŸ\úõ‹äçQZÿTô\›[äBû¬à⁄\àÃMåN¬à›⁄]⁄
äH¬àÿ\ŸHR–W”ì◊—ïSëŒÇà€úö[ùä⁄^ô[ŸàïHíQ»PTïëQQ»H”êUS”à—àL”’“H“SïÀàS’TàUT»	[Kàã
[ú⁄Y€ôY€ô YZÿW⁄õÿóŸ]Kòò[[òŸJN»úôXZŒ¬àÿ\ŸHR–W”’”ëQà€úö[ùä⁄^ô[ŸàñS’TàUSëPQHT»HíQ»PTïàS’H–SàíSëUSàU»‘P“PSUSTÀàäN»úôXZŒ¬àÿ\ŸHR–W”ì’“”QNà€úö[ùä⁄^ô[Ÿàê”‘—HHURP“»QSïK”»»H”QH–‘ëQSà“US’TàUU–R—HSëì»QSïH‘SãSàñHQ–RSãàäN»úôXZŒ¬àÿ\ŸHR–W’Sî’T‘ïQà€úö[ùä⁄^ô[ŸàïT»–SQHëTî“S”àT»ì’’T‘ïQàì’Së»–T»“Së—QàäN»úôXZŒ¬àYò][à€úö[ùä⁄^ô[ŸàñS’TàUëQQ»»ëHH“S‘à”Tà
ì’HêPñJHSëU”QKàì’Së»–T»“Së—QàäN»úôXZŒ¬àBà€€€\Ÿ P◊—R–HàíTïPSR–HãR–W“PTï
N¬üBã àõ€€à€‹ŸH]ZX⁄»Y[ùHYù\àH›XÿŸ\‹Ÿù[ò[úÿX›[€à‹àô\]Y\›»ô]\õà€YKà
ã¬ú›]X»õ€€ö\ùX[ŸZÿW€Y[ùJõ⁄Y
Bû¬à€€ú›⁄\à
ö⁄[‹⁄÷◊O^“P◊—R–HàíQ»PTïãP◊–êP“»àêP“»üN¬àYà
ù[ó€\›
P◊—R–HàíTïPSR–Hã⁄[‹⁄Àã
HOL
Hô]\õàò[ŸN¬àYà
]ö\ùX[ŸZÿWÿÿ[
ò[ŸJJH»€€€\Ÿ P◊—R–HàíTïPSR–HãïH–SQHQì’Sî’—Tãàì’Së»–T»“Së—QàñHQ–RSàSàHS”QSïàãR–W“PTï
N»ZÿW⁄õÿó›[òŸ\ùZ[àHò[ŸN»ô]\õàùYN»BàYà
ZÿW⁄õÿóŸ]Kúô\›[OQR–W‘ëPQJH»ö\ùX[ŸZÿWŸ\úõ‹äZÿW⁄õÿóŸ]Kúô\›[
N»ô]\õàZÿW⁄õÿóŸ]Kúô\›[OQR–W”ì’“”QN»Bà⁄\àò[[òŸVÃçN»€úö[ùäò[[òŸK⁄^ô[Ÿàò[[òŸKP◊–”“SààêSSê—Nà	[Q»ã
[ú⁄Y€ôY€ô YZÿW⁄õÿóŸ]Kòò[[òŸJN¬à€€ú›⁄\à
ò€€ôö\õV◊O^“P◊––Sê—Sà–Sê—SãP◊–”“Sàà”êUHL»üN¬àYà
ù[ó€\›
ò[[òŸK€€ôö\õKã
HOLJHô]\õàò[ŸN¬àö\ùX[ŸZÿW‹ÿ‹ôY[äê””ìëP’SëÀããàãêíQ»PTïSPQ”’“HãïSò[ŸJN¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
◊‹›Ÿ\ó‹ô\JHô]\õàùYN¬àYà
]ö\ùX[ŸZÿWÿÿ[
ùYJJH»€€€\Ÿ P◊—R–HàíTïPSR–HãïH–SQHQì’Sî’—Tãà”“»SàS’TàU	‘»‘P“PSUST»»—QHQàHíQ»PTïTîíUëQà»ñHQ–RSãVUSë’TïH–SQHQ–RSãàãR–W“PTï
N»ô]\õàùYN»BàYà
ZÿW⁄õÿóŸ]Kúô\›[OQR–W—”ëJH»ö\ùX[ŸZÿWŸ\úõ‹äZÿW⁄õÿóŸ]Kúô\›[
N»ô]\õàZÿW⁄õÿóŸ]Kúô\›[OQR–W”ì’“”QN»Bà€úö[ùäò[[òŸK⁄^ô[Ÿàò[[òŸKêêSSê—Nà	[Q»ã
[ú⁄Y€ôY€ô YZÿW⁄õÿóŸ]Kòò[[òŸJN¬àö\ùX[ŸZÿW‹ÿ‹ôY[äìPQ”“”‘ì’“HãîëP—RUëQHãò[[òŸKò[ŸJN¬à à^\›[ô»€ò\⁄›[ôÿ]ôHõ‹õX]»»õ›⁄[ôŸHHò]]ôHÿ]ôH^[›]à
ã¬à◊‹€ò\Ÿ€ôOYò[ŸN»◊‹€ò\‹ô\O]ùYN¬àõ‹à
[ùOL⁄Oå	âà\◊‹€ò\Ÿ€ôN  ⁄JH»Yà
◊Ÿ[]W›\⁄◊⁄
H\⁄”õ›YûQ⁄]ôJ◊Ÿ[]W›\⁄◊⁄
N»ï\⁄—[^JT◊’◊’P“‘ JJN»Bà◊‹€ò\‹ô\OYò[ŸN¬àõ€€ÿ]ôY\◊‹€ò\Ÿ€ôH	âàÿ]ôW›‹ö]W‹€ò\
◊Ÿÿ[YWŸö[JN¬à»⁄\àÃMåN»€úö[ùä⁄^ô[ŸàìPQ”“”‘ì’“HëP—RUëQHS’H–SàíSëHíQ»PTïSàS’TàU	‘»‘P“PSUSTÀàL»”êUQ	[H»Qïâ\»ãà
[ú⁄Y€ôY€ô YZÿW⁄õÿóŸ]Kòò[[òŸKÿ]ôY»ààààT—HVU»—QTUàäN¬à€€€\Ÿ P◊—R–HàíTïPSR–HãR–W“PTï
N»Bàô]\õàùYN¬üBÇã à]ö[€›⁄HVï””»
ù\õ›[öZ»åéK]ö[Ÿ^ù€€Àö
NàVê–TëHö[»]»Y]\úÀVë‘ì’»úö[ô‹»]»ô^ÿ⁄Y[Yà
à]õ€][€à»Hô^Z[ù]N»õ›€õH⁄[H]\»]ZY]H[à]»õ€€Kà
ã¬ú›]X»õ€€◊Ÿô^ó€⁄Œ¬ú›]X»õ⁄Y]ö[Ÿ^ó⁄õÿäõ⁄Y
òJBû¬à€€ú›[ú⁄Y€ôY€YH
[ú⁄Y€ôY
JZ[ùó›
XN¬à◊Ÿô^ó€⁄»H€◊Ÿ]ö[Ÿ^ä€Y
N¬à àVë‘ì’»Ÿ]»H]õ€][€à€›[ù›€à»€ôHZ[ù]N»Hÿ[YH€›[ù»]›€à⁄[à]»€ÿ⁄…‹»Z[ù]H\õú»›ô\ãÇà
à]»€ÿ⁄»€Ÿ\»»çNHõ‹à]
õ›[àH^I‹»\›Z[ù]JK[ôHŸX€€ô»\ôHZŸ[àŸôàYÿZ[àãçH»]\ãà
ã¬à[ùŒ¬àYà
◊Ÿô^ó€⁄»	âà€YOHà	âà\◊Ÿô^óŸö^€ú»	âà€◊ÿ€ÿ⁄◊ŸŸ]
	ò H	âà»åÕ	âà»	HåN
H¬à◊Ÿô^ó⁄ù[\HNHH»	Hå¬à€◊ÿ€ÿ⁄◊‹Ÿ]
»
»◊Ÿô^ó⁄ù[\
N¬à◊Ÿô^óŸö^€ú»H€◊›[YW€ú 
H
»çLS¬àBüBÇã àVï””»
]ZX⁄»Y[ùJNàVë”’“H⁄[ùÀVê–TëKVë‘ì’»
ù\õ›[öZ»åMã‘åNà€ôHò]]ôH]õ€][€äKíTïPSR–KÇà
àùYHH€‹ŸHH]ZX⁄»Y[ùH
[à]õ€][€à‹àHÿ[YI‹»›€àÿ‹ôY[à⁄›[ôHŸY[äKà
ã¬ã à€\‹⁄X»Vï””»[àH[][]‹à\⁄Œ»\ò][XH\⁄‹»»ÿZ]⁄[H]»ÀZ€õ€€H[ö[X][€à^\»
\»MH H
ã¬ú›]X»›ùX›»[ú⁄Y€ôY€Y»Z[ùÃó›é»[ùé»H◊ÿ€Ÿ^é¬ú›]X»õ⁄Y€◊Ÿ^ó⁄õÿäõ⁄Y
òJH»
õ⁄Y
XN»◊ÿ€Ÿ^ãúàH€◊Ÿ^ä◊ÿ€Ÿ^ãò€Y	ú◊ÿ€Ÿ^ãùäN»Bú›]X»õ€€€◊Ÿ^ó‹ù[ä[ú⁄Y€ôY€YZ[ùÃó›äBû¬à€€ú›[ùç›H\‹›[Y\óŸŸ]›[YJ
N¬à»¬à◊ÿ€Ÿ^ãò€YH€Y»◊ÿ€Ÿ^ãùàHé»◊ÿ€Ÿ^ãúàH¬àYà
Y[]Wÿÿ[
€◊Ÿ^ó⁄õÿãïS
JHô]\õàò[ŸN¬àYà
◊ÿ€Ÿ^ãúàOHLJHô]\õà◊ÿ€Ÿ^ãúàOHN¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àH⁄[H
\‹›[Y\óŸŸ]›[YJ
HHML
N¬àô]\õàò[ŸN¬üBú›]X»õ€€]›€€◊€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬àõ€€€ôHHò[ŸN¬àYà
◊ÿ€»	âà€◊⁄\◊Ÿ]ö[

JH» à]ö[€›⁄H
ã¬à⁄[H
JH¬à€€ú›⁄\à
ö][\÷ÃóHH»€ôH»P◊“PTïà–TëH”ëHààP◊“PTïà–TëHãP◊—‘ì’»à‘ì’»àN¬à€€ú›[ùàHù[ó€\›
P◊’””»àVï””»ã][\ÀãŸ[
N¬àYà
à
Hô]\õàò[ŸN¬àŸ[Hé¬à◊Ÿô^ó€⁄»Hò[ŸN¬àYà
Y[]Wÿÿ[
]ö[Ÿ^ó⁄õÿã
õ⁄Y
äJZ[ùó›
Jà
»JJH\◊Ÿô^ó€⁄ H¬à€€€\Ÿ P◊’””»àVï””»ãàOHH»ë‘ì’ŒàUUT’ëHU–R—KPSHSëU”QKàñH–TëHíTî’àÇààê–TëNàUUT’ëHU–R—HU”QKàãïS
N¬à€€ù[ùYN¬àBàYà
àOHJH»T‘”—“JQÀë]ö[€›⁄HVë‘ì’Œà]»ô^]õ€][€à]Hô^Z[ù]HäN»ô]\õàùYN»BàT‘”—“JQÀë]ö[€›⁄HVê–TëHäN»€ôHHùYN¬àBàBàYà
◊ÿ€»	âà€◊Ÿ^ó›€€ 
JH» à›\à€\‹⁄X‹»
ù\õ›[öZ…‹»çH€\‹⁄X»Vï””À^X›[\»€õJH
ã¬à€€ú›[ùH€◊Ÿ^ó›€€ 
N¬à⁄[H
JH¬à⁄\à‹ÃçKñÃLóN»€€ú›⁄\à
ö][\÷Ã◊N»[ùY÷Ã◊KàH¬àZ[ùÃó›»H¬àYà
	à”◊—Vó‘“Sï H¬à◊ÿ€Ÿ^ãò€YH”◊—Vê◊‘ëPQ»◊ÿ€Ÿ^ãùàH¬àYà
[]Wÿÿ[
€◊Ÿ^ó⁄õÿãïS
H	âà◊ÿ€Ÿ^ãúàOHJH»H◊ÿ€Ÿ^ãùé¬à€úö[ùäã⁄^ô[Ÿàãâ[Hã
[ú⁄Y€ôY€ô \ N¬à\›⁄][J‹⁄^ô[Ÿà‹P◊–”“Sàà”’“HãäN¬à][\÷€óHH‹»Y÷€ä ◊HH¬àBà][\÷€óHH€ôH»P◊“PTïà–TëH”ëHààP◊“PTïà–TëHé»Y÷€ä ◊HHN¬àYà
	à”◊—Vó—‘ì’ H»][\÷€óHH
	à”◊—Vó“’TìJH»P◊—‘ì’»à‘ì’»’TàààP◊—‘ì’»à‘ì’»é»Y÷€ä ◊HHé»BàYà
Ÿ[èHäHŸ[H¬à€€ú›[ùàHù[ó€\›
P◊’””»àVï””»ã][\ÀãŸ[
N¬àYà
à
Hô]\õàò[ŸN¬àŸ[Hé¬àYà
Y÷‹óHOH
H¬à€€ú›Z[ùÃó›ùàH⁄[ù◊ŸY]
À€◊Ÿ^ó‹⁄[ù◊€X^

JN¬àYà
ùàOH»	âàX€◊Ÿ^ó‹ù[ä”◊—Vê◊’‘íUKùäJBà€€€\Ÿ P◊’””»à”’“HãîUUT’ëHU”QKà”‘—H–SQHQSïTÀàãïS
N¬à€€ù[ùYN¬àBà€€ú›õ€€‹õ›»HY÷‹óHOHé¬àYà
X€◊Ÿ^ó‹ù[ä‹õ›»»”◊—Vê◊—‘ì’»à”◊—Vê◊––TëK
JH¬à€€€\Ÿ P◊’””»àVï””»ã‹õ›¬à»ë‘ì’ŒàUUT’ëHU–R—KPSHSëU”QKàÇààê–TëNàUUT’ëHU–R—HU”QKàãïS
N¬à€€ù[ùYN¬àBàYà
‹õ› H¬àT‘”—“JQÀê€\‹⁄X»Vë‘ì’ŒàHÿ[YH]õ€ô\»H]]]»ô^	\»ã
	à”◊—Vó“’TìJH»ö›\àààõZ[ù]HäN¬àô]\õàùYN» à€‹ŸHH]ZX⁄»Y[ùNàHÿ[YH]õ€ô\»H]]Ÿ[à
ã¬àBàT‘”—“JQÀê€\‹⁄X»Vê–TëHäN»€ôHHùYN¬àBàBà€€ú›õ€€\ò[WŸÿ[YHH◊›NZ^‹]¬à€€ú›õ€€ZÿHH\\ò[WŸÿ[YH	âàö\ùX[ŸZÿWÿ]òZ[XõJ
N¬àYà
\ò[WŸÿ[YH	âàY◊€\›ŸòZ[
H» à
YY]»»€éàH\›Vë‘ì’»Yõ›ö[ö\⁄
H
ã¬à€€ú›[ùàHY◊€\›ŸòZ[»Y◊€\›ŸòZ[H¬à€€€\Ÿ P◊—‘ì’»à‘ì’»ãàOHà»îëPQH»Uì”ëKà–RUì‘àH–SQKàÇààëUì”US”àêRSQàQ—HëT’‘ëQàñHQ–RSãàãïS
N¬àBà⁄[H
JH¬à⁄\à‹ÃçKñÃLóN¬à]õ›»é¬àYà
\]€õ› 	úäJHô]\õàò[ŸN» à
YY]»»€éàH]Yù‹à›[[àYŸ H
ã¬à€úö[ùäã⁄^ô[Ÿàãâ[Hã
[ú⁄Y€ôY€ô \ãú N¬à\›⁄][J‹⁄^ô[Ÿà‹P◊–”“Sàà”’“HãäN¬à€€ú›⁄\à
ôò»H€ôH»P◊“PTïà–TëH”ëHààP◊“PTïà–TëHé¬à€€ú›⁄\à
ö][\÷ÕóHH»‹ò»N»[ùàHã‹õ›◊⁄YHLKZÿW⁄YHLK[ó⁄YHLN¬à€€‹ë‹õ›“[ôõ»[ôõ»H»ú›YŸHHLHN¬à€€ú›õ€€Ÿ◊‹ôXY€⁄»H\\ò[WŸÿ[YH	âà[]Wÿÿ[
€€‹óŸ‹õ›◊‹ôXY⁄õÿãïS
N¬àYà
Ÿ◊‹ôXY€⁄ H[ôõ»HŸ◊⁄[ôõŒ¬à€€ú›åN‹õ›‘õŸö[H
òŸ»H[ôõÀú¬à€€ú›[ù›YŸHH\ò[WŸÿ[YH»Y◊‹ôXY
LãJHà[ôõÀú›YŸN¬à›]X»€€ú›⁄\à
ò€€ú›ô^◊HH»àãê“SãïQSàãêQSàN¬à€€ú›⁄\à
ô‹õ›◊€ô^H\ò[WŸÿ[YH»
›YŸHèHH	âà›YŸHH»	âà^ô‹õ›◊‹›]J
HOHQ◊“QH»ô^‹›YŸWHàïS
Bàà
[ôõÀò€ŸW€⁄»	âà€€‹óŸ‹õ›◊‹›]J
HOH—◊“QH»€€‹óŸ‹õ›◊€ô^
ŸÀ›YŸJHàïS
N¬à⁄\àY÷ÃÃóN¬à\›⁄][JYÀ⁄^ô[ŸàYÀP◊—‘ì’»à‘ì’»ã‹õ›◊€ô^Ÿ‹õ›◊€ô^ààäN¬àYà
‹õ›◊€ô^
Ÿ»	âà[ôõÀò€ŸW€⁄ H\ò[WŸÿ[YJH»‹õ›◊⁄YHé»][\÷€ä ◊HHYŒ»BàYà
ZÿJH»ZÿW⁄YHé»][\÷€ä ◊HHP◊—R–HàíTïPSR–Hé»Bà⁄Yà‘êSQSTOH¬à à€ò\⁄›ùZ[»€õH
›€ô\àåçãLLKLçJNà[ôH[ôŸ\à[ô\[ô\‹À€»›]\»ÿ‹ôY[ú»]›\à]ô[»ÿ[Çà
àôHÿ\\ôY⁄]›]ÿZ][ô»õ‹àÿ\ôH»õ‹
ã¬à[ó⁄YHé»][\÷€ä ◊HHP◊“PTïàSà–TëH
UäHé¬àŸ[ôYÇàYà
Ÿ[èHäHŸ[H¬à€€ú›[ùàHù[ó€\›
P◊’””»àVï””»ã][\ÀãŸ[
N¬àYà
à
Hô]\õàò[ŸN¬àŸ[Hé¬àYà
àOH‹õ›◊⁄Y
H¬àYà
Y‹õ›◊€ô^
H¬à€€ú›⁄\à
ù⁄HHXŸ◊‹ôXY€⁄»	âà\\ò[WŸÿ[YH»ïH–SQH–T»ïT÷KàPT—HñHQ–RSãààÇà
\ò[WŸÿ[YH»^ô‹õ›◊‹›]J
HOHQ◊“QHà€€‹óŸ‹õ›◊‹›]J
HOH—◊“QJH»êSàUì”US”àT»SëPQH”àU»–VKà–RUì‘àU»íSíT“ààÇàñS’TàUT»SëPQHïSH‘ì’”ãàé¬à€€€\Ÿ P◊—‘ì’»à‘ì’»ã⁄KïS
N¬à€€ù[ùYN¬àBà⁄\à‹õ›◊›]VÃçN»€úö[ùä‹õ›◊›]K⁄^ô[Ÿà‹õ›◊›]KP◊—‘ì’»à	\»ã‹õ›◊€ô^
N¬àõŸÿ€X\ä
N¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬àŸ][ô‹◊Ÿ‹öY‹›\ù
‹õ›◊›]JN¬à‹öY›^
êà»’TïãMãéãçãò[ŸJN¬à‹öY›^
ìô^›YŸHãMãMMãKçãò[ŸJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»Ÿ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
êéî›\ùŒêòX⁄»äN¬àH[ŸH¬àõŸ›]J‹õ›◊›]JN¬àõŸ›^ÿŸ[ù\äÕêà»’TïãäN¬àõŸ›^ÿŸ[ù\äLÕêéî’TïŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬àBà⁄[H
Ÿ^\◊‹€

JHï\⁄—[^JT◊’◊’P“‘ L
JN¬à[ù⁄⁄XŸN¬à»»⁄⁄XŸOZŸ^\◊‹€

N»ï\⁄—[^JT◊’◊’P“‘ L
JN»H⁄[H
J⁄⁄XŸIçäJN¬à⁄[H
Ÿ^\◊‹€

JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
⁄⁄XŸIåäH¬àYà
\ò[WŸÿ[YH»
[]Wÿÿ[
^ô‹õ›◊ÿ\õW⁄õÿã
õ⁄Y
äJZ[ùó›
\›YŸJH	âà^ô‹õ›◊‹›]J
HOHQ◊–TìQQ
Bàà
[]Wÿÿ[
€€‹óŸ‹õ›◊ÿ\õW⁄õÿã
õ⁄Y
äJZ[ùó›
\›YŸJH	âà€€‹óŸ‹õ›◊‹›]J
HOH—◊–TìQQ
JBàô]\õàùYN» à€‹ŸHH]ZX⁄»Y[ùNàHÿ[YH]õ€ô\»H]]Ÿ[à
ã¬à€€€\Ÿ P◊—‘ì’»à‘ì’»ã\\ò[WŸÿ[YH^ô‹õ›◊›⁄HOHÇà»êU–R—HUU”QKà”‘—HQSïTÀà‘QQKàÇàà^ô‹õ›◊›⁄HOHH»îUT”QTàñH“SàU–R—KàÇàà^ô‹õ›◊›⁄HOHà»îëPQH»Uì”ëKà–RUì‘àH–SQKàÇàà^ô‹õ›◊›⁄HOH»ë–SQHëTî“S”àì’’T‘ïQàÇààî‘QQKà”‘—HìQU”’àñHQ–RSãàãïS
N¬àBà€€ù[ùYN¬àBàYà
àOHZÿW⁄Y
H»Yà
ö\ùX[ŸZÿW€Y[ùJ
JHô]\õàùYN»€€ù[ùYN»BàYà
àOH
H¬àZ[ùÃó›ùàH⁄[ù◊ŸY]
ãúÀãú€X^
N¬àYà
ùàO\ãú»	âà◊›N
H¬àYà
Y[]Wÿÿ[
N‹]⁄õÿã
õ⁄Y
äJZ[ùó›
JùäÃ]JJH]N⁄õÿó€⁄ Bà€€€\Ÿ P◊’””»àVë”’“HãïñHU–R—HU”QHUK’U“QH””ìëP’S”î»SëUì”US”ãàãïS
N¬àH[ŸHYà
ùàO\ãú»	âàZ^‹]
H¬àYà
Y[]Wÿÿ[
Z^⁄õÿã
õ⁄Y
äJZ[ùó›
JùäÃ]JJH[Z^⁄õÿó€⁄ Bà€€€\Ÿ P◊’””»àVë”’“HãïñHU”QH“Uì»””ìëP’S”à‘àUì”US”àSàì—‘ëT‘ÀàãïS
N¬àH[ŸHYà
ùàOHãú H[]Wÿÿ[
◊⁄õÿã	õùäN¬à€ôHHò[ŸN¬àBà[ŸHYà
àOHH	âàZ^‹]
H¬à€ôOY[]Wÿÿ[
Z^⁄õÿãïS
H	âàZ^⁄õÿó€⁄Œ¬àYà
Y€ôJH€€€\Ÿ P◊’””»àVê–TëHãïñHU”QH“Uì»””ìëP’S”à‘àUì”US”àSàì—‘ëT‘ÀàãïS
N¬àBà[ŸHYà
àOHH	âà◊›N
H¬à€ôOY[]Wÿÿ[
N‹]⁄õÿãïS
H	âàN⁄õÿó€⁄Œ¬àYà
Y€ôJH€€€\Ÿ P◊’””»àVê–TëHãïñHU–R—HU”QHUK’U“QH””ìëP’S”î»SëUì”US”ãàãïS
N¬àBà[ŸHYà
àOHJH»[]Wÿÿ[
ù[ÿÿ\ôW⁄õÿãïS
N»€ôHHùYN»Bà[ŸHYà
àOH[ó⁄Y
H»[]Wÿÿ[
[óÿÿ\ôW⁄õÿãïS
N»€ôHHò[ŸN»BàBüBÇã àH^êÿ\ôHö[ô[ô»\Ÿ\»Hÿ[YH[][]‹àõÿú»\»Vï””»à–TëK⁄]›][ù\ö[ô»HY[ùKà
ã¬ú›]X»õ⁄Yÿ\ôW⁄›Ÿ^Jõ⁄Y
Bû¬àYà
◊ÿ€»	âà€◊⁄\◊Ÿ]ö[

JH¬à◊Ÿô^ó€⁄»Hò[ŸN¬à
õ⁄Y
Y[]Wÿÿ[
]ö[Ÿ^ó⁄õÿã
õ⁄Y
äJZ[ùó›
LJN¬àH[ŸHYà
◊ÿ€»	âà
€◊Ÿ^ó›€€ 
H	à”◊—Vó––TëJJH¬à
õ⁄Y
X€◊Ÿ^ó‹ù[ä”◊—Vê◊––TëK
N¬àH[ŸHYà
Z^‹]
H¬à
õ⁄Y
Y[]Wÿÿ[
Z^⁄õÿãïS
N¬àH[ŸHYà
◊›N
H¬à
õ⁄Y
Y[]Wÿÿ[
N‹]⁄õÿãïS
N¬àH[ŸHYà
]⁄€õ›€ä
JH¬à
õ⁄Y
Y[]Wÿÿ[
ù[ÿÿ\ôW⁄õÿãïS
N¬àBüBÇã à–‘ëQSî“’
]ZX⁄»Y[ùKåçãLLKLå NàHÿ[YHX›\ôH»»Yù\àH]ZX⁄»Y[ùH€‹Ÿ\»
€›[ù›€à[àHõ‹ô\Çà
à€ÿ⁄Œ»H\‹^H\⁄»€‹Y\»⁄]\»€àÿ‹ôY[äK[àHÿ[YI‹»›€Çà
à€€›\ú»
õ»–UTêUS”à»—“QTäKöYŸŸ\à
LLûLLã]ô\ûHÿ[YH^[
K\»HçXö]ìT[Çà
à—ã‹ÿ‹ôY[ú⁄›Àœõ€Oó÷VVVKSSKQ“ST‘Àòõ\à
ã¬ú›]X»Z[ùMó›

ú◊‹⁄›
V—‘êSW’◊N» à€‹HŸà◊‹⁄›€à
‘êSJH
ã¬ú›]X»õ€€◊‹⁄›€⁄À◊‹⁄›ÿô‹ã◊‹⁄›⁄[ùé¬ú›]X»õ⁄Y⁄›Ÿ‹òXäõ⁄Y
H àÿ[⁄[Hõ›[ô»\»ô\Ÿ[ù[ô»
ã¬û¬àYà
\◊‹⁄›
H◊‹⁄›HX\ÿÿ\◊€X[ÿ ‘êSW’»
à‘êSW“
à⁄^ô[ŸäZ[ùMó›
KPS–◊––T‘‘TêSJN¬à◊‹⁄›€⁄»H◊‹⁄›	âà◊‹⁄›€à	âà\◊€Ÿ€Ÿôó‹⁄›€é¬àYà
\◊‹⁄›€⁄ Hô]\õé¬àY[X‹J◊‹⁄›◊‹⁄›€ã‘êSW’»
à‘êSW“
à⁄^ô[ŸäZ[ùMó›
JN¬àYà
◊ÿ€»	âà◊‹⁄⁄[ó‹ÿ‹åLé
H à€\‹⁄X»ÿ‹ôY[àX›\ôNà]HX›\ôHòX⁄»[à
LéLé
H
ã¬àõ‹à
[ùHH»H‘êSW’»
à‘êSW“»J  H¬àZ[ùMó›
úHH	ú◊‹⁄›ÃVÃH
»N¬àZ[ùMó›»H
úN¬àYà
»OH”◊“—VW–ë H
úHH◊‹⁄⁄[ó‹ÿ‹åLé⁄WN¬à[ŸHYà
»OH”◊“—VW—“
H
úHHõ[ôMçJ€◊⁄[ö 
K◊‹⁄⁄[ó‹ÿ‹åLé⁄WK
N¬à[ŸHYà
»OH”◊“—VW“S”à»OH”◊“—VW“S—ëäH» àX€€àŸ[àHX€€â‹»X\⁄»
MûMãåÀ’\ò][XHåå
H
ã¬à€€ú›[ùHH	H‘êSW’ÀHHH»‘êSW’Œ¬à[ùMó›Ÿ[÷ÃLVÕN¬à€€ú›[ùöX»H€◊⁄X€€óÿŸ[ Ÿ[ N¬àõ€€Hò[ŸN¬àõ‹à
[ù»H»»öXŒ»   BàYà
èHŸ[÷ÿ◊VÃH	âàŸ[÷ÿ◊VÃH
»Ÿ[÷ÿ◊VÃóH	âàHèHŸ[÷ÿ◊VÃWH	âàHŸ[÷ÿ◊VÃWH
»Ÿ[÷ÿ◊VÃ◊JH¬àH€◊⁄X€€ó‹
ÀHŸ[÷ÿ◊VÃKHHŸ[÷ÿ◊VÃWJN»úôXZŒ¬àBà
úHH\»◊‹⁄⁄[ó‹ÿ‹åLé⁄WHà»OH”◊“—VW“S”à»€◊⁄[ö 
Hàõ[ôMçJ€◊⁄[ö 
K◊‹⁄⁄[ó‹ÿ‹åLé⁄WK
N¬àBàBà◊‹⁄›ÿô‹àH◊Ÿ[]H	âà
◊Ÿ[]KOõŸõXY›	à
HOH» àNàZ[àë–çMçH
ã¬à◊‹⁄›⁄[ùàH◊Ÿ[]H	âà◊Ÿ[]KOõŸö[ùô\ùY¬üBú›]X»õ€€⁄›‹ÿ]ôJ⁄\à
õò[YK⁄^ôW›äBû¬àYà
\◊‹⁄›€⁄ Hô]\õàò[ŸN¬à[ù[H»–»HN¬à€€ú›[ù»H
◊ŸX◊ÿX›]ôH»P◊’“Qà‘êSW’ H
à–Œ¬à€€ú›[ùH
◊ŸX◊ÿX›]ôH»P◊“RQ“à‘êSW“
H
à–Œ¬à€€ú›⁄^ôW›ì’»H
⁄^ôW›
U»
àŒ¬àZŸ\äã‹Ÿÿ\ô‹ÿ‹ôY[ú⁄›»ãÕÕ N¬à⁄\àò\ŸVÕçN¬à€úö[ùäò\ŸK⁄^ô[Ÿàò\ŸKâ\»ã◊Ÿÿ[YWŸö[JN¬à⁄\à
ô›H›úò⁄äò\ŸK	Àâ N¬àYà
›
H
ô›H¬àù◊›[YW›»õ€€‹›Hò[ŸN¬àYà
ù◊‹ôXY
	ù	õ‹›
H	âà[‹›
Bà€úö[ùäò[YKãâKç◊…LILôILô…Lô	Lô	Lôòõ\ãò\ŸKûYX\ãõ[€ùô^Kö›\ãõZ[ù]KúŸX€€ô
N¬à[ŸH€úö[ùäò[YKãâKç◊…[òõ\ãò\ŸK
€ô»€ô J\‹›[Y\óŸŸ]›[YJ
H»L
JN¬à⁄\à]ÃLéN¬à€úö[ùä]⁄^ô[Ÿà]ã‹Ÿÿ\ô‹ÿ‹ôY[ú⁄›À…\»ãò[YJN¬àíSH
ôàHõ‹[ä]ùÿàäN¬àZ[ù›
úõ›»HX[ÿ ì’ N¬àõ€€⁄»Hà	âàõ›Œ¬àYà
⁄ H¬àZ[ù›ÕMHH»	–âÀ	”I»N¬àZ[ùÃó›⁄^ôHHM
»
Z[ùÃó›
Tì’»
à¬àŸYö[ôHUÃäÀäH»»€◊HH
Z[ù›
JäN»€»
»WHH
Z[ù›
J
äHèà
N»€»
»óHH
Z[ù›
J
äHèàMäN»€»
»◊HH
Z[ù›
J
äHèàç
N»H⁄[H

BàUÃäã⁄^ôJN»UÃäLM
N»UÃäM
N»UÃäN N»UÃäåã
N¬àÃçóHHN»ÃéHHç»UÃäÕ
Z[ùÃó›
Tì’»
à
N»UÃäŒéÕJN»UÃäãéÕJN» àÃàH
ã¬à›[ôYàUÃÇà⁄»Hù‹ö]JKMäHOHM¬àõ‹à
[ùHH»–»HN»⁄»	âàHèH»KKJH» àìTõ›‹»€»õ›€K]\
ã¬àõ‹à
[ùH»»»–Œ»
  H¬àZ[ùMó›»H◊‹⁄›ﬁWVﬁN¬àYà
◊‹⁄›ÿô‹äH»H
Z[ùMó›
J
»èàLJH
»	à—L
H

»	àQäHLJJN¬àYà
◊‹⁄›⁄[ùäH»H
Z[ùMó›
_òŒ¬àZ[ù›àH
Z[ù›
J

»èàLJH	àQäH
àçMH»ÃJK»H
Z[ù›
J

»èàJH	à—äH
àçMH»å KààH
Z[ù›
J
»	àQäH
àçMH»ÃJN¬àõ‹à
[ù»H»»–Œ»   H»Z[ù›
õ»Hõ›»
»

à–»
» H
àŒ»÷ÃHHé»÷ÃWHHŒ»÷ÃóHHé»BàBàõ‹à
[ù»H»»–»	âà⁄Œ»   H⁄»Hù‹ö]Jõ›ÀKì’ÀäHOHì’Œ¬àBàBàúôYJõ› N¬àYà
à	âàò€‹ŸJäHOH
H⁄»Hò[ŸN¬àYà
[⁄ Hô[[›ôJ]
N¬àT‘”—“JQÀîÿ‹ôY[ú⁄›	\Œà	\»ã]⁄»»úÿ]ôYààëêRSQäN¬àô]\õà⁄Œ¬üBÇú›]X»õ⁄Y]ó‹⁄⁄[ó⁄õÿäõ⁄Y
òJH à
]ô[‹\àùZ[ H““Sà”ã”—ëà[àH€\‹⁄X»ÿ[YH
ã¬û¬à
õ⁄Y
XN¬à€◊‹Ÿ]‹⁄⁄[äïSïSïS
N¬à€◊‹Ÿ]⁄Ÿ^YY
ò[ŸJN» à
⁄⁄[óÿ€\‹⁄X◊€ÿYŸ]»]YÿZ[à⁄[àH⁄⁄[à\»\ŸY
H
ã¬à⁄⁄[óÿ€\‹⁄X◊€ÿY
◊Ÿÿ[YWŸö[JN¬à€◊‹⁄⁄[ó⁄X€€ú◊€Ÿôä◊Ÿ]ó⁄X€€ú◊€ŸôäN¬à€◊Ÿõ‹òŸW‹X›\ôJ
N¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y]ZX⁄◊€Y[ùWÿõŸJõ⁄Y
N¬ú›]X»õ⁄Y]ZX⁄◊Ÿ\‹^W€Y[ùJõ⁄Y
N¬ú›]X»õ⁄Y]ZX⁄◊€Y[ùJõ⁄Y
Bû¬à◊⁄[ó‹]ZX⁄»HùYN¬à]ZX⁄◊€Y[ùWÿõŸJ
N¬à◊⁄[ó‹]ZX⁄»Hò[ŸN¬àYà
◊‹⁄›ò\ó€€äH»◊‹⁄›ò\ó‹ôYò]»HùYN»Yà
◊‹ô\Ÿ[ù‹ô\JHŸ[X\‹ôQ⁄]ôJ◊‹ô\Ÿ[ù‹ô\JN»BüBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y]ZX⁄◊€Y[ùWÿõŸJõ⁄Y
Bû¬à€€ú›[ùô]ö[›\◊ÿ\ôXHH◊ÿ\ôXN¬à€€ú›õ€€ô]ö[›\◊ÿ€‹õô\ú»H◊‹õ›[ôÿ€‹õô\úŒ¬àW⁄€
◊‹W›ZKùYJN¬à◊ÿùó€X\⁄»H¬à◊‹ô\Ÿ[ù€€àHò[ŸN¬à⁄[H
◊‹ô\Ÿ[ù[ô Hï\⁄—[^JT◊’◊’P“‘ äJN¬àYà
◊€Ÿ€Ÿôó‹⁄›€äH»›◊‹›Ÿ\äò[ŸJN»◊€Ÿ€Ÿôó‹⁄›€àHò[ŸN»[ô[›ÿZŸW€õ› 
N»ú‹Ÿ\‹^WÿúöY⁄ô\‹◊‹Ÿ]
◊ÿúöY⁄ô\‹ N»Bà⁄YôYàSPSëT’’RW’êP—BàT‘”—“JQÀïRW’êSî“US”ã	[]ZX⁄ÀY[ù\ã[ùò[Y]K\⁄Y›»ãà
€ô»€ô Y\‹›[Y\óŸŸ]›[YJ
JN¬àŸ[ôYÇà◊›õŸŸ\ôX›HùYN¬à◊Ÿ\ôX›‹›ö\›ò[YHò[ŸN¬à◊€YY][WŸòó›ò[YHò[ŸN» à◊ŸòàôX€€Y\»H\ôX›Y[ùI‹»›ÿ\YX€€‹à⁄Y›Àà
ã¬à[ùŸ[H¬àõ€€ô\›\ùÿ\õYYHò[ŸK^‹ùÿ\õYYHò[ŸK⁄[ÿ\õYYHò[ŸKŸôóÿ\õYYHò[ŸN¬à
õ⁄Y
X⁄[ÿ\õYY» à
PR—H“Sà]ô[‹\àùZ[»€õJH
ã¬à⁄[H
JH¬à⁄\à^ÃçK‹ÃçN¬à\›⁄][J^⁄^ô[Ÿà^P◊—VêT»à–SQHãèàäN¬à€€ú›õ€€ÿ\ôHH]⁄€õ›€ä
H
◊ÿ€»	âà
€◊⁄\◊Ÿ]ö[

H€◊Ÿ^ó›€€ 
JJN» à
]ö[€›⁄NàVê–TëH»Vë‘ì’ H
ã¬àYà
ÿ\ôJH\›⁄][J‹⁄^ô[Ÿà‹P◊’””»àVï””»ãèàäN¬à⁄\àÃçN»\›⁄][J⁄^ô[ŸàP◊—»à»ãèàäN¬à€€ú›⁄\à
úú»Hô\›\ùÿ\õYY»P◊‘ëT’TïàëT’TïààQ–RSàààP◊‘ëT’TïàëT’Tïì”Hé¬à€€ú›⁄\à
ûH^‹ùÿ\õYY»P◊—V‘ïàV‘ïààQ–RSàààP◊—V‘ïàV‘ï–UëHé¬à à][H\›ùZ[\à\‹ŒàYÀ€»‹[€ò[][\»
⁄[ùÀ\›][\ Hÿ[à€€YH[ô€»
ã¬à[ù[H»W‘’—Tì—ëàHLN¬à[ù[H»W—T‘VKW—VêTÀW‘“SïÀW—ÀW–ïSTW—”QSïKW‘“’W“PTïW‘”êTKW‘”êTLW‘““P””îÀW‘““SãW—P“SW‘URUW‘ëT’TïW—V‘ïN¬à€€ú›⁄\à
ö][\÷ÃåóN»[ùY÷ÃåóKàH¬à][\÷€óHHP◊‘–‘ëQSààT‘VHàé»Y÷€ä ◊HHW—T‘VN¬à][\÷€óHH^»Y÷€ä ◊HHW—VêTŒ¬à àX›[€ú»ô[›»HŸ][ô‹»
ôY‹õ›\YåçãLLãLåK›€ô\äH
ã¬àYà
ÿ\ôJH»][\÷€óHH‹»Y÷€ä ◊HHW‘“SïŒ»BàYà
◊ÿ€»»€◊⁄\◊ŸöY›\ô\ 
Hà◊›N»◊Ÿÿ[YWŸ\ä
HOHïSà◊Ÿ]öXŸJ◊Ÿ[]JHOHïS
H»][\÷€óHH»Y÷€ä ◊HHW—Œ»BàYà
◊Ÿ[]H	âà\◊›N	âà\◊ÿ€»	âà◊Ÿ[]KOô]ãõôò◊‹çLLäH»][\÷€óHHP◊”ëê»àïSTé»Y÷€ä ◊HHW–ïST»H à
H»J H
ã¬àYà
◊ÿ€»	âà◊ÿ€◊⁄[ôõ»	âà◊ÿ€◊⁄[ôõÀOö⁄[ôOH”◊—UíS
H»][\÷€óHHP◊‘VHà–SQHQSïHé»Y÷€ä ◊HHW—”QSïN»H à
H€ôHÿ[YI‹»Y[ùHŸ^JH
ã¬à][\÷€óHH⁄›ò\ó‹‹‹⁄XõJ
H»P◊––SQTêHà–‘ëQSî“’ààP◊––SQTêHà–‘ëQSî“’Sà‘»é»Y÷€ä ◊HHW‘“’¬à⁄Yà‘êSQSTOH¬à][\÷€óHHî”êT“’SàT»é»Y÷€ä ◊HHW‘”êTN¬à][\÷€óHHî”êT“’SàL»é»Y÷€ä ◊HHW‘”êTL¬àŸ[ôYÇà⁄Yà—Uì—»‘êSQSTOH¬à⁄\à⁄VÃçN» à]ô[‹\àùZ[Œà€€\\ôHH⁄⁄[â‹»X€€ú»⁄]›\àùZ[Z[à€ô\»
ã¬àYà
◊ÿ€»	âà€◊‹⁄⁄[ó⁄X€€ú◊⁄]ôJ
JH»\›⁄][J⁄K⁄^ô[Ÿà⁄Kî““SàP””î»ã◊Ÿ]ó⁄X€€ú◊€Ÿôà»ì—ëàààì”àäN»][\÷€óHH⁄N»Y÷€ä ◊HHW‘““P””îŒ»Bà⁄\à⁄÷ÃçN¬àYà
◊ÿ€ H¬à\›⁄][J⁄À⁄^ô[Ÿà⁄Àî““Sàã◊Ÿ]ó€õ‹⁄⁄[à»ì—ëàààì”àäN»][\÷€óHH⁄Œ»Y÷€ä ◊HHW‘““Sé¬àBàYà
◊ÿ€»	âà◊ÿ€◊⁄[ôõ»	âà◊ÿ€◊⁄[ôõÀOö⁄[ôOH”◊—Q“JH¬à][\÷€óHH⁄[ÿ\õYY»ìPR—H“SààQ–RSàààìPR—H“S
T’
Hé»Y÷€ä ◊HHW—P“S¬àBàŸ[ôYÇà◊€\›‹Ÿ\Hé» à[ôHXõ›ôH–UëH	àURU»ëT’Tïì”H»V‘ï–UëK⁄X⁄›^H\›
ã¬à][\÷€óHHP◊‘URUàVUé»Y÷€ä ◊HHW‘URU¬à][\÷€óHHŸôóÿ\õYY»P◊‘’—Tàà—ëéààQ–RSàààP◊‘’—Tàà’—Tà—ëàé»Y÷€ä ◊HHW‘’—Tì—ëé» à
åçãLLãLåã›€ô\äH
ã¬à][\÷€óHHúŒ»Y÷€ä ◊HHW‘ëT’Tï¬àYà
\◊›N	âà\◊ÿ€ H»][\÷€óHH»Y÷€ä ◊HHW—V‘ï»H à
Nà^‹ù]\é»€\‹⁄X‹ŒàHì”H\»ô]ô\à‹ö][äH
ã¬àYà
Ÿ[èHäHŸ[H¬à[ùàHù[ó€\›
P◊‘URP“»àURP“»QSïHã][\ÀãŸ[
N¬à◊€\›‹Ÿ\HLN¬àYà
à
HúôXZŒ» àŒàòX⁄»»Hÿ[YH
ã¬àŸ[Hé¬à[ùYHY÷‹óN¬à⁄Yà‘êSQSTOH¬àYà
YOHW‘”êTHYOHW‘”êTL
H»◊‹€ò\ÿ]H\‹›[Y\óŸŸ]›[YJ
H
»
YOHW‘”êTH»LàL
N»úôXZŒ»H à€‹ŸN»€ò\⁄›]\à
ã¬àŸ[ôYÇàYà
YOHW—T‘VJH]ZX⁄◊Ÿ\‹^W€Y[ùJ
N¬à[ŸHYà
YOHW—VêT H»Yà
ÿ[YW€Y[ùJ
JHúôXZŒ»Bà[ŸHYà
YOHW‘“Sï H»Yà
]›€€◊€Y[ùJ
JHúôXZŒ»Bà[ŸHYà
YOHW— H»Yà
◊ÿ€ HöY›\ô\◊€Y[ùJ
N»[ŸH◊€Y[ùJ
N»Bà[ŸHYà
YOHW–ïST
H¬à àH»J»ïST
ù\õ›[öZ…‹»ò]]ôHïST»úõ€HHY[ùH⁄[òŸHåçãLLãLNKÿ\»Hà»›X⁄€
NàHÿ[YBà
à]\›ôH€à]»€YHõ€€H⁄]H]]ÿZŸN»Hô\]Y\›ÿZ]»\»»õ‹à]Yù\àHY[ùH€‹Ÿ\»
ã¬àYà
]çWÿõW››X⁄ÿ[›ŸY

H	âà]çWÿõWÿù\ﬁJ
JH¬à€€€\Ÿ P◊”ëê»àïSTãêïST”‘í‘»”àH”QH–‘ëQSà“SHS’TàUT»U–R—Kà”»TëHSëñHQ–RSãàãïS
N¬à€€ù[ùYN¬àBàçWÿõWÿù[\‹ô\]Y\›
\‹›[Y\óŸŸ]›[YJ
JN¬àúôXZŒ¬àBà[ŸHYà
YOHW‘““SäH» àô[ÿYH⁄⁄[à
‹àõ€ôJNà[][]‹à]\ŸYô]ŸY[à›\»
ã¬à◊Ÿ]ó€õ‹⁄⁄[àH\◊Ÿ]ó€õ‹⁄⁄[é¬à[]Wÿÿ[
]ó‹⁄⁄[ó⁄õÿãïS
N¬à⁄⁄[ó‹⁄[‹ô\\ôJ◊Ÿÿ[YWŸö[K◊ÿ€»»àäN¬à⁄[€ÿY
◊Ÿÿ[YWŸö[JN¬àBà⁄Yà—Uì—»‘êSQSTOH¬à[ŸHYà
YOHW—P“S
H¬àYà
X⁄[ÿ\õYY
H»⁄[ÿ\õYYHùYN»€€ù[ùYN»Bà€◊ŸWÿ⁄[Ÿ]ä
N¬àúôXZŒ¬àBàŸ[ôYÇà[ŸHYà
YOHW‘““P””î H»◊Ÿ]ó⁄X€€ú◊€ŸôàH\◊Ÿ]ó⁄X€€ú◊€Ÿôé»€◊‹⁄⁄[ó⁄X€€ú◊€Ÿôä◊Ÿ]ó⁄X€€ú◊€ŸôäN»◊‹⁄⁄[ó⁄WŸ\ùHHùYN»Bà[ŸHYà
YOHW—”QSïJH»€◊Ÿ]ö[€Y[ùJ
N»úôXZŒ»H àòX⁄»»Hÿ[YK⁄X⁄‹[ú»]»Y[ùH
ã¬à[ŸHYà
YOHW‘“’
H» à›X⁄ù]€àò\à
ãåMàõ‹õX[⁄^ôJH‹àH»»€›[ù›€à
ã¬àYà
⁄›ò\ó‹‹‹⁄XõJ
JH◊‹⁄›ò\ó‹ô\HHùYN¬à[ŸH»◊‹⁄›‹⁄›»H»◊‹⁄›ÿ]H\‹›[Y\óŸŸ]›[YJ
H
»Ã»BàúôXZŒ¬àH àòX⁄»»Hÿ[YK€›[ù›€à
ã¬à[ŸHYà
YOHW‘URU
H»◊‹]Z]‹ô\HHùYN»úôXZŒ»Bà[ŸHYà
YOHW‘’—Tì—ëäH» àX]ôHHÿ[YH
ÿ]ôY\»\›X[
K[à›⁄]⁄Ÿôàúõ€HHY[ù\»
ã¬àô\›\ùÿ\õYYHò[ŸN»^‹ùÿ\õYYHò[ŸN¬àYà
[Ÿôóÿ\õYY
H»Ÿôóÿ\õYYHùYN»€€ù[ùYN»BàT‘”—“JQÀî]ZX⁄»Y[ùH–UëH	à’—Tà—ëàäN¬à◊‹›Ÿ\ó‹ô\HHùYN»úôXZŒ¬àH àÿ[YW€€‹X]ô\»Hÿ[YNàÿ]ô\ÀòX⁄»»Hì”H\›
ã¬à[ŸHYà
YOHW‘ëT’Tï
H¬à^‹ùÿ\õYYHò[ŸN»Ÿôóÿ\õYYHò[ŸN¬àYà
\ô\›\ùÿ\õYY
H»ô\›\ùÿ\õYYHùYN»€€ù[ùYN»H à\⁄»€òŸH[‹ôH
ã¬àYà
◊ÿ€ H€◊‹ô\›\ù

N»[ŸHYà
◊›N
HN‹ô\›\ù

N»[ŸHÿ[YW‹ô\›\ù

N¬àúôXZŒ¬àH[ŸHYà
YOHW—V‘ï
H¬àô\›\ùÿ\õYYHò[ŸN»Ÿôóÿ\õYYHò[ŸN¬àYà
Y^‹ùÿ\õYY
H»^‹ùÿ\õYYHùYN»€€ù[ùYN»Bà◊Ÿ^‹ù‹ô\HHùYN»úôXZŒ» àÿ[YW€€‹X]ô\»Hÿ[YNàÿ]ôK[à^‹ù
ã¬àBàô\›\ùÿ\õYYHò[ŸN»^‹ùÿ\õYYHò[ŸN»⁄[ÿ\õYYHò[ŸN»Ÿôóÿ\õYYHò[ŸN¬àBà⁄YôYàSPSëT’’RW’êP—BàT‘”—“JQÀïRW’êSî“US”ã	[]ZX⁄ÀY^]ô\›‹ôKYÿ[YHãà
€ô»€ô Y\‹›[Y\óŸŸ]›[YJ
JN¬àŸ[ôYÇà◊›õŸŸ\ôX›Hò[ŸN¬àYà
◊ÿ\ôXHOHô]ö[›\◊ÿ\ôXH◊‹õ›[ôÿ€‹õô\ú»OHô]ö[›\◊ÿ€‹õô\ú H¬à àHY[ùH[ôXYHô\Z[ùYH›]\à\ôXH€àH⁄^ôH‹à€‹õô\Çà
à⁄[ôŸKàô\›‹ôH€õH]»õ‹ô\àò[ôŒ»Hÿ[YH›€ú»HŸ[ùôKà
ã¬àô^ô[Ÿò] 
N¬àBà àŸY\Hô]ö[›\»^[»ö\⁄XõH[ù[Hõ‹òŸYÿ[YHúò[YHô\XŸ\¬à
à[Kà]ù[⁄^ôHHô^ô[X^H[€»ôYY»ôHô\›‹ôYà
ã¬àYà
◊ÿ\ôXHOHô]ö[›\◊ÿ\ôXH	âà◊‹õ›[ôÿ€‹õô\ú»OHô]ö[›\◊ÿ€‹õô\ú»	âÇàJYY][W€Y[ùWÿX›]ôJ
H	âà◊ÿ\ôXH–‘ó’ JHô^ô[Ÿò] 
N¬à◊ÿ€ÿ⁄◊‹ôYò]»HùYN¬à◊ÿò\ú◊‹ôYò]»HùYN¬à◊‹⁄›◊ÿ[HùYN¬à◊ÿò]‹ôYò]»HùYN¬à◊‹ô\Ÿ[ù€€àHùYN¬àŸ[X\‹ôQ⁄]ôJ◊‹ô\Ÿ[ù‹ô\JN¬àW⁄€
◊‹W›ZKò[ŸJN¬üBÇã à–‘ëQSà›Xã[Y[ùNàÿ]\ò][€ã—⁄Y\ã\‹^H[ŸK‹öY[ù][€ãà
ã¬ã àQSïH””’Tà
åçãLLãLäNàà]»H[YH€à]€òŸH
H\›ôYò]‹»[à]
K»X]ô\Œ»ÿ]ôY⁄[à⁄[ôŸYà
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y[YW‹X⁄ õ⁄Y
Bû¬à àôYH€€›\ú»\à[H⁄›»HòX⁄Ÿ‹õ›[ôY⁄Y⁄[ô^à
ã¬à‘›]X◊ÿ\‹Ÿ\ù
SQW”à
à»Hçï[YH›ÿ]⁄\»^ŸYY[]Hÿ\X⁄]HäN¬àZ[ùMó›ÿ]ôY’SQW”à
à◊N¬àõ‹ä[ùOL⁄OSQW”äåŒ  ⁄JHÿ]ôY⁄WOVS÷’Ã
⁄KMN¬àõ‹ä[ùOL⁄OSQW”é  ⁄JH¬àS÷’Ã
⁄JåÀMOUSQT÷⁄WKò÷ÃN¬àS÷’Ã
⁄Jå ÃKMOUSQT÷⁄WKò÷Ã◊N¬àS÷’Ã
⁄Jå ÃãMOUSQT÷⁄WKò÷ÃóN¬àBà[ùŸ[\◊›[YN¬à[ùç›[Lô\X]L¬àõ€€ôYò]œ]ùYK⁄‹Ÿ[èYò[ŸN¬à⁄[JJH¬àYäôYò] H¬àôYò]œYò[ŸN¬àõŸÿ€X\ä
N¬àŸ][ô‹◊Ÿ‹öY‹›\ù
ï[YHäN¬àYà
◊Ÿ‹öY€YY][JH¬à◊Ÿ‹öY‹›ÿ]⁄‹›\ùH»◊Ÿ‹öY‹›ÿ]⁄Ÿ[ôHSQW”é¬à◊Ÿ‹öY‹›ÿ]⁄‹Ÿ[X›YHŸ[»◊Ÿ‹öY‹›ÿ]⁄ÿ€€ôö\õYYH◊›[YN¬à◊Ÿ‹öY‹›ÿ]⁄›[YHHùYN¬àH[ŸHõ‹ä[ùOL⁄OSQW”é  ⁄JH¬à[ùM  IM
JåÕÀOMåä KÕ
Jåç¬àYäOO\Ÿ[
HõŸ‹ôX›
LãKLãÕåãäN¬à[ŸHYäOO\◊›[YJHõŸ‹ôX›
LKKLKÃãåJN¬àõŸ‹ôX›
KÃN
Z[ù›
J’Ã
⁄Jå JN¬àõŸ‹ôX›
JÃLãåãã
Z[ù›
J’Ã
⁄Jå ÃJJN¬àõŸ‹ôX›

ÃåãJÃLãã
Z[ù›
J’Ã
⁄Jå ÃäJN¬àBàŸ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù

N¬à◊Ÿ‹öY‹›ÿ]⁄Ÿ[ôH¬àBàZ[ù››€èZŸ^\◊‹€

N¬à[ùç›õ›œY\‹›[Y\óŸŸ]›[YJ
N¬àYä›€à	à
HúôXZŒ¬àYä›€à	àäH»⁄‹Ÿ[è]ùYN»úôXZŒ»BàYä›€à	àJH»Ÿ[JŸ[
ÃJIUSQW”é»[\ô\X][õ›Œ»ôYò]œ]ùYN»Bà[ŸHYä[	âà
◊⁄Ÿ^\»	àJH	âàõ›ÀZ[ç	âàõ›À\ô\X]éL
H¬àŸ[JŸ[
ÃJIUSQW”é»ô\X][õ›Œ»ôYò]œ]ùYN¬àH[ŸHYäJ◊⁄Ÿ^\»	àJJH[L¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàõ‹ä[ùOL⁄OSQW”äåŒ  ⁄JHS÷’Ã
⁄KMO\ÿ]ôY⁄WN¬àYä⁄‹Ÿ[à	âàŸ[O\◊›[YJH¬à◊›[YO\Ÿ[¬à[YWÿ\J
N¬àùú◊⁄[ôW›ùúŒ¬àYäùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ‘íUK	õùú OOQT‘”“ H¬àùú◊‹Ÿ]‹›äùúÀù[Y[ò[YHãSQT÷‹◊›[YWKõäN¬àùú◊ÿ€€[Z]
ùú N»ùú◊ÿ€‹ŸJùú N¬àBàBüBÇã à—QëëP’^Z[ô\ú»
›€ô\àåçãLLãLLJH
ã¬ú›]X»õ⁄YŸŸû⁄[ôõ [ù Bû¬à⁄YàP””ëíQ◊’SPSëT’–ì–Të”—MMàYà
YY][W€Y[ùWÿX›]ôJ
JH¬à›]X»€€ú›⁄\à
ò€€ú›÷—ñ”óVÕHH¬à»ìì»UTìà’ëTàãïHP’TëKàãê‘íT‘RSàãîVSÀààKà»ëêRSïTí»SëT»ãêëU—QSàVSÀàãìQ“T’—”“ÀàãààKà»ëTí»–T»Tì’SëãëPP“VSR—HãîëPS–‘ëQSîÀàãäëP””SQSëQ
HàKà»îëQSëìQHãëQ—T»”àVSÀàãì—”“»T”‘—KàãààHN¬àõ‹à
[ùOL⁄O⁄J  HYà

ë÷⁄◊V⁄WJH‹öY›^
÷⁄◊V⁄WKçç
⁄JåéKMããò[ŸJN¬àô]\õé¬àBàŸ[ôYÇà⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMà›]X»€€ú›⁄\à
ò€€ú›—ñ”óVÕHH¬à»ìì»UTìà’ëTàHãîP’TëKàãäëP””SQSëQ
HãààKà»ëTí»–T»ì’SëPP“ãîVSàëQQ»“VëHãî“Tî»’Tï“T—Hãìì»UTìãààKà»îëQSëìQHQ—T»”àãëPP“VSàëQQ»“VëHãî“Tî»’Tï“T—Hãìì»UTìãààHN¬à€€ú›[ùH¬àŸ[ŸBà›]X»€€ú›⁄\à
ò€€ú›—ñ”óVÕHH¬à»ìì»UTìà’ëTàHãîP’TëNà‘íT‘RSàãîVSÀàãààKà»êHêRSïTí—TàSëHãêëU—QSàHVSÀàãïHQ“T’—”“ÀàãààKà»ëTí»–T»ì’SëPP“ãîVSR—HHëPSãî–‘ëQSîÀàãäëP””SQSëQ
HàKà»êHëQSëHìQHQ—Hãì”àPP“VSR—HSàãì——QSàT”‘—KàãààHN¬à€€ú›[ùH¬àŸ[ôYÇàõ‹à
[ùHH»H»J  HõŸ›^‹€X[ÿŸ[ù\ä◊€‹ﬁH
»»
»H
àLK⁄◊V⁄WKäN¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YŸŸû‹X⁄ õ⁄Y
Bû¬à[ù›\àHû⁄[ô^

N¬à[ùàH‹[€ó‹X⁄ P◊—‘íQà—QëëP’ã——ñ”êSQKñ”ã›\ãŸŸû⁄[ôõ N¬àYà
àèH	âààñ”à	âààOH›\äH¬à◊€ŸŸûHñ’êS‹óN»◊Ÿûÿ⁄‹Ÿ[àHùYN¬àŸŸûÿ\J
N¬àÿ]ôWŸõY õŸûã◊€ŸŸû
N¬àBüBú›]X»õ⁄YŸÿ€€›\ú◊›ŸŸ€Jõ⁄Y
H à—””’Tî»”à»—ëà
åçãLLãLMJH
ã¬û¬à◊€Ÿÿ€€›\ú»H\◊€Ÿÿ€€›\úŒ¬àŸŸûÿ\J
N¬àÿ]ôWŸõY õŸ€€ã◊€Ÿÿ€€›\ú N¬üBã àSïSî“UNàà›\»Vàñà÷àV[àXŸH
›€ô\àåçãLLãLLNàõ»Ÿ\\ò]H\›
H
ã¬ú›]X»õ⁄Y^[‹›ô[ô›‹›\
õ⁄Y
Bû¬à◊Ÿö[\ó‹›ô[ô›H◊Ÿö[\ó‹›ô[ô›	H»
»N¬à€€›\ó€]ÿùZ[

N» à
H‘íQ	‹»\ö€ô\‹»õ€›‹»SïSî“UH€ H
ã¬à◊‹⁄›◊ÿ[HùYN¬àÿ]ôWŸõY ú^‹›ô[ô›ã◊Ÿö[\ó‹›ô[ô›
N¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YŸ€Y[ùJõ€€€\‹⁄X Bû¬à[ùŸ[L¬àõ‹äŒ H¬à⁄\à€€‹ñÃçKYôôX›ÃçK[ù[ú⁄]VÃçK⁄[ÃçN¬à\›⁄][J€€‹ã⁄^ô[Ÿà€€‹ãê””‘àã◊€Ÿÿ€€›\úœ»ì”àéàì—ëàäN¬à\›⁄][JYôôX›⁄^ô[ŸàYôôX›ëQëëP’ã——ñ”êSQVŸû⁄[ô^

WJN¬à\›⁄][J[ù[ú⁄]K⁄^ô[Ÿà[ù[ú⁄]KíSïSî“UHãíSTó‘’ëSë’”êSQV‹◊Ÿö[\ó‹›ô[ô›LWJN¬à\›⁄][J⁄[⁄^ô[Ÿà⁄[ì”à“Sã◊ÿõ‹ô\óŸû»ì”àéàì—ëàäN¬à€€ú›⁄\à
ö][\÷ÕN»[ùY÷ÕKèL¬à][\÷€óOX€€‹é⁄Y÷€ä ◊OL¬àYäX€\‹⁄X H¬à][\÷€óOYYôôX›⁄Y÷€ä ◊OLN¬àYäŸŸû⁄\◊‹]\õä
JH⁄][\÷€óOZ[ù[ú⁄]N⁄Y÷€ä ◊OLéﬂBàYä◊€ŸŸûOQñ”—ëäH⁄][\÷€óO\⁄[⁄Y÷€ä ◊OLŒﬂBàBàYäŸ[è[äHŸ[[ãLN¬à[ùè\ù[ó€\›
ì—ã][\ÀãŸ[
N¬àYäè
Hô]\õé¬àŸ[\é¬à›⁄]⁄
Y÷‹óJH¬àÿ\ŸHàŸÿ€€›\ú◊›ŸŸ€J
N»úôXZŒ¬àÿ\ŸHNàŸŸû‹X⁄ 
N»úôXZŒ¬àÿ\ŸHéà^[‹›ô[ô›‹›\

N»úôXZŒ¬àÿ\ŸHŒà◊ÿõ‹ô\óŸûH\◊ÿõ‹ô\óŸû»ÿ]ôWŸõY òõ‹ôûã◊ÿõ‹ô\óŸû
N¬à◊ÿò\ú◊‹ôYò]œ\◊ÿ€ÿ⁄◊‹ôYò]œ\◊ÿò]‹ôYò]œ]ùYN»úôXZŒ¬àBàBüBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Yÿ‹ôY[ó€Y[ùJõ€€[óŸÿ[YJBû¬à[ùŸ[L¬à⁄[JJH¬à⁄\àﬁñÃçKÿVÃçKÃçK÷ÃçKñÃLóN¬à\›⁄][Jﬁã⁄^ô[Ÿàﬁãî“VëHã“VëW”PëS‹⁄^ôW⁄[ô^

WJN¬à€úö[ùäã⁄^ô[ŸàãâY	IHã◊ÿ€€›\äN¬à\›⁄][JÿK⁄^ô[ŸàÿKïíUíQãäN¬à€€ú›õ€€€œZ[óŸÿ[YH	âà◊ÿ€Œ¬àYä€ H\›⁄][J⁄^ô[ŸàîSUHã‹[€ò[YJ◊ÿ‹[‹Ÿ[
JN¬àYä€ H\›⁄][JÀ⁄^ô[ŸàÀê’T’”H””’Tî»ãèàäN¬à€€ú›⁄\à
ö][\÷ÕWN⁄[ùY÷ÕWKèL¬àYä[óŸÿ[YJH⁄][\÷€óO\ﬁé⁄Y÷€ä ◊OLﬂBà][\÷€óOHì—àé⁄Y÷€ä ◊OLN¬à][\÷€óO\ÿN⁄Y÷€ä ◊OLé¬àYä€ H⁄][\÷€óO\⁄Y÷€ä ◊OLŒﬂBàYä€»	âà◊ÿ‹[‹Ÿ[OP‘S–’T’”JH⁄][\÷€óO\Œ⁄Y÷€ä ◊OMﬂBàYäŸ[è[äHŸ[[ãLN¬à[ùè\ù[ó€\›
îP’TëHã][\ÀãŸ[
N¬àYäè
Hô]\õé¬àŸ[\é¬à›⁄]⁄
Y÷‹óJH¬àÿ\ŸHà⁄^ôW‹X⁄ 
N»úôXZŒ¬àÿ\ŸHNàŸ€Y[ùJ€ N»úôXZŒ¬àÿ\ŸHéàÿ]\ò][€óŸY]
[óŸÿ[YJN»úôXZŒ¬àÿ\ŸHŒà◊›]W‹öY⁄HïT»–SQHé»[]W‹X⁄ 
N»◊›]W‹öY⁄SïS»úôXZŒ¬àÿ\ŸHà[]Wÿ›\›€J
N»úôXZŒ¬àBàBüBÇã à—USë‘»àQSïT»
åçãLLãLåJNà›»[XSô\›	‹»›€àY[ù\»€⁄»
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YYY][Wﬁõ€ôWÿ€€‹ó‹X⁄ [ùõ€ôJBû¬àYà
õ€ôHOHäH¬à€€ú›⁄\à
ú⁄\\÷◊HH»ï“QHãê””TP’üN¬à[ù⁄\HHù[ó€\›
P◊‘“Sà“S“THã⁄\\Àã◊€YY][W›Y⁄
N¬àYà
⁄\H
Hô]\õé¬à◊€YY][W›Y⁄H⁄\HOHN¬àÿ]ôWŸõY ú⁄[Y⁄ã◊€YY][W›Y⁄
N¬àY[ùW‹⁄[‹ô[X\ŸJ
N¬à◊€YY][W€Y[ùW‹⁄[HùYN¬àùú◊⁄[ôW›ùúŒ¬àYà
ùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ‘íUK	õùú HOHT‘”“ H¬àùú◊‹Ÿ]⁄LÃäùúÀõY[ù\⁄[ãJN¬àùú◊ÿ€€[Z]
ùú N»ùú◊ÿ€‹ŸJùú N¬àBàô]\õé¬àBàYà
õ€ôHõ€ôHàJHô]\õé¬àZ[ùMó›
ùò[YHHõ€ôH»	ú◊€YY][W€›]⁄YHà	ú◊€YY][W⁄[ú⁄YN¬à[ù›\úô[ùLô\›LOÃ¬àõ‹ä[ùOL⁄Oç  ⁄JH¬àZ[ùMó›œP‘S‘’–U“⁄WN¬à[ùèJ
ùò[YOèåLJKJœèåLJKœJ

ùò[YOèçJIçå KJ
œèçJIçå KèJ
ùò[YIåÃJKJ…åÃJN¬à[ùM
úäúäŸ ô Õ
òäòé¬àYäô\›
H»ô\›Y»›\úô[ùZN»BàBàõ€€ÿ\◊Ÿ[òXõY\◊€YY][W€Y[ùW‹⁄[¬àZ[ùMó›
õ€ÿ\ù\◊€Y[ùW‹⁄[ÿ\ù¬àõ€€ÿ\◊‹›\‹[ôY\◊€Y[ùW‹⁄[‹›\‹[ôY¬à◊€Y[ùW‹⁄[‹›\‹[ôY]ùYN¬à◊€YY][W€Y[ùW‹⁄[]ùYN¬à◊€Y[ùW‹⁄[ÿ\ùSïS¬à◊ÿ€€›\ó‹ô]öY]◊›\ôŸ]]ò[YN¬à[ù⁄⁄XŸOX€€›\óŸ‹öY‹X⁄ õ€ôH»ì›]⁄YHààí[ú⁄YHã‘S‘’–U“ç›\úô[ù
N¬à◊ÿ€€›\ó‹ô]öY]◊›\ôŸ]SïS¬à◊€Y[ùW‹⁄[ÿ\ù[€ÿ\ù¬à◊€Y[ùW‹⁄[‹›\‹[ôY]ÿ\◊‹›\‹[ôY¬à◊€YY][W€Y[ùW‹⁄[]ÿ\◊Ÿ[òXõY¬à◊€YY][WŸòó›ò[YYò[ŸN¬àYä⁄⁄XŸO
Hô]\õé¬à
ùò[YOP‘S‘’–U“ÿ⁄⁄XŸWN¬àÿ]ôWŸõY õ€ôH»ú⁄[›]⁄YHààú⁄[[ú⁄YHã
ùò[YJN¬à àH€€›\à⁄⁄XŸHŸ[X›»H€À]€ôH⁄[à
ã¬àY[ùW‹⁄[‹ô[X\ŸJ
N¬à⁄\à
ò⁄‹Ÿ[óŸö[O^õ€ôO‹◊€Y[ùW‹⁄[€›]⁄YWŸö[Nú◊€Y[ùW‹⁄[Ÿö[N¬à⁄‹Ÿ[óŸö[VÃOL¬à◊€YY][W€Y[ùW‹⁄[HùYN¬àùú◊⁄[ôW›ùúŒ¬àYà
ùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ‘íUK	õùú HOHT‘”“ H¬àùú◊‹Ÿ]⁄LÃäùúÀõY[ù\⁄[ãJN¬àùú◊‹Ÿ]‹›äùúÀõ€ôO»ú⁄[›]ö[HéàõY[ù\⁄[ö[HãàäN¬àùú◊ÿ€€[Z]
ùú N»ùú◊ÿ€‹ŸJùú N¬àBüBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YYY][Wﬁõ€ôWÿ›\›€W‹X⁄ [ùõ€ôJBû¬à[ù[H»PVèMN¬à›]X»V‘êSW–î‘◊–Uà⁄\àö[\÷”PVóVÕçKXô[÷”PVóVÃçN¬à€€ú›⁄\à
õò[Y\÷”PVóN¬à[ù€›[ùL¬àTà
ô\è[‹[ô\äQSïW‘“S◊—TäN¬à›ùX›\ô[ù
ôN¬à⁄[H
\à	âà€›[ùPVà	âà
O\ôXY\ä\äJJH¬à€€ú›⁄\à
õò[YOYKOô€ò[YN¬à⁄^ôW›[è\›õ[äò[YJN¬àYà
ò[YVÃOOIÀâ»ò[YVÃOOI◊…»[èH[èèMç
H€€ù[ùYN¬àYà
›òÿ\ŸX€\
ò[YJ€[ãMãúô»äH	âà›òÿ\ŸX€\
ò[YJ€[ãMãòõ\äJH€€ù[ùYN¬à€úö[ùäö[\÷ÿ€›[ù
 ◊Kçâ\»ãò[YJN¬àBàYà
\äH€‹ŸY\ä\äN¬àYà
X€›[ù
H»€€€\Ÿ P◊‘P‘“Sà’T’”Hãìì»SPQ—T»Sà—ã‘““SîÀ”QSïH“SÀàãïS
N»ô]\õé»Bàõ‹à
[ùOLN⁄O€›[ù⁄J  Hõ‹à
[ùèZN⁄èå	âà›òÿ\ŸX€\
ö[\÷⁄ãLWKö[\÷⁄óJOå⁄ãKJH¬à⁄\à\ÕçN»Y[X‹J\ö[\÷⁄óKç
N»Y[X‹Jö[\÷⁄óKö[\÷⁄ãLWKç
N»Y[X‹Jö[\÷⁄ãLWK\ç
N¬àBà[ù›\úô[ùL¬à€€ú›⁄\à
ò⁄‹Ÿ[óŸö[O^õ€ôO‹◊€Y[ùW‹⁄[€›]⁄YWŸö[Nú◊€Y[ùW‹⁄[Ÿö[N¬àõ‹à
[ùOL⁄O€›[ù⁄J  H¬à⁄[Ÿö[W›]Jö[\÷⁄WKXô[÷⁄WK⁄^ô[ŸàXô[÷⁄WJN¬àò[Y\÷⁄WO[Xô[÷⁄WN¬àYà
\›ò€\
ö[\÷⁄WK⁄‹Ÿ[óŸö[JJH›\úô[ùZN¬àBà[ù⁄‹Ÿ[è\ù[ó€\›
õ€ôO»ì’U“QH’T’”HéàíSî“QH’T’”Hãò[Y\À€›[ù›\úô[ù
N¬àYà
⁄‹Ÿ[è
Hô]\õé¬àY[ùW‹⁄[‹ô[X\ŸJ
N¬à⁄\à
ù\ôŸ]^õ€ôO‹◊€Y[ùW‹⁄[€›]⁄YWŸö[Nú◊€Y[ùW‹⁄[Ÿö[N¬à€úö[ùä\ôŸ]çâ\»ãö[\÷ÿ⁄‹Ÿ[óJN¬à◊€YY][W€Y[ùW‹⁄[]ùYN¬àùú◊⁄[ôW›ùúŒ¬àYà
ùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ‘íUK	õùú OOQT‘”“ H¬àùú◊‹Ÿ]⁄LÃäùúÀõY[ù\⁄[ãJN¬àùú◊‹Ÿ]‹›äùúÀõ€ôO»ú⁄[›]ö[HéàõY[ù\⁄[ö[Hã\ôŸ]
N¬àùú◊ÿ€€[Z]
ùú N»ùú◊ÿ€‹ŸJùú N¬àBàY[ùW‹⁄[‹ô\\ôJ
N¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YYY][Wﬁõ€ôW‹X⁄ [ùõ€ôJBû¬àYà
õ€ôOOLäH»YY][Wﬁõ€ôWÿ€€‹ó‹X⁄ õ€ôJN»ô]\õé»BàYà
õ€ôOõ€ôOåJHô]\õé¬à€€ú›⁄\à
ö][\÷◊O^»ê””‘ààãê’T’”HàüN¬à[ùŸ[X›YL¬à⁄[H

Ÿ[X›Y\ù[ó€\›
õ€ôO»ì’U“QHéàíSî“QHã][\ÀãŸ[X›Y
JOèL
H¬àYà
Ÿ[X›YOL
HYY][Wﬁõ€ôWÿ€€‹ó‹X⁄ õ€ôJN¬à[ŸHYY][Wﬁõ€ôWÿ›\›€W‹X⁄ õ€ôJN¬àBüBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YYY][Wÿ€€›\ó‹X⁄ õ⁄Y
Bû¬à€€ú›⁄\à
ûõ€ô\÷◊HH»íSî“QHàãì’U“QHàãî“THàüN¬à[ùõ€ôO\ù[ó€\›
î“Sãõ€ô\ÀÀ
N¬àYäõ€ôOèL
HYY][Wﬁõ€ôW‹X⁄ õ€ôJN¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YY[ùW‹⁄[‹X⁄ õ⁄Y
Bû¬à[ùŸ[L¬àõ‹äŒ H¬à⁄\àX›]ôVÃçN¬à\›⁄][JX›]ôK⁄^ô[ŸàX›]ôKëSêPìQã◊€YY][W€Y[ùW‹⁄[»ñQT»éàìì»äN¬à€€ú›⁄\à
ö][\÷◊O^»íSî“QHàãì’U“QHàãî“THàãX›]ô_N¬à[ùè\ù[ó€\›
î“Sã][\ÀŸ[
N¬àYäè
Hô]\õé¬àŸ[\é¬àYäè HYY][Wﬁõ€ôW‹X⁄ äN¬à[ŸH¬à◊€YY][W€Y[ùW‹⁄[H\◊€YY][W€Y[ùW‹⁄[¬àY[ùW‹⁄[‹ô[X\ŸJ
N¬àÿ]ôWŸõY õY[ù\⁄[ã◊€YY][W€Y[ùW‹⁄[
N¬àYä◊€YY][W€Y[ùW‹⁄[
HY[ùW‹⁄[‹ô\\ôJ
N¬àBàBüBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YY[ù\◊€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬à⁄[H
JH¬à⁄\àXñÃçKÃçKVÃçKõ÷ÃçN¬à›]X»€€ú›⁄\à
ò€€ú›PñÕóHH»îRSàãìQ“ãëTí»ãìSëQãìRQãìSëHàN¬à›]X»€€ú›⁄\à
ò€€ú›ì÷ÕWHH»ì”T’ãìëU—T’ãêKVàãìS‘’ãîëP—SïàN¬à\›⁄][J⁄^ô[ŸàP◊’SQHàSQHãèàäN¬à\›⁄][JK⁄^ô[ŸàKP◊”S””ààS—Hã◊›[YWŸ\ö»»ëTí»ààìQ“äN¬à\›⁄][JXã⁄^ô[ŸàXãP◊”QSïPêTààQSïHêTàãPñ‹◊€Y[ùWÿò\óJN¬à\›⁄][JõÀ⁄^ô[ŸàõÀP◊”‘ëTàà”‘ïãì÷‹◊‹õ€W€‹ô\óJN» à
åçãLLãLåã›€ô\éàÿ\»ì”H‘ëTà[à–SQHT’»ìT’‘ëTàà
»ìS‘’VQQà\»€»⁄YJH
ã¬à€€ú›⁄\à
ò€€ú›][\÷◊HH»KXãõ»N¬à[ùàHù[ó€\›
P◊”QSïPêTààQSïHã][\ÀŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
H[YW‹X⁄ 
N¬à[ŸHYà
àOHJH»◊›[YWŸ\ö»H\◊›[YWŸ\öŒ»[YWÿ\J
N»ÿ]ôWŸõY ô\ö€[ŸHã◊›[YWŸ\ö N»Bà[ŸHYà
àOHäH»›]X»€€ú›[ùëVÕóHH»ãÀKKN» àTí»OàQ“OàSëQOàRQOàSëHOàRSàOàTí»
ã¬à◊€Y[ùWÿò\àHëV‹◊€Y[ùWÿò\óN»ÿ]ôWŸõY õY[ùXò\àã◊€Y[ùWÿò\äN»Bà[ŸHõ€W€‹ô\ó‹›\

N¬àBüBÇã à]ZX⁄»Y[ùHàì‘ëTéà⁄]\»ò]€à\õ›[ôHÿ[YH
⁄[›]\»ò\úÀõ‹ô\à€ÿ⁄Àò]\ûJKà
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Yõ‹ô\ó‹›]\◊€Y[ùJõ⁄Y
Bû¬à›]X»€€ú›⁄\à
ò€€ú›íVÃ◊HH»êUU»ãëTí»ãìQ“àN¬à[ùŸ[H¬à⁄[H
JH¬à⁄\àöVÃçKÿ÷ÃçKúÃçKöX÷ÃçN¬à\›⁄][JöK⁄^ô[ŸàöKP◊’V””àVãíV‹◊ÿõ‹ô\ó⁄[ö◊JN¬à\›⁄][JÿÀ⁄^ô[ŸàÿÀP◊–”–“»à”–“»ã€ÿ⁄◊‹⁄›€ä
H»ì”àààì—ëàäN¬à\›⁄][Jú⁄^ô[ŸàúP◊–êUàTê—Sïã◊ÿò]‹›€€à»ì”àààì—ëàäN¬à\›⁄][JöXÀ⁄^ô[ŸàöXÀP◊–êUàP””àã◊ÿò]⁄X€€ó€€à»ì”àààì—ëàäN¬à€€ú›⁄\à
ò€€ú›][\÷◊HH»öKÿÀúöX»N¬à[ùàHù[ó€\›
P◊‘“Sà’UT»ã][\ÀŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
H»◊ÿõ‹ô\ó⁄[ö»H
◊ÿõ‹ô\ó⁄[ö»
»JH	HŒ»ÿ]ôWŸõY òõ‹ô[ö»ã◊ÿõ‹ô\ó⁄[ö N»Bà[ŸHYà
àOHJHÿ[YWÿ€ÿ⁄◊›ŸŸ€J
N¬à[ŸHYà
àOHäHò]\ûW‹\òŸ[ù›ŸŸ€J
N¬à[ŸHò]\ûW⁄X€€ó›ŸŸ€J
N¬àBüBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Yõ‹ô\ó€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬à⁄[H
JH¬à⁄\à⁄ÃçKÿñÃçN¬à\›⁄][J⁄⁄^ô[Ÿà⁄P◊‘“Sà””’Tî»ãèàäN¬à\›⁄][Jÿã⁄^ô[ŸàÿãP◊“PTïà’UT»êTî»ã◊ÿò\ú◊€€à»ì”àààì—ëàäN¬à⁄\àöVÃçN¬à\›⁄][JöK⁄^ô[ŸàöKP◊–“SàP””î»ã◊Ÿõ€ŸŸÿ[YH»ë–SQHààì’”àäN» à
[ô[ùYà\ùŸà’UT»êTî H
ã¬à€€ú›⁄\à
ö][\÷ÕN»[ùYÕKàH¬à][\÷€óHH⁄»Y€ä ◊HH¬à][\÷€óHHP◊‘“Sà’UT»àé»Y€ä ◊HHé¬àYà
◊Ÿ[]W‹ù[õö[ô H»][\÷€óHHÿé»Y€ä ◊HHN»BàYà
◊Ÿ[]W‹ù[õö[ô»	âà◊ÿò\ú◊€€à	âà\◊ÿ€»	âà◊Ÿõ€ŸõäH»][\÷€óHHöN»Y€ä ◊HHŒ»Bà[ùàHù[ó€\›
P◊‘“Sàì‘ëTàã][\ÀãŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
Y‹óHOH
H⁄[‹X⁄ 
N¬à[ŸHYà
Y‹óHOHJHò\ú◊›ŸŸ€J
N¬à[ŸHYà
Y‹óHOHäHõ‹ô\ó‹›]\◊€Y[ùJ
N¬à[ŸH»◊Ÿõ€ŸŸÿ[YHH\◊Ÿõ€ŸŸÿ[YN»ÿ]ôWŸõY ôõ€Ÿõ€Hã◊Ÿõ€ŸŸÿ[YJN»◊ÿò\ú◊‹ôYò]»HùYN»BàBüBÇã à]ZX⁄»Y[ùHà–SQNà›»Hÿ[YHù[ú»[ô€›[ô»
UQSÀ–SQH‘QQ”–“»÷SêÀêT’QSïT»
YY]À”€äH‹à–‘ëQSà—ëÇà
à
€\‹⁄X»ﬁ\ KïSTSRU
úöY[ô JKà
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ€€ÿ[YW€Y[ùJõ⁄Y
H àùYNà€‹ŸHH]ZX⁄»Y[ùH€»
ïST
H
ã¬û¬à[ùŸ[H¬à⁄[H
JH¬à⁄\à]VÃçK‹÷ÃçKõVÃçKõÃçK⁄÷ÃçK€›[ôÃçKñÃLóN¬à€úö[ùäã⁄^ô[ŸàãâY	IHã◊‹€›[ô
N¬à\›⁄][J€›[ô⁄^ô[Ÿà€›[ôP◊‘”’Sëà”’Sëã◊‹€›[ô»ààì—ëàäN¬à\›⁄][J]K⁄^ô[Ÿà]KP◊–UQS»à”ëHã]Y[◊€ò[YJ◊ÿ]Y[◊€[ŸJJN¬àYà
◊›[YW›ÿ\úèH–SQW‘‘QQ”PV
H€úö[ùäã⁄^ô[ŸàãìPVäN»[ŸH€úö[ùäã⁄^ô[Ÿàãñ	Yã◊›[YW›ÿ\ú
N¬à\›⁄][J‹À⁄^ô[Ÿà‹ÀP◊‘‘QQà–SQH‘QQãäN¬àYà
◊ÿ€ H¬àYà
\◊ÿ€◊€Ÿôó‹ H€úö[ùäã⁄^ô[ŸàãìëUëTàäN¬à[ŸHYà
◊ÿ€◊€Ÿôó‹»	Hå
H€úö[ùäã⁄^ô[ŸàãâY»ã◊ÿ€◊€Ÿôó‹ N»[ŸH€úö[ùäã⁄^ô[ŸàãâYRSàã◊ÿ€◊€Ÿôó‹»»å
N¬à\›⁄][JõK⁄^ô[ŸàõKP◊”UTàà–‘ëQSà—ëàãäN¬àBà\›⁄][Jõ⁄^ô[ŸàõP◊“PTïàïSTSRUã◊ÿù[\ŸúôYH»ì—ëàààì”àäN¬à\›⁄][J⁄À⁄^ô[Ÿà⁄ÀP◊–”–“»à”–“»÷Sê»ã◊ÿ€ÿ⁄◊‹ﬁ[ò»»ì”àààì—ëàäN¬à[ù[H»◊‘”’Së◊–UQSÀ◊‘‘QQ◊—êT’◊–ïST◊–”–“»N¬à€€ú›⁄\à
ö][\÷ÕóN»[ùY÷ÕóKàH¬à][\÷€óHH€›[ô»Y÷€ä ◊HH◊‘”’Së¬à][\÷€óHH‹Œ»Y÷€ä ◊HH◊‘‘QQ» à
åçãLLãLåNàïST[›ôY»H]ZX⁄»Y[ùI‹»X›[€ú H
ã¬à][\÷€óHH⁄Œ»Y÷€ä ◊HH◊–”–“Œ¬à][\÷€óHH]N»Y÷€ä ◊HH◊–UQSŒ¬àYà
◊ÿ€ H»][\÷€óHHõN»Y÷€ä ◊HH◊—êT’»BàYà
◊ÿ€»	âà€◊ŸúöY[ô◊€[ö 
JH»][\÷€óHHõ»Y÷€ä ◊HH◊–ïST»Bà[ùàHù[ó€\›
P◊—VêT»à–SQHã][\ÀãŸ[
N¬àYà
à
Hô]\õàò[ŸN¬àŸ[Hé¬à›⁄]⁄
Y÷‹óJH¬àÿ\ŸH◊‘”’Sëà€›[ôŸY]

N»úôXZŒ¬àÿ\ŸH◊–UQSŒà◊›]W‹öY⁄HïT»–SQHé»]Y[◊‹X⁄ 
N»◊›]W‹öY⁄HïS»úôXZŒ¬àÿ\ŸH◊‘‘QQà◊›[YW›ÿ\úH◊›[YW›ÿ\úèH–SQW‘‘QQ”PV»Hà◊›[YW›ÿ\úèH»–SQW‘‘QQ”PVà◊›[YW›ÿ\ú
àé»úôXZŒ» àHàPVà[€»YŸ\»H]
ã¬àÿ\ŸH◊—êT’à€◊€Ÿôó‹›\

N»úôXZŒ¬àÿ\ŸH◊–”–“Œà€ÿ⁄◊‹ﬁ[ò◊›ŸŸ€J
N»úôXZŒ¬àYò][àù[\€[Z]›ŸŸ€J
N»úôXZŒ¬àBàBüBÇã àT–àíUëH
åçãLLKLåã›€ô\äNàH—ÿ\ô\X\ú»€àH€€\]\à\»HT–àö]ôH
[ûUT–àX\‹»›‹òYŸH€àBà
àT‘ÃãTÃ…‹»T–à‹ù
K€»ì”\»[ôÿ]ô\»ÿ[àôH€‹YY⁄]›]Hÿ\ôôXY\ãàHT–à‹ùX]ô\»]»õ‹õX[à
àŸ\öX[“ïQ»õ€Hõ‹à\À€»X]ö[ô»ô\›\ù»Hõÿ\ôà⁄[HH€€\]\à\»Hÿ\ô[XSô\›Ÿ\»õ›à
à›X⁄]
◊›\ÿóŸö]ôNàõ»ò]\ûHX\ûKõ»Y[ùH€Y\
Kà
ã¬ú›]X»õ⁄Y\ÿóŸö]ôW‹ÿ‹ôY[ä€€ú›⁄\à
ò€€ú›
õ[ô\À[ùã€€ú›⁄\à
ö[ù
Bû¬àõŸÿ€X\ä
N¬àŸ][ô‹◊Ÿ‹öY‹›\ù
P◊’T–ààT–àêSî—ëTàäN¬àYà
◊Ÿ‹öY€YY][JH¬à[ùON€›[ùL¬àõ‹à
[ùOL⁄Oà	âà€›[ù⁄J  H¬à€€ú›⁄\à
ú[[ô\÷⁄WN¬àYà
Jú
H»JœLå»€€ù[ùYN»Bà⁄[H

ú	âà€›[ù
H¬à⁄[H

úOI»	 H
 ‹¬àYà
Jú
HúôXZŒ¬à[ù[èL¬à⁄[H
€[óH	âà[èN
H
 €[é¬àYà
€[óH	âà[èOLN
H¬à[ù›][[é¬à⁄[H
›]å	âàÿ›]HOI»	 HKX›]¬àYà
›]å
H[èX›]¬àBà⁄\àõ›÷ÃåN¬à€úö[ùäõ›À⁄^ô[Ÿàõ›ÀâKäú»ã[ã
N¬à‹öY›^
õ›ÀMãKKçãò[ŸJN¬à
œ[[é»JœM»€›[ù
 Œ¬àBàBàH[ŸH¬àõŸ‹ôX›
ãìHLãM
»à
àLKJN¬àõ‹à
[ùHH»Hé»J  HõŸ›^‹€X[ÿŸ[ù\äLH
»H
àLK[ô\÷⁄WKäN¬àõŸ›^ÿŸ[ù\äLÕ[ùJN¬àBàõŸÿ€ÿ⁄ 
N¬àŸ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
[ù
N¬üBú›]X»õ⁄Y\ÿóŸö]ôW€[ŸJõ⁄Y
Bû¬à›]X»€€ú›⁄\à
ò€€ú›T“÷ÕWHH»î—–TëTPTî»ãêT»H””TUTàíUëKàãê”‘Hì”T»Së–UëTÀàãëRëP’“Sà”ëKàãîëT’Tï»”àVUààN¬à›]X»€€ú›⁄\à
ò€€ú›T“—ìUÕWHH»ê–TëT»ì’êUÃãàãì‘SàU”à””TUTãàãëì‘ìPUT»êUÃãàãïT»TêT—T»H–TëàãîëT’Tï»”àVUààN¬à›]X»€€ú›⁄\à
ò€€ú›ì––TëÃ◊HH»ìì»—–Tëì’SëàãîUH–TëSàH”’ãêSëñHQ–RSãààN¬à àHÿ\ô[XSô\›ÿ[õõ›ôXY
KôÀà^êU
Nà›\ù]⁄]›]]»ö[Hﬁ\›[K€»H€€\]\àÿ[àõ‹õX]]
ã¬àYà
Xú‹‹Ÿÿ\ô
H»\‹Ÿ\úó›àHú‹‹Ÿÿ\ô⁄[ö]‹ò] 
N»T‘”—“JQÀî—ÿ\ô›\ùYõ‹àT–àíUëH€õNà	\»ã\‹Ÿ\úó›◊€ò[YJäJN»BàYà
Xú‹‹Ÿÿ\ô
H¬à\ÿóŸö]ôW‹ÿ‹ôY[äì––TëÀêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà\ÿóŸö]ôW‹ÿ‹ôY[ä◊‹Ÿ€⁄»»T“»àT“—ìUKêéî’TïŒêêP“»äN¬à⁄[H
JH¬àZ[ù››€àHŸ^\◊‹€

N¬àYà
›€à	à
Hô]\õé¬àYà
›€à	àäHúôXZŒ¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBà◊›\ÿóŸö]ôHHùYN¬à\‹Ÿ\úó›\úàHT‘—êRS¬àYà
ú‹‹Ÿÿ\ô
H¬à€€ú›[û]\ÿó€\ÿ◊Ÿö]ô\óÿ€€ôöY◊›Ÿô»H»ù\Ÿ\óŸõY‹Àò]]◊€[›[ù€ŸôàHHN» àô]ô\à[›[ù]õ‹àH\
ã¬à\úàH[û]\ÿó€\ÿ◊⁄[ú›[Ÿö]ô\ä	ôŸô N¬à[û]\ÿó€\ÿ◊‹›‹òYŸW⁄[ôW›¬à€€ú›[û]\ÿó€\ÿ◊‹›‹òYŸWÿ€€ôöY◊›Ÿô»H»õYY][Kòÿ\ôHú‹‹Ÿÿ\ôõ[›[ù‹⁄[ùHSñUT–ó”T–◊‘’‘êQ—W”S’Sï’T–àN¬àYà
\úàOHT‘”“ H\úàH[û]\ÿó€\ÿ◊€ô]◊‹›‹òYŸW‹Ÿ[X 	òŸôÀ	ö
N¬à€€ú›[û]\ÿóÿ€€ôöY◊›Ÿô»HSñUT–ó—QêUS–””ëíQ 
N¬àYà
\úàOHT‘”“ H\úàH[û]\ÿóŸö]ô\ó⁄[ú›[
	ùŸô N¬àBàT‘”—“JQÀïT–àíUëH[ŸNà	\»ã\‹Ÿ\úó›◊€ò[YJ\úäJN» à
HŸ»›‹»\ôNàHT–à‹ù⁄[ôŸ\»õ€JH
ã¬à›]X»€€ú›⁄\à
ò€€ú›”ñÕWHH»ê””ìëP’QàãëíUëH”à””TUTãàãê”‘HS’TàíSTÀàãëRëP’HíUëKàãïSàëT‘»ÀààN¬à›]X»€€ú›⁄\à
ò€€ú›–RUÕWHH»ê””ìëP’SëÀããàãàãîQ»SPSëT’Sï»ãñS’Tà””TUTà“UãêHUH–PìKààN¬à›]X»€€ú›⁄\à
ò€€ú›êQÃ◊HH»ê”’Sì’’Tïàãê“P“»H—–Tëàãê»ëT’Tï»SPSëT’ààN¬à àôYYòX⁄»
›€ô\àåçãLLKLå Nà””ìëP’SëÀããà[ù[H€€\]\à\»Ÿ]Hö]ôH\
Y€[›[ùY
K[Çà
à””ìëP’Q»òX⁄»»””ìëP’SëÀããàYàHÿXõH€€Y\»›]
ã¬à[ù⁄›€àHLN¬à⁄[H
JH¬à[ù›H\úàOHT‘”“»»ààY€[›[ùY

H»Hà¬àYà
›OH⁄›€äH¬à⁄›€àH›¬àYà
›OHäH\ÿóŸö]ôW‹ÿ‹ôY[äêQÀêŒîëT’TïäN¬à[ŸHYà
›OHJH\ÿóŸö]ôW‹ÿ‹ôY[ä”ãKêŒë”ëH
ëT’Tï
HäN¬à[ŸH\ÿóŸö]ôW‹ÿ‹ôY[ä–RUKêŒê–Sê—S
ëT’Tï
HäN¬àYà
›äHT‘”—“JQÀïT–àíUëNà	\»ã›»ò€€õôX›YààùÿZ][ô»õ‹àH€€\]\àäN¬àBàZ[ù››€àHŸ^\◊‹€

N¬àYà

›€à	à
H	âà⁄›€àOHJH» à€€õôX›YàXZŸH›\ôHHö]ôHÿ\»ZôX›Y
›€ô\àåçãLLKLå H
ã¬à›]X»€€ú›⁄\à
ò€€ú›RñÕHH»íUëHS’HRëP’QHãëíUëH”àS’Tà””TUTè»ãä’Tï“T—HëU»íST»ãìPVHëH‘’äHàN¬à\ÿóŸö]ôW‹ÿ‹ôY[äRãêéñQT»Œìì»äN¬àZ[ù›»H¬à⁄[H
J»HŸ^\◊‹€

H	àäJHï\⁄—[^JT◊’◊’P“‘ å
JN¬àYà
»	àäHúôXZŒ¬à⁄›€àHLN» àõ›Y]àòX⁄»»H””ìëP’Qÿ‹ôY[à
ã¬à€€ù[ùYN¬àBàYà
›€à	à
HúôXZŒ¬àï\⁄—[^JT◊’◊’P“‘ å
JN¬àBà›]X»€€ú›⁄\à
ò€€ú›ñQVÃWHH»îëT’TïSëÀããààN¬à\ÿóŸö]ôW‹ÿ‹ôY[äñQKKàäN¬à à⁄]ôHHT–à‹ùòX⁄»»HŸ\öX[“ïQ»⁄YHö\ú›àHHõ›][ô»›\ùö]ô\»H€Ÿùÿ\ôHô\›\ù€¬à
à⁄]›]\»H€€\]\àÿ]»õ»T–à]öXŸH][[ù[Hõÿ\ôÿ\»›⁄]⁄YŸôà
åçãLLKLåäKà
ã¬àYà
\úàOHT‘”“ H[û]\ÿóŸö]ô\ó›[ö[ú›[

N¬à\ÿó‹W⁄[ôW›¬à€€ú›\ÿó‹Wÿ€€ôöY◊›»H»ò€€ùõ€\àHT–ó‘W–’ì‘—TíPS“ïQÀù\ôŸ]HT–ó‘W’Të—U“SïN¬à\ÿó€ô]◊‹J	úÀ	ú
N¬àï\⁄—[^JT◊’◊’P“‘ Ã
JN¬à\‹‹ô\›\ù

N¬üBÇã àTUH
åçãLLKLåã›\HŸàH⁄KQöH\]\ Nà[ú›[—ã’TUK’SPSëT’êíSà[ù»H›\à\€›àBà
àô]»ô\ú⁄[€à›\ù»õ€àöX[à
””ëíQ◊–ì”’–QTó–T‘ì”êP“◊—SêPìJNà]\»€€ôö\õYY€òŸHHXZ[àY[ùH\¬à
àôXX⁄Y»Yà]ô]ô\àŸ]»\ôKHõ€›ÿY\à€Ÿ\»òX⁄»»Hô]ö[›\»ô\ú⁄[€ãà⁄KQöH⁄[]\à›€õÿYà
à[ù»Hÿ[YHö[Kà
ã¬àŸYö[ôHTUW—íSHã‹Ÿÿ\ô›\]K›[X[ô\›òö[àÇú›]X»õ€€\]WŸö[W›ô\ú⁄[€ä⁄\à
ùô\ã⁄^ôW›äH àô\ú⁄[€àŸàH\]Hö[H
]»\‹ÿ\Ÿ\ÿ◊›
H
ã¬û¬àíSH
ôàHõ‹[äTUW—íSKúòàäN¬àYà
YäHô]\õàò[ŸN¬àZ[ù›ñÃÃà
»⁄^ô[Ÿä\‹ÿ\Ÿ\ÿ◊›
WN¬àõ€€⁄»HúôXY
ãK⁄^ô[ŸàãäHOH⁄^ô[Ÿàà	âàñÃHOHNN» à[XYŸHXY⁄X»
ã¬àò€‹ŸJäN¬à€€ú›\‹ÿ\Ÿ\ÿ◊›
ôH
€€ú›\‹ÿ\Ÿ\ÿ◊›
äJà
»ÃäN» àYù\àH[XYŸH
»ö\ú›ŸY€Y[ùXY\à
ã¬àYà
[⁄»OõXY⁄X◊›€‹ôOHT‘–T—T–◊”PQ“P◊’”‘ë
Hô]\õàò[ŸN¬à àåçãLLãLà[XSô\›õ‹à[õ›\àõÿ\ô
HKçMZ[ò⁄—ùZ[\»ù[X[ô\›€ŸMMäH\»õ›[à\]Hõ‹à\»€ôH
ã¬àYà
›õò€\
Oúõ⁄ôX›€ò[YK\‹ÿ\ŸŸ]Ÿ\ÿ‹ö\[€ä
KOúõ⁄ôX›€ò[YK⁄^ô[ŸàOúõ⁄ôX›€ò[YJJH¬àT‘”—’ QÀï\]Hö[H\»[XSô\›õ‹à[õ›\àõÿ\ô
	KåÃ\ HHY€õ‹ôYãOúõ⁄ôX›€ò[YJN¬àô]\õàò[ŸN¬àBà€úö[ùäô\ããâKåÃ\»ãOùô\ú⁄[€äN¬àô]\õàùYN¬üBú›]X»õ⁄Y\]W‹ÿ‹ôY[ä€€ú›⁄\à
ò€€ú›
õ[ô\À[ùõ€€ú›⁄\à
ö[ù
N¬ã àH€ô»ò[YH
KôÀàH⁄KQöHô]€‹öÀ\»Ãà⁄\òX›\ú H€à][‹›€»€X[Yõ€ù[ô\»
›€ô\àåçãLLKLçàò[Y\¬à
àò[àŸôàHê””ìëP’Së»»àÿ‹ôY[äKàúôXZ‹»Yù\àH‹XŸK	ÀI»‹à	◊…»⁄[à]ÿ[é»ããààYà€»[ô\»\ôHõ›à
à[õ›Y⁄àô]\õú»Hù[Xô\àŸà[ô\»
H‹àäKà
ã¬àŸYö[ôH‘êT‘Mú›]X»[ù‹ò\€ò[YJ€€ú›⁄\à
õò[YK⁄\à
õK⁄\à
õã⁄^ôW›äBû¬à€úö[ùäKãâ\»ãò[YJN»ñÃHH¬àYà
õŸ›^‹€X[
KãùYJHH‘êT‘
Hô]\õàN¬à⁄^ôW›[àH›õ[äò[YJK›]H¬à⁄\àÕN¬àõ‹à
⁄^ôW›HHN»H[à	âàH⁄^ô[Ÿà»J  H» à€ôŸ\››\ù]ö]»
ã¬àY[X‹Jò[YKJN»⁄WHH¬àYà
õŸ›^‹€X[
ãùYJHà‘êT‘
HúôXZŒ¬à›]HN¬àBàõ‹à
⁄^ôW›HH›]»Hà›]»é»KKJH àôYô\àHúôXZ»Yù\àHŸ\\ò]‹à
ã¬àYà
ò[YV⁄HHWHOH	»	»ò[YV⁄HHWHOH	ÀI»ò[YV⁄HHWHOH	◊… H»›]HN»úôXZŒ»Bà€úö[ùäKãâKäú»ã
[ù
X›]ò[YJN¬à€úö[ùäããâ\»ãò[YH
»›]
N¬à⁄[H
›õ[ääHà»	âàõŸ›^‹€X[
ããùYJHà‘êT‘
H¬à⁄^ôW›H›õ[ääN»ñ€H◊HH	ÀâŒ»ñ€HóHH	ÀâŒ»ñ€HWHH¬àBàô]\õàé¬üBú›]X»õ⁄Y€€õôX›[ô◊‹ÿ‹ôY[ä€€ú›⁄\à
ú‹⁄Yõ⁄Y

úÿ‹ôY[äJ€€ú›⁄\à
ò€€ú›
ã[ù€€ú›⁄\à
äJBû¬à⁄\àVÕKñÕN¬à[ùàH‹ò\€ò[YJ‹⁄YKã⁄^ô[ŸàJN¬à€€ú›⁄\à
ò€€ú›÷Ã◊HH»ê””ìëP’Së»»ãKàN¬àÿ‹ôY[äÀH
»ãàäN¬üBã à]HŸàHY\‹ÿYŸHÿ‹ôY[ú»ô[›»
⁄KQöHŸ]\€€õôX›[ôÀããäK⁄X⁄TUKUK’SQH[ô“KQíHêSî—ëTÇà
à⁄\ôNàXX⁄Ÿ]»]»›€à⁄[H]ù[ú»
›€ô\àåçãLLKLçà“KQíHêSî—ëTà⁄›ŸYïTUHäKà
ã¬ú›]X»€€ú›⁄\à
ú◊€\Ÿ◊›]HHP◊’TUHàTUHé¬ú›]X»õ⁄Y\]W‹ÿ‹ôY[ä€€ú›⁄\à
ò€€ú›
õ[ô\À[ùõ€€ú›⁄\à
ö[ù
Bû¬àõŸÿ€X\ä
N¬à€€ú›õ€€YY][HHYY][W€Y[ùWÿX›]ôJ
N¬àYà
[YY][JH¬àõŸ›]J◊€\Ÿ◊›]JN¬àõŸ‹ôX›
ãìHLãM
»õ
àLKJN¬àõ‹à
[ùHH»Hõ»J  HõŸ›^‹€X[ÿŸ[ù\äLH
»H
àLK[ô\÷⁄WKäN¬àõŸ›^ÿŸ[ù\äLÕ[ùJN¬àBàõŸÿ€ÿ⁄ 
N¬àõŸÿò]\ûJ
N¬àYà
YY][JH¬àŸ][ô‹◊Ÿ‹öY‹›\ù
◊€\Ÿ◊›]JN¬à[ùHHÕé¬àõ‹à
[ùHH»Hõ	âàHHÕÕé»J  H¬à€€ú›⁄\à
úH[ô\÷⁄WN¬à⁄[H

ú	âàHHÕÕäH¬à⁄[H

úOH	»	 H
 Œ¬à⁄\àõ›÷ÃåN»[ùàH¬à⁄[H
€óH	âààN
Hä Œ¬àYà
€óH	âààOHN
H⁄[H
ààH	âà€óHOH	»	 HãKN¬àYà
àH
HúôXZŒ¬àY[X‹Jõ›ÀäN»õ›÷€óHH¬à‹öY›^
õ›ÀMãKKçãò[ŸJN¬à
œHé»H
œH¬àBàYà
Jõ[ô\÷⁄WJHH
œHç¬àBàŸ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
[ù	âà
ö[ù»[ùàêŒêòX⁄»äN¬àH[ŸHõŸ‹ô\Ÿ[ù

N¬üBã à\]\»ôYY€€YHò]\ûH
›€ô\àåçãLLKLåäNà]X\›TUW”RSó–êU	K‹àT–à›Ÿ\ãà
H›Ÿ\à›]⁄[Bà
à[ú›[[ô»€›[õ›úôXZ»[XSô\›HH€ô\ú⁄[€àŸY\»ù[õö[ô»Hù]ô]\àõ›»›\ùäH
ã¬àŸYö[ôHTUW”RSó–êUÃ à€àò]\ûH
ã¬àŸYö[ôHTUW”RSó–êU‘Q——QMH àYŸŸY[éà[õ›Y⁄»ö[ö\⁄YàHÿXõH€€Y\»›]
ã¬ú›]X»õ€€\]Wÿò]\ûW€⁄ õ⁄Y
Bû¬à[ù›»õ€€⁄Œ¬àYà
Xò]\ûW‹ôXY
	ú›	ò⁄ JHô]\õàùYN» àõ»ùY[ÿ]YŸH[ú›Ÿ\éàõ›[ô»»ùYŸHûH
ã¬à€€ú›õ€€^H⁄»ò]\ûW›\ÿó‹›Ÿ\ä
N¬àYà
›èH
^»TUW”RSó–êU‘Q——QàTUW”RSó–êU
JHô]\õàùYN¬à⁄\àVÃÃóN¬à€úö[ùäK⁄^ô[ŸàKïHêUTñHT»U	Y	IKàã›
N¬à€€ú›⁄\à
ò€€ú›ÕHH»ìì’Sì’Q“êUTñHãK^»îPT—HUU“Të—HààîPT—H“Të—H»Ã	Hãà^»ï»MIKSàëUñKàààì‘àQ»SãSàëUñKààN¬à\]W‹ÿ‹ôY[äêŒêêP“»äN¬àT‘”—“JQÀï\]HôYù\ŸYàò]\ûH	Y	IHã›
N¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õàò[ŸN¬üBã à[ú›[TUW—íSH
ô\ú⁄[€àö[X
H[ù»H›\à\€›»ô\›\ù»€à›XÿŸ\‹Ààô]\õú»€õH€àòZ[\ôKà
ã¬ã à“Q”ëQTUT»
åçãLLKLå Nà[à\]Hö[H]\›[ô⁄]HLéXû]HòZ[\à‹ö][àûHŸXã‹⁄Y€ó›\]KúHBà
àïî“QÃHãŸ^HY[XYŸH[ô›P—–HLçMà⁄Y€ò]\ôH
ü HŸà“KLçMä[XYŸJHHXYH⁄]Hö]ò]HŸ^Bà
à]ô[€ô‹»»TUW‘Pí—VH
XZ[ã›\]W⁄Ÿ^Kö
Kà[û][ô»[ŸH\»ôYù\ŸY€»ôZ]\àHÿ›‹ôY—ÿ\ôö[Bà
àõ‹àH⁄[ôŸY›€õÿYÿ[àô\XŸH[XSô\›à
HŸXà[ú›[\à›ô\àT–à\»õ›YôôX›Yà]\»HôX€›ô\ûKäH
ã¬àŸYö[ôH“Q◊’êRSTàLéú›]X»õ€€\]W›òZ[\äíSH
ôã€ô»⁄^ôK€ô»
ö[XYŸW€[ãZ[ù›⁄Y÷ÕçJBû¬àZ[ù›‘“Q◊’êRSTóN¬àYà
⁄^ôHH“Q◊’êRSTà
»LçúŸYZ ã⁄^ôHH“Q◊’êRSTã—QR◊‘—U
HOHàúôXY
K“Q◊’êRSTãäHOH“Q◊’êRSTäH»úŸYZ ã—QR◊‘—U
N»ô]\õàò[ŸN»BàúŸYZ ã—QR◊‘—U
N¬àYà
Y[X€\
ïî“QÃHã
HOHY[X€\

»TUW“—VW“Q
HOH
Hô]\õàò[ŸN¬àZ[ùÃó›àH
Z[ùÃó›
]ÃLóH
Z[ùÃó›
]ÃL◊H
Z[ùÃó›
]ÃMHMà
Z[ùÃó›
]ÃMWHç¬àYà

€ô [àOH⁄^ôHH“Q◊’êRSTäHô]\õàò[ŸN¬à
ö[XYŸW€[àH
€ô [é¬àY[X‹J⁄YÀ
»Mãç
N¬àô]\õàùYN¬üBú›]X»õ€€\]W‹⁄Y◊€⁄ €€ú›Z[ù›\⁄ÃÃóK€€ú›Z[ù›⁄Y÷ÕçJBû¬àYà
ÿWÿ‹û\◊⁄[ö]

HOH–W‘’P–—T‘ Hô]\õàò[ŸN¬àÿW⁄Ÿ^Wÿ]öXù]\◊›HH–W“—VW–UíPïUT◊“SíU¬àÿW‹Ÿ]⁄Ÿ^W›\J	òK–W“—VW’TW—P–◊‘PìP◊“—VJ–W—P–◊—êSRSW‘—P‘‘åJJN¬àÿW‹Ÿ]⁄Ÿ^Wÿö] 	òKçMäN¬àÿW‹Ÿ]⁄Ÿ^W›\ÿYŸWŸõY‹ 	òK–W“—VW’T–Q—W’ëTíQñW“T“
N¬àÿW‹Ÿ]⁄Ÿ^Wÿ[€‹ö]J	òK–W–S◊—P—–J–W–S◊‘“WÃçMäJN¬àXôY◊‹›ò◊⁄Ÿ^W⁄Y›Œ¬àÿW‹›]\◊››HÿW⁄[\‹ù⁄Ÿ^J	òKTUW‘Pí—VK⁄^ô[ŸàTUW‘Pí—VK	ö N¬àYà
›OH–W‘’P–—T‘ H»T‘”—’ QÀï\]HŸ^H[\‹ùòZ[Y
	Y
Hã
[ù
\›
N»ô]\õàò[ŸN»Bà›HÿW›ô\öYûW⁄\⁄
À–W–S◊—P—–J–W–S◊‘“WÃçMäK\⁄Ãã⁄YÀç
N¬àÿWŸ\›õﬁW⁄Ÿ^J N¬àô]\õà›OH–W‘’P–—T‘Œ¬üBú›]X»õ⁄Y\]W‹ôYù\ŸY
õ⁄Y
Bû¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ïT»TUHT»ì’Sàãì—ëíP“PSSPSëT’ïRSàãïSPSëT’–T»ì’“Së—QààN¬à\]W‹ÿ‹ôY[äãÀêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬üBã àíQ——TàT”’»
åçãLLãL Nà»PàXX⁄⁄[òŸHKçå
ÿ\»àPäHH[‹ôHõ€€Hõ‹àô]»€‹ô\Àà[à€õ[ôH\]Hÿ[õõ›à
à⁄[ôŸHHõ\⁄^[›]€»]öXŸ\»\]Y€õ[ôHŸY\HàPà€›»[ù[^H\ôHôZ[ú›[Y€òŸH›ô\àT–Çà
àúõ€HHŸXú⁄]H
Ÿ][ô‹»[àïî»[ôÿ]ô\»€àH—ÿ\ô\ôHŸ\
Kà^H\ôH€€òŸH\àô\ú⁄[€à]›\ù]\à
à[ô[à\]H]õ»€ôŸ\àö]»\»ôYù\ŸY⁄]Hÿ[YHYöXŸKà
ã¬àŸYö[ôHT‘”’”ëU»Ãú›]X»€€ú›⁄\à
ò€€ú›”’”T—÷ÕóHH»ïT»TUHëQQ»Hãì”ëKUSQHëRSî’Sîì”Hãë“UPãê””K”LéLK»ãàñëSëT’
—USë‘»Sëãî–UëT»TëH—T
KàãïSPSëT’–T»ì’“Së—QààN¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y€€^[›]ÿ⁄X⁄ õ⁄Y
Bû¬à€€ú›\‹‹\ù][€ó›
úù[àH\‹€›WŸŸ]‹ù[õö[ô◊‹\ù][€ä
N¬àYà
\ù[àù[ãOú⁄^ôHèHT‘”’”ëU Hô]\õé¬à€€ú›⁄\à
ùô\àH\‹ÿ\ŸŸ]Ÿ\ÿ‹ö\[€ä
KOùô\ú⁄[€é¬à[ùŸ^HH
[ù
Jú◊Ÿõùä
€€ú›Z[ù›
ä]ô\ã›õ[äô\äJH	àŸôôôôôôäKŸY[àH¬àùú◊⁄[ôW›¬àYà
ùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ”ìK	ö
HOHT‘”“ H»ùú◊ŸŸ]⁄LÃäõ^[›]\Ÿ»ã
[ùÃó›
äIúŸY[äN»ùú◊ÿ€‹ŸJ
N»BàT‘”—’ QÀì€õ\⁄^[›]à\€›	[Hû]\»
ô]»[ú›[»]ôH	]JHHôZ[ú›[úõ€HHŸXú⁄]H€òŸHãà
[ú⁄Y€ôY€ô \ù[ãOú⁄^ôKT‘”’”ëU N¬àYà
ŸY[àOHŸ^JHô]\õé¬à›]X»€€ú›⁄\à
ò€€ú›ÕóHH»ïSPSëT’ëQQ»S‘ëHì””Hãëì‘àïUTëHTUTÀàãîPT—HëRSî’SU”ê—Hãàëîì”H“UPãê””K”LéLHãã÷ëSëT’à—USë‘»Sëãî–UëT»TëH—TààN¬à\]W‹ÿ‹ôY[äãêéì“»äN¬à⁄[H
JŸ^\◊‹€

H	àäJHï\⁄—[^JT◊’◊’P“‘ L
JN¬àÿ]ôWŸõY õ^[›]\Ÿ»ãŸ^JN¬üBú›]X»õ⁄Y\]W⁄[ú›[
€€ú›⁄\à
õõ›À€€ú›⁄\à
ôö[JBû¬àYà
]\]Wÿò]\ûW€⁄ 
JHô]\õé¬àíSH
ôàHõ‹[äTUW—íSKúòàäN¬à€ô»⁄^ôHH[Y»H¬àZ[ù›⁄Y÷ÕçN¬àYà
äH»úŸYZ ã—QR◊—Së
N»⁄^ôHHù[
äN»úŸYZ ã—QR◊‘—U
N»BàYà
Yà]\]W›òZ[\äã⁄^ôK	ö[YÀ⁄Y JH» àõ›⁄Y€ôY⁄]›\àŸ^NàôYù\ŸHôYõ‹ôH›X⁄[ô»õ\⁄
ã¬àYà
äHò€‹ŸJäN¬àT‘”—’ QÀï\]HôYù\ŸYà	\»\»õ›⁄Y€ôY⁄]H[XSô\›Ÿ^HãTUW—íSJN¬à\]W‹ôYù\ŸY

N¬àô]\õé¬àBà€€ú›\‹‹\ù][€ó›
ô›H\‹€›WŸŸ]€ô^›\]W‹\ù][€äïS
N¬àYà
›	âà
Z[ùÃó›
Z[Y»à›Oú⁄^ôJH» àöYŸŸ\à[à\»]öXŸI‹»\€›
€àPà^[›]
H
ã¬àò€‹ŸJäN¬àT‘”—’ QÀï\]HôYù\ŸYà	[û]\»»õ›ö]H	[KXû]H\€›
€õ\⁄^[›]
Hã[YÀ
[ú⁄Y€ôY€ô Y›Oú⁄^ôJN¬à\]W‹ÿ‹ôY[ä”’”T—ÀãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà\‹€›W⁄[ôW›H¬à\‹Ÿ\úó›\úàH›»\‹€›WÿôY⁄[ä›’W’“U‘—TUQSïPS’‘íUTÀ	ö
HàT‘—êRS¬àZ[ù›
òùYàHX\ÿÿ\◊€X[ÿ MãPS–◊––T“SïTìêS
N¬àYà
XùYäH\úàHT‘—Tîó”ì◊”QSN¬àÿW⁄\⁄€‹\ò][€ó›‹H–W“T“”‘TêUS”ó“SíU¬àYà
\úàOHT‘”“»	âà
ÿWÿ‹û\◊⁄[ö]

HOH–W‘’P–—T‘»ÿW⁄\⁄‹Ÿ]\
	ö‹–W–S◊‘“WÃçMäHOH–W‘’P–—T‘ JH\úàHT‘—êRS¬à€úö[ùä◊€ÿY[ô◊€ò[YK⁄^ô[Ÿà◊€ÿY[ô◊€ò[YKïTUSë»äN¬à€ô»€ôHH»[ù\›HLN¬àW⁄€
◊‹W›ZKùYJN¬à⁄[H
\úàOHT‘”“»	âà€ôH[Y H» àH\[XYŸH€õH
HòZ[\à\»õ›‹ö][äH
ã¬à⁄^ôW›ÿ[ùH[Y»H€ôHMà»
⁄^ôW›
J[Y»H€ôJHàMé¬à⁄^ôW›àHúôXY
ùYãKÿ[ùäN¬àYà
àOH
H»\úàHT‘—êRS»úôXZŒ»BàYà
ÿW⁄\⁄›\]J	ö‹ùYãäHOH–W‘’P–—T‘ H»\úàHT‘—êRS»úôXZŒ»Bà\úàH\‹€›W›‹ö]JùYãäN¬à€ôH
œH
€ô [é¬à[ù›H
[ù
J€ôH
àL»
[Y»»[Y»àJJN¬àYà
›»àOH\›»äH»\›H›»ò]◊€ÿY[ô ›
N»BàBàò€‹ŸJäN¬àúôYJùYäN¬àõ€€òY‹⁄Y»Hò[ŸN¬àYà
\úàOHT‘”“ H¬àZ[ù›\⁄ÃÃóN»⁄^ôW›H¬àYà
ÿW⁄\⁄Ÿö[ö\⁄
	ö‹\⁄⁄^ô[Ÿà\⁄	ö
HOH–W‘’P–—T‘»OHÃäH\úàHT‘—êRS¬à[ŸHYà
]\]W‹⁄Y◊€⁄ \⁄⁄Y JH»òY‹⁄Y»HùYN»\úàHT‘—Tîó“SïêSQ–‘êŒ»BàH[ŸHÿW⁄\⁄ÿXõ‹ù
	ö‹
N¬àYà

H¬àYà
\úàOHT‘”“ H\úàH\‹€›WŸ[ô

N» à[€»⁄X⁄‹»H[XYŸH]Ÿ[à
ã¬à[ŸH\‹€›WÿXõ‹ù

N» àõ›»H‹ö][à€›]ÿ^N»Hù[õö[ô»ô\ú⁄[€à›^\»
ã¬àBàYà
\úàOHT‘”“ H\úàH\‹€›W‹Ÿ]ÿõ€›‹\ù][€ä›
N¬àT‘”—“JQÀï\]H	\»Oà	\»úõ€H	\»
	[û]\À⁄Y€ò]\ôH	\ Nà	\»ãõ›Àö[KTUW—íSK[YÀàòY‹⁄Y»»ï‘ì”ë»ààõ⁄»ã\‹Ÿ\úó›◊€ò[YJ\úäJN¬àYà
òY‹⁄Y H»\]W‹ôYù\ŸY

N»ô]\õé»BàYà
\úàOHT‘”“ H¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ïHTUHêRSQàãïSPSëT’–T»ì’“Së—Qàãä“P“»HíSKäHàN¬à\]W‹ÿ‹ôY[äãÀêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBàô[[›ôJTUW—íSJN» à[ú›[YàHö[H\»õ›ôYYY[ûH[‹ôH
›€ô\àåçãLLKLå H
ã¬à€€ú›⁄\à
ò€€ú›“÷ÃóHH»ïTUHSî’SQàãîëT’TïSëÀããààN¬à\]W‹ÿ‹ôY[ä“ÀãàäN¬àï\⁄—[^JT◊’◊’P“‘ Lå
JN¬à\‹‹ô\›\ù

N¬üBÇã àKKKH⁄KQöH\]\»
åçãLLKLåã›\äHKKKBà
àHô]€‹ö»\»ô[Y[Xô\ôY[àïî»ù⁄YöHà
‹⁄Y\‹À\õ
Kà]ÿ[àôH⁄‹Ÿ[à€àHõÿ\ô
ÿÿ[à\›\‹›€‹ô€Çà
à[à€ã\ÿ‹ôY[àŸ^Xõÿ\ôà›X⁄‹àK–ã– H‹à⁄]ô[à[à—ã›⁄YöKù
[ô\»‹⁄YKããã\‹›€‹ôKããã\]W›\õKããäKà
à⁄X⁄\»ôXYXX⁄[YHHTUHÿ‹ôY[à‹[úÀàH\]H⁄]H\»Hõ€\à⁄]X[öYô\›öú€€à
]»ùô\ú⁄[€àäBà
à[ôö\õ]ÿ\ôK›[X[ô\›òö[ãŸ\ùôYúõ€H\»õ‹ö…‹»ŸXã»\ôX›‹ûKà
ã¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMàŸYö[ôHTUW’Tì—QêUSöŒãÀ‹ò]Àô⁄]Xù\Ÿ\ò€€ù[ùò€€K€LéLK÷ô[ô\›€XZ[ã›ŸXã€ŸMMÇàŸ[ŸBàŸYö[ôHTUW’Tì—QêUSöŒãÀ‹ò]Àô⁄]Xù\Ÿ\ò€€ù[ùò€€K€LéLK÷ô[ô\›€XZ[ã›ŸXàÇàŸ[ôYÇú›]X»⁄\à◊›⁄YöW‹‹⁄YÃÃ◊K◊›⁄YöW‹\‹÷ÕçWK◊›\›\õÃLéN¬ú›]X»õ⁄Y⁄YöWÿ‹ôY◊€ÿY
õ⁄Y
Bû¬àùú◊⁄[ôW›ùúŒ¬à€úö[ùä◊›\›\õ⁄^ô[Ÿà◊›\›\õâ\»ãTUW’Tì—QêUS
N¬àYà
ùú◊€‹[äù⁄YöHãïî◊‘ëPQ”ìK	õùú HOHT‘”“ Hô]\õé¬à⁄^ôW›àH⁄^ô[Ÿà◊›⁄YöW‹‹⁄Y»Yà
ùú◊ŸŸ]‹›äùúÀú‹⁄Yã◊›⁄YöW‹‹⁄Y	õäHOHT‘”“ H◊›⁄YöW‹‹⁄YÃHH¬ààH⁄^ô[Ÿà◊›⁄YöW‹\‹Œ»Yà
ùú◊ŸŸ]‹›äùúÀú\‹»ã◊›⁄YöW‹\‹À	õäHOHT‘”“ H◊›⁄YöW‹\‹÷ÃHH¬à⁄Yà—Uì—» à]ô[‹\àùZ[»€õNà[õ›\à\]H⁄]H
ÿÿ[\›[ô Kàô[X\ŸHùZ[»[ÿ^\»\ŸHHŸôöX⁄X[à
à⁄]K€»[à—ÿ\ôö[Hÿ[àô]ô\à⁄[ù\]\»]HYôô\ô[ùŸXú⁄]H
ŸX›\ö]KåçãLLKLå Kà
ã¬à⁄\àV‹⁄^ô[Ÿà◊›\›\õN»àH⁄^ô[ŸàN¬àYà
ùú◊ŸŸ]‹›äùúÀù\õãK	õäHOHT‘”“»	âàVÃJH€úö[ùä◊›\›\õ⁄^ô[Ÿà◊›\›\õâ\»ãJN¬àŸ[ôYÇàùú◊ÿ€‹ŸJùú N¬üBú›]X»õ⁄Y⁄YöWÿ‹ôY◊‹ÿ]ôJõ⁄Y
Bû¬àùú◊⁄[ôW›ùúŒ¬àYà
ùú◊€‹[äù⁄YöHãïî◊‘ëPQ‘íUK	õùú HOHT‘”“ Hô]\õé¬àùú◊‹Ÿ]‹›äùúÀú‹⁄Yã◊›⁄YöW‹‹⁄Y
N¬àùú◊‹Ÿ]‹›äùúÀú\‹»ã◊›⁄YöW‹\‹ N¬àYà
›ò€\
◊›\›\õTUW’Tì—QêUS
JHùú◊‹Ÿ]‹›äùúÀù\õã◊›\›\õ
N»[ŸHùú◊Ÿ\ò\ŸW⁄Ÿ^JùúÀù\õäN¬àùú◊ÿ€€[Z]
ùú N¬àùú◊ÿ€‹ŸJùú N¬üBú›]X»õ⁄Y⁄YöW›⁄[\‹ù
õ⁄Y
H à—ã›⁄YöKù›ô\úöY\»⁄]\»ô[Y[Xô\ôY
ã¬û¬àíSH
ôàHõ‹[äã‹Ÿÿ\ô›⁄YöKùãúàäN¬àYà
YäHô]\õé¬à⁄\à[ôVÃMåKŸY\ÃLçN¬à⁄^ôW›Ÿ\H¬àõ€€[ûHHò[ŸKY‹\‹»Hò[ŸN¬àŸY\ÃHH¬à⁄[H
ôŸ] [ôK⁄^ô[Ÿà[ôKäJH¬à⁄\à‹öY÷ÃMåN¬à€úö[ùä‹öYÀ⁄^ô[Ÿà‹öYÀâ\»ã[ôJN¬à[ôV‹›ò‹‹ä[ôKóóàäWHH¬à⁄\à
ô\HH›ò⁄ä[ôK	œI N¬àõ€€õ‹Hò[ŸN¬àYà
\H	âà[ôVÃHOH	»… H¬à
ô\HH¬à⁄\à
ö»H[ôK
ùàH\H
»N¬à⁄[H

ö»OH	»	 H  Œ¬àõ‹à
⁄\à
ôHH»
»›õ[ä N»Hà»	âàVÀLWHOH	»	Œ»
H
ãKYHH» àú‹⁄YHà€‹ö‹»€»
ã¬à⁄[H

ùàOH	»	 Hä Œ¬àõ‹à
[ùHH»÷⁄WN»J  H÷⁄WHH
⁄\ä]€›Ÿ\ä
[ú⁄Y€ôY⁄\äZ÷⁄WJN¬àYà
\›ò€\
Àú‹⁄YäJH»€úö[ùä◊›⁄YöW‹‹⁄Y⁄^ô[Ÿà◊›⁄YöW‹‹⁄Yâ\»ãäN»[ûHHùYN»Bà[ŸHYà
\›ò€\
Àú\‹›€‹ôäH\›ò€\
Àú\‹»äJH¬à€úö[ùä◊›⁄YöW‹\‹À⁄^ô[Ÿà◊›⁄YöW‹\‹Àâ\»ãäN»[ûHHùYN»Y‹\‹»Hõ‹HùYN¬àBà⁄Yà—Uì—¬à[ŸHYà
\›ò€\
Àù\]W›\õäH\›ò€\
Àù\õäJH¬à⁄^ôW›H›õ[ääN»⁄[H
	âàñ€HWHOH	À… HñÀK[HH¬à€úö[ùä◊›\›\õ⁄^ô[Ÿà◊›\›\õâ\»ãäN»[ûHHùYN¬àBàŸ[ôYÇàBàYà
Yõ‹
H» à]ô\ûH›\à[ôH›^\»[àHö[H\»]ÿ\»
ã¬à⁄^ôW›H›õ[ä‹öY N¬àYà
Ÿ\
»⁄^ô[ŸàŸY\
H»Y[X‹JŸY\
»Ÿ\‹öYÀ
»JN»Ÿ\
œH»BàBàBàò€‹ŸJäN¬àYà
X[ûJHô]\õé¬à⁄YöWÿ‹ôY◊‹ÿ]ôJ
N¬àT‘”—“JQÀù⁄YöKùôXY
ô]€‹ö…\ HãY‹\‹»»à[ô\‹›€‹ôàààäN¬àYà
Y‹\‹ H» àŸX›\ö]H
›€ô\àåçãLLKLå NàH\‹›€‹ô]\›õ››^HôXYXõH€àH—ÿ\ô
ã¬àíSH
õ»Hõ‹[äã‹Ÿÿ\ô›⁄YöKù\ãù»äN¬àõ€€⁄»H»OHïS¬àYà
⁄ H¬àYà
Ÿ\	âàŸY\⁄Ÿ\HWHOH	◊â H»ŸY\⁄Ÿ\
 ◊HH	◊âŒ»ŸY\⁄Ÿ\HH»Bà⁄»Hú] ŸY\ HèH	âàú] à»H\‹›€‹ôÿ\»ÿ]ôY€àH]öXŸH[ôô[[›ôYúõ€H\»ö[Kóàã HèH¬à⁄»Hò€‹ŸJ HOH	âà⁄Œ¬àBàYà
⁄ H»ô[[›ôJã‹Ÿÿ\ô›⁄YöKùäN»⁄»Hô[ò[YJã‹Ÿÿ\ô›⁄YöKù\ãã‹Ÿÿ\ô›⁄YöKùäHOH»BàYà
[⁄ H»ô[[›ôJã‹Ÿÿ\ô›⁄YöKù\äN»ô[[›ôJã‹Ÿÿ\ô›⁄YöKùäN»H àô]ô\àX]ôHH\‹›€‹ôôZ[ô
ã¬àT‘”—“JQÀù⁄YöKùà\‹›€‹ôô[[›ôYúõ€HH—ÿ\ôäN¬àBüBÇã àY[ù\»⁄[H⁄KQöH\»€à\ôHò]€à›òZY⁄»H[ô[[àLà–à›ö\»
ZŸHH]ZX⁄»Y[ùJK€»^HôYYõ¬à
àöY»[ù\õò[Y[[‹ûHõÿ⁄Œ»⁄KQöHŸ]»]»Y[[‹ûHòX⁄»⁄[à]\»›⁄]⁄YŸôãàYàH[ù\õò[Y[[‹ûH\»€¬à
àúõ⁄Ÿ[à\Yù\ùÿ\ô»õ‹àHõ‹õX[Y[ùHÿ‹ôY[ã[XSô\›ô\›\ù»
ãL» Kà
ã¬ú›]X»õ⁄Yô]›ZWÿôY⁄[äõ⁄Y
Bû¬à à€€[Z][ô[ô»ë”\]\»ôYõ‹ôHô]\⁄[ô»]»[XYŸH\»[ô[⁄Y›Àà
ã¬àú‹Ÿ\‹^W€ÿ⁄ LJN¬àYà
◊€YY][WŸòó›ò[Y
Hó‹ôYúó€õ› ïS
N¬àú‹Ÿ\‹^W›[õÿ⁄ 
N¬à\‹€óÿY\\ó‹Ÿ]Ÿ[[^WŸò] ◊Ÿ\‹ùYJN¬à◊Ÿ\ôX›‹›ö\›ò[YHò[ŸN¬àYà
◊Ÿòà	âà◊€YY][WŸòó›ò[Y	âà
YY][W€Y[ùWÿX›]ôJ
H⁄^ôY€Y[ùWÿX›]ôJ
JH	âÇàY◊‹⁄›◊‹ÿ[\H	âà\◊€YY][WÿŸ[ù\ó⁄[ùò[Y
H¬à€€ú›õ€€Ÿ[ùôHHYY][W€Y[ùWÿX›]ôJ
H	âà◊ÿ\ôXHà	âà◊ÿ\ôXH–‘ó’Œ¬à€€ú›[ùö\ú›HŸ[ùôH»◊ÿ^à¬à€€ú›[ù\›HŸ[ùôH»◊ÿ^
»◊ÿ\ôXHà–‘ó“¬àõ‹à
[ùHHö\ú›»H\›»
 ﬁJBàõ‹à
[ùHö\ú›»\›»
 ﬁ
H¬àZ[ùMó›
ú^[H	ú◊ŸòñﬁH
à–‘ó’»
»N¬à
ú^[H◊ÿùZ[[óÿú›ÿ\Mä
ú^[
N¬àBà◊Ÿ\ôX›‹›ö\Ÿö\ú›Hö\ú›¬à◊Ÿ\ôX›‹›ö\€\›H\›¬à◊Ÿ\ôX›‹›ö\ÿ\ôXHH◊ÿ\ôXN¬à◊Ÿ\ôX›‹›ö\›ò[YHùYN¬àBà◊›õŸŸ\ôX›HùYN¬üBã à⁄KQöH\»[àXÿŸ\‹»⁄[ù
”ëH—UT
H‹à⁄]Hö[HŸ\ùô\à
“KQíHêSî—ëTäHôYY»[‹ôHŸàH⁄\	‹»[ù\õò[à
àY[[‹ûH[à\»úôYH[àHY[ù\À€»H[][]‹â‹»çH–à
[ù\ŸY⁄[Hõ»ÿ[YHù[ú H\»[ù»]¬à
àô]›ZWŸ[ô

HZŸ\»]òX⁄Àà‹ù[‹ô\\ôJ
Hö\ú›XZŸ\»H[ô‹»Hﬁ\›[H‹ôX]\»€òŸH[ôŸY\»
ŸYBà
à⁄YöW›\]Kò K€»^H»õ›[ô[ú⁄YHH[ù‹XŸH[ôHçH–à€€Y\»òX⁄»[à€ôHYXŸKà
ã¬à⁄Yà””ëíQ◊“PT’êP“Së◊‘’SëS”ëBã àXY€õ‹›X»ùZ[»€õH
X\òX⁄[ô»€äNà⁄X⁄[ÿÿ][€ú»\ôH›[[ú⁄YHH[ùçH–à⁄[à]⁄›[€€YBà
àòX⁄À[ô⁄»XYH[H
ô\€€ôHHYô\‹Ÿ\»⁄]Yåõ[ôH€àHSäKà\ŸY»ö[ôH€ôK][YH[ÿÿ][€ú¬à
à]‹ù[‹ô\\ôJ
Hõ›»XZŸ\»[àYò[òŸKà
ã¬à⁄[ò€YHô\‹⁄X\›òXŸKöÇú›]X»Z[ùó›◊€[ùÿ]¬ú›]X»X\›òXŸW‹ôX€‹ô›
ú◊›òXŸWÿùYé¬àŸYö[ôHêP—W”àMLú›]X»õ⁄Y[ù›òXŸW‹›\ù
õ⁄Y
Bû¬àYà
\◊›òXŸWÿùYäH◊›òXŸWÿùYàHX\ÿÿ\◊ÿÿ[ÿ êP—W”ã⁄^ô[ŸäX\›òXŸW‹ôX€‹ô›
KPS–◊––T‘‘TêSJN¬àYà
\◊›òXŸWÿùYàX\›òXŸW⁄[ö]‹›[ô[€ôJ◊›òXŸWÿùYãêP—W”äHOHT‘”“ Hô]\õé¬àX\›òXŸW‹›\ù
PT’êP—W”PR‘ N¬üBú›]X»õ⁄Y[ù›òXŸWŸ[\
õ⁄Y
Bû¬àX\›òXŸW‹›‹

N¬à⁄^ôW›àHX\›òXŸWŸŸ]ÿ€›[ù

N¬àõ‹à
⁄^ôW›HH»Hé»J  H¬àX\›òXŸW‹ôX€‹ô›é¬àYà
X\›òXŸWŸŸ]
K	úäHOHT‘”“ H€€ù[ùYN¬àZ[ùó›HH
Z[ùó›
\ãòYô\‹Œ¬àYà
JH
»ãú⁄^ôHà◊€[ùÿ]	âàH◊€[ùÿ]
»⁄^ô[Ÿä[]JJJH€€ù[ùYN¬à⁄\àÃMåN»[ù»H¬àõ‹à
[ùH»””ëíQ◊“PT’êP“Së◊‘’P“◊—T	âà»
[ù
\⁄^ô[ŸàHLé»
  Bà»
œH€úö[ùä
»À⁄^ô[ŸàHÀà	\ããò[ÿŸYÿûVŸJN¬àT‘”—“JQÀïêP—H[à[ù‹XŸNà
…]H⁄^ôH	]HûI\»ã
[ú⁄Y€ôY
JHH◊€[ùÿ]
K
[ú⁄Y€ôY
\ãú⁄^ôK
N¬àBüBàŸ[ŸBú›]X»õ⁄Y[ù›òXŸW‹›\ù
õ⁄Y
HﬂBú›]X»õ⁄Y[ù›òXŸWŸ[\
õ⁄Y
HﬂBàŸ[ôYÇú›]X»õ⁄Y[]W€[ô
õ⁄Y
Bû¬à‹ù[‹ô\\ôJ
N¬àYà
\◊Ÿ[]H	âà\◊›N	âà\◊ÿ€»	âà\◊Ÿ[]W‹ù[õö[ô»	âà\◊Ÿ[]W›\⁄◊ÿ[]ôH	âÇà\◊ÿù€[ù	âà◊Ÿ[]WÿùYà	âà\‹‹ó⁄[ù\õò[
◊Ÿ[]WÿùYäH	âà\◊Ÿ[]W€[ù
H¬à⁄Yà””ëíQ◊“PT’êP“Së◊‘’SëS”ëBà◊€[ùÿ]H
Z[ùó›
\◊Ÿ[]WÿùYé¬àŸ[ôYÇàX\ÿÿ\◊ŸúôYJ◊Ÿ[]WÿùYäN¬à◊Ÿ[]WÿùYàHïS¬à◊Ÿ[]W€[ùHùYN¬à[ù›òXŸW‹›\ù

N¬àBüBã àåŒàö\ú›ô\Ÿ\ùôHHõ‹õX[]àô]ûH€òŸH⁄]HYBà
à[][]‹â‹»êSH€õHYàHô]€‹ö»òZ[Y»[ö]X[^ôKÿ€€õôX›Çà
àH›\úõ›[ô[ô»ô]›ZWŸ[ô

H[ÿ^\»ô]\õú»Hõ‹úõ›ŸYêSKà
ã¬ú›]X»\‹Ÿ\úó›å◊›⁄YöWÿ€€õôX›
€€ú›⁄\à
ú‹⁄Y€€ú›⁄\à
ú\‹À[ù[Y[›]€\À€€ú›⁄\à
äù⁄JBû¬à€€ú›⁄\à
úôX\€€àHïS¬à\‹Ÿ\úó›\úè]⁄YöWÿ€€õôX›
‹⁄Y\‹À[Y[›]€\À	úôX\€€äN¬àYà
\úàOHT‘”“»	âà\◊Ÿ[]W€[ù	âÇà
\ôX\€€à
›ò€\
ôX\€€ãï‘ì”ë»T‘’”‘ë»äH	âà›ò€\
ôX\€€ãìëU”‘í»ì’ì’SëäJJJH¬àT‘”—’ QÀñ‘å◊H⁄KQöH€€õôX›[€àòZ[Yà	\»
	\ K[ù\õò[	]H\ôŸ\›	]Hãà\‹Ÿ\úó›◊€ò[YJ\úäKôX\€€è‹ôX\€€éàù[ö€õ›€àãà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
Kà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T“SïTìêS
JN¬à⁄YöW€Ÿôä
N¬à[]W€[ô

N¬àYà
◊Ÿ[]W€[ù
H¬àT‘”—“JQÀñ‘å◊Hô]ûZ[ô»⁄KQöH⁄]YH[][]‹àêSHäN¬à\úè]⁄YöWÿ€€õôX›
‹⁄Y\‹À[Y[›]€\À	úôX\€€äN¬àBàBàYà
⁄JH
ù⁄O\ôX\€€é¬àô]\õà\úé¬üBú›]X»[ùå◊›⁄YöW‹ÿÿ[ä⁄YöWÿ\›
õ›][ùX^
Bû¬à[ùè]⁄YöW‹ÿÿ[ä›]X^
N¬àYà
è	âà\◊Ÿ[]W€[ù
H¬à⁄YöW€Ÿôä
N¬àT‘”—’ QÀñ‘å◊Hÿÿ[àòZ[Y»ô]ûH⁄]YH[][]‹àêSHäN¬à[]W€[ô

N¬àYà
◊Ÿ[]W€[ù
Hè]⁄YöW‹ÿÿ[ä›]X^
N¬àBàô]\õàé¬üBú›]X»õ⁄Yô]›ZWŸ[ô
õ⁄Y
Bû¬à⁄YöW€Ÿôä
N¬à◊›⁄YöW€X[àHò[ŸN¬àYà
◊Ÿ[]W€[ù
H[ù›òXŸWŸ[\

N¬àYà
◊Ÿ[]W€[ù
H» àZŸHH[][]‹â‹»ò\›Y[[‹ûHòX⁄»[à€ôHYXŸH
ã¬à◊Ÿ[]WÿùYàHX\ÿÿ\◊ÿÿ[ÿ K⁄^ô[Ÿä[]JKPS–◊––T“SïTìêSPS–◊––TŒíU
N¬àT‘”—“JQÀë[][]‹àY[[‹ûHòX⁄»úõ€H⁄KQöNà	\»ã◊Ÿ[]WÿùYà»ûY\»ààõõ»
ô\›\ù[ô HäN¬àYà
\◊Ÿ[]WÿùYäH¬à€€ú›⁄\à
ò€€ú›ñÃWHH»îëT’TïSëÀããààN¬à\]W‹ÿ‹ôY[äãKàäN¬àï\⁄—[^JT◊’◊’P“‘ å
JN¬à\‹‹ô\›\ù

N¬àBà◊Ÿ[]W€[ùHò[ŸN¬àBà⁄^ôW›öY»HX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T—PHPS–◊––T“SïTìêS
N¬àT‘”—“JQÀêYù\à⁄KQöNà[ù\õò[êSHúôYH	]K\ôŸ\›PHõÿ⁄»	]Hã
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
K
[ú⁄Y€ôY
XöY N¬àYà
öY»MÕå
»çMäH» àX]ôHõ€€Hõ‹à⁄^ë–çMçHõ›‹»\»PH›ô\öXY
ã¬àT‘”—’ QÀí[ù\õò[Y[[‹ûH€»úòY€Y[ùYõ‹àHY[ùHÿ‹ôY[éàô\›\ù[ô»äN¬à€€ú›⁄\à
ò€€ú›ñÃWHH»îëT’TïSëÀããààN¬à\]W‹ÿ‹ôY[äãKàäN¬àï\⁄—[^JT◊’◊’P“‘ å
JN¬à\‹‹ô\›\ù

N¬àBà à[ôë”HX›\ôH[ôXYH€àH[ô[àHÿ[\àô\Ÿ[ù»]¬à
à\›[ò][€àÿ‹ôY[àYù\à\»[ôŸôã€»»õ›õ\⁄H›]€⁄[ô»RKà
ã¬àú‹Ÿ\‹^W€ÿ⁄ LJN¬àYà
◊Ÿòà	âà◊Ÿ\ôX›‹›ö\›ò[Y	âà
YY][W€Y[ùWÿX›]ôJ
H⁄^ôY€Y[ùWÿX›]ôJ
JJH¬àõ‹à
[ùHH◊Ÿ\ôX›‹›ö\Ÿö\ú›»H◊Ÿ\ôX›‹›ö\€\›»
 ﬁJBàõ‹à
[ùH◊Ÿ\ôX›‹›ö\Ÿö\ú›»◊Ÿ\ôX›‹›ö\€\›»
 ﬁ
H¬àZ[ùMó›
ú^[H	ú◊ŸòñﬁH
à–‘ó’»
»N¬à
ú^[H◊ÿùZ[[óÿú›ÿ\Mä
ú^[
N¬àBà€€ú›õ€€ù[‹⁄Y›»H◊Ÿ\ôX›‹›ö\Ÿö\ú›OH	âà◊Ÿ\ôX›‹›ö\€\›OH–‘ó“¬à◊€YY][WŸòó›ò[YHù[‹⁄Y›»◊€YY][WŸòó›ò[Y¬àH[ŸH¬à◊€YY][WŸòó›ò[YHò[ŸN¬àBà◊Ÿ\ôX›‹›ö\›ò[YHò[ŸN¬à◊›õŸŸ\ôX›Hò[ŸN¬àú‹Ÿ\‹^W›[õÿ⁄ 
N¬à\‹€óÿY\\ó‹Ÿ]Ÿ[[^WŸò] ◊Ÿ\‹ò[ŸJN¬üBÇã à›X⁄
€õH€àHŸ^Xõÿ\ôÿ‹ôY[é»H›X⁄⁄\\»›\ù⁄\ŸH[[àô\Ÿ]»ÿ]ôH›Ÿ\äKà[ô[à
à€€‹ô[ò]\Œ»ïU”î»ì’”H\õú»HX›\ôHNY‹ôY\»[àH[ô[]Ÿ[ã€»H›X⁄⁄[ù\»\õôY€Àà
ã¬ú›]X»ó⁄[ô]ó›
ú◊››X⁄¬ú›]X»õ⁄Y›X⁄Ÿ[òXõJõ€€€äBû¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMà€àH€à	âà◊››X⁄ÿ€€ùõ€Œ» àò]]ôHÿ[YH›X⁄€õH€àH€X[\àõÿ\ô
ã¬àŸ[ŸBà€àH◊››X⁄ÿ€€ùõ€Œ» à—ëà[€»\ÿXõ\»ò]]ôHÿ[YH[ôŸ^Xõÿ\ô›X⁄
ã¬àŸ[ôYÇà›]X»õ€€X›]ôN¬àYà
€àOHX›]ôJHô]\õé¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMàYà
\◊››X⁄Ÿÿ[YJH»
õ⁄Y
[€é»ô]\õé»H à
KçMà›X⁄⁄\›^\»[àô\Ÿ]Ÿ^\»€õHH^Ÿ\õ‹àHÿ[YBà
à⁄]€ã\ÿ‹ôY[àù]€úÀX\ÿ\⁄ZK›€ô\àåçãLLãL H
ã¬àŸ[ôYÇàX›]ôHH€é¬àYà
€äH»‹[◊‹Ÿ]€]ô[
î‘”—’’P“‘î’JN»ï\⁄—[^JT◊’◊’P“‘ Lå
JN»H à⁄\›\ù»\
ã¬àú‹Ÿ\‹^W€ÿ⁄ LJN¬à◊››X⁄Hú‹Ÿ\‹^WŸŸ]⁄[ú]Ÿ]ä
N¬àYà
◊››X⁄
Hó⁄[ô]óŸ[òXõJ◊››X⁄€äN¬àú‹Ÿ\‹^W›[õÿ⁄ 
N¬àYà
[€äH‹[◊‹Ÿ]€]ô[
î‘”—’’P“‘î’
N¬àT‘”—“JQÀï›X⁄	\…\»ã€à»õ€àààõŸôàã◊››X⁄»àààà
õ»[ú]]öXŸJHäN¬üBú›]X»õ€€›X⁄‹[ô[
[ù
ú[ù
úJH àô\‹ŸY»[ô⁄\ôK[à[ô[^[»
\»HX›\ôH\»\õôY
H
ã¬û¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMàYà
\◊››X⁄Ÿÿ[YJH»
õ⁄Y
\»
õ⁄Y
\N»ô]\õàò[ŸN»H àKçMZ[ò⁄õÿ\ôàŸ^\»€õH
HŸ^Xõÿ\ô	‹»Ÿ^\»\ôBà
à€X[\à[àHö[ôŸ\ù\\ôN»€ôHŸ]\\»HX\ﬁHÿ^JHH›€ô\Çà
àåçãLLãL»X\ÿ\⁄ZI‹»öY»ù]€ú»ÿ[àôH\Y
ã¬àŸ[ôYÇàYà
\◊››X⁄ÿ€€ùõ€»\◊››X⁄
Hô]\õàò[ŸN¬àó‹⁄[ù›¬àú‹Ÿ\‹^W€ÿ⁄ LJN¬àõ€€›€àHó⁄[ô]óŸŸ]‹›]J◊››X⁄
HOHó“SëUó‘’UW‘ëT‘—Q¬àó⁄[ô]óŸŸ]‹⁄[ù
◊››X⁄	ú
N¬àú‹Ÿ\‹^W›[õÿ⁄ 
N¬àYà
Y›€äHô]\õàò[ŸN¬à[ùHûHHûN¬à[ùHHHN» àH›X⁄⁄\ô\‹ù»‹⁄][€ú»⁄]Hù]€ú»€à‹
ã¬àYà
◊Ÿõ\OH‘ó–ì’”JH»H–‘ó’»HHH»HH–‘ó“HHHN»Bà[ŸHYà
◊Ÿõ\OH‘ó”Qï
H»HN»HH–‘ó’»HHH»H à]öXŸH\õôYH]X\ù\àYù
ã¬à[ŸHYà
◊Ÿõ\OH‘ó‘íQ“
H»H–‘ó“HHHN»HH»H à]öXŸH\õôYH]X\ù\àöY⁄
ã¬à
úH»
úHHN¬à◊›ZW‹⁄ŸHH\‹›[Y\óŸŸ]›[YJ
N¬àô]\õàùYN¬üBã àHŸ\›\ôHôX€€Y\»H⁄‹ùö\ùX[Ÿ^Hô\‹»Yù\àHö[ôŸ\à\»YùYà\»ŸY\»ÿ‹õ€[ô»[ôÿ[YBà
à[ú]€àHÿ[YHXõ›[òŸY]\»HôYH\⁄Xÿ[Ÿ^\À⁄]›]€Z[Z[ô»Hÿ[YI‹»ò]]ôH›X⁄ÿ‹ôY[ãà
ã¬ú›]X»Z[ù››X⁄ÿ€€ùõ€‹€
õ⁄Y
Bû¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMàô]\õà¬àŸ[ŸBà›]X»õ€€ÿ\◊Ÿ›€é¬à›]X»[ùﬁﬁKN¬à›]X»[ùç››\ùY[ù[¬à›]X»[ù[ô[ô◊›\HLK[ô[ô◊ﬁ[ô[ô◊ﬁN¬à›]X»[ùç›[ô[ô◊ÿ]¬à›]X»Z[ù›Ÿ^N¬àYà
\◊››X⁄ÿ€€ùõ€»◊››X⁄Ÿÿ[YH◊››X⁄⁄Ÿ^Xõÿ\ô◊‹⁄›ò\ó€€à◊›\ÿóŸö]ôJH¬àÿ\◊Ÿ›€àHò[ŸN»Ÿ^HH»[ù[H»[ô[ô◊›\HLN»ô]\õà¬àBàYà
◊››X⁄€\›ÿX›]ôJH[ô[ô◊›\HLN» àY[ùH›€ú»\Œ»YŸH›⁄\\»ô[XZ[à]òZ[XõH
ã¬à[ùN¬à[ùç›õ›»H\‹›[Y\óŸŸ]›[YJ
N¬àõ€€›€àH›X⁄‹[ô[
	û	ûJN¬àYà
›€à	âà]ÿ\◊Ÿ›€äH»ﬁH»ﬁHHN»›\ùYHõ›Œ»BàYà
›€äH»H»HHN»BàYà
[ô[ô◊›\èH	âàõ›»H[ô[ô◊ÿ]àÕL
H¬àYà
[ô[ô◊›\◊–”’Sï
H¬àZ[ù›HH◊››X⁄ÿö[ô‹[ô[ô◊›\N¬àŸ^HH€€ùõ€⁄Ÿ^W€X\⁄ JN»[ù[Hõ›»
»¬à€€ùõ€ŸôX]\ôW›öYŸŸ\äJN¬àBà[ô[ô◊›\HLN¬àBàYà
Y›€à	âàÿ\◊Ÿ›€à	âàõ›»H›\ùYÃ
H¬à[ù»HLKHHﬁHHHHﬁN¬àYà
Xú 
HHL	âàXú JHHL	âàõ›»H›\ùYèHå
H»H◊“”¬à[ŸHYà
Xú 
HàLXú JHàL
H¬àYà
Xú 
HàXú JJBà»HﬁH–‘ó“»H»
»◊’‘”à◊’‘‘äBààﬁHèH–‘ó“
à»H»
»◊–ì’”à◊–ì’‘äBàà»◊‘’“TW”à◊‘’“TW‘é¬à[ŸHYà
ﬁ–‘ó’»»JH»HH»◊”’Tà◊”—’”é¬à[ŸHYà
ﬁèH–‘ó’»
à»JH»HH»◊‘ó’Tà◊‘ó—’”é¬à[ŸHYà
H
H»H◊‘’“TW’T¬à[ŸHYà
ﬁH–‘ó“»
H»H◊‘’“TW—’”é¬àH[ŸHYà
ﬁ–‘ó’»»	âàﬁH–‘ó“»
H»H◊’¬à[ŸHYà
ﬁèH–‘ó’»
à»»	âàﬁH–‘ó“»
H»H◊’é¬à[ŸHYà
ﬁ–‘ó’»»	âàﬁHèH–‘ó“
à»»
H»H◊–ì¬à[ŸHYà
ﬁèH–‘ó’»
à»»	âàﬁHèH–‘ó“
à»»
H»H◊–îé¬à[ŸHYà
ﬁ–‘ó’»»
H»H◊”Qï¬à[ŸHYà
ﬁèH–‘ó’»
à»»
H»H◊‘íQ“¬à[ŸHYà
ﬁH–‘ó“»
H»H◊’‘¬à[ŸHYà
ﬁHèH–‘ó“
à»»
H»H◊–ì’”N¬àYà
»	âàXú 
HHL	âàXú JHHL
H»H◊–”’Sï» àŸ[ùôH\ÿ[à›\ùH›XõH\
ã¬àYà
»èH
H¬àYà
Xú 
HHL	âàXú JHHL	âà◊››X⁄€\›ÿX›]ôJH¬à[ô[ô◊›\HLN¬àH[ŸHYà
»OH◊“”	âàXú 
HHL	âàXú JHHL
H¬àYà
[ô[ô◊›\èH	âàõ›»H[ô[ô◊ÿ]HÕL	âÇàXú ﬁH[ô[ô◊ﬁ
Hå	âàXú ﬁHH[ô[ô◊ﬁJHå
H¬à[ô[ô◊›\HLN¬à€€ùõ€ŸôX]\ôW›öYŸŸ\ä◊››X⁄ÿö[ô’◊—’PìWJN¬àŸ^HH€€ùõ€⁄Ÿ^W€X\⁄ ◊››X⁄ÿö[ô’◊—’PìWJN»[ù[Hõ›»
»¬àH[ŸH¬à[ô[ô◊›\HŒ»[ô[ô◊ﬁHﬁ»[ô[ô◊ﬁHHﬁN»[ô[ô◊ÿ]Hõ›Œ¬àBàH[ŸH¬à[ô[ô◊›\HLN¬àZ[ù›HH◊››X⁄ÿö[ôŸ◊N¬àŸ^HH€€ùõ€⁄Ÿ^W€X\⁄ JN»[ù[Hõ›»
»¬à€€ùõ€ŸôX]\ôW›öYŸŸ\äJN¬àBàBàBàÿ\◊Ÿ›€àH›€é¬àYà
õ›»èH[ù[
HŸ^HH¬àô]\õàŸ^N¬àŸ[ôYÇüBú›]X»õ€€›X⁄‹⁄[ù
[ù
ùû[ù
ùûJH àô\‹ŸY»[ô⁄\ôK[àö\ùX[—^[»
ã¬û¬à[ùN¬àYà
]›X⁄‹[ô[
	û	ûJJHô]\õàò[ŸN¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬à à“VëHÿÿ[\»HçMúY[ùHöY]‹‹ùàX\\»õ›Y⁄]ÿ[YBà
àöY]‹‹ù€»H⁄KQöHŸ^Xõÿ\ô€‹ö‹»]ŒÕÕ€Àà
ã¬à€€ú›[ù‹öY⁄[àH◊ÿ\ôXHà»◊ÿ^àQQUSW”‘íQ“Sé¬à€€ú›[ù\ôXHH◊ÿ\ôXHà»◊ÿ\ôXHàQQUSW’íQUŒ¬àYà
‹öY⁄[àH‹öY⁄[àèH‹öY⁄[à
»\ôXHHèH‹öY⁄[à
»\ôXJHô]\õàò[ŸN¬àYà
◊⁄Ÿ^Xõÿ\ôŸ‹öY
H¬à
ùûH
H‹öY⁄[äH
àŒ»\ôXN¬à
ùûHH
HH‹öY⁄[äH
àŒ»\ôXN¬àH[ŸH¬à
ùûH
H‹öY⁄[äH
àì»\ôXN¬à
ùûHHMà
»
HH‹öY⁄[äH
àì»\ôXN¬àYà

ùûHèHì
Hô]\õàò[ŸN¬àBàH[ŸH»
ùûH»Œ»
ùûHHH»Œ»Bàô]\õàùYN¬üBÇã à€ã\ÿ‹ôY[àŸ^Xõÿ\ôàõ›‹»Ÿà»Ÿ^\»
ååö\ùX[^[»Hå[ô[^[ H[ôHõ›€Hõ›»ŸàŒÇà
à“Qï
ÿ\][]\úÀ›^\»€äKLå»
ù[Xô\ú K œH
ﬁ[Xõ€ K‘P—KSUKVQH
⁄›À⁄YHH\‹›€‹ô
H[ôà
à“»
›€ô\àåçãLLKLçàﬁX€[ô»õ›Y⁄YŸ\»ÿ\»€›»[ôHY[à\‹›€‹ôY\‹ Kà\HŸ^K‹éàH[›ô\»Bà
à›\ú€‹à
€»ô\X]
Kà\\»HŸ^H[ô\à]»[]\»
»⁄]õ›[ô»\YHòX⁄ Kàô]\õú»ò[ŸHõ‹àòX⁄Àà
ã¬àŸYö[ôH–ó÷LàŸYö[ôH–ó÷HN àX]ôHH€X\àÿ\ô[›»H\‹›€‹ôöY[
ã¬ú›]X»€€ú›⁄\à
ò€€ú›–ó‘Q—T÷ÕHH¬àòXòŸYô⁄Zö€[õ‹\ú›Hùﬁ^àãàêPê—Që“Rí”Sì‘Tî’Hï÷VàãàåLåÕMçŒLKŒé 
WŸâêã»W»ãàñ◊^ﬂH…WääœW◊èâWãã»W»ãüN¬ô[ù[H»–ó‘“QïHé–ó”ïSK–ó‘÷SK–ó‘‘P—K–ó—S–ó—VQK–ó”“À–ó”àN¬ú›]X»õ⁄Yÿó⁄Ÿ^W‹ôX›
[ùÀ[ù
û[ù
ûK[ù
ùÀ[ù
ö
Bû¬àYà
»é
H»
ûH–ó÷
»
»	H H
àå»
ûHH–ó÷H
»
»» H
àå»
ù»Hå»
öHå»ô]\õé»Bà
ûH–ó÷
»
»Hé
H
àå»
ûHH–ó÷H
»»
ù»Hå»
öHMé¬üBú›]X»[ùÿó⁄]
[ùû[ùûJBû¬àYà
◊⁄Ÿ^Xõÿ\ôŸ‹öY
H¬àõ‹à
[ù»H»»–ó”é»
 ⁄ H¬àYà
\◊⁄Ÿ^Xõÿ\ô€Xô[÷⁄◊VÃJH€€ù[ùYN¬à[ùKÀ»ò]]ôW⁄ÿó‹ôX›
À	û	ûK	ùÀ	ö
N¬àYà
ûèH	âàû
»»	âàûHèHH	âàûHH
»
Hô]\õàŒ¬àBàô]\õàLN¬àBàõ‹à
[ù»H»»–ó”é»   H¬à[ùKÀ»ÿó⁄Ÿ^W‹ôX›
À	û	ûK	ùÀ	ö
N¬àYà
ûèH	âàû
»»	âàûHèHH	âàûHH
»
Hô]\õàŒ¬àBàô]\õàLN¬üBú›]X»õ€€◊⁄ÿó‹ŸX‹ô]» à\[ô»H\‹›€‹ô
HVQHŸ^H⁄›‹»]
H
ã¬ú›]X»õ€€◊⁄ÿó‹⁄›Œ» à\‹›€‹ô⁄›€à[àù[
ã¬ú›]X»õ⁄YÿóŸò] €€ú›⁄\à
ù]K€€ú›⁄\à
úõ€\€€ú›⁄\à
ù^[ù[ŸKõ€€⁄Yù[ù›\ã[ùô\‹ŸY
Bû¬à àHôXŸY[ô»⁄KQöH\›\Ÿ\»ù[\ô\€€][€àXY[ô»›ô\õ^\Àà\¬à
à⁄\ôYŸ^Xõÿ\ô›€ú»H⁄€HŸ[ùôHöY]‹‹ù€à]ô\ûH[ùûH]à
ã¬à◊€[€õ◊ÿ€›[ùH»◊Ÿ‹öY€X\ö◊›»H»◊Ÿ‹öY⁄XY[ô»Hò[ŸN»◊Ÿ‹öY‹Ÿ[ﬁHHLN¬à◊€ò]]ôW›ZW‹ÿ‹ôY[èYò[ŸN»◊€ò]]ôW‹ôX›ÿ€›[ùL»◊ÿÿ\\ôW€ò]]ôW‹ôX›œYò[ŸN¬à◊€›ó›^HïS¬àõŸÿ€X\ä
N¬àõŸ›]J]JN¬à⁄\àñÕN» àHõ€\⁄‹ù[ôY»ö]
€ô»ô]€‹ö»ò[Y\ H
ã¬à€úö[ùäã⁄^ô[Ÿàãâ\»ãõ€\
N¬à⁄[H
›õ[ääHà	âàõŸ›^‹€X[
ããùYJHàìHLäH»⁄^ôW›H›õ[ääN»ñ€H◊HH	ÀâŒ»ñ€HóHH	ÀâŒ»ñ€HWHH»BàYà
◊⁄ÿó‹ŸX‹ô]
H¬à€€ú›[ùXô[›»HõŸ›^‹€X[
ï“KQíHãKùYJN¬à€€ú›[ùõ€€HHìHLàHXô[›»Hé¬à⁄[H
ñÃH	âàõŸ›^‹€X[
ããùYJHàõ€€JBàñ‹›õ[ääHHWHH¬àõŸ›^‹€X[
ãÃãï“KQíHãKò[ŸJN¬à[ùò[YW›»HõŸ›^‹€X[
ããùYJN¬àõŸ›^‹€X[
ìHàHò[YW›ÀÃãããò[ŸJN¬àH[ŸHõŸ›^‹€X[
ãÃããKò[ŸJN¬àõŸŸúò[YJããìHLãMäN¬à[ù[àH
[ù
\›õ[ä^
Kö\ú›H[ààM»[àHMà¬à⁄[H
ö\ú›[à	âà

[ú⁄Y€ôY⁄\ä]^Ÿö\ú›H	àÃ
HOH
H
 Ÿö\ú›¬à⁄\à⁄›€ñÃåN¬àYà
◊⁄ÿó‹ŸX‹ô]	âà\◊⁄ÿó‹⁄›»	âà[ààö\ú›
H¬à[ù\›Hö\ú›⁄\ú»H¬àõ‹à
[ùHHö\ú›»H[é»
 ⁄JBàYà


[ú⁄Y€ôY⁄\ä]^⁄WH	àÃ
HOH
H»\›HN»
 ÿ⁄\úŒ»Bà[ùàH⁄\ú»HN¬àYà
ààM
HàHM¬àY[\Ÿ]
⁄›€ã	 âÀäN¬à⁄^ôW›Z[H
⁄^ôW›
J[àH\›
N¬àY[X‹J⁄›€à
»ã^
»\›Z[
N¬à⁄›€ñ€à
»Z[HH	◊…Œ»⁄›€ñ€à
»Z[
»WHH¬àH[ŸH€úö[ùä⁄›€ã⁄^ô[Ÿà⁄›€ãâ\◊»ã^
»ö\ú›
N¬à⁄YàP””ëíQ◊’SPSëT’–ì–Të”—MMàYà
YY][W€Y[ùWÿX›]ôJ
JH¬à◊⁄Ÿ^Xõÿ\ôŸ‹öYHùYN¬à◊⁄Ÿ^Xõÿ\ôÿ›\àH›\é»◊⁄Ÿ^Xõÿ\ô‹ô\‹ŸYHô\‹ŸY¬à◊⁄Ÿ^Xõÿ\ô‹⁄›»H◊⁄ÿó‹⁄›Œ¬à◊⁄Ÿ^Xõÿ\ô‹⁄YùH⁄Yù	âà[ŸHOH¬à◊Ÿ‹öY€YY][HHùYN»◊Ÿ‹öY⁄XY[ô»HùYN¬à◊Ÿ‹öYŸõ€›\àHò[ŸN¬à◊€ò]]ôW›ZW‹ÿ‹ôY[èYò[ŸN»◊€ò]]ôW€\›ÿÿ\ôœYò[ŸN¬à◊Ÿ‹öY€X\ö◊›œL»◊Ÿ‹öY‹Ÿ[ﬁOKLN¬à◊Ÿ‹öY‹›ÿ]⁄‹›\ù\◊Ÿ‹öY‹›ÿ]⁄Ÿ[ôL¬à◊€ò]]ôW‹ÿ‹õ€ÿ€›[ùL¬àY[ùWÿÿ\ŸJ◊⁄Ÿ^Xõÿ\ô⁄XY[ôÀ⁄^ô[Ÿà◊⁄Ÿ^Xõÿ\ô⁄XY[ôÀà◊⁄ÿó‹ŸX‹ô]»õ€\àìô]€‹ö»ò[YHäN¬à◊⁄Ÿ^Xõÿ\ô⁄XY[ô÷‹◊‹⁄^ôW‹OOLMOŒNú◊‹⁄^ôW‹OåLèÃLNåNWHH¬à[€õ”[ôH
öXY[ôœIú◊€[€õ◊€[ô\÷ÃN¬à€úö[ùäXY[ôÀOù^⁄^ô[ŸàXY[ôÀOù^â\»ã◊⁄Ÿ^Xõÿ\ô⁄XY[ô N¬àXY[ôÀOûLMé»XY[ôÀOûOL»XY[ôÀOúÿÿ[OLN¬àXY[ôÀOö[öœLçM»XY[ôÀOòYò[òŸOLLé»XY[ôÀOò[Y€ó‹öY⁄Yò[ŸN¬à◊€[€õ◊ÿ€›[ùLN¬à€úö[ùä◊⁄Ÿ^Xõÿ\ôŸöY[⁄^ô[Ÿà◊⁄Ÿ^Xõÿ\ôŸöY[â\»ã⁄›€äN¬àY[\Ÿ]
◊⁄Ÿ^Xõÿ\ô€Xô[À⁄^ô[Ÿà◊⁄Ÿ^Xõÿ\ô€Xô[ N¬à€€ú›[ùYŸHH[ŸHOH»
⁄Yù»Hà
Hà[ŸN¬à◊⁄Ÿ^Xõÿ\ô‹YŸHHYŸN¬à›]X»€€ú›⁄\à
ò€€ú›€€ùõ€÷Õ◊HH»óàãåLå»ãà œHãî‹XŸHãèãî⁄›»ãì“»àN¬àõ‹à
[ù»H»»–ó”é»
 ⁄ H¬à⁄\à€ôVÃóHHÃN¬à€€ú›⁄\à
õXô[¬àYà
»é
H»€ôVÃHH–ó‘Q—T÷‹YŸWV⁄◊N»Yà
€ôVÃHOH	»	 H€€ù[ùYN»Xô[H€ôN»Bà[ŸHYà
»OH–ó‘“Qï	âàYŸHèHäHXô[HYŸHOHà»à œHààåLå»é¬à[ŸHYà
»OH–ó‘÷SH	âàYŸHèHäH€€ù[ùYN¬à[ŸHYà
»OH–ó—VQH	âà\◊⁄ÿó‹ŸX‹ô]
H€€ù[ùYN¬à[ŸHYà
»OH–ó”ïSH	âà[ŸHèHäHXô[HêPê»é¬à[ŸHYà
»OH–ó‘÷SH	âà[ŸHOH HXô[HêPê»é¬à[ŸHYà
»OH–ó—VQH	âà◊⁄ÿó‹⁄› HXô[HíYHé¬à[ŸHXô[H€€ùõ€÷⁄»HéN¬à€úö[ùä◊⁄Ÿ^Xõÿ\ô€Xô[÷⁄◊K⁄^ô[Ÿà◊⁄Ÿ^Xõÿ\ô€Xô[÷⁄◊Kâ\»ãXô[
N¬àBàõŸÿ€ÿ⁄ 
N»õŸÿò]\ûJ
N»õŸ‹ô\Ÿ[ù

N¬àô]\õé¬àBàŸ[ôYÇà⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMàYà
[[äHõŸ›^‹€X[
LãêNìëVéïTHŒêêP“»ãKò[ŸJN¬àŸ[ŸBàYà
[[äHõŸ›^‹€X[
LãïT‘àNìëVéïTHãKò[ŸJN¬àŸ[ôYÇà[ŸHõŸ›^
K⁄›€ãäN¬à€€ú›[ùYŸHH[ŸHOH»
⁄Yù»Hà
Hà[ŸN¬àõ‹à
[ù»H»»–ó”é»   H¬à[ùKÀ»ÿó⁄Ÿ^W‹ôX›
À	û	ûK	ùÀ	ö
N¬àYà
»OH–ó—VQH	âà\◊⁄ÿó‹ŸX‹ô]
H€€ù[ùYN» à€õHõ‹à\‹›€‹ô»
ã¬à⁄\àXñÕóHHàé¬à€€ú›⁄\à
ú€X[HïS» àXô[[àH€X[õ€ù
ã¬àõ€€]H
»OH–ó‘“Qï	âà⁄Yù	âà[ŸHOH
H
»OH–ó—VQH	âà◊⁄ÿó‹⁄› N¬àYà
»é
H»XñÃHH–ó‘Q—T÷‹YŸWV⁄◊N»XñÃWHH»Yà
XñÃHOH	»	 H€€ù[ùYN»Bà[ŸHYà
»OH–ó‘“Qï
H€úö[ùäXã⁄^ô[ŸàXãP◊“‘“Qï
N¬à[ŸHYà
»OH–ó”ïSJH€X[H[ŸHèHà»êPê»ààåLå»é¬à[ŸHYà
»OH–ó‘÷SJH€X[H[ŸHOH»»êPê»ààà œHé¬à[ŸHYà
»OH–ó‘‘P—JH€úö[ùäXã⁄^ô[ŸàXãP◊“‘‘P—JN¬à[ŸHYà
»OH–ó—S
H€úö[ùäXã⁄^ô[ŸàXãP◊“—S
N¬à[ŸHYà
»OH–ó—VQJH€úö[ùäXã⁄^ô[ŸàXãP◊“—VQJN¬à[ŸH€X[Hì“»é¬àõ€€€àH»OH›\ãàH»OHô\‹ŸY]¬àYà
äHõŸ‹ôX›

»ãH
»ã»HHäN¬à[ŸHYà
€äHõŸ‹ôX›

»ãH
»ã»HH N¬àõŸŸúò[YJ
»ãH
»ã»HH€àà»ààJN¬àYà
€X[
H»[ù»HõŸ›^‹€X[
€X[ãùYJN»õŸ›^‹€X[

»
»H H»ãH
»
HJH»ã€X[à»àãò[ŸJN»Bà[ŸHõŸ›^

»
»H
[ù
\›õ[äXäH
à
H»ãH
»
H
H»ãXãà»àäN¬àBàõŸÿ€ÿ⁄ 
N¬àõŸÿò]\ûJ
N¬àõŸ‹ô\Ÿ[ù

N¬üBú›]X»õ€€^Ÿ[ùûJ€€ú›⁄\à
ù]K€€ú›⁄\à
úõ€\⁄\à
òùYã⁄^ôW›X^
Bû¬à[ù[ŸHH›\àHô\‹ŸYHLN» à[ŸH]\úÀàù[Xô\úÀ»ﬁ[Xõ€»
ã¬àõ€€⁄YùHò[ŸKôYò]»HùYN¬à[ùç›WŸ›€àHW‹ô\H¬à⁄YôYàSPSëT’’RW’êP—BàT‘”—“JQÀïRW’êSî“US”ã	[Ÿ^Xõÿ\ôY[ù\ã	\»ãà
€ô»€ô Y\‹›[Y\óŸŸ]›[YJ
K◊⁄ÿó‹ŸX‹ô]»ú\‹›€‹ôààõô]€‹öÀ[ò[YHäN¬àŸ[ôYÇà◊⁄ÿó‹⁄›»Hò[ŸN¬à◊››X⁄⁄Ÿ^Xõÿ\ôHùYN¬à›X⁄Ÿ[òXõJùYJN¬à⁄[H
JH¬àYà
ôYò] H»ÿóŸò] ]Kõ€\ùYã[ŸK⁄Yù›\ãô\‹ŸY
N»ôYò]»Hò[ŸN»Bà[ù»HLN» àŸ^H»\H\»\‹»
ã¬à[ùûûN¬àõ€€H›X⁄‹⁄[ù
	ùû	ùûJN¬àYà

H»[ùHÿó⁄]
ûûJN»Yà
OH–ó—VQH	âà\◊⁄ÿó‹ŸX‹ô]
HHLN¬àYà
OHô\‹ŸY
H»ô\‹ŸYH»Yà
èH
H›\àH»ôYò]»HùYN»HBà[ŸHYà
ô\‹ŸYèH
H»»Hô\‹ŸY»ô\‹ŸYHLN»ôYò]»HùYN»H à\Y⁄[àHö[ôŸ\àYù»
ã¬àZ[ù››€àHŸ^\◊‹€

N¬à[ùç›õ›»H\‹›[Y\óŸŸ]›[YJ
N¬àõ€€›\Hò[ŸN¬àYà
›€à	àJH»WŸ›€àHõ›Œ»W‹ô\Hõ›»
»»›\HùYN»Bà[ŸHYà

◊⁄Ÿ^\»	àJH	âàWŸ›€à	âàõ›»èHW‹ô\
H»W‹ô\Hõ›»
»L»›\HùYN»BàYà
›\
H» àô^Ÿ^H
õ[ö»ﬁ[Xõ€€›»[ôHY[àVQH\ôH⁄⁄\Y
H
ã¬à€€ú›[ùYŸHH[ŸHOH»
⁄Yù»Hà
Hà[ŸN¬à»›\àH
›\à
»JH	H–ó”é¬à⁄[H

›\àé	âà–ó‘Q—T÷‹YŸWVÿ›\óHOH	»	 Hà
›\àOH–ó‘÷SH	âàYŸHèHäH
›\àOH–ó—VQH	âà\◊⁄ÿó‹ŸX‹ô]
JN¬àôYò]»HùYN¬àBàYà
J◊⁄Ÿ^\»	àJJHWŸ›€àH¬àYà
›€à	àäH»H›\é¬àYà
›€à	à
H¬à⁄^ôW›H›õ[äùYäN¬àYà
[
H¬à⁄YôYàSPSëT’’RW’êP—BàT‘”—“JQÀïRW’êSî“US”ã	[Ÿ^Xõÿ\ôXòX⁄»ã
€ô»€ô Y\‹›[Y\óŸŸ]›[YJ
JN¬àŸ[ôYÇà◊⁄Ÿ^Xõÿ\ôŸ‹öYHò[ŸN»◊€[€õ◊ÿ€›[ùH¬à◊››X⁄⁄Ÿ^Xõÿ\ôHò[ŸN»›X⁄Ÿ[òXõJò[ŸJN»ô]\õàò[ŸN»Bà»»K[»H⁄[H
	âà

[ú⁄Y€ôY⁄\äXùYñ€H	àÃ
HOH
N»ùYñ€HH»ôYò]»HùYN¬àBàYà
»èH
H¬à⁄^ôW›H›õ[äùYäN¬à€€ú›[ùYŸHH[ŸHOH»
⁄Yù»Hà
Hà[ŸN¬àYà
»é
H»⁄\à»H–ó‘Q—T÷‹YŸWV⁄◊N»€€ú›⁄\à
ù]àH
[ú⁄Y€ôY⁄\äX»OHŸà»∏†™»àà
[ú⁄Y€ôY⁄\äX»OH»∏†´àÇà
[ú⁄Y€ôY⁄\äX»OHH»∞®»àà
[ú⁄Y€ôY⁄\äX»OHà»∏†(ààÇà
[ú⁄Y€ôY⁄\äX»OH»»∏†&Hàà
[ú⁄Y€ôY⁄\äX»OH»∏†'HààïS¬à⁄^ôW›û]\»H]à»›õ[ä]äHàN¬àYà
»OH	»	»	âà
»û]\»X^
H»Yà
]äHY[X‹JùYà
»]ãû]\ N»[ŸHùYñ€HHŒ»ùYñ€
»û]\◊HH»HBà[ŸHYà
»OH–ó‘“Qï
H»Yà
[ŸHOH
H⁄YùH\⁄Yù»[ŸH[ŸHH[ŸHOHà»»àé»Bà[ŸHYà
»OH–ó”ïSJH[ŸHH[ŸHèHà»àé¬à[ŸHYà
»OH–ó‘÷SJH[ŸHH[ŸHOH»»àŒ¬à[ŸHYà
»OH–ó‘‘P—JH»Yà

»HX^
H»ùYñ€HH	»	Œ»ùYñ€
»WHH»HBà[ŸHYà
»OH–ó—S
H»Yà

H»»K[»H⁄[H
	âà

[ú⁄Y€ôY⁄\äXùYñ€H	àÃ
HOH
N»ùYñ€HH»Bà[ŸHYà
»OH–ó—VQJH◊⁄ÿó‹⁄›»H\◊⁄ÿó‹⁄›Œ¬à[ŸH»◊⁄Ÿ^Xõÿ\ôŸ‹öYHò[ŸN»◊€[€õ◊ÿ€›[ùH¬à◊››X⁄⁄Ÿ^Xõÿ\ôHò[ŸN»›X⁄Ÿ[òXõJò[ŸJN»ô]\õàùYN»BàôYò]»HùYN¬àBàï\⁄—[^JT◊’◊’P“‘ »MHàå
JN¬àBüBÇã à\›Hô]€‹ö»[ôŸY\]
ïî HYà]€‹ö‹Àà⁄›‹»””ìëP’Së»Œ»HôX\€€à[à
ù⁄HYàõ›à
ã¬ú›]X»\‹Ÿ\úó›⁄YöW›\›⁄ŸY\
€€ú›⁄\à
ú‹⁄Y€€ú›⁄\à
ú\‹À€€ú›⁄\à
äù⁄JBû¬à€€õôX›[ô◊‹ÿ‹ôY[ä‹⁄Y\]W‹ÿ‹ôY[äN¬à\‹Ÿ\úó›HHå◊›⁄YöWÿ€€õôX›
‹⁄Y\‹ÀML⁄JN¬à⁄YöW€Ÿôä
N¬àYà
HOHT‘”“ Hô]\õàN¬à€úö[ùä◊›⁄YöW‹‹⁄Y⁄^ô[Ÿà◊›⁄YöW‹‹⁄Yâ\»ã‹⁄Y
N¬à€úö[ùä◊›⁄YöW‹\‹À⁄^ô[Ÿà◊›⁄YöW‹\‹Àâ\»ã\‹ N¬à⁄YöWÿ‹ôY◊‹ÿ]ôJ
N¬àô]\õàT‘”“Œ¬üBú›]X»õ⁄Y⁄YöW⁄Ÿ\‹ÿ‹ôY[äõ⁄Y
Bû¬à€€ú›⁄\à
ò€€ú›“÷ÃóHH»ê””ìëP’QàSPSëT’“SãïT—HT»“KQíKààN¬à\]W‹ÿ‹ôY[ä“ÀãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬üBÇã à”ëH—UTÿ‹ôY[à
›€ô\àåçãLLKLç
NàHTà€ŸH]õ⁄[ú»[XSô\›	‹»›€àŸ]\ô]€‹öÀHò[YH[ô\‹›€‹ôà
à»\H[ú›XY[ô⁄]\»\[ö[ôÀà€ôNàÿZ][ôÀHH€ôH\»õ⁄[ôYà
ã¬àŸYö[ôH”ëW‘—UT”RSàL àHŸ]\ô]€‹ö»€‹Ÿ\»Yù\à\»X[ûHZ[ù]\»
ã¬ú›]X»õ⁄Y€ôW‹ÿ‹ôY[ä€€ú›⁄\à
ò\€€ú›⁄\à
úÀ€€ú›Z[ù›
ú\ã[ù€ôJBû¬àõŸÿ€X\ä
N¬àõŸ›]JP◊’“QíHà”ëH—UTäN¬à[ùHHŒ¬àYà
\äH» àà\à[Ÿ[N»HY⁄ÿ‹ôY[à\»H]ZY]õ€ôH
ã¬à€€ú›[ùàH\ò€ŸYŸ[óŸŸ]⁄^ôJ\äKÿ»HãHLHÕŒ¬àõ‹à
[ùàH»àé»ä  Bàõ‹à
[ù»H»»é»   BàYà
\ò€ŸYŸ[óŸŸ][Ÿ[J\ãÀäJHõŸ‹ôX›

»»
àÿÀL
»à
àÿÀÿÀÿÀäN¬àBà€€ú›[ùHŒ¬à⁄\àò[YVÃçK\‹›€‹ôÃLóN¬à€úö[ùäò[YK⁄^ô[Ÿàò[YKâ\»ã\
N¬à€úö[ùä\‹›€‹ô⁄^ô[Ÿà\‹›€‹ôâ\»ã N¬à⁄[H
ò[YVÃH	âàõŸ›^‹€X[
ò[YKãùYJHàìHHJBàò[YV‹›õ[äò[YJHHWHH¬à⁄[H
\‹›€‹ôÃH	âàõŸ›^‹€X[
\‹›€‹ôãùYJHàìHHJBà\‹›€‹ô‹›õ[ä\‹›€‹ô
HHWHH¬àõŸ›^‹€X[
Kî––SàTàããò[ŸJN»H
œHL¬àõŸ›^‹€X[
Kï“KQíHãKò[ŸJN»H
œH¬àõŸ›^‹€X[
Kò[YKãò[ŸJN»H
œHLé¬àõŸ›^‹€X[
KîT‘’”‘ëãKò[ŸJN»H
œH¬àõŸ›^‹€X[
K\‹›€‹ôãò[ŸJN¬àõŸ‹ôX›
ãLãìHLãçJN¬àõŸ›^‹€X[ÿŸ[ù\äLL€ôH»î”ëH””ìëP’Qààï–RUSë»ì‘à”ëHãäN¬àõŸ›^‹€X[ÿŸ[ù\äLå€ôH»ì‘SàNLãåMéçåHààì‘Sà—UTQ—HãäN¬àõŸ›^ÿŸ[ù\äLÕêŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N¬àõŸÿò]\ûJ
N¬àõŸ‹ô\Ÿ[ù

N¬üBÇú›]X»õ€€◊›⁄YöW‹Ÿ]\€⁄Œ¬ã àŸ]\⁄KQöHúõ€HH€ôNà[XSô\›ôX€€Y\»]»›€à⁄KQöHô]€‹ö»õ‹àHô]»Z[ù]\»[ôH€ôHŸ[ô»Bà
à€YHô]€‹ö…‹»ò[YH[ô\‹›€‹ôúõ€HHŸXàYŸH
⁄YöW›\]Kò»‹ù[ äKà\ÿHHô]€‹ö‹»ù\›ÿÿ[õôYà
ã¬ú›]X»õ⁄Y€ôW‹Ÿ]\
€€ú›⁄YöWÿ\›
ò\À[ùäBû¬à⁄\à\ÃçK÷ÃLóKVŒMóN¬à›]X»Z[ù›\ñ‹\ò€ŸYŸ[ó–ïQëëTó”Só—ì‘ó’ëTî“S”ä
WK\‹\ò€ŸYŸ[ó–ïQëëTó”Só—ì‘ó’ëTî“S”ä
WN¬à‹ù[€ò[Y\ \⁄^ô[Ÿà\À⁄^ô[Ÿà N» àH]öXŸI‹»›€àŸ]\\‹›€‹ô
Ÿ\
H
ã¬à€úö[ùäK⁄^ô[ŸàKï“QíNïï‘N‘Œâ\Œ‘â\ŒŒ»ã\ N¬à€€ú›õ€€[⁄»H\ò€ŸYŸ[óŸ[ò€ŸU^
K\\ã\ò€ŸYŸ[ó—Xÿ◊”QQUSKK\ò€ŸYŸ[ó”X\⁄◊–UUÀùYJN¬àY[\Ÿ]
K⁄^ô[ŸàJN¬à à⁄KQöH\»[àXÿŸ\‹»⁄[ùôYY»[‹ôHŸàH⁄\	‹»[ù\õò[Y[[‹ûH[à\»úôYH[àHY[ù\À€»Bà
à[][]‹â‹»çH–à
[ù\ŸY⁄[Hõ»ÿ[YHù[ú H\»[ù»]»ô]›ZWŸ[ô

HZŸ\»]òX⁄»
‹àô\›\ù Kà
ã¬à[]W€[ô

N¬àõ‹à
Œ H¬à€€ú›⁄\à
ò€€ú›÷ÃWHH»î’TïSë»”ëH—UTããààN¬à\]W‹ÿ‹ôY[äÀKàäN¬àYà
‹ù[‹›\ù
\À\ÀäHOHT‘”“ H¬à‹ù[‹›‹

N¬à€€ú›⁄\à
ò€€ú›VÃóHH»î”ëH—UTQì’’TïàãîPT—HñHQ–RSãààN¬à\]W‹ÿ‹ôY[äKãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà€€ú›[ùç›H\‹›[Y\óŸŸ]›[YJ
N¬à[ù⁄›€àHLN¬à⁄\à‹⁄YÃÃ◊K\‹÷ÕçWN¬àõ€€€›Hò[ŸK[Y[›]Hò[ŸN¬àõ‹à
Œ H¬à◊›ZW‹⁄ŸHH\‹›[Y\óŸŸ]›[YJ
N» àHY[ù\»»õ›ò[\€Y\⁄[HH€ôH\»\ŸY
ã¬à€€ú›[ùH‹ù[‹€ô\ 
Hà¬àYà
OH⁄›€äH»€ôW‹ÿ‹ôY[ä\À[⁄»»\ààïS
N»⁄›€àH»BàYà
‹ù[›ZŸJ‹⁄Y⁄^ô[Ÿà‹⁄Y\‹À⁄^ô[Ÿà\‹ JH»€›HùYN»úôXZŒ»BàYà
Ÿ^\◊‹€

H	à
HúôXZŒ¬àYà
\‹›[Y\óŸŸ]›[YJ
HHà”ëW‘—UT”RSà
àå
àL
H»[Y[›]HùYN»úôXZŒ»Bàï\⁄—[^JT◊’◊’P“‘ å
JN¬àBàYà
Y€›
H¬à‹ù[‹›‹

N¬àYà
[Y[›]
H¬à€€ú›⁄\à
ò€€ú›ÃóHH»î”ëH—UT”‘—Qãäì’Së»–T»—Sï
KààN¬à\]W‹ÿ‹ôY[äãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàô]\õé¬àBà€€õôX›[ô◊‹ÿ‹ôY[ä‹⁄Y\]W‹ÿ‹ôY[äN¬àï\⁄—[^JT◊’◊’P“‘ ML
JN» à]H€ôHôXŸZ]ôH]»ù[ö»[›HàYŸH
ã¬à‹ù[‹›‹

N¬à€€ú›⁄\à
ù⁄HHïS¬à\‹Ÿ\úó›HH⁄YöW›\›⁄ŸY\
‹⁄Y\‹À	ù⁄JN¬àY[\Ÿ]
\‹À⁄^ô[Ÿà\‹ N¬àYà
HOHT‘”“ H»◊›⁄YöW‹Ÿ]\€⁄»HùYN»⁄YöW⁄Ÿ\‹ÿ‹ôY[ä
N»ô]\õé»Bà€€ú›⁄\à
ò€€ú›ñÃ◊HH»ê”’Sì’””ìëP’àã⁄KïñHQ–RSàîì”HH”ëO»àN¬à\]W‹ÿ‹ôY[äãÀêéñQT»ŒêêP“»äN¬àZ[ù›¬à⁄[H
J
HŸ^\◊‹€

JH	àäJHï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
J	àäJHô]\õé¬àBüBÇã à⁄€‹ŸHHô]€‹öŒàÿÿ[ã\›
›õ€ôŸ\›ö\ú›
K\‹›€‹ôà\›»H€€õôX›[€àôYõ‹ôHŸY\[ô»]à
ã¬ú›]X»õ⁄Y⁄YöW‹Ÿ]\
õ⁄Y
Bû¬à◊›⁄YöW‹Ÿ]\€⁄»Hò[ŸN¬à€€ú›⁄\à
ò€€ú›÷ÃWHH»ì”““Së»ì‘à“KQíKããààN¬à\]W‹ÿ‹ôY[äÀKàäN¬à›]X»V‘êSW–î‘◊–Uà⁄YöWÿ\›\÷ÃLóN¬à àHÿÿ[àôYY»ò\àô]Ÿ\àùYôô\ú»[àHò[úŸô\ãàŸY\[ù\õò[PBà
àY[[‹ûHõ‹à[ô[\]\»]ô[à⁄[àH[][]‹à›]H]ô\»[à‘êSKà
ã¬à◊›⁄YöW€X[àHùYN¬à[ùàHå◊›⁄YöW‹ÿÿ[ä\ÀLäN¬à⁄YöW€Ÿôä
N» àõ›ôYYY⁄[H⁄€‹⁄[ô»[ô\[ô»
ã¬à◊›⁄YöW€X[àHò[ŸN¬àT‘”—“JQÀï⁄KQöHÿÿ[éà	Yô]€‹ö‹»ãäN¬àYà
à
H¬à€€ú›⁄\à
ò€€ú›VÃóHH»ï“KQíHQì’’TïàãîPT—HñHQ–RSãààN¬à\]W‹ÿ‹ôY[äKãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà›]X»V‘êSW–î‘◊–Uà⁄\àõ›‹÷ÃMVÃçN¬à€€ú›⁄\à
ö][\÷ÃMWN¬à€úö[ùäõ›‹÷ÃL◊K⁄^ô[Ÿàõ›‹÷ÃL◊Kî”ëH—UTäN» àö\ú›àõ»\[ô»€àH]öXŸH
›€ô\àåçãLLKLç
H
ã¬à][\÷ÃHHõ›‹÷ÃL◊N¬àõ‹à
[ùHH»Hé»J  H¬à⁄\àõVÃNN¬àYà
›õ[ä\÷⁄WKú‹⁄Y
HàMJH€úö[ùäõK⁄^ô[ŸàõKâKåL‹Àãàã\÷⁄WKú‹⁄Y
N» à›]Ÿôéàããàà
ã¬à[ŸH€úö[ùäõK⁄^ô[ŸàõKâ\»ã\÷⁄WKú‹⁄Y
N¬à[ùò\ú»H\÷⁄WKúú‹⁄HàMå»»à\÷⁄WKúú‹⁄HàMÃà»ààN¬à€úö[ùäõ›‹÷⁄WK⁄^ô[Ÿàõ›‹÷⁄WKâ\◊	\»ãõKò\ú»OH»»äääàààò\ú»OHà»ääàààäàäN¬à][\÷ÃH
»WHHõ›‹÷⁄WN¬àBà€úö[ùäõ›‹÷€óK⁄^ô[Ÿàõ›‹÷€óKì’TàëU”‘í»äN¬à][\÷ÃH
»óHHõ›‹÷€óN¬à[ùHHà
»é¬à›]X»⁄\àõ‹ôŸ]ÃçN¬àYà
◊›⁄YöW‹‹⁄YÃJH»€úö[ùäõ‹ôŸ]⁄^ô[Ÿàõ‹ôŸ]ëì‘ë—U“KQíHäN»][\÷€J ◊HHõ‹ôŸ]»Bà◊⁄Ÿ^\◊€\›HùYN¬à[ùàHù[ó€\›
P◊’“QíHà“”‘—H“KQíHã][\ÀK
N¬à◊⁄Ÿ^\◊€\›Hò[ŸN¬àYà
à
Hô]\õé¬àYà
àOH
H»€ôW‹Ÿ]\
\ÀäN»ô]\õé»BàãKN» àúõ€H\ôNàãõãLHô]€‹ö‹Àà›\ãäÃHõ‹ôŸ]
ã¬àYà
àOHà
»JH» àõ‹ôŸ]àKôÀàôYõ‹ôH⁄]ö[ô»H]öXŸH»€€Y[€ôH
ã¬à⁄\àõVÕN¬à⁄\àåñÕN¬à[ùõH‹ò\€ò[YJ◊›⁄YöW‹‹⁄YõKåã⁄^ô[ŸàõJN¬à€€ú›⁄\à
ò€€ú›VÕHH»ëì‘ë—UT»“KQíHSëãíU»T‘’”‘ë»ãõKåàN¬à\]W‹ÿ‹ôY[äKà
»õêéëì‘ë—UŒêêP“»äN¬àZ[ù›¬à⁄[H
J
HŸ^\◊‹€

JH	àäJHï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
	àäH¬àY[\Ÿ]
◊›⁄YöW‹\‹À⁄^ô[Ÿà◊›⁄YöW‹\‹ N¬à◊›⁄YöW‹‹⁄YÃHH¬àùú◊⁄[ôW›¬àYà
ùú◊€‹[äù⁄YöHãïî◊‘ëPQ‘íUK	ö
HOHT‘”“ H»ùú◊Ÿ\ò\ŸW⁄Ÿ^Jú‹⁄YäN»ùú◊Ÿ\ò\ŸW⁄Ÿ^Jú\‹»äN»ùú◊ÿ€€[Z]

N»ùú◊ÿ€‹ŸJ
N»BàT‘”—“JQÀîÿ]ôY⁄KQöHõ‹ô€›[àäN¬à€€ú›⁄\à
ò€€ú›ÃWHH»ï“KQíHì‘ë”’SãààN¬à\]W‹ÿ‹ôY[äKêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàô]\õé¬àBà⁄\à‹⁄YÃÃ◊HHàã\‹÷ÕçWHHàé¬àõ€€ŸX›\ôHHùYN¬àYà
àäH»€úö[ùä‹⁄Y⁄^ô[Ÿà‹⁄Yâ\»ã\÷‹óKú‹⁄Y
N»ŸX›\ôHH\÷‹óKúŸX›\ôN»Bà[ŸHYà
]^Ÿ[ùûJP◊’“QíHàëU”‘í»êSQHãï“KQíHêSQHã‹⁄Y⁄^ô[Ÿà‹⁄Y
H\‹⁄YÃJHô]\õé¬àYà
ŸX›\ôJH¬àYà
\›ò€\
‹⁄Y◊›⁄YöW‹‹⁄Y
JH€úö[ùä\‹À⁄^ô[Ÿà\‹Àâ\»ã◊›⁄YöW‹\‹ N» à€õ›€éà›\ùúõ€H]
ã¬à◊⁄ÿó‹ŸX‹ô]HùYN¬àõ€€\YH^Ÿ[ùûJP◊’“QíHà“KQíHT‘’”‘ëã‹⁄Y\‹À⁄^ô[Ÿà\‹ N¬à◊⁄ÿó‹ŸX‹ô]Hò[ŸN¬àYà
]\Y
Hô]\õé¬àBà€€ú›⁄\à
ù⁄HHïS¬àYà
⁄YöW›\›⁄ŸY\
‹⁄Y\‹À	ù⁄JHOHT‘”“ H¬àY[\Ÿ]
\‹À⁄^ô[Ÿà\‹ N¬à€€ú›⁄\à
ò€€ú›ñÃóHH»ê”’Sì’””ìëP’àã⁄HN¬à\]W‹ÿ‹ôY[äããêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBàY[\Ÿ]
\‹À⁄^ô[Ÿà\‹ N¬à◊›⁄YöW‹Ÿ]\€⁄»HùYN¬à⁄YöW⁄Ÿ\‹ÿ‹ôY[ä
N¬üBÇã à]ô\ûHô]€‹ö»X›[€àŸôô\ú»Hÿ[YH⁄⁄XŸHôYõ‹ôH]\Ÿ\»ÿ]ôY‹ôY[ùX[Àà
ã¬ú›]X»õ€€⁄YöWÿ⁄€‹ŸWŸõ‹óÿX›[€äõ⁄Y
Bû¬à⁄YöWÿ‹ôY◊€ÿY

N¬à⁄YöW›⁄[\‹ù

N¬àYà
\◊›⁄YöW‹‹⁄YÃJH»⁄YöW‹Ÿ]\

N»ô]\õà◊›⁄YöW‹Ÿ]\€⁄Œ»Bà⁄\àÿ]ôYÕN¬à€úö[ùäÿ]ôY⁄^ô[Ÿàÿ]ôYî–UëQà	KåN»ã◊›⁄YöW‹‹⁄Y
N¬à€€ú›⁄\à
ò€€ú›][\÷◊HH»ÿ]ôYê“”‘—H’TàààN¬à◊⁄Ÿ^\◊€\›HùYN¬à[ùàHù[ó€\›
P◊’“QíHà“KQíHã][\Àã
N¬à◊⁄Ÿ^\◊€\›Hò[ŸN¬àYà
àOH
Hô]\õàùYN¬àYà
à
Hô]\õàò[ŸN¬à⁄YöW‹Ÿ]\

N¬àô]\õà◊›⁄YöW‹Ÿ]\€⁄Œ¬üBÇú›]X»[ùô\óÿ€\
€€ú›⁄\à
òK€€ú›⁄\à
òäH àåKåãåLà›[N»åYàH\»ô]Ÿ\à
ã¬û¬àõ‹à
[ùHH»HŒ»J  H¬à€ô»H›ù€
K
⁄\à
ääIòKL
KHH›ù€
ã
⁄\à
ääIòãL
N¬àYà
OHJHô]\õààH»HàLN¬àYà

òHOH	Àâ HJ Œ¬àYà

òàOH	Àâ Hä Œ¬àBàô]\õà¬üBú›]X»õ⁄Y‹õŸ‹ô\‹ €ô»€ôK€ô»›[
Bû¬à›]X»[ù\›HLN¬à[ù›H›[à»
[ù
J€ôH
àL»›[
Hà
[ù
J
€ôH»å
H	HL
N¬àYà
€ôHNLäH\›HLN¬àYà
›»àOH\›»äH»\›H›»ò]◊€ÿY[ô ›
N»BüBú›]X»õ⁄Y\]W€€õ[ôJ€€ú›⁄\à
õõ› Bû¬àYà
\◊›\›\õÃJH¬à€€ú›⁄\à
ò€€ú›ñÕHH»ìì»TUH“UHT»—USàãïT»ëTî“S”ãàUHëU»ãïSPSëT’êíSàSàH—ãê–Të	‘»TUHì”TãààN¬à\]W‹ÿ‹ôY[äãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBàYà
]⁄YöWÿ⁄€‹ŸWŸõ‹óÿX›[€ä
JHô]\õé¬à€€õôX›[ô◊‹ÿ‹ôY[ä◊›⁄YöW‹‹⁄Y\]W‹ÿ‹ôY[äN¬à€€ú›⁄\à
ù⁄HHïS¬à⁄\à\Ÿ÷ÕKô\ñÃçHHàé¬àYà
å◊›⁄YöWÿ€€õôX›
◊›⁄YöW‹‹⁄Y◊›⁄YöW‹\‹ÀML	ù⁄JHOHT‘”“ H¬à⁄YöW€Ÿôä
N¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ê”’Sì’””ìëP’àã⁄Kêéê“”‘—H“KQíHàN¬à\]W‹ÿ‹ôY[äãÀêéï“KQíHŒêêP“»äN¬à⁄[H
JH¬àZ[ù›HŸ^\◊‹€

N¬àYà
	à
Hô]\õé¬àYà
	àäH»⁄YöW‹Ÿ]\

N»ô]\õé»Bàï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàBà àH»€€õôX›[€àôYY»öYŸŸ\àõÿ⁄‹»Ÿà[ù\õò[Y[[‹ûH[à\ôHYù⁄]⁄KQöH€à
åçãLLKLçàùBà
à\]H⁄]HYõ›[ú›Ÿ\àãXôY»LH›]ŸàY[[‹ûK\ôŸ\›úôYHõÿ⁄»H–äNà[ôH[][]‹â‹¬à
àY[[‹ûK\»õ‹à€ôHŸ]\»⁄KQöHò[úŸô\àH€õHõ›ÀYù\à€€õôX›[ô»
ŸYHô\ó‹ù[äKÇà
àåçãLLãLà€õH⁄[àH\ôŸ\›úôYHõÿ⁄»\»€X[
[ô[ô»[ÿ^\»YX[ùHô\›\ùYù\ùÿ\ôŒàHY[[‹ûHŸ\¬à
àõ›€€YHòX⁄»[à€ôHYXŸJN»⁄][õ›Y⁄õ€€HH⁄X⁄»ù[ú»⁄]›]][ô[ô»
»öY\»YÿZ[àYà]òZ[Àà
ã¬à⁄^ôW›öYÃHX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T“SïTìêSPS–◊––TŒíU
N¬àT‘”—“JQÀï\]H⁄X⁄Œà[ù\õò[êSHúôYH	]K\ôŸ\›õÿ⁄»	]Hã
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
K
[ú⁄Y€ôY
XöYÃ
N¬à à
åçãLLãLLNàYù\àHYY]À”€àÿ[YHH\ôŸ\›õÿ⁄»ÿ\»Kç»–à[ôH\Yúõ€ù[ô[ô»[ôY[àHÿYô]Bà
àô\›\ù
H[ÿ^\»ûH⁄]›]]ö\ú›»[ô€õHYàH⁄X⁄»òZ[»
ã¬à€€ú›⁄\à
ò€€ú›÷ÃWHH»ê“P““Së»ì‘àTUTÀããààN¬à\]W‹ÿ‹ôY[äÀKàäN¬à⁄\à\õÃåK
ùHX\ÿÿ\◊€X[ÿ åPS–◊––T‘‘TêSJN¬à€úö[ùä\õ⁄^ô[Ÿà\õâ\À€X[öYô\›öú€€àã◊›\›\õ
N¬à\‹Ÿ\úó›HH»ô]ŸŸ]›^
\õå
HàT‘—Tîó”ì◊”QSN¬àYà
HOHT‘”“»	âà	âà\◊Ÿ[]W€[ù
H»T‘”—’ QÀï\]H⁄X⁄»òZ[Y⁄]›]H[ùY[[‹ûHH[ô[ô»[ôûZ[ô»YÿZ[àäN»[]W€[ô

N»HHô]ŸŸ]›^
\õå
N»BàYà
HOHT‘”“ H¬à€€ú›⁄\à
úH›ú›äóùô\ú⁄[€óàäN¬àH»›ò⁄ä
»K	»â HàïS¬àYà

H»
 Œ»⁄^ôW›H›ò‹‹äóàäN»Yà
⁄^ô[Ÿàô\äH»Y[X‹Jô\ã
N»ô\ñ€HH»HBàBàúôYJ
N¬àT‘”—“JQÀï\]H⁄X⁄Œà	\»Oà	\»
⁄]H\»	\ Hã\õ\‹Ÿ\úó›◊€ò[YJJKô\ñÃH»ô\ààè»äN¬àYà
HOHT‘”“»]ô\ñÃJH¬à⁄YöW€Ÿôä
N¬à⁄\à⁄Y÷ÃÃóN¬à€úö[ùä⁄YÀ⁄^ô[Ÿà⁄YÀä“Q”êS	YìJKàS’ëHã⁄YöW‹ú‹⁄J
JN¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ïHTUH“UHQãìì’Sî’—TãàãîPT—HñHQ–RSàUTãààN¬à€€ú›⁄\à
ò€€ú›“÷Ã◊HH»ïH“KQíH“Q”êST»—PR»ã⁄YÀê”‘—Tà»Hì’UTãààN¬à€€ú›õ€€ŸXZ»H⁄YöW‹ú‹⁄J
HOH	âà⁄YöW‹ú‹⁄J
HMÃé¬à\]W‹ÿ‹ôY[äŸXZ»»“»àãÀêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBàYà
ô\óÿ€\
ô\ãõ› HH
H¬à⁄YöW€Ÿôä
N¬à€úö[ùä\ŸÀ⁄^ô[Ÿà\ŸÀïSPSëT’	\»ãõ› N¬à€€ú›⁄\à
ò€€ú›VÃóHH»\ŸÀíT»T»UKààN¬à\]W‹ÿ‹ôY[äKãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà€úö[ùä\ŸÀ⁄^ô[Ÿà\ŸÀïSPSëT’	\»T»’Uàãô\äN¬à€€ú›⁄\à
ò€€ú›VÃ◊HH»\ŸÀë’”ì–QSëSî’S»ãäS’Tà–UëT»’VKäHàN¬à\]W‹ÿ‹ôY[äKÀêéñQT»ŒêêP“»äN¬à⁄[H
JH¬àZ[ù›HŸ^\◊‹€

N¬àYà
	à
H»⁄YöW€Ÿôä
N»ô]\õé»BàYà
	àäHúôXZŒ¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàYà
]\]Wÿò]\ûW€⁄ 
JH»⁄YöW€Ÿôä
N»ô]\õé»H àôYõ‹ôH›€õÿY[ôÀ€»
ã¬àZŸ\äã‹Ÿÿ\ô›\]HãÕÕ N¬à€úö[ùä\õ⁄^ô[Ÿà\õâ\ÀŸö\õ]ÿ\ôK›[X[ô\›òö[àã◊›\›\õ
N¬à€úö[ùä◊€ÿY[ô◊€ò[YK⁄^ô[Ÿà◊€ÿY[ô◊€ò[YKë’”ì–QSë»äN¬àò]◊€ÿY[ô 
N¬àHHô]Ÿ›€õÿY
\õTUW—íSK‹õŸ‹ô\‹ N¬àYà
HOHT‘”“»	âà\◊Ÿ[]W€[ù
H»T‘”—’ QÀï\]H›€õÿYòZ[Y⁄]›]H[ùY[[‹ûHH[ô[ô»[ôûZ[ô»YÿZ[àäN»[]W€[ô

N»HHô]Ÿ›€õÿY
\õTUW—íSK‹õŸ‹ô\‹ N»Bà⁄YöW€Ÿôä
N¬à⁄\à€›ÕHHàé¬àYà
HOHT‘”“»]\]WŸö[W›ô\ú⁄[€ä€›⁄^ô[Ÿà€›
H›ò€\
€›ô\äJH¬àT‘”—’ QÀï\]H›€õÿYà	\Àö[Hô\ú⁄[€à	\»ã\‹Ÿ\úó›◊€ò[YJJK€›ÃH»€›àè»äN¬à€€ú›õ€€ŸXZ»H⁄YöW‹ú‹⁄J
HOH	âà⁄YöW‹ú‹⁄J
HMÃé¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ïH’”ì–QêRSQàãïSPSëT’–T»ì’“Së—QàãŸXZ»»ìS’ëH”‘—Tà»Hì’UTãàààîPT—HñHQ–RSãààN¬à\]W‹ÿ‹ôY[äãÀêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà\]W⁄[ú›[
õ›À€›
N» àô\›\ù»⁄[à]€‹öŸY
ã¬üBÇã à—USë‘»àTUNà“P“»”ìSëK“KQíH
ô]€‹ö Kîì”H—–Tëà
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y\]W€Y[ùJõ⁄Y
Bû¬à⁄\àõ›÷ÕN¬à€úö[ùäõ›À⁄^ô[Ÿàõ›ÀâKåÃ\»ã\‹ÿ\ŸŸ]Ÿ\ÿ‹ö\[€ä
KOùô\ú⁄[€äN¬à⁄YöWÿ‹ôY◊€ÿY

N¬à⁄YöW›⁄[\‹ù

N¬à à⁄KQöHôYY»H[ù\õò[PHô\Ÿ\ùôH›\ù⁄\ŸH\ŸYûHë”à
ã¬àô]›ZWÿôY⁄[ä
N¬à[ùŸ[H¬à⁄[H
JH¬àYà
\◊›õŸŸ\ôX›
Hô]›ZWÿôY⁄[ä
N¬à⁄\àö[VÕK]ÃçK]VÕK]ñÃçK]÷ÃçKñÃåN¬àõ€€]ôHH\]WŸö[W›ô\ú⁄[€äö[K⁄^ô[Ÿàö[JN¬à€úö[ùäã⁄^ô[Ÿàãâ\»ãõ› N¬à\›⁄][J]⁄^ô[Ÿà]P◊’TUHà”ìSëHãàäN¬à» à›\úô[ùô]€‹ö»ô[XZ[ú»]òZ[XõH[àH⁄KQöHÿ‹ôY[ãà
ã¬à⁄\àÃVÃçN¬à\›⁄][JÃK⁄^ô[ŸàÃKP◊’“QíHà“KQíHã◊›⁄YöW‹‹⁄YÃH»èàààìì’—UàäN¬à àŸY\H⁄KQöHõ›»€à€ôH[ôH€»]\Ÿ\»Hÿ[YHÿ\ôô[ô\ô\ãà
ã¬à€úö[ùä]K⁄^ô[Ÿà]Kâ\»ãÃJN¬àBà€úö[ùäã⁄^ô[ŸàãâKé\»ã]ôH»ö[Hàìì”ëHäN¬à\›⁄][J]ã⁄^ô[Ÿà]ãP◊—V‘ïà—–TëãäN¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMà\›⁄][J]À⁄^ô[Ÿà]ÀP◊–Pì’Uàì–Tëãì—KçMäN» à
⁄X⁄õÿ\ô\»[XSô\›\»õ‹àHåçãLLãLJH
ã¬àŸ[ŸBà\›⁄][J]À⁄^ô[Ÿà]ÀP◊–Pì’UàSS”QãåãåMàäN¬àŸ[ôYÇà€€ú›⁄\à
ò€€ú›][\÷ÕHH»]]K]ã]»N¬à⁄\à]VÕN¬à€úö[ùä]K⁄^ô[Ÿà]KP◊’TUHàTUH	KåLú»ãõ› N¬à[ùàHù[ó€\›
]K][\ÀŸ[
N¬àYà
à
HúôXZŒ¬àŸ[Hé¬àYà
àOH H€€ù[ùYN» à
ì–Tëà[ôõ‹õX][€à€õJH
ã¬àYà
àOH
H\]W€€õ[ôJõ› N¬à[ŸHYà
àOHJH⁄YöW‹Ÿ]\

N¬à[ŸH¬à⁄\àÕKVÕN¬à€úö[ùä⁄^ô[ŸàíSî’SQàSPSëT’	\»ãõ› N¬àYà
Z]ôJH¬àZŸ\äã‹Ÿÿ\ô›\]HãÕÕ N¬à€€ú›⁄\à
ò€€ú›ÕHH»ï»TUKUHëU»ãïSPSëT’êíSàSàH—ãê–Të	‘»TUHì”TãààN¬à\]W‹ÿ‹ôY[äêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬à€€ù[ùYN¬àBà€úö[ùäK⁄^ô[ŸàKì”àH—–Tëà	\»ãö[JN¬à€€ú›⁄\à
ò€€ú›ÕHH»KíSî’SU»SPSëT’ãîëT’Tï»QïTï–TëÀààN¬à\]W‹ÿ‹ôY[äêéíSî’SŒêêP“»äN¬àõ€€€»Hò[ŸN¬à⁄[H
JH¬àZ[ù›HŸ^\◊‹€

N¬àYà
	à
HúôXZŒ¬àYà
	àäH»€»HùYN»úôXZŒ»Bàï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàYà
€ H\]W⁄[ú›[
õ›Àö[JN¬àBàBàô]›ZWŸ[ô

N¬üBÇÇã àKKKHUK’SQHY[ùH
åçãLLKLå Nà—UñHSë—Uîì”HSïTìëUSQHì”ëHKKKH
ã¬ú›]X»õ⁄Y[YW‹ÿ‹ôY[ä€€ú›⁄\à
ò€€ú›
õ[ô\À[ùõ€€ú›⁄\à
ö[ù
Bû¬à€€ú›⁄\à
õ€›]HH◊€\Ÿ◊›]N¬à◊€\Ÿ◊›]HHP◊–”–“»àSQHé¬à\]W‹ÿ‹ôY[ä[ô\Àõ[ù
N¬à◊€\Ÿ◊›]HH€›]N¬üBú›]X»Z[ù›[YW›ÿZ]⁄Ÿ^\ Z[ù›X\⁄ Bû¬àZ[ù›¬à⁄[H
J
HŸ^\◊‹€

JH	àX\⁄ JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õà¬üBã àõ€ôH\›àò[YH
»]»ŸôúŸ]õ›Ààô]\õú»H[ô^‹àLH
 Kà
ã¬ú›]X»[ùõ€ôW‹X⁄ €€ú›⁄\à
ù]K[ùŸ[[YW›] Bû¬à›]X»V‘êSW–î‘◊–Uà⁄\àõ›‹÷’ó–”’SïVÕN¬à›]X»€€ú›⁄\à
ö][\÷’ó–”’SïN¬à›]X»[ùõ€ôW⁄[ô^’ó–”’SïN¬à[ù€›[ùLŸ[X›YL¬àõ‹à
[ùHH»Hó–”’Sï»J  H¬à[ùX]⁄KLN¬àõ‹à
[ùèL⁄è€›[ù⁄ä  H¬à[ùè^õ€ôW⁄[ô^⁄óN¬àYà
ó€ŸôúŸ]ÿ]
ã] OO]ó€ŸôúŸ]ÿ]
K] JH»X]⁄Zé»úôXZŒ»BàBà⁄\àXòúñÕWO^ÃN»[ùOL¬àYà
\›ò€\
ì”ëT÷⁄WKõò[YKïRK’íQUêSHäJH›ò‹JXòúãï’àäN¬à[ŸHYà
\›ò€\
ì”ëT÷⁄WKõò[YKê“SêK“»äJH›ò‹JXòúãê”ã“äN¬à[ŸBàõ‹à
€€ú›⁄\à
úUì”ëT÷⁄WKõò[YN»
ú	âàOŒ»
 ‹
BàYà

úèI–I»	âà
úI÷â HXòúñÿJ ◊OJú¬àYà
X]⁄èL
H¬à⁄^ôW›\ŸY\›õ[äõ›‹÷€X]⁄JN¬à⁄^ôW›Xô[€[è\›õ[ä›ò⁄äõ›‹÷€X]⁄K	◊	 JÃJN¬àYà
Xô[€[ä‹›õ[äXòúäJÃOM»	âà\ŸY
‹›õ[äXòúäJÃè⁄^ô[Ÿàõ›‹÷€X]⁄JH¬àõ›‹÷€X]⁄V›\ŸY
 ◊OIÀ…Œ¬à›ò‹Jõ›‹÷€X]⁄J›\ŸYXòúäN¬àH[ŸHYà
Xô[€[è»	âàõ›‹÷€X]⁄V›\ŸYLWHOI … H¬àõ›‹÷€X]⁄V›\ŸY
 ◊OI …Œ»õ›‹÷€X]⁄V›\ŸYOL¬àBàYäOO\Ÿ[
HŸ[X›Y[X]⁄¬à€€ù[ùYN¬àBà⁄\à÷ÃLóN¬àó€ŸôúŸ]›^
ó€ŸôúŸ]ÿ]
K] KÀ⁄^ô[Ÿà N¬à€úö[ùäõ›‹÷ÿ€›[ùK⁄^ô[Ÿàõ›‹÷ÿ€›[ùKïU…\◊	\»ãÀXòúäN¬à][\÷ÿ€›[ùHHõ›‹÷ÿ€›[ùN»õ€ôW⁄[ô^ÿ€›[ùOZN¬àYäOO\Ÿ[
HŸ[X›YX€›[ù¬à€›[ù
 Œ¬àBà◊⁄Ÿ^\◊€\›HùYN¬à[ù⁄‹Ÿ[àHù[ó€\›
]K][\À€›[ùŸ[X›Y
N¬à◊⁄Ÿ^\◊€\›Hò[ŸN¬àô]\õà⁄‹Ÿ[è»LHà⁄‹Ÿ[èO\Ÿ[X›Y	âàŸ[èL»Ÿ[àõ€ôW⁄[ô^ÿ⁄‹Ÿ[óN¬üBú›]X»[ùóŸ›Y\‹ [YW›] H àHõ€ôH]X]⁄\»Hõÿ\ô€ÿ⁄»õ›»
ö\ú›[YJH
ã¬û¬àZ[ùÃó›ÿÿ[¬à[ù]◊⁄HH¬àõ‹à
[ùHH»Hó–”’Sï»J  HYà
\›ò€\
ì”ëT÷⁄WKõò[YKïU»äJH]◊⁄HHN¬àYà
Xõÿ\ô€ÿÿ[‹ŸX‹ 	õÿÿ[
JHô]\õà]◊⁄N¬à[ùç›H

[ùç›
[ÿÿ[H
[ùç›
]] H»å¬àH
èH»
»»àH H»MH
àMN» à»HôX\ô\›]X\ù\à›\à
ã¬àõ‹à
[ùHH»Hó–”’Sï»J  HYà
ó€ŸôúŸ]ÿ]
K] HOH
Hô]\õàN¬àô]\õà]◊⁄N¬üBú›]X»õ⁄Y[YW‹ù[äõ⁄Y
N¬ú›]X»õ⁄Y[YWŸúõ€W⁄[ù\õô]
õ⁄Y
Bû¬à◊€\Ÿ◊›]HHP◊–”–“»àUK’SQHé¬à[YW‹ù[ä
N¬à◊€\Ÿ◊›]HHP◊’TUHàTUHé¬üBú›]X»õ⁄Y[YW‹ù[äõ⁄Y
Bû¬à⁄YöWÿ‹ôY◊€ÿY

N¬à⁄YöW›⁄[\‹ù

N¬àô]›ZWÿôY⁄[ä
N¬à◊›⁄YöW€X[àHùYN» à€ÿ⁄»ﬁ[ò»]\›X]ôHPHõ€€Hõ‹àH\‹^H
ã¬àYà
]⁄YöWÿ⁄€‹ŸWŸõ‹óÿX›[€ä
JH»ô]›ZWŸ[ô

N»ô]\õé»Bà◊›⁄YöW€X[àHùYN» àŸ]\	‹»ÿÿ[à\õú»\»Ÿôà⁄[à]€‹Ÿ\»
ã¬à€€õôX›[ô◊‹ÿ‹ôY[ä◊›⁄YöW‹‹⁄Y[YW‹ÿ‹ôY[äN¬à€€ú›⁄\à
ù⁄HHïS¬àYà
å◊›⁄YöWÿ€€õôX›
◊›⁄YöW‹‹⁄Y◊›⁄YöW‹\‹ÀML	ù⁄JHOHT‘”“ H¬à⁄YöW€Ÿôä
N¬à€€ú›⁄\à
ò€€ú›ñÃóHH»ê”’Sì’””ìëP’àã⁄HN¬à[YW‹ÿ‹ôY[äããêéï“KQíHŒêêP“»äN¬àYà
[YW›ÿZ]⁄Ÿ^\ äH	àäH⁄YöW‹Ÿ]\

N¬àô]›ZWŸ[ô

N¬àô]\õé¬àBà€€ú›⁄\à
ò€€ú›÷ÃWHH»ë—USë»HSQKããààN¬à[YW‹ÿ‹ôY[äÀKàäN¬à[YW›]»H¬à\‹Ÿ\úó›HHô]ŸŸ]›] 	ù]ÀLå
N¬à⁄YöW€Ÿôä
N¬àﬁ\◊›[YWŸúõ€W‹ù 
N» àHT‘Ãà€ÿ⁄»òX⁄»»ÿÿ[[YH
ö[H]\ H
ã¬àYà
HOHT‘”“ H¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ïHSQH—TïëTî»Qãìì’Sî’—TãàãîPT—HñHQ–RSàUTãààN¬à[YW‹ÿ‹ôY[äãÀêŒêêP“»äN¬à[YW›ÿZ]⁄Ÿ^\ äN¬àô]›ZWŸ[ô

N¬àô]\õé¬àBà[ùç›€›H\‹›[Y\óŸŸ]›[YJ
N¬à[ùàH◊›é¬àYà
à
H» àö\ú›[YNà€€ôö\õHHõ€ôH
›Y\‹ŸYúõ€HH€ÿ⁄ H
ã¬ààHõ€ôW‹X⁄ P◊÷ì”ëHàS’TàSQHì”ëO»ãóŸ›Y\‹ ] K] N¬àYà
à
H»ô]›ZWŸ[ô

N»ô]\õé»BàBà]»
œH
[YW›
J
\‹›[Y\óŸŸ]›[YJ
HH€›
H»L
N» à[YH‹[ù⁄€‹⁄[ô»
ã¬à[ùŸôàHó€ŸôúŸ]ÿ]
ã] N¬àù◊›[YW›¬àù◊Ÿúõ€W‹ŸX‹ 
Z[ùÃó›
J]»
»
[YW›
[Ÿôà
àå
K	ù
N¬àõ€€⁄»Hù◊›‹ö]J	ù
N¬àYà
⁄ H»◊›àHé»ó‹ÿ]ôJ
N»ﬁ\◊›[YWŸúõ€W‹ù 
N»BàT‘”—“JQÀï[YHúõ€HH[ù\õô]à	LILôILô	LôâLôâLôõ€ôH	\»
	\ HãûYX\ãõ[€ùô^Kàö›\ãõZ[ù]KúŸX€€ôì”ëT÷ﬁóKõò[YK⁄»»úŸ]ààëêRSQäN¬à⁄\àVÃÃóKñÃÃóN¬à⁄\àVÃLóN»õ]⁄JK⁄^ô[ŸàKö›\ãõZ[ù]JN¬à€úö[ùäK⁄^ô[ŸàKâLILôILô	\»ãûYX\ãõ[€ùô^KJN¬à€úö[ùäã⁄^ô[Ÿàãñì”ëNà	\»ãì”ëT÷ﬁóKõò[YJN¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»⁄»»ïSQH—Uàààê”’Sì’—UH”–“ÀàãKàN¬à[YW‹ÿ‹ôY[äãÀêéì“»äN¬à[YW›ÿZ]⁄Ÿ^\ äN¬àô]›ZWŸ[ô

N¬üBã à“KQíHêSî—ëTà
›€ô\àåçãLLKLç
NàH—ÿ\ô	‹»ö[\»[àHŸXàúõ›‹Ÿ\à€àHÿ[YH⁄KQöH
XZ[ãŸö[W‹Ÿ\ùô\ãò KÇà
àHÿ‹ôY[à⁄›‹»HTà€ŸHŸàH[ö»
⁄]Hô]»XÿŸ\‹»€ŸJKHYô\‹»[ô€ŸH»\H[ú›XY[ô⁄]à
àHúõ›‹Ÿ\à\»⁄[ôÀà»›‹Àà
ã¬ú›]X»õ⁄Yö]‹€X[
⁄\à
ù[ù
H à⁄‹ù[à⁄]ããàà»ö][àH€X[õ€ù
ã¬û¬à⁄[H
›õ[ä
Hà»	âàõŸ›^‹€X[
ãùYJHà
H¬à⁄^ôW›H›õ[ä
N»€H◊HH	ÀâŒ»€HóHH	ÀâŒ»€HWHH¬àBüBú›]X»õ⁄Yô\ó‹ÿ‹ôY[ä€€ú›⁄\à
ö\€€ú›⁄\à
ò€ŸK€€ú›Z[ù›
ú\ã€€ú›⁄\à
õK€€ú›⁄\à
õã€€ú›⁄\à
ö[ù
Bû¬àõŸÿ€X\ä
N¬àŸ][ô‹◊Ÿ‹öY‹›\ù
P◊’“QíHà⁄KQöHäN¬àYà
\äH¬à€€ú›[ùàH\ò€ŸYŸ[óŸŸ]⁄^ôJ\äKÿ»HãHLHÕŒ¬àõ‹à
[ùàH»àé»ä  Bàõ‹à
[ù»H»»é»   BàYà
\ò€ŸYŸ[óŸŸ][Ÿ[J\ãÀäJHõŸ‹ôX›

»»
àÿÀL
»à
àÿÀÿÀÿÀäN¬àBà€€ú›[ùHŒ¬à[ùHHŒ¬àõŸ›^‹€X[
Kî––Sà“Uããò[ŸJN»H
œH¬àõŸ›^‹€X[
KñS’Tà”ëKããò[ŸJN»H
œH¬àõŸ›^‹€X[
Kì‘à‘SàSàHããò[ŸJN»H
œH¬àõŸ›^‹€X[
Kêîì’‘—Téàããò[ŸJN»H
œHLé¬àõŸ›^‹€X[
K\ãò[ŸJN»H
œHLé¬àõŸ›^‹€X[
Kê”—HãKò[ŸJN»H
œH¬àõŸ›^‹€X[
K€ŸKãò[ŸJN¬àõŸ‹ôX›
ãLãìHLãçJN¬àõŸ›^‹€X[ÿŸ[ù\äLLKäN¬àõŸ›^‹€X[ÿŸ[ù\äLåãäN¬àYä\◊Ÿ‹öY€YY][JHõŸ›^ÿŸ[ù\äLÕ[ùJN¬àõŸÿ€ÿ⁄ 
N¬àõŸÿò]\ûJ
N¬àŸ][ô‹◊Ÿ‹öY‹ô\Ÿ[ù⁄[ù
[ù
N¬üBú›]X»õ⁄Yô\ó‹ù[äõ⁄Y
N¬ú›]X»õ⁄Y⁄YöW›ò[úŸô\ó€[ŸJõ⁄Y
Bû¬àYà
\◊‹Ÿ€⁄ H¬à€€ú›⁄\à
ò€€ú›ñÃóHH»ìì»—–Të»“’ÀàãîUSàHêUÃà–TëíTî’ààN¬à\]W‹ÿ‹ôY[äããêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà⁄YöWÿ‹ôY◊€ÿY

N¬à⁄YöW›⁄[\‹ù

N¬à◊€\Ÿ◊›]HHP◊’“QíHà“KQíHêSî—ëTàé¬àô\ó‹ù[ä
N¬à◊€\Ÿ◊›]HHP◊’TUHàTUHé¬üBú›]X»õ⁄Yô\ó‹ù[äõ⁄Y
Bû¬àô]›ZWÿôY⁄[ä
N¬àYà
]⁄YöWÿ⁄€‹ŸWŸõ‹óÿX›[€ä
JH»ô]›ZWŸ[ô

N»ô]\õé»Bà€€õôX›[ô◊‹ÿ‹ôY[ä◊›⁄YöW‹‹⁄Y\]W‹ÿ‹ôY[äN¬à€€ú›⁄\à
ù⁄HHïS¬à⁄\à\ÃåN¬àYà
å◊›⁄YöWÿ€€õôX›
◊›⁄YöW‹‹⁄Y◊›⁄YöW‹\‹ÀML	ù⁄JHOHT‘”“»]⁄YöW⁄\
\⁄^ô[Ÿà\
JH¬à⁄YöW€Ÿôä
N¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ê”’Sì’””ìëP’àã⁄H»⁄Hàìì»QëT‘»ãêéà“”‘—HSì’Tà“KQíHàN¬à\]W‹ÿ‹ôY[äãÀêéï“KQíHŒêêP“»äN¬àZ[ù›¬à⁄[H
J
HŸ^\◊‹€

JH	àäJHï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
	àäH⁄YöW‹Ÿ]\

N¬àô]›ZWŸ[ô

N¬àô]\õé¬àBà à[ôH[][]‹â‹»Y[[‹ûH€õHõ›ŒàHö\ú›⁄KQöH€€õôX›[€àYù\à›\ù]\XZŸ\»[ô‹»⁄KQöHŸY\»õ‹Çà
à€€Ÿ
òY[»[ôŸX›\ö]Hÿ⁄‹ÀHŸ[X\‹ôHõ‹à\»\⁄»Hõ›[ô⁄]X\òX⁄[ô K[ô^H]\›õ›[ôà
à[ú⁄YHH[ù‹XŸH‹à]ÿ[õõ›€€YHòX⁄»[à€ôHYXŸKà
ã¬à[]W€[ô

N¬à⁄\à€ŸVŒK\õÕçN¬à€úö[ùä€ŸK⁄^ô[Ÿà€ŸKâLõHã
[ú⁄Y€ôY€ô J\‹‹ò[ô€J
H	HLS
JN¬à€úö[ùä\õ⁄^ô[Ÿà\õöãÀ…\Àœ⁄œI\»ã\€ŸJN¬à›]X»Z[ù›\ñ‹\ò€ŸYŸ[ó–ïQëëTó”Só—ì‘ó’ëTî“S”ä
WK\‹\ò€ŸYŸ[ó–ïQëëTó”Só—ì‘ó’ëTî“S”ä
WN¬à€€ú›õ€€[⁄»H\ò€ŸYŸ[óŸ[ò€ŸU^
\õ\\ã\ò€ŸYŸ[ó—Xÿ◊”QQUSKK\ò€ŸYŸ[ó”X\⁄◊–UUÀùYJN¬àYà
ö[W‹Ÿ\ùô\ó‹›\ù
€ŸJHOHT‘”“ H¬à⁄YöW€Ÿôä
N¬à€€ú›⁄\à
ò€€ú›VÃóHH»ïHíSH—TïëTàQì’ãî’TïàPT—HñHQ–RSãààN¬à\]W‹ÿ‹ôY[äKãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]›ZWŸ[ô

N¬àô]\õé¬àBàT‘”—“JQÀï⁄KQöHò[úŸô\à€àäN¬à⁄\à\›ŒMóHHàãVÕKñÕMóN¬à[ùç›⁄X⁄◊›H¬àõ€€‹›Hò[ŸN¬àõ‹à
Œ H¬à€€ú›[ùç›õ›»H\‹›[Y\óŸŸ]›[YJ
N¬à◊›ZW‹⁄ŸHHõ›Œ» àõ»Y[ùH€Y\⁄[HHò[úŸô\àÿ‹ôY[à\»‹[à
ã¬àYà
õ›»H⁄X⁄◊›àå
H» à›[€àH⁄KQöO»
ã¬à⁄X⁄◊›Hõ›Œ¬à⁄\à\ñÃåN¬à‹›H]⁄YöW⁄\
\ã⁄^ô[Ÿà\äN¬àBàú◊‹›]\◊››¬àö[W‹Ÿ\ùô\ó‹›]\ 	ú›
N¬à€úö[ùäã⁄^ô[Ÿàãâ\»ã›õò[YJN¬àö]‹€X[
ãM
N¬àYà
‹›
H»€úö[ùäK⁄^ô[ŸàKï“KQíH””ìëP’S”à‘’àäN»€úö[ùäã⁄^ô[ŸàãêÀSà‘SàT»Q–RSãàäN»Bà[ŸHYà
›òòYÿ€Ÿ\»èHå
H»€úö[ùäK⁄^ô[ŸàKì–“—Qà”»PSñH‘ì”ë»äN»€úö[ùäã⁄^ô[Ÿàãê”—TÀàÀSàñHQ–RSãàäN»Bà[ŸHYà
›òù\ﬁH	âà›ù›[à
Bà€úö[ùäK⁄^ô[ŸàKâ\»	[	IHã›ù⁄]
€ô J
€ô»€ô \›ô€ôH
àL»›ù›[
JN¬à[ŸHYà
›ù⁄]ÃJH€úö[ùäK⁄^ô[ŸàKâ\Œàã›ù⁄]
N¬à[ŸHYà
›õ\››\ H»€úö[ùäK⁄^ô[ŸàKêîì’‘—Tà””ìëP’QàäN»€úö[ùäã⁄^ô[Ÿàãî’VH”àT»–‘ëQSãàäN»Bà[ŸH»€úö[ùäK⁄^ô[ŸàKîëPQKàT—HHUíP—H”àäN»€úö[ùäã⁄^ô[ŸàãïH–SQH“KQíKàäN»Bà⁄\à⁄Y÷ŒMóN¬à€úö[ùä⁄YÀ⁄^ô[Ÿà⁄YÀâ\ﬂ	\»ãKäN¬àYà
›ò€\
⁄YÀ\›
JH»€úö[ùä\›⁄^ô[Ÿà\›â\»ã⁄Y N»ô\ó‹ÿ‹ôY[ä\€ŸK[⁄»»\ààïSKãêŒî’‘äN»BàYà
Ÿ^\◊‹€

H	à
H¬àYà
\›òù\ﬁJHúôXZŒ¬à€€ú›⁄\à
ò€€ú›VÃóHH»êHíSHT»’SëRSë»ãî—Sïà’‘SñU–VO»àN¬à\]W‹ÿ‹ôY[äKãêéî’‘Œìì»äN¬àZ[ù›¬à⁄[H
J
HŸ^\◊‹€

JH	àäJHï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
	àäHúôXZŒ¬à\›ÃHH» àôYò]»
ã¬àBàï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàö[W‹Ÿ\ùô\ó‹›‹

N¬àY[\Ÿ]
€ŸK⁄^ô[Ÿà€ŸJN¬àT‘”—“JQÀï⁄KQöHò[úŸô\àŸôàäN¬àô]›ZWŸ[ô

N¬üBÇã à–‘ëQSî“’»
›€ô\àåçãLLãLåäNàH€YHY[ùI‹»\›Ÿàÿ‹ôY[ú⁄›»
ô]Ÿ\›ö\ú›⁄]H€X[X›\ôJN»à⁄›‹»€ôBà
à\ôŸK[ààŸ[ô»]»H€ôNà[XSô\›õ⁄[ú»Hÿ]ôY⁄KQöH[ô⁄›‹»HTà€ŸN»ÿÿ[õö[ô»]‹[ú»ù\›]à
àX›\ôH
\»HëÀXYH€àHõHûHö[W‹Ÿ\ùô\ãò»»ô◊€›]ò H[àH€ôI‹»úõ›‹Ÿ\ãôXYH»ÿ]ôH‹à⁄\ôKà
ã¬àŸYö[ôH“—Tàã‹Ÿÿ\ô‹ÿ‹ôY[ú⁄›»ÇàŸYö[ôH“”PVåù\YYà›ùX›»⁄\àñÕÃóN»[YW›»H⁄›[ù¬ú›]X»V‘êSW–î‘◊–Uà⁄›[ù◊‹⁄V‘“”PVN¬ã àHçXö]ìTõﬁX]ô\òYŸY»›»⁄ë–çMçH
€õHàõ›‹»\à›]]õ›»\ôHôXYàHX›\ô\»\ôH^[ H
ã¬ú›]X»õ€€õ\‹ôXY‹ÿÿ[Y
€€ú›⁄\à
ú]Z[ùMó›
õ›][ù›À[ù⁄
Bû¬àíSH
ôàHõ‹[ä]úòàäN¬àZ[ù›ÕMN¬àõ€€⁄»Hà	âàúôXY
KMäHOHM	âàÃHOH	–â»	âàÃWHOH	”IŒ¬à[ù»HH›öYHH»€ô»ŸôàH»õ€€\HùYN¬àYà
⁄ H¬àŸYö[ôHLÃä H

Z[ùÃó›
Z€◊H
Z[ùÃó›
Z€»
»WH
Z[ùÃó›
Z€»
»óHMà
Z[ùÃó›
Z€»
»◊Hç
Bà€€ú›[ùÃó›H
[ùÃó›
SLÃäåäN¬àŸôàH
€ô SLÃäL
N»»H
[ù
SLÃäN
N»\Hà»Hà»àZ¬à⁄»HÃéHOHç	âàLÃäÃ
HOH	âà»èH›»	âà»Hå	âàèH⁄	âàHå¬à›[ôYàLÃÇà›öYHH
»
à»
» H	àåŒ¬àBàZ[ù›
úõ›»H⁄»»X[ÿ 
⁄^ôW›
U»
à HàïS¬àZ[ùÃó›
òXÿ»H⁄»»X[ÿ ⁄^ô[ŸäZ[ùÃó›
H
à
à› HàïS¬à⁄»H⁄»	âàõ›»	âàXÿŒ¬àõ‹à
[ùﬁHH»⁄»	âàﬁH⁄»ﬁJ  H¬àY[\Ÿ]
XÿÀ⁄^ô[ŸäZ[ùÃó›
H
à
à› N¬à€€ú›[ùLHﬁH
à»⁄LHH
ﬁH
»JH
à»⁄¬à€€ú›[ù÷ÃóHH»L
»
LHHL
H»L
»»
à
LHHL
H»N¬àõ‹à
[ù»H»»à	âà⁄Œ»   H¬àYà
»	âà÷ÃWHOH÷ÃJHúôXZŒ¬à€€ú›[ùûHH\»HHH÷⁄◊Hà÷⁄◊N¬à⁄»HúŸYZ ãŸôà
»
€ô YûH
à›öYK—QR◊‘—U
HOH	âàúôXY
õ›ÀK
⁄^ôW›
U»
àÀäHOH
⁄^ôW›
U»
àŒ¬àõ‹à
[ùH»⁄»	âàŒ»
  H¬àZ[ùÃó›
òHHXÿ»
»
à

à›»» N¬àVÃH
œHõ›÷Ã»
à
»óN»VÃWH
œHõ›÷Ã»
à
»WN»VÃóH
œHõ›÷Ã»
àN»VÃ◊J Œ¬àBàBàõ‹à
[ùH»⁄»	âà›Œ»
  H¬à€€ú›Z[ùÃó›
òHHXÿ»
»
ààHVÃ◊H»VÃ◊HàN¬àZ[ùMó›»H
Z[ùMó›
J

VÃH»äHèà HLH

VÃWH»äHèàäHH

VÃóH»äHèà JN¬à›]€ﬁH
à›»
»HH»OHU“—VH»
Z[ùMó›
J»àå
HàŒ» à
]€€›\àYX[ú»ŸYK]õ›Y⁄
H
ã¬àBàBàúôYJõ› N»úôYJXÿ N¬àYà
äHò€‹ŸJäN¬àô]\õà⁄Œ¬üBú›]X»[ù⁄›◊‹ÿÿ[äõ⁄Y
Bû¬à[ùàH¬àTà
ôH‹[ô\ä“—TäN¬à›ùX›\ô[ù
ôN¬à⁄[H
	âà
HHôXY\ä
JJH¬à€€ú›⁄^ôW›H›õ[äKOô€ò[YJN¬àYà
KOô€ò[YVÃHOH	Àâ»KOô€ò[YVÃHOH	◊…»HèH⁄^ô[Ÿà◊‹⁄VÃKôà›òÿ\ŸX€\
KOô€ò[YH
»Hãòõ\äJH€€ù[ùYN¬à⁄\à]ÃLåN»›ùX››]›¬à€úö[ùä]⁄^ô[Ÿà]“—Tàã…\»ãKOô€ò[YJN¬àYà
›]
]	ú›
HOHT◊“T‘ëQ ›ú›€[ŸJJH€€ù[ùYN¬à[ù»Hé¬àYà
àOH“”PV
H» àù[
ô]öY]»åçãLLãLåäNàŸY\Hô]Ÿ\›Hô\XŸHH€\›
ã¬à»H¬àõ‹à
[ùHHN»Hé»J  HYà
◊‹⁄V⁄WKù◊‹⁄V⁄◊Kù
H»HN¬àYà
›ú›€][YHH◊‹⁄V⁄◊Kù
H€€ù[ùYN¬àH[ŸHä Œ¬à€úö[ùä◊‹⁄V⁄◊Kôã⁄^ô[Ÿà◊‹⁄V⁄◊Kôãâ\»ãKOô€ò[YJN¬à◊‹⁄V⁄◊KùH›ú›€][YN¬àBàYà

H€‹ŸY\ä
N¬àõ‹à
[ùHHN»Hé»J  H àô]Ÿ\›ö\ú›
ö[H]K[àò[YJH
ã¬àõ‹à
[ùàHN»àà	âà
◊‹⁄V⁄óKùà◊‹⁄V⁄àHWKù
◊‹⁄V⁄óKùOH◊‹⁄V⁄àHWKù	âà›ò€\
◊‹⁄V⁄óKôã◊‹⁄V⁄àHWKôäHà
JN»ãKJH¬à⁄›[ùH◊‹⁄V⁄óN»◊‹⁄V⁄óHH◊‹⁄V⁄àHWN»◊‹⁄V⁄àHWHH¬àBàô]\õàé¬üBã àú◊Ÿ[óÃåçãLLãLåóÃMLKòõ\àOàî»Sàà[ôëP»åãŒåHà
H]Húõ€HHò[YK[ŸHHö[H]JH
ã¬ú›]X»õ⁄Y⁄›€ò[Y\ €€ú›⁄›[ù
ôK⁄\à
ôÿ[YK⁄^ôW›€ã⁄\à
ù⁄[ã⁄^ôW›€äBû¬à›]X»€€ú›⁄\à
ò€€ú›S”ñÃLóHH»íêSàãëëPàãìPTàãêTàãìPVHãíïSàãíïSãêUQ»ãî—Tãì–’ãìì’àãëP»àN¬à⁄\àñÕÃóN»€úö[ùäã⁄^ô[Ÿàãâ\»ãKOôäN¬à⁄\à
ô›H›úò⁄äã	Àâ N»Yà
›
H
ô›H¬à[ùK[ÀZKŸXÀ\ŸYH¬à⁄\à
ùLàH›úò⁄äã	◊… K
ùLHHïS¬àYà
LäH»
ùLàH»LHH›úò⁄äã	◊… N»
ùLàH	◊…Œ»BàYà
LH	âà‹ÿÿ[ôäLKó…MILôILô…Lô	Lô	Lô	[àã	ñK	ì[À	ë	ö	õZK	úŸXÀ	ù\ŸY
HOHà	âà[»èHH	âà[»HLäH¬à
ùLHH¬à⁄\àVÃLóN»õ]⁄JK⁄^ô[ŸàKZJN¬à€úö[ùä⁄[ã€ãâ\»	Y	Y	\»ãS”ñ”[»HWKKJN¬àH[ŸH¬à›ùX›HN»€][YW‹ä	ôKOù	òJN» à
H€ÿ⁄»€»ÿÿ[[YH\»Yà]Ÿ\ôHUŒàö[H]\ H
ã¬à⁄\àVÃLóN»õ]⁄JK⁄^ô[ŸàKKùW⁄›\ãKùW€Z[äN¬àYà
KùWﬁYX\à
»NLèHåçJH€úö[ùä⁄[ã€ãâ\»	Y	Y	\»ãS”ñÿKùW€[€óKKùW€Y^KKùWﬁYX\à
»NLJN¬à[ŸH€úö[ùä⁄[ã€ãî–‘ëQSî“’äN¬àBà⁄^ôW›»H¬àõ‹à
€€ú›⁄\à
ò»Hé»
ò»	âà»
»H€é»   Hÿ[YV⁄  ◊HH
ò»OH	◊…»»	»	»à
⁄\ä]›\\ä
[ú⁄Y€ôY⁄\äJò N¬àÿ[YV⁄◊HH¬üBàŸYö[ôH“‘P◊‘”’»LÇù\YYà›ùX›»\›X»‘“”PVN»Z[ù›öYY‘“”PVN»[ùMó›X\‘“”PVN»Z[ùMó›
òùYé»[ù›€ô\ñ‘“‘P◊‘”’◊N»[ùô^»H⁄›X‹Œ¬ú›]X»⁄›X‹»
ú◊‹⁄» àX\à\›õ›»Oàÿ‹ôY[ú⁄›
◊‹⁄JKLHHõ€ôH
ã¬ú›]X»õ⁄Y⁄›‹X◊Ÿõä[ùY
Bû¬à⁄›X‹»
ò»H◊‹⁄¬àYà
X»YYèH“”PVÀOùöYY⁄YHÀOõX\⁄YH
Hô]\õé¬àÀOùöYY⁄YHHN¬à€€ú›[ù€›HÀOõô^¬àZ[ùMó›
úHÀOòùYà
»
⁄^ôW›
\€›
à◊‘P»
à◊‘PŒ¬à⁄\à]ÃLåN»€úö[ùä]⁄^ô[Ÿà]“—Tàã…\»ã◊‹⁄VÿÀOõX\⁄YWKôäN¬àYà
ÀOõ›€ô\ñ‹€›HèH
H»ÀOõÿÀOõ›€ô\ñ‹€›WKúHïS»ÀOùöYYÿÀOõ›€ô\ñ‹€›WHH»ÀOõ›€ô\ñ‹€›HHLN»BàYà
Xõ\‹ôXY‹ÿÿ[Y
]◊‘PÀ◊‘P JHô]\õé» à
H€›	‹»€X›\ôH\»]€»ö\ú›
H
ã¬àÀOõ›€ô\ñ‹€›HHY»ÀOõô^H
€›
»JH	H“‘P◊‘”’Œ¬àÀOõ⁄YHH
\›X ^»◊‘PÀ◊‘PÀ◊‘PÀ◊‘P»N¬üBú›]X»õ⁄Y⁄›‹⁄\ôW‹ÿ‹ôY[ä€€ú›Z[ù›
ú\ã€€ú›⁄\à
ö\€€ú›⁄\à
õK€€ú›⁄\à
õäBû¬àõŸÿ€X\ä
N¬àõŸ›]JP◊––SQTêHà—Së»”ëHäN¬àYà
\äH¬à€€ú›[ùàH\ò€ŸYŸ[óŸŸ]⁄^ôJ\äKÿ»HãHLHÕŒ¬àõ‹à
[ùàH»àé»ä  Bàõ‹à
[ù»H»»é»   BàYà
\ò€ŸYŸ[óŸŸ][Ÿ[J\ãÀäJHõŸ‹ôX›

»»
àÿÀL
»à
àÿÀÿÀÿÀäN¬àBà€€ú›[ùHŒ¬à[ùHHŒ¬à›]X»€€ú›⁄\à
ò€€ú›ÕóHH»î––Sà“UãñS’Tà”ëHãï»—UT»ãîP’TëKàãî–SQH“KQíHãìëQQQààN¬àõ‹à
[ùHH»Hé»J  H»õŸ›^‹€X[
K⁄WKH»ààKò[ŸJN»H
œHHOH»»Làà»Bà⁄\àVÃçN»€úö[ùäK⁄^ô[ŸàKâ\»ã\
N¬àõŸ›^‹€X[
H
»KKò[ŸJN¬àõŸ‹ôX›
ãLãìHLãçJN¬àõŸ›^‹€X[ÿŸ[ù\äLLKäN¬àõŸ›^‹€X[ÿŸ[ù\äLåãäN¬àõŸ›^ÿŸ[ù\äLÕêŒë”ëHãJN¬àõŸÿ€ÿ⁄ 
N¬àõŸÿò]\ûJ
N¬àõŸ‹ô\Ÿ[ù

N¬üBú›]X»õ⁄Y⁄›‹⁄\ôJ€€ú›⁄›[ù
ôJBû¬à⁄\à]ÃLåN»€úö[ùä]⁄^ô[Ÿà]“—Tàã…\»ãKOôäN¬à⁄\àò[YVŒN»€úö[ùäò[YK⁄^ô[Ÿàò[YKâ\»ãKOôäN¬à⁄\à
ô›H›úò⁄äò[YK	Àâ N»Yà
›
H€úö[ùä›⁄^ô[Ÿàò[YHH
⁄^ôW›
J›Hò[YJKãúô»äN¬àõ‹à
⁄\à
ò»Hò[YN»
òŒ»   HYà

ò»OH	»â»
ò»OH	◊	»
[ú⁄Y€ôY⁄\äJò»ÃäH
ò»H	◊…Œ¬à⁄YöWÿ‹ôY◊€ÿY

N¬à⁄YöW›⁄[\‹ù

N¬à◊€\Ÿ◊›]HHP◊––SQTêHà—Së»”ëHé¬àô]›ZWÿôY⁄[ä
N¬àYà
]⁄YöWÿ⁄€‹ŸWŸõ‹óÿX›[€ä
JH»ô]›ZWŸ[ô

N»◊€\Ÿ◊›]HHP◊’TUHàTUHé»ô]\õé»Bà€€õôX›[ô◊‹ÿ‹ôY[ä◊›⁄YöW‹‹⁄Y\]W‹ÿ‹ôY[äN¬à€€ú›⁄\à
ù⁄HHïS¬à⁄\à\ÃåN¬àYà
å◊›⁄YöWÿ€€õôX›
◊›⁄YöW‹‹⁄Y◊›⁄YöW‹\‹ÀML	ù⁄JHOHT‘”“»]⁄YöW⁄\
\⁄^ô[Ÿà\
JH¬à⁄YöW€Ÿôä
N¬à€€ú›⁄\à
ò€€ú›ñÃ◊HH»ê”’Sì’””ìëP’àã⁄H»⁄Hàìì»QëT‘»ãêéà“”‘—HSì’Tà“KQíHàN¬à\]W‹ÿ‹ôY[äãÀêéï“KQíHŒêêP“»äN¬àZ[ù›¬à⁄[H
J
HŸ^\◊‹€

JH	àäJHï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
	àäH⁄YöW‹Ÿ]\

N¬àô]›ZWŸ[ô

N¬à◊€\Ÿ◊›]HHP◊’TUHàTUHé¬àô]\õé¬àBà[]W€[ô

N» à
Yù\à€€õôX›[ôŒàŸYHô\ó‹ù[äH
ã¬à›]X»€€ú›⁄\àS◊HHòXòŸYô⁄ö€[ú\ú›]ùﬁ^ååÕMçŒHé¬à⁄\à⁄÷ÃLWK\õÕçN¬àõ‹à
[ùHH»HL»J  H⁄÷⁄WHHSŸ\‹‹ò[ô€J
H	H
⁄^ô[ŸàSHJWN¬à⁄÷ÃLHH¬à€úö[ùä\õ⁄^ô[Ÿà\õöãÀ…\À…\Àúô»ã\⁄ N¬à›]X»Z[ù›\ñ‹\ò€ŸYŸ[ó–ïQëëTó”Só—ì‘ó’ëTî“S”ä
WK\‹\ò€ŸYŸ[ó–ïQëëTó”Só—ì‘ó’ëTî“S”ä
WN¬à€€ú›õ€€[⁄»H\ò€ŸYŸ[óŸ[ò€ŸU^
\õ\\ã\ò€ŸYŸ[ó—Xÿ◊”QQUSKK\ò€ŸYŸ[ó”X\⁄◊–UUÀùYJN¬àYà
ö[W‹Ÿ\ùô\ó‹⁄\ôW‹›\ù
]⁄Àò[YJHOHT‘”“ H¬à⁄YöW€Ÿôä
N¬à€€ú›⁄\à
ò€€ú›VÃóHH»î“TíSë»Qì’’TïàãîPT—HñHQ–RSãààN¬à\]W‹ÿ‹ôY[äKãêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]›ZWŸ[ô

N¬à◊€\Ÿ◊›]HHP◊’TUHàTUHé¬àô]\õé¬àBàT‘”—“JQÀîÿ‹ôY[ú⁄›⁄\ö[ôŒà	\»ãKOôäN¬à⁄\à\›ŒMóHHàãVÕKñÕN¬à[ùç›⁄X⁄◊›H¬àõ€€‹›Hò[ŸN¬àõ‹à
Œ H¬à€€ú›[ùç›õ›»H\‹›[Y\óŸŸ]›[YJ
N¬à◊›ZW‹⁄ŸHHõ›Œ» àõ»Y[ùH€Y\⁄[HHTà€ŸH\»⁄›€à
ã¬àYà
õ›»H⁄X⁄◊›àå
H»⁄X⁄◊›Hõ›Œ»⁄\à\ñÃåN»‹›H]⁄YöW⁄\
\ã⁄^ô[Ÿà\äN»Bàú◊‹›]\◊››¬àö[W‹Ÿ\ùô\ó‹›]\ 	ú›
N¬àYà
‹›
H»€úö[ùäK⁄^ô[ŸàKï“KQíH””ìëP’S”à‘’àäN»€úö[ùäã⁄^ô[ŸàãêÀSàñHQ–RSãàäN»Bà[ŸHYà
›òù\ﬁJH»€úö[ùäK⁄^ô[ŸàKî—SëSëÀããàäN»ñÃHH»Bà[ŸHYà
\›ò€\
›ù⁄]î—SïäJH»€úö[ùäK⁄^ô[ŸàKî—SïH”àH”ëK”äN»€úö[ùäã⁄^ô[ŸàãïHP’TëH»–UëHUàäN»Bà[ŸHYà
\›ò€\
›ù⁄]ëêRSQäJH»€úö[ùäK⁄^ô[ŸàKî—SëSë»êRSQàäN»€úö[ùäã⁄^ô[Ÿàãî––SàH”—HQ–RSãàäN»Bà[ŸH»€úö[ùäK⁄^ô[ŸàKï–RUSë»ì‘àäN»€úö[ùäã⁄^ô[ŸàãñS’Tà”ëKããàäN»Bà⁄\à⁄Y÷ŒMóN¬à€úö[ùä⁄YÀ⁄^ô[Ÿà⁄YÀâ\ﬂ	\»ãKäN¬àYà
›ò€\
⁄YÀ\›
JH»€úö[ùä\›⁄^ô[Ÿà\›â\»ã⁄Y N»⁄›‹⁄\ôW‹ÿ‹ôY[ä[⁄»»\ààïS\KäN»BàYà
Ÿ^\◊‹€

H	à
HúôXZŒ¬àYà
◊‹›Ÿ\ó‹ô\JHúôXZŒ¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàö[W‹Ÿ\ùô\ó‹›‹

N¬àT‘”—“JQÀîÿ‹ôY[ú⁄›⁄\ö[ô»ŸôàäN¬àô]›ZWŸ[ô

N¬à◊€\Ÿ◊›]HHP◊’TUHàTUHé¬üBã à€ôHÿ‹ôY[ú⁄›\ôŸH
XX⁄ÿ[YH^[€ôHY[ùH^[€»]⁄]»€àHY[ùI‹»—‹öY
Kà^ÃãõãLWHHBà
àÿ‹ôY[ú⁄›»H›\»õ›Y⁄
\»ÿ[YI‹ Kàô]\õú»H‹⁄][€à⁄›€à\›‹àLHH‹⁄][€à»Ÿ[ô]à
ã¬ú›]X»[ù⁄››öY] €€ú›[ùMó›
ö^[ùã[ùJBû¬àZ[ùMó›
úHX\ÿÿ\◊€X[ÿ Lé
àLé
àãPS–◊––T‘‘TêSJN¬àYà
\
Hô]\õàN¬à[ù⁄›€àHLKŸ[ôHLN¬àõ€€X»Hò[ŸN¬à⁄\àÿ[YVÕK⁄[ñÕK[ùÕN¬à⁄[H
JH¬àYà
⁄›€àOHJH¬à⁄›€àHN¬àõŸÿ€X\ä
N¬àõŸ›^‹€X[ÿŸ[ù\äåì–QSëÀããàãJN¬àõŸ‹ô\Ÿ[ù

N¬à⁄\à]ÃLåN»€úö[ùä]⁄^ô[Ÿà]“—Tàã…\»ã◊‹⁄V⁄^⁄WWKôäN¬àX»Hõ\‹ôXY‹ÿÿ[Y
]LéLé
N¬à⁄›€ò[Y\ 	ú◊‹⁄V⁄^⁄WWKÿ[YK⁄^ô[Ÿàÿ[YK⁄[ã⁄^ô[Ÿà⁄[äN¬àõŸÿ€X\ä
N¬àYà
X H›úX◊ÿY
LéLéLãŒŒ
N¬à[ŸH»õŸ›^‹€X[ÿŸ[ù\äMãïT»P’TëH–Sìì’ãäN»õŸ›^‹€X[ÿŸ[ù\äçêëHëPQàãäN»Bà€úö[ùä[ù⁄^ô[Ÿà[ùâY…Y	\»ãH
»Kã⁄[äN¬àö]‹€X[
[ùMäN¬àõŸ›^‹€X[ÿŸ[ù\äLÕã[ùJN¬àõŸ›^‹€X[ÿŸ[ù\äMãààH»êNìëVéìS‘ëHŒêêP“»ààêéìS‘ëHŒêêP“»ãäN¬àõŸ‹ô\Ÿ[ù

N¬àBà€€ú›Z[ù›àHŸ^\◊‹€

N¬àYà
à	à
HúôXZŒ¬àYà

à	àJH	âàààJHHH
H
»JH	Hé¬àYà

à	àäH	âàX H»Ÿ[ôHN»úôXZŒ»BàYà
◊‹›Ÿ\ó‹ô\JHúôXZŒ¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàõŸÿ€X\ä
N» à
HX›\ôI‹»ùYôô\à€Ÿ\»õ› H
ã¬àúôYJ
N¬àô]\õàŸ[ôèH»LHHŸ[ôàN¬üBã à€ôH\›Ÿàõ›‹Œà^⁄◊HèHHÿ‹ôY[ú⁄›‹àLHH»õ‹àÿ[YH‹õ›\»
]»ô]Ÿ\›ÿ‹ôY[ú⁄›	‹»X›\ôJN»ô]\õú¬à
àH⁄‹Ÿ[àõ›»‹àLH
ã¬ú›]X»V‘êSW–î‘◊–Uà⁄\à◊‹⁄÷‘“”PVVÕN» àXX⁄ÿ‹ôY[ú⁄›	‹»ÿ[YK[ô]»]H[ôH
ã¬ú›]X»V‘êSW–î‘◊–Uà⁄\à◊‹⁄÷‘“”PVVÕN¬ú›]X»[ù⁄›◊€\›
€€ú›⁄\à
ù]K€€ú›[ùMó›
ö^€€ú›[ùMó›
úXÀ€€ú›[ù
ò€ù[ùK[ù
úŸ[õ€€]\ Bû¬à⁄›X‹»
úX‹»HX\ÿÿ\◊ÿÿ[ÿ K⁄^ô[Ÿà
úX‹ÀPS–◊––T‘‘TêSJN¬à⁄\à

úõ›‹ VŒMóHHX\ÿÿ\◊€X[ÿ 
⁄^ôW›
NMà
àKPS–◊––T‘‘TêSJN¬à€€ú›⁄\à
äö][\»HX\ÿÿ\◊€X[ÿ ⁄^ô[Ÿä⁄\à
äH
àKPS–◊––T‘‘TêSJN¬àYà
X‹ HX‹ÀOòùYàHX\ÿÿ\◊€X[ÿ 
⁄^ôW›
T“‘P◊‘”’»
à◊‘P»
à◊‘P»
àãPS–◊––T‘‘TêSJN¬àYà
\X‹»\X‹ÀOòùYà\õ›‹»Z][\ H¬àYà
X‹ HúôYJX‹ÀOòùYäN¬àúôYJX‹ N»úôYJõ›‹ N»úôYJ][\ N¬àô]\õàLN¬àBàõ‹à
[ù»H»»“‘P◊‘”’Œ»   HX‹ÀOõ›€ô\ñ⁄◊HHLN¬àõ‹à
[ùàH»àN»ä  H¬à€€ú›[ùHHX÷‹óN¬àX‹ÀOõX\‹óHH
[ùMó›
YN¬àYà
^‹óHèH	âà]\ H» à
Hÿ[YI‹»›€à\›àH]K[àH[YJH
ã¬à⁄\àÕN»€úö[ùä⁄^ô[Ÿàâ\»ã◊‹⁄÷ŸWJN¬à⁄\à
ùH›ú›äãäN¬àYà

H»
ùH»€úö[ùäõ›‹÷‹óKMãâ\◊â\»ã
»äN»H[ŸH€úö[ùäõ›‹÷‹óKMãâ\◊àã
N¬àH[ŸHYà
^‹óHèH
H€úö[ùäõ›‹÷‹óKMãâKåMú◊â\»ã◊‹⁄÷ŸWK◊‹⁄÷ŸWJN¬à[ŸH» àHÿ[YH⁄]Ÿ]ô\ò[àî»Sà»àãô]Ÿ\›	‹»]H
ã¬à⁄\à€ñŒKò[VÕN»€úö[ùä€ã⁄^ô[Ÿà€ãâYàã€ù‹óJN¬à◊⁄][W›⁄YH
ìHT’‘P◊÷HäH»¬à\›⁄][Jò[K⁄^ô[Ÿàò[K◊‹⁄÷ŸWK€äN¬à◊⁄][W›⁄YHNN¬à€úö[ùäõ›‹÷‹óKMãâ\◊â\»ãò[K◊‹⁄÷ŸWJN¬àBà][\÷‹óHHõ›‹÷‹óN¬àBàYà

úŸ[èHJH
úŸ[HHHN¬à◊‹⁄HX‹Œ¬à◊€\›‹X‹»HX‹ÀOõ»◊€\›‹X◊ŸõàH⁄›‹X◊Ÿõé»◊€\›‹X◊ŸYŸ»Hò[ŸN»◊€\›‹õ›‹»HN¬à[ùàHù[ó€\›‹ôYúô\⁄
]K][\ÀKŸ[
N¬à◊€\›‹X‹»HïS»◊€\›‹X◊ŸõàHïS»◊€\›‹X◊ŸYŸ»HùYN»◊€\›‹õ›‹»H»◊‹⁄HïS¬àõŸÿ€X\ä
N» à
H\›X›\ô\…»ùYôô\ú»€»õ› H
ã¬àúôYJX‹ÀOòùYäN»úôYJX‹ N»úôYJõ›‹ N»úôYJ][\ N¬àô]\õàé¬üBã à
åçãLLãLåã›€ô\äH‹õ›\YûHÿ[YHZŸHHì”H\›ŒàHÿ[YH⁄]€ôHÿ‹ôY[ú⁄›\»Hõ›»Ÿà]»›€ãHÿ[YH⁄]à
àŸ]ô\ò[\»ë–SQHààà
]»ô]Ÿ\›X›\ôH[ô]JH[ô‹[ú»H\›Ÿà]»ÿ‹ôY[ú⁄›Àô]Ÿ\›ö\ú›
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Yÿ‹ôY[ú⁄›◊€Y[ùJõ⁄Y
Bû¬àYà
\◊‹Ÿ€⁄ H¬à€€ú›⁄\à
ò€€ú›ñÃóHH»ìì»—–TëàãîUSàHêUÃà–TëíTî’ààN¬à◊€\Ÿ◊›]HHP◊––SQTêHà–‘ëQSî“’»é»\]W‹ÿ‹ôY[äããêŒêêP“»äN»◊€\Ÿ◊›]HHP◊’TUHàTUHé¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBà›]X»V‘êSW–î‘◊–Uà[ùMó›^‘“”PVKX÷‘“”PVK⁄^‘“”PVK€Ÿñ‘“”PVN¬à›]X»V‘êSW–î‘◊–Uà[ù€ù‘“”PVN¬à[ùŸ[H›Xó‹Ÿ[H¬à⁄\à‹[óŸÿ[YVÕHHàé» àHÿ[YH⁄‹ŸH\›\»‹[à
[€»Yù\àöY]⁄[ô»»Ÿ[ô[ô H
ã¬àõ‹à
Œ H¬à€€ú›[ùàH⁄›◊‹ÿÿ[ä
N¬àYà
[äH¬à€€ú›⁄\à
ò€€ú›ñÕHH»ìì»–‘ëQSî“’»QUãíSàH–SQK”»ãì‘SàURP“»QSïKãïSà–‘ëQSî“’ààN¬à◊€\Ÿ◊›]HHP◊––SQTêHà–‘ëQSî“’»é»\]W‹ÿ‹ôY[äãêŒêêP“»äN»◊€\Ÿ◊›]HHP◊’TUHàTUHé¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àô]\õé¬àBàõ‹à
[ùHH»Hé»J  H⁄›€ò[Y\ 	ú◊‹⁄V⁄WK◊‹⁄÷⁄WK⁄^ô[Ÿà◊‹⁄÷⁄WK◊‹⁄÷⁄WK⁄^ô[Ÿà◊‹⁄÷⁄WJN¬à[ùHH» à‹õ›‹À[àH‹ô\àŸàXX⁄ÿ[YI‹»ô]Ÿ\›ÿ‹ôY[ú⁄›
ã¬àõ‹à
[ùHH»Hé»J  H¬à€Ÿñ⁄WHHLN¬àõ‹à
[ùàH»àN»ä  HYà
\›ò€\
◊‹⁄÷⁄óK◊‹⁄÷⁄WJJH»€Ÿñ⁄WHH€Ÿñ⁄óN»úôXZŒ»BàYà
€Ÿñ⁄WHèH
H»€ùŸ€Ÿñ⁄WWJ Œ»^Ÿ€Ÿñ⁄WWHH
[ùMó›
JLHH€Ÿñ⁄WJN»€€ù[ùYN»Bà€Ÿñ⁄WHH
[ùMó›
[N»^€WHH
[ùMó›
ZN»X÷€WHH
[ùMó›
ZN»€ù€WHHN»J Œ¬àBà[ù»HLN» àHÿ[YH‹õ›\»⁄›»
ã¬àYà
‹[óŸÿ[YVÃJH¬àõ‹à
[ùàH»àN»ä  HYà
^‹óH	âà\›ò€\
◊‹⁄÷›X÷‹óWK‹[óŸÿ[YJJH»Hé¬àYà
»
H‹[óŸÿ[YVÃHH¬àBà[ù‹»HLN» àHÿ‹ôY[ú⁄›»öY]»
H‹⁄][€à[à⁄^◊JH
ã¬à[ù€àH¬àYà
»
H¬à€€ú›[ùàH⁄›◊€\›
P◊––SQTêHà–‘ëQSî“’»ã^XÀ€ùK	úŸ[ò[ŸJN¬àYà
à
Hô]\õé¬àYà
^‹óHèH
H»⁄^ÃHH^‹óN»€àHN»‹»H»Bà[ŸH»»Hé»›Xó‹Ÿ[H»€úö[ùä‹[óŸÿ[YK⁄^ô[Ÿà‹[óŸÿ[YKâ\»ã◊‹⁄÷›X÷‹óWJN»BàBàYà
»èH
H¬àõ‹à
[ùHH»Hé»J  HYà
€Ÿñ⁄WHOH H⁄^‹€ä ◊HH
[ùMó›
ZN¬à›]X»V‘êSW–î‘◊–Uà[ùMó›‹X÷‘“”PVN¬à›]X»V‘êSW–î‘◊–Uà[ùÿ€ù‘“”PVN¬àõ‹à
[ù»H»»€é»   H»‹X÷⁄◊HH⁄^⁄◊N»ÿ€ù⁄◊HHN»Bà⁄\à]VÕN»€úö[ùä]K⁄^ô[Ÿà]KP◊––SQTêHà	KåMú»ã‹[óŸÿ[YJN¬à€€ú›[ùàH⁄›◊€\›
]K⁄^‹XÀÿ€ù€ã	ú›Xó‹Ÿ[ùYJN¬àYà
à
H»‹[óŸÿ[YVÃHH»€€ù[ùYN»H àŒàòX⁄»»Hÿ[Y\»
ã¬à‹»Hé¬àBàõ‹à
Œ H» àöY]Œ»àH—Së»”ëH»SUH
»\ôNàòX⁄»»HX›\ôJH
ã¬à€€ú›[ùàH⁄››öY] ⁄^€ã‹ N¬àYà
àèH
H»Yà
‹[óŸÿ[YVÃJH›Xó‹Ÿ[Hé»úôXZŒ»Bà€€ú›[ù»HLHHé¬à‹»HŒ¬àYà
‹[óŸÿ[YVÃJH›Xó‹Ÿ[HŒ¬à€€ú›⁄\à
ò€€ú›VÃóHH»óX»—Së»”ëHãóYHSUHàN¬à€€ú›[ùHHù[ó€\›
P◊––SQTêHà–‘ëQSî“’ãKã
N¬àYà
H
H€€ù[ùYN¬àYà
HOH
H»⁄›‹⁄\ôJ	ú◊‹⁄V‹⁄^⁄◊WJN»úôXZŒ»Bà⁄\àÿ[YVÕK⁄[ñÕKñÕN¬à⁄›€ò[Y\ 	ú◊‹⁄V‹⁄^⁄◊WKÿ[YK⁄^ô[Ÿàÿ[YK⁄[ã⁄^ô[Ÿà⁄[äN¬à€úö[ùäã⁄^ô[Ÿàãâ\»ã⁄[äN»ö]‹€X[
ãM
N¬à€€ú›⁄\à
ò€€ú›VÃ◊HH»ëSUHT»–‘ëQSî“’»ããíU–Sìì’ëHSë”ëKààN¬à◊€\Ÿ◊›]HHP◊––SQTêHàSUHé»\]W‹ÿ‹ôY[äKÀêéëSUHŒìì»äN»◊€\Ÿ◊›]HHP◊’TUHàTUHé¬àZ[ù›¬à⁄[H
Ÿ^\◊‹€

JHï\⁄—[^JT◊’◊’P“‘ L
JN¬à⁄[H
J
HŸ^\◊‹€

JH	àäJHï\⁄—[^JT◊’◊’P“‘ L
JN¬àYà
J	àäJH€€ù[ùYN» àõŒàòX⁄»»HX›\ôH
ã¬à⁄\à]ÃLåN»€úö[ùä]⁄^ô[Ÿà]“—Tàã…\»ã◊‹⁄V‹⁄^⁄◊WKôäN¬à€€ú›õ€€⁄»H[õ[ö ]
HOH¬àT‘”—“JQÀîÿ‹ôY[ú⁄›	\»[]Yà	\»ã◊‹⁄V‹⁄^⁄◊WKôã⁄»»ûY\»ààëêRSQäN¬àYà
[⁄ H¬à€€ú›⁄\à
ò€€ú›ñÃWHH»ê”’Sì’SUHUààN¬à◊€\Ÿ◊›]HHP◊––SQTêHàSUHé»\]W‹ÿ‹ôY[äãKêŒêêP“»äN»◊€\Ÿ◊›]HHP◊’TUHàTUHé¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàúôXZŒ» à
H\›\»ôXYYÿZ[äH
ã¬àBàBüBÇã àíSHêSî—ëTà
›€ô\àåçãLLKLç
NàH€»ÿ^\»»ôXX⁄H—ÿ\ôúõ€H[õ›\à]öXŸKà
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Yö[W›ò[úŸô\ó€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬àõ‹à
Œ H¬à€€ú›⁄\à
ò€€ú›][\÷ÃóHH»P◊’T–ààT–àíUëHãP◊’“QíHà“KQíHàN¬à[ùàHù[ó€\›
P◊÷ëTààêSî—ëTàã][\ÀãŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
H\ÿóŸö]ôW€[ŸJ
N¬à[ŸH⁄YöW›ò[úŸô\ó€[ŸJ
N¬àBüBÇú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Yõ€ôW€Y[ùJõ⁄Y
H à€õHô[Y[Xô\ú»Hõ€ôN»H€ÿ⁄»\»õ››X⁄Y
ã¬û¬àZ[ùÃó›ÿÿ[¬à[YW›]»Hõÿ\ô€ÿÿ[‹ŸX‹ 	õÿÿ[
H»
[YW›
[ÿÿ[H
[YW›
J◊›àèH»ó€ŸôúŸ]€õ› ◊›äHà
H
àåà[YJïS
N¬à[ùàHõ€ôW‹X⁄ P◊÷ì”ëHàSQHì”ëHã◊›àèH»◊›ààóŸ›Y\‹ ] K] N¬àYà
ààOH◊›äHô]\õé¬àT‘”—“JQÀï[YHõ€ôNà	\»
ÿ\»	\ Hãì”ëT÷ﬁóKõò[YK◊›àèH»ì”ëT÷‹◊›óKõò[YHàõõ›Ÿ]äN¬à◊›àHé¬àó‹ÿ]ôJ
N¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y]][YW€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬à⁄[H
JH¬à⁄\à[ôÃçKô]ÃçKåVÃçKõ€ôVÕKõVÃçN¬à\›⁄][J[ô⁄^ô[Ÿà[ôP◊–”–“»àPSïPSãèàäN¬à\›⁄][Jô]⁄^ô[Ÿàô]P◊’“QíHàUU»ãàäN¬à\›⁄][JåK⁄^ô[ŸàåKP◊÷ì”ëHàì”ëHã◊›à»ìì’—UàààèàäN¬à€úö[ùäõ€ôK⁄^ô[Ÿàõ€ôKâ\»ãåJN¬à\›⁄][JõK⁄^ô[ŸàõKP◊–”–“»àì‘ìPUã◊ÿ€ÿ⁄Ãç»åçààåLíäN¬à€€ú›⁄\à
ò€€ú›][\÷ÕHH»[ôô]õ€ôKõHN¬à[ùàHù[ó€\›
ïSQHã][\ÀŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
HY]Ÿ]][YJ
N¬à[ŸHYà
àOHJH[YWŸúõ€W⁄[ù\õô]

N¬à[ŸHYà
àOHäHõ€ôW€Y[ùJ
N¬à[ŸH»◊ÿ€ÿ⁄ÃçH\◊ÿ€ÿ⁄Ãç»ÿ]ôWŸõY ò€ÿ⁄Ãçã◊ÿ€ÿ⁄Ãç
N»BàBüBÇã à—USë‘»àêT’–Q
åçãLLKLåäNàHPàÿ[Y\»⁄]⁄\ôH^HÿYúõ€N»à[ú»»[ú[úÀà
ã¬ã à›»X[ûHç–à›‹ôHõÿ⁄‹»Hì”HôYY»
]»õ€ãY[\Hõÿ⁄‹ Nàúõ€HH›‹ôKHô[Y[Xô\ôY[\KXõÿ⁄»X\‹Çà
àûHôXY[ô»Hö[H€òŸH
ô[Y[Xô\ôY[àïî»õ€\›‹ôHûYàäKàLHH[ö€õ›€à
õ»ö[JKà
ã¬ú›]X»[ùú◊‹õ€W€ôYY
€€ú›⁄\à
ôö[JBû¬àZ[ùÃó›YHú◊Ÿõùä
€€ú›Z[ù›
äYö[K›õ[äö[JJN¬àZ[ù›VÃLéN¬àYà
ú◊⁄\◊‹›‹ôY
Y
H	âàú◊ŸŸ]€X\
YJJH»[ùàH»õ‹à
[ùàH»àLé»ä  Hà
œHVÿóHOHëé»ô]\õàé»Bà⁄\àŸ^VÃLóN»€úö[ùäŸ^K⁄^ô[ŸàŸ^Kû	Lã
[ú⁄Y€ôY€ô ZY
N¬àZ[ù›[\ÃMóN»⁄^ôW›HMé»ùú◊⁄[ôW›ùúŒ»õ€€]ôHHò[ŸN¬àYà
ùú◊€‹[äúõ€\›‹ôHãïî◊‘ëPQ”ìK	õùú HOHT‘”“ H»]ôHHùú◊ŸŸ]ÿõÿäùúÀŸ^K[\	õ
HOHT‘”“»	âàOHMé»ùú◊ÿ€‹ŸJùú N»BàYà
Z]ôJH» àôXYHö[H€òŸNà⁄X⁄ç–àõÿ⁄‹»\ôH[\H
ã¬à⁄\à]ÃMåN»õ€W‹]
]⁄^ô[Ÿà]ö[JN¬àíSH
ôàHõ‹[ä]úòàäN¬àZ[ù›
òùYàHX\ÿÿ\◊€X[ÿ î◊–ìÀPS–◊––T‘‘TêSJN¬àYà
YàXùYäH»Yà
äHò€‹ŸJäN»úôYJùYäN»ô]\õàLN»BàY[\Ÿ]
[\⁄^ô[Ÿà[\
N¬àõ‹à
[ùàH»àLé»ä  H¬à⁄^ôW›àHúôXY
ùYãKî◊–ìÀäN¬àõ€€HHùYN¬àõ‹à
⁄^ôW›HH»H
»Hé»H
œH
HYà

ä€€ú›Z[ùÃó›
äJùYà
»JHOHëëëëëëëùJH»HHò[ŸN»úôXZŒ»BàYà
JH[\ÿàèà◊HH
Z[ù›
JH
à	à JN¬àBàò€‹ŸJäN»úôYJùYäN¬àYà
ùú◊€‹[äúõ€\›‹ôHãïî◊‘ëPQ‘íUK	õùú HOHT‘”“ H»ùú◊‹Ÿ]ÿõÿäùúÀŸ^K[\MäN»ùú◊ÿ€€[Z]
ùú N»ùú◊ÿ€‹ŸJùú N»BàBà[ùàH¬àõ‹à
[ùàH»àLé»ä  Hà
œHJ[\ÿàèà◊H	à
H
à	à JJN¬àô]\õàé¬üBã à—USë‘ŒàúöY⁄ô\‹À€›[ô–‘ëQSàãUK’SQHãì”H‘ëTãàHô^à⁄[ôŸK€‹[ã»òX⁄Àà
ã¬ú›]X»õ⁄Y€‹õô\ú◊›ŸŸ€Jõ⁄Y
Bû¬à◊‹õ›[ôÿ€‹õô\úœH\◊‹õ›[ôÿ€‹õô\úŒ¬àÿ]ôWŸõY ò€‹õô\ú»ã◊‹õ›[ôÿ€‹õô\ú N¬à◊€YY][WŸòó›ò[YYò[ŸN»◊Ÿ\ôX›‹›ö\›ò[YYò[ŸN»◊€Y[ùW‹⁄^ôWÿ⁄[ôŸY]ùYN»◊‹⁄›◊ÿ[]ùYN¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y\‹^W‹Ÿ][ô‹ õ⁄Y
Bû¬à[ùŸ[H¬àõ‹à
Œ H¬à⁄\àúöY⁄ô\‹÷ÃçK⁄^ôVÃçKò[YVÃLóN¬à€úö[ùäò[YK⁄^ô[Ÿàò[YKâY	IHã◊ÿúöY⁄ô\‹ N¬à\›⁄][JúöY⁄ô\‹À⁄^ô[ŸàúöY⁄ô\‹ÀP◊‘’SààQ“ãò[YJN¬à\›⁄][J⁄^ôK⁄^ô[Ÿà⁄^ôKP◊‘“VëHà“VëHã“VëW”PëS‹⁄^ôW⁄[ô^

WJN¬à⁄\à€‹õô\ú÷ÃçN¬à\›⁄][J€‹õô\úÀ⁄^ô[Ÿà€‹õô\úÀê”‘ìëTî»ã◊‹õ›[ôÿ€‹õô\úœ»ì”àéàì—ëàäN¬à€€ú›⁄\à
ö][\÷ÕWHH»úöY⁄ô\‹À⁄^ôKP◊‘–‘ëQSààP’TëHààN¬à[ù€›[ùLŒ¬àYä◊‹⁄^ôW‹OOLLäH][\÷ÿ€›[ù
 ◊ORP◊‘“Sàì‘ëTààé¬àYä◊‹⁄^ôW‹HOLMJH][\÷ÿ€›[ù
 ◊OX€‹õô\úŒ¬àYà
Ÿ[èH€›[ù
HŸ[H€›[ùHN¬à[ùàHù[ó€\›
P◊‘–‘ëQSààT‘VHã][\À€›[ùŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
HúöY⁄ô\‹◊ŸY]

N¬à[ŸHYäàOHJH⁄^ôW‹X⁄ 
N¬à[ŸHYà
àOHäHÿ‹ôY[ó€Y[ùJò[ŸJN¬à[ŸHYäàOH»	âà◊‹⁄^ôW‹OOLLäHõ‹ô\ó€Y[ùJ
N¬à[ŸH€‹õô\ú◊›ŸŸ€J
N¬àBüBÇú›]X»õ⁄Y]ZX⁄◊Ÿ\‹^W€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬àõ‹à
Œ H¬à⁄\àúöY⁄ÃçK€‹õô\ú÷ÃçKñÃLóN¬à€úö[ùäã⁄^ô[ŸàãâY	IHã◊ÿúöY⁄ô\‹ N¬à\›⁄][JúöY⁄⁄^ô[ŸàúöY⁄P◊‘’SààQ“ãäN¬à\›⁄][J€‹õô\úÀ⁄^ô[Ÿà€‹õô\úÀê”‘ìëTî»ã◊‹õ›[ôÿ€‹õô\úœ»ì”àéàì—ëàäN¬à€€ú›⁄\à
ö][\÷ÕHH»úöY⁄P◊‘–‘ëQSààP’TëHààN¬à[ù€›[ùLé¬àYä◊‹⁄^ôW‹OOLLäH][\÷ÿ€›[ù
 ◊ORP◊‘“Sàì‘ëTààé¬àYä◊‹⁄^ôW‹HOLMJH][\÷ÿ€›[ù
 ◊OX€‹õô\úŒ¬àYà
Ÿ[èH€›[ù
HŸ[H€›[ùHN¬à[ùàHù[ó€\›
P◊‘–‘ëQSààT‘VHã][\À€›[ùŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
HúöY⁄ô\‹◊ŸY]

N¬à[ŸHYà
àOHJHÿ‹ôY[ó€Y[ùJùYJN¬à[ŸHYäàOHà	âà◊‹⁄^ôW‹OOLLäHõ‹ô\ó€Y[ùJ
N¬à[ŸH€‹õô\ú◊›ŸŸ€J
N¬àBüBÇú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y[ú]‹Ÿ][ô‹ õ⁄Y
Bû¬à›]X»€€ú›⁄\à
ò€€ú›Ÿ\›\ô\÷’◊–”’SïHH¬àï‘Qïãï‘íQ“ãêì’Qïãêì’íQ“ãìQïãîíQ“ãàìQïTãìQï’”àãîíQ“TãîíQ“’”àãàïTãï‘’”àãìQïãîíQ“ãë’PìHTãàï‘ãêì’”Hãí”Tãï‘Qïãï‘íQ“ãêì’Qïãêì’íQ“ÇàN¬à›]X»€€ú›Z[ù›\⁄Y÷◊HH»◊’◊’ã◊–ì◊–îã◊”Qï◊‘íQ“à◊’‘◊–ì’”K◊—’PìK◊“”N¬à›]X»€€ú›Z[ù››⁄\W⁄Y÷◊HH»◊”’T◊”—’”ã◊‘ó’T◊‘ó—’”ãà◊‘’“TW’T◊‘’“TW—’”ã◊‘’“TW”◊‘’“TW‘ãà◊’‘”◊’‘‘ã◊–ì’”◊–ì’‘àN¬à›]X»€€ú›⁄\à
ò€€ú›X›[€ú÷’W–”’SïHH¬àìïSãêHãêàãê»ãêJ–àãî–UëH	àURUãêä–»ãêJ–ä–»ãàïì”
»ãïì”HãêîíQ“
»ãêîíQ“HãëVê–TëHãîURP“»QSïHãëQêUSÇàN¬à›]X»€€ú›Z[ù›X›[€ó€‹ô\ñ◊HH¬àW”—ëãW’ì”’TW’ì”—’”ãW–îíQ“’TW–îíQ“—’”ãàW––TëKW‘URP“ÀW–P¬àN¬à›]X»€€ú›⁄\à
ò€€ú›⁄⁄XŸ\÷◊HH¬àìïSãïì”
»ãïì”HãêîíQ“
»ãêîíQ“HãàëVê–TëHãîURP“»QSïHãî–UëH	àURUÇàN¬à[ùŸ[H‹õ›\‹Ÿ[Hö[ô‹Ÿ[Ã◊HHÃN¬àõ‹à
Œ H¬à⁄\àõ›]VÃçK›X⁄ÃçN¬à\›⁄][Jõ›]K⁄^ô[Ÿàõ›]KP◊”‘íQSïàì’UHã‘íQSï”êSQV‹◊Ÿõ\JN¬à\›⁄][J›X⁄⁄^ô[Ÿà›X⁄ï’P“ã◊››X⁄ÿ€€ùõ€»»ì”àààì—ëàäN¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMà€€ú›⁄\à
ö][\÷◊HH»õ›]HN¬à[ùàHù[ó€\›
íSîUã][\ÀKŸ[
N¬àŸ[ŸBà€€ú›⁄\à
ö][\÷◊HH»õ›]K›X⁄í—VT»ààN¬à[ùàHù[ó€\›
íSîUã][\ÀÀŸ[
N¬àŸ[ôYÇàYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
H»õ\›ŸŸ€J
N»€€ù[ùYN»Bà⁄YàP””ëíQ◊’SPSëT’–ì–Të”—MMàYà
àOHJH¬à◊››X⁄ÿ€€ùõ€»H\◊››X⁄ÿ€€ùõ€Œ¬à›X⁄Ÿ[òXõJò[ŸJN¬àùú◊⁄[ôW›¬àYà
ùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ‘íUK	ö
HOHT‘”“ H¬àùú◊‹Ÿ]⁄LÃäù›X⁄›ã◊››X⁄ÿ€€ùõ€ N»ùú◊ÿ€€[Z]

N»ùú◊ÿ€‹ŸJ
N¬àBà€€ù[ùYN¬àBàõ‹à
Œ H¬à€€ú›⁄\à
ô‹õ›\÷◊HH»êPê»àãïTàãî’“THààN¬à[ù‹õ›\Hù[ó€\›
í—VT»ã‹õ›\ÀÀ‹õ›\‹Ÿ[
N¬àYà
‹õ›\
HúôXZŒ¬à‹õ›\‹Ÿ[H‹õ›\¬à⁄\àXô[÷ÃLóVÃÃóN»€€ú›⁄\à
úõ›‹÷ÃLóN¬à›]X»€€ú›⁄\à
ò€€ú›\⁄Xÿ[Ã◊HH»í—VHHãí—VHàãí—VH»àN¬à›]X»€€ú›⁄\à
ò€€ú›€€Xö[ò][€ú÷ÕHH»êJ–àãêJ–»ãêä–»ãêJ–ä–»àN¬à[ù€›[ùH‹õ›\OH»»à‹õ›\OHH»
[ù
\⁄^ô[Ÿà\⁄Y»à
[ù
\⁄^ô[Ÿà›⁄\W⁄YŒ¬àõ‹à
[ùHH»H€›[ù»J  H¬à[ù»H‹õ›\OH»Hà»
»
‹õ›\OHH»\⁄Y÷⁄WHà›⁄\W⁄Y÷⁄WJN¬àZ[ù›HH»»»◊⁄Ÿ^Wÿö[ôŸ◊Hà»»»◊ÿ€€Xõ◊ÿö[ôŸ»H◊Hà◊››X⁄ÿö[ôŸ»H◊N¬à€€ú›⁄\à
õò[YHH»»»\⁄Xÿ[Ÿ◊Hà»»»€€Xö[ò][€ú÷Ÿ»H◊HàŸ\›\ô\÷Ÿ»H◊N¬à€úö[ùäXô[÷⁄WK⁄^ô[ŸàXô[÷⁄WKâ\◊	\»ãò[YKX›[€ú÷ÿWJN¬àõ›‹÷⁄WHHXô[÷⁄WN¬àBà◊⁄Ÿ^\◊€\›HùYN¬à[ùõ›»Hù[ó€\›
‹õ›\OH»êPê»àà‹õ›\OHH»ïTààî’“THãàõ›‹À€›[ùö[ô‹Ÿ[Ÿ‹õ›\JN¬à◊⁄Ÿ^\◊€\›Hò[ŸN¬àYà
õ›»
H€€ù[ùYN¬àö[ô‹Ÿ[Ÿ‹õ›\HHõ›Œ¬à[ù»H‹õ›\OH»õ›»à»
»
‹õ›\OHH»\⁄Y÷‹õ›◊Hà›⁄\W⁄Y÷‹õ›◊JN¬àZ[ù››\úô[ùH»»»◊⁄Ÿ^Wÿö[ôŸ◊Hà»»»◊ÿ€€Xõ◊ÿö[ôŸ»H◊Hà◊››X⁄ÿö[ôŸ»H◊N¬à[ùŸ[X›YH¬à€€ú›⁄\à
úX⁄÷ÃLWN»Z[ù›X⁄◊ÿX›[€ñÃLWN»[ù⁄⁄XŸWÿ€›[ùH¬àYà
» H¬àX⁄÷ÿ⁄⁄XŸWÿ€›[ùHHëQêUSé¬àX⁄◊ÿX›[€ñÿ⁄⁄XŸWÿ€›[ù
 ◊HHW—QêUS¬àBàõ‹à
[ú⁄Y€ôYHH»H⁄^ô[ŸàX›[€ó€‹ô\à»⁄^ô[ŸàX›[€ó€‹ô\ñÃN»J  H¬àX⁄÷ÿ⁄⁄XŸWÿ€›[ùHH⁄⁄XŸ\÷⁄WN»X⁄◊ÿX›[€ñÿ⁄⁄XŸWÿ€›[ù
 ◊HHX›[€ó€‹ô\ñ⁄WN¬àBàõ‹à
[ùHH»H⁄⁄XŸWÿ€›[ù»J  HYà
X⁄◊ÿX›[€ñ⁄WHOH›\úô[ù
HŸ[X›YHN¬à€€ú›⁄\à
õò[YHH»»»\⁄Xÿ[Ÿ◊Hà»»»€€Xö[ò][€ú÷Ÿ»H◊HàŸ\›\ô\÷Ÿ»H◊N¬à◊⁄Ÿ^\◊€\›HùYN¬à[ùHHù[ó€\›
ò[YKX⁄À⁄⁄XŸWÿ€›[ùŸ[X›Y
N¬à◊⁄Ÿ^\◊€\›Hò[ŸN¬àYà
HèH
H¬àZ[ù›⁄‹Ÿ[àHX⁄◊ÿX›[€ñÿWN¬àYà
» H◊⁄Ÿ^Wÿö[ôŸ◊HH⁄‹Ÿ[é¬à[ŸHYà
» H◊ÿ€€Xõ◊ÿö[ôŸ»H◊HH⁄‹Ÿ[é¬à[ŸH◊››X⁄ÿö[ôŸ»H◊HH⁄‹Ÿ[é¬à⁄\àŸ^VŒN¬à€úö[ùäŸ^K⁄^ô[ŸàŸ^K»»»úö[ô	Yàà»»»òÿö[ô	Yààôÿö[ô	Yãà»»»»à»»»»H»à»H N¬àùú◊⁄[ôW›¬àYà
ùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ‘íUK	ö
HOHT‘”“ H¬àùú◊‹Ÿ]⁄LÃäŸ^K⁄‹Ÿ[äN»ùú◊ÿ€€[Z]

N»ùú◊ÿ€‹ŸJ
N¬àBàBàBàŸ[ôYÇàBüBÇã àô\Ÿ]\»[ù[ù[€ò[HŸ\\ò]Húõ€HHY[ùI‹»õ‹õX[òX⁄»]àòX›‹ûBà
àô[[›ô\»Hÿ\ô	‹»ö[\À[ò€Y[ô»ì”\»[ôÿ]ô\Œ»Yò][€õH€X\ú»Bà
à\Ÿ\àŸ][ô‹»ò[Y\‹XŸKàõ›ôXõ€›€»]ô\ûHŸ][ô»\»ô[ÿYY€X[õKà
ã¬ú›]X»õ€€ô\Ÿ]Ÿ\ò\ŸWŸ\ä€€ú›⁄\à
ú][ú⁄Y€ôY\
Bû¬àYà
\àMäHô]\õàò[ŸN¬àTà
ô\àH‹[ô\ä]
N¬àYà
Y\äHô]\õàò[ŸN¬àõ€€⁄»HùYN¬à›ùX›\ô[ù
ô[ù¬à⁄[H

[ùHôXY\ä\äJJH¬àYà
\›ò€\
[ùOô€ò[YKãàäH\›ò€\
[ùOô€ò[YKããàäJH€€ù[ùYN¬à⁄\à⁄[ÃŒN¬àYà
€úö[ùä⁄[⁄^ô[Ÿà⁄[â\À…\»ã][ùOô€ò[YJHèH
[ù
\⁄^ô[Ÿà⁄[
H»⁄»Hò[ŸN»€€ù[ùYN»Bà›ùX››]›¬àYà
›]
⁄[	ú›
HOH
H»⁄»Hò[ŸN»€€ù[ùYN»BàYà
◊“T—Tä›ú›€[ŸJJH¬àYà
\ô\Ÿ]Ÿ\ò\ŸWŸ\ä⁄[\
»JHõY\ä⁄[
HOH
H⁄»Hò[ŸN¬àH[ŸHYà
[õ[ö ⁄[
HOH
H⁄»Hò[ŸN¬àBà€‹ŸY\ä\äN¬àô]\õà⁄Œ¬üBú›]X»õ€€ô\Ÿ]Ÿ\ò\ŸW€ò[Y\‹XŸJ€€ú›⁄\à
õò[YJBû¬àùú◊⁄[ôW›¬à\‹Ÿ\úó›HHùú◊€‹[äò[YKïî◊‘ëPQ‘íUK	ö
N¬àYà
HOHT‘”“ Hô]\õàò[ŸN¬àHHùú◊Ÿ\ò\ŸWÿ[

N¬àYà
HOHT‘”“ HHHùú◊ÿ€€[Z]

N¬àùú◊ÿ€‹ŸJ
N¬àô]\õàHOHT‘”“Œ¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Yô\Ÿ]€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬àõ‹à
Œ H¬à€€ú›⁄\à
ö][\÷◊HH»ëQêUSàãëêP’‘ñHààN¬à[ùàHù[ó€\›
îëT—Uã][\ÀãŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬à€€ú›⁄\à
ò€€ú›€€ôö\õWŸYò][◊HH»îëT—U—USë‘œ»ãëíST»	à–UëT»’VKààN¬à€€ú›⁄\à
ò€€ú›€€ôö\õWŸòX›‹ûV◊HH»ëTêT—HSíSTœ»ãîì”T»	à–UëT»”ÀààN¬à€€ú›⁄\à
õ€›]HH◊€\Ÿ◊›]N¬à◊€\Ÿ◊›]HHîëT—Ué¬à\]W‹ÿ‹ôY[äà»€€ôö\õWŸòX›‹ûHà€€ôö\õWŸYò][ãêéñQT»ŒêêP“»äN¬àZ[ù›€€ôö\õN¬à»»€€ôö\õHHŸ^\◊‹€

N»ï\⁄—[^JT◊’◊’P“‘ L
JN»H⁄[H
J€€ôö\õH	àäJN¬à◊€\Ÿ◊›]HH€›]N¬àYà
J€€ôö\õH	àäJH€€ù[ùYN¬àõ€€⁄»HùYN¬àYà
äH¬àYà
\◊‹Ÿ€⁄ H⁄»Hò[ŸN¬à[ŸH⁄»Hô\Ÿ]Ÿ\ò\ŸWŸ\äî‘‘—”S’Sï‘“Sï
N¬à›]X»€€ú›⁄\à
ò€€ú›ò[Y\÷◊HH»úŸ][ô‹»ãù⁄YöHãò€ÿ⁄»ãú^][YHãù[XWÿÿX⁄Hãúõ€\›‹ôHãô]ààN¬àYà
⁄ Hõ‹à
[ú⁄Y€ôYHH»H⁄^ô[Ÿàò[Y\»»⁄^ô[Ÿàò[Y\÷ÃN»
 ⁄JBàYà
\ô\Ÿ]Ÿ\ò\ŸW€ò[Y\‹XŸJò[Y\÷⁄WJJH⁄»Hò[ŸN¬àH[ŸH⁄»Hô\Ÿ]Ÿ\ò\ŸW€ò[Y\‹XŸJúŸ][ô‹»äN¬àYà
[⁄ H¬à€€ú›⁄\à
ò€€ú›\úñ◊HH»îëT—USê””TUHãê“P“»—–TëàN¬à\]W‹ÿ‹ôY[ä\úãà»ààKêŒêêP“»äN¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬à€€ù[ùYN¬àBàT‘”—’ QÀâ\»ô\Ÿ]ô\]Y\›Yúõ€HŸ][ô‹»ãà»ëòX›‹ûHààëYò][äN¬àú‹Ÿ\‹^WÿúöY⁄ô\‹◊‹Ÿ]

N¬àï\⁄—[^JT◊’◊’P“‘ ML
JN¬à\‹‹ô\›\ù

N¬àBüBÇú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YŸ[ô\ò[‹Ÿ][ô‹ õ⁄Y
Bû¬à[ùŸ[H¬àõ‹à
Œ H¬à€€ú›⁄\à
ö][\÷◊HH»íSîUàãP◊–”–“»àSQHàãP◊÷ëTààêSî—ëTààãP◊’TUHàTUHàãîëT—UààN¬à[ùàHù[ó€\›
óH—SëTêSã][\ÀKŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
H[ú]‹Ÿ][ô‹ 
N¬à[ŸHYà
àOHJH]][YW€Y[ùJ
N¬à[ŸHYà
àOHäHö[W›ò[úŸô\ó€Y[ùJ
N¬à[ŸHYà
àOH H\]W€Y[ùJ
N¬à[ŸHô\Ÿ]€Y[ùJ
N¬àBüBÇú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YŸ][ô‹◊€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬àõ‹à
Œ H¬à⁄\à€›[ôÃçKò[YVÃLóN¬àYà
◊‹€›[ô
H€úö[ùäò[YK⁄^ô[Ÿàò[YKâY	IHã◊‹€›[ô
N¬à[ŸH€úö[ùäò[YK⁄^ô[Ÿàò[YKì—ëàäN¬à\›⁄][J€›[ô⁄^ô[Ÿà€›[ôP◊‘”’Sëà”’Sëãò[YJN¬à€€ú›⁄\à
ö][\÷◊HH»P◊‘–‘ëQSààT‘VHàãP◊”QSïPêTààQSïHàã€›[ôóH—SëTêSààN¬à[ùàHù[ó€\›
óH—USë‘»ã][\ÀŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬àYà
àOH
H\‹^W‹Ÿ][ô‹ 
N¬à[ŸHYà
àOHJHY[ù\◊€Y[ùJ
N¬à[ŸHYà
àOHäH€›[ôŸY]

N¬à[ŸHŸ[ô\ò[‹Ÿ][ô‹ 
N¬àBüBÇú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄Y›Ÿ\ó€Y[ùJõ⁄Y
Bû¬à[ùŸ[H¬àõ‹à
Œ H¬à€€ú›⁄\à
ò€€ú›][\÷◊HH»î”QTãîëT’TïãïTìà—ëààN¬à[ùàHù[ó€\›
P◊‘’—Tàà’—Tàã][\ÀÀŸ[
N¬àYà
à
Hô]\õé¬àŸ[Hé¬à€€ú›⁄\à
ò€€ú›õ€\◊HH»àOH»î”QTì’œ»àààOHH»îëT’Tïì–Të»ààïTìà—ëàì–Të»àN¬à€€ú›⁄\à
õ€›]HH◊€\Ÿ◊›]N¬à◊€\Ÿ◊›]HHP◊‘’—Tàà’—Tàé¬à\]W‹ÿ‹ôY[äõ€\KêéñQT»ŒêêP“»äN¬àZ[ù›Ÿ^N¬à»»Ÿ^HHŸ^\◊‹€

N»ï\⁄—[^JT◊’◊’P“‘ L
JN»H⁄[H
JŸ^H	àäJN¬à◊€\Ÿ◊›]HH€›]N¬àYà
JŸ^H	àäJH€€ù[ùYN¬àYà
àOH
H¬à àH€€ôö\õZ[ô»àô\‹»]\›ôHô[X\ŸYôYõ‹ôH€Y\ÿ\\ô\¬à
àH‘S»]ô[À‹à]»ô[X\ŸH[[YYX][HÿZŸ\»Hõÿ\ôà
ã¬àõ€€[¬à»¬à[Hò[ŸN¬àõ‹à
[ù»H»»Œ»
 ⁄ BàYà
‹[◊ŸŸ]€]ô[
◊⁄Ÿ^WŸ‹[÷⁄◊JHOH◊⁄Ÿ^W⁄YV⁄◊JH[HùYN¬àYà
[
Hï\⁄—[^JT◊’◊’P“‘ L
JN¬àH⁄[H
[
N¬àï\⁄—[^JT◊’◊’P“‘ Ã
JN¬àY[ùW‹€Y\

N¬à€€ù[ùYN¬àBàYà
àOHJH¬àú‹Ÿ\‹^WÿúöY⁄ô\‹◊‹Ÿ]

N¬àï\⁄—[^JT◊’◊’P“‘ ML
JN¬à\‹‹ô\›\ù

N¬àBà›Ÿ\ó€Ÿôó€õ› 
N¬àBüBÇà⁄[ò€YHôX◊‹Ÿ\‹⁄[€ãö[ò»Çà⁄YôYàSPSëT’—–SQTVW–ëSê“ú›]X»õ⁄Yÿ[Y\^Wÿô[ò⁄‹ù[äõ⁄Y
N¬àŸ[ôYÇÇã àŸY\H^\›[ô»ì”Hÿÿ[õô\ú»[ôõ€\ú»ôZ[ôH‹õ›\Y][ò⁄\ãà
ã¬ú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJH[ùYÿ◊Ÿ‹õ›\‹X⁄ õ⁄Y
Bû¬à›]X»[ùŸ[X›YY⁄W‹Ÿ[X›Y¬à€€ú›⁄\à
ò€€ú›‹õ›\÷◊HH»ê””‘ààãê”T‘“P»àãëQ“SS”ààãì’TàààN¬à[ùè\ù[ó€\›
ïQ–»ã‹õ›\ÀŸ[X›Y
N¬àYäè
Hô]\õàLN¬àŸ[X›Y\é¬àYäèOLäH¬à€€ú›⁄\à
ò€€ú›Y⁄V◊HH»ê””‘ààãê”T‘“P»ààN¬à[ù\ù[ó€\›
ëQ“SS”àãY⁄KãY⁄W‹Ÿ[X›Y
N¬àYä
Hô]\õàLN¬àY⁄W‹Ÿ[X›YY¬àô]\õàOL»ààŒ¬àBàô]\õàèOL»àèOLH»Hà¬üBú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ€€][ò⁄\ó‹ô\›[YW‹õ€J⁄\à
õ›]⁄^ôW›ÿ\X⁄]JBû¬àùú◊⁄[ôW›ùé¬àYà
\◊‹Ÿ€⁄»ùú◊€‹[äúŸ][ô‹»ãïî◊‘ëPQ”ìK	õùäHOHT‘”“ Hô]\õàò[ŸN¬à\‹Ÿ\úó›\úàHùú◊ŸŸ]‹›äùãõ\›]ã›]	òÿ\X⁄]JN¬àùú◊ÿ€‹ŸJùäN¬àYà
\úàOHT‘”“»[›]ÃH›ò⁄ä›]	À… JHô]\õàò[ŸN¬à€€ú›õ€S[Ÿ[[Ÿ[Hõ€Wÿò\ŸJ›]
N¬àYà
[Ÿ[OHW’Sí”ì’”à[Ÿ[OHW—P»[Ÿ[OHW‘Sê Hô]\õàò[ŸN¬à⁄\à]ÃNLóN¬àõ€W‹]
]⁄^ô[Ÿà]›]
N¬à›ùX››]›¬àô]\õà›]
]	ú›
HOH	âà◊“T‘ëQ ›ú›€[ŸJN¬üBÇú›]X»◊ÿ]öXù]W◊ 
õ⁄[õ[ôK‹[Z^ôJì‹»äJJHõ⁄YZW›\⁄ õ⁄Y
ò\ô Bû¬àŸ^\◊⁄[ö]

N¬àúöY⁄ô\‹◊€ÿYÿ\J
N¬àYà
◊››X⁄ÿ€€ùõ€ H›X⁄Ÿ[òXõJùYJN¬à⁄Yà”QSïT“’à◊ÿúöY⁄ô\‹»H»◊‹€›[ôHL» àëPQQHÿ‹ôY[ú⁄›ŒàHÿ[YHò[Y\»\»H€\àX›\ô\»
ã¬à à
åçãLLãLåäH[ôHYò][€⁄À⁄]]ô\à\»õÿ\ô\»⁄‹Ÿ[éàHô[ô\ô\à
€€À‹ôXYYW‹⁄›À‹ô[ô\ãúJBà
à€õ›‹»€õHH‹ôY[à[]HHTí»S—I‹»YŸ»[ô‹ò\à\ŸH›\à€€›\àù[Xô\ú»
ã¬à◊›[YHH»◊›[YWŸ\ö»Hò[ŸN»◊€Y[ùWÿò\àHé»[YWÿ\J
N¬àŸ[ôYÇàó€ÿY

N¬à⁄YôYàSPSëT’—–SQTVW–ëSê“àÿ[Y\^Wÿô[ò⁄‹ù[ä
N¬àï\⁄—[]JïS
N¬àô]\õé¬àŸ[ôYÇà›\ù\›[YWÿ⁄X⁄ 
N¬àﬁ\◊›[YWŸúõ€W‹ù 
N» àYÿZ[àõ›»]]ô\û][ô»\»\
Hõ€›][YHûHX^HôH€»X\õJH
ã¬à» à\»ô\ú⁄[€àôXX⁄YHY[ùNà€€ôö\õH]
Húô\⁄\]H›\ù»€àöX[ŸYH\]W€Y[ùJH
ã¬à\‹€›W⁄[Y◊‹›]\◊››¬à€€ú›\‹‹\ù][€ó›
úù[àH\‹€›WŸŸ]‹ù[õö[ô◊‹\ù][€ä
N¬àYà
ù[à	âà\‹€›WŸŸ]‹›]W‹\ù][€äù[ã	ú›
HOHT‘”“»	âà›OHT‘”’W“SQ◊‘SëSë◊’ëTíQñJH¬à\‹€›W€X\ö◊ÿ\›ò[Yÿÿ[òŸ[‹õ€òX⁄ 
N¬àT‘”—“JQÀï\]H€€ôö\õYYàù[õö[ô»	\»ã\‹ÿ\ŸŸ]Ÿ\ÿ‹ö\[€ä
KOùô\ú⁄[€äN¬àBàT‘”—“JQÀï[XSô\›	\»
\€›	\ Hã\‹ÿ\ŸŸ]Ÿ\ÿ‹ö\[€ä
KOùô\ú⁄[€ãù[à»ù[ãOõXô[àè»äN¬àBà€€^[›]ÿ⁄X⁄ 
N¬à⁄Yà–UU’T’OHÇàõ‹à
[ùõ›[ôH»õ›[ôŒ»õ›[ô
  H» à
åçãLLãLäH	‹»ÿ]⁄ÿ[YHô\^\»úõ€HH›€ô\â‹»MH»ÿ]ô\»
ã¬à›]X»⁄\àÕçN»€úö[ùä⁄^ô[Ÿàã‹Ÿÿ\ô‹ÿ]ô\À‹◊Ÿ[óÿ]]◊…Yúÿ]àãõ›[ô
N¬àT‘”—’ QÀîëTVH	Yà	\»ãõ›[ô
N¬à◊€ÿYÿ[H»◊ÿ]]›\›HùYN¬àYà
ÿ[YW‹›\ù
ú◊Ÿ[ãòö[àäJHÿ[YW€€‹

N¬à◊ÿ]]›\›Hò[ŸN»◊€ÿYÿ[HïS¬àT‘”—’ QÀîëTVH	Y€ôHãõ›[ô
N¬àBàŸ[Yà–UU’T’OH¬à» à
åçãLLãLå
H\»€€‹à[ôúò\ôYŸ[ô\à[€ôNà»»
€YJKHKããà
””ìëP’
N»Hÿ[YHŸY\»ÿ[[ô»
ã¬àT‘”—’ QÀêUU’T’Œà\»€€‹à””ìëP’[€ôHäN¬à◊ÿ]]›\›HùYN¬àYà
ÿ[YW‹›\ù
ò€€‹óŸ[ãòö[àäJHÿ[YW€€‹

N¬à◊ÿ]]›\›Hò[ŸN¬àT‘”—’ QÀêUU’T’»€ôHäN¬àBàŸ[Yà–UU’T’àõ‹à
[ùõ›[ôH»õ›[ôé»õ›[ô
  H¬à◊ÿ]]›\›€õ‹ÿ‹ôY[àHõ›[ôOHN¬àT‘”—’ QÀêUU’T’õ›[ô	Yà	\»ãõ›[ô
»K◊ÿ]]›\›€õ‹ÿ‹ôY[à»ìì»ÿ‹ôY[à\]\»ààõõ‹õX[ÿ‹ôY[àäN¬à◊ÿ]]›\›HùYN¬àYà
ÿ[YW‹›\ù
õ€ó€XY⁄X◊Ÿ[ãòö[àäJHÿ[YW€€‹

N¬à◊ÿ]]›\›Hò[ŸN¬àT‘”—’ QÀêUU’T’õ›[ô	Y€ôHãõ›[ô
»JN¬àBàŸ[ôYÇà⁄Yà’“QíUT’à» àŸ\»⁄KQöHö][àY[[‹ûK[ô\»HY[ùHÿ‹ôY[à›[‹‹⁄XõHYù\ùÿ\ôœ»
ã¬àT‘”—“JQÀï“QíUT’ôYõ‹ôNà[ù\õò[úôYH	]K\ôŸ\›PH	]Hã
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
Kà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T—PHPS–◊––T“SïTìêS
JN¬à›]X»⁄YöWÿ\›\÷ÃLóN¬à[ùç›H\‹›[Y\óŸŸ]›[YJ
N¬à[ùàH⁄YöW‹ÿÿ[ä\ÀLäN¬àT‘”—“JQÀï“QíUT’ÿÿ[éà	Yô]€‹ö‹»[à	[\Œ»€éà[ù\õò[úôYH	]K\ôŸ\›PH	]Hãã
\‹›[Y\óŸŸ]›[YJ
HH
H»Là
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
K
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T—PHPS–◊––T“SïTìêS
JN¬àõ‹à
[ùHH»Hé»J  HT‘”—“JQÀï“QíUT’	YõH	\»ã\÷⁄WKúú‹⁄K\÷⁄WKúŸX›\ôH»äŸX›\ôY
Hààä‹[äHäN» àò[Y\»õ›ŸŸŸY
ã¬à⁄YöW€Ÿôä
N¬àT‘”—“JQÀï“QíUT’Yù\éà[ù\õò[úôYH	]K\ôŸ\›PH	]Hã
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
Kà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T—PHPS–◊––T“SïTìêS
JN¬àBàŸ[ôYÇà[ùÿ]‹Ÿ[Hõ€W‹Ÿ[ÿ÷ÃóHH»Kÿ]⁄YH¬à⁄[H
JH¬à à
›€ô\àåçãLLãLåäHÿ[YH][\»⁄]õ»ÿ[Y\»€àHÿ\ô\ôHY[é»€›[ùY⁄[àHY[ùHö\ú›⁄›‹»[ôà
àYÿZ[àYù\àíSHêSî—ëTà‹àHÿ\ô][ãàõ»ÿ[Y\»][à””’TàQ–»›^\»
]ÿ^\»⁄\ôH^H€ Kà
ã¬à›]X»õ€€€YWŸ\ùHHùYN¬à›]X»[ù€YW€ñÕWN¬àYà
€YWŸ\ùJH»€YWŸ\ùHHò[ŸN»€YWÿ€›[ù €YW€äN»]ÿÿX⁄Wÿ€X\ä
N»Bà à‹]ô[àÿ]Y€‹öY\Àà€õH€€›\à[XY€›⁄\»õ‹àõ›Œ»[‹ôH
ZŸHH[XY€›⁄KùõÇà
à][ò⁄\â‹»íSïQ—HQ–ÀQ“SS”ãããäHÿ[àôHYY\ôH]\ãà
ã¬à àﬁ\›[HX›[€ú»[ô\àHÿ[YH\›
ã¬à›]X»⁄\à›XñÃ◊VÃçN¬à\›⁄][J›XñÃK⁄^ô[Ÿà›XñÃKïQ–»ãèàäN¬à\›⁄][J›XñÃWK⁄^ô[Ÿà›XñÃWKóH—USë‘»ãèàäN¬à\›⁄][J›XñÃóK⁄^ô[Ÿà›XñÃóKP◊––SQTêHàPîêTñHãèàäN¬à€€ú›⁄\à
òÿ]÷ŒN»[ùY÷ŒKò»Hÿ[Y\»H¬àÿ]÷€ò◊HH›XñÃN»Y÷€ò  ◊HH¬àÿ[Y\»HòŒ¬àÿ]÷€ò◊HH›XñÃWN»Y÷€ò  ◊HHN¬àÿ]÷€ò◊HH›XñÃóN»Y÷€ò  ◊HHé¬àÿ]÷€ò◊HHP◊‘’—Tàà’—Tààé»Y÷€ò  ◊HH¬àõ‹à
[ùHH»HòŒ»J  HYà
Y÷⁄WHOHÿ]⁄Y
Hÿ]‹Ÿ[HN» à
ŸY\H][H⁄‹Ÿ[ã⁄\ô]ô\à][›ôY
H
ã¬àYà
ÿ]‹Ÿ[èHò Hÿ]‹Ÿ[H¬à◊€\›‹Ÿ\Hÿ[Y\Œ» à
›€ô\àåçãLLãLåéà—USë‘»[ô–‘ëQSî“’»[ô\àH[ôH€ H
ã¬à[ùàHù[ó€\›‹ôYúô\⁄
í”QHãÿ]ÀòÀ	òÿ]‹Ÿ[L
N¬à◊€\›‹Ÿ\HLN¬àÿ]⁄YHY÷ÿÿ]‹Ÿ[ò»»ÿ]‹Ÿ[àN¬àYà
àOHLäH€€ù[ùYN¬àYà
à
H»ÿ]‹Ÿ[H»ÿ]⁄YHY÷ÃN»€€ù[ùYN»Bàÿ]‹Ÿ[Hé»ÿ]⁄YHY÷‹óN¬ààHÿ]⁄Y» à
ô[›ŒàH][I‹»YãéH\»ôYõ‹ôJH
ã¬àYà
àOHäH¬àÿ‹ôY[ú⁄›◊€Y[ùJ
N¬à€€ù[ùYN¬àBàYà
àOH
H»›Ÿ\ó€Y[ùJ
N»€€ù[ùYN»BàYà
àOHJH»◊‹Ÿ][ô‹◊›^HùYN»Ÿ][ô‹◊€Y[ùJ
N»◊‹Ÿ][ô‹◊›^Hò[ŸN»€YWŸ\ùHHùYN»]ÿÿX⁄Wÿ€X\ä
N»€€ù[ùYN»H à
SQH»Tí»S—HôX€€›\àH] H
ã¬ÇàYà
àOH
H¬àè]Yÿ◊Ÿ‹õ›\‹X⁄ 
N¬àYäè
H€€ù[ùYN¬àBàYà
\◊‹Ÿ€⁄»	âàXú‹‹Ÿÿ\ô
H» àHÿ\ô][à⁄[H[XSô\›ù[úŒàûHYÿZ[à
åçãLLKLå H
ã¬à◊‹ŸŸ\úàHú‹‹Ÿÿ\ô€[›[ù

N¬àYà
◊‹ŸŸ\úàOHT‘”“ H»ŸŸXWÿ]X⁄

N»◊‹Ÿ€⁄»HùYN»Ÿ€‹ôÿ[ö\ŸJ
N»€YWŸ\ùHHùYN»T‘”—“JQÀî—ÿ\ôõ›[ô[ô[›[ùYäN»BàBàYà
\◊‹Ÿ€⁄ H» àKôÀàHô]»ç–ä»ÿ\ôà‹ŸH€€YHõ‹õX]Y^êU
ã¬àYà
YY][W€Y[ùWÿX›]ôJ
JH¬à€€€\Ÿ î—–Tëã◊‹ŸŸ\úèOQT‘—êRS»ê–TëSîëPQPìKàì‘ìPUêUÃãSàëUñKàéàìì»—–TëàSî—TïHêUÃà–TëSàëUñKàãïS
N¬à€€ù[ùYN¬àBà›]X»€€ú›⁄\à
ò€€ú›ì÷ÕWHH»ìì»—–Tëì’SëàãîUH–Të
LÃà–ããëêUÃäHSàH”’ãïSà‘SàT»Q–RSãàãààN¬à›]X»€€ú›⁄\à
ò€€ú›êQìUÕWHH»ïH–Të–Sàì’ëHëPQàãëì‘ìPUUT»êUÃàãäTÀQ‘»êU
NàT–àíUëHãî“’‘»U”àH””TUTãàãéLÃà–à–Të»”‘í»ëT’ààN¬à€€ú›⁄\à
ò€€ú›
ìH◊‹ŸŸ\úàOHT‘—êRS»êQìUàìŒ¬àõŸÿ€X\ä
N¬àõŸ›]Jóà—–TëäN¬àõŸ‹ôX›
ãìHLãéKJN¬àõ‹à
[ùHH»HN»J  HõŸ›^‹€X[ÿŸ[ù\äLH
»H
àLK⁄WKäN¬àõŸ›^ÿŸ[ù\äLÕêŒêêP“»ãJN¬àõŸÿ€ÿ⁄ 
N»õŸ‹ô\Ÿ[ù

N¬à⁄[H
JŸ^\◊‹€

H	à
JHï\⁄—[^JT◊’◊’P“‘ L
JN¬à€€ù[ùYN¬àBàYà
àOHHàOH»àOH
H¬à€\‹⁄X◊€Y[ùJàOHH»ààOH»»HàäN»€€ù[ùYN¬àBà à””’TàQ–»

H‹à””’TàQ“SS”à
äNàHÿ[YH\›XX⁄⁄]]»›€àÿ[Y\»
›€ô\àåçãLLãLåäH
ã¬à€€ú›õ€€ŸY⁄HHàOHé¬à[ùõ€W‹Ÿ[Hõ€W‹Ÿ[ÿ÷ÿŸY⁄WN¬àÿÿ[ó‹õ€\ 
N» àôXYH—ÿ\ô	‹»ì”H\›⁄[àH\›‹[ú»
ã¬àõ€W‹€‹ùÿ⁄X⁄ 
N» à€‹ŸHì”\Œà€‹ù[ù»õ€\ú»
\⁄ŸY€òŸJH
ã¬à à]X›\ô\»
åçãLLãLM›€ô\â‹»X⁄»JNàH€X[X›\ôHŸàXX⁄ÿ[YI‹»]ôYõ‹ôH]»ò[YH
ã¬à›]X»V‘êSW–î‘◊–Uà\›X»úX÷”PV‘ì”T◊N»›]X»V‘êSW–î‘◊–Uà[YW›ù[YV”PV‘ì”T◊N¬à⁄\àôXŸ[ùŸö[VÃLéHHàé¬à⁄[H
JH¬à àHÿ[YHX⁄Ÿ\à\‹^\»]\»[ôYX\ú»€õN»]ÿX⁄HK”»\»[õôXŸ\‹ÿ\ûH\ôKà
ã¬à›]X»V‘êSW–î‘◊–Uà\›X»X÷”PV‘ì”T»
»◊N¬à›]X»V‘êSW–î‘◊–Uà⁄\à€÷”PV‘ì”T»
»◊VŒMóN» àìêSQWìSëHóìSëH◊íQ“à
ã¬à à‹\›àHì”K‹àHò[Z[Hõ›»⁄[àä»ì”\»⁄\ôHHò\ŸH[Ÿ[
åçãLLKLåã›€ô\éàKôÀà\»€€‹Çà
à
»^Y€€ù⁄JKàHò[Z[Hõ›»⁄]»⁄\ôH]»ö\ú›Y[Xô\à€›[ôH[àH⁄‹Ÿ[à‹ô\ãà
ã¬à›]X»V‘êSW–î‘◊–Uà€€ú›⁄\à
ö][\÷”PV‘ì”T»
»◊K
ûYX\ú÷”PV‘ì”T»
»◊N» à
›]XŒàHZH\⁄…‹»›X⁄»\»–äH
ã¬à›]X»V‘êSW–î‘◊–Uà[ù⁄[ô”PV‘ì”T»
»◊K‹õ›\ÿ€›[ù”PV‘ì”T»
»◊N»[ùàH» à⁄[ôèHàì”H[ô^»àò[Z[HJò\ŸH[Ÿ[
»JH
ã¬à›]X»V‘êSW–î‘◊–Uà⁄\àò[V”PV‘ì”T»
»◊VÃÃóN¬à›]X»õ€€\ŸY”PV‘ì”T◊N»Y[\Ÿ]
\ŸY⁄^ô[Ÿà\ŸY
N¬à€€ú›[ùXÿŸ\‹€‹ûWÿ€›[ù÷◊HH‹\òY\ŸW‹õ€Wÿ€›[ù

K^‹õ€Wÿ€›[ù

K€X\ùŸö[ô
ïSïS
_N¬à€€ú›⁄\à
ò€€ú›XÿŸ\‹€‹ûW€ò[Y\÷◊HH»îTêQT—HãîVãî”PTïüN¬àõ‹à
[ùHH»XŸY⁄H	âàHŒ»
 ⁄JH¬àYà
XXÿŸ\‹€‹ûWÿ€›[ù÷⁄WJH€€ù[ùYN¬à€úö[ùäò[V€óK⁄^ô[Ÿàò[V€óKâ\◊	YàãXÿŸ\‹€‹ûW€ò[Y\÷⁄WKXÿŸ\‹€‹ûWÿ€›[ù÷⁄WJN¬à€úö[ùä€÷€óK⁄^ô[Ÿà€÷€óKâ\»ãXÿŸ\‹€‹ûW€ò[Y\÷⁄WJN¬à][\÷€óHH€÷€óN¬à›]X»€€ú›⁄\à
ò€€ú›XÿŸ\‹€‹ûWﬁYX\ú÷◊HH»ååçHãåååHãåååHüN¬àYX\ú÷€óHHXÿŸ\‹€‹ûWﬁYX\ú÷⁄WN¬àY[\Ÿ]
	õX÷€óK⁄^ô[ŸàX÷€óJN¬à‹õ›\ÿ€›[ù€óOXXÿŸ\‹€‹ûWÿ€›[ù÷⁄WN»⁄[ô€ä ◊HHLLHN¬àBàõ‹à
[ùHH»H◊‹õ€Wÿ€›[ù»J  H¬àYà
\ŸY⁄WJH€€ù[ùYN¬àõ€S[Ÿ[àHõ€Wÿò\ŸJ◊‹õ€WŸö[V⁄WJN¬àYà

àOHW—P»àOHW‘Sê HOHŸY⁄JH€€ù[ùYN¬à[ù€ùH¬àõ‹à
[ùàHN»à◊‹õ€Wÿ€›[ù	âààOHW’Sí”ì’”é»ä  HYà
]\ŸY⁄óH	âàõ€Wÿò\ŸJ◊‹õ€WŸö[V⁄óJHOHäH€ù
 Œ¬àYà
€ùèHäH¬àõ‹à
[ùàHN»à◊‹õ€Wÿ€›[ù»ä  HYà
õ€Wÿò\ŸJ◊‹õ€WŸö[V⁄óJHOHäH¬à\ŸY⁄óHHùYN¬àBà àîT»””‘àààà
›€ô\â‹»X⁄ N»
åçãLLãLåäHH€›[ù›^\»]H€ô»ò[YH€Y\»
ã¬à€úö[ùäò[V€óK⁄^ô[Ÿàò[V€óKâ\◊	Yàã⁄‹ùŸÿ[YW›ZW€ò[YJS—S“Sëì÷ÿóKõò[YJK€ù
N¬à€úö[ùä€÷€óK⁄^ô[Ÿà€÷€óKâ\»ã⁄‹ùŸÿ[YW›ZW€ò[YJS—S“Sëì÷ÿóKõò[YJJN¬àYà
ôXŸ[ùŸö[VÃJHõ‹à
[ùèZN⁄è◊‹õ€Wÿ€›[ù⁄ä  BàYà
õ€Wÿò\ŸJ◊‹õ€WŸö[V⁄óJOOXà	âà\›ò€\
◊‹õ€WŸö[V⁄óKôXŸ[ùŸö[JJHõ€W‹Ÿ[[é¬à][\÷€óHH€÷€óN»YX\ú÷€óHHS—S“Sëì÷ÿóKûYX\é»⁄[ô€óHHJ[ù
XàHN»‹õ›\ÿ€›[ù€óOX€ù»ä Œ¬àH[ŸH¬àYà
ôXŸ[ùŸö[VÃH	âà\›ò€\
◊‹õ€WŸö[V⁄WKôXŸ[ùŸö[JJHõ€W‹Ÿ[[é¬à€úö[ùä€÷€óK⁄^ô[Ÿà€÷€óKâ\»ã⁄‹ùŸÿ[YW›ZW€ò[YJ◊‹õ€W€ò[YV⁄WJJN¬à][\÷€óHH€÷€óN»YX\ú÷€óHHõ€WﬁYX\ä◊‹õ€WŸö[V⁄WJN»⁄[ô€óHHN»‹õ›\ÿ€›[ù€óOL»ä Œ¬àBàBà à€‹ùõ€\àõ›‹»ûHZ\àö\⁄XõHò[Y\Àõ›ûHHö\ú›ì”Bà
àö[[ò[YH[àXX⁄õ€\ãàŸY\Hõ›…‹»€›[ù[ô\ôŸ]ŸŸ]\ãà
ã¬àYà
◊‹õ€W€‹ô\àèHäH¬àZ[ùç›ÿ€‹ôV”PV‘ì”T»
»◊HHÃN¬àYà
◊‹õ€W€‹ô\àèH Hõ‹à
[ùHH»Hé»
 ⁄JH¬àõ‹à
[ù»H»»◊‹õ€Wÿ€›[ù»
 ⁄ H¬àYà
⁄[ô⁄WHèH»»OH⁄[ô⁄WHà⁄[ô⁄WHHLLõ€Wÿò\ŸJ◊‹õ€WŸö[V⁄◊JHOH
õ€S[Ÿ[
JZ⁄[ô⁄WKLJJH€€ù[ùYN¬àZ[ùç›àH◊‹õ€W€‹ô\àOH»»^W‹ŸX‹ ◊‹õ€WŸö[V⁄◊JHà^YYÿ]
◊‹õ€WŸö[V⁄◊JN¬àYà
◊‹õ€W€‹ô\àOH Hÿ€‹ôV⁄WH
œHé¬à[ŸHYà
ààÿ€‹ôV⁄WJHÿ€‹ôV⁄WHHé¬àBàBàõ‹à
[ùHHN»Hé»
 ⁄JHõ‹à
[ùàHN»àà»KZäH¬à[ù€\H◊‹õ€W€‹ô\àOHàÿ€‹ôV⁄ãLWHOHÿ€‹ôV⁄óBà»›òÿ\ŸX€\
€÷⁄ãLWK€÷⁄óJBààÿ€‹ôV⁄ãLWHàÿ€‹ôV⁄óH»LHàN¬àYà
€\H
HúôXZŒ¬à⁄\à\‹⁄^ô[Ÿà€÷ÃWN»Y[X‹J\€÷⁄óK⁄^ô[Ÿà\
N¬àY[X‹J€÷⁄óK€÷⁄ãLWK⁄^ô[Ÿà\
N»Y[X‹J€÷⁄ãLWK\⁄^ô[Ÿà\
N¬à€€ú›⁄\à
û\àHYX\ú÷⁄óN»YX\ú÷⁄óHHYX\ú÷⁄ãLWN»YX\ú÷⁄ãLWHH\é¬à[ùàH⁄[ô⁄óN»⁄[ô⁄óHH⁄[ô⁄ãLWN»⁄[ô⁄ãLWHHé¬ààH‹õ›\ÿ€›[ù⁄óN»‹õ›\ÿ€›[ù⁄óHH‹õ›\ÿ€›[ù⁄ãLWN»‹õ›\ÿ€›[ù⁄ãLWHHé¬àZ[ùç››àHÿ€‹ôV⁄óN»ÿ€‹ôV⁄óHHÿ€‹ôV⁄ãLWN»ÿ€‹ôV⁄ãLWHH›é¬àBàõ‹à
[ùHH»Hé»
 ⁄JH][\÷⁄WHH€÷⁄WN¬àBàôXŸ[ùŸö[VÃOL¬àYà
õ€W‹Ÿ[èHäHõ€W‹Ÿ[H¬à◊€\›‹öY⁄HYX\úŒ»◊€\›Ÿ‹õ›\ÿ€›[ùY‹õ›\ÿ€›[ù»◊€\›‹õ›‹»HN»◊›Yÿ◊‹⁄[\HHùYN¬à[ùàHù[ó€\›
ŸY⁄H»P◊–—Q“Hà””’TàQ“SS”àààóà””’TàQ–»ã][\Àãõ€W‹Ÿ[
N¬à◊€\›‹öY⁄HïS»◊€\›Ÿ‹õ›\ÿ€›[ùSïS»◊€\›‹õ›‹»H»◊›Yÿ◊‹⁄[\HHò[ŸN¬àYà
à
HúôXZŒ» àŒàòX⁄»»ÿ]Y€‹öY\»
ã¬àõ€W‹Ÿ[Hõ€W‹Ÿ[ÿ÷ÿŸY⁄WHHé¬àYà
⁄[ô‹óHOHLL
H»\òY\ŸW€Y[ùJ
N»€€ù[ùYN»BàYà
⁄[ô‹óHOHLLJH»^€Y[ùJ
N»€€ù[ùYN»BàYà
⁄[ô‹óHOHLLäH»€X\ù€Y[ùJ
N»€€ù[ùYN»BàYà
⁄[ô‹óHèH
H¬àYà
õ€W›[ú›\‹ùY€\Ÿ ◊‹õ€WŸö[V⁄⁄[ô‹óWJJH€€ù[ùYN¬àõ€W‹‹YY€õ›XŸJ◊‹õ€WŸö[V⁄⁄[ô‹óWJN¬àYà
ÿ[YW‹›\ù
◊‹õ€WŸö[V⁄⁄[ô‹óWJJH»ÿ[YW€€‹

N»Yà
◊€›◊Ÿ^]
H›◊ÿò]\ûW‹ÿ‹ôY[ä
N»ÿ[YWÿúõ⁄Ÿ[ó‹ÿ‹ôY[ä
N»Bà]ÿÿX⁄WŸõ‹ôŸ]
◊‹õ€WŸö[V⁄⁄[ô‹óWJN¬àYà
◊‹õ€W€‹ô\àèH H¬à€úö[ùäôXŸ[ùŸö[K⁄^ô[ŸàôXŸ[ùŸö[Kâ\»ã◊‹õ€WŸö[V⁄⁄[ô‹óWJN¬àÿÿ[ó‹õ€\ 
N¬àBà€€ù[ùYN¬àBàõ€S[Ÿ[àH
õ€S[Ÿ[
JZ⁄[ô‹óHHJN» àò[Z[H›Xã[\›à]»ì”\»[àHÿ[YH‹ô\à
ã¬à⁄\à]VÃçN»€úö[ùä]K⁄^ô[Ÿà]Kâ\»	\»ãŸY⁄H»P◊–—Q“HàóàãS—S“Sëì÷ÿóKõò[YJN¬à[ù›Xó‹Ÿ[H¬à⁄\à›Xó‹ôXŸ[ùÃLéHHàé¬à⁄[H
JH¬à›]X»V‘êSW–î‘◊–Uà€€ú›⁄\à
ú⁄V”PV‘ì”T◊K
úﬁV”PV‘ì”T◊N»›]X»V‘êSW–î‘◊–Uà[ù⁄÷”PV‘ì”T◊N»›]X»V‘êSW–î‘◊–Uà\›X»‹”PV‘ì”T◊N»[ù€àH¬à›]X»V‘êSW–î‘◊–Uà⁄\à›€÷”PV‘ì”T◊VŒMóN¬àõ‹à
[ùàH»à◊‹õ€Wÿ€›[ù»ä  BàYà
õ€Wÿò\ŸJ◊‹õ€WŸö[V⁄óJHOHäH¬àYà
›Xó‹ôXŸ[ùÃH	âà\›ò€\
◊‹õ€WŸö[V⁄óK›Xó‹ôXŸ[ù
JH›Xó‹Ÿ[\€é¬à€úö[ùä›€÷‹€óK⁄^ô[Ÿà›€÷‹€óKâ\»ãÿ[YW›ò\öX[ù›ZW€ò[YJ◊‹õ€W€ò[YV⁄óKS—S“Sëì÷ÿóKõò[YJJN¬à⁄V‹€óHH›€÷‹€óN»ﬁV‹€óHHõ€WﬁYX\ä◊‹õ€WŸö[V⁄óJN»⁄÷‹€ä ◊HHé¬àBà›Xó‹ôXŸ[ùÃOL¬àYà
›Xó‹Ÿ[èH€äH›Xó‹Ÿ[H¬à◊€\›‹öY⁄HﬁN»◊€\›‹õ›‹»HN»◊›Yÿ◊‹⁄[\HHùYN¬à[ùHHù[ó€\›
]K⁄K€ã›Xó‹Ÿ[
N¬à◊€\›‹öY⁄HïS»◊€\›‹õ›‹»H»◊›Yÿ◊‹⁄[\HHò[ŸN¬àYà
H
HúôXZŒ» àŒàòX⁄»»H‹\›
ã¬à›Xó‹Ÿ[HN¬àYà
õ€W›[ú›\‹ùY€\Ÿ ◊‹õ€WŸö[V‹⁄÷‹WWJJH€€ù[ùYN¬àõ€W‹‹YY€õ›XŸJ◊‹õ€WŸö[V‹⁄÷‹WWJN¬àYà
ÿ[YW‹›\ù
◊‹õ€WŸö[V‹⁄÷‹WWJJH»ÿ[YW€€‹

N»Yà
◊€›◊Ÿ^]
H›◊ÿò]\ûW‹ÿ‹ôY[ä
N»ÿ[YWÿúõ⁄Ÿ[ó‹ÿ‹ôY[ä
N»Bà]ÿÿX⁄WŸõ‹ôŸ]
◊‹õ€WŸö[V‹⁄÷‹WWJN¬àYà
◊‹õ€W€‹ô\àèH H¬à€úö[ùä›Xó‹ôXŸ[ù⁄^ô[Ÿà›Xó‹ôXŸ[ùâ\»ã◊‹õ€WŸö[V‹⁄÷‹WWJN¬à€úö[ùäôXŸ[ùŸö[K⁄^ô[ŸàôXŸ[ùŸö[Kâ\»ã◊‹õ€WŸö[V‹⁄÷‹WWJN¬àÿÿ[ó‹õ€\ 
N¬àBàBàBàBüBÇã àKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKKH
ã¬Çà⁄Yà–ëSê“à⁄[ò€YHô\‹ÿ‹KöÇà⁄[ò€YHû[úÿW‹\ôõ[€óÿXÿŸ\‹ÀöÇà⁄[ò€YHû[úÿKﬁ‹\ôóÿ€€ú›ÀöÇú›]X»Z[ùÃó›õùäZ[ùÃó›€€ú›õ⁄Y
ú⁄^ôW›äBû¬à€€ú›Z[ù›
òàH¬àõ‹à
⁄^ôW›HH»Hé»J  HH
àñ⁄WJH
àMçÕÕÕåN]N¬àô]\õà¬üBú›]X»Z[ùç›◊ÿô[ò⁄ÿﬁX€\»HëSê“–÷P”TŒ¬ú›]X»Z[ùÃó›◊ÿõ◊⁄]÷ÃLéN» àSTåçãLLKLåNà›Y\›»ÿ[\\»\àç–àì”Hõÿ⁄»
ã¬ú›]X»õ⁄Yõ◊‹◊⁄€⁄ Z[ùÃó› Bû¬àZ[ùÃó›»H»H◊Ÿ[]KOô]ãúõ€Wÿò\ŸN¬àYà
»◊Ÿ[]KOô]ãúõ€W‹⁄^ôJH◊ÿõ◊⁄]÷€»èàMóJ Œ¬üBú›]X»[ù◊ÿô[ò⁄‹‹ò[K◊ÿô[ò⁄Ÿ[\¬ú›]X»õ⁄Yô[ò⁄‹õ€J[ùY[ùW€[ŸJBû¬àYà
õ€W⁄[ôõ ◊‹õ€WŸö[V⁄YJKOôò[Z[HOH
Hô]\õé¬à⁄\à]ÃMåN¬àõ€W‹]
]⁄^ô[Ÿà]◊‹õ€WŸö[V⁄YJN¬àõ€WŸ\‹^W€ò[YJ◊‹õ€WŸö[V⁄YK◊€ÿY[ô◊€ò[YK⁄^ô[Ÿà◊€ÿY[ô◊€ò[YJN¬à◊Ÿ[]HH◊Ÿ[]WÿùYé¬àY[\Ÿ]
◊Ÿ[]K⁄^ô[Ÿä[]JJN¬àõ€W‹õŸö[J◊‹õ€WŸö[V⁄YK	ú◊Ÿ[]KOô]äN¬àõ€€[N¬àZ[ù›
úõ€HHÿY‹õ€W‹›‹òYŸJ]◊‹õ€WŸö[V⁄YK◊Ÿ[]KOô]ãúõ€W‹⁄^ôK	õ[JN¬àYà
\õ€JH»T‘”—’ QÀêëSê“àì”HÿYòZ[YäN»◊Ÿ[]HHïS»ô]\õé»BàY[\Ÿ]
◊Ÿ‹ò[K‘êSW’»
à‘êSW“
à⁄^ô[ŸäZ[ùMó›
JN¬à◊⁄[ö]
◊Ÿ[]Kõ€K◊Ÿ‹ò[K◊€›õ‹€€’ì‘”’ N¬àõ€Wÿ\W€X\
◊Ÿ[]JN¬à›]X»Z[ù›
ò€‹Y\÷ÃLéN¬àYà
◊ÿô[ò⁄‹‹ò[JH» à€‹HH[‹›\ŸY€ŸHõÿ⁄‹»»‘êSH
ã¬àõ€€\ŸYÃLéHH»N¬àõ‹à
[ùàH»à»ä  H¬à[ùô\›HLN¬àõ‹à
[ùàH»àLé»ä  HYà
]\ŸYÿóH	âà◊ÿõ◊⁄]÷ÿóH	âà
ô\›◊ÿõ◊⁄]÷ÿóHà◊ÿõ◊⁄]÷ÿô\›JJHô\›Hé¬àYà
ô\›\◊Ÿ[]KOúõ€W‹‹ò÷ÿô\›JHúôXZŒ¬à\ŸYÿô\›HHùYN¬àYà
X€‹Y\÷ÿô\›JH€‹Y\÷ÿô\›HHX\ÿÿ\◊€X[ÿ çMLÕãPS–◊––T‘‘TêSJN¬àYà
X€‹Y\÷ÿô\›JHúôXZŒ¬àY[X‹J€‹Y\÷ÿô\›K◊Ÿ[]KOúõ€W‹‹ò÷ÿô\›KçMLÕäN¬àT‘”—“JQÀêëSê“ì»õÿ⁄»	Y
	[Hÿ[\\ HOà‘êSHãô\›
[ú⁄Y€ôY€ô \◊ÿõ◊⁄]÷ÿô\›JN¬à◊Ÿ[]KOúõ€W‹‹ò÷ÿô\›HH€‹Y\÷ÿô\›N»◊Ÿ[]KOúõ€Wÿõ÷ÿô\›HH€‹Y\÷ÿô\›N¬àBàõ‹à
Z[ùÃó›àH»àLé»ä  H◊ÿõ◊›\]J◊Ÿ[]KäN¬à◊Ÿ[]KOú»HY[W‹ôXYÃä◊Ÿ[]K◊Ÿ[]KOùúäN¬àBàY[\Ÿ]
	ù◊‹õŸã⁄^ô[Ÿà◊‹õŸäN¬à[ùÿ]ôY⁄HH◊⁄W€[ŸN¬à◊⁄W€[ŸHHW€[ŸN¬àY[\Ÿ]
	ù◊⁄K⁄^ô[Ÿà◊⁄JN¬à»^\õàZ[ùÃó›◊‹õ€W‹ôXYŒ»◊‹õ€W‹ôXY»H»BàZ[ùç›‹›H¬à⁄[H
◊Ÿ[]KOòﬁX€\»◊ÿô[ò⁄ÿﬁX€\»	âà\◊Ÿ[]KOú›‹Y
H¬àZ[ùÃó›H\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

N¬à◊‹ù[ä◊Ÿ[]K◊Ÿ[]KOòﬁX€\»
»å
N¬à‹›
œH\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

HH¬àYà

◊Ÿ[]KOòﬁX€\»»å
H	HLOH
Hï\⁄—[^JJN» à]HYH\⁄»ù[à
ÿ]⁄Ÿ H
ã¬àBàZ[ùç›]ÿZŸHH◊Ÿ[]KOòﬁX€\»H◊‹õŸãö[ÿﬁX»H◊‹õŸãöYWÿﬁXŒ¬àYà
◊ÿô[ò⁄Ÿ[\
H» àH[ô⁄[ôI‹»êSH€ŸKõ‹à\ÿ\‹Ÿ[XõH
åçãLLKLåJH
ã¬àö[ùäëSTì”H	\◊àã◊‹õ€WŸö[V⁄YJN¬àõ‹à
Z[ùÃó›HHÃ»Hå»H
œHÃäH¬àö[ùäê”—H	Lõàã
[ú⁄Y€ôY€ô XJN¬àõ‹à
Z[ùÃó›àH»àÃé»à
œHäHö[ùäà	LãY[W‹ôXYMä◊Ÿ[]KH
»äJN¬àö[ùäóàäN¬àYà

H	àôäHOHL
Hï\⁄—[^JT◊’◊’P“‘ L
JN¬àBàBàYà
◊⁄Kö‹›äBàT‘”—“JQÀêëSê“‘	\ŒàŸ]\^[	KåâIHŸàT‘[YK	KåâIHŸà^X›]Y›Y\›ﬁX€\À	KåYàT‘Ÿ›Y\›ﬁX€Hô\›	KåYà›ô\ò[	KåYàãà◊‹õ€WŸö[V⁄YKLå
à
›XõJ]◊⁄Kö‹›à»
›XõJZ‹›Lå
à
›XõJ]◊⁄Kô›Y\›à»
›XõJX]ÿZŸKà
›XõJ]◊⁄Kö‹›à»
›XõJJ◊⁄Kô›Y\›à»◊⁄Kô›Y\›ààJKà
›XõJJ‹›H◊⁄Kö‹›äH»
›XõJJ]ÿZŸHà◊⁄Kô›Y\›à»]ÿZŸHH◊⁄Kô›Y\›ààJK
›XõJZ‹›»
›XõJX]ÿZŸJN¬à»^\õàZ[ùÃó›◊‹õ€W‹ôXYŒ»T‘”—“JQÀêëSê“ì”H	\Œà	KåYàì”HôXY»\àL^X›]Y›Y\›ﬁX€\»ã◊‹õ€WŸö[V⁄YKLå
à◊‹õ€W‹ôXY»»]ÿZŸJN»◊‹õ€W‹ôXY»H»BàT‘”—“JQÀêëSê“”’»	\»\àL^X›]Y›Y\›ﬁX€\ŒàY[W‹ô	KåYàY[W›‹à	KåYà[◊‹ô	KåYà[◊›‹à	KåYàô]⁄⁄[à	KåôàX⁄»	Kåôà^X◊ÿÿ[»	KåôàŸ›‹ö]\»	KåYàX⁄»‹›	[HﬁX»ãà◊‹õ€WŸö[V⁄YKLå
à◊‹õŸãõY[W‹ô»]ÿZŸKLå
à◊‹õŸãõY[W›‹à»]ÿZŸKLå
à◊‹õŸãö[◊‹ô»]ÿZŸKàLå
à◊‹õŸãö[◊›‹à»]ÿZŸKLå
à◊‹õŸãôô]⁄⁄[à»]ÿZŸKLå
à◊‹õŸãùX⁄»»]ÿZŸKàLå
à◊‹õŸãô^X◊ÿÿ[»»]ÿZŸKLå
à
›XõJ\◊Ÿ[]KOõŸ›‹ö]\»»]ÿZŸK
[ú⁄Y€ôY€ô»€ô ]◊‹õŸãùX⁄◊⁄‹›ÿﬁX N¬à à\ôÿ\ôH€›[ù\ú»›ô\àHù\ù\àSHﬁX€\Œà⁄]HT‘‹[ô»]»[ú›ùX›[€ú»€à
ã¬à¬à›]X»€€ú››ùX›»€€ú›⁄\à
õé»[ùŸ[X\⁄Œ»H]ñ◊HH¬à»ö[ú›ú»ãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó–SK»òﬁX€\»ãTëó–”ï–÷P”TÀHKà»öûãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó“ñK»öàãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó“àKà»òúàZŸ[àãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó–îêSê“’R—SàK»òúàõ›ãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó–îêSê“”ì’’R—SàKà»õÿY»ãTëó–”ï—”–Q’LKàK»ú›‹ô\»ãTëó–”ï—‘’‘ëW’LKàKà»òùXòõ\»ãTëó–”ï–ïPêìTÀTëó”PT“◊–ïPêìT◊–SK»òÿ[»ãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó––STëó”PT“◊“Sî”ó––SKàN¬à⁄\à[ôVÃÃN»[ùàH¬àõ‹à
[ùHH»H
[ù
J⁄^ô[Ÿà]à»⁄^ô[Ÿà]ñÃJN»H
œHäH¬à[úÿW‹\ôõ[€ó‹›‹

N¬à[úÿW‹\ôõ[€ó⁄[ö]
]ñ⁄WKúŸ[]ñ⁄WKõX\⁄ÀLJN¬à[úÿW‹\ôõ[€ó⁄[ö]
K]ñ⁄H
»WKúŸ[]ñ⁄H
»WKõX\⁄ÀLJN¬à[úÿW‹\ôõ[€ó‹ô\Ÿ]

N»[úÿW‹\ôõ[€ó‹ô\Ÿ]
JN¬àZ[ùç›ÃH◊Ÿ[]KOòﬁX€\ÀåH◊‹õŸãö[ÿﬁX»
»◊‹õŸãöYWÿﬁXŒ¬à‹ùT–PìW“SïTîïT 
N¬à[úÿW‹\ôõ[€ó‹›\ù

N¬à◊‹ù[ä◊Ÿ[]K◊Ÿ[]KOòﬁX€\»
»å
N¬à[úÿW‹\ôõ[€ó‹›‹

N¬à‹ùSêPìW“SïTîïT 
N¬à›XõH]»H
›XõJJ
◊Ÿ[]KOòﬁX€\»HÃ
HH
◊‹õŸãö[ÿﬁX»
»◊‹õŸãöYWÿﬁX»Hå
JN¬àYà
]»JH]»HN¬àà
œH€úö[ùä[ôH
»ã⁄^ô[Ÿà[ôHHãâ\»	KåYã	\»	KåYé»ã]ñ⁄WKõã[úÿW‹\ôõ[€ó›ò[YJ
H»]Àà]ñ⁄H
»WKõã[úÿW‹\ôõ[€ó›ò[YJJH»] N¬àï\⁄—[^JT◊’◊’P“‘ å
JN¬àBàï\⁄—[^JT◊’◊’P“‘ å
JN¬àö[ùäêëSê“RV	\◊àã[ôJN¬àôõ\⁄
››]
N¬àï\⁄—[^JT◊’◊’P“‘ å
JN¬àBàZ[ùÃó›HåMçåLÕåçå]N¬àHõùä◊Ÿ[]KOúã⁄^ô[Ÿà◊Ÿ[]KOúäN»Hõùä	ú◊Ÿ[]KOúÀ
N»Hõùä	ú◊Ÿ[]KOú‹
N¬àHõùä◊Ÿ[]KOòLò[K⁄^ô[Ÿà◊Ÿ[]KOòLò[JN»Hõùä◊Ÿ[]KOö]úò[K⁄^ô[Ÿà◊Ÿ[]KOö]úò[JN¬àHõùä◊Ÿ[]KOô›ò[K⁄^ô[Ÿà◊Ÿ[]KOô›ò[JN»Hõùä◊Ÿ‹ò[K‘êSW’»
à‘êSW“
àäN¬àT‘”—“JQÀêëSê“	\Œà	KåYàT‘ﬁX€\»\à^X›]Y›Y\›ﬁX€K	KåYà\à›Y\›ﬁX€H›ô\ò[
	Kåôà»õ‹à	[HﬁX€\À	[H^X›]Y
H›]H	L»	Lõ	\»ãà◊‹õ€WŸö[V⁄YK]ÿZŸH»
›XõJZ‹›»]ÿZŸHà
›XõJZ‹›»
›XõJ\◊Ÿ[]KOòﬁX€\À‹›»çMã
[ú⁄Y€ôY€ô»€ô \◊Ÿ[]KOòﬁX€\Àà
[ú⁄Y€ôY€ô»€ô X]ÿZŸK
[ú⁄Y€ôY€ô Z
[ú⁄Y€ôY€ô \◊Ÿ[]KOúÀ◊Ÿ[]KOú›‹Y»à’‘QàààäN¬àõ‹à
[ùàH»àé»ä  H¬àZ[ùÃó›K]ôKÿ[ù¬à[ù»H◊⁄W‹⁄Y◊ŸXùY ◊Ÿ[]Kã	òK	ö]ôK	ùÿ[ù
N¬àö[ùäêëSê““Q»[ô⁄[ôLñ…YNà	\◊àãã»»õX]⁄àààäN¬àYà
»èH
Hö[ùäêëSê““Q»ö\ú›Yôô\ô[òŸH]	LõàêSH	L^X›Y	L
[ô^	Y
Wàãà
[ú⁄Y€ôY€ô XK
[ú⁄Y€ôY€ô Z]ôK
[ú⁄Y€ôY€ô ]ÿ[ù N¬àBàö[ùäêëSê“H	\»[ŸH	Yàÿ[»	[Kò]]ôH	[KòZ[Y	[Hô\öYûNàô\›[»	[H⁄»»	[H‹õ€ôÀﬁX€\»	[H⁄»»	[HŸôà
›[HYôà	[
Wàãà◊‹õ€WŸö[V⁄YKW€[ŸK
[ú⁄Y€ôY€ô ]◊⁄Kòÿ[À
[ú⁄Y€ôY€ô ]◊⁄Kô€ôK
[ú⁄Y€ôY€ô ]◊⁄KòòZ[à
[ú⁄Y€ôY€ô ]◊⁄KõX]⁄
[ú⁄Y€ôY€ô ]◊⁄KõZ\€X]⁄
[ú⁄Y€ôY€ô ]◊⁄KòﬁX◊€X]⁄à
[ú⁄Y€ôY€ô ]◊⁄KòﬁX◊€Z\€X]⁄
€ô ]◊⁄KòﬁX◊ŸYôó‹›[JN¬àö[ùäêëSê“HŸôàûHMçà	[H
›[H	[ÿ[\\»	[	[	[	[	[	[	[	[
KŸôàûH[‹ôNà	[Wàãà
[ú⁄Y€ôY€ô ]◊⁄Kú€X[€Ÿôã
€ô ]◊⁄Kú€X[‹›[K
€ô ]◊⁄Kúÿ[\WŸYôñÃK
€ô ]◊⁄Kúÿ[\WŸYôñÃWKà
€ô ]◊⁄Kúÿ[\WŸYôñÃóK
€ô ]◊⁄Kúÿ[\WŸYôñÃ◊K
€ô ]◊⁄Kúÿ[\WŸYôñÕK
€ô ]◊⁄Kúÿ[\WŸYôñÕWKà
€ô ]◊⁄Kúÿ[\WŸYôñÕóK
€ô ]◊⁄Kúÿ[\WŸYôñÕ◊K
[ú⁄Y€ôY€ô ]◊⁄KòöY◊€ŸôäN¬àôõ\⁄
››]
N¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬à◊⁄W€[ŸHHÿ]ôY⁄N¬àYà
◊‹õ€W⁄[ó‹›‹ôJH»◊‹õ€W⁄[ó‹›‹ôHHò[ŸN»õ€W‹ò[WŸúôYJ
N»H[ŸHYà
[JH»\‹‹\ù][€ó€][õX\
◊€[X\⁄[ôJN»H[ŸHúôYJõ€JN¬à◊Ÿ[]HHïS¬üBã àŸ[ã]\›Ÿàÿ]ö[ôŒàù[ãÿ]ôH»—ù[à€à
ö[ôŸ\úö[ùJN»úô\⁄[][]‹ãÿYHö[Kù[àHÿ[YBà
àﬁX€\»
ö[ôŸ\úö[ùäKàHOHàYX[ú»Hÿ]ôHÿ\\ô\»]ô\û][ô»Hÿ[YHôYYÀà
ã¬ú›]X»Z[ùÃó››]WŸú
õ⁄Y
Bû¬àZ[ùÃó›HåMçåLÕåçå]N¬àHõùä◊Ÿ[]KOúã⁄^ô[Ÿà◊Ÿ[]KOúäN»Hõùä	ú◊Ÿ[]KOúÀ
N»Hõùä	ú◊Ÿ[]KOú‹
N¬àHõùä	ú◊Ÿ[]KOòﬁX€\À
N¬àHõùä◊Ÿ[]KOòLò[K⁄^ô[Ÿà◊Ÿ[]KOòLò[JN»Hõùä◊Ÿ[]KOö]úò[K⁄^ô[Ÿà◊Ÿ[]KOö]úò[JN¬àHõùä◊Ÿ[]KOô›ò[K⁄^ô[Ÿà◊Ÿ[]KOô›ò[JN»Hõùä◊Ÿ[]KOö[‹ò[K⁄^ô[Ÿà◊Ÿ[]KOö[‹ò[JN¬àHõùä◊Ÿ‹ò[K‘êSW’»
à‘êSW“
àäN»Hõùä◊€›õ‹€€–UëW‘””–ñUT N¬àô]\õà¬üBú›]X»õ⁄Yù[ó› Z[ùç› H»⁄[H
◊Ÿ[]KOòﬁX€\»»	âà\◊Ÿ[]KOú›‹Y
H◊‹ù[ä◊Ÿ[]K◊Ÿ[]KOòﬁX€\»
»å
N»Bú›]X»õ⁄Yÿ]ôW‹Ÿ[ù\›
[ùY
Bû¬à⁄\à]ÃMåN¬àõ€W‹]
]⁄^ô[Ÿà]◊‹õ€WŸö[V⁄YJN¬àõ€€[N¬à◊Ÿ[]HH◊Ÿ[]WÿùYé»Y[\Ÿ]
◊Ÿ[]K⁄^ô[Ÿä[]JJN¬à◊‹õŸö[W‹\◊ÿ€€‹ä	ú◊Ÿ[]KOô]äN¬àZ[ù›
úõ€HHÿY‹õ€W‹›‹òYŸJ]◊‹õ€WŸö[V⁄YK◊Ÿ[]KOô]ãúõ€W‹⁄^ôK	õ[JN¬àYà
\õ€JH»◊Ÿ[]HHïS»ô]\õé»Bà[ùÿ]ôY⁄HH◊⁄W€[ŸN»◊⁄W€[ŸHH» àù[H]\õZ[ö\›X»õ‹àH€€\\ö\€€à
ã¬àY[\Ÿ]
◊Ÿ‹ò[K–UëW—‘êSW–ñUT N»Y[\Ÿ]
◊€›õ‹€€–UëW‘””–ñUT N¬à◊⁄[ö]
◊Ÿ[]Kõ€K◊Ÿ‹ò[K◊€›õ‹€€’ì‘”’ N¬àõ€Wÿ\W€X\
◊Ÿ[]JN¬àù[ó› 
N¬à€ò\ÿÿ\\ôJ
N¬àõ€€‹õ›HHÿ]ôW›‹ö]W‹€ò\
úŸ[ù\›òö[àäN¬àZ[ùç›ÃH◊Ÿ[]KOòﬁX€\Œ¬àù[ó› Ã
»å
N¬àZ[ùÃó›HH›]WŸú

N¬ÇàY[\Ÿ]
◊Ÿ[]K⁄^ô[Ÿä[]JJN»◊‹õŸö[W‹\◊ÿ€€‹ä	ú◊Ÿ[]KOô]äN¬àY[\Ÿ]
◊Ÿ‹ò[K–UëW—‘êSW–ñUT N»Y[\Ÿ]
◊€›õ‹€€–UëW‘””–ñUT N¬à◊⁄[ö]
◊Ÿ[]Kõ€K◊Ÿ‹ò[K◊€›õ‹€€’ì‘”’ N¬àõ€Wÿ\W€X\
◊Ÿ[]JN¬àõ€€ÿYYHÿ]ôW€ÿY
úŸ[ù\›òö[àã◊Ÿ[]JN¬àù[ó› Ã
»å
N¬àZ[ùÃó›àH›]WŸú

N¬àö[ùäî–UëUT’‹õ›H	YÿYY	Y€€ù[ùYY	Lô\›‹ôY	L	\◊àã‹õ›KÿYYà
[ú⁄Y€ôY€ô XK
[ú⁄Y€ôY€ô Xã
‹õ›H	âàÿYY	âàHOHäH»îT‘»ààëêRSäN¬àôõ\⁄
››]
N¬à[õ[ö ã‹Ÿÿ\ô‹õ€\À‹Ÿ[ù\›úÿ]àäN¬à◊⁄W€[ŸHHÿ]ôY⁄N¬àúôYJõ€JN¬à◊Ÿ[]HHïS¬üBÇã àô[ò⁄X\ö»\»€€‹ã[ô⁄X⁄]ô\àPàì”H\»[ôXYH[àHõ\⁄ÿX⁄H
õ»€›»ôKX€‹JKà
ã¬ú›]X»õ⁄Yù[óÿô[ò⁄
õ⁄Y
Bû¬àÿÿ[ó‹õ€\ 
N¬à àåçãLLKLåNà[ô⁄[ôHåà
Q	‹ Húõ€H›Ÿ\ã[€ã‹›⁄X⁄‹»Ÿôà
]\õZ[ö\›X»ö[ôŸ\úö[ù
H
ã¬à◊ÿô[ò⁄ÿﬁX€\»HåS¬à◊⁄W‹‹›€€àH¬àõ‹à
[ùHH»H◊‹õ€Wÿ€›[ù»J  H¬àYà
õ€W⁄[ôõ ◊‹õ€WŸö[V⁄WJKOõHOHWÕT
H» àåçãLLKLåéàJ»[ô⁄[ôH»Ÿ]\^[àô\öYûK[àK–à
ã¬àT‘”—“JQÀêëSê“–T—HJ»ô\öYûHäN»ô[ò⁄‹õ€JKäN¬àT‘”—“JQÀêëSê“–T—HJ»ò]]ôHäN»ô[ò⁄‹õ€JKJN¬àT‘”—“JQÀêëSê“–T—HJ»[ù\úô]YäN»ô[ò⁄‹õ€JK
N¬àBàYà
õ€W⁄[ôõ ◊‹õ€WŸö[V⁄WJKOõHOHW“Qõ€W⁄[ôõ ◊‹õ€WŸö[V⁄WJKOõHOHW‘ H¬à^\õà[ù◊⁄YW‹⁄⁄\¬à◊⁄WŸò]◊€€àHN»◊⁄WŸò]Ãó‹ù[ú»H»ô[ò⁄‹õ€JKJN¬àT‘”—“JQÀêëSê“êUÃà€éàò]]ôH€‹[ùöY\»	[Hã
[ú⁄Y€ôY€ô ]◊⁄WŸò]Ãó‹ù[ú N¬à◊⁄WŸò]◊€€àH»◊⁄WŸò]Ãó‹ù[ú»H»ô[ò⁄‹õ€JKJN¬àT‘”—“JQÀêëSê“êUÃàŸôéàò]]ôH€‹[ùöY\»	[Hã
[ú⁄Y€ôY€ô ]◊⁄WŸò]Ãó‹ù[ú N¬à◊⁄WŸò]◊€€àHN¬àBàBà◊⁄W‹‹›€€àHN¬à◊ÿô[ò⁄ÿﬁX€\»HëSê“–÷P”TŒ¬àô]\õé¬àõ‹à
[ùHH»H◊‹õ€Wÿ€›[ù»J  HYà
õ€W⁄\◊‹\ ◊‹õ€WŸö[V⁄WJJH¬à àò]]ôHò]À]⁄[ô›»⁄X⁄ŒàHÿ[YHù[à⁄]]€à[ôŸôà]\›⁄]ôHHÿ[YH›]Hö[ôŸ\úö[ù
ã¬à◊⁄W‹‹›€€àH¬à◊⁄WŸò]◊€€àHN»◊⁄WŸò]◊‹ù[ú»H»ô[ò⁄‹õ€JKëSê““W”S—JN¬àT‘”—“JQÀêëSê“êU»€éàò]]ôHò]»[ùöY\»	[Hã
[ú⁄Y€ôY€ô ]◊⁄WŸò]◊‹ù[ú N¬à◊⁄WŸò]◊€€àH»◊⁄WŸò]◊‹ù[ú»H»ô[ò⁄‹õ€JKëSê““W”S—JN¬àT‘”—“JQÀêëSê“êU»Ÿôéàò]]ôHò]»[ùöY\»	[Hã
[ú⁄Y€ôY€ô ]◊⁄WŸò]◊‹ù[ú N¬à◊⁄WŸò]◊€€àHN»◊⁄W‹‹›€€àHN¬àúôXZŒ»Bàô]\õé¬à⁄\àÿX⁄YÃLéHHàé¬àùú◊⁄[ôW›ùúŒ¬àYà
ùú◊€‹[äù[XWÿÿX⁄Hãïî◊‘ëPQ”ìK	õùú HOHT‘”“ H¬à⁄^ôW›[àH⁄^ô[ŸàÿX⁄Y¬àYà
ùú◊ŸŸ]‹›äùúÀúõ€W€ò[YHãÿX⁄Y	õ[äHOHT‘”“ HÿX⁄YÃHH¬àùú◊ÿ€‹ŸJùú N¬àBàõ‹à
[ùHH»H◊‹õ€Wÿ€›[ù»J  BàYà
ÿX⁄YÃH	âà›ò€\
◊‹õ€WŸö[V⁄WKÿX⁄Y
HOH
H»ô[ò⁄‹õ€JKëSê““W”S—WŒPäN»úôXZŒ»BüBàŸ[ôYÇÇà⁄Yà’NëSê“à⁄YõôYàN–ëSê“—ST–UÇàŸYö[ôHN–ëSê“—ST–UààŸ[ôYÇà⁄YõôYàN–ëSê“”QSïBàŸYö[ôHN–ëSê“”QSïH àNàHY[ùHÿŸ[ôH[ú›XYŸàHò[ô€K\ô\‹»ô\^H
ã¬àŸ[ôYÇà⁄[ò€YHùNÿô[ò⁄öÇà⁄[ò€YHû[úÿW‹\ôõ[€óÿXÿŸ\‹ÀöÇà⁄[ò€YHû[úÿKﬁ‹\ôóÿ€€ú›ÀöÇà⁄YõôYàN–ëSê“‘—T‘“S”ÇàŸYö[ôHN–ëSê“‘—T‘“S”àH àNàô\^H—ã‹€ò\À›N‹Ÿ\‹⁄[€ãäà
H›€ô\â‹»ôX€‹ôYŸ\‹⁄[€äH⁄[à]\»\ôH
ã¬àŸ[ôYÇú›]X»Z[ùÃó›Ÿ\‹◊⁄\⁄
õ⁄Y
H»Z[ùÃó›HåMçåLÕåçå]N»^\õàZ[ù›
ùN‹‹ò[N»õ‹à
Z[ùÃó›HH»HåN»J  HH
àN‹‹ò[V⁄WJH
àMçÕÕÕåN]N»ô]\õà»Bã àåçãLLãLŒàô\^HH›€ô\â‹»ôX€‹ôYŸ\‹⁄[€à
ŸYHNôX◊›‹ö]JNà\‹»Hò[ú€]‹àŸôà»å»
ö[ôŸ\úö[ù
Kà
à\‹»àò[ú€]‹à€à»H[ôàT‘[YH\àŸX€€ôŸàÿ[YH[ô›»ò\àôZ[ôH]öXŸH€›[ò[
H[][]‹Çà
àŸ]»éIHŸàHT‘\ôN»Hô\›\»Hÿ‹ôY[ã€›[ôY[ù\ H
ã¬ú›]X»õ€€N‹Ÿ\‹⁄[€óÿô[ò⁄
õ⁄Y
Bû¬àíSH
ôàHõ‹[äã‹Ÿÿ\ô‹€ò\À›N‹Ÿ\‹⁄[€ãùãúàäN¬àYà
YäHô]\õàò[ŸN¬à⁄\àõ€VŒMóHHàé»[ù»HôHH¬àYà
úÿÿ[ôäãúõ€H	NM\»ÿ]ôH	Y]ô[ù»	Yãõ€K	öÀ	õôJHOH»ôHH
H»ò€‹ŸJäN»ô]\õàò[ŸN»BàNôX◊›
ô]àHX\ÿÿ\◊€X[ÿ 
⁄^ôW›
[ôH
à⁄^ô[Ÿà
ô]ãPS–◊––T‘‘TêSJN¬à[ùàH»[ú⁄Y€ôY€ô»€ô»\Œ»[ú⁄Y€ôYKŒ¬à à^SYY]»]ô[ù»
X\⁄»çMHH€€õôX›ÀçMHHY\‹ÿYŸNà»û]\À[ô^[ù»õJH
ã¬à›]X»NôXÿó›
òõN»›]X»[ùõ[é»Yà
XõJHõHHX\ÿÿ\◊€X[ÿ NëP–ó”PV
à⁄^ô[ŸäNôXÿó›
KPS–◊––T‘‘TêSJN»õ[àH¬à⁄[H
]à	âààôH	âàúÿÿ[ôäãâ[H	]H	]Hã	ù\À	õK	ö HOH H¬àYà
HèHçLà	âàHHçM
H»⁄\àÃLÃHHàé»Yà
úÿÿ[ôäãâLLé\»ã
HOHHXõHõ[àèHNëP–ó”PV»àåäH€€ù[ùYN¬àNôXÿó›
úàH	òõVÿõ[óN»ãOõàH
Z[ù›
ZŒ»õ‹à
[ú⁄Y€ôYHH»HŒ»J  H»[ú⁄Y€ôYàH»‹ÿÿ[ôä
»à
àKâLûã	ùäN»ãOô‹WHH
Z[ù›
]é»Bà»H
[ú⁄Y€ôY
Xõ[ä Œ»Bà]ñ€óKù\»H\Œ»]ñ€óKõX\⁄»H
Z[ù›
[N»]ñ€óKö»H
Z[ù›
ZŒ»ä Œ»Bàò€‹ŸJäN¬àYà
õ[äHT‘”—“JQÀïN—T‘Œà	Y^SYY]»Y\‹ÿYŸ\»[àHŸ\‹⁄[€àãõ[äN¬àYà
[äH»úôYJ]äN»ô]\õàò[ŸN»Bà⁄\àúÃMåN»õ€W‹]
ú⁄^ô[Ÿàúõ€JN¬à›ùX››]›¬àYà
›]
ú	ú›
HOH\õ€W‹›‹ôW€ÿY
úõ€K
⁄^ôW›
\›ú›‹⁄^ôJJH»T‘”——JQÀïN—T‘Œàõ»	\»ãú
N»úôYJ]äN»ô]\õàùYN»Bà›]X»€€ú›Z[ù›
òõ÷ÃLéN¬àõ‹à
Z[ùÃó›àH»àLé»ä  Bàõ÷ÿóHHõ€W‹ò[Wÿõÿ⁄ äH»õ€W‹ò[Wÿõÿ⁄ äHà◊‹õ€W€X\ÿóH◊‹ú◊€òõ»»◊‹ú◊ÿò\ŸH
»
⁄^ôW›
\◊‹õ€W€X\ÿóH
àî◊–ì»àïS¬à◊ﬁû‹ô\Ÿ\ùôHHà
àLç» à
ô[ò⁄à\›H^òHYXŸ\Œ»õ›[ô»[ŸHôYY»HY[[‹ûH\ôJH
ã¬àZ[ùç›[ô›\»H
]ñ€àHWKù\»
»ÃJH»LH
àLH
»LKúH[ô›\»åH»[ô›\»àåN¬àT‘”—“JQÀïN—T‘»	\À	\À	Y⁄[ôŸ\À	[H»Ÿàÿ[YHãõ€K»»ôúõ€HHôX€‹ôYÿ]ôHààôúõ€H›Ÿ\ã[€àãã
[ú⁄Y€ôY€ô»€ô J[ô›\»»LJJN¬àZ[ùMó›
úX»HX\ÿÿ\◊€X[ÿ Lé
àLé
àãPS–◊––T‘‘TêSJN¬àZ[ùÃó›úÕHH»N» à
úÃóNà⁄]›]HY[[»HYH[Z[ô»Yôô\úÀõ›€€\\ôY
H
ã¬à›]X»€€ú›Z[ùÃó›’÷ÕHH»çççMãLçN¬àõ‹à
[ù\‹»H»\‹»é»\‹   H¬àõ⁄YNﬁö]‹Ÿ]⁄›
Z[ùÃó›
N»Nﬁö]‹Ÿ]⁄›
ç
N¬à»^\õà[ùN€Y[[◊€Ÿôé»N€Y[[◊€ŸôàH\‹»OHé»H à
\‹»Œàò[ú€]‹à€ã€[ô»Y[[»ŸôäH
ã¬à^\õà[ùNﬁö]€€é»õ⁄YNﬁö]‹ô\Ÿ]
õ⁄Y
KNﬁö]ŸúôYJõ⁄Y
KNﬁö]‹Ÿ]ÿÿX⁄Jõ⁄Y
ãZ[ùÃó›
N¬à^\õàZ[ùÃó›Nﬁóÿõÿ⁄‹ÀNﬁóŸõ\⁄\Œ¬àNﬁö]ŸúôYJ
N»Nﬁö]‹Ÿ]ÿÿX⁄J◊Ÿ[]WÿùYã⁄^ô[Ÿä[]JJN»NŸ^òWÿÿX⁄J
N¬àNﬁö]€€àH\‹»à»Nﬁö]‹ô\Ÿ]

N¬àYà
]N◊€‹[äõÀïS
JH»T‘”——JQÀïN—T‘Œà‹[àòZ[YäN»úôXZŒ»BàYà
»	âà]N◊€ÿY
ã‹Ÿÿ\ô‹€ò\À›N‹Ÿ\‹⁄[€ãúÿ]àäJHT‘”——JQÀïN—T‘Œàÿ]ôHì’ÿYYäN¬àN◊‹Ÿ]ÿ‹W⁄ 
N»N◊‹Ÿ]Ÿò]◊€[ŸJ◊Ÿò]◊€[ŸJN¬à⁄YôYàN’ó‘’U¬à»õ⁄YN›ú◊‹ô\Ÿ]
õ⁄Y
N»N›ú◊‹ô\Ÿ]

N»BàŸ[ôYÇàZ[ùç››‹H\‹»OH»úà[ô›\Œ» à
\‹»»H\‹»à⁄]›]HY[[ H
ã¬à[ùZHH»›XõHY»HY€X^ÿ[H»[ùôZ[ô‹»H»Z[ùç››H¬àZ[ùÃó›åHNﬁóÿõÿ⁄‹ÀåHNﬁóŸõ\⁄\Œ¬à⁄YôYàN‘ì—ó––¬à^\õàZ[ùÃó›N‹ÿ÷ŒKN‹é»Z[ùç›◊››ŒHH»Kó››H»Y[\Ÿ]
N‹ÿÀ⁄^ô[ŸàN‹ÿ N»N‹àH¬à^\õàZ[ùÃó›Nﬁó‹ù[úŒ»Z[ùÃó›åHNﬁó‹ù[úŒ»Z[ùç›YLHN◊⁄YW›X⁄‹ 
KﬁXÃHN◊ÿﬁX€\ 
N¬àŸ[ôYÇàõ‹à
Z[ùç›H»›‹»
œHLJH¬àZ[ùÃó›\ŸYH»›XõHY€X^H»[ù€Z[àHMã€X^HX\⁄◊‹ŸY[àH¬àõ‹à
Z[ùç›HH»H
»LH	âàH›‹»H
œHåJH¬à›]X»[ùX\⁄»H⁄»H¬àYà
HOH
H»X\⁄»H»⁄»H»^\õàZ[ùÃó›N⁄W‹KNŸú‹N»N⁄W‹HHMé»NŸú‹HHMé»Bà›]X»[ùúVÕçKúZú]»Yà
HOH
HúZHú]H¬à⁄[H
ZHà	âà]ñŸZWKù\»HJH¬àYà
]ñŸZWKõX\⁄»OHçMJHN◊ÿõWÿ€€õôX›
]ñŸZWKö N¬à[ŸHYà
]ñŸZWKõX\⁄»OHçM
H»Yà
úZHú]ç
HúVÿúZ
 »	HçHH]ñŸZWKöŒ»Bà[ŸHYà
]ñŸZWKõX\⁄»OHçL H»€€ú›NôXÿó›
úàH	òõVŸ]ñŸZWKö◊N»^\õàZ[ù›
ùN‹‹ò[N¬àZ[ùÃó›HH
Z[ùÃó›
\ãOôÃHãOôÃWHãOôÃóHMà
Z[ùÃó›
\ãOôÃ◊Hç¬àõ‹à
[ùHH»HãOõé»J  HYà
H
»HHHéHåJHN‹‹ò[VÿH
»HHHéWHHãOô‹WN»Bà[ŸHYà
]ñŸZWKõX\⁄»OHçLäH»€€ú›NôXÿó›
úàH	òõVŸ]ñŸZWKö◊N¬àN◊‹Ÿ]›[YJãOôÃHãOôÃWHãOôÃóKãOôÃ◊KãOôÕKãOôÕWKãOôÕóJN»Bà[ŸH»X\⁄»H]ñŸZWKõX\⁄Œ»Yà
]ñŸZWKö»OH⁄ H»⁄»H]ñŸZWKöŒ»N◊‹Ÿ]ÿ‹W⁄ ⁄»	àQäN»^\õàZ[ùÃó›N⁄W‹KNŸú‹N»N⁄W‹HH⁄»	à»êT’—íS‘HàMé»NŸú‹HHúW€Ÿä
⁄»èàJH	à N»HBàZJ Œ»Bà⁄[H
ú]OHúZ
H»€€ú›NôXÿó›
úàH	òõVÿúVÿú]	HçWN»Yà
]N◊ÿõWŸúõ€W‹€ôJãOôãOõäJHúôXZŒ»ú]
 Œ»BàYà
⁄»€Z[äH€Z[àH⁄Œ¬àYà
⁄»à€X^
H€X^H⁄Œ¬àX\⁄◊‹ŸY[àHX\⁄Œ¬àZ[ùÃó›LH\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

N¬àN◊‹ù[ó›\ åX\⁄ N¬àYà
X HN◊›ZŸW‹X›\ôJX N¬àZ[ùÃó›»H\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

HHL»\ŸY
œHŒ¬àYà
\‹»OH
H»›]X»Z[ùÃó›ã»Z[ùÃó›àHN◊›€ôW⁄ä
N»Yà
HOH
H»àH»H»BàYà
àOHäH»ö[ùäïNì’H	MÀåYà\»	M[Hà
ô]ö[›\»\›Y	KåYà\ Wàã
H
»å
H»Lå
[ú⁄Y€ôY€ô Zã
H
»åH
H»Lå
N»àHé»H
Z[ùÃó›
JH
»å
N»HBàY»
œH»»çå»éHHåå»Yà
Y»
HY»H¬àYà
Y»àY€X^
HY€X^HYŒ¬àYà


H»åJH	àÃ]JHOH
Hï\⁄—[^JJN¬àBà›
œH\ŸY¬à⁄YôYàN‘ì—ó––¬àõ‹à
[ùHH»H»J  H◊››‹WH
œHN‹ÿ÷‹WN¬àó››
œHN‹é»Y[\Ÿ]
N‹ÿÀ⁄^ô[ŸàN‹ÿ N»N‹àH¬àŸ[ôYÇàYà
Y€X^àY€X^ÿ[
HY€X^ÿ[HY€X^¬àYà
Y€X^àL
HôZ[ô‹  Œ¬à»^\õàZ[ùÃó›N⁄[Ãó€ñÕWKN€X◊ÿû]\ÀN‹ﬁÿû]\ÀN‹‹Wÿû]\Œ»›]X»Z[ùÃó›[ÃXÃﬁ‹¬àZ[ùÃó›[»HN⁄[Ãó€ñÃH
»N⁄[Ãó€ñÃWH
»N⁄[Ãó€ñÃóH
»N⁄[Ãó€ñÃ◊H
»N⁄[Ãó€ñÕN¬àYà
\‹»OHJHT‘”—“JQÀïN—T‘»	MHŒàT‘	MH\»ôZ[ô\»	Måà\»Ÿ^\»	X…X…X»ÿ[YH‘H	YãâY	IHô]»õÿ⁄‹»	MKô\Ÿ]»	[H€›»XÿŸ\‹Ÿ\»	[HÀ€‹H	[HÀﬁ	[HÀ‹H	[H»ãà
[ú⁄Y€ôY€ô»€ô J»LJK
[ú⁄Y€ôY€ô J\ŸY»çJKY€X^»Låà
X\⁄◊‹ŸY[à	àJH»	–I»à	ÀIÀ
X\⁄◊‹ŸY[à	àäH»	–â»à	ÀIÀ
X\⁄◊‹ŸY[à	à
H»	–…»à	ÀIÀ»€X^»€Z[ãà
[ú⁄Y€ôY€ô JNﬁóÿõÿ⁄‹»Hå
K
[ú⁄Y€ôY€ô JNﬁóŸõ\⁄\»Hå
Kà
[ú⁄Y€ôY€ô J
[»H[Ã
H»LJK
[ú⁄Y€ôY€ô J
N€X◊ÿû]\»HXÃ
H»LJK
[ú⁄Y€ôY€ô J
N‹ﬁÿû]\»Hﬁ
H»LJK
[ú⁄Y€ôY€ô J
N‹‹Wÿû]\»H‹
H»LJJN¬à[ÃH[Œ»XÃHN€X◊ÿû]\Œ»ﬁHN‹ﬁÿû]\Œ»‹HN‹‹Wÿû]\Œ»Bà⁄YôYàN‘ì—ó––¬àYà
\‹»OHJH»^\õàZ[ùç›NﬁóŸ^ﬁXÀNﬁóŸŸ]ﬁXŒ»›]X»Z[ùç›^ŸLLŒN¬àŸYö[ôHQ
 H

[ú⁄Y€ôY€ô J
◊››⁄◊HHL⁄◊JH»çJJBàT‘”—“JQÀïN—T‘»‹]
\ Nàù[à€‹	[K[àò[ú€]Y€ŸH	[K€⁄›\»	[K]öXŸH	[K[ù\ú€›»	[KYH	[K]ô[ù»	[HãàQ

K
[ú⁄Y€ôY€ô J
NﬁóŸ^ﬁX»H^
H»çJK
[ú⁄Y€ôY€ô J
NﬁóŸŸ]ﬁX»HŸL
H»çJKQ
JKQ

KQ
äKQ
 JN¬à›[ôYàQà»^\õàZ[ùÃó›N‹ù[ú÷ÕKNﬁó‹ù[úÀNﬁó›⁄VŒN»›]X»Z[ùÃó›åÕKåÀÃŒN¬àT‘”—“JQÀïN—T‘»€›[ù»
 Nà[Xó‹ù[à	[K\õW‹ù[à	[Kò\›[€‹	[Kõÿ⁄»ù[ú»	[H^]»⁄H	[H	[H	[H	[H	[H	[H	[H	[Hãà
[ú⁄Y€ôY€ô J
N‹ù[ú÷ÃHHåÃJH»LJK
[ú⁄Y€ôY€ô J
N‹ù[ú÷ÃWHHåÃWJH»LJK
[ú⁄Y€ôY€ô J
N‹ù[ú÷ÃóHHåÃóJH»LJK
[ú⁄Y€ôY€ô J
Nﬁó‹ù[ú»Hå H»LJKà
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÃHHÃÃJH»LJK
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÃWHHÃÃWJH»LJK
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÃóHHÃÃóJH»LJK
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÃ◊HHÃÃ◊JH»LJKà
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÕHHÃÕJH»LJK
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÕWHHÃÕWJH»LJK
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÕóHHÃÕóJH»LJK
[ú⁄Y€ôY€ô J
Nﬁó›⁄VÕ◊HHÃÕ◊JH»LJJN¬àY[X‹JåN‹ù[úÀ⁄^ô[Ÿàå
N»å»HNﬁó‹ù[úŒ»Y[X‹JÃNﬁó›⁄K⁄^ô[ŸàÃ
N»Bà⁄YôYàN’ó‘’U¬à»^\õà[ú⁄Y€ôY€ô»€ô»ú◊ÿYò\›ú◊ÿ\€›Àú◊Ÿò\›ú◊Ÿ[ù\é»^\õàZ[ùÃó›Nﬁóÿ\€›ŒN»›]X»[ú⁄Y€ôY€ô»€ô»LÃåL»›]X»Z[ùÃó›€ŒN¬àT‘”—“JQÀïN—T‘»[ù\úô]Y
 Nà\õH	[H
»€›»	[K[Xà	[HTìH^]»ûH€›	[H	[H	[H	[H	[H	[Hãà
ú◊ÿYò\›HL
H»LK
ú◊ÿ\€›»HÃ
H»LK
ú◊Ÿò\›Hå
H»LKà
[ú⁄Y€ôY€ô JNﬁóÿ\€›ÃHH€ÃJK
[ú⁄Y€ôY€ô JNﬁóÿ\€›ÃWHH€ÃWJK
[ú⁄Y€ôY€ô JNﬁóÿ\€›ÃóHH€ÃóJK
[ú⁄Y€ôY€ô JNﬁóÿ\€›Ã◊HH€Ã◊JK
[ú⁄Y€ôY€ô JNﬁóÿ\€›ÕHH€ÕJK
[ú⁄Y€ôY€ô JNﬁóÿ\€›ÕWHH€ÕWJJN¬àLHú◊ÿYò\›»ÃHú◊ÿ\€›Œ»åHú◊Ÿò\›»LHú◊Ÿ[ù\é»Y[X‹J€Nﬁóÿ\€›⁄^ô[Ÿà€
N»Bà»^\õàZ[ùç›N€ò]ﬁX÷ÕN»›]X»Z[ùç›åÕN¬àT‘”—“JQÀïN—T‘»ò]]ôH€‹»
\ Nà€‹H	[KŸ[ô
‹ôXŸZ]ôH	[K‹ö]H	[Hã
[ú⁄Y€ôY€ô J
N€ò]ﬁX÷ÃHHåÃJH»çJK
[ú⁄Y€ôY€ô J
N€ò]ﬁX÷ÃWHHåÃWJH»çJK
[ú⁄Y€ôY€ô J
N€ò]ﬁX÷ÃóHHåÃóJH»çJJN¬àY[X‹JåN€ò]ﬁXÀ⁄^ô[Ÿàå
N»BàŸ[ôYÇà^HNﬁóŸ^ﬁXŒ»ŸLHNﬁóŸŸ]ﬁXŒ»Y[X‹JL◊››⁄^ô[ŸàL
N»BàŸ[ôYÇàåHNﬁóÿõÿ⁄‹Œ»åHNﬁóŸõ\⁄\Œ¬àYà

»LHOHú
H»ú‹\‹◊HHŸ\‹◊⁄\⁄

N»T‘”—“JQÀïN—T‘»\‹»	YíSë—Tà]	[HŒà‹ò[H	LﬁX»	[Hã\‹»
»K
[ú⁄Y€ôY€ô»€ô J

»LJH»LJK
[ú⁄Y€ôY€ô Yú‹\‹◊K
[ú⁄Y€ôY€ô»€ô ]N◊ÿﬁX€\ 
JN»BàBà»^\õàZ[ùÃó›N€[W⁄]N€[W€Z\‹÷ŒKN€[W‹ôXÀN€[W‹ôXŸòZ[ŒKN€Y[[◊‹Œ¬àT‘”—“JQÀïN—T‘»\‹»	Y€[ô»Y[[»]	Là]»	[KôX€‹ôY	[HZ\‹Ÿ\Œàõ€ôH	[KôY‹»	[KùYŸ]	[KôXY»	[K›\à	[HôX€‹ôòZ[Y	[Hãà\‹»
»K
[ú⁄Y€ôY€ô ]N€Y[[◊‹À
[ú⁄Y€ôY€ô ]N€[W⁄]
[ú⁄Y€ôY€ô ]N€[W‹ôXÀ
[ú⁄Y€ôY€ô ]N€[W€Z\‹÷ÃK
[ú⁄Y€ôY€ô ]N€[W€Z\‹÷Ã◊K
[ú⁄Y€ôY€ô ]N€[W€Z\‹÷ÕK
[ú⁄Y€ôY€ô ]N€[W€Z\‹÷Õ◊Kà
[ú⁄Y€ôY€ô JN€[W€Z\‹÷ÃWH
»N€[W€Z\‹÷ÃóH
»N€[W€Z\‹÷ÕWH
»N€[W€Z\‹÷ÕóJK
[ú⁄Y€ôY€ô JN€[W‹ôXŸòZ[ÃH
»N€[W‹ôXŸòZ[ÃWH
»N€[W‹ôXŸòZ[ÃóH
»N€[W‹ôXŸòZ[Ã◊H
»N€[W‹ôXŸòZ[ÕH
»N€[W‹ôXŸòZ[ÕWH
»N€[W‹ôXŸòZ[ÕóJJN¬àN€[W⁄]HN€[W‹ôX»H»Y[\Ÿ]
N€[W€Z\‹À⁄^ô[ŸàN€[W€Z\‹ N»Y[\Ÿ]
N€[W‹ôXŸòZ[⁄^ô[ŸàN€[W‹ôXŸòZ[
N»BàT‘”—“JQÀïN—T‘»\‹»	Y
ò[ú€]‹à	\ Nà	KåYà»ŸàT‘õ‹à	[H»Ÿàÿ[YHŸX€€ô»[‹ôH[àL\»ôZ[ôà	Y[‹›ôZ[ô	Kåà\»ãà\‹»
»K\‹»»
\‹»OHH»õ€ãò[ú€]HYù\àçö\⁄]»àà\‹»OHà»õ€ãYù\àçMàààõ€ãYù\àLçäHàõŸôàã›»çMã
[ú⁄Y€ôY€ô»€ô J›‹»LJKôZ[ô‹ÀY€X^ÿ[»Lå
N¬à⁄YôYàN‘ì—ó––¬àT‘”—“JQÀïN—T‘»\‹»	Y[YH‹]
»ŸàT‘
Nà[	KåYà[ù\úô]\à[ú›ùX›[€ú»	KåYà
	[HH[ú›úÀ[ò€à€›»]»	KåYã]öXŸH	KåYäHX›\ôHö[	KåYàYH⁄⁄\[ô»	KåYà]ô[ù»	KåYàHô\›
ò[ú€]Y€ŸKò[ú€][ôÀ€YJH	KåYàò[ú€]Yõÿ⁄»ù[ú»	[H»ÿ[YH‘HYH	KåâIHãà\‹»
»K›»çMã◊››ÃH»çMã
[ú⁄Y€ôY€ô»€ô Jó››»LJK◊››ÕH»çMã◊››ÕWH»çMã◊››ÃWH»çMã◊››ÃóH»çMã◊››Ã◊H»çMãà
›H◊››ÃHH◊››ÃWHH◊››ÃóHH◊››Ã◊JH»çMã
[ú⁄Y€ôY€ô J
Nﬁó‹ù[ú»Hå
H»LJKàLå
à
›XõJJN◊⁄YW›X⁄‹ 
HHYL
H»
›XõJJN◊ÿﬁX€\ 
HHﬁXÃ
»JJN¬àŸ[ôYÇà⁄YôYàN‘ì—ó––¬à»^\õàZ[ùÃó›N‹ù[ú÷ÕN»^\õàZ[ùç›Nÿ\õXﬁXŒ¬àT‘”—“JQÀïN—T‘»\‹»	Yù[úŒà[Xó‹ù[à	[K\õW‹ù[à	[H
	KåYà»ŸàT‘
Kò\›[€‹[ùöY\»	[Hã\‹»
»K
[ú⁄Y€ôY€ô ]N‹ù[ú÷ÃK
[ú⁄Y€ôY€ô ]N‹ù[ú÷ÃWKNÿ\õXﬁX»»çMã
[ú⁄Y€ôY€ô ]N‹ù[ú÷ÃóJN¬àY[\Ÿ]
N‹ù[úÀ⁄^ô[ŸàN‹ù[ú N»Nÿ\õXﬁX»H»BàŸ[ôYÇà⁄YôYàN’ó‘’U¬àYà
\‹»èHJH»õ⁄YN›ú◊‹ö[ù
õ⁄Y
N»N›ú◊‹ö[ù

N»BàŸ[ôYÇàYà
\‹»èHJH»õ⁄YNﬁö]‹›] õ⁄Y
N»Nﬁö]‹›] 
N»BàN◊ÿ€‹ŸJ
N¬àBàT‘”—“JQÀïN—T‘»ö[ôŸ\úö[ù»	\»ãúÃHOHúÃWH»íQSïP–SààëQëëTëSïäN¬àúôYJX N»úôYJ]äN¬à◊‹õ€W⁄[ó‹›‹ôHHò[ŸN»õ€W‹ò[WŸúôYJ
N¬àô]\õàùYN¬üBã àåçãLLKLçéà‹YY\›ŸàHN€‹ôH
[XY€›⁄HYY]»»€äH€àHö\ú›òö[à[à—ã›N»
ã¬ú›]X»õ⁄Yù[ó›Nÿô[ò⁄
õ⁄Y
Bû¬à⁄YàN–ëSê“—ST–UÇà» àåçãLLãLŒà€ôK[ŸôéàH›€ô\â‹»›\úô[ùÿ]ôH»HXX»
ò\ŸMç[ô\»î–UêççããàäH
ã¬à›]X»€€ú›⁄\àñ◊HHêPê—Që“Rí”Sì‘Tî’Uï÷VòXòŸYô⁄Zö€[õ‹\ú›]ùﬁ^åLåÕMçŒJÀ»é¬à›]X»€€ú›⁄\à
ò€€ú›STñÃóHH»ã‹Ÿÿ\ô‹€ò\À›N‹Ÿ\‹⁄[€ãúÿ]àãã‹Ÿÿ\ô‹€ò\À›N‹Ÿ\‹⁄[€ãùàN¬àõ‹à
[ùàH»àé»ä  H¬àíSH
ôàHõ‹[äSTñŸóKúòàäN¬àYà
äH¬àZ[ù›[ñÕM◊N»⁄\à›]ŒN»⁄^ôW›é»Z[ùÃó››H¬àö[ùäî–UêëQ“SóàäN¬à⁄[H

àHúôXY
[ãK⁄^ô[Ÿà[ãäJHà
H¬à[ù»H¬àõ‹à
⁄^ôW›HH»Hé»H
œH H¬àZ[ùÃó›àH
Z[ùÃó›
Z[ñ⁄WHMà
H
»Hà»
Z[ùÃó›
Z[ñ⁄H
»WHà
H
H
»àà»[ñ⁄H
»óHà
N¬à›]€  ◊HHñ›àèàNN»›]€  ◊HHñ àèàLäH	àå◊N»›]€  ◊HHH
»Hà»ñ àèàäH	àå◊Hà	œIŒ»›]€  ◊HHH
»àà»ñ›à	àå◊Hà	œIŒ¬àBà›]€◊HH»ö[ùäî–Uêçç	\◊àã›]
N»›
œHé¬àYà

›	àMJHM Hï\⁄—[^JJN¬àBàò€‹ŸJäN»ö[ùäî–UëSë	[Wàã
[ú⁄Y€ôY€ô ]›
N¬àBàBàBàŸ[ôYÇà à
N⁄ö]‹õÿôNàHåçãLLKLéHôX\⁄Xö[]H\›õ»€ôŸ\àù[äH
ã¬à» àåçãLLKLéNàò[ú€]‹àŸ[ã]\›
ôYY»H›Y\›êSJH
ã¬à^\õàZ[ù›
ùN‹‹ò[N»[ùNﬁö]‹Ÿ[ù\›
[ù[ù
N¬àN‹‹ò[HHX\ÿÿ\◊ÿÿ[ÿ KåPS–◊––T‘‘TêSJN¬àõ⁄YNﬁö]ŸúôYJõ⁄Y
KNﬁö]‹Ÿ]ÿÿX⁄Jõ⁄Y
ãZ[ùÃó›
N¬àNﬁö]ŸúôYJ
N»Nﬁö]‹Ÿ]ÿÿX⁄J◊Ÿ[]WÿùYã⁄^ô[Ÿä[]JJN¬à[ùç›H\‹›[Y\óŸŸ]›[YJ
N¬à[ùòYHHN‹‹ò[H»Nﬁö]‹Ÿ[ù\›

HàNN¬à[ùòYàHN‹‹ò[H»Nﬁö]‹Ÿ[ù\›
JHàNN¬à[ùNﬁö]‹Ÿ[ù\›ÿ\õJ[ù[ù
N¬à[ùòY»HN‹‹ò[H»Nﬁö]‹Ÿ[ù\›ÿ\õJ
HàNN¬à[ùòYHN‹‹ò[H»Nﬁö]‹Ÿ[ù\›ÿ\õJJHàNN¬àT‘”—“JQÀñïT’€ôNà⁄[ô€H	Y‹õ€ôÀŸ\]Y[òŸ\»	Y‹õ€ôÀTìH⁄[ô€H	Y‹õ€ôÀTìHŸ\]Y[òŸ\»	Y‹õ€ô»
	[\ HãòYKòYãòYÀòY
\‹›[Y\óŸŸ]›[YJ
HH
H»L
N¬àNﬁö]ŸúôYJ
N¬àúôYJN‹‹ò[JN»N‹‹ò[HHïS¬àBà⁄YàN–ëSê“‘—T‘“S”ÇàYà
N‹Ÿ\‹⁄[€óÿô[ò⁄

JHô]\õé¬àŸ[ôYÇà» àåçãLLKLéNàH›€ô\â‹»ÿŸ[ôHúõ€HH—ÿ\ô
õ€\À€€ó€XY⁄X◊Ÿ[ãòö[à
»ÿ]ô\À€€ó€XY⁄X◊Ÿ[ãúÿ]äKå»ŸÇà
à›Y\›[YH⁄]Hô\‹»]ô\ûHÃ\Àÿ[YH‘H]ù[‹YYàT‘[YH‹]\àH»
ã¬à€€ú›⁄\à
úõàHõ€ó€XY⁄X◊Ÿ[ãòö[àé»⁄\àúÃMåN»õ€W‹]
ú⁄^ô[ŸàúõäN» à
€óŸòZ\ûWŸ[ãòö[à[€»⁄X⁄ŸYY[ùXÿ[åçãLLãL H
ã¬à›ùX››]›¬àYà
›]
ú	ú›
HOH\õ€W‹›‹ôW€ÿY
úõã
⁄^ôW›
\›ú›‹⁄^ôJJH»T‘”——JQÀïN–—SëNàõ»	\»ãú
N»ô]\õé»Bà›]X»€€ú›Z[ù›
òõ÷ÃLéN¬àõ‹à
Z[ùÃó›àH»àLé»ä  Bàõ÷ÿóHHõ€W‹ò[Wÿõÿ⁄ äH»õ€W‹ò[Wÿõÿ⁄ äHà◊‹õ€W€X\ÿóH◊‹ú◊€òõ»»◊‹ú◊ÿò\ŸH
»
⁄^ôW›
\◊‹õ€W€X\ÿóH
àî◊–ì»àïS¬àõ‹à
[ù\‹»H»\‹»»\‹   H» àHŸôà»à€éàHÿ]ôN»»Ÿôà»€éà›Ÿ\ã[€ãö\ú››\ù
X]ûHõ\⁄‹ö][ô H
ã¬à›]X»Z[ù›
ò€‹VÃLéN¬à
õ⁄Y
X€‹N¬à»^\õà[ùNﬁö]€€é»õ⁄YNﬁö]‹ô\Ÿ]
õ⁄Y
N¬àNﬁö]€€àH\‹»	àN»Nﬁö]‹ô\Ÿ]

N¬àT‘”—“JQÀïN–—SëH\‹»	Yàò[ú€]‹à	\À	\»ã\‹»
»K
\‹»	àJH»ì”àààõŸôàã\‹»à»ùHÿ]ôHààú›Ÿ\ã[€àäN»Bà» àH€‹ôI‹»›]H[à‘êSKH€€›\à€‹ôI‹»çH–à[ù\õò[õÿ⁄»\»Hò[ú€]‹â‹»€ŸHÿX⁄H
H‘êSH€ŸBà
àÿX⁄Hÿ\»öYYåçãLLãLéàù[úÀù]ç€›Ÿ\àH[ú›ùX›[€àÿX⁄HZ\‹Ÿ\ H
ã¬àõ⁄YNﬁö]ŸúôYJõ⁄Y
KNﬁö]‹Ÿ]ÿÿX⁄Jõ⁄Y
ãZ[ùÃó›
N¬àNﬁö]ŸúôYJ
N»Nﬁö]‹Ÿ]ÿÿX⁄J◊Ÿ[]WÿùYã⁄^ô[Ÿä[]JJN»BàYà
]N◊€‹[äõÀïS
JH»T‘”——JQÀïN–—SëNà‹[àòZ[YäN»ô]\õé»Bà⁄\à‹ÃMåN»ÿ]ôW‹]
‹⁄^ô[Ÿà‹õããúÿ]àäN¬àõ€€⁄»H\‹»à	âàN◊€ÿY
‹
N¬àT‘”—“JQÀïN–—SëHÿ]ôH	\Œà	\»ã‹⁄»»õÿYYààìì’ÿYYäN¬àN◊‹Ÿ]ÿ‹W⁄ 
N»N◊‹Ÿ]Ÿò]◊€[ŸJäN» à
Hù[‹YY»»[ôH

H[€»⁄X⁄ŸYY[ùXÿ[åçãLLãLäH
ã¬àZ[ùMó›
úX»HX\ÿÿ\◊€X[ÿ Lé
àLé
àãPS–◊––T‘‘TêSJN¬à⁄YàYö[ôY
N‘ì—ó–– H	âàN–ëSê“”QSïBà» àåçãLLãLŒàY[ùHÿŸ[ôNàH‹[ú»Hò[YHùXòõH[ôHY[ùK[àH]ô\ûHå\Œ»T‘[YH\àçL\»Ÿàÿ[YH
ã¬à^\õàZ[ùÃó›N‹ÿ÷ŒKN‹é¬à[ùô\‹Ÿ\÷ÃMóHH»KúH¬àõ‹à
[ùHå»HLL»
œHML
Hô\‹Ÿ\÷€ú
 ◊HH» àåçãLLãLŒà»]ô\ûHKçH»
[ú⁄YH»›]⁄YH»€ÿ⁄ H
ã¬àZ[ùç››H›»H¬àõ‹à
[ù€XŸHH»€XŸH»€XŸJ  H¬àY[\Ÿ]
N‹ÿÀ⁄^ô[ŸàN‹ÿ N»N‹àH¬àZ[ùÃó›LH\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

N¬àõ‹à
[ù\»H€XŸH
àçL»\»
€XŸH
»JH
àçL»\»
œHäH¬à[ùàH¬àõ‹à
[ùHH»Hú»J  HYà
\»èHô\‹Ÿ\÷⁄WH	âà\»ô\‹Ÿ\÷⁄WH
»
HàH¬àN◊‹ù[ó›\ åäN¬àYà
X HN◊›ZŸW‹X›\ôJX N¬àBàZ[ùÃó›\ŸYH\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

HHL¬àYà
€XŸHèH
H»›
œH\ŸY»›»
œHçL»BàYà
€XŸHèH
HT‘”—“JQÀïNQSïH\‹»	Y	MY\ŒàT‘	L€H\»õ‹àçL[ú›ú»	MH»
	LÀåàﬁX Hö[	LÀåàYH	LÀåà]ô[ù»	LÀåàò[òX⁄‹»	LÀåà]öXŸH	LÀåà
JHãà\‹»
»K€XŸH
àçL
[ú⁄Y€ôY€ô J\ŸY»çJK
[ú⁄Y€ôY€ô JN‹à»L
KN‹à»
›XõJ]N‹ÿ÷ÃH»N‹ààåàN‹ÿ÷ÃWH»YMãN‹ÿ÷ÃóH»YMãN‹ÿ÷Ã◊H»YMãN‹ÿ÷ÕH»YMãN‹ÿ÷ÕWH»YMäN¬àï\⁄—[^JJN¬àBàT‘”—“JQÀïNQSïH\‹»	YàY[ùHÿ‹õ€[ô»
ãåLH H€⁄»	Kåôà»ŸàT‘õ‹à	Kåôà»Ÿàÿ[YH
ôX[[YH	KåôäHã\‹»
»K›»çMã›»»Lå
›»»Lå
H»
›»çMäJN¬àBàõ‹à
[ù\ùH»\ù»\ù
  H¬àŸ[ŸBàõ‹à
[ù\ùH»\ù»\ù
  H¬àŸ[ôYÇà⁄YôYàN‘ì—ó––¬à^\õàZ[ùÃó›N‹ÿ÷ŒKN‹é»Y[\Ÿ]
N‹ÿÀ⁄^ô[ŸàN‹ÿ N»N‹àH¬àŸ[ôYÇàZ[ùÃó›ÃH\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

N»Z[ùç›ù\ﬁHH»[ùX‹»H¬à›]X»Z[ùÃó›õôô^ô[⁄Œ»›]X»[ùõN¬àYà
\ùOH
H»õôHLåÕN»ô^HML»ô[H»õHH»⁄»H»Bàõ‹à
[ù\»H\ù
àML»\»
\ù
»JH
àML»\»
œHäH¬à àåçãLLãLéàò[ô€HK–ã–»ô\‹Ÿ\»
ãç\À]ô\ûHåçKãåãçH H[ôHÿ[YH‘H›⁄]⁄[ô»ô]ŸY[Çà
à»Kãé]ô\ûHL\ÀZŸHêT’QSïT»[ôH‘HY\»
ã¬àYà

Z[ùÃó›
[\»èHô^
H»õôHõô
àLLÕLMLç]H
»LåÕ]N»›]X»€€ú›[ù÷ÕóHH»KKKããN¬àõHH÷ õôèàMäH	HóN»ô[H\»
»
»
õôèà
H	HÕå»ô^H\»
»çL
»
õôèà
H	HåçL»BàYà
õH	âà
Z[ùÃó›
[\»èHô[
HõHH¬àYà
\»	HLOH
H»õôHõô
àLLÕLMLç]H
»LåÕ]N»⁄»HH
»
õôèàMäH	H»N◊‹Ÿ]ÿ‹W⁄ 
[ù
Z⁄ N»Bà[ùàHõN¬àZ[ùÃó›LH\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

N¬àN◊‹ù[ó›\ åäN¬àù\ﬁH
œH\‹ÿ‹WŸŸ]ÿﬁX€Wÿ€›[ù

HHL¬àYà
X»	âàN◊›ZŸW‹X›\ôJX JHX‹  Œ¬àYà

\»	àå HOH
Hï\⁄—[^JJN¬àBà
õ⁄Y
XÃ¬à⁄YôYàN‘ì—ó––¬àT‘”—“JQÀïN–—SëH\‹»	Y\ù	YàMH»Ÿàÿ[YH€⁄»	Kåôà»ŸàT‘
ôX[[YH	KåôäH[ú›ú»	[HÀ	KåàT‘ﬁX€\»XX⁄[ú›ùX›[€ú»	KåàH
ò[òX⁄‹»	Kåã]öXŸH	KåäHö[	KåàYH	Kåà]ô[ù»	KåàX›\ô\»	Yãà\‹»
»K\ùù\ﬁH»çMãMKå»
ù\ﬁH»çMäK
[ú⁄Y€ôY€ô JN‹à»L
KN‹à»
›XõJ]N‹ÿ÷ÃH»N‹ààåàN‹ÿ÷ÃH»YMãN‹ÿ÷ÕH»YMãN‹ÿ÷ÕWH»YMãN‹ÿ÷ÃWH»YMãN‹ÿ÷ÃóH»YMãN‹ÿ÷Ã◊H»YMãX‹ N¬àŸ[ŸBàT‘”—“JQÀïN–—SëH\‹»	Y\ù	YàMH»Ÿàÿ[YH€⁄»	Kåôà»ŸàT‘
ôX[[YH	KåôäHX›\ô\»	Yã\ùù\ﬁH»çMãMKå»
ù\ﬁH»çMäKX‹ N¬àŸ[ôYÇàBà» à\ôÿ\ôH€›[ù\ú»›ô\à[‹ôHŸX€€ô»ŸàHÿŸ[ôH
\àÿ[YH[ú›ùX›[€äH
ã¬à›]X»€€ú››ùX›»€€ú›⁄\à
õé»[ùŸ[X\⁄Œ»H]ñ◊HH¬à»ö[ú›ú»ãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó–SK»òﬁX€\»ãTëó–”ï–÷P”TÀHKà»íK\›[ãTëó–”ï“W‘’S—ëàK»ë\›[ãTëó–”ï—‘’STëó”PT“◊—‘’S–SKà»òùXòõ\»ãTëó–”ï–ïPêìTÀTëó”PT“◊–ïPêìT◊–SK»ùZŸ[àúò[ò⁄\»ãTëó–”ï“Sî”ãTëó”PT“◊“Sî”ó–îêSê“’R—SàKà»õÿY»ãTëó–”ï—”–Q’LKàK»ú›‹ô\»ãTëó–”ï—‘’‘ëW’LKàHN¬à⁄\à[ôVÕN»[ùàH¬àõ‹à
[ùHH»H»H
œHäH¬à[úÿW‹\ôõ[€ó‹›‹

N¬à[úÿW‹\ôõ[€ó⁄[ö]
]ñ⁄WKúŸ[]ñ⁄WKõX\⁄ÀLJN»[úÿW‹\ôõ[€ó⁄[ö]
K]ñ⁄H
»WKúŸ[]ñ⁄H
»WKõX\⁄ÀLJN¬à[úÿW‹\ôõ[€ó‹ô\Ÿ]

N»[úÿW‹\ôõ[€ó‹ô\Ÿ]
JN¬à⁄YôYàN‘ì—ó––¬à^\õàZ[ùÃó›N‹é»Z[ùÃó›åHN‹é¬àŸ[ôYÇà[úÿW‹\ôõ[€ó‹›\ù

N¬àõ‹à
[ù\»H»\»L»\»
œHäHN◊‹ù[ó›\ å
\»	HÃ
HML»Hà
N¬à[úÿW‹\ôõ[€ó‹›‹

N¬à›XõH⁄HHN¬à⁄YôYàN‘ì—ó––¬à⁄HH
›XõJJN‹àHå
N»Yà
⁄HJH⁄HHN¬àŸ[ôYÇàà
œH€úö[ùä[ôH
»ã⁄^ô[Ÿà[ôHHãâ\»	KåYã	\»	KåYé»ã]ñ⁄WKõã[úÿW‹\ôõ[€ó›ò[YJ
H»⁄K]ñ⁄H
»WKõã[úÿW‹\ôõ[€ó›ò[YJJH»⁄JN¬àï\⁄—[^JJN¬àBàT‘”—“JQÀïN–—SëH\‹»	Y€›[ù\ú»\àÿ[YH[ú›ùX›[€éà	\»ã\‹»
»K[ôJN¬àBàYà
\‹»	àJH»õ⁄YNﬁö]‹›] õ⁄Y
N»Nﬁö]‹›] 
N»Bà» àö[ôŸ\úö[ùàHÿ[YH⁄][ô⁄]›]Hò[ú€]‹à
ã¬àZ[ùÃó›HåMçåLÕåçå]N»^\õàZ[ù›
ùN‹‹ò[N¬àõ‹à
Z[ùÃó›HH»HåN»J  HH
àN‹‹ò[V⁄WJH
àMçÕÕÕåN]N¬à^\õàZ[ùÃó›Nﬁóÿõÿ⁄‹ÀNﬁó‹ù[úÀNﬁóŸõ\⁄\ÀNﬁóŸòZ[Nﬁóÿ⁄[ôŸYNﬁó€[ö‹ÀNﬁó‹›‹õ\⁄¬à»^\õàZ[ùÃó›N‹‹Wÿû]\ÀN‹‹W‹ÀN‹ﬁ‹ÀN‹ﬁÿû]\Œ»T‘”—“JQÀïN–—SëH\‹»	Yõ\⁄û]H€‹]	Là	[Hû]\»ò]]ô[H€»ò\ãŸ[ôX[ô\ôXŸZ]ôH€‹]	Là	[Hã\‹»
»K
[ú⁄Y€ôY€ô ]N‹‹W‹À
[ú⁄Y€ôY€ô ]N‹‹Wÿû]\À
[ú⁄Y€ôY€ô ]N‹ﬁ‹À
[ú⁄Y€ôY€ô ]N‹ﬁÿû]\ N»BàT‘”—“JQÀïN–—SëH\‹»	YíSë—TàﬁX»	[H‹ò[H	Lò[ú€]‹éà	[Hõÿ⁄‹À	[Hù[úÀ	[Hõ\⁄\»
	[Hõ‹à›‹ K	[Hõ›ò[ú€]XõK	[H⁄[ôŸYêSH€ŸK	[H[ö‹»ãà\‹»
»K
[ú⁄Y€ôY€ô»€ô ]N◊ÿﬁX€\ 
K
[ú⁄Y€ôY€ô Z
[ú⁄Y€ôY€ô ]Nﬁóÿõÿ⁄‹À
[ú⁄Y€ôY€ô ]Nﬁó‹ù[úÀà
[ú⁄Y€ôY€ô ]NﬁóŸõ\⁄\À
[ú⁄Y€ôY€ô ]Nﬁó‹›‹õ\⁄
[ú⁄Y€ôY€ô ]NﬁóŸòZ[
[ú⁄Y€ôY€ô ]Nﬁóÿ⁄[ôŸY
[ú⁄Y€ôY€ô ]Nﬁó€[ö‹ N¬àBàúôYJX N¬àN◊ÿ€‹ŸJ
N¬àBà◊‹õ€W⁄[ó‹›‹ôHHò[ŸN»õ€W‹ò[WŸúôYJ
N¬àô]\õé¬àBàTà
ôH‹[ô\äã‹Ÿÿ\ô›NäN¬àYà
Y
H»T‘”—’ QÀïNô[ò⁄àõ»õ€\à—ã›NäN»ô]\õé»Bà›ùX›\ô[ù
ôN»⁄\àò[YVÃLéHHàé¬à⁄[H

HHôXY\ä
JJHYà
KOô€ò[YVÃHOH	Àâ»	âà[ô◊›⁄]ÿ⁄JKOô€ò[YKãòö[àäJH»€úö[ùäò[YK⁄^ô[Ÿàò[YKâ\»ãKOô€ò[YJN»úôXZŒ»Bà€‹ŸY\ä
N¬àYà
[ò[YVÃJH»T‘”—’ QÀïNô[ò⁄àõ»òö[à[à—ã›NäN»ô]\õé»Bà⁄\à]ÃNLóN»€úö[ùä]⁄^ô[Ÿà]ã‹Ÿÿ\ô›N…\»ãò[YJN¬à›ùX››]›»Yà
›]
]	ú›
HOH›ú›‹⁄^ôHOH
H»T‘”—’ QÀïNô[ò⁄à	\»\»õ›Pàãò[YJN»ô]\õé»Bà[ùç›H\‹›[Y\óŸŸ]›[YJ
N¬àYà
\õ€W‹›‹ôW€ÿY
]ò[YK
⁄^ôW›
\›ú›‹⁄^ôJJH»T‘”——JQÀïNô[ò⁄àì”H›‹ôHÿYòZ[YäN»ô]\õé»BàT‘”—“JQÀïNô[ò⁄àì”HôXYH[à	[\»
	\ Hã
\‹›[Y\óŸŸ]›[YJ
HH
H»L◊‹õ€W€›ô\ôõ›»»ôúõ€HY[[‹ûHààîì”H›‹ôHäN¬à›]X»€€ú›Z[ù›
òõ÷ÃLéN¬àõ‹à
Z[ùÃó›àH»àLé»ä  Bàõ÷ÿóHHõ€W‹ò[Wÿõÿ⁄ äH»õ€W‹ò[Wÿõÿ⁄ äHà◊‹õ€W€X\ÿóH◊‹ú◊€òõ»»◊‹ú◊ÿò\ŸH
»
⁄^ôW›
\◊‹õ€W€X\ÿóH
àî◊–ì»àïS¬à àH€€›\à€‹ôI‹»[ù\õò[õÿ⁄»\»õ›ôYYY\ö[ô»H\›àõ€€Hõ‹àHN›]H[à[ù\õò[êSH
ã¬àX\ÿÿ\◊ŸúôYJ◊Ÿ[]WÿùYäN»◊Ÿ[]WÿùYàHïS¬àT‘”—“JQÀïNô[ò⁄à[ù\õò[êSHúôYH	]K\ôŸ\›õÿ⁄»	]Hã
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
Kà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T“SïTìêS
JN¬àNÿô[ò⁄‹ù[äõÀò[YJN¬à◊Ÿ[]WÿùYàHX\ÿÿ\◊ÿÿ[ÿ K⁄^ô[Ÿä[]JKPS–◊––T“SïTìêSPS–◊––TŒíU
N¬àYà
\◊Ÿ[]WÿùYäHT‘”——JQÀïNô[ò⁄àH€€›\à€‹ôI‹»[ù\õò[õÿ⁄»€›[õ›ôH[ÿÿ]YYÿZ[àäN¬àõ€W‹ò[WŸúôYJ
N¬üBàŸ[ôYÇÇà⁄[ò€YHú^€Y[ùKö[ò»Çà⁄[ò€YHú\òY\ŸW‹⁄[\Kö[ò»Çà⁄[ò€YHôÿ[Y\^Wÿô[ò⁄ö[ò»ÇÇùõ⁄Y\€XZ[äõ⁄Y
Bû¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMàú‹‹›Ÿ\ó€]⁄
ùYJN» àö\ú›à€àò]\ûHHõÿ\ô›^\»€à€õH⁄[H\»\»Y⁄
ã¬àŸ[ôYÇà àH]Y[»Xúò\ûHŸ‹»]ô\ûH‹XZŸ\àÿZŸH
[ôõ H[ôH\õ[\‹»ò⁄[õô[õ›[òXõYY]à\úõ‹à⁄[à]à
à›‹»[à[ôXYH›‹YLî»⁄[õô[ôYõ‹ôH›\ù[ô»]
ã¬à\‹€Ÿ◊€]ô[‹Ÿ]
öLú◊ÿ€€[[€àãT‘”—◊”ì”ëJN¬à\‹€Ÿ◊€]ô[‹Ÿ]
íLî◊“QàãT‘”—◊’–TìäN¬à\‹€Ÿ◊€]ô[‹Ÿ]
êY]ó–€ŸX»ãT‘”—◊’–TìäN¬à⁄YõôYàSPSëT’—–SQTVW–ëSê“àùú◊Ÿõ\⁄⁄[ö]

N¬àŸ[ôYÇà⁄Yà””ëíQ◊—T‘‘÷T’SW”QSTì’””ëíQ◊—T‘‘÷T’SW”QSTì’—ëPUTëBà» à
åçãLLãLJHY[[‹ûHõ›X›[€à€é»HYY]À”€àò[ú€]‹à‹[ú»ò€ŸHúõ€HêSHà€õH⁄[H]ù[ú»
ã¬àZ[ùÃó›àH»õ€€[€àHò[ŸK»Hò[ŸN¬à\‹€\õ›ŸŸ]‹\◊ÿ\ôXJQSTì’‘T◊–TëPW“TêSLÃÀ	ôãQêUS–‘W”ïSJN¬à\‹€\õ›ŸŸ]€[€ö]‹óŸ[äQSTì’’TW“TêSL‘‘êSK	õ[€ã
N¬à\‹€\õ›⁄\◊ÿ€€ôó€ÿ⁄ŸYÿ[ûJ	õ N¬àT‘”—“JQÀìY[[‹ûHõ›X›[€éà	\Àù[õö[ô»€ŸHúõ€HêSH	\…\»ã[€à»õ€àààì—ëàã
à	àQSTì’”‘—VP H»êS’—Qààòõÿ⁄ŸYãà»»à
ÿ⁄ŸY
Hààà
[õÿ⁄ŸYàYY]À”€àX^H‹[à]
HäN¬àBàŸ[ôYÇà⁄Yà”TT’à» à”ëKUSQHT’àù[àH[ûHù[ò›[€àúõ€H‹ô[ò\ûH[ù\õò[êSKà⁄]Hõ›X›[€à€‹ö⁄[ô»\»]\››‹⁄]à
àHY[[‹ûHõ›X›[€àò][
Hõÿ\ôô\›\ù N»ô[Y[Xô\ôY[àïî»ô]àã»õ\\›à€»]ù[ú»€õH€òŸKà
ã¬àùú◊⁄[ôW›»Z[ù›€ôHH¬àYà
ùú◊€‹[äô]àãïî◊‘ëPQ‘íUK	ö
HOHT‘”“ H¬àùú◊ŸŸ]›N
õ\\›ã	ô€ôJN¬àYà
€ôJHT‘”—“JQÀìTT’à[ôXYH€ôH
Hò][Yà[ûKÿ\»ö[ùY]Hô]ö[›\»›\ù
HäN¬à[ŸH¬àùú◊‹Ÿ]›N
õ\\›ãJN»ùú◊ÿ€€[Z]

N¬à›]X»€€ú›Z[ù›€ŸV◊HH»ÕãKòÀLãYåN» à[ùûHLKÃé»[›öKõàLãé»ô]Àõà
ã¬àZ[ù›
ôHX\ÿÿ\◊€X[ÿ çPS–◊––T“SïTìêSPS–◊––TÃÃêíU
N¬àYà
	âà\‹‹ó⁄[óŸ\ò[WŸò[J
JH¬àY[\Ÿ]
ç
N»Y[X‹J€ŸK⁄^ô[Ÿà€ŸJN¬à◊ÿ\€W◊»õ€][JõY[]»äN¬à[ù

ôçäJõ⁄Y
HH
[ù

äJõ⁄Y
JY\‹‹óŸ\ò[WŸò[W›◊⁄\ò[J
N¬àT‘”—’ QÀìTT’àù[õö[ô»€ŸHúõ€HêSH]	\õ›»H\»UT’[ô[àHY[[‹ûHõ›X›[€àò][ã
õ⁄Y
äYçäN¬àï\⁄—[^JT◊’◊’P“‘ Ã
JN¬à◊ÿ\€W◊»õ€][Jö\ﬁ[ò»äN¬à[ùàHçä
N¬àT‘”——JQÀìTT’àH€ŸHêSà
ô]\õôY	Y
HHY[[‹ûHõ›X›[€à\»ì’€‹ö⁄[ô»ãäN¬àH[ŸHT‘”——JQÀìTT’àõ»›Z]XõHêSH
	\
Hã
N¬àX\ÿÿ\◊ŸúôYJ
N¬àBàùú◊ÿ€‹ŸJ
N¬àBàBàŸ[ôYÇÇà à[][]‹à›]Hö\ú›[à[ù\õò[êSH
]X⁄ò\›\à[à‘êSJKà€ôHôYõ‹ôHH\‹^Bà
à›\ù»€»]Ÿ]»H€X[à€€ùY›[›\»õÿ⁄Œ»H\‹^K—PHùYôô\ú»ZŸH⁄]\»Yùà
ã¬à◊Ÿ[]WÿùYàHX\ÿÿ\◊ÿÿ[ÿ K⁄^ô[Ÿä[]JKPS–◊––T“SïTìêSPS–◊––TŒíU
N¬àYà
\◊Ÿ[]WÿùYäH¬àT‘”—’ QÀìõ»[ù\õò[êSHõ‹à[][]‹à›]Kò[[ô»òX⁄»»‘êSH
€› HäN¬à◊Ÿ[]WÿùYàHX\ÿÿ\◊ÿÿ[ÿ K⁄^ô[Ÿä[]JKPS–◊––T‘‘TêSHPS–◊––TŒíU
N¬àBàT‘”—“JQÀë[][]‹à›]Nà	]Hû]\À[ù\õò[êSNà	\»ã
[ú⁄Y€ôY
\⁄^ô[Ÿä[]JKà
◊Ÿ[]WÿùYà	âà\‹‹ó⁄[ù\õò[
◊Ÿ[]WÿùYäJH»ûY\»ààìì»äN¬Çà àÿ[YH\»ú‹Ÿ\‹^W‹›\ù

Kù]Hë”\⁄»\»[õôY»€‹ôH€»€‹ôHH\»úôYHõ‹àH[][]‹ãà
ã¬àú‹Ÿ\‹^WÿŸô◊›\‹ÿŸô»H¬àõóÿY\\óÿŸô»HT‘”ó–QTTó—QêUS–””ëíQ 
Kàúõ›][€àHT‘”ó–QTTó‘ì’UWÃàùX\óÿ]õ⁄Y€[ŸHHT‘”ó–QTTó’PTó–Uì“Q”S—W”ì”ëKàù›X⁄ŸõY‹»H»ú›ÿ\ﬁHHKõZ\úõ‹óﬁHõZ\úõ‹óﬁHHHKàN¬à\‹ÿŸôÀõóÿY\\óÿŸôÀù\⁄◊ÿ€‹ôW⁄YH¬à◊Ÿ\‹Hú‹Ÿ\‹^W‹›\ù›⁄]ÿ€€ôöY 	ô\‹ÿŸô N¬à⁄YôYàSPSëT’’RW’êP—BàYà
◊Ÿ\‹
H¬àóŸ\‹^WÿYŸ]ô[ùÿÿä◊Ÿ\‹ZW›òXŸWŸõ\⁄ó—UëSï‘ëQîó‘’TïïS
N¬àóŸ\‹^WÿYŸ]ô[ùÿÿä◊Ÿ\‹ZW›òXŸWŸõ\⁄ó—UëSï—ìT“‘’TïïS
N¬àóŸ\‹^WÿYŸ]ô[ùÿÿä◊Ÿ\‹ZW›òXŸWŸõ\⁄ó—UëSï‘ëQîó‘ëPQKïS
N¬àBàŸ[ôYÇÇàW⁄[ö]

N¬à» à›Ÿ\àÿ]ö[ôŒàH›X⁄ÿ‹ôY[à\»õ›\ŸYà›‹ë”ôXY[ô»][ô€H›X⁄⁄\[àô\Ÿ]à
ã¬àú‹Ÿ\‹^W€ÿ⁄ LJN¬àó⁄[ô]ó›
ö[ô]àHú‹Ÿ\‹^WŸŸ]⁄[ú]Ÿ]ä
N¬àYà
[ô]äHó⁄[ô]óŸ[òXõJ[ô]ãò[ŸJN¬àú‹Ÿ\‹^W›[õÿ⁄ 
N¬à‹[◊‹Ÿ]Ÿ\ôX›[€äî‘”—’’P“‘î’‘S◊”S—W”’UU
N¬à‹[◊‹Ÿ]€]ô[
î‘”—’’P“‘î’
N¬àT‘”—“JQÀï›X⁄€€ùõ€\àŸôà
[[àô\Ÿ]
HäN¬àBà» à›Ÿ\àÿ]ö[ôŒà⁄\»ŸHô]ô\à\ŸKàTÕÃåLZX‹õ‹€ôHQ»
Lê»
NàH€ŸX»ö]ô\â‹»›€à›‹à
àŸ\]Y[òŸH
ZX‹ÀöX\ÀQÀ€ÿ⁄‹»›Ÿ\ôY›€äKàSRNçN[›[€àŸ[ú€‹à
êäNàŸ[ú€‹ú»›^HŸôà[ôà
à]»[ù\õò[àRà‹ÿ⁄[]‹à\»›‹Y
’ìHö]
KàZ\‹⁄[ô»⁄\»ù\›»õ›[ú›Ÿ\ãà
ã¬àLò◊€X\›\óÿù\◊⁄[ôW›ù\»Hú‹⁄Lò◊ŸŸ]⁄[ôJ
N¬àLò◊€X\›\óŸ]ó⁄[ôW›¬àLò◊Ÿ]öXŸWÿ€€ôöY◊›Ÿô»H»ô]óÿYó€[ô›HLê◊–Qó–íU”SóÕÀô]öXŸWÿYô\‹»Húÿ€‹‹YY⁄àHLN¬à[ù⁄◊ÿY»H⁄◊⁄[]HH¬à⁄Yà””ëíQ◊’SPSëT’–ì–Të”—MMàYà

H» à
HKçMZ[ò⁄õÿ\ô\»õ»TÕÃåLàX]ôH[€ôJH
ã¬àŸ[ŸBàYà
ù\»	âàLò◊€X\›\óÿù\◊ÿYŸ]öXŸJù\À	òŸôÀ	ô
HOHT‘”“ H¬àŸ[ôYÇà›]X»€€ú›Z[ù›Ÿ\V◊VÃóHH»ÃÀôüKÃôüKÃKôüKÃKôüKÃãôüKÃÀôüKàÃÃKÃKŸüKÃãﬂHN¬à⁄◊ÿY»HN¬àõ‹à
[ú⁄Y€ôYHH»H⁄^ô[ŸàŸ\H»⁄^ô[ŸàŸ\VÃN»J  HYà
Lò◊€X\›\ó›ò[ú€Z]
Ÿ\V⁄WKãL
HOHT‘”“ H⁄◊ÿY»H¬àLò◊€X\›\óÿù\◊‹õWŸ]öXŸJ
N¬àBàŸôÀô]öXŸWÿYô\‹»Hêé¬àYà
ù\»	âàLò◊€X\›\óÿù\◊ÿYŸ]öXŸJù\À	òŸôÀ	ô
HOHT‘”“ H¬àZ[ù›ôY»HãàH¬àYà
Lò◊€X\›\ó›ò[ú€Z]‹ôXŸZ]ôJ	úôYÀK	ùãKL
HOHT‘”“ H¬àZ[ù›ÃVÃóHH»N» à’ìŒàXÿŸ[\õ€Y]\à[ôﬁ\õ»Ÿôà
ã¬àZ[ù›ÃñÃóHH»ã
Z[ù›
JàJHN» à’ìNàŸ[ú€‹ë\ÿXõH
ã¬à⁄◊⁄[]HHLò◊€X\›\ó›ò[ú€Z]
ÃKãL
HOHT‘”“»	âàLò◊€X\›\ó›ò[ú€Z]
ÃããL
HOHT‘”“Œ¬àBàLò◊€X\›\óÿù\◊‹õWŸ]öXŸJ
N¬àBàT‘”—“JQÀï[ù\ŸY⁄\»›Ÿ\ôY›€éàZX‹õ‹€ôHQ»	\À[›[€àŸ[ú€‹à	\»ã⁄◊ÿY»»ûY\»ààõõ»[ú›Ÿ\àã⁄◊⁄[]H»ûY\»ààõõ»[ú›Ÿ\àäN¬àBà◊‹›ö\HX\ÿÿ\◊€X[ÿ ’íT–ñUTÀPS–◊––T—PHPS–◊––T“SïTìêS
N¬à◊‹⁄›€àHX\ÿÿ\◊ÿÿ[ÿ ‘êSW’»
à‘êSW“⁄^ô[ŸäZ[ùMó›
KPS–◊––T‘‘TêSJN¬à◊‹ôXYHHX\ÿÿ\◊ÿÿ[ÿ ‘êSW’»
à‘êSW“⁄^ô[ŸäZ[ùMó›
KPS–◊––T‘‘TêSJN¬à◊‹ôXYW€]HŸ[X\‹ôP‹ôX]S]]^

N¬àÿ‹ôY[ó⁄[ö]

N¬Çàﬁ\◊›[YWŸúõ€W‹ù 
N» àôYõ‹ôHHö\ú›—‹ö]\ŒàôX[ö[H]\»
ã¬à\‹Ÿ\úó›ŸŸ\úàHú‹‹Ÿÿ\ô€[›[ù

N¬àõ‹à
[ù][\HN»][\»	âÇà
ŸŸ\úàOHT‘—Tîó“SïêSQ–‘ê»ŸŸ\úàOHT‘—Tîó’SQS’U
N»
 ÿ][\
H¬àT‘”—’ QÀî—ÿ\ô[ö]ò[ú⁄Y[ù\úõ‹à	\Œ»ô]ûH	Yã\‹Ÿ\úó›◊€ò[YJŸŸ\úäK][\
N¬àï\⁄—[^JT◊’◊’P“‘ çL
JN¬àŸŸ\úàHú‹‹Ÿÿ\ô€[›[ù

N¬àBàYà
ŸŸ\úàOHT‘”“ H»ŸŸXWÿ]X⁄

N»Ÿ€‹ôÿ[ö\ŸJ
N»Bà◊‹Ÿ€⁄»HŸŸ\úàOHT‘”“Œ¬à◊‹ŸŸ\úàHŸŸ\úé¬àYà
ŸŸ\úàOHT‘”“ HT‘”—’ QÀî—ÿ\ô[›[ùô]\õôY	\»ã\‹Ÿ\úó›◊€ò[YJŸŸ\úäJN¬à[ŸHYà
ú‹‹Ÿÿ\ô
BàT‘”—“JQÀî—ÿ\ôà	\À	KåYà–àãú‹‹Ÿÿ\ôOò⁄Yõò[YKà
›XõJXú‹‹Ÿÿ\ôOò‹Ÿòÿ\X⁄]H
àú‹‹Ÿÿ\ôOò‹ŸúŸX›‹ó‹⁄^ôH»YNJN¬Çà⁄Yà—V‘ï’T’à» à”ëKS—ëà
åçãLLKLåäNà€‹HHô]Ÿ\›\»€€‹à^‹ù»‹Ÿÿ\ô‹õ€\Àÿ€€‹óŸ[óŸ^‹ùòö[àõ‹àH›€ô\â‹»\›
ã¬àTà
ôH‹[ô\äã‹Ÿÿ\ôŸ^‹ù»äN¬à⁄\àô\›ŒMóHHàé¬à›ùX›\ô[ù
ôN¬à⁄[H
	âà
HHôXY\ä
JHOHïS
H¬àT‘”—“JQÀô^‹ùŒà	\»ãKOô€ò[YJN¬àYà
\›õò€\
KOô€ò[YKò€€‹óŸ[ó»ãJH	âà›ú›äKOô€ò[YKãúÿ]àäH	âà›ò€\
KOô€ò[YKô\›
Hà
Bà€úö[ùäô\›⁄^ô[Ÿàô\›â\»ãKOô€ò[YJN¬àBàYà

H€‹ŸY\ä
N¬àíSH
ò⁄»Hõ‹[äã‹Ÿÿ\ô‹õ€\Àÿ€€‹óŸ[óŸ^‹ùòö[àãúòàäN¬àYà
⁄ H»ò€‹ŸJ⁄ N»T‘”—“JQÀë^‹ù\›à€€‹óŸ[óŸ^‹ùòö[à[ôXYH\ôHäN»Bà[ŸHYà
ô\›ÃJH¬à⁄\à‹ò÷ÃLéN»€úö[ùä‹òÀ⁄^ô[Ÿà‹òÀã‹Ÿÿ\ôŸ^‹ùÀ…\»ãô\›
N¬àíSH
ôöHHõ‹[ä‹òÀúòàäK
ôõ»Hõ‹[äã‹Ÿÿ\ô‹õ€\Àÿ€€‹óŸ[óŸ^‹ùòö[àãùÿàäN¬àZ[ù›
òàHX\ÿÿ\◊€X[ÿ ÃçÕéPS–◊––T‘‘TêSJN¬à⁄^ôW››Håé¬à⁄[H
öH	âàõ»	âàà	âà
åàHúôXY
ãKÃçÕéöJJHà
H›
œHù‹ö]JãKåãõ N¬àYà
öJHò€‹ŸJöJN¬àYà
õ Hò€‹ŸJõ N¬àúôYJäN¬àT‘”—“JQÀë^‹ù\›à	\»Oà‹Ÿÿ\ô‹õ€\Àÿ€€‹óŸ[óŸ^‹ùòö[à
	]Hû]\ Hã‹òÀ
[ú⁄Y€ôY
]›
N¬àBàBàŸ[ôYÇà◊‹‹◊Ÿ]àHú‹ÿ]Y[◊ÿ€ŸX◊‹‹XZŸ\ó⁄[ö]

N¬àYà
◊‹‹◊Ÿ]äH¬à\‹ÿ€ŸX◊Ÿ]ó‹ÿ[\W⁄[ôõ◊›ú»H»úÿ[\W‹ò]HHUQS◊‘êUKò⁄[õô[HKòö]◊‹\ó‹ÿ[\HHMàN¬à\‹ÿ€ŸX◊Ÿ]ó€‹[ä◊‹‹◊Ÿ]ã	ôú N¬à\‹ÿ€ŸX◊Ÿ]ó‹Ÿ]€›]›õ€
◊‹‹◊Ÿ]ã”—P◊’ì”SQJN¬à\⁄–‹ôX]T[õôY–€‹ôJ]Y[◊›\⁄Àò]Y[◊›\⁄»ãMãïSÀ	ú◊ÿ]Y[◊›\⁄◊⁄
N» à»
ÿ\» NàXõ›ôHH\‹^H

H[ôZH
JH\⁄‹»HöY»ÿ‹ôY[à⁄[ôŸ\»›\ùôY][ôH€›[ô›]\ôY
åçãLLKLå H
ã¬àBÇà◊Ÿ‹ò[HHX\ÿÿ\◊ÿÿ[ÿ ‘êSW’»
à‘êSW“⁄^ô[ŸäZ[ùMó›
KPS–◊––T‘‘TêSJN¬à◊€›õ‹€€HX\ÿÿ\◊ÿÿ[ÿ ’ì‘”’À’ì‘“VëKPS–◊––T‘‘TêSJN¬àú◊€‹[ä
N» àX\Hì”H›‹ôHõ›»
Ÿ‹»]»⁄^ôK‹à⁄Hõ›
H
ã¬à⁄Yà‘ì”TëP’Çà» à”ëKS—ëà
åçãLLKLåäNàôXŸZ]ôHö[\»úõ€HH€€\]\éàîì”QíSHHà
»ò[YVÕçH
»⁄^ôHLÃã[à⁄[ö‹¬à
àê“»àŸôàLÃààLÃà]V€óHõùàLÃé»XX⁄⁄[ö»\»[ú›Ÿ\ôYì“»à‹àëTàà
H€€\]\àô\Ÿ[ô N¬à
àêS”ëHHà[ôÀà‹ö][à»‹Ÿÿ\ô‹õ€\Àœò[YOãù\ô[ò[YY⁄[à€€\]KàÿZ]»å»õ‹àH›\ùà
ã¬àö[ùäîì”TëP’àëPQWàäN¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬à\‹€Ÿ◊€]ô[‹Ÿ]
äàãT‘”—◊”ì”ëJN¬à\ÿó‹Ÿ\öX[⁄ùY◊Ÿö]ô\óÿ€€ôöY◊›XŸô»HT–ó‘—TíPS“ïQ◊—íUëTó–””ëíQ◊—QêUS

N¬àXŸôÀúûÿùYôô\ó‹⁄^ôHHMåŒ»XŸôÀùÿùYôô\ó‹⁄^ôHHLç¬àYà
\ÿó‹Ÿ\öX[⁄ùY◊Ÿö]ô\ó⁄[ú›[
	ùXŸô HOHT‘”“ H¬àZ[ù›
òùYàHX\ÿÿ\◊€X[ÿ Mà
»MãPS–◊––T“SïTìêS
N¬àŸYö[ôHñ
ã\ H

[ù
]\ÿó‹Ÿ\öX[⁄ùY◊‹ôXYÿû]\ 

K
äKT◊’◊’P“‘ \ JJBàŸYö[ôHñS
ã\ H
»[ùŸ»H€àH
[ù
JäN»⁄[H
Ÿ»€äH»[ù‹àHñ

Z[ù›
äJ
H
»ŸÀ€àHŸÀ
\ JN»Yà
‹àH
HúôXZŒ»Ÿ»
œH‹é»HŸŒ»JBàZ[ù›XY⁄X÷ŒN¬à[ùç›[ù[H\‹›[Y\óŸŸ]›[YJ
H
»å¬à⁄[H
ùYà	âà\‹›[Y\óŸŸ]›[YJ
H[ù[
H¬àYà
ñS
XY⁄XÀL
HOH
H€€ù[ùYN¬àYà
[Y[X€\
XY⁄XÀêS”ëHHã
JHúôXZŒ¬àYà
Y[X€\
XY⁄XÀîì”QíSHHã
JH€€ù[ùYN¬à⁄\àò[YVÕçWHHÃN»Z[ùÃó›⁄^ôHH¬àYà
ñS
ò[YKçå
HOHçñS
	ú⁄^ôKå
HOH
HúôXZŒ¬à⁄\à]ÃMåK\ÃMéN¬à€úö[ùä]⁄^ô[Ÿà]ã‹Ÿÿ\ô‹õ€\À…\»ãò[YJN»€úö[ùä\⁄^ô[Ÿà\â\Àù\ã]
N¬àíSH
ôàHõ‹[ä\ùÿàäN¬àZ[ùÃó›€›H¬à⁄[H
à	âà€›⁄^ôJH¬àZ[ù›ñÃLN¬àŸYö[ôHêR €ŸJH»»Z[ù›ŸÃçMóN»⁄[H
ñ
Ÿ⁄^ô[ŸàŸå
Hà
HﬂH\ÿó‹Ÿ\öX[⁄ùY◊›‹ö]Wÿû]\ €ŸKã‹ùPV—SVJN»H⁄[H

BàYà
ñS
ãLÃ
HOHLY[X€\
ãê“»ãäJH»êR ëLHäN»€€ù[ùYN»BàZ[ùÃó›Ÿôãé»Y[X‹J	õŸôãà
»ã
N»Y[X‹J	õãà
»ã
N¬àZ[ùÃó›¬àYà
ààMàŸôàOH€›
H»êR ëLàäN»€€ù[ùYN»BàYà
ñS
ùYããÃ
HOH
[ù
[àñS
	öÃ
HOH
H»êR ëL»äN»€€ù[ùYN»BàZ[ùÃó›HåMçåLÕåçå]N»õ‹à
Z[ùÃó›àH»àé»ä  HH
àùYñ⁄óJH
àMçÕÕÕåN]N¬àYà
OH
H»êR ëMäN»€€ù[ùYN»BàYà
ù‹ö]JùYãKãäHOHäH»êR ëMHäN»€€ù[ùYN»Bà€›
œHé¬à\ÿó‹Ÿ\öX[⁄ùY◊›‹ö]Wÿû]\ ì“»ãã‹ùPV—SVJN¬àBàYà
äHò€‹ŸJäN¬àYà
€›OH⁄^ôJH»ô[[›ôJ]
N»ô[ò[YJ\]
N»\ÿó‹Ÿ\öX[⁄ùY◊›‹ö]Wÿû]\ î–UëQHHHã‹ùPV—SVJN»Bà[ŸH»ô[[›ôJ\
N»\ÿó‹Ÿ\öX[⁄ùY◊›‹ö]Wÿû]\ ëêRSQHHã‹ùPV—SVJN»Bà[ù[H\‹›[Y\óŸŸ]›[YJ
H
»å¬àBà›[ôYàñà›[ôYàñSàúôYJùYäN¬àï\⁄—[^JT◊’◊’P“‘ Ã
JN¬àBà\‹€Ÿ◊€]ô[‹Ÿ]
äàãT‘”—◊“Sëì N¬àBàŸ[ôYÇà⁄Yà‘ì”VëTÇà» à”ëKS—ëà
åçãLLKLåJNàŸ[ôì”Hö[\»»H€€\]\à›ô\àT–ãò]À[à⁄X⁄ŸY–à⁄[ö‹»
ã¬à àåçãLLKLåà
ŸX€€ôù[äNà]ô\ûHì”H⁄]ö^Hà[à]»ò[YH^Ÿ\H[ô€\⁄€ôH[ôXYH€‹YY
ã¬à›]X»V‘êSW–î‘◊–Uà⁄\àò[Y\÷ŒVÕçN»›]X»€€ú›⁄\à
ëíST÷ŒN»[ùôàH¬à»Tà
ôH‹[ô\äã‹Ÿÿ\ô‹õ€\»äN»›ùX›\ô[ù
ôN¬à⁄[H
	âà
HHôXY\ä
JHOHïS	âàôà
BàYà
ò[YW⁄\ KOô€ò[YKö^HäH	âà›òÿ\ŸX€\
KOô€ò[YKò€€‹ó⁄^WŸ[ãòö[àäH	âà›õ[äKOô€ò[YJHç
H¬à€úö[ùäò[Y\÷€ôóKçâ\»ãKOô€ò[YJN»íST÷€ôóHHò[Y\÷€ôóN»ôä Œ»BàYà

H€‹ŸY\ä
N»Bàö[ùäîì”VëTà’TïàäN¬àï\⁄—[^JT◊’◊’P“‘ Ã
JN¬à\‹€Ÿ◊€]ô[‹Ÿ]
äàãT‘”—◊”ì”ëJN¬à\ÿó‹Ÿ\öX[⁄ùY◊Ÿö]ô\óÿ€€ôöY◊›XŸô»HT–ó‘—TíPS“ïQ◊—íUëTó–””ëíQ◊—QêUS

N¬àXŸôÀùÿùYôô\ó‹⁄^ôHHMåŒ¬àYà
\ÿó‹Ÿ\öX[⁄ùY◊Ÿö]ô\ó⁄[ú›[
	ùXŸô HOHT‘”“ H¬àZ[ù›
òùYàHX\ÿÿ\◊€X[ÿ Mà
»MãPS–◊––T“SïTìêS
N¬àõ‹à
[ùöHH»ùYà	âàöHôé»öJ  H¬à⁄\à]ŒMóN»€úö[ùä]⁄^ô[Ÿà]ã‹Ÿÿ\ô‹õ€\À…\»ãíST÷ŸöWJN¬àíSH
ôàHõ‹[ä]úòàäN»Yà
YäH€€ù[ùYN¬àúŸYZ ã—QR◊—Së
N»Z[ùÃó›⁄^ôHH
Z[ùÃó›
Yù[
äN»úŸYZ ã—QR◊‘—U
N¬àZ[ù›ñŒ
»ç
»HHîì”QíSHHé¬àY[\Ÿ]
à
»ç
N»€úö[ùä
⁄\à
äZà
»çâ\»ãíST÷ŸöWJN»Y[X‹Jà
»Ãã	ú⁄^ôK
N¬à\ÿó‹Ÿ\öX[⁄ùY◊›‹ö]Wÿû]\ ã⁄^ô[Ÿàã‹ùPV—SVJN¬àõ‹à
Z[ùÃó›ŸôàH»Ÿôà⁄^ôN»Ÿôà
œHMäH¬àZ[ùÃó›àH⁄^ôHHŸôàMà»⁄^ôHHŸôààMé¬àY[X‹JùYãê“»ãäN»Y[X‹JùYà
»ã	õŸôã
N»Y[X‹JùYà
»ã	õã
N¬àYà
úôXY
ùYà
»LKãäHOHäHúôXZŒ¬àZ[ùÃó›HåMçåLÕåçå]N»õ‹à
Z[ùÃó›àH»àé»ä  HH
àùYñÃL
»óJH
àMçÕÕÕåN]N¬àY[X‹JùYà
»L
»ã	ö
N¬à\ÿó‹Ÿ\öX[⁄ùY◊›‹ö]Wÿû]\ ùYãM
»ã‹ùPV—SVJN¬àBàò€‹ŸJäN¬àBà\ÿó‹Ÿ\öX[⁄ùY◊›‹ö]Wÿû]\ êS”ëHHã‹ùPV—SVJN¬àï\⁄—[^JT◊’◊’P“‘ L
JN¬àBà\‹€Ÿ◊€]ô[‹Ÿ]
äàãT‘”—◊“Sëì N¬àBàŸ[ôYÇà⁄Yà—Uì—¬à» àò]\ûHX\ûH›ô\àT–à
åçãLLKLåJNàö[ù‹Ÿÿ\ôÿò]ŸÀò‹›à]›\ù]\€»]ÿ[àôHôXY⁄]›]à
àZ⁄[ô»H—ÿ\ô›]
H][ò⁄\â‹»Ÿ\öX[Ÿ»\»ôX€‹ôY€àH€€\]\äH
ã¬àíSH
ôàHõ‹[äã‹Ÿÿ\ô€Ÿ‹Àÿò]ŸÀò‹›àãúàäN¬àYà
äH¬à⁄\à[ôVÃMåN¬àö[ùäêêUPTñHëQ“SóàäN¬à[ùàH¬à⁄[H
ôŸ] [ôK⁄^ô[Ÿà[ôKäJH»ö[ùäêêUPTñH	\»ã[ôJN»Yà


 €à	àÃJHOH
Hï\⁄—[^JT◊’◊’P“‘ å
JN»Bàö[ùäêêUPTñHSë
	Y[ô\ WàãäN¬àò€‹ŸJäN¬àBàBà»íSH
ô»Hõ‹[äã‹Ÿÿ\ô€Ÿ‹ÀŸõ\⁄ÿ]ô\ÀùãúàäN» àHÿ[Y\…»›€àõ\⁄ÿ]ô\»
\ò⁄\ŸH\› H
ã¬àYà
 H»⁄\à[ôVÕÃåN»ö[ùäëìT“—»ëQ“SóàäN»⁄[H
ôŸ] [ôK⁄^ô[Ÿà[ôK JHö[ùäëìT“—»	\»ã[ôJN»ö[ùäëìT“—»SëàäN»ò€‹ŸJ N»BàBà»íSH
ô»Hõ‹[äã‹Ÿÿ\ô€Ÿ‹À⁄Ÿ^\ÀùãúàäN» ààú›^\»[àXY€õ‹›X‹»
åçãLLKLçJH
ã¬àYà
 H»⁄\à[ôVÃåN»ö[ùäí—VS—»ëQ“SóàäN»⁄[H
ôŸ] [ôK⁄^ô[Ÿà[ôK JHö[ùäí—VS—»	\»ã[ôJN»ö[ùäí—VS—»SëàäN»ò€‹ŸJ N»BàBà»íSH
ô»Hõ‹[äã‹Ÿÿ\ô€Ÿ‹À‹[ÿ⁄‹ÀùãúàäN» àHÿ⁄»\›úõ€HH\›[YHH]€\
ã¬àYà
 H»⁄\à[ôVÃMåN»ö[ùäîS–“‘»ëQ“SóàäN»⁄[H
ôŸ] [ôK⁄^ô[Ÿà[ôK JHö[ùäîS–“‘»	\»ã[ôJN»ö[ùäîS–“‘»SëàäN»ò€‹ŸJ N»BàBà»íSH
ô»Hõ‹[äã‹Ÿÿ\ô€Ÿ‹À€Y[ù\€Y\ùãúàäN¬àYà
 H»⁄\à[ôVÕN»ö[ùäìQSïT”QTëQ“SóàäN»⁄[H
ôŸ] [ôK⁄^ô[Ÿà[ôK JHö[ùäìQSïT”QT	\»ã[ôJN»ö[ùäìQSïT”QTSëàäN»ò€‹ŸJ N»BàBàŸ[ôYÇà»T›]»›¬àYà
W‹›]◊‹ôXY
	ú›
JBàT‘”—“JQÀî›Ÿ\àõŸö[\éà€Y\	[\ÀYN	[\õX^	[‹Lç	[€Y\»	[ôYù\ŸY	[ãà›ùÃK›ùÃWK›ùÃóK›ùÃ◊K›ò€ù›úôZäN¬àBà◊‹€ò\HX\ÿÿ\◊€X[ÿ ⁄^ô[Ÿä[]JH
»–UëW‘””–ñUT»
»–UëW—‘êSW–ñUTÀPS–◊––T‘‘TêSJN¬à◊‹◊€€àH◊‹€ò\OHïS» àõ\⁄YŸH›‹ôNàYŸ\»\ôHZŸ[à\»Hÿ[YHôYY»[H
ã¬àT‘”—“JQÀî‘êSHúôYHYù\àŸ]\à	]Hû]\»ã
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T‘‘TêSJJN¬àT‘”—“JQÀí[ù\õò[êSHúôYH	]Hû]\À\ôŸ\›PHõÿ⁄»	]Hû]\»
HY[ùHÿ‹ôY[àôYY»é–äHãà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
K
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T—PHPS–◊––T“SïTìêS
JN¬Çà⁄Yà–ëSê“àù[óÿô[ò⁄

N¬àŸ[ôYÇà⁄Yà’NëSê“àù[ó›Nÿô[ò⁄

N¬àŸ[ôYÇà àHÃM»[ùY‹ò][€à⁄[ôŸ\»[ù\õò[‘êSH]òZ[Xö[]Kàô\Ÿ\ùôBà
à[õ›Y⁄[ù\õò[Y[[‹ûHõ‹àHRH\⁄»›X⁄‹»ôYõ‹ôH‹ôX][ô»[KÇà
àH€€›\à[][]‹à›]H\»õ›ôY[à›\ùY]\»⁄[ùà
ã¬àYà
◊Ÿ[]WÿùYà	âà\‹‹ó⁄[ù\õò[
◊Ÿ[]WÿùYäH	âÇà
X\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T“SïTìêSPS–◊––TŒíU
HçMÕààX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêSPS–◊––TŒíU
HÃçÕé
JH¬à[]H
ô^\õò[HX\ÿÿ\◊ÿÿ[ÿ K⁄^ô[Ÿä[]JKPS–◊––T‘‘TêSHPS–◊––TŒíU
N¬àYà
^\õò[
H¬àX\ÿÿ\◊ŸúôYJ◊Ÿ[]WÿùYäN¬à◊Ÿ[]WÿùYàH^\õò[¬àT‘”—’ QÀì[›ôY€€›\à[][]‹à›]H»‘êSH»ô\Ÿ\ùôHRH›X⁄‹»äN¬àBàBà◊‹ô\Ÿ[ù‹ô\HHŸ[X\‹ôP‹ôX]Pö[ò\ûJ
N¬àò\ŸU\W›\‹^W€⁄»H\⁄–‹ôX]T[õôY–€‹ôJ\‹^W›\⁄Àô\‹^W›\⁄»ãMãïSïS
N¬à à‹[ö[ô»[à€àì”Hò]ô\úŸ\»H][ò⁄\ãÿY\à[ôì”H›‹ôH€à\¬à
à›X⁄Àà–àYù€õHKç–àúôYHôYõ‹ôHÿY[ô»[ô›ô\ôõ›ŸY\ôKà
ã¬àò\ŸU\W›ZW€⁄»H\⁄–‹ôX]T[õôY–€‹ôJZW›\⁄ÀùZW›\⁄»ãMåŒïSK	ú◊›ZW›\⁄◊⁄
N¬àT‘”—“JQÀì][ò⁄\à\⁄‹Œà\‹^OI[ZOI[[ù\õò[I]H\ôŸ\›I]Hãà
€ô Y\‹^W€⁄À
€ô ]ZW€⁄Àà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]ŸúôYW‹⁄^ôJPS–◊––T“SïTìêS
Kà
[ú⁄Y€ôY
ZX\ÿÿ\◊ŸŸ]€\ôŸ\›ŸúôYWÿõÿ⁄ PS–◊––T“SïTìêSPS–◊––TŒíU
JN¬àYà
\◊‹ô\Ÿ[ù‹ô\H\‹^W€⁄»OHT‘»ZW€⁄»OHT‘ H¬àT‘”——JQÀì][ò⁄\à\⁄»[ÿÿ][€àòZ[YäN¬àBüB