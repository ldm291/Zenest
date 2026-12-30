#include "smart_session.h"
#include "smart_if.h"
#include "esp_heap_caps.h"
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
void smart_session_perf(uint64_t out[5]){memcpy(out,session_perf,sizeof session_perf);}

#include <stdlib.h>
#include <string.h>

#define SMART_PAGES 4096u
static FILE *rom;
static bool failed, running;
uint16_t **fl_tbl;
uint8_t *fl_dirty;
volatile uint8_t fl_any_dirty;
static uint16_t unavailable[2048];

int sm_session_prepare(void);
void sm_session_release(void);

void *sm_alloc(size_t size)
{
    return heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

uint16_t *fl_load(uint32_t page)
{
    if (failed || page >= SMART_PAGES) return unavailable;
    uint64_t start=session_now();
    ++session_perf[4];
    uint16_t *data = sm_alloc(4096);
    if (!data || fseek(rom, (long)page * 4096, SEEK_SET) ||
        fread(data, 1, 4096, rom) != 4096) {
        free(data);
        failed = true;
        return unavailable;
    }
    session_perf[3]+=session_now()-start;
    return fl_tbl[page] = data;
}

void smart_session_close(void)
{
    sm_session_release();
    if (fl_tbl)
        for (unsigned i = 0; i < SMART_PAGES; ++i) free(fl_tbl[i]);
    free(fl_tbl); fl_tbl = NULL;
    free(fl_dirty); fl_dirty = NULL;
    if (rom) fclose(rom);
    rom = NULL;
    failed = running = false;
    fl_any_dirty = 0;
    memset(unavailable, 0xff, sizeof unavailable);
}

bool smart_session_open(const char *path)
{
    smart_session_close();
    memset(session_perf,0,sizeof session_perf);
    rom = fopen(path, "rb");
    if (!rom || fseek(rom, 0, SEEK_END) || ftell(rom) != 0x1000000L) goto fail;
    fl_tbl = sm_alloc(SMART_PAGES * sizeof *fl_tbl);
    fl_dirty = sm_alloc(SMART_PAGES);
    if (!fl_tbl || !fl_dirty || sm_session_prepare()) goto fail;
    sm_set_flash_words(SMART_PAGES * 2048u);
    sm_set_audio_rate(32000);
    if (sm_boot(48e6) || failed) goto fail;
    return running = true;
fail:
    smart_session_close();
    return false;
}

int smart_session_frame(unsigned buttons, uint16_t *frame)
{
    if (!running || !frame) return -1;
    sm_input(buttons);
    uint64_t deadline = sm_cycles() + sm_frame_cycles();
    uint64_t start=session_now();
    while (!failed && sm_cycles() < deadline) {
        uint64_t previous = sm_cycles();
        uint64_t end = previous + 16384;
        sm_run(end < deadline ? end : deadline);
        if (sm_cycles() <= previous) return -1;
    }
    if (failed) return -1;
    session_perf[0]+=session_now()-start;
    start=session_now();
    sm_picture565(frame);
    session_perf[1]+=session_now()-start;
    return failed ? -1 : 0;
}

/* Store cached flash pages as well as guest state, leaving the ROM read-only. */

bool smart_session_save(FILE *f)
{
    if (!(running && !failed)) return false;
    for (uint32_t i = 0; i < SMART_PAGES; ++i) {
        if (!fl_tbl[i]) continue;
        if (fwrite(&i, sizeof i, 1, f) != 1 ||
            fwrite(fl_tbl[i], 1, 4096, f) != 4096) return false;
    }
    uint32_t end = UINT32_MAX;
    if (fwrite(&end, sizeof end, 1, f) != 1) return false;
    size_t n = sm_state_size();
    uint8_t *buf = sm_alloc(n);
    if (!buf) return false;
    sm_state_save(buf);
    bool ok = fwrite(buf, 1, n, f) == n;
    free(buf);
    return ok;
}

bool smart_session_restore(FILE *f)
{
    if (!(running && !failed)) return false;
    uint32_t i;
    uint32_t previous = 0;
    bool first = true;
    while (fread(&i, sizeof i, 1, f) == 1) {
        if (i == UINT32_MAX) {
            size_t n = sm_state_size();
            uint8_t *buf = sm_alloc(n);
            if (!buf) return false;
            bool ok = fread(buf, 1, n, f) == n && sm_state_load(buf, n) == 0 && !failed;
            free(buf);
            return ok;
        }
        if (i >= SMART_PAGES || (!first && i <= previous)) return false;
        first = false;
        previous = i;
        /* The save already supplies the complete page. Keep existing
         * addresses stable and avoid rereading the same data from SD. */
        uint16_t *page = fl_tbl[i];
        if (!page) page = sm_alloc(4096);
        if (!page || fread(page, 1, 4096, f) != 4096) {
            if (!fl_tbl[i]) free(page);
            return false;
        }
        fl_tbl[i] = page;
    }
    return false;
}

int smart_session_audio(int16_t *out, int count)
{
    return running ? sm_audio_pop(out, count) : 0;
}

bool smart_session_restart(void)
{
    if (!running || failed) return false;
    sm_session_release();
    if (sm_session_prepare()) return false;
    return sm_boot(48e6) == 0 && !failed;
}

void sm_session_clock_mode(bool wall);
void smart_session_clock_sync(bool wall)
{
    if (running) sm_session_clock_mode(wall);
}
