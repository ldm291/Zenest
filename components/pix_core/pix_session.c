#include "pix_session.h"
#include "pix_machine.h"
#include "pix_camera_template.h"
#include "pix_internal.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include <stdio.h>
#ifdef TAMANEST_CORE_TIMING
#include "esp_timer.h"
#endif
#include <string.h>
static uint64_t session_perf[5];
static inline uint64_t session_now(void){
#ifdef TAMANEST_CORE_TIMING
return esp_timer_get_time();
#else
return 0;
#endif
}
void pix_session_perf(uint64_t out[5]){memcpy(out,session_perf,sizeof session_perf);}

#include <stdlib.h>
#include <string.h>

static FILE *rom;
static EXT_RAM_BSS_ATTR uint8_t *flash[PIX_FLASH_PAGES];
/* Speculative pages must stay outside flash[]: it is also the save page list.
 * A program/erase always wins over a prefetched copy via flash_page(). */
enum { PIX_READ_AHEAD = 4 };
#if PIX_STREAM
/* Sequential boot copies are much longer than random gameplay reads.
 * Keep short runs small. If allocation fails retain the original policy. */
static unsigned stream_capacity, stream_run;
#ifdef PIX_STREAM_AB
static bool stream_enabled;
void pix_stream_select(bool on) { stream_enabled=on; }
#else
#define stream_enabled true
#endif
#endif
static uint8_t *read_ahead;
static uint32_t first_page, page_count, last_page;
static uint32_t rom_reads, rom_hits, rom_bytes;

void pix_session_io(uint32_t *reads, uint32_t *hits, uint32_t *bytes)
{
    *reads = rom_reads;
    *hits = rom_hits;
    *bytes = rom_bytes;
}

static bool read_page_data(uint32_t page, uint8_t *data)
{
#if PIX_STREAM
    if (last_page < PIX_FLASH_PAGES && page == last_page+1) ++stream_run;
    else stream_run=1;
#endif
    bool hit = page - first_page < page_count;
    if (hit) {
        ++rom_hits;
    } else {
        /* Only extend a sequential run. Keep random misses at one sector group. */
        bool sequential = page == last_page + 1 && last_page < PIX_FLASH_PAGES;
        uint32_t count = sequential && read_ahead ? PIX_READ_AHEAD : 1;
#if PIX_STREAM
        if (read_ahead && stream_run>=6) count=stream_capacity;
#endif
        if (count > PIX_FLASH_PAGES - page) count = PIX_FLASH_PAGES - page;
        while (count > 1 && flash[page + count - 1]) --count;
        uint8_t *target = count > 1 ? read_ahead : data;
        ++rom_reads;
        if (fseek(rom, (long)page * 4096, SEEK_SET)) return false;
        size_t got = fread(target, 1, count * 4096, rom);
        rom_bytes += got;
        if (got < 4096) return false;
        if (target == read_ahead) {
            first_page = page;
            page_count = got / 4096;
        }
    }
    if (page - first_page < page_count)
        memcpy(data, read_ahead + (page - first_page) * 4096, 4096);
    last_page = page;
    return true;
}

static bool io_failed;
static uint8_t *boot;
static uint8_t *camera;
static bool running;
static bool picture_changed;

static uint8_t *flash_page(void *ctx, uint32_t page)
{
    (void)ctx;
    if (!rom || page >= PIX_FLASH_PAGES || io_failed) return NULL;
    if (!flash[page]) {
        uint64_t start=session_now();
        ++session_perf[4];
        uint8_t *data = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!data || !read_page_data(page, data)) {
            free(data);
            io_failed = true;
            return NULL;
        }
        flash[page] = data;
        session_perf[3]+=session_now()-start;
    }
    return flash[page];
}

static uint8_t *ram_page(void *ctx, uint32_t address)
{
    (void)ctx;
#if defined(ESP_PLATFORM) && defined(TAMANEST_PIX_HOT)
    /* Party and V3 use these pages for the main and process stacks.
     * Leave room for the panel and audio DMA. Ordinary PSRAM is the fallback. */
    if ((address == 0x18014000 || address == 0x30010000) &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= 32768 &&
        heap_caps_get_largest_free_block(MALLOC_CAP_DMA) >= 12288) {
        uint8_t *page = heap_caps_calloc(1, 4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (page) return page;
    }
#else
    (void)address;
#endif
    return heap_caps_calloc(1, 4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void ram_release(void *ctx, uint8_t *page)
{
    (void)ctx;
    free(page);
}

void pix_session_close(void)
{
    if (running) ram_free_all();
    running = false;
    picture_changed = false;
    pix_set_camera(NULL);
    free(camera); camera = NULL;
    free(boot);
    for (unsigned i = 0; i < PIX_FLASH_PAGES; ++i) {
        free(flash[i]);
        flash[i] = NULL;
    }
    free(read_ahead);
    read_ahead = NULL;
    page_count = 0;
    if (rom) fclose(rom);
    rom = NULL;
    boot = NULL;
    io_failed = false;
}

bool pix_session_open(const char *path, int64_t seconds)
{
    pix_session_close();
    memset(session_perf,0,sizeof session_perf);
    rom = fopen(path, "rb");
    if (!rom) return false;
    rom_reads = rom_hits = rom_bytes = 0;
    last_page = UINT32_MAX;
    /* FatFs can read aligned sectors directly without stdio read-ahead. */
    setvbuf(rom, NULL, _IONBF, 0);
#if PIX_STREAM
    stream_capacity=stream_enabled ? 16 : PIX_READ_AHEAD;
    read_ahead=heap_caps_malloc(stream_capacity*4096, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if (!read_ahead && stream_capacity>PIX_READ_AHEAD) {
        stream_capacity=PIX_READ_AHEAD;
        read_ahead=heap_caps_malloc(stream_capacity*4096, MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    }
#else
    read_ahead = heap_caps_malloc(PIX_READ_AHEAD * 4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    boot = heap_caps_malloc(PIX_BOOT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    camera = heap_caps_malloc(PIX_CAM_W * PIX_CAM_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = boot && camera && fseek(rom, 0, SEEK_END) == 0 && ftell(rom) == PIX_FLASH_BYTES;
    if (ok) {
        PixHost host = { .flash_page = flash_page, .ram_page_at = ram_page,
                         .ram_free = ram_release, .audio_rate = 32000 };
        ok = pix_init(&host, boot, seconds) == 0;
        if (ok) {
            running = true;
            pix_camera_from_rgb565(camera, pix_template_rgb565, PIX_TEMPLATE_W, PIX_TEMPLATE_H);
            pix_set_camera(camera);
            pix_camera_fps(15);
            ok = !io_failed && pix_rom() != PIX_ROM_UNKNOWN;
        }
    }
    if (!ok) pix_session_close();
    return ok;
}

int pix_session_frame(unsigned buttons, uint16_t *rgb565)
{
    if (!running || !rgb565) return -1;
    pix_buttons(buttons);
    uint64_t start=session_now();
    int result = pix_frame();
    session_perf[0]+=session_now()-start;
    if (io_failed || pix_stat(PIX_STAT_RAM_PAGES_LOST)) return -2;
    picture_changed = !result && !pix_picture_same();
    start=session_now();
    if (picture_changed) pix_picture565(rgb565);
    session_perf[1]+=session_now()-start;
    return result;
}

bool pix_session_picture_changed(void)
{
    return running && picture_changed;
}

/* Store cached flash pages as well as guest state, leaving the ROM read-only. */

static int state_write(void *ctx, const void *data, uint32_t n)
{ return fwrite(data, 1, n, ctx) == n ? 0 : -1; }
static int state_read(void *ctx, void *data, uint32_t n)
{ return fread(data, 1, n, ctx) == n ? 0 : -1; }

bool pix_session_save(FILE *f)
{
    if (!(running && !io_failed)) return false;
    for (uint32_t i = 0; i < PIX_FLASH_PAGES; ++i) {
        if (!flash[i]) continue;
        if (fwrite(&i, sizeof i, 1, f) != 1 ||
            fwrite(flash[i], 1, 4096, f) != 4096) return false;
    }
    uint32_t end = UINT32_MAX;
    if (fwrite(&end, sizeof end, 1, f) != 1) return false;
    return pix_state_save(state_write, f) == 0;
}

bool pix_session_restore(FILE *f)
{
    if (!(running && !io_failed)) return false;
    uint32_t i;
    uint32_t previous = 0;
    bool first = true;
    while (fread(&i, sizeof i, 1, f) == 1) {
        if (i == UINT32_MAX) {
            bool ok = pix_state_load(state_read, f) == 0 && !io_failed;
            pix_set_camera(camera);
            return ok;
        }
        if (i >= PIX_FLASH_PAGES || (!first && i <= previous)) return false;
        first = false;
        previous = i;
        /* The save supplies a full page. Preserve any cached pointer that the
         * ARM memory map already references, and avoid a redundant SD ROM read. */
        if (!flash[i]) {
            uint8_t *restored = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!restored || fread(restored, 1, 4096, f) != 4096) {
                free(restored);
                return false;
            }
            flash[i] = restored;
        } else if (fread(flash[i], 1, 4096, f) != 4096) {
            return false;
        }
    }
    return false;
}

int pix_session_audio(int16_t *out, int count)
{
    return running ? pix_audio(out, count) : 0;
}

bool pix_session_restart(void)
{
    if (!running || io_failed) return false;
    uint8_t rtc[16];
    int64_t offset, clock = pix_clock();
    pix_rtc_get(rtc, &offset);
    PixHost host = { .flash_page = flash_page, .ram_page_at = ram_page,
                     .ram_free = ram_release, .audio_rate = 32000 };
    if (pix_init(&host, boot, clock / PIX_TICKS_PER_SECOND) || io_failed) return false;
    pix_set_camera(camera);
    pix_set_clock(clock);
    pix_rtc_set(rtc, offset);
    return pix_rom() != PIX_ROM_UNKNOWN;
}

void pix_session_clock_sync(uint32_t seconds)
{
    if (!running) return;
    uint8_t regs[16]; int64_t offset;
    pix_rtc_get(regs, &offset);
    int64_t target = (int64_t)seconds * PIX_TICKS_PER_SECOND - pix_clock();
    if (target - offset > 2LL * PIX_TICKS_PER_SECOND || offset - target > 2LL * PIX_TICKS_PER_SECOND)
        pix_rtc_set(regs, target);
}

/* The Party and wave-2 record layouts are documented in the native pet5
 * implementation. Read allocated RAM only, with the same matching-ID guard.
 * Stage is not age in days, and the record gives no verified generation. */
static bool pix_metadata_read(uint32_t address, uint32_t size, uint32_t *value)
{
    if (address < 0x30000000u || address > 0x307fffffu ||
        size > 4 || (address & 4095u) + size > 4096u) return false;
    uint8_t **slot = ram_slot(address & ~4095u);
    if (!slot || !*slot) return false;
    *value = 0;
    for (unsigned i = 0; i < size; ++i)
        *value |= (uint32_t)(*slot)[(address & 4095u) + i] << (i * 8);
    return true;
}

bool pix_session_pet_stage(uint16_t *id, uint8_t *stage)
{
    if (!running || io_failed) return false;
    int version = pix_rom();
    if (version != PIX_ROM_PARTY && version != PIX_ROM_V3) return false;
    uint32_t pointer, current, record_id, state;
    if (!pix_metadata_read(version == PIX_ROM_PARTY ? 0x3000250c : 0x30002368, 4, &pointer) ||
        !pix_metadata_read(version == PIX_ROM_PARTY ? 0x30001f42 : 0x30001e2a, 2, &current) ||
        !pix_metadata_read(pointer, 2, &record_id) || current != record_id ||
        pointer > 0x307fffdfu || !pix_metadata_read(pointer + 0x20, 2, &state) ||
        state < 1 || state > 4) return false;
    *id = (uint16_t)current;
    *stage = (uint8_t)state;
    return true;
}
