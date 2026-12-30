"""Run the firmware's native UI layout and keyboard routines on the host."""
from pathlib import Path
import subprocess
import tempfile

main = Path(__file__).resolve().parents[1] / "main"
src = (main / "main.c").read_text()


def section(start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


harness = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "font_monocraft_grid.h"
#define VL 160
#define SCR_W 480
#define RGB565(r,g,b) (((r)>>3)<<11 | ((g)>>2)<<5 | ((b)>>3))
#define swatch_grid_row(...) ((void)0)
static uint8_t s_vlcd[VL*VL];
static int s_size_q, s_area, s_ax, s_theme_dark, s_round_corners, s_menu_bar;
static bool s_touch_keyboard, s_keys;
static bool s_vlcd_direct;
static int s_border_ink, s_menu_border_ink;
static int px, py, tick, input, down;
static bool touch_panel(int *x,int *y);
static void menu_case(char *out,size_t n,const char *s) { snprintf(out,n,"%s",s); }
#define vlcd_clear(...) ((void)0)
#define vlcd_clock() ((void)0)
#define vlcd_battery() ((void)0)
#define vlcd_present() ((void)0)
#define touch_enable(...) ((void)0)
#define esp_timer_get_time() (tick*20000LL)
#define vTaskDelay(...) assert(++tick < 100)
static int keys_poll(void);
static int lines;
static char paragraph[1024];
static void grid_text(const char *s,int x,int y,int scale,int right,int ink,bool align) {
    assert(x==16 && right==464 && scale==1 && strlen(s)<=18 && y+44<=424);
    assert(strlen(paragraph)+strlen(s)+2<sizeof paragraph);
    if (lines++) strcat(paragraph," ");
    strcat(paragraph,s);
}
#include "ui_page.h"
'''
for icon in ("IC_CAMERA", "IC_CANCEL", "IC_MISTAKE"):
    harness += section("#define " + icon + " ", "\n") + "\n"
harness += section('static __attribute__((noinline, optimize("Os"))) void vlcd_text(', "/* Power saving")
harness += section("enum { NATIVE_BAR_X =", "static void vlcd_clear")
harness += section("typedef struct { char text[40]", "static void swatch_grid_row")
harness += section("static bool s_native_list_cards;", "static bool s_medium_tight")
harness += section("static uint16_t shell_ink(uint16_t bg, int mode)\n{", "static uint16_t border_ink(uint16_t bg) {")
harness += section("static int lum565(uint16_t c) ", "static void theme_cust_save(void)\n{")
harness += section("static uint16_t native_mid_heading", "static void compose_menu_row")
harness += section("static bool touch_point(", "static bool text_entry(")
harness += section("static bool text_entry(", "\n}\n") + "\n}\n"
harness += section("static void qr_field(", "static void qr_picture(")
harness += r'''
#define IC_WIFI ""
static const char *xfer_hint;
static void update_screen(const char *const *parts,int count,const char *hint) {
    paragraph[0]=0; lines=0; xfer_hint=hint;
    UiParagraph page={parts,count,0,0};
    ui_paragraph_page(&page);
    assert(page.index==count && lines<=8);
}
static bool s_qr_visible;
static int qr_width;
#define EXT_RAM_BSS_ATTR
static int qrcodegen_getSize(const uint8_t *qr) {return qr[0];}
static int qrcodegen_getModule(const uint8_t *qr,int x,int y) {
    return x>=0 && y>=0 && x<qr[0] && y<qr[0];
}
static void ovpic_add(const uint16_t *pixels,int w,int h,int x,int y,int dw,int dh) {
    assert(w==h && dw==dh && dw%w==0 && x*2+dw>=478 && x*2+dw<=480);
    const int gap_top=s_ax+s_area*UI_BODY_Y/480;
    const int gap_bottom=s_ax+s_area*UI_FOOTER/480;
    assert(y>gap_top && y+dh<gap_bottom);
    assert(abs((y-gap_top)-(gap_bottom-y-dh))<=1);
    for(int i=0;i<h;i++) for(int j=0;j<w;j++)
        assert(pixels[i*w+j]==((i==0 || j==0 || i==h-1 || j==w-1)?65535:0));
    qr_width=dw;
}
static void settings_grid_start(const char *title) {assert(!strcmp(title," WI-FI TRANSFER"));s_mono_count=0;}
static void settings_grid_present_hint(const char *hint) {xfer_hint=hint;}
'''
harness += section("static void qr_picture(", "static void qr_screen(")
harness += section("static bool xfer_wants_qr(", "static void xfer_run(void);")
harness += r'''
static const char *s_title_right = "SHELL";
static int target_input, has_game;
static int run_list(const char *title, const char *const *items, int count, int initial) {
    assert(!strcmp(title,"COLOR") && !strcmp(s_title_right,"APPLY TO") && initial==0);
    assert(count==2+has_game && !strcmp(items[count-2],"MENU") && !strcmp(items[count-1],"ALL"));
    if (has_game) assert(!strcmp(items[0],"THIS GAME"));
    return target_input;
}
'''
harness += section("enum { SHELL_TARGET_GAME", "static void shared_shell_save(")
harness += section("#define FRAME_EDGE_PX ", "static bool s_shell_sync")
harness += section("static bool border_rim_pixel(", "/* Status redraws")
harness += r'''
static const int *taps;
static const int *buttons;
static int keys_poll(void) {
    if (buttons) return buttons[tick];
    int result=input; input=0; return result;
}
static bool touch_panel(int *x,int *y) {
    if (!taps) { *x=px; *y=py; return down; }
    if (tick%2) return false;
    int k=taps[tick/2],w,h;
    assert(k>=0 && k<KB_N && s_keyboard_labels[k][0]);
    native_kb_rect(k,x,y,&w,&h);
    *x=s_ax+(*x+w/2)*s_area/384;
    *y=s_ax+(*y+h/2)*s_area/384;
    return true;
}
int main(void) {
    vlcd_text(0,0,IC_CAMERA IC_CANCEL IC_MISTAKE,2);
    assert(s_vlcd[VL+2]==2 && s_vlcd[8]==2 && !s_vlcd[16] && s_vlcd[17]==2);
    memset(s_vlcd,0,sizeof s_vlcd);
    const int sizes[] = {256,384,448,480};
    int hits=0;
    uint16_t row[480], pal[4]={0,1,2,3};
    s_menu_bar = 4;
    const uint16_t dark_custom[] = {0, 0, 0xffff, 0};
    const uint16_t light_custom[] = {0xffff, RGB565(96, 100, 108), 0, 0xdead};
    assert(native_mid_heading(dark_custom) != dark_custom[0]);
    assert(native_mid_heading(light_custom) == light_custom[1]);
    assert(readable(native_mid_heading(dark_custom), native_heading_ink(dark_custom), 40));
    assert(readable(native_mid_heading(light_custom), native_heading_ink(light_custom), 40));
    for (int dark = 0; dark <= 1; ++dark) {
        const uint16_t *theme = dark ? dark_custom : light_custom;
        s_theme_dark = dark;
        s_grid_heading = true;
        s_menu_bar = 4;
        native_card_row(row, 24, theme);
        const uint16_t mid = row[240];
        s_menu_bar = 2;
        native_card_row(row, 24, theme);
        assert(lum565(row[240]) < lum565(mid));
        assert(readable(row[240], native_heading_ink(theme), 40));
    }
    s_menu_bar = 0;
    s_theme_dark = 0;
    s_grid_heading = false;
    s_grid_mark_y = 60 + ZONE_PITCH;
    s_grid_mark_w = 480;
    s_grid_mark_h = ZONE_PITCH;
    native_card_row(row, 92, pal);
    assert(row[48] == pal[3] && row[431] == pal[3]);
    s_grid_mark_w = 0;
    s_size_q = 12;
    const uint16_t footer_pal[] = {0, 0, 0xffff, 0};
    s_mono_count = 1;
    s_mono_lines[0] = (MonoLine){.text="B:Anyway", .y=424, .x=16, .scale=1,
                                 .advance=8, .ink=255};
    int footer_left = 432;
    for (int y = 339; y < 369; ++y) {
        native_card_row(row, y, footer_pal);
        for (int x = 48; x < footer_left; ++x)
            if (row[x]) { footer_left = x; break; }
    }
    assert(footer_left >= 60 && footer_left < 75);
    s_mono_count = 0;
    for (int size=0; size<4; ++size) {
        s_area=sizes[size]; s_ax=(480-s_area)/2; s_size_q=s_area/32;
        for (int secret=0; secret<=1; ++secret) for (int page=0; page<4; ++page) {
            s_kb_secret=secret;
            s_kb_show=false;
            kb_draw("Wi-Fi","Password","secret",page<2?0:page,page==1,0,-1);
            assert(!strcmp(s_keyboard_field,secret?"*****t_":"secret_"));
            assert(!!s_keyboard_labels[KB_EYE][0]==secret);
            for (int k=0;k<KB_N;++k) {
                if (!s_keyboard_labels[k][0]) continue;
                int x,y,w,h,u,v;
                native_kb_rect(k,&x,&y,&w,&h);
                assert(x>=0 && x+w<=384 && y>=48 && y+h<=384);
                px=s_ax+(x+w/2)*s_area/384; py=s_ax+(y+h/2)*s_area/384; down=1;
                assert(touch_point(&u,&v) && kb_hit(u,v)==k);
                ++hits;
            }
            for(int y=0;y<384;++y) {
                memset(row,0xaa,sizeof row);
                native_keyboard_row(row,y,pal);
                for(int x=0;x<48;++x) assert(row[x]==0xaaaa && row[432+x]==0xaaaa);
            }
            s_kb_show=true;
            kb_draw("Wi-Fi","Password","secret",0,false,0,-1);
            assert(!strcmp(s_keyboard_field,"secret_"));
            kb_draw("Wi-Fi","Password","0123456789ABCDEF",0,false,0,-1);
            assert(!strcmp(s_keyboard_field,"23456789ABCDEF_"));
            int u,v;
            px=s_ax-1; assert(!touch_point(&u,&v));
        }
    }
    down=0; input=4;
    char buf[16]="";
    assert(!text_entry("Wi-Fi","Password",buf,sizeof buf));
    assert(!s_keyboard_grid && !s_touch_keyboard);
    const int sequence[]={KB_SHIFT,0,KB_SHIFT,1,KB_SPACE,KB_NUM,0,KB_SHIFT,17,KB_DEL,KB_EYE,KB_OK,-1};
    taps=sequence; tick=0;
    assert(text_entry("Wi-Fi","Password",buf,sizeof buf));
    assert(!strcmp(buf,"Ab 1") && !s_touch_keyboard && !s_keyboard_grid);
    taps=NULL; tick=0; buf[0]=0;
    const int keys[]={1,2,4,4};
    buttons=keys;
    assert(!text_entry("Wi-Fi","Password",buf,sizeof buf) && !buf[0] && tick==3);
    buttons=NULL;
    s_mono_count=0;
    qr_field("255.255.255.255",92);
    qr_field("Az05bC",154);
    assert(!strcmp(s_mono_lines[0].text,"255.255.255.255"));
    assert(!strcmp(s_mono_lines[1].text,"Az05bC"));
    for(int y=0;y<384;++y) native_card_row(row,y,pal);
    const uint8_t qr_image[]={33};
    const char *ip="255.255.255.255", *code="000012";
    assert(!xfer_wants_qr(false,true,0));
    assert(xfer_wants_qr(false,true,2) && xfer_wants_qr(true,true,0));
    assert(!xfer_wants_qr(true,true,2) && !xfer_wants_qr(true,false,2));
    assert(!xfer_wants_qr(false,true,6) && !xfer_wants_qr(false,true,1));
    xfer_screen(ip,code,qr_image,"Ready to transfer.","",true,false);
    assert(strstr(paragraph,ip) && strstr(paragraph,code) && !strcmp(xfer_hint,"B:QR C:Stop"));
    xfer_screen(ip,code,qr_image,"RECEIVING 100%","123456789012345678901234567...",true,false);
    assert(strstr(paragraph,"100%") && strstr(paragraph,"..."));
    for(int size=256;size<=480;size+=32) {
        s_area=size; s_ax=(480-size)/2;
        for(int n=21;n<=33;n+=4) {
            uint8_t image[]={(uint8_t)n};
            xfer_screen(ip,code,image,"","",true,true);
            assert(!strcmp(xfer_hint,"B:Link C:Stop") && !s_mono_count && s_qr_visible);
            assert(qr_width>=size/2);
        }
    }
    assert(!s_transfer_link);
    for(has_game=0;has_game<=1;++has_game) {
        for(target_input=-1;target_input<2+has_game;++target_input) {
            int expected=target_input<0 ? -1 : target_input+!has_game;
            assert(shell_apply_target("COLOR",has_game)==expected);
            assert(!strcmp(s_title_right,"SHELL"));
        }
    }
    s_area=384; s_ax=48; s_round_corners=1;
    assert(!border_rim_pixel(44,240) && border_rim_pixel(45,240));
    assert(!border_rim_pixel(46,45) && border_rim_pixel(240,45));
    s_round_corners=0;
    assert(border_rim_pixel(46,45) && !border_rim_pixel(240,44));
    s_mono_count=1;
    s_mono_lines[0]=(MonoLine){.text="255.255.255.255",.x=16,.y=156,.scale=1,.ink=2,.advance=12};
    s_transfer_link=ip;
    int underlined=0;
    for(int y=0;y<384;y++) {
        native_card_row(row,y,pal);
        if(row[61]==pal[2] && row[62]==pal[2] && row[63]==pal[2] && row[64]==pal[2] && row[65]==pal[2]) {
            int end=61;
            while(end<432 && row[end]==pal[2]) ++end;
            if(end-61==267) ++underlined;
        }
    }
    assert(underlined==2);
    s_transfer_link=NULL; s_mono_count=0;
    xfer_screen(ip,code,NULL,"Ready to transfer.","",true,false);
    assert(!strcmp(xfer_hint,"C:Stop") && strstr(paragraph,code));
    xfer_screen(ip,code,qr_image,"Wi-Fi connection lost.","Stop and reopen File Transfer.",false,false);
    assert(!strstr(paragraph,code) && !strstr(paragraph,ip) && !strcmp(xfer_hint,"C:Stop"));
    lines=0; paragraph[0]=0;
    const char *parts[]={"One\ntwo",NULL,"three",", four","five."};
    UiParagraph msg={parts,5,0,0};
    ui_paragraph_page(&msg);
    assert(!strcmp(paragraph,"One two three, four five."));
    const char *long_parts[]={"abcdefghijklmno", "abcdefghijklmnopqr",
        "abcdefghijklmnopqr","abcdefghijklmnopqr","abcdefghijklmnopqr",
        "abcdefghijklmnopqr","abcdefghijklmnopqr","abcdefghijklmnopqr","last"};
    msg=(UiParagraph){long_parts,9,0,0}; lines=0; paragraph[0]=0;
    ui_paragraph_page(&msg);
    assert(lines==8 && msg.index==8);
    ui_paragraph_page(&msg);
    assert(lines==9 && msg.index==9 && strstr(paragraph," last"));
    printf("PASS: %d key centres, 4 sizes, 4 pages, SSID/password, masking, taps, A/B/C, capture icons, QR fields and notice pagination\n",hits);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "ui-test"
    subprocess.run(["clang", "-std=c11", "-Wno-unknown-attributes", "-O1",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(main), "-x", "c", "-", "-o", str(exe)],
                   input=harness, text=True, check=True)
    subprocess.run([exe], check=True)

# Run the actual SD enumeration functions on an isolated fixture.
scanner = r'''
#include <stdint.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#define MAX_ROMS 256
#define heap_caps_malloc(size, caps) malloc(size)
#define ESP_LOGW(...) ((void)0)
#define EXT_RAM_BSS_ATTR
enum { RF_NAME_MAX = 200, RF_DIR_MAX = 128, RF_PATH_MAX = 16 + RF_DIR_MAX + RF_NAME_MAX };
static char s_rom_file[MAX_ROMS][64], s_rom_dir[MAX_ROMS][RF_DIR_MAX];
static const char *s_rom_real[MAX_ROMS];
static int s_rom_count;
static uint32_t rs_fnv(const uint8_t *data, size_t len) {
    uint32_t h = 2166136261u;
    while (len--) h = (h ^ *data++) * 16777619u;
    return h;
}
static bool rom_image_file(const char *path) { (void)path; return false; }
static bool rom_listed(const char *file) {
    for (int i=0;i<s_rom_count;++i) if (!strcasecmp(s_rom_file[i],file)) return true;
    return false;
}
'''
scanner += section("static char *s_rf_arena;", "static void rom_full_path(")
scanner += section("static bool scan_dir(void)\n{", "\n}\n") + "\n}\n"
scanner += r'''
#define SCR_W 4
#define SCR_H 4
static bool jpg_thumb(const uint8_t *data, size_t n, uint16_t *out, int maxw, int maxh, int *w, int *h) {
    if (n != 1 || data[0] != 'J') return false;
    assert(maxw == 4 && maxh == 4);
    *w = 2; *h = 4;
    for (int i=0;i<8;++i) out[i]=i;
    return true;
}
static bool img_load(const char *path, int w, int h, uint16_t *rgb, uint8_t *a,
                     int *sw, int *sh, char *error, size_t capacity) { return false; }
'''
scanner += section("#define SHELLS_ROOT ", "\n") + "\n"
scanner += section("static bool jpeg_path(", "static __attribute__((noinline, optimize(\"Os\"))) void menu_shell_prepare(void)\n{")
scanner += r'''
static int s_ax=0,s_area=480;
static bool s_power_req;
static int photo_input, touch_step, touch_x;
static int s_keys, release_steps;
static uint8_t keys_poll(void) {if (s_keys) { s_keys=0; ++release_steps; return 0; } return photo_input;}
static bool touch_panel(int *x, int *y) {
    assert(touch_step<3);
    *x=touch_x; *y=430;
    return touch_step++==1;
}
#define vTaskDelay(x) ((void)0)
'''
scanner += section("static bool browser_action_requested(", "static bool photo_view(")
scanner += section("typedef struct {\n    char name[112];\n    bool directory;", "static uint16_t *shell_image_load(")
scanner += section("enum { BROWSER_LIMIT =", "\n") + "\n"
scanner += section("static bool photo_extra(", "\n}\n") + "\n}\n"
scanner += section("static void browser_scan(", "\n}\n") + "\n}\n"
scanner += 'static bool s_shell_sync, s_shell_custom, s_shell_main; static char s_shell_file[112], s_shared_shell_file[112];\n'
scanner += section("typedef enum { BROWSE_FILES", "\n") + "\n"
scanner += r'''
#include <fcntl.h>
#include <unistd.h>
static bool ends_with_ci(const char *, const char *);
static bool s_sd_ok=true, s_usb_drive, s_emu_running;
static int restored;
static void ui_notice(const char *title, const char *const *parts, int count, const char *hint) {
    assert(!strcmp(hint,"B:Overwrite C:Back") && count==4);
    assert(!strcmp(title,"BACKUP") && !strcmp(parts[0],"Fairy") && strstr(parts[2],"KB"));
    assert(strstr(parts[3],"backups"));
}
static void pet_cache_clear(void) { restored++; }
static void tool_msg(const char *title,const char *text,const uint8_t *pic) { }
#define OVL_SIZE 8192
#define OVL_SLOTS 8
#define GRAM_W 128
#define GRAM_H 128
#define EXT_RAM_BSS_ATTR
typedef struct { uint8_t data[65160]; } Emu;
'''
scanner += section("#define SAVE_MAGIC ", "\n") + "\n"
scanner += section("typedef struct { uint32_t magic, emu_size", "static uint8_t *s_snap;")
for key in ("PG_MAGIC ", "PG_MAGIC2 ", "PG_PAGES ", "PG_PARTS ", "RSIG_MAGIC "):
    scanner += section("#define " + key, "\n").split("/*")[0] + "\n"
classic = (main / "classic_game.c").read_text()
scanner += classic[classic.index("uint32_t cls_crc32_add("):classic.index("uint32_t cls_crc32(const void *p, uint32_t n)")]+ "uint32_t cls_crc32(const void *p, uint32_t n) { return cls_crc32_add(0,p,n); }\n"
scanner += section("static void browser_order(", "static void browse_sd(")
scanner = scanner.replace('#include "library_backup.inc"', r'''
static int fail_install;
static int simulate_rename(const char *src, const char *dst) {
    if (fail_install && ends_with_ci(src,"/state.restore.tmp")) {
        errno=EIO;
        return -1;
    }
    return rename(src,dst);
}
#define rename simulate_rename
''' + (main / "library_backup.inc").read_text() + '\n#undef rename\n')
scanner += 'static const char *save_group(const char *romfile) { (void)romfile; return "COLOUR TMGC/ON"; }\n'
scanner += section("static bool save_mkdirs(", "/* Read saves/<rom>.pet")
scanner += section("#define PET_MAX ", "/* Pictures drawn over")
scanner += section("static bool pet_has_ink(", "/* One game's list entry")
scanner += section("static void pet_stamps(", "static uint32_t pet_look(")
pix_code = (main / "pix_menu.inc").read_text()
para_code = (main / "paradise_simple.inc").read_text()
scanner += pix_code[pix_code.index("static bool save_or_backup_exists("):pix_code.index("typedef struct {\n    char magic[4];")]
scanner += para_code[para_code.index("static void paradise_prepare_folder("):para_code.index("static int paradise_scan(")]
scanner += r'''
static bool ends_with_ci(const char *name, const char *tail) {
    size_t n = strlen(name), t = strlen(tail);
    return n >= t && !strcasecmp(name + n - t, tail);
}
'''
scanner += section("static void newest_saved_pet(", "/* LOADING (owner")
scanner += r'''
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>
#define EXT_RAM_BSS_ATTR
#define NVS_READWRITE 1
#define ESP_OK 0
typedef int nvs_handle_t;
static uint16_t saved_default[4];
static bool has_default;
static int nvs_open(const char *ns, int mode, int *h) {
    assert(!strcmp(ns,"zenestui") && mode == NVS_READWRITE);
    *h = 1;
    return ESP_OK;
}
static int nvs_get_blob(int h, const char *key, void *out, size_t *len) {
    assert(h && !strcmp(key,"menudefault") && *len == sizeof saved_default);
    if (!has_default) return -1;
    memcpy(out,saved_default,*len);
    return ESP_OK;
}
static int nvs_set_blob(int h, const char *key, const void *data, size_t len) {
    assert(h && !strcmp(key,"menudefault") && len == sizeof saved_default);
    memcpy(saved_default,data,len);
    has_default = true;
    return ESP_OK;
}
static int nvs_commit(int h) { assert(h); return ESP_OK; }
static void nvs_close(int h) { assert(h); }
'''
scanner += section("#define RGB565(", "\n") + "\n"
scanner += section("#define THEMES_DIR ", "\n") + "\n"
scanner += section("typedef struct { const char *n; uint16_t c[7]; } MenuTheme;", "static __attribute__((noinline, optimize(\"Os\"))) void theme_apply(")
scanner += section("typedef struct { char n[12]; uint16_t c[4]; } ThemeF;", "/* Map only the visible")
scanner += section("static bool theme_export(", "static void theme_save_to_sd(")
scanner += r'''
#define IC_THEME ""
static int action, saves;
static bool allow_low_contrast;
static void theme_apply(void) {}
static void theme_cust_save(void) { ++saves; }
static void theme_save_active(void) { ++saves; }
static bool theme_confirm_low_contrast(void) { return allow_low_contrast; }
static int run_list_with_preview(const char *title, const char *const *items, int count,
                                 int *selected, int delay, void (*preview)(int)) {
    assert(count && items[0]);
    preview(0);
    assert(s_theme==THEME_SH && !memcmp(s_theme_sh,s_tf[0].c,sizeof s_theme_sh));
    return action;
}
'''
scanner += section("static void theme_select_shared(", "static void theme_pick(")
scanner += section("static int lum565(uint16_t c) ", "static void theme_cust_save(void)\n{")
scanner += section("static bool theme_ok(", "static bool theme_confirm_low_contrast(")
scanner += section("static void browser_theme_preview(", "typedef struct {")
scanner += r'''
static const struct { const char *page; int row, answer; } navigation[] = {
    {"LIBRARY",0,0}, {"LIBRARY",0,2}, {"LIBRARY",2,3}, {"LIBRARY",3,1},
    {"PHOTOS",0,2}, {"PHOTOS",2,0}, {"PHOTOS",0,1}, {"PHOTOS",1,-1},
    {"LIBRARY",1,-1}
};
static int nav_step, opened;
static int run_list(const char *title,const char *const *items,int count,int row) {
    assert(nav_step < sizeof navigation/sizeof navigation[0]);
    assert(!strcmp(title,navigation[nav_step].page) && row==navigation[nav_step].row);
    assert(row>=0 && row<count && items[row]);
    return navigation[nav_step++].answer;
}
static void browse_sd(const char *root, BrowserMode mode, bool in_game) {
    const char *expected[]={"/sdcard","/sdcard/saves",THEMES_DIR,SHELLS_ROOT,"/sdcard"};
    const BrowserMode modes[]={BROWSE_FILES,BROWSE_SAVES,BROWSE_FILES,BROWSE_PHOTOS,BROWSE_PHOTOS};
    assert(!in_game && opened<5 && !strcmp(root,expected[opened]) && mode==modes[opened]);
    ++opened;
}
static void screenshots_menu(void) { assert(opened==5); ++opened; }
'''
scanner += section("static void library_photos_menu(", "static __attribute__((noinline, optimize(\"Os\"))) void ui_task(")
scanner = scanner.replace("/sdcard", "sd")
scanner += r'''
int main(int argc, char **argv) {
    if (argc>2) {
        for (int i=2;i<argc;++i) {
            BackupIdentity info;
            if (!backup_identity(argv[i],&info)) {fprintf(stderr,"invalid: %s\n",argv[i]); return 1;}
            printf("%08x ",info.format);
        }
        return 0;
    }
    ShellBrowserEntry rows[BROWSER_LIMIT];
    int n=0;
    if (argc==1) {
    library_menu();
    assert(nav_step==sizeof navigation/sizeof navigation[0] && opened==6);
    browser_scan("sd",rows,&n,true,false,0);
    assert(n==4);
    qsort(rows,n,sizeof *rows,browser_compare);
    assert(!strcmp(rows[2].name,"/nested/Two.bmp") && !strcmp(rows[3].name,"/One.PNG"));
    n=0;
    browser_scan("sd",rows,&n,true,true,0);
    assert(n==5);
    n=0;
    browser_scan("sd",rows,&n,false,false,0);
    qsort(rows,n,sizeof *rows,browser_compare);
    assert(n==3 && rows[0].directory && rows[1].directory && !rows[2].directory);
    }
    assert(scan_dir());
    assert(s_rom_count==(argc>1 ? MAX_ROMS : 4));
    if (argc>1) return 0;
    int long_names = 0;
    for (int i = 0; i < s_rom_count; ++i) {
        if (!s_rom_real[i]) continue;
        assert(strlen(s_rom_file[i]) < 64 && strchr(s_rom_file[i], '~'));
        assert(strlen(rom_real_name(s_rom_file[i])) >= 64 && !strcmp(s_rom_dir[i], "a/b/c/d"));
        for (int j = 0; j < i; ++j) assert(strcasecmp(s_rom_file[i], s_rom_file[j]));
        ++long_names;
    }
    assert(long_names == 2);
    assert(mkdir("sd/skins",0777)==0 || errno==EEXIST);
    FILE *file=fopen("sd/skins/Preview.PNG","wb");
    assert(file && fclose(file)==0);
    n=0;
    browser_scan("sd/skins",rows,&n,true,true,0);
    assert(n==1 && !strcmp(rows[0].name,"/skins/Preview.PNG"));
    assert(mkdir(SHELLS_ROOT,0777)==0);
    assert(rename("sd/skins/Preview.PNG",SHELLS_ROOT "/Preview.PNG")==0);
    char resolved[160];
    assert(shell_stored_path("/skins/CUSTOM SHELLS/COLOUR TMGC/Preview.PNG",resolved,sizeof resolved));
    assert(!strcmp(resolved,SHELLS_ROOT "/Preview.PNG"));
    assert(shell_stored_path("COLOUR TMGC/Preview.PNG",resolved,sizeof resolved));
    assert(shell_stored_path("Preview.PNG",resolved,sizeof resolved));
    assert(!shell_stored_path("/screenshots/Preview.PNG",resolved,sizeof resolved));
    assert(!shell_stored_path("/skins/MENU SHELLS/Missing.PNG",resolved,sizeof resolved));
    photo_input=2;
    assert(browser_action_requested(true));
    photo_input=4;
    assert(!browser_action_requested(true));
    photo_input=0;
    touch_x=30; touch_step=0;
    assert(browser_action_requested(true));
    touch_x=450; touch_step=0;
    assert(!browser_action_requested(true));
    assert(browser_picture("test.PNG") && browser_picture("test.bmp"));
    assert(!browser_picture("not.png.txt") && browser_picture("photo.jpeg") && photo_extra("a.gif"));
    uint16_t pixels[16];
    uint8_t alpha[16];
    char error[64];
    assert(!shell_decode("sd/nested/B.Jpg",pixels,alpha,NULL,NULL,error,sizeof error));
    file=fopen("sd/nested/B.Jpg","wb");
    assert(file && fputc('J',file)!=EOF && fclose(file)==0);
    assert(shell_decode("sd/nested/B.Jpg",pixels,alpha,NULL,NULL,error,sizeof error));
    for (int i=0;i<16;++i) assert(alpha[i]==255 && pixels[i]==2+2*(i/8)+(i%4)/2);
    assert(THEME_DEFAULT==0 && THEME_GREEN==1);
    assert(!strcmp(THEMES[0].n,"DEFAULT") && !strcmp(THEMES[1].n,"GREEN"));
    s_theme=THEME_GREEN;
    assert(!theme_uses_custom_tones());
    s_theme=THEME_DEFAULT;
    assert(theme_uses_custom_tones());
    theme_default_init();
    assert(!memcmp(THEMES[THEME_DEFAULT].c,THEMES[THEME_GREEN].c,sizeof saved_default));
    const uint16_t palette[4]={0xe69a,0x29a4,0x10c3,0x81df};
    char filename[16];
    assert(theme_export(palette,filename,sizeof filename) && !strcmp(filename,"theme_01.txt"));
    assert(theme_export(THEMES[1].c,filename,sizeof filename) && !strcmp(filename,"theme_02.txt"));
    file=fopen("sd/themes.txt","wb");
    assert(file && fputs("Legacy = #000000, #666666, #FFFFFF, #443366\n",file)>=0 && fclose(file)==0);
    assert(themes_read()==3 && !strcmp(s_tf[0].n,"LEGACY") && !strcmp(s_tf[1].n,"THEME_01"));
    assert(!memcmp(s_tf[1].c,palette,sizeof palette));
    assert(!memcmp(s_tf[2].c,THEMES[1].c,sizeof palette));
    assert(rename("sd/themes.txt","sd/skins/themes/themes.txt")==0);
    assert(themes_read()==3 && !strcmp(s_tf[0].n,"LEGACY"));
    assert(rename("sd/skins/themes/themes.txt","sd/themes.txt")==0);
    file=fopen("sd/info.txt","wb");
    assert(file && fputs("Item: 1234567, 123456, 789ABC, 123456\nBad = #ABCDEF,#012345,#abcdef,#000000 extra\n",file)>=0 && fclose(file)==0);
    assert(!theme_read_file("sd/info.txt",s_tf,1));
    s_theme=THEME_SH;
    memcpy(s_theme_sh,palette,sizeof palette);
    action=-1;
    assert(browser_apply_theme("sd/themes.txt",false) && !saves);
    assert(s_theme==THEME_SH && !memcmp(s_theme_sh,palette,sizeof palette));
    action=0;
    assert(browser_apply_theme("sd/themes.txt",false) && saves==1);
    assert(!strcmp(s_theme_sh_n,"LEGACY") && s_theme_sh[0]==0);
    s_theme=THEME_N;
    assert(browser_apply_theme("sd/skins/themes/theme_02.txt",true) && saves==2);
    assert(s_theme==THEME_N && !memcmp(s_theme_cust,THEMES[1].c,sizeof palette));
    file=fopen("sd/low.txt","wb");
    assert(file && fputs("Low = #FFFFFF, #FFFFFF, #FFFFFF, #FFFFFF\n",file)>=0 && fclose(file)==0);
    assert(browser_apply_theme("sd/low.txt",false) && saves==2 && s_theme==THEME_N);
    allow_low_contrast=true;
    assert(browser_apply_theme("sd/low.txt",false) && saves==3 && s_theme==THEME_SH);
    assert(!browser_apply_theme("sd/info.txt",false) && saves==3);
    for (int source=0;source<3;source++) {
        has_default=false;
        memcpy(s_theme_sh,palette,sizeof palette);
        memcpy(s_theme_cust,THEMES[1].c,sizeof palette);
        s_theme=source==0 ? 3 : source==1 ? THEME_N : THEME_SH;
        const uint16_t *expected=source==0 ? THEMES[3].c : source==1 ? s_theme_cust : s_theme_sh;
        s_theme_dark=2;
        theme_default_init();
        assert(has_default && !memcmp(THEMES[THEME_DEFAULT].c,expected,sizeof palette));
        s_theme=THEME_DEFAULT;
        theme_default_init();
        assert(!memcmp(THEMES[THEME_DEFAULT].c,expected,sizeof palette));
    }
    char path[160];
    assert(mkdir("sd/saves",0777)==0 || errno==EEXIST);
    prepare_save_folder("COLOUR TMGC/ON","Fairy.bin","Fairy.bin");
    assert(!access("sd/saves/COLOUR TMGC/ON/Fairy.bin/metadata.txt",F_OK));
    assert(access("sd/saves/COLOUR TMGC/ON/Fairy.bin/state.sav",F_OK));
    prepare_save_folder("COLOUR TMGC/ON","Fairy.bin","Other.bin");
    file=fopen("sd/saves/COLOUR TMGC/ON/Fairy.bin/metadata.txt","rb");
    assert(file && fgets(path,sizeof path,file) && !strcmp(path,"Fairy.bin\n") && fclose(file)==0);
    prepare_save_folder("CLASSIC TMGC","Classic.bin","Classic.bin");
    assert(!access("sd/saves/CLASSIC TMGC/Classic.bin/metadata.txt",F_OK));
    prepare_save_folder("COLOUR TMGC","../bad.bin","bad.bin");
    assert(access("sd/saves/bad.bin",F_OK));
    const char *pix="sd/roms/Pix/fw_pix_party.bin";
    accessory_prepare_folder(pix,false);
    accessory_save_path(pix,false,path,sizeof path);
    assert(!strncmp(path,"sd/saves/Pix/",13) && !strstr(path,"/state.sav"));
    file=fopen(path,"wb");
    assert(file && fputc('P',file)!=EOF && fclose(file)==0);
    accessory_prepare_folder(pix,false);
    accessory_save_path(pix,false,path,sizeof path);
    file=fopen(path,"rb");
    assert(file && fgetc(file)=='P' && fclose(file)==0);
    accessory_save_path_mode(pix,false,path,sizeof path,true);
    assert(strstr(path,"/fw_pix_party-") && strstr(path,"/state.sav") && access(path,F_OK));
    const char *smart="sd/roms/Smart/TMGC_Smart_FW_RAW_[ENG].bin";
    accessory_prepare_folder(smart,true);
    accessory_save_path_mode(smart,true,path,sizeof path,true);
    assert(strstr(path,"sd/saves/Smart/TMGC_Smart_FW_RAW_[ENG]-") && access(path,F_OK));
    paradise_prepare_folder(0x6d7bd5a6,"Para_Glacier.h717rom1.bin");
    paradise_save_path(0x6d7bd5a6,".sav",path,sizeof path,false);
    assert(!strcmp(path,"sd/saves/Paradise/6d7bd5a6.sav"));
    assert(access("sd/saves/Paradise/6d7bd5a6/state.sav",F_OK));
    n=0;
    browser_scan("sd",rows,&n,false,false,0);
    browser_order("sd",rows,n);
    assert(rows[0].directory && !strcmp(rows[0].name,"saves"));
    const int folder=browser_folder_row(rows,n,"ROMS");
    assert(folder>0 && !strcmp(rows[folder].name,"roms"));
    assert(browser_folder_row(rows,n,"missing")==0);
    char game[112];
    assert(browser_save_name("sd/saves/Paradise","6d7bd5a6",game,sizeof game));
    assert(!strcmp(game,"Para Glacier"));
    assert(!browser_save_name("sd/saves","Paradise",game,sizeof game));
    file=fopen("sd/saves/Fairy.sav","wb");
    assert(file && fputc('L',file)!=EOF && fclose(file)==0);
    save_path(path,sizeof path,"Fairy.bin",".sav");
    assert(!strcmp(path,"sd/saves/Fairy.sav"));
    save_output_path(path,sizeof path,"Fairy.bin",".sav");
    assert(!strcmp(path,"sd/saves/COLOUR TMGC/ON/Fairy.bin/state.sav"));
    file=fopen(path,"wb");
    assert(file && fputc('N',file)!=EOF && fclose(file)==0);
    save_path(path,sizeof path,"Fairy.bin",".sav");
    file=fopen(path,"rb");
    assert(file && fgetc(file)=='N' && fclose(file)==0);
    file=fopen("sd/saves/Fairy.sav","rb");
    assert(file && fgetc(file)=='L' && fclose(file)==0);
    save_output_path(path,sizeof path,"Fairy.bin",".age");
    assert(!strcmp(path,"sd/saves/COLOUR TMGC/ON/Fairy.bin/state.age"));
    save_output_path(path,sizeof path,"Fairy.bin",".pet");
    file=fopen(path,"wb");
    assert(file && fclose(file)==0);
    uint32_t before[6], after[6];
    pet_stamps("Fairy.bin", before);
    assert(before[2]==0 && before[4]==UINT32_MAX);
    PetPic pet={.magic=PET_MAGIC,.w=2,.h=1,.px={PET_KEY,PET_KEY}};
    assert(!pet_has_ink(&pet));
    pet.px[1]=0;
    assert(pet_has_ink(&pet));
    file=fopen(path,"wb");
    assert(file && fwrite(&pet,1,12,file)==12 && fclose(file)==0);
    pet_stamps("Fairy.bin", after);
    assert(after[2]==12 && memcmp(before,after,sizeof before));
    file=fopen("sd/saves/Legacy.pet","wb");
    assert(file && fputc('L',file)!=EOF && fclose(file)==0);
    pet_stamps("Legacy.bin", after);
    assert(after[2]==1 && after[0]==UINT32_MAX);
    const char *directory="sd/saves/COLOUR TMGC/ON/Fairy.bin/backups";
    assert(mkdir(directory, 0777)==0);
    file=fopen("sd/saves/COLOUR TMGC/ON/Fairy.bin/backups/state.pet","wb");
    assert(file && fclose(file)==0);
    char newest[160]="";
    time_t timestamp=0;
    newest_saved_pet("sd/saves",0,newest,sizeof newest,&timestamp);
    assert(!strcmp(newest,path));
    const char *source="sd/saves/COLOUR TMGC/ON/Fairy.bin/backups/Fairy_2026-12-29.sav";
    const char *active="sd/saves/COLOUR TMGC/ON/Fairy.bin/state.sav";
    const char *archive="sd/saves/COLOUR TMGC/ON/Fairy.bin/backups/before-restore-001.sav";
    const char *stage="sd/saves/COLOUR TMGC/ON/Fairy.bin/state.restore.tmp";
    char parent[180];
    assert(backup_game_path(source,parent,sizeof parent));
    assert(!backup_game_path(active,parent,sizeof parent));
    assert(!backup_game_path("sd/saves/COLOUR TMGC/ON/Fairy.bin/backups/state.pet",parent,sizeof parent));
    assert(!backup_game_path("sd/roms/ON/Fairy.bin/backups/Fairy.sav",parent,sizeof parent));
    assert(!backup_game_path("sd/saves/COLOUR TMGC/ON/../backups/Fairy.sav",parent,sizeof parent));
    assert(backup_game_path("sd/saves/Paradise/6d7bd5a6/state.bak",parent,sizeof parent));
    assert(backup_game_path("sd/saves/Pix/game/state.sav.bak",parent,sizeof parent));
    assert(backup_game_path("sd/saves/Smart/game/state.sav.bak",parent,sizeof parent));
    uint32_t h[10]={0x31434e54,1,123,20,1,2,3,4,5,0};
    h[9]=cls_crc32(h+4,20);
    file=fopen(active,"wb");
    assert(file && fwrite(h,1,sizeof h,file)==sizeof h && fclose(file)==0);
    h[4]=30; h[9]=cls_crc32(h+4,20);
    file=fopen(source,"wb");
    assert(file && fwrite(h,1,sizeof h,file)==sizeof h && fclose(file)==0);
    photo_input=4; s_keys=2;
    assert(browser_backup(source) && !restored && access(archive,F_OK) && release_steps==1);
    photo_input=2;
    file=fopen(stage,"wb"); assert(file && fclose(file)==0);
    assert(browser_backup(source) && !restored && access(archive,F_OK));
    assert(!remove(stage));
    assert(browser_backup(source) && restored==1);
    assert(!access(source,F_OK) && !access(archive,F_OK) && access(stage,F_OK));
    uint32_t readback[10];
    file=fopen(active,"rb"); assert(file && fread(readback,1,sizeof readback,file)==sizeof readback && fclose(file)==0);
    assert(!memcmp(readback,h,sizeof h));
    file=fopen(archive,"rb"); assert(file && fread(readback,1,sizeof readback,file)==sizeof readback && fclose(file)==0);
    assert(readback[4]==1 && access(path,F_OK));
    h[2]=567;
    file=fopen(source,"wb"); assert(file && fwrite(h,1,sizeof h,file)==sizeof h && fclose(file)==0);
    assert(browser_backup(source) && restored==1);
    h[2]=123; h[9]^=1;
    file=fopen(source,"wb"); assert(file && fwrite(h,1,sizeof h,file)==sizeof h && fclose(file)==0);
    assert(browser_backup(source) && restored==1);
    assert(browser_backup(archive) && restored==2);
    assert(!access("sd/saves/COLOUR TMGC/ON/Fairy.bin/backups/before-restore-002.sav",F_OK));
    const char *old="sd/saves/COLOUR TMGC/ON/Fairy.bin/state.restore.old";
    assert(!rename(active,old));
    file=fopen(stage,"wb"); assert(file && fputc('T',file)!=EOF && fclose(file)==0);
    prepare_save_folder("COLOUR TMGC/ON","Fairy.bin","Fairy.bin");
    assert(!access(active,F_OK) && access(stage,F_OK) && access(old,F_OK));
    file=fopen(active,"rb"); assert(file && fread(readback,1,sizeof readback,file)==sizeof readback && fclose(file)==0);
    assert(readback[4]==1);
    fail_install=1;
    assert(browser_backup(archive) && restored==2 && access(stage,F_OK) && access(old,F_OK));
    file=fopen(active,"rb");
    assert(file && fread(readback,1,sizeof readback,file)==sizeof readback && fclose(file)==0);
    assert(readback[4]==1 && !access(archive,F_OK));
    assert(!access("sd/saves/COLOUR TMGC/ON/Fairy.bin/backups/before-restore-003.sav",F_OK));
    fail_install=0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    sd = Path(tmp) / "sd"
    (sd / "nested").mkdir(parents=True)
    (sd / "roms/a/b/c/d").mkdir(parents=True)
    for file in ("One.PNG", "nested/Two.bmp", "nested/.hidden.png", "nested/A.GIF",
                                  "nested/B.Jpg", "nested/C.jpeg", "roms/base.bin", "roms/a/b/c/d/extra.bin",
                 "roms/a/b/c/d/" + "Tamagotchi-test-" * 6 + "Fairy.bin",
                 "roms/a/b/c/d/" + "Tamagotchi-test-" * 6 + "Magic.bin"):
        with (sd / file).open("wb") as f:
            if file.endswith(".bin"):
                f.truncate(1024 * 1024)
    (sd / "roms/small.bin").touch()
    subprocess.run(["clang", "-std=c11", "-O1", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", "-x", "c", "-", "-o", "scan"],
                   cwd=tmp, input=scanner, text=True, check=True)
    subprocess.run(["./scan"], cwd=tmp, check=True)
    fixtures=main.parents[1] / "work/ui19/sd-organize/backup/saves"
    if fixtures.is_dir():
        samples=[]
        for p in fixtures.rglob("*"):
            if not p.is_file() or p.name.startswith(".") or not p.name.lower().endswith((".sav",".sav.prev",".sav.bak",".bak")):
                continue
            with p.open("rb") as stream:
                if stream.read(4) in (b"TLS1",b"T18S",b"TNC1",b"H717",b"TNAS"):
                    samples.append(p)
        if samples:
            result=subprocess.run(["./scan","inspect",*map(str,samples)],cwd=tmp,text=True,capture_output=True)
            print("Checked real files:", len(samples),result.stderr[:560])
            result.check_returncode()
    for i in range(260):
        with (sd / f"roms/{i}.bin").open("wb") as f:
            f.truncate(1024 * 1024)
    subprocess.run(["./scan", "full"], cwd=tmp, check=True)
    print("PASS: Library navigation, backups, shell paths, photos, nested ROMs, saves, themes and defaults")
