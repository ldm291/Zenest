/* TRANSFER > WI-FI (owner 2026-11-24): a small file manager for the SD card, in any web browser on the same Wi-Fi
 * (phone, tablet or computer, no app). Browse, upload (several files, with progress), download, delete, new folder.
 *
 * Access: a new 6-digit code for every session, shown on Zenest's screen and included in its QR link
 * (http://<address>/?k=<code>); the browser then keeps it as a cookie. After 20 wrong codes no more codes are
 * accepted until the session is restarted. The server only runs while the TRANSFER > WI-FI screen is open.
 *
 * Memory: keep the HTTP and transfer stacks and the 8 KB staging buffer in PSRAM.
 * The SDMMC driver uses its own aligned DMA buffer (sd_dma_attach in main.c)
 * for non-DMA buffers. Never share that buffer directly with the worker. */
#include "file_server.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <strings.h>
#include <sys/stat.h>
#include "esp_http_server.h"
#include "esp_vfs_fat.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "png_out.h"

static const char *TAG = "Zenest-files";
#define ROOT "/sdcard"
#define FBUF 8192
#define MAX_BAD 20

static httpd_handle_t s_srv;
static char s_code[8];
static uint8_t *s_buf;                              /* used only by the transfer task */
/* Transfers run in their own task so the page stays usable meanwhile (owner 2026-11-24: the page froze during a
 * download - the server answers one request at a time). Queued one after the other. */
typedef struct { httpd_req_t *req; esp_err_t (*fn)(httpd_req_t *); } xfer_job_t;
static QueueHandle_t s_jobs;
static TaskHandle_t s_worker;
static volatile bool s_stopping;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static fs_status_t s_st;

static void st_set(const char *what, const char *name, long done, long total, int busy)
{
    const char *base = name ? strrchr(name, '/') : NULL;
    base = base ? base + 1 : (name ? name : "");
    taskENTER_CRITICAL(&s_mux);
    snprintf(s_st.what, sizeof s_st.what, "%s", what);
    snprintf(s_st.name, sizeof s_st.name, "%s", base);
    s_st.done = done; s_st.total = total; s_st.busy = busy;
    s_st.last_us = esp_timer_get_time();
    taskEXIT_CRITICAL(&s_mux);
}
static void st_progress(long done)
{
    taskENTER_CRITICAL(&s_mux);
    s_st.done = done; s_st.last_us = esp_timer_get_time();
    taskEXIT_CRITICAL(&s_mux);
}
static void st_touch(void)
{
    taskENTER_CRITICAL(&s_mux);
    s_st.last_us = esp_timer_get_time();
    taskEXIT_CRITICAL(&s_mux);
}
void file_server_status(fs_status_t *out)
{
    taskENTER_CRITICAL(&s_mux);
    *out = s_st;
    taskEXIT_CRITICAL(&s_mux);
}

/* ---- helpers ---- */
static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static void urldec(char *o, const char *s, size_t n)
{
    size_t k = 0;
    while (*s && k + 1 < n) {
        int c = *s++;
        if (c == '+') c = ' ';
        else if (c == '%' && hexv(s[0]) >= 0 && hexv(s[1]) >= 0) { c = hexv(s[0]) * 16 + hexv(s[1]); s += 2; }
        o[k++] = (char)c;
    }
    o[k] = 0;
}
static bool qarg(httpd_req_t *r, const char *key, char *out, size_t n)
{
    char q[1100], raw[1000];                        /* a 200-byte path is up to 600 characters once %-encoded */
    if (httpd_req_get_url_query_str(r, q, sizeof q) != ESP_OK) return false;
    if (httpd_query_key_value(q, key, raw, sizeof raw) != ESP_OK) return false;
    urldec(out, raw, n);
    return true;
}
/* "/roms/x.bin" style: starts with '/', no "." or ".." parts, no backslash or control characters */
static bool path_ok(const char *p)
{
    size_t l = strlen(p);
    if (p[0] != '/' || l > 200) return false;
    for (const char *c = p; *c; c++) if ((unsigned char)*c < 0x20 || *c == '\\' || *c == ':' || *c == '*' || *c == '?' || *c == '"' || *c == '<' || *c == '>' || *c == '|') return false;
    for (const char *s = p; s; s = strchr(s + 1, '/')) {
        const char *e = strchr(s + 1, '/');
        size_t sl = e ? (size_t)(e - s - 1) : strlen(s + 1);
        if ((sl == 1 && s[1] == '.') || (sl == 2 && s[1] == '.' && s[2] == '.')) return false;
        if (sl == 0 && e) return false;             /* "//" */
    }
    return true;
}
static void full_path(char *out, size_t n, const char *p)
{
    snprintf(out, n, ROOT "%s", p);
    size_t l = strlen(out);
    if (l > strlen(ROOT) + 1 && out[l - 1] == '/') out[l - 1] = 0;
}
static esp_err_t send_json_err(httpd_req_t *r, const char *status, const char *msg)
{
    httpd_resp_set_status(r, status);
    httpd_resp_set_type(r, "application/json");
    char b[160];
    snprintf(b, sizeof b, "{\"error\":\"%s\"}", msg);
    return httpd_resp_sendstr(r, b);
}
static void send_json_str(httpd_req_t *r, const char *t)  /* a JSON string value, escaped */
{
    char b[96]; size_t k = 0;
    b[k++] = '"';
    for (; *t; t++) {
        unsigned char c = (unsigned char)*t;
        if (k > sizeof b - 8) { httpd_resp_send_chunk(r, b, k); k = 0; }
        if (c == '"' || c == '\\') { b[k++] = '\\'; b[k++] = (char)c; }
        else if (c < 0x20) k += snprintf(b + k, sizeof b - k, "\\u%04x", c);
        else b[k++] = (char)c;
    }
    b[k++] = '"';
    httpd_resp_send_chunk(r, b, k);
}

static bool authed(httpd_req_t *r)
{
    if (s_st.bad_codes >= MAX_BAD) return false;
    char v[16]; size_t l = sizeof v;
    esp_err_t e = httpd_req_get_cookie_val(r, "tn", v, &l);
    bool ok = e == ESP_OK && !strcmp(v, s_code);
    ESP_LOGI(TAG, "%s %.40s: cookie %s", r->method == HTTP_POST ? "POST" : "GET", r->uri,
             ok ? "ok" : e == ESP_OK ? "WRONG" : e == ESP_ERR_NOT_FOUND ? "none" : "unreadable");
    return ok;
}
static esp_err_t deny(httpd_req_t *r)
{
    return send_json_err(r, "403 Forbidden", s_st.bad_codes >= MAX_BAD
        ? "Too many wrong codes. Reopen File Transfer on Zenest."
        : "Enter the access code on Zenest or scan its QR code.");
}

/* One page for auth, the managers and the SD browser. */
extern const uint8_t manager_start[] asm("_binary_file_manager_html_gz_start");
extern const uint8_t manager_end[] asm("_binary_file_manager_html_gz_end");

static esp_err_t h_root(httpd_req_t *r)
{
    st_touch();
    char k[16];
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    if (qarg(r, "k", k, sizeof k)) {                /* from the QR link or the code form */
        if (s_st.bad_codes < MAX_BAD && !strcmp(k, s_code)) {
            char c[64];
            snprintf(c, sizeof c, "tn=%s; Path=/; HttpOnly; SameSite=Lax", s_code);
            httpd_resp_set_hdr(r, "Set-Cookie", c);
            httpd_resp_set_status(r, "302 Found");
            httpd_resp_set_hdr(r, "Location", "/");   /* the code does not stay in the address bar */
            ESP_LOGI(TAG, "Access code ok: cookie set");
            return httpd_resp_send(r, NULL, 0);
        }
        taskENTER_CRITICAL(&s_mux); s_st.bad_codes++; taskEXIT_CRITICAL(&s_mux);
        ESP_LOGW(TAG, "Wrong access code (%d)", s_st.bad_codes);
    }
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
    return httpd_resp_send(r, (const char *)manager_start, manager_end - manager_start);
}

static esp_err_t h_list(httpd_req_t *r)
{
    if (!authed(r)) return deny(r);
    st_touch();
    char d[256], full[300];
    if (!qarg(r, "d", d, sizeof d)) strcpy(d, "/");
    if (!path_ok(d)) return send_json_err(r, "400 Bad Request", "Not a valid folder name.");
    full_path(full, sizeof full, d);
    errno = 0;
    DIR *dir = opendir(full);
    if (!dir && errno != ENOENT) {
        ESP_LOGW(TAG, "Could not open a folder: %s (internal RAM free %u, largest %u)", strerror(errno),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return send_json_err(r, "500 Internal Server Error", "Zenest could not read the SD card just now. Please try again.");
    }
    if (!dir) return send_json_err(r, "404 Not Found", "That folder is not there any more.");
    uint64_t tot = 0, fr = 0;
    esp_vfs_fat_info(ROOT, &tot, &fr);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    char b[96];
    snprintf(b, sizeof b, "{\"total\":%llu,\"free\":%llu,\"items\":[", (unsigned long long)tot, (unsigned long long)fr);
    httpd_resp_sendstr_chunk(r, b);
    struct dirent *e;
    bool first = true;
    char fp[300 + 260];
    int n = 0, err = 0;
    for (;;) {
        errno = 0;                                   /* (2026-12-23) a failed read used to look like the end of the folder: */
        e = readdir(dir);                            /*  a player saw an empty SD card (low memory while Wi-Fi was on?) */
        if (!e) { err = errno; break; }
        if (e->d_name[0] == '.') continue;          /* hidden files (e.g. macOS "._" copies) */
        n++;
        struct stat st;
        snprintf(fp, sizeof fp, "%s/%s", full, e->d_name);
        bool isdir = e->d_type == DT_DIR;
        long sz = 0, saved = 0;
        if (!isdir && stat(fp, &st) == 0) {
            sz = (long)st.st_size;
            saved = (long)st.st_mtime;
        }
        httpd_resp_sendstr_chunk(r, first ? "{\"n\":" : ",{\"n\":");
        first = false;
        send_json_str(r, e->d_name);
        snprintf(b, sizeof b, ",\"s\":%ld,\"d\":%d,\"m\":%ld}", sz, isdir ? 1 : 0, saved);
        httpd_resp_sendstr_chunk(r, b);
    }
    closedir(dir);
    if (err) {
        ESP_LOGW(TAG, "Folder listing stopped after %d entries: %s (internal RAM free %u, largest %u)", n, strerror(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        httpd_resp_sendstr_chunk(r, "],\"error\":\"Zenest could not read this folder from the SD card. Please try again. "
                                    "If it keeps happening, close TRANSFER > WI-FI, restart Zenest and open it again.\"}");
        return httpd_resp_send_chunk(r, NULL, 0);
    }
    ESP_LOGI(TAG, "Listed a folder (%d entries)", n);
    httpd_resp_sendstr_chunk(r, "]}");
    return httpd_resp_send_chunk(r, NULL, 0);
}

/* Download. Sent with our own headers so the browser knows the size (progress) - httpd's own replies are chunked. */
static esp_err_t do_get(httpd_req_t *r)
{
    char f[256], full[300], tmp[8];
    if (!qarg(r, "f", f, sizeof f) || !path_ok(f)) return send_json_err(r, "400 Bad Request", "Not a valid file name.");
    full_path(full, sizeof full, f);
    int fd = open(full, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) { if (fd >= 0) close(fd); return send_json_err(r, "404 Not Found", "That file is not there any more."); }
    const bool inl = qarg(r, "inline", tmp, sizeof tmp);
    const char *base = strrchr(f, '/') + 1;
    const size_t bl = strlen(base);
    const char *ext = bl ? strrchr(base, '.') : NULL;
    const char *type = "application/octet-stream";
    if (inl && ext) {
        if (!strcasecmp(ext, ".bmp")) type = "image/bmp";
        else if (!strcasecmp(ext, ".png")) type = "image/png";
        else if (!strcasecmp(ext, ".gif")) type = "image/gif";
        else if (!strcasecmp(ext, ".jpg") || !strcasecmp(ext, ".jpeg")) type = "image/jpeg";
    }
    char hdr[1000], fn[640];                        /* fn: the name %-encoded (up to 3 characters per byte) */
    size_t k = 0;                                    /* file name for the "save as": RFC 5987 encoded */
    for (const char *c = base; *c && k < sizeof fn - 4; c++) {
        unsigned char u = (unsigned char)*c;
        if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9') || strchr("-._~", u)) fn[k++] = (char)u;
        else k += snprintf(fn + k, sizeof fn - k, "%%%02X", u);
    }
    fn[k] = 0;
    int hl = snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %ld\r\n"
                      "Content-Disposition: %s; filename*=UTF-8''%s\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
                      type, (long)st.st_size, inl ? "inline" : "attachment", fn);
    st_set("SENDING", f, 0, (long)st.st_size, 1);
    const int64_t t0 = esp_timer_get_time();
    esp_err_t res = ESP_OK;
    if (httpd_send(r, hdr, hl) != hl) res = ESP_FAIL;
    long done = 0;
    while (res == ESP_OK && !s_stopping) {
        int n = read(fd, s_buf, FBUF);
        if (n <= 0) break;
        for (int o = 0; o < n;) {
            int w = httpd_send(r, (const char *)s_buf + o, n - o);
            if (w == HTTPD_SOCK_ERR_TIMEOUT) continue;
            if (w <= 0) { res = ESP_FAIL; break; }
            o += w;
        }
        done += n;
        st_progress(done);
    }
    close(fd);
    st_set(res == ESP_OK && done == st.st_size ? "SENT" : "FAILED", f, done, (long)st.st_size, 0);
    ESP_LOGI(TAG, "Sent a file (%ld of %ld bytes, %ld KB/s) | internal RAM lowest %u", done, (long)st.st_size,
             (long)(done / ((esp_timer_get_time() - t0) / 1000 + 1)), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    return res;
}

static esp_err_t do_put(httpd_req_t *r)
{
    char f[256], full[300], part[310];
    if (!qarg(r, "f", f, sizeof f) || !path_ok(f) || !strcmp(f, "/")) return send_json_err(r, "400 Bad Request", "Not a valid file name.");
    full_path(full, sizeof full, f);
    snprintf(part, sizeof part, "%s.part", full);
    const long len = (long)r->content_len;
    uint64_t tot = 0, fr = 0;
    esp_vfs_fat_info(ROOT, &tot, &fr);
    if ((uint64_t)len + 256 * 1024 > fr) return send_json_err(r, "507 Insufficient Storage", "The SD card is too full for this file.");
    struct stat st;
    if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) return send_json_err(r, "409 Conflict", "A folder has that name.");
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return send_json_err(r, "500 Internal Server Error", "Could not create the file (is the name allowed on the SD card?).");
    st_set("RECEIVING", f, 0, len, 1);
    const int64_t t0 = esp_timer_get_time();
    long got = 0;
    int fill = 0, tries = 0;
    bool ok = true;
    while (got < len) {
        if (s_stopping) { ok = false; break; }
        int want = FBUF - fill;
        if (want > len - got) want = (int)(len - got);
        int n = httpd_req_recv(r, (char *)s_buf + fill, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) { if (++tries < 4) continue; ok = false; break; }
        if (n <= 0) { ok = false; break; }
        tries = 0;
        fill += n; got += n;
        if (fill == FBUF || got == len) {           /* batch SD writes, including the final short block */
            if (write(fd, s_buf, fill) != fill) { ok = false; break; }
            fill = 0;
            st_progress(got);
        }
    }
    if (close(fd) != 0) ok = false;
    if (ok) {
        unlink(full);                                /* replace an older copy */
        if (rename(part, full) != 0) ok = false;
    }
    if (!ok) unlink(part);
    st_set(ok ? "RECEIVED" : "FAILED", f, got, len, 0);
    const int64_t ms = (esp_timer_get_time() - t0) / 1000;
    ESP_LOGI(TAG, "Received a file: %s, %ld bytes in %lld ms (%ld KB/s)", ok ? "ok" : "FAILED", got, ms,
             ms > 0 ? (long)(got / ms) : 0L);
    if (!ok) return send_json_err(r, "500 Internal Server Error", "The upload was cut off or could not be written.");
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

/* Copy a file (player megiver 2026-12-24: move files between folders). Runs in the transfer task like uploads.
 * f = from, t = to, o = 1 replaces a file already at t. Written as t.part, then renamed. */
static esp_err_t do_copy(httpd_req_t *r)
{
    char f[256], t[256], o[4], full[300], to[300], part[310];
    if (!qarg(r, "f", f, sizeof f) || !path_ok(f) || !qarg(r, "t", t, sizeof t) || !path_ok(t) || !strcmp(t, "/"))
        return send_json_err(r, "400 Bad Request", "Not a valid name.");
    const bool over = qarg(r, "o", o, sizeof o) && o[0] == '1';
    full_path(full, sizeof full, f);
    full_path(to, sizeof to, t);
    struct stat st, st2;
    if (stat(full, &st) != 0) return send_json_err(r, "404 Not Found", "It is not there any more.");
    if (S_ISDIR(st.st_mode)) return send_json_err(r, "400 Bad Request", "Folders cannot be copied, only files (folders can be moved).");
    if (!strcasecmp(full, to)) return send_json_err(r, "409 Conflict", "That is the same file.");
    if (stat(to, &st2) == 0 && (S_ISDIR(st2.st_mode) || !over)) return send_json_err(r, "409 Conflict", "That name is already used there.");
    uint64_t tot = 0, fr = 0;
    esp_vfs_fat_info(ROOT, &tot, &fr);
    if ((uint64_t)st.st_size + 256 * 1024 > fr) return send_json_err(r, "507 Insufficient Storage", "The SD card is too full to copy this file.");
    snprintf(part, sizeof part, "%s.part", to);
    int in = open(full, O_RDONLY);
    if (in < 0) return send_json_err(r, "500 Internal Server Error", "Could not read the file.");
    int out = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out < 0) { close(in); return send_json_err(r, "500 Internal Server Error", "Could not create the copy (is the name allowed on the SD card?)."); }
    st_set("COPYING", t, 0, (long)st.st_size, 1);
    const int64_t t0 = esp_timer_get_time();
    long done = 0;
    bool ok = true;
    while (!s_stopping) {
        int n = read(in, s_buf, FBUF);
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        if (write(out, s_buf, n) != n) { ok = false; break; }
        done += n;
        st_progress(done);
    }
    if (s_stopping || done != (long)st.st_size) ok = false;
    close(in);
    if (close(out) != 0) ok = false;
    if (ok) {
        if (over) unlink(to);
        if (rename(part, to) != 0) ok = false;
    }
    if (!ok) unlink(part);
    st_set(ok ? "COPIED" : "FAILED", t, done, (long)st.st_size, 0);
    const int64_t ms = (esp_timer_get_time() - t0) / 1000;
    ESP_LOGI(TAG, "Copied a file: %s, %ld bytes in %lld ms", ok ? "ok" : "FAILED", done, ms);
    if (!ok) return send_json_err(r, "500 Internal Server Error", "The copy could not be written.");
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}


static esp_err_t do_restore(httpd_req_t *r)
{
    char path[256], full[300];
    if (!qarg(r, "f", path, sizeof path) || !path_ok(path))
        return send_json_err(r, "400 Bad Request", "Select a Zenest game backup.");
    full_path(full, sizeof full, path);
    st_set("RESTORING", path, 0, 0, 1);
    bool ok = !s_stopping && file_server_restore_backup(full);
    st_set(ok ? "RESTORED" : "FAILED", path, 0, 0, 0);
    if (!ok) return send_json_err(r, "409 Conflict",
                                 "Restore refused. The save may be incompatible or the SD card could not complete the copy.");
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

static void worker_task(void *arg)
{
    xfer_job_t j;
    for (;;) {
        if (xQueueReceive(s_jobs, &j, portMAX_DELAY) != pdTRUE) continue;
        if (!j.req) break;                          /* file_server_stop() */
        j.fn(j.req);
        httpd_req_async_handler_complete(j.req);
    }
    for (;;) vTaskSuspend(NULL);                    /* deleted by file_server_stop() */
}
static esp_err_t queue_job(httpd_req_t *r, esp_err_t (*fn)(httpd_req_t *))
{
    if (!authed(r)) return deny(r);                 /* checked here: the request headers are still there */
    httpd_req_t *copy = NULL;
    if (httpd_req_async_handler_begin(r, &copy) != ESP_OK) return send_json_err(r, "500 Internal Server Error", "Busy, please try again.");
    xfer_job_t j = { copy, fn };
    if (xQueueSend(s_jobs, &j, 0) != pdTRUE) {
        httpd_req_async_handler_complete(copy);
        return send_json_err(r, "503 Service Unavailable", "Zenest is busy with other files. Please try again in a moment.");
    }
    return ESP_OK;
}
static esp_err_t h_get(httpd_req_t *r) { return queue_job(r, do_get); }
static esp_err_t h_put(httpd_req_t *r) { return queue_job(r, do_put); }
static esp_err_t h_copy(httpd_req_t *r) { return queue_job(r, do_copy); }
static esp_err_t h_restore(httpd_req_t *r) { return queue_job(r, do_restore); }

static esp_err_t h_del(httpd_req_t *r)
{
    if (!authed(r)) return deny(r);
    char f[256], full[300];
    if (!qarg(r, "f", f, sizeof f) || !path_ok(f) || !strcmp(f, "/")) return send_json_err(r, "400 Bad Request", "Not a valid name.");
    full_path(full, sizeof full, f);
    struct stat st;
    if (stat(full, &st) != 0) return send_json_err(r, "404 Not Found", "It is not there any more.");
    if (S_ISDIR(st.st_mode) ? rmdir(full) != 0 : unlink(full) != 0)
        return send_json_err(r, "409 Conflict", S_ISDIR(st.st_mode) ? "Only empty folders can be deleted. Delete what is inside first." : "Could not delete it.");
    st_set("DELETED", f, 0, 0, 0);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

/* Move or rename a file or folder (player megiver 2026-12-24). f = from, t = to (any folder on the card),
 * o = 1 replaces a FILE already at t. A folder never goes into itself. */
static esp_err_t h_move(httpd_req_t *r)
{
    if (!authed(r)) return deny(r);
    char f[256], t[256], o[4], full[300], to[300], tmp[310];
    if (!qarg(r, "f", f, sizeof f) || !path_ok(f) || !strcmp(f, "/") || !qarg(r, "t", t, sizeof t) || !path_ok(t) || !strcmp(t, "/"))
        return send_json_err(r, "400 Bad Request", "Not a valid name.");
    const bool over = qarg(r, "o", o, sizeof o) && o[0] == '1';
    full_path(full, sizeof full, f);
    full_path(to, sizeof to, t);
    const size_t fl = strlen(full);
    if (!strncasecmp(to, full, fl) && to[fl] == '/') return send_json_err(r, "400 Bad Request", "A folder cannot go inside itself.");
    struct stat st, st2;
    if (stat(full, &st) != 0) return send_json_err(r, "404 Not Found", "It is not there any more.");
    if (!strcmp(full, to)) { httpd_resp_set_type(r, "application/json"); return httpd_resp_sendstr(r, "{\"ok\":1}"); }
    const bool same = !strcasecmp(full, to);        /* only upper/lower case changes: the SD card sees one name */
    if (!same && stat(to, &st2) == 0) {
        if (S_ISDIR(st2.st_mode) || S_ISDIR(st.st_mode) || !over) return send_json_err(r, "409 Conflict", "That name is already used there.");
        if (unlink(to) != 0) return send_json_err(r, "500 Internal Server Error", "Could not replace the file that is there.");
    }
    bool ok;
    if (same) {                                     /* via a temporary name */
        snprintf(tmp, sizeof tmp, "%s.mv~", full);
        ok = rename(full, tmp) == 0;
        if (ok && rename(tmp, to) != 0) { rename(tmp, full); ok = false; }
    } else ok = rename(full, to) == 0;
    if (!ok) return send_json_err(r, "500 Internal Server Error", "Could not move it (is the name allowed on the SD card?).");
    const char *fs = strrchr(f, '/'), *ts = strrchr(t, '/');
    const bool ren = (fs - f) == (ts - t) && !strncmp(f, t, (size_t)(fs - f));   /* same folder */
    st_set(ren ? "RENAMED" : "MOVED", t, 0, 0, 0);
    ESP_LOGI(TAG, "%s a %s", ren ? "Renamed" : "Moved", S_ISDIR(st.st_mode) ? "folder" : "file");
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

static esp_err_t h_mkdir(httpd_req_t *r)
{
    if (!authed(r)) return deny(r);
    char d[256], full[300];
    if (!qarg(r, "d", d, sizeof d) || !path_ok(d) || !strcmp(d, "/")) return send_json_err(r, "400 Bad Request", "Not a valid folder name.");
    full_path(full, sizeof full, d);
    if (mkdir(full, 0777) != 0)                     /* (409 only for "already there": folder uploads treat it as fine) */
        return errno == EEXIST ? send_json_err(r, "409 Conflict", "That name is already used.")
                               : send_json_err(r, "500 Internal Server Error", "Could not make the folder.");
    st_set("NEW FOLDER", d, 0, 0, 0);
    httpd_resp_set_type(r, "application/json");
    return httpd_resp_sendstr(r, "{\"ok\":1}");
}

/* SCREENSHOTS (owner 2026-12-22): one screenshot for a phone. Only http://<address>/<token>.png answers (a new
 * random token each time, in the QR code); nothing else on the card can be reached. The BMP is sent as a PNG,
 * made row by row while it is sent (png_out.c). */
static char s_sh_path[160], s_sh_uri[24], s_sh_name[72];
static bool s_sh_gif;                              /* (a GIF recording is sent as it is) */
typedef struct { httpd_req_t *r; FILE *f; uint8_t *bgr; int w, h, stride; long off; bool up; long sent; } ShareCtx;
static bool sh_row(void *c, int y, uint8_t *rgb)
{
    ShareCtx *x = c;
    const int fy = x->up ? x->h - 1 - y : y;          /* BMP rows usually go bottom-up */
    if (fseek(x->f, x->off + (long)fy * x->stride, SEEK_SET) != 0 || fread(x->bgr, 1, (size_t)x->w * 3, x->f) != (size_t)x->w * 3) return false;
    for (int i = 0; i < x->w; i++) { rgb[3 * i] = x->bgr[3 * i + 2]; rgb[3 * i + 1] = x->bgr[3 * i + 1]; rgb[3 * i + 2] = x->bgr[3 * i]; }
    return !s_stopping;
}
static bool sh_write(void *c, const uint8_t *d, uint32_t n)
{
    ShareCtx *x = c;
    if (httpd_resp_send_chunk(x->r, (const char *)d, (ssize_t)n) != ESP_OK) return false;
    x->sent += (long)n;
    return true;
}
static esp_err_t h_share(httpd_req_t *r)
{
    char u[sizeof s_sh_uri + 8];
    snprintf(u, sizeof u, "%s", r->uri);
    char *q = strchr(u, '?'); if (q) *q = 0;
    if (!s_sh_uri[0] || strcmp(u, s_sh_uri)) {
        httpd_resp_set_status(r, "404 Not Found");
        return httpd_resp_sendstr(r, "Not here. Scan the QR code on Zenest again.");
    }
    if (s_sh_gif) {
        FILE *f = fopen(s_sh_path, "rb");
        char *b = f ? heap_caps_malloc(4096, MALLOC_CAP_SPIRAM) : NULL;   /* (PSRAM: keeps internal memory free) */
        if (!b) {
            if (f) fclose(f);
            st_set("FAILED", s_sh_name, 0, 0, 0);
            httpd_resp_set_status(r, "500 Internal Server Error");
            return httpd_resp_sendstr(r, "Zenest could not read this recording.");
        }
        char cd[120];
        snprintf(cd, sizeof cd, "inline; filename=\"%s\"", s_sh_name);
        httpd_resp_set_type(r, "image/gif");
        httpd_resp_set_hdr(r, "Content-Disposition", cd);
        httpd_resp_set_hdr(r, "Cache-Control", "no-store");
        st_set("SENDING", s_sh_name, 0, 0, 1);
        long sent = 0;
        size_t n;
        bool ok = true;
        while (ok && (n = fread(b, 1, 4096, f)) > 0) {
            ok = !s_stopping && httpd_resp_send_chunk(r, b, (ssize_t)n) == ESP_OK;
            sent += (long)n;
        }
        ok = ok && !ferror(f);
        if (ok) httpd_resp_send_chunk(r, NULL, 0);
        fclose(f); free(b);
        st_set(ok ? "SENT" : "FAILED", s_sh_name, sent, sent, 0);
        ESP_LOGI(TAG, "GIF sent: %s (%ld bytes)", ok ? "ok" : "FAILED", sent);
        return ok ? ESP_OK : ESP_FAIL;
    }
    ShareCtx x = { .r = r };
    uint8_t hd[54];
    x.f = fopen(s_sh_path, "rb");
    bool ok = x.f && fread(hd, 1, 54, x.f) == 54 && hd[0] == 'B' && hd[1] == 'M';
    if (ok) {
        #define LE32(o) ((uint32_t)hd[o] | (uint32_t)hd[o + 1] << 8 | (uint32_t)hd[o + 2] << 16 | (uint32_t)hd[o + 3] << 24)
        const int32_t hh = (int32_t)LE32(22);
        x.off = (long)LE32(10); x.w = (int)LE32(18); x.up = hh > 0; x.h = hh > 0 ? hh : -hh;
        ok = hd[28] == 24 && LE32(30) == 0 && x.w > 0 && x.w <= 2048 && x.h > 0 && x.h <= 2048;
        #undef LE32
        x.stride = (x.w * 3 + 3) & ~3;
    }
    if (ok) ok = (x.bgr = malloc((size_t)x.w * 3)) != NULL;
    if (!ok) {
        if (x.f) fclose(x.f);
        st_set("FAILED", s_sh_name, 0, 0, 0);
        httpd_resp_set_status(r, "500 Internal Server Error");
        return httpd_resp_sendstr(r, "Zenest could not read this screenshot.");
    }
    char cd[120];
    snprintf(cd, sizeof cd, "inline; filename=\"%s\"", s_sh_name);
    httpd_resp_set_type(r, "image/png");
    httpd_resp_set_hdr(r, "Content-Disposition", cd);
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    st_set("SENDING", s_sh_name, 0, 0, 1);
    const int64_t t0 = esp_timer_get_time();
    ok = png_out(x.w, x.h, sh_row, sh_write, &x);
    if (ok) httpd_resp_send_chunk(r, NULL, 0);
    fclose(x.f); free(x.bgr);
    st_set(ok ? "SENT" : "FAILED", s_sh_name, x.sent, x.sent, 0);
    ESP_LOGI(TAG, "Screenshot sent as a PNG: %s (%ld bytes, %lld ms)", ok ? "ok" : "FAILED", x.sent,
             (long long)((esp_timer_get_time() - t0) / 1000));
    return ok ? ESP_OK : ESP_FAIL;
}
esp_err_t file_server_share_start(const char *path, const char *token, const char *name)
{
    if (s_srv) return ESP_ERR_INVALID_STATE;
    memset(&s_st, 0, sizeof s_st);
    snprintf(s_sh_path, sizeof s_sh_path, "%s", path);
    const size_t nl = strlen(name);
    s_sh_gif = nl > 4 && !strcasecmp(name + nl - 4, ".gif");
    snprintf(s_sh_uri, sizeof s_sh_uri, "/%.12s%s", token, s_sh_gif ? ".gif" : ".png");
    snprintf(s_sh_name, sizeof s_sh_name, "%s", name);
    s_stopping = false;
    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.max_open_sockets = 4;
    hc.lru_purge_enable = true;
    hc.stack_size = 8192;                            /* internal: it calls the SD card driver */
    hc.max_uri_handlers = 2;
    hc.recv_wait_timeout = 15;
    hc.send_wait_timeout = 15;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    esp_err_t e = httpd_start(&s_srv, &hc);
    if (e != ESP_OK) { s_srv = NULL; return e; }
    static const httpd_uri_t U = { .uri = "/*", .method = HTTP_GET, .handler = h_share };
    httpd_register_uri_handler(s_srv, &U);
    ESP_LOGI(TAG, "Screenshot sharing on (internal RAM free %u, largest %u)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return ESP_OK;
}

static esp_err_t transfer_fail(const char *step, esp_err_t error)
{
    ESP_LOGE(TAG, "File transfer %s failed: %s (internal %u, largest DMA %u, largest PSRAM %u)",
             step, esp_err_to_name(error), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    file_server_stop();
    return error;
}

esp_err_t file_server_start(const char *code)
{
    if (s_srv) return s_worker ? ESP_OK : ESP_ERR_INVALID_STATE;
    memset(&s_st, 0, sizeof s_st);
    snprintf(s_code, sizeof s_code, "%s", code);
    s_buf = heap_caps_malloc(FBUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_buf) return transfer_fail("buffer", ESP_ERR_NO_MEM);
    s_stopping = false;
    s_jobs = xQueueCreate(4, sizeof(xfer_job_t));
    if (!s_jobs) return transfer_fail("queue", ESP_ERR_NO_MEM);
    if (xTaskCreateWithCaps(worker_task, "file_xfer", 8192, NULL, 5, &s_worker,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_worker = NULL;
        return transfer_fail("worker", ESP_ERR_NO_MEM);
    }
    static const httpd_uri_t U[] = {
        { .uri = "/", .method = HTTP_GET, .handler = h_root },
        { .uri = "/api/list", .method = HTTP_GET, .handler = h_list },
        { .uri = "/api/get", .method = HTTP_GET, .handler = h_get },
        { .uri = "/api/put", .method = HTTP_POST, .handler = h_put },
        { .uri = "/api/del", .method = HTTP_POST, .handler = h_del },
        { .uri = "/api/mkdir", .method = HTTP_POST, .handler = h_mkdir },
        { .uri = "/api/move", .method = HTTP_POST, .handler = h_move },
        { .uri = "/api/copy", .method = HTTP_POST, .handler = h_copy },
        { .uri = "/api/restore", .method = HTTP_POST, .handler = h_restore },
    };
    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.max_open_sockets = 4;
    hc.lru_purge_enable = true;
    hc.stack_size = 8192;
    hc.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    hc.max_uri_handlers = sizeof U / sizeof U[0];
    hc.recv_wait_timeout = hc.send_wait_timeout = 15;
    esp_err_t e = httpd_start(&s_srv, &hc);
    if (e != ESP_OK) { s_srv = NULL; return transfer_fail("HTTP", e); }
    for (size_t i = 0; i < hc.max_uri_handlers; ++i) {
        e = httpd_register_uri_handler(s_srv, &U[i]);
        if (e != ESP_OK) return transfer_fail(U[i].uri, e);
    }
    ESP_LOGI(TAG, "File server on (internal RAM free %u, largest %u)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    return ESP_OK;
}

void file_server_stop(void)
{
    s_stopping = true;                               /* a running transfer ends at its next 8 KB */
    if (s_worker) {                                  /* let it finish its request, then park, then delete it */
        xfer_job_t q = { NULL, NULL }, j;
        while (xQueueReceive(s_jobs, &j, 0) == pdTRUE)   /* waiting jobs: give them back to httpd */
            if (j.req) httpd_req_async_handler_complete(j.req);
        xQueueSend(s_jobs, &q, pdMS_TO_TICKS(1000));
        for (int i = 0; i < 300 && eTaskGetState(s_worker) != eSuspended; i++) vTaskDelay(pdMS_TO_TICKS(10));
        vTaskDeleteWithCaps(s_worker);
        s_worker = NULL;
    }
    if (s_srv) { httpd_stop(s_srv); s_srv = NULL; }
    if (s_jobs) { vQueueDelete(s_jobs); s_jobs = NULL; }
    if (s_buf) { heap_caps_free(s_buf); s_buf = NULL; }
    memset(s_code, 0, sizeof s_code);
    s_sh_uri[0] = 0;
    ESP_LOGI(TAG, "File server off");
}
