/* SPDX-License-Identifier: GPL-3.0-only */
#include "h717_core.h"
#include "h717_cpu.h"
#ifdef H717_V2_TRIAL
extern unsigned h717_trial_mode;
#define V2_RENDER_ACTIVE (h717_trial_mode==4 || h717_trial_mode==5)
#define V2_IDLE_ACTIVE (h717_trial_mode==1 || h717_trial_mode==5 || h717_trial_mode==9)
#else
#define V2_RENDER_ACTIVE 1
#define V2_IDLE_ACTIVE 1
#endif

#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#endif

enum {
    HEADER_SIZE = 64, PRAM_SIZE = 65536, SRAM_SIZE = 131072, PAGE_SIZE = 4096,
    ROM_PAGES = 4096, CACHE_SLOTS = 256, INDEX_SIZE = ROM_PAGES * 12, LCD_PIXELS = H717_C_LCD_PIXELS
};

#ifdef ESP_PLATFORM
static void log_memory_region(const char *phase, const char *region,
                              const void *address, size_t size)
{
    const char *heap = !address ? "unallocated" :
                       esp_ptr_external_ram(address) ? "PSRAM" :
                       esp_ptr_internal(address) ? "internal" : "other";
    ESP_LOGI("h717_mem", "%s %s=%p bytes=%u heap=%s",
             phase, region, address, (unsigned)size, heap);
}
#endif

static const uint32_t boot_rom_base = UINT32_C(0x08000000);
/* The synthetic reset stub ends at 0x45. Keep a second, all-zero
 * chunk for reads/fetches from the rest of the 64 KiB guest image.
 * Non-default checkpoint images always retain their full contents. */
enum { BOOT_ROM_SIZE = 65536, BOOT_CHUNK = 128 };
static const uint8_t boot_stub[2 * BOOT_CHUNK] = {
    [2] = 1, [3] = 0x20, [4] = 0x41, [7] = 8,
    [0x41] = 0xbf, [0x42] = 1, [0x43] = 0x20, [0x44] = 0xfe, [0x45] = 0xe7,
};

static bool boot_is_default(const uint8_t *image)
{
    if (memcmp(image, boot_stub, BOOT_CHUNK)) return false;
    for (size_t i = BOOT_CHUNK; i < BOOT_ROM_SIZE; i += BOOT_CHUNK)
        if (memcmp(image + i, boot_stub + BOOT_CHUNK, BOOT_CHUNK)) return false;
    return true;
}

static bool boot_rom_address(uint32_t address)
{
    return address - boot_rom_base < BOOT_ROM_SIZE;
}

enum { SAVE_REGS = H717_C_SNSYS_REGS, SAVE_PAGES = 64 };
typedef h717_c_checkpoint_reg SaveRegister;
typedef struct { uint32_t page; uint8_t *bytes; } SavePage;

enum { UART_FIFO = H717_C_UART_FIFO, UART_LINE = H717_C_UART_LINE, UART_TX_RING = H717_C_UART_TX_RING };
typedef h717_c_uart_queue UartQueue;
typedef h717_c_uart MachineUart;

struct H717Machine {
    H717Read read;
    void *context;
    size_t image_size;
    uint8_t *pram, *sram, *mailbox, *index, *boot_image;
    uint8_t *pram_window;
    uint64_t pram_window_generation;
    unsigned pram_window_dispatches;
    h717_c_registers *regs;
    uint32_t identity, index_crc, xip_base;
    H717Stats stats;
    uint32_t pending_cycles;
    /* CSR, RVR, CVR, VTOR, AIRCR.PRIGROUP. */
    uint32_t system[5], xip_ctrl;
    bool reset_requested, halted, pram_loaded;
    uint32_t irq_enabled[8], irq_pending[8], irq_clear_enable[8], irq_clear_pending[8];
    bool systick_pending, irq_ready;
    h717_c_dma dma;
    uint16_t *pixels;
    h717_c_lcd_checkpoint lcd;
    bool display_shown, last_display_enabled;
    uint64_t last_pixel_cycle; /* Presentation hint only, excluded from guest state. */
    h717_c_timers timers;
    uint32_t battery_ctrl, battery_cmd, battery_sample;
    uint64_t battery_cycles;
    bool battery_running, battery_irq;
    h717_c_sysctrl sysctrl;
    uint32_t checksum[8];
    uint64_t checksum_calculations;
    h717_c_flashctl flash;
    bool boot_rom_hidden;
    h717_c_checkpoint_chip chip;
    h717_c_checkpoint_bus_io bus_io;
    MachineUart uart;
    h717_c_checkpoint_gpio ports[3];
    uint8_t buttons, dial_queue[64], dial_head, dial_count;
    uint64_t dial_due;
    uint32_t pmu[6];
    SaveRegister snsys[SAVE_REGS];
    SavePage overlay[SAVE_PAGES];
    unsigned snsys_count, overlay_count;
    uint32_t rtc_seconds, wall_seconds, wall_rtc;
    uint32_t audio_voice_offset;
    uint64_t rtc_remainder;
    bool pmu_sleep, rtc_configured, power_down, pll_locked, wake_requested, wall_valid;
    uint8_t *flash_page, *flash_scratch;
#if H717_GROUP_READ
    uint8_t *span;
    uint32_t span_page,span_next,span_start,span_end,span_len;
    bool span_used,span_disabled;
#endif
    size_t flash_tags[CACHE_SLOTS];
    bool flash_recent[CACHE_SLOTS / 2], flash_two_way, flash_fast_reads;
    bool aligned_sram, dispatch_batch;
    uint64_t pram_generation, flash_revision;
    uint64_t glacier_crc_generation;
    bool glacier_crc_valid, glacier_crc_matches;
    uint32_t bus_pc, flash_error;
    size_t te_offset;
    uint64_t te_generation, te_cycles, te_deadline;
    bool te_enabled, te_filter_enabled;
    uint32_t te_filter_base;
    h717_c_exception_trace_fn exception_trace;
    void *exception_trace_context;
    uint64_t exception_count, exception_order_hash;
    uint64_t countdown_calls, countdown_skipped;
    uint64_t pair_generation, pair_hits, pair_tries, renderer_hits, renderer_instructions;
    bool pair_enabled, pair_checked, pair_signature_valid;
    uint64_t palette_pairs, palette_generation;
    uint32_t palette_entry_sp;
    bool palette_enabled, palette_variant, palette_active;
    bool hook_filter, glacier_2bit_enabled;
    uint64_t glacier_2bit_steps;
    bool recomp_enabled, recomp_hot, recomp_profile_enabled;
    uint64_t recomp_generation, recomp_counts[2][6];
    bool native_blitter, native_blitter_call, native_blitter_612c;
    uint32_t native_blitter_612c_sp;
    uint32_t native_blitter_return, native_blitter_sp;
    uint64_t native_blitter_generation, native_blitter_steps[2], native_blitter_xip_steps;
    uint64_t renderer_verified_generation, renderer_verified_steps, driver_generation;
    bool renderer_verified, driver_gate;
#ifdef H717_RENDERER_BITMAP
    uint32_t renderer_pc_bitmap[10];
#endif
    uint64_t hook_steps;

    bool countdown_disabled;
    uint32_t flash_metrics[4], interpreter_metrics[3];
    uint64_t native_thumb_metrics[5];
    bool quiet_metrics;
    bool cost_sample, cost_nested;
    uint32_t cost_start;
};

#ifdef ESP_PLATFORM
extern void *h717_alloc(size_t size, size_t alignment);
extern void h717_free(void *memory, size_t size, size_t alignment);
#endif

static H717Machine *allocate_machine(void)
{
#ifdef ESP_PLATFORM
    H717Machine *machine = h717_alloc(sizeof(H717Machine), _Alignof(H717Machine));
    if (machine) memset(machine, 0, sizeof(*machine));
    return machine;
#else
    return calloc(1, sizeof(H717Machine));
#endif
}

enum { BENCH_GROUPS = 4, BENCH_LOOP_SECTIONS = 9, BENCH_FLASH_FIELDS = 3, BENCH_PERIOD = 257 };

typedef struct {
    bool active;
    unsigned kind;
    uint32_t start, pc;
    uint32_t flash[BENCH_FLASH_FIELDS];
} BenchSample;

static atomic_bool bench_enabled;
static _Atomic uint32_t bench_seq[BENCH_GROUPS], bench_calls[BENCH_GROUPS], bench_cycles[BENCH_GROUPS];
static _Atomic uint32_t bench_flash[BENCH_FLASH_FIELDS], bench_peak_flash[BENCH_FLASH_FIELDS];
static _Atomic uint32_t bench_loop_seq, bench_loop_calls, bench_loop_cycles[BENCH_LOOP_SECTIONS];
static _Atomic uint32_t bench_interp_max, bench_interp_pc;

static uint32_t bench_load(const _Atomic uint32_t *counter)
{
    return atomic_load_explicit(counter, memory_order_relaxed);
}

static void bench_add(_Atomic uint32_t *counter, uint32_t amount)
{
    atomic_fetch_add_explicit(counter, amount, memory_order_relaxed);
}

static uint32_t bench_drain(_Atomic uint32_t *counter)
{
    return atomic_exchange_explicit(counter, 0, memory_order_relaxed);
}

static bool bench_active(void)
{
    return atomic_load_explicit(&bench_enabled, memory_order_relaxed);
}

static BenchSample bench_sample_begin(unsigned kind, uint32_t pc)
{
    BenchSample sample = {.kind = kind, .pc = pc};
    sample.active = bench_active() &&
                    atomic_fetch_add_explicit(&bench_seq[kind], 1, memory_order_relaxed) % BENCH_PERIOD == 0;
    if (sample.active) {
        if (!kind)
            for (unsigned i = 0; i < BENCH_FLASH_FIELDS; ++i) sample.flash[i] = bench_load(&bench_flash[i]);
        sample.start = h717_c_host_cycle_count();
    }
    return sample;
}

static void bench_sample_end(const BenchSample *sample)
{
    if (!sample->active) return;
    uint32_t ticks = h717_c_host_cycle_count() - sample->start;
    bench_add(&bench_calls[sample->kind], 1);
    bench_add(&bench_cycles[sample->kind], ticks);
    /* Measurement and draining run on the machine's owning worker. */
    if (!sample->kind && ticks > bench_load(&bench_interp_max)) {
        atomic_store_explicit(&bench_interp_max, ticks, memory_order_relaxed);
        atomic_store_explicit(&bench_interp_pc, sample->pc, memory_order_relaxed);
        for (unsigned i = 0; i < BENCH_FLASH_FIELDS; ++i)
            atomic_store_explicit(&bench_peak_flash[i], bench_load(&bench_flash[i]) - sample->flash[i],
                                  memory_order_relaxed);
    }
}

static BenchSample bench_loop_begin(void)
{
    BenchSample sample = {0};
    sample.active = bench_active() &&
        atomic_fetch_add_explicit(&bench_loop_seq, 1, memory_order_relaxed) % BENCH_PERIOD == 0;
    if (sample.active) {
        bench_add(&bench_loop_calls, 1);
        sample.start = h717_c_host_cycle_count();
    }
    return sample;
}

static void bench_loop_mark(BenchSample *sample, unsigned next)
{
    if (!sample->active) return;
    uint32_t now = h717_c_host_cycle_count();
    bench_add(&bench_loop_cycles[sample->kind], now - sample->start);
    sample->start = now;
    sample->kind = next;
    if (next == BENCH_LOOP_SECTIONS) sample->active = false;
}

bool h717_bench_available(void)
{
#ifdef __XTENSA__
    return true;
#else
    return false;
#endif
}

void h717_bench_cost_enable(bool enable)
{
    for (unsigned i = 0; i < BENCH_GROUPS; ++i) {
        bench_drain(&bench_seq[i]);
        bench_drain(&bench_calls[i]);
        bench_drain(&bench_cycles[i]);
    }
    for (unsigned i = 0; i < BENCH_LOOP_SECTIONS; ++i) bench_drain(&bench_loop_cycles[i]);
    bench_drain(&bench_loop_seq);
    bench_drain(&bench_loop_calls);
    bench_drain(&bench_interp_max);
    bench_drain(&bench_interp_pc);
    for (unsigned i = 0; i < BENCH_FLASH_FIELDS; ++i) bench_drain(&bench_peak_flash[i]);
    atomic_store_explicit(&bench_enabled, enable, memory_order_relaxed);
}

uint32_t h717_bench_loop_take(size_t index)
{
    if (index == BENCH_LOOP_SECTIONS) return bench_drain(&bench_loop_calls);
    return index < BENCH_LOOP_SECTIONS ? bench_drain(&bench_loop_cycles[index]) : 0;
}

uint32_t h717_bench_flash_counter(size_t index)
{
    return index < BENCH_FLASH_FIELDS ? bench_load(&bench_flash[index]) : 0;
}

uint32_t h717_bench_peak_flash_take(size_t index)
{
    return index < BENCH_FLASH_FIELDS ? bench_drain(&bench_peak_flash[index]) : 0;
}

uint64_t h717_bench_interp_max_take(void)
{
    uint32_t ticks = bench_drain(&bench_interp_max);
    return (uint64_t)ticks << 32 | bench_drain(&bench_interp_pc);
}

uint64_t h717_bench_cost_take(size_t kind)
{
    if (kind >= BENCH_GROUPS) return 0;
    uint32_t count = bench_drain(&bench_calls[kind]);
    return (uint64_t)count << 32 | bench_drain(&bench_cycles[kind]);
}

enum { PLAY_COST_SECTIONS = 21 };
static atomic_bool play_ccount_enabled;
static _Atomic uint32_t play_ccount_calls[PLAY_COST_SECTIONS], play_ccount_cycles[PLAY_COST_SECTIONS];

typedef struct { bool active; uint32_t start; } PlayScope;

void h717_play_ccount_enable(bool enable)
{
    atomic_store_explicit(&play_ccount_enabled, enable, memory_order_relaxed);
}

uint64_t h717_play_ccount_take(size_t section)
{
    if (section >= PLAY_COST_SECTIONS) return 0;
    uint32_t calls = bench_drain(&play_ccount_calls[section]);
    return (uint64_t)calls << 32 | bench_drain(&play_ccount_cycles[section]);
}

bool h717_play_timing_available(void)
{
#ifdef __XTENSA__
    return true;
#else
    return false;
#endif
}

static PlayScope play_scope(void)
{
    PlayScope scope = { .active = atomic_load_explicit(&play_ccount_enabled, memory_order_relaxed) };
    if (scope.active) scope.start = h717_c_host_cycle_count();
    return scope;
}

static void play_record(unsigned section, uint32_t elapsed)
{
    bench_add(&play_ccount_calls[section], 1);
    bench_add(&play_ccount_cycles[section], elapsed);
}

static void play_end(PlayScope scope, unsigned section)
{
    if (scope.active) play_record(section, h717_c_host_cycle_count() - scope.start);
}

static atomic_bool cost_enabled;
static _Atomic uint32_t cost_sequence, cost_totals[5];

void h717_cost_enable(bool enable)
{
    if (enable) {
        bench_drain(&cost_sequence);
        for (unsigned i = 0; i < 5; ++i) bench_drain(&cost_totals[i]);
    }
    atomic_store_explicit(&cost_enabled, enable, memory_order_relaxed);
}

uint32_t h717_cost_counter(size_t index)
{
    return index < 5 ? bench_load(&cost_totals[index]) : 0;
}

static void cost_begin(H717Machine *m)
{
    m->cost_sample = atomic_load_explicit(&cost_enabled, memory_order_relaxed) &&
        atomic_fetch_add_explicit(&cost_sequence, 1, memory_order_relaxed) % BENCH_PERIOD == 0;
    if (m->cost_sample) {
        bench_add(&cost_totals[0], 1);
        m->cost_start = h717_c_host_cycle_count();
    }
}

static void cost_end(H717Machine *m)
{
    if (m->cost_sample) {
        bench_add(&cost_totals[1], h717_c_host_cycle_count() - m->cost_start);
        m->cost_sample = false;
    }
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static uint32_t crc32(const uint8_t *bytes, size_t count)
{
    return ~h717_c_crc32_update(UINT32_MAX, bytes, count);
}

static bool read_image(H717Machine *m, uint32_t offset, uint8_t *out, size_t len)
{
    return offset <= m->image_size && len <= m->image_size - offset &&
           m->read(m->context, offset, out, len);
}

void h717_destroy(H717Machine *m)
{
    if (!m) return;
    if (m->regs) h717_c_registers_destroy(m->regs);
    for (unsigned i = 0; i < m->overlay_count; ++i)
        h717_c_ram_free(m->overlay[i].bytes, PAGE_SIZE);
    if (m->flash_page) h717_c_ram_free(m->flash_page, CACHE_SLOTS * PAGE_SIZE);
#if H717_GROUP_READ
    free(m->span);
#endif
    if (m->flash_scratch) h717_c_ram_free(m->flash_scratch, PAGE_SIZE);
    if (m->pixels) h717_c_ram_free((uint8_t *)m->pixels, LCD_PIXELS * sizeof(*m->pixels));
    if (m->index) h717_c_ram_free(m->index, INDEX_SIZE);
    if (m->boot_image) h717_c_ram_free(m->boot_image, BOOT_ROM_SIZE);
    if (m->mailbox) h717_c_ram_free(m->mailbox, PAGE_SIZE);
    if (m->sram) h717_c_ram_free(m->sram, SRAM_SIZE);
    if (m->pram) h717_c_ram_free(m->pram, PRAM_SIZE);
    if (m->pram_window) h717_c_ram_free(m->pram_window, 2 * H717_PRAM_WINDOW_SIZE);
#ifdef ESP_PLATFORM
    h717_free(m, sizeof(*m), _Alignof(H717Machine));
#else
    free(m);
#endif
}

H717Machine *h717_create_reader(H717Read read, void *context, size_t length)
{
    if (!read || length < HEADER_SIZE || length > 12u * 1024u * 1024u) return NULL;
    uint8_t header[HEADER_SIZE];
    if (!read(context, 0, header, sizeof header) || !h717_c_rom_layout(header, length) ||
        crc32(header, 52) != read_le32(header + 52)) return NULL;

    H717Machine *m = allocate_machine();
    if (!m) return NULL;
#if H717_GROUP_READ
    m->span_next=m->span_len=0;
#endif
    for (size_t i = 0; i < CACHE_SLOTS; ++i) m->flash_tags[i] = SIZE_MAX;
    m->exception_order_hash = UINT64_C(0xcbf29ce484222325);
    m->ports[1].periodic = true;
    m->ports[1].periodic_pin = 10;
    m->ports[1].half_period = 800000;
    m->battery_sample = 0x3ff;
    m->sysctrl.clk_ctrl = 1;
    m->te_deadline = UINT64_MAX;
    m->dispatch_batch = true;
    m->flash.config = 0x40;
    m->flash.response = 0xc217;
    m->checksum[6] = 0xa001;
    m->uart.dll = 26;
    m->uart.fcr = 1;
    m->uart.lcr = 3;
    m->uart.fdr = 0x100;
    m->uart.ctrl = 0xc1;
    for (unsigned port = 0; port < 3; ++port) {
        m->ports[port].inputs = UINT32_MAX;
        m->ports[port].regs[0] = UINT32_MAX;
    }
    m->read = read;
    m->context = context;
    m->image_size = length;
    m->identity = read_le32(header + 16);
    m->chip.device_key = read_le32(header + 20);
    m->chip.device_key_valid = true;
    m->chip.legacy_pin_data = UINT32_MAX;
    m->bus_io.spi[1] = 2;
    m->bus_io.spi[2] = 5;
    m->chip.adc[0].sample = m->chip.adc[1].sample = 0xc00;
    m->xip_base = read_le32(header + 24);
    m->pram = h717_c_ram_alloc(PRAM_SIZE);
    m->sram = h717_c_ram_alloc(SRAM_SIZE);
    m->mailbox = h717_c_ram_alloc(PAGE_SIZE);
    m->index = h717_c_ram_alloc(INDEX_SIZE);
    m->pixels = (uint16_t *)h717_c_ram_alloc(LCD_PIXELS * sizeof(*m->pixels));
    if (!m->pram || !m->sram || !m->mailbox || !m->index || !m->pixels) goto fail;
    for (size_t i = 0; i < LCD_PIXELS; ++i) m->pixels[i] = 0x1084;
    m->lcd.ctrl = 1;
    m->lcd.fb_base_addr = UINT32_C(0x18008000);
    m->lcd.enabled = true;
    m->lcd.dirty = true;

    uint32_t index = read_le32(header + 44), data = read_le32(header + 48);
    if (!read_image(m, index, m->index, INDEX_SIZE)) goto fail;
    for (uint32_t i = 0; i < INDEX_SIZE; i += 12) {
        if (!h717_c_rom_entry(m->index + i, data, length)) goto fail;
    }
    m->index_crc = crc32(m->index, INDEX_SIZE);
    m->pram_loaded = true;

    if (!read_image(m, read_le32(header + 36), m->pram, PRAM_SIZE) ||
        !read_image(m, read_le32(header + 40), m->mailbox, PAGE_SIZE) ||
        crc32(m->pram, PRAM_SIZE) != read_le32(header + 56) ||
        crc32(m->mailbox, PAGE_SIZE) != read_le32(header + 60)) goto fail;

    m->glacier_2bit_enabled = m->identity == UINT32_C(0x6d7bd5a6) &&
                             read_le32(header + 56) == UINT32_C(0xb8f398da);
    uint32_t sp = read_le32(m->pram), pc = read_le32(m->pram + 4);
    if (sp < UINT32_C(0x18000000) || sp > UINT32_C(0x18020000) ||
        !(pc & 1) || (pc & ~UINT32_C(1)) >= PRAM_SIZE) goto fail;

    const h717_c_registers initial = {
        .msp = sp, .psp = UINT32_C(0x20010000), .lr = UINT32_MAX,
        .pc = pc & ~UINT32_C(1), .xpsr = UINT32_C(0x01000000),
    };
    m->regs = h717_c_registers_create(&initial);
    if (!m->regs) goto fail;
#ifdef ESP_PLATFORM
    log_memory_region("create", "PRAM", m->pram, PRAM_SIZE);
    log_memory_region("create", "SRAM", m->sram, SRAM_SIZE);
    log_memory_region("create", "ROM cache", m->flash_page, CACHE_SLOTS * PAGE_SIZE);
#endif
    return m;

fail:
    h717_destroy(m);
    return NULL;
}

static void uart_push(UartQueue *queue, uint8_t *bytes, unsigned size, uint8_t byte)
{
    bytes[(queue->head + queue->count) & (size - 1)] = byte;
    ++queue->count;
}

static uint8_t uart_pop(UartQueue *queue, const uint8_t *bytes, unsigned size)
{
    if (!queue->count) return 0;
    uint8_t value = bytes[queue->head];
    queue->head = (queue->head + 1) & (size - 1);
    --queue->count;
    return value;
}

static uint32_t uart_baud(const MachineUart *u)
{
    uint32_t divisor = (uint32_t)u->dlm * 256 + u->dll;
    if (!divisor) return 0;
    unsigned mul = (u->fdr >> 4) & 15, div = u->fdr & 15;
    unsigned fraction = mul ? mul + div : 1;
    return (UINT32_C(96000000) * (mul ? mul : 1)) /
           ((u->fdr & 0x100 ? 8u : 16u) * divisor * fraction);
}

static uint32_t uart_lsr(const MachineUart *u)
{
    bool stopped = (u->ctrl & 0x81) != 0x81;
    bool tx_empty = stopped || !u->tx.count;
    bool tx_full = !stopped && u->tx.count == UART_FIFO;
    return (u->rx.count ? 1u : 1u << 11) | (!tx_full ? 1u << 5 : 1u << 10) |
           (tx_empty ? (1u << 6) | (1u << 9) : 0) |
           (u->rx.count == UART_FIFO ? 1u << 12 : 0);
}

static uint32_t uart_irq(const MachineUart *u)
{
    static const uint8_t thresholds[] = {1, 4, 8, 14};
    if ((u->ier & 4) && (uart_lsr(u) & 0x9e)) return 6;
    if ((u->ier & 1) && u->rx.count >= thresholds[(u->fcr >> 6) & 3]) return 4;
    if ((u->ier & 16) && !u->tx.count) return 14;
    if ((u->ier & 2) && u->tx.count < UART_FIFO) return 2;
    return 1;
}

static uint32_t uart_read(MachineUart *u, uint32_t offset)
{
    switch (offset) {
    case 0: return u->lcr & 0x80 ? u->dll : uart_pop(&u->rx, u->rx_fifo, UART_FIFO);
    case 4: return u->lcr & 0x80 ? u->dlm : u->ier;
    case 8:
        return uart_irq(u) | (u->fcr & 1 ? 0xc0 : 0) |
               (!u->tx.count ? 1u << 11 : 0) | (u->tx.count == UART_FIFO ? 1u << 12 : 0) |
               (!u->rx.count ? 1u << 13 : 0) | (u->rx.count == UART_FIFO ? 1u << 14 : 0);
    case 0xc: return u->lcr;
    case 0x14: return uart_lsr(u);
    case 0x1c: return u->scr;
    case 0x20: return u->abctrl;
    case 0x28: return u->fdr;
    case 0x30: return u->ctrl;
    case 0x34: return u->hden;
    default: return 0;
    }
}

static void uart_log_guest_byte(MachineUart *u, uint8_t byte)
{
    if (u->diagnostic) {
        size_t n = u->history_length;
        if (byte == 'K' && n >= 2 && u->history[n - 2] == 'N' && u->history[n - 1] == 'A')
            u->refused = true;
        if (byte == '\r') byte = '\n';
        if (byte == '\n' || (byte >= 32 && byte <= 126)) u->history[u->history_length++] = byte;
        if (u->history_length > H717_C_UART_HISTORY) {
            u->history_length -= 2000;
            memmove(u->history, u->history + 2000, u->history_length);
        }
    }
}

static void uart_write(MachineUart *u, uint32_t offset, uint32_t value)
{
    switch (offset) {
    case 0:
        if (u->lcr & 0x80) {
            u->dll = (uint8_t)value;
            u->tx_phase = 0;
            u->rx_phase = 0;
        } else {
            uart_log_guest_byte(u, (uint8_t)value);
            if (u->tx.count < UART_FIFO)
                uart_push(&u->tx, u->tx_fifo, UART_FIFO, (uint8_t)value);
            else ++u->tx_dropped;
        }
        break;
    case 4:
        if (u->lcr & 0x80) {
            u->dlm = (uint8_t)value;
            u->tx_phase = 0;
            u->rx_phase = 0;
        } else {
            u->ier = value & 0x317;
        }
        break;
    case 8:
        if (value & 2) {
            u->rx_discarded += u->rx.count;
            u->rx.count = 0;
            u->rx_phase = 0;
        }
        if (value & 4) {
            u->tx.count = 0;
            u->tx_phase = 0;
        }
        u->fcr = value & ~UINT32_C(6);
        break;
    case 0xc: u->lcr = value & 255; u->tx_phase = 0; u->rx_phase = 0; break;
    case 0x1c: u->scr = value; break;
    case 0x20: u->abctrl = value & 7; break;
    case 0x28: u->fdr = value & 0x1ff; u->tx_phase = 0; u->rx_phase = 0; break;
    case 0x30: u->ctrl = value & 0xc1; break;
    case 0x34: u->hden = value & 1; break;
    }
    u->irq_pending = uart_irq(u) != 1;
}

static void uart_tick(H717Machine *m, uint32_t cycles)
{
    MachineUart *u = &m->uart;
    uint32_t baud = uart_baud(u);
    if (baud) {
        if (!u->tx.count || (u->ctrl & 0x81) != 0x81) {
            u->tx_phase = 0;
        } else {
            uint64_t bits = 7 + (u->lcr & 3) + ((u->lcr >> 3) & 1) + ((u->lcr >> 2) & 1);
            uint64_t threshold = UINT64_C(96000000) * bits;
            uint64_t credit = (uint64_t)cycles * baud;
            u->tx_phase = credit > UINT64_MAX - u->tx_phase ? UINT64_MAX : u->tx_phase + credit;
            while (u->tx_phase >= threshold) {
                if (!u->tx.count) { u->tx_phase = 0; break; }
                if (u->host_tx.count == UART_TX_RING) break;
                uart_push(&u->host_tx, u->out, UART_TX_RING, uart_pop(&u->tx, u->tx_fifo, UART_FIFO));
                u->tx_phase -= threshold;
            }
        }
        if ((u->ctrl & 0x41) == 0x41) {
            while (u->host_rx.count && u->rx.count < UART_FIFO)
                uart_push(&u->rx, u->rx_fifo, UART_FIFO, uart_pop(&u->host_rx, u->in, UART_LINE));
        }
        u->rx_phase = 0;
    }
    u->irq_pending = uart_irq(u) != 1;
    if (u->irq_pending)
        h717_c_nvic_request(m->irq_pending, &m->irq_ready, 37);
}

size_t h717_uart_rx(H717Machine *m, const uint8_t *data, size_t count)
{
    if (!m || !data) return 0;
    MachineUart *u = &m->uart;
    if ((u->ctrl & 0x41) != 0x41) return count;
    size_t available = UART_LINE - u->host_rx.count;
    if (count > available) count = available;
    for (size_t i = 0; i < count; ++i) uart_push(&u->host_rx, u->in, UART_LINE, data[i]);
    return count;
}

size_t h717_uart_tx(H717Machine *m, uint8_t *out, size_t count)
{
    if (!m || !out) return 0;
    MachineUart *u = &m->uart;
    if (count > u->host_tx.count) count = u->host_tx.count;
    for (size_t i = 0; i < count; ++i) out[i] = uart_pop(&u->host_tx, u->out, UART_TX_RING);
    return count;
}

static uint32_t snsys_read(const H717Machine *m, uint32_t key)
{
    for (unsigned i = 0; i < m->snsys_count && m->snsys[i].key <= key; ++i)
        if (m->snsys[i].key == key) return m->snsys[i].value;
    return 0;
}

static bool snsys_set(H717Machine *m, uint32_t key, uint32_t value)
{
    unsigned i = 0;
    while (i < m->snsys_count && m->snsys[i].key < key) ++i;
    if (i == m->snsys_count || m->snsys[i].key != key) {
        if (m->snsys_count == SAVE_REGS) return false;
        memmove(m->snsys + i + 1, m->snsys + i, (m->snsys_count - i) * sizeof(*m->snsys));
        ++m->snsys_count;
    }
    m->snsys[i] = (SaveRegister){key, value};
    return true;
}

size_t h717_save(H717Machine *m, uint8_t *out, size_t capacity)
{
    if (!m) return 0;
    size_t needed = 32 + 8 * m->snsys_count + (PAGE_SIZE + 4) * m->overlay_count;
    if (!out) return needed;
    if (capacity < needed) return 0;
    h717_c_save_header(out, m->identity, m->rtc_seconds, m->snsys_count,
                       m->overlay_count, (uint32_t)needed);
    size_t at = 32;
    for (unsigned i = 0; i < m->snsys_count; ++i, at += 8)
        h717_c_save_register_write(out + at, m->snsys[i].key, m->snsys[i].value);
    for (unsigned i = 0; i < m->overlay_count; ++i, at += PAGE_SIZE + 4)
        h717_c_save_page_write(out + at, m->overlay[i].page, m->overlay[i].bytes);
    uint32_t sum = crc32(out, 28) ^ crc32(out + 32, needed - 32);
    for (unsigned i = 0; i < 4; ++i) out[28 + i] = (uint8_t)(sum >> (8 * i));
    return needed;
}

bool h717_restore_save(H717Machine *m, const uint8_t *source, size_t length)
{
    if (!m || !source || length < 32 || length > 1024 * 1024 || m->stats.instructions)
        return false;
    if (!h717_c_save_validate(source, length, m->identity,
                              crc32(source, 28) ^ crc32(source + 32, length - 32))) return false;
    unsigned registers = read_le32(source + 16), pages = read_le32(source + 20);
    SaveRegister merged[SAVE_REGS];
    memcpy(merged, m->snsys, m->snsys_count * sizeof(*merged));
    unsigned count = m->snsys_count;
    size_t at = 32;
    bool rtc_configured = m->rtc_configured;
    for (unsigned i = 0; i < registers; ++i, at += 8) {
        uint32_t key = read_le32(source + at), value = read_le32(source + at + 4);
        unsigned j = 0;
        while (j < count && merged[j].key < key) ++j;
        if (j == count || merged[j].key != key) {
            if (count == SAVE_REGS) return false;
            memmove(merged + j + 1, merged + j, (count - j) * sizeof(*merged));
            ++count;
        }
        merged[j] = (SaveRegister){key, value};
        rtc_configured |= key == 0x200;
    }
    SavePage staged[SAVE_PAGES];
    for (unsigned i = 0; i < pages; ++i, at += PAGE_SIZE + 4) {
        uint8_t *bytes = h717_c_ram_alloc(PAGE_SIZE);
        if (!bytes) {
            while (i) h717_c_ram_free(staged[--i].bytes, PAGE_SIZE);
            return false;
        }
        memcpy(bytes, source + at + 4, PAGE_SIZE);
        staged[i] = (SavePage){read_le32(source + at), bytes};
    }
    for (unsigned i = 0; i < m->overlay_count; ++i) h717_c_ram_free(m->overlay[i].bytes, PAGE_SIZE);
    memcpy(m->overlay, staged, pages * sizeof(*staged));
    m->overlay_count = pages;
    memcpy(m->snsys, merged, count * sizeof(*merged));
    m->snsys_count = count;
    m->rtc_configured = rtc_configured;
    m->rtc_seconds = read_le32(source + 12);
    m->wall_valid = false;
    return true;
}

static bool sleeping(const H717Machine *m)
{
    return m->pmu_sleep || m->power_down || (snsys_read(m, 0x300) & 1);
}

static void reset_cpu(H717Machine *m)
{
    *m->regs = (h717_c_registers){
        .msp = read_le32(m->pram), .psp = UINT32_C(0x20010000), .lr = UINT32_MAX,
        .pc = read_le32(m->pram + 4) & ~UINT32_C(1), .xpsr = UINT32_C(0x01000000),
    };
    memset(m->system, 0, sizeof m->system);
    memset(m->irq_enabled, 0, sizeof m->irq_enabled);
    memset(m->irq_pending, 0, sizeof m->irq_pending);
    memset(m->irq_clear_enable, 0, sizeof m->irq_clear_enable);
    memset(m->irq_clear_pending, 0, sizeof m->irq_clear_pending);
    m->pending_cycles = 0;
    m->reset_requested = false;
    m->halted = false;
    m->systick_pending = false;
    m->irq_ready = true;
    m->power_down = false;
    if (snsys_read(m, 0x300) & 1) snsys_set(m, 0x300, snsys_read(m, 0x300) & ~UINT32_C(1));
    m->stats.cycles = 0;
    m->uart.rx.count = 0;
    m->uart.tx.count = 0;
    m->uart.tx_phase = 0;
    m->uart.rx_phase = 0;
}

static void mark_rtc_wake(H717Machine *m)
{
    uint32_t alarm = snsys_read(m, 0x230);
    if (alarm >= m->rtc_seconds) alarm = m->rtc_seconds ? m->rtc_seconds - 1 : 0;
    if (!snsys_set(m, 0x230, alarm) ||
        !snsys_set(m, 0x234, (snsys_read(m, 0x234) & ~UINT32_C(0x100)) | 0xa00))
        m->stats.error = 3;
    m->wake_requested = true;
}

static void wake(H717Machine *m, bool by_rtc)
{
    if (!sleeping(m)) return;
    if (!by_rtc) mark_rtc_wake(m);
    m->wake_requested = false;
    m->pmu[1] |= by_rtc ? 0x90 : 0xc0;
    m->pmu_sleep = false;
    reset_cpu(m);
    m->dial_due = 0;
}

static void tick_rtc(H717Machine *m, uint32_t cycles)
{
    if (m->rtc_configured && !(snsys_read(m, 0x200) & 0x80)) return;
    if (h717_c_rtc_advance(&m->rtc_seconds, &m->rtc_remainder, cycles, snsys_read(m, 0x230)))
        mark_rtc_wake(m);
}

void h717_clock(H717Machine *m, uint32_t seconds)
{
    if (!m) return;
    if (!m->wall_valid) {
        m->wall_seconds = seconds;
        m->wall_rtc = m->rtc_seconds;
        m->wall_valid = true;
    }
    uint32_t delta = m->wall_rtc + (seconds - m->wall_seconds) - m->rtc_seconds;
    if (delta == 0 || delta >= UINT32_C(0x80000000) ||
        (m->rtc_configured && !(snsys_read(m, 0x200) & 0x80))) return;
    uint64_t cycles = (uint64_t)delta * UINT64_C(96000000);
    while (cycles) {
        uint32_t step = cycles > UINT32_MAX ? UINT32_MAX : (uint32_t)cycles;
        tick_rtc(m, step);
        cycles -= step;
    }
}

/* Read-only audio extraction follows Capybara's CT32B7 and factory voice model. */
uint32_t h717_audio_frequency(H717Machine *m, bool jade_forest)
{
    if (!m) return 0;
    const uint32_t *r = m->timers.buzzer_regs;
    uint32_t period = r[9], match = r[6];
    if (period && match && match < period) {
        if ((r[0] & 3) != 1 || !r[13]) return 0;
        uint64_t divisor = ((uint64_t)r[3] + 1) * period;
        uint32_t hz = (uint32_t)(72000000u / divisor);
        return hz >= 20 && hz <= 12000 ? hz : 0;
    }
    if (!m->sram[0x14284u + (jade_forest ? 8u : 0u)]) return 0;
    /* Locate the active voice only while the firmware's sound flag is set.
     * Cache the discovered address outside guest state. Validate every read. */
    uint32_t offset = m->audio_voice_offset;
    if (offset <= SRAM_SIZE - 16 && read_le32(m->sram + offset) == 0x05b8d800u &&
        m->sram[offset + 8] && read_le32(m->sram + offset + 12)) {
        uint32_t count = read_le32(m->sram + offset + 4);
        if (count && 750000u / count >= 20 && 750000u / count <= 12000) return 750000u / count;
    }
    for (offset = 0; offset <= SRAM_SIZE - 16; offset += 4) {
        if (read_le32(m->sram + offset) != 0x05b8d800u ||
            !m->sram[offset + 8] || !read_le32(m->sram + offset + 12)) continue;
        uint32_t count = read_le32(m->sram + offset + 4);
        if (count && 750000u / count >= 20 && 750000u / count <= 12000) {
            m->audio_voice_offset = offset;
            return 750000u / count;
        }
    }
    return 0;
}

void h717_clock_rebase(H717Machine *m)
{
    if (m) m->wall_valid = false;
}

#ifdef ESP_PLATFORM
void h717_log_execution(const H717Machine *m)
{
    if (!m || !m->regs) return;
    const h717_c_registers *r = m->regs;
    const uint32_t sp = !r->mode && (r->control & 2) ? r->psp : r->msp;
    ESP_LOGW("h717", "rom=%08x pc=%08x lr=%08x sp=%08x pending=%u sleep=%d error=%u heap=%u dma_max=%u",
             (unsigned)m->identity, (unsigned)r->pc, (unsigned)r->lr, (unsigned)sp,
             (unsigned)m->pending_cycles, sleeping(m), (unsigned)m->stats.error,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
}
#endif

void h717_stats(H717Machine *m, H717Stats *out)
{
    if (!m || !out) return;
    *out = m->stats;
    out->pc = m->regs->pc;
    out->frames = (uint32_t)m->lcd.frames;
    out->sleeping = sleeping(m);
    out->baud = (m->uart.ctrl & 1) && (m->uart.ctrl & 0xc0) ? uart_baud(&m->uart) : 0;
}

void h717_buttons(H717Machine *m, uint8_t mask)
{
    if (!m) return;
    static const unsigned pins[] = {9, 11, 10, 8};
    if (mask & ~m->buttons) wake(m, false);
    m->buttons = mask & 15;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t pin = UINT32_C(1) << pins[i];
        if (m->buttons & (1u << i)) m->ports[0].inputs &= ~pin;
        else m->ports[0].inputs |= pin;
    }
}

void h717_dial(H717Machine *m, int32_t delta)
{
    if (!m || delta == 0) return;
    wake(m, false);
    uint32_t count = delta < 0 ? 0u - (uint32_t)delta : (uint32_t)delta;
    if (count > 16) count = 16;
    static const uint8_t clockwise[] = {2, 0, 1, 3};
    static const uint8_t counterclockwise[] = {1, 0, 2, 3};
    const uint8_t *edges = delta > 0 ? clockwise : counterclockwise;
    while (count-- && m->dial_count <= 60) {
        for (unsigned i = 0; i < 4; ++i) {
            m->dial_queue[(m->dial_head + m->dial_count) & 63] = edges[i];
            ++m->dial_count;
        }
    }
}

static void tick_dial(H717Machine *m)
{
    if (!m->dial_count || m->stats.cycles < m->dial_due) return;
    m->ports[2].inputs = (m->ports[2].inputs & ~UINT32_C(3)) | m->dial_queue[m->dial_head];
    m->dial_head = (m->dial_head + 1) & 63;
    --m->dial_count;
    m->dial_due = m->stats.cycles + UINT64_C(1920000);
}

static void tick_gpio(H717Machine *m, uint32_t cycles)
{
    h717_c_checkpoint_gpio *port = &m->ports[1];
    if (!port->periodic) return;
    uint32_t pin = UINT32_C(1) << port->periodic_pin;
    uint64_t period = port->half_period > UINT64_MAX / 2 ? UINT64_MAX : port->half_period * 2;
    port->cycles += cycles;
    if (port->cycles >= period) port->cycles %= period ? period : 1;
    bool previous = (port->inputs & pin) != 0;
    if (port->cycles < port->half_period) {
        port->inputs |= pin;
        if (!previous && (port->regs[3] & pin)) {
            port->regs[4] |= pin;
            h717_c_nvic_request(m->irq_pending, &m->irq_ready, 27);
        }
    } else {
        port->inputs &= ~pin;
    }
}

typedef struct {
    unsigned count;
    SavePage pages[SAVE_PAGES];
} CheckpointPages;

static bool stage_checkpoint_page(void *context, uint32_t page, const uint8_t bytes[PAGE_SIZE])
{
    CheckpointPages *staged = context;
    uint8_t *data = h717_c_ram_alloc(PAGE_SIZE);
    if (!data) return false;
    memcpy(data, bytes, PAGE_SIZE);
    unsigned i = staged->count;
    while (i > 0 && staged->pages[i - 1].page > page) {
        staged->pages[i] = staged->pages[i - 1];
        --i;
    }
    staged->pages[i] = (SavePage){page, data};
    ++staged->count;
    return true;
}

bool h717_c_machine_checkpoint_load_core_lcd(H717Machine *m, const h717_c_checkpoint_view *view)
{
    h717_c_checkpoint_metadata meta;
    if (!m || !view || m->stats.instructions || m->identity != view->cpu.identity ||
        !h717_c_checkpoint_decode_metadata(view, &meta) || meta.stop > 3 ||
        (meta.erase_pending && (meta.erase_span[0] >= ROM_PAGES * PAGE_SIZE ||
                               meta.erase_span[1] > ROM_PAGES * PAGE_SIZE - meta.erase_span[0])))
        return false;

    const h717_c_checkpoint_field fields[] = {view->pram, view->sram, view->mailbox, view->boot_rom};
    const size_t sizes[] = {PRAM_SIZE, SRAM_SIZE, PAGE_SIZE, BOOT_ROM_SIZE};
    uint8_t *staged[4] = {NULL};
    uint8_t *scratch = NULL;
    uint16_t *pixels = NULL;
    h717_c_lcd_checkpoint lcd;
    h717_c_checkpoint_timing timing;
    h717_c_checkpoint_chip chip;
    h717_c_checkpoint_devices *devices = NULL;
    MachineUart *uart = NULL;
    h717_c_flashctl *flash = NULL;
    h717_c_checkpoint_bus_io *bus_io = NULL;
    h717_c_checkpoint_field display;
    CheckpointPages pages = {0};
    bool valid = false;
    for (size_t i = 0; i < 4; ++i) {
        staged[i] = h717_c_ram_alloc(sizes[i]);
        if (!staged[i] ||
            h717_c_json_decode_bytes(fields[i].json, fields[i].length, staged[i], sizes[i]) != sizes[i])
            goto done;
    }
    scratch = h717_c_ram_alloc(PAGE_SIZE);
    if (!scratch || !h717_c_checkpoint_decode_pages(view->pages.json, view->pages.length, ROM_PAGES,
                                                   scratch, stage_checkpoint_page, &pages))
        goto done;

    pixels = (uint16_t *)h717_c_ram_alloc(LCD_PIXELS * sizeof(*pixels));
    devices = (h717_c_checkpoint_devices *)h717_c_ram_alloc(sizeof(*devices));
    uart = (MachineUart *)h717_c_ram_alloc(sizeof(*uart));
    flash = (h717_c_flashctl *)h717_c_ram_alloc(sizeof(*flash));
    bus_io = (h717_c_checkpoint_bus_io *)h717_c_ram_alloc(sizeof(*bus_io));
    if (!pixels || !devices || !uart || !flash || !bus_io || !h717_c_checkpoint_display_field(view->peripherals, &display) ||
        !h717_c_checkpoint_decode_display(display, &lcd, pixels) ||
        !h717_c_checkpoint_decode_timing(view->peripherals, &timing) ||
        !h717_c_checkpoint_decode_devices(view->peripherals, devices) ||
        !h717_c_checkpoint_decode_uart(view->peripherals, uart) ||
        !h717_c_checkpoint_decode_flashctl(view->peripherals, flash) ||
        !h717_c_checkpoint_decode_chip(view->peripherals, &chip) ||
        !h717_c_checkpoint_decode_bus_io(view->peripherals, bus_io))
        goto done;

#if defined(ESP_PLATFORM) && defined(H717_V2_TRIAL)
    /* Only after all fields decode successfully. Preserve ownership and
     * the common invalidation path. No speculative 64 KiB allocation. */
    if (h717_trial_mode==6 && esp_ptr_internal(m->pram) && !esp_ptr_internal(staged[0]) &&
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT) >= 49152 &&
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA) >= 32768) {
        uint8_t *old=m->pram;
        memcpy(old,staged[0],PRAM_SIZE);
        m->pram=staged[0];
        staged[0]=old;
    }
#endif
    h717_c_ram_free(m->pram, PRAM_SIZE);
    h717_c_ram_free(m->sram, SRAM_SIZE);
    h717_c_ram_free(m->mailbox, PAGE_SIZE);
    if (m->boot_image) h717_c_ram_free(m->boot_image, BOOT_ROM_SIZE);
    m->pram = staged[0];
    m->sram = staged[1];
#ifdef ESP_PLATFORM
    log_memory_region("restore", "PRAM", m->pram, PRAM_SIZE);
    log_memory_region("restore", "SRAM", m->sram, SRAM_SIZE);
#endif
    m->mailbox = staged[2];
    if (boot_is_default(staged[3])) {
        h717_c_ram_free(staged[3], BOOT_ROM_SIZE);
        staged[3] = NULL;
    }
    m->boot_image = staged[3];
    ++m->pram_generation;
    for (unsigned i = 0; i < m->overlay_count; ++i)
        h717_c_ram_free(m->overlay[i].bytes, PAGE_SIZE);
    memcpy(m->overlay, pages.pages, pages.count * sizeof(*m->overlay));
    m->overlay_count = pages.count;
#if H717_GROUP_READ
    m->span_next=m->span_len=0;
#endif
    for (size_t i = 0; i < CACHE_SLOTS; ++i) m->flash_tags[i] = SIZE_MAX;
    memset(m->flash_recent, 0, sizeof m->flash_recent);

    *m->regs = view->cpu.regs;
    const h717_c_checkpoint_nvic *nvic = &view->cpu.nvic;
    memcpy(m->system, nvic->system, sizeof m->system);
    memcpy(m->irq_enabled, nvic->iser, sizeof m->irq_enabled);
    memcpy(m->irq_pending, nvic->ispr, sizeof m->irq_pending);
    memcpy(m->irq_clear_enable, nvic->icer, sizeof m->irq_clear_enable);
    memcpy(m->irq_clear_pending, nvic->icpr, sizeof m->irq_clear_pending);
    m->reset_requested = nvic->reset_requested != 0;
    m->systick_pending = nvic->systick_pending != 0;
    m->irq_ready = nvic->en_attente != 0;
    m->stats.instructions = meta.instructions;
    m->stats.cycles = view->cpu.cycles;
    m->pending_cycles = view->cpu.pending_cycles;
    m->stats.error = meta.stop;
    m->flash_error = meta.flash_error;
    m->pram_loaded = meta.pram_loaded;
    m->halted = view->cpu.halted != 0;
    m->bus_pc = meta.bus_pc;
    m->flash_revision = meta.flash_revision;
    m->boot_rom_hidden = meta.boot_hidden;
    m->sysctrl = timing.sys;
    m->timers = timing.timers;
    m->xip_ctrl = timing.xip_ctrl;
    m->xip_base = timing.xip_base;
    memcpy(m->snsys, devices->snsys, devices->snsys_count * sizeof(*m->snsys));
    m->snsys_count = devices->snsys_count;
    m->rtc_seconds = devices->rtc_seconds;
    m->rtc_remainder = devices->rtc_remainder;
    m->rtc_configured = false;
    for (unsigned i = 0; i < m->snsys_count; ++i)
        if (m->snsys[i].key == 0x200) m->rtc_configured = true;
    m->pll_locked = devices->pll_locked;
    m->wake_requested = devices->wake_requested;
    m->power_down = devices->power_down;
    m->pmu_sleep = devices->pmu_sleep;
    memcpy(m->pmu, devices->pmu, sizeof m->pmu);
    memcpy(m->ports, devices->ports, sizeof m->ports);
    m->dma = devices->dma;
    m->battery_ctrl = devices->battery_ctrl;
    m->battery_cmd = devices->battery_cmd;
    m->battery_sample = devices->battery_sample;
    m->battery_running = devices->battery_running;
    m->battery_irq = devices->battery_irq;
    m->battery_cycles = devices->battery_cycles;
    memcpy(m->checksum, devices->crc, sizeof m->checksum);
    m->checksum_calculations = devices->checksum_calculations;
    m->buttons = meta.buttons;
    m->dial_count = meta.dial_count;
    m->dial_head = 0;
    m->dial_due = meta.dial_due;
    memcpy(m->dial_queue, meta.dial, meta.dial_count);
    m->wall_valid = meta.wall_valid;
    m->wall_seconds = meta.wall[0];
    m->wall_rtc = meta.wall[1];
    uart->diagnostic = meta.uart_diagnostic;
    m->uart = *uart;
    flash->erase_hi = meta.erase_registers[0];
    flash->erase_lo = meta.erase_registers[1];
    flash->erase_offset = meta.erase_span[0];
    flash->erase_length = meta.erase_span[1];
    flash->erase_pending = meta.erase_pending;
    m->flash = *flash;
    m->chip = chip;
    m->bus_io = *bus_io;
    h717_c_ram_free((uint8_t *)m->pixels, LCD_PIXELS * sizeof(*pixels));
    m->pixels = pixels;
    m->lcd = lcd;
    m->display_shown = meta.shown_valid;
    m->last_display_enabled = meta.shown_enabled;
    pixels = NULL;

    memset(staged, 0, sizeof staged);
    pages.count = 0;
    valid = true;
done:
    for (size_t i = 0; i < 4; ++i)
        if (staged[i]) h717_c_ram_free(staged[i], sizes[i]);
    for (unsigned i = 0; i < pages.count; ++i)
        h717_c_ram_free(pages.pages[i].bytes, PAGE_SIZE);
    if (scratch) h717_c_ram_free(scratch, PAGE_SIZE);
    if (devices) h717_c_ram_free((uint8_t *)devices, sizeof(*devices));
    if (uart) h717_c_ram_free((uint8_t *)uart, sizeof(*uart));
    if (flash) h717_c_ram_free((uint8_t *)flash, sizeof(*flash));
    if (bus_io) h717_c_ram_free((uint8_t *)bus_io, sizeof(*bus_io));
    if (pixels) h717_c_ram_free((uint8_t *)pixels, LCD_PIXELS * sizeof(*pixels));
    return valid;
}

void h717_c_machine_checkpoint_capture_devices(const H717Machine *m,
                                               h717_c_checkpoint_devices *devices)
{
    memset(devices, 0, sizeof(*devices));
    memcpy(devices->snsys, m->snsys, m->snsys_count * sizeof(*m->snsys));
    devices->snsys_count = m->snsys_count;
    devices->rtc_seconds = m->rtc_seconds;
    devices->rtc_remainder = m->rtc_remainder;
    devices->pll_locked = m->pll_locked;
    devices->wake_requested = m->wake_requested;
    devices->power_down = m->power_down;
    devices->pmu_sleep = m->pmu_sleep;
    memcpy(devices->pmu, m->pmu, sizeof devices->pmu);
    memcpy(devices->ports, m->ports, sizeof devices->ports);
    devices->dma = m->dma;
    devices->battery_ctrl = m->battery_ctrl;
    devices->battery_cmd = m->battery_cmd;
    devices->battery_sample = m->battery_sample;
    devices->battery_running = m->battery_running;
    devices->battery_irq = m->battery_irq;
    devices->battery_cycles = m->battery_cycles;
    memcpy(devices->crc, m->checksum, sizeof devices->crc);
    devices->checksum_calculations = m->checksum_calculations;
}

size_t h717_c_machine_checkpoint_write_uart(const H717Machine *m, uint8_t out[H717_C_UART_JSON_MAX])
{
    return h717_c_checkpoint_encode_uart(out, &m->uart);
}

size_t h717_c_machine_checkpoint_write_flashctl(const H717Machine *m,
                                               uint8_t out[H717_C_FLASHCTL_JSON_MAX])
{
    return h717_c_checkpoint_encode_flashctl(out, &m->flash);
}

void h717_c_machine_checkpoint_capture_chip(const H717Machine *m, h717_c_checkpoint_chip *chip)
{
    *chip = m->chip;
}

size_t h717_c_machine_checkpoint_write_bus_io(const H717Machine *m,
                                              uint8_t out[H717_C_BUS_IO_JSON_MAX], bool usb)
{
    return usb ? h717_c_checkpoint_encode_usb(out, &m->bus_io)
               : h717_c_checkpoint_encode_spi(out, &m->bus_io);
}

bool h717_c_machine_checkpoint_load_display(H717Machine *m, h717_c_checkpoint_field display)
{
    if (!m) return false;
    uint16_t *pixels = (uint16_t *)h717_c_ram_alloc(LCD_PIXELS * sizeof(*pixels));
    if (!pixels) return false;
    h717_c_lcd_checkpoint lcd;
    if (!h717_c_checkpoint_decode_display(display, &lcd, pixels)) {
        h717_c_ram_free((uint8_t *)pixels, LCD_PIXELS * sizeof(*pixels));
        return false;
    }
    h717_c_ram_free((uint8_t *)m->pixels, LCD_PIXELS * sizeof(*pixels));
    m->pixels = pixels;
    m->lcd = lcd;
    return true;
}

size_t h717_c_machine_checkpoint_write_display(const H717Machine *m,
                                               uint8_t out[H717_C_LCD_JSON_MAX])
{
    return h717_c_checkpoint_encode_display(out, &m->lcd, m->pixels);
}

typedef struct {
    H717CheckpointWrite write;
    void *context;
    uint8_t *scratch;
    size_t length;
    uint32_t crc;
    bool good;
} CheckpointStream;

static void checkpoint_emit(CheckpointStream *stream, const uint8_t *bytes, size_t size)
{
    if (!stream->good) return;
    if (size > 4u * 1024u * 1024u - stream->length) {
        stream->good = false;
        return;
    }
    stream->length += size;
    if (stream->write) stream->good = stream->write(stream->context, bytes, size);
    else stream->crc = h717_c_crc32_update(stream->crc, bytes, size);
}

static void checkpoint_text(CheckpointStream *stream, const char *text)
{
    checkpoint_emit(stream, (const uint8_t *)text, strlen(text));
}

static void checkpoint_num(CheckpointStream *stream, uint64_t value)
{
    uint8_t ascii[20];
    size_t length = h717_c_json_u64(ascii, value);
    checkpoint_emit(stream, ascii, length);
}

static void checkpoint_bool(CheckpointStream *stream, bool value)
{
    checkpoint_text(stream, value ? "true" : "false");
}

static void checkpoint_pair(CheckpointStream *stream, uint32_t a, uint32_t b)
{
    checkpoint_text(stream, "[");
    checkpoint_num(stream, a);
    checkpoint_text(stream, ",");
    checkpoint_num(stream, b);
    checkpoint_text(stream, "]");
}

static void checkpoint_mem(CheckpointStream *stream, const uint8_t *bytes, size_t length)
{
    checkpoint_text(stream, "[");
    /* NULL represents the synthetic boot image. Chunk boundaries are
     * invisible in the serialized array, including its separators. */
    const size_t chunk = bytes ? 1024 : BOOT_CHUNK;
    for (size_t begin = 0; stream->good && begin < length; begin += chunk) {
        if (begin) checkpoint_text(stream, ",");
        size_t count = length - begin;
        if (count > chunk) count = chunk;
        const uint8_t *src = bytes ? bytes + begin : boot_stub + (begin ? BOOT_CHUNK : 0);
        size_t written = h717_c_json_encode_bytes(src, count, stream->scratch);
        checkpoint_emit(stream, stream->scratch + 1, written - 2);
    }
    checkpoint_text(stream, "]");
}

static void checkpoint_peripherals(CheckpointStream *stream, const H717Machine *m,
                                   const h717_c_checkpoint_devices *devices)
{
    uint8_t *scratch = stream->scratch;
#define SEND_FIELD(prefix, encode) do { \
        checkpoint_text(stream, prefix); \
        size_t length = (encode); \
        checkpoint_emit(stream, scratch, length); \
    } while (0)
    checkpoint_text(stream, "{\"sys\":{\"osc_ctrl\":");
    checkpoint_num(stream, m->sysctrl.osc_ctrl);
    checkpoint_text(stream, ",\"pinctrl\":");
    checkpoint_num(stream, m->sysctrl.pinctrl);
    checkpoint_text(stream, ",\"clk_ctrl\":");
    checkpoint_num(stream, m->sysctrl.clk_ctrl);
    checkpoint_text(stream, "}");
    SEND_FIELD(",\"fuses\":", h717_c_checkpoint_encode_fuses(scratch, &m->chip));
    SEND_FIELD(",\"snsys\":", h717_c_checkpoint_encode_snsys(scratch, devices));
    SEND_FIELD(",\"display\":", h717_c_machine_checkpoint_write_display(m, scratch));
    SEND_FIELD(",\"gpio\":", h717_c_checkpoint_encode_legacy_gpio(scratch, &m->chip));
    SEND_FIELD(",\"uart\":", h717_c_machine_checkpoint_write_uart(m, scratch));

    checkpoint_text(stream, ",\"timers\":{\"timer0_count\":");
    checkpoint_num(stream, m->timers.count);
    checkpoint_text(stream, ",\"timer0_reload\":");
    checkpoint_num(stream, m->timers.reload);
    checkpoint_text(stream, ",\"timer0_ctrl\":");
    checkpoint_num(stream, m->timers.control);
    checkpoint_text(stream, ",\"wdt_count\":");
    checkpoint_num(stream, m->timers.watchdog_count);
    checkpoint_text(stream, ",\"wdt_enabled\":");
    checkpoint_bool(stream, m->timers.watchdog_enabled);
    checkpoint_text(stream, ",\"buzzer_regs\":[");
    for (unsigned i = 0; i < 16; ++i) {
        if (i) checkpoint_text(stream, ",");
        checkpoint_num(stream, m->timers.buzzer_regs[i]);
    }
    checkpoint_text(stream, "]},\"xip\":{\"ctrl\":");
    checkpoint_num(stream, m->xip_ctrl);
    checkpoint_text(stream, ",\"base\":");
    checkpoint_num(stream, m->xip_base);
    checkpoint_text(stream, "}");

    SEND_FIELD(",\"adc\":", h717_c_checkpoint_encode_adc(scratch, &m->chip));
    SEND_FIELD(",\"flashctl\":", h717_c_machine_checkpoint_write_flashctl(m, scratch));
    SEND_FIELD(",\"crc\":", h717_c_checkpoint_encode_crc(scratch, devices));
    SEND_FIELD(",\"adc_pile\":", h717_c_checkpoint_encode_battery(scratch, devices));
    SEND_FIELD(",\"tic\":", h717_c_checkpoint_encode_tic(scratch, &m->chip));
    SEND_FIELD(",\"dma\":", h717_c_checkpoint_encode_dma(scratch, &m->dma));
    SEND_FIELD(",\"port0\":", h717_c_checkpoint_encode_gpio(scratch, &m->ports[0]));
    SEND_FIELD(",\"port1\":", h717_c_checkpoint_encode_gpio(scratch, &m->ports[1]));
    SEND_FIELD(",\"port2\":", h717_c_checkpoint_encode_gpio(scratch, &m->ports[2]));
    SEND_FIELD(",\"spi0\":", h717_c_machine_checkpoint_write_bus_io(m, scratch, false));
    SEND_FIELD(",\"pmu\":", h717_c_checkpoint_encode_pmu(scratch, devices));
    SEND_FIELD(",\"usb\":", h717_c_machine_checkpoint_write_bus_io(m, scratch, true));
#undef SEND_FIELD
    checkpoint_text(stream, "}");
}

static void checkpoint_payload(CheckpointStream *stream, const H717Machine *m,
                               const h717_c_checkpoint_devices *devices)
{
    h717_c_checkpoint_nvic nvic = {
        .reset_requested = m->reset_requested, .systick_pending = m->systick_pending,
        .en_attente = m->irq_ready,
    };
    memcpy(nvic.system, m->system, sizeof nvic.system);
    memcpy(nvic.iser, m->irq_enabled, sizeof nvic.iser);
    memcpy(nvic.icer, m->irq_clear_enable, sizeof nvic.icer);
    memcpy(nvic.ispr, m->irq_pending, sizeof nvic.ispr);
    memcpy(nvic.icpr, m->irq_clear_pending, sizeof nvic.icpr);
    uint8_t *scratch = stream->scratch;

    checkpoint_text(stream, "{\"identity\":");
    checkpoint_num(stream, m->identity);
    checkpoint_text(stream, ",\"regs\":");
    size_t size = h717_c_checkpoint_encode_regs(scratch, m->regs);
    checkpoint_emit(stream, scratch, size);
    checkpoint_text(stream, ",\"nvic\":");
    size = h717_c_checkpoint_encode_nvic(scratch, &nvic);
    checkpoint_emit(stream, scratch, size);
    checkpoint_text(stream, ",\"cycles\":");
    checkpoint_num(stream, m->stats.cycles);
    checkpoint_text(stream, ",\"pending_cycles\":");
    checkpoint_num(stream, m->pending_cycles);
    checkpoint_text(stream, ",\"halted\":");
    checkpoint_bool(stream, m->halted);
    checkpoint_text(stream, ",\"peripherals\":");
    checkpoint_peripherals(stream, m, devices);
    checkpoint_text(stream, ",\"erase_registers\":");
    checkpoint_pair(stream, m->flash.erase_hi, m->flash.erase_lo);
    checkpoint_text(stream, ",\"erase_pending\":");
    if (m->flash.erase_pending) checkpoint_pair(stream, m->flash.erase_offset, m->flash.erase_length);
    else checkpoint_text(stream, "null");
    checkpoint_text(stream, ",\"uart_diagnostic\":");
    checkpoint_bool(stream, m->uart.diagnostic);
    checkpoint_text(stream, ",\"pram\":");
    checkpoint_mem(stream, m->pram, PRAM_SIZE);
    checkpoint_text(stream, ",\"pram_loaded\":");
    checkpoint_bool(stream, m->pram_loaded);
    checkpoint_text(stream, ",\"sram\":");
    checkpoint_mem(stream, m->sram, SRAM_SIZE);
    checkpoint_text(stream, ",\"mailbox\":");
    checkpoint_mem(stream, m->mailbox, PAGE_SIZE);
    checkpoint_text(stream, ",\"boot_rom\":");
    checkpoint_mem(stream, m->boot_image, BOOT_ROM_SIZE);
    checkpoint_text(stream, ",\"boot_hidden\":");
    checkpoint_bool(stream, m->boot_rom_hidden);
    checkpoint_text(stream, ",\"bus_pc\":");
    checkpoint_num(stream, m->bus_pc);
    checkpoint_text(stream, ",\"flash_revision\":");
    checkpoint_num(stream, m->flash_revision);
    checkpoint_text(stream, ",\"flash_error\":");
    checkpoint_num(stream, m->flash_error);
    checkpoint_text(stream, ",\"pages\":[");
    for (unsigned i = 0; stream->good && i < m->overlay_count; ++i) {
        if (i) checkpoint_text(stream, ",");
        size = h717_c_checkpoint_encode_page(scratch, m->overlay[i].page, m->overlay[i].bytes);
        checkpoint_emit(stream, scratch, size);
    }
    checkpoint_text(stream, "],\"instructions\":");
    checkpoint_num(stream, m->stats.instructions);
    checkpoint_text(stream, ",\"stop\":");
    checkpoint_num(stream, m->stats.error >= 0x100 ? 3 : m->stats.error);
    checkpoint_text(stream, ",\"buttons\":");
    checkpoint_num(stream, m->buttons);
    checkpoint_text(stream, ",\"dial\":[");
    for (unsigned i = 0; i < m->dial_count; ++i) {
        if (i) checkpoint_text(stream, ",");
        unsigned edge = m->dial_queue[(m->dial_head + i) & 63];
        checkpoint_text(stream, "[");
        checkpoint_bool(stream, edge & 1);
        checkpoint_text(stream, ",");
        checkpoint_bool(stream, edge & 2);
        checkpoint_text(stream, "]");
    }
    checkpoint_text(stream, "],\"dial_due\":");
    checkpoint_num(stream, m->dial_due);
    checkpoint_text(stream, ",\"wall\":");
    if (m->wall_valid) checkpoint_pair(stream, m->wall_seconds, m->wall_rtc);
    else checkpoint_text(stream, "null");
    checkpoint_text(stream, ",\"shown_enabled\":");
    if (m->display_shown) checkpoint_bool(stream, m->last_display_enabled);
    else checkpoint_text(stream, "null");
    checkpoint_text(stream, "}");
}

bool h717_checkpoint_write(const H717Machine *m, H717CheckpointWrite write, void *context)
{
    if (!m || !write) return false;
    uint8_t *scratch = h717_c_ram_alloc(H717_C_UART_JSON_MAX);
    h717_c_checkpoint_devices *devices = (h717_c_checkpoint_devices *)h717_c_ram_alloc(sizeof(*devices));
    bool valid = false;
    if (scratch && devices) {
        h717_c_machine_checkpoint_capture_devices(m, devices);
        CheckpointStream stream = {.scratch = scratch, .crc = UINT32_MAX, .good = true};
        checkpoint_payload(&stream, m, devices);
        uint8_t header[16];
        h717_c_checkpoint_header(header, (uint32_t)stream.length, ~stream.crc);
        if (stream.good && write(context, header, sizeof header)) {
            size_t length = stream.length;
            stream = (CheckpointStream){.write = write, .context = context, .scratch = scratch, .good = true};
            checkpoint_payload(&stream, m, devices);
            valid = stream.good && stream.length == length;
        }
    }
    if (scratch) h717_c_ram_free(scratch, H717_C_UART_JSON_MAX);
    if (devices) h717_c_ram_free((uint8_t *)devices, sizeof(*devices));
    return valid;
}

bool h717_checkpoint_restore(H717Machine *m, const uint8_t *data, size_t length)
{
    h717_c_checkpoint_view view;
    return m && h717_c_checkpoint_open(data, length, &view) &&
           h717_c_machine_checkpoint_load_core_lcd(m, &view);
}

uint64_t h717_c_machine_frame_hash(const H717Machine *m)
{
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    for (size_t i = 0; i < LCD_PIXELS; ++i) {
        uint16_t pixel = m->pixels[i];
        hash = (hash ^ (pixel & 255)) * UINT64_C(0x100000001b3);
        hash = (hash ^ (pixel >> 8)) * UINT64_C(0x100000001b3);
    }
    return hash;
}

void h717_c_machine_copy_display(const H717Machine *m, uint16_t *out)
{
    if (m->lcd.enabled) memcpy(out, m->pixels, LCD_PIXELS * sizeof(*out));
    else memset(out, 0, LCD_PIXELS * sizeof(*out));
}

unsigned h717_display_progress(const H717Machine *m)
{
    if (!m || !m->lcd.enabled) return 0;
    if (m->lcd.frames) return 100;
    if (!m->last_pixel_cycle || !m->lcd.dirty) return 0;
    if (m->lcd.command != 0x2c || m->lcd.columns[0] != 2 || m->lcd.columns[1] != 129 ||
        m->lcd.rows[0] != 1 || m->lcd.rows[1] != 128) return 1;
    unsigned x = m->lcd.x, y = m->lcd.y;
    if (x < 2 || x > 129 || y < 1 || y > 128) return 1;
    return 1 + ((y - 1) * 128 + x - 2) * 98 / 16384;
}

bool h717_frame_due(const H717Machine *m, uint32_t last_frame, uint64_t elapsed_us)
{
    if (!m) return false;
    if (!m->display_shown || m->last_display_enabled != m->lcd.enabled) return true;
    if (!m->lcd.dirty) return false;
    if ((uint32_t)m->lcd.frames != last_frame) return true;
    /* A full-window RAMWR can take millions of guest instructions. A slow
     * but active transfer must not be mistaken for a stalled panel. */
    bool full = m->lcd.command == 0x2c && m->lcd.columns[0] == 2 &&
                m->lcd.columns[1] == 129 && m->lcd.rows[0] == 1 && m->lcd.rows[1] == 128;
    if (elapsed_us < 40000u) return false;
    return !full || sleeping(m) || m->stats.cycles - m->last_pixel_cycle >= 192000u;
}

bool h717_frame(H717Machine *m, uint16_t *out)
{
    if (!m || !out) return false;
    if (!m->lcd.dirty && m->display_shown &&
        m->last_display_enabled == m->lcd.enabled) return false;
    h717_c_machine_copy_display(m, out);
    m->lcd.dirty = false;
    m->display_shown = true;
    m->last_display_enabled = m->lcd.enabled;
    return true;
}

static void panel_write(H717Machine *m, uint8_t byte)
{
    if (!(h717_c_gpio_read(0, m->ports[0].inputs, m->ports[0].regs) & (1u << 5))) {
        m->lcd.command = byte;
        m->lcd.param_count = 0;
        m->lcd.high_pending = false;
        if (byte == 0x2c) {
            m->lcd.x = m->lcd.columns[0];
            m->lcd.y = m->lcd.rows[0];
        }
        if (byte == 0x28 || byte == 0x10) m->lcd.enabled = false;
        if (byte == 0x29) m->lcd.enabled = true;
        return;
    }
    if (m->lcd.command == 0x2a || m->lcd.command == 0x2b) {
        if (m->lcd.param_count == 4) return;
        m->lcd.params[m->lcd.param_count++] = byte;
        if (m->lcd.param_count == 4) {
            uint16_t *range = m->lcd.command == 0x2a ? m->lcd.columns : m->lcd.rows;
            range[0] = (uint16_t)((m->lcd.params[0] << 8) | m->lcd.params[1]);
            range[1] = (uint16_t)((m->lcd.params[2] << 8) | m->lcd.params[3]);
        }
        return;
    }
    if (m->lcd.command != 0x2c) return;
    if (!m->lcd.high_pending) {
        m->lcd.high = byte;
        m->lcd.high_pending = true;
        return;
    }
    m->lcd.high_pending = false;
    uint16_t x = m->lcd.x, y = m->lcd.y;
    if (x >= 2 && x < 130 && y >= 1 && y < 129) {
        m->pixels[(size_t)(y - 1) * 128 + x - 2] = (uint16_t)((m->lcd.high << 8) | byte);
        m->lcd.dirty = true;
        m->last_pixel_cycle = m->stats.cycles;
    }
    if (x >= m->lcd.columns[1]) {
        m->lcd.x = m->lcd.columns[0];
        if (y >= m->lcd.rows[1]) {
            m->lcd.y = m->lcd.rows[0];
            ++m->lcd.frames;
        } else {
            ++m->lcd.y;
        }
    } else {
        ++m->lcd.x;
    }
}

static bool glacier_pram_matches(H717Machine *m)
{
    if (m->identity != UINT32_C(0x6d7bd5a6)) return false;
    if (!m->glacier_crc_valid || m->glacier_crc_generation != m->pram_generation) {
        m->glacier_crc_matches = crc32(m->pram, PRAM_SIZE) == UINT32_C(0xb8f398da);
        m->glacier_crc_generation = m->pram_generation;
        m->glacier_crc_valid = true;
    }
    return m->glacier_crc_matches;
}

bool h717_glacier_dispatch_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->dispatch_batch = enable && glacier_pram_matches(m);
    return m->dispatch_batch;
}

bool h717_glacier_rom_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->flash_fast_reads = enable && glacier_pram_matches(m);
    return m->flash_fast_reads;
}

bool h717_glacier_exec_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->aligned_sram = enable && glacier_pram_matches(m);
    return m->aligned_sram;
}

bool h717_rom_cache_bench_available(void)
{
    return true;
}

bool h717_rom_cache_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->flash_two_way = enable && glacier_pram_matches(m);
#if H717_GROUP_READ
    m->span_next=m->span_len=0;
#endif
    for (size_t i = 0; i < CACHE_SLOTS; ++i) m->flash_tags[i] = SIZE_MAX;
    memset(m->flash_recent, 0, sizeof m->flash_recent);
    return m->flash_two_way;
}

void h717_c_machine_quiet_metrics(H717Machine *m, bool quiet)
{
    if (m) m->quiet_metrics = quiet;
}

bool h717_pram_window_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    const size_t bytes = 2 * H717_PRAM_WINDOW_SIZE;
    if (!enable) {
        if (m->pram_window) h717_c_ram_free(m->pram_window, bytes);
        m->pram_window = NULL;
        return true;
    }
    if (!m->pram_window) {
#ifdef ESP_PLATFORM
        const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        const uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
        if (heap_caps_get_free_size(caps) < bytes + 32768u ||
            heap_caps_get_largest_free_block(dma) < 24576u) return false;
        m->pram_window = heap_caps_malloc(bytes, caps);
        if (m->pram_window && heap_caps_get_largest_free_block(dma) < 24576u) {
            h717_c_ram_free(m->pram_window, bytes);
            m->pram_window = NULL;
        }
#else
        m->pram_window = h717_c_ram_alloc(bytes);
#endif
        if (!m->pram_window) return false;
    }
    memcpy(m->pram_window, m->pram + H717_PRAM_WINDOW_FIRST, H717_PRAM_WINDOW_SIZE);
    memcpy(m->pram_window + H717_PRAM_WINDOW_SIZE, m->pram + H717_PRAM_WINDOW_SECOND,
           H717_PRAM_WINDOW_SIZE);
    m->pram_window_generation = m->pram_generation;
#ifdef ESP_PLATFORM
    log_memory_region("enable", "PRAM window", m->pram_window, bytes);
#endif
    return true;
}

unsigned h717_pram_window_dispatches(const H717Machine *m)
{
    return m ? m->pram_window_dispatches : 0;
}

bool h717_lab_metrics(const H717Machine *m, uint32_t out[7])
{
    if (!m || !out) return false;
    memcpy(out, m->flash_metrics, sizeof m->flash_metrics);
    memcpy(out + 4, m->interpreter_metrics, sizeof m->interpreter_metrics);
    return true;
}

uint64_t h717_native_thumb_stat(const H717Machine *m, size_t index)
{
    return m && index < sizeof m->native_thumb_metrics / sizeof m->native_thumb_metrics[0]
        ? m->native_thumb_metrics[index] : 0;
}

bool h717_glacier_exec_bench_available(void)
{
#if defined(__XTENSA__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return true;
#else
    return false;
#endif
}

#ifdef H717_JQ_TRIAL
static unsigned jq_mode, jq_fill, jq_chain, jq_init,jq_crc;
void h717_jq_select(unsigned mode) { jq_mode=mode; jq_fill=jq_chain=jq_init=jq_crc=0; }
void h717_jq_counts(unsigned *out) { out[0]=jq_fill;out[1]=jq_chain;out[2]=jq_init;out[3]=jq_crc; }
#define JQ_ENABLED(bit) (jq_mode & (bit))
#define JQ_ADD(counter,n) ((counter)+=(n))
#else
#define JQ_ENABLED(bit) 1
#define JQ_ADD(counter,n) ((void)0)
#endif
#if H717_GROUP_READ
#include "rom_span.inc"
#endif
static const uint8_t *read_flash_page(H717Machine *m, size_t page)
{
    for (unsigned i = 0; i < m->overlay_count && m->overlay[i].page <= page; ++i)
        if (m->overlay[i].page == page) return m->overlay[i].bytes;
    ++m->flash_metrics[0];
    size_t slot = page % CACHE_SLOTS;
    if (m->flash_two_way) {
        size_t set = page % (CACHE_SLOTS / 2), other = set + CACHE_SLOTS / 2;
        slot = set;
        if (m->flash_tags[set] != page &&
            (m->flash_tags[other] == page || m->flash_recent[set])) slot = other;
        m->flash_recent[set] = slot == set;
    }
    if (m->flash_tags[slot] != page) {
        ++m->flash_metrics[1];
        if (!m->flash_page) {
            m->flash_page = h717_c_ram_alloc(CACHE_SLOTS * PAGE_SIZE);
#ifdef ESP_PLATFORM
            log_memory_region("first miss", "ROM cache", m->flash_page, CACHE_SLOTS * PAGE_SIZE);
#endif
        }
        if (!m->flash_scratch) m->flash_scratch = h717_c_ram_alloc(PAGE_SIZE);
        if (!m->flash_page || !m->flash_scratch) {
            m->stats.error = 3;
            return NULL;
        }
        const uint8_t *entry = m->index + 12 * page;
        uint32_t read_ticks = 0, decode_ticks = 0, crc_ticks = 0;
        bool play = atomic_load_explicit(&play_ccount_enabled, memory_order_relaxed);
        size_t size = read_le32(entry + 4);
        uint32_t *crc_out=play ? &crc_ticks : NULL;
#ifdef H717_JQ_TRIAL
        crc_out=&crc_ticks;
#endif
        H717Read reader=m->read;
        void *ctx=m->context;
#if H717_GROUP_READ
        if (JQ_ENABLED(2)) {
            m->span_page=page;
            m->span_used=false;
            reader=span_read;
            ctx=m;
        }
#endif
        bool ok = h717_c_rom_fill_profiled(reader, ctx, m->image_size,
                                      read_le32(entry), size, read_le32(entry + 8),
                                      m->flash_scratch, m->flash_page + slot * PAGE_SIZE,
                                      &m->flash_tags[slot], page,
                                      &read_ticks, &decode_ticks, crc_out);
#if H717_GROUP_READ
        if (!ok && reader==span_read && m->span_used) {
            /* CRC/decode failures get exactly one independent page read. */
            m->span_len=0;
            m->span_disabled=true;
            ok=h717_c_rom_fill_profiled(m->read,m->context,m->image_size,
                read_le32(entry),size,read_le32(entry+8),m->flash_scratch,
                m->flash_page+slot*PAGE_SIZE,&m->flash_tags[slot],page,
                &read_ticks,&decode_ticks,crc_out);
        }
#endif
        JQ_ADD(jq_crc,crc_ticks);
        m->flash_metrics[2] += read_ticks;
        m->flash_metrics[3] += decode_ticks;
        if (bench_active()) {
            bench_add(&bench_flash[0], 1);
            bench_add(&bench_flash[1], read_ticks);
            bench_add(&bench_flash[2], decode_ticks);
        }
        if (play) {
            play_record(5, read_ticks);
            if (size != PAGE_SIZE) play_record(6, decode_ticks);
            if (ok) play_record(7, crc_ticks);
        }
        if (!ok) {
            m->flash_error = 1;
            m->stats.error = 0x101;
            return NULL;
        }
    }
    return m->flash_page + slot * PAGE_SIZE;
}

#if H717_V3
static inline bool v3_normal(const H717Machine *m);
static bool can_run_2bit(const H717Machine *m, uint32_t cycles);
#endif
static bool run_xip(H717Machine *m, h717_c_state *state, uint32_t budget, uint32_t limit)
{
    size_t offset;
    if (!h717_c_xip_offset(state->pc, m->xip_base, ROM_PAGES * PAGE_SIZE, &offset))
        return false;
    const uint8_t *page = read_flash_page(m, offset / PAGE_SIZE);
    /* TE polling is observed by the outer scheduler at individual PCs.
     * A native window on its page could step over the wait before that
     * scheduler has a chance to advance the guest clock. */
    if (m->te_enabled && offset / PAGE_SIZE == m->te_offset / PAGE_SIZE)
        budget = 1;
    /* Copy the first half before fetching another page (possible eviction).
     * Match contiguous XIP decode for wide direct branches only. */
    if (page && (offset & (PAGE_SIZE-1))==PAGE_SIZE-2 &&
        state->pc<=UINT32_C(0x100ffffc) &&
        (page[PAGE_SIZE-1]&0xf8)==0xf0) {
        size_t next;
        if (h717_c_xip_offset(state->pc+2,m->xip_base,ROM_PAGES*PAGE_SIZE,&next)
            && next==offset+2) {
            uint8_t code[4]={page[PAGE_SIZE-2],page[PAGE_SIZE-1]};
            const uint8_t *tail=read_flash_page(m,next/PAGE_SIZE);
            if (!tail) return false;
            code[2]=tail[0]; code[3]=tail[1];
            if ((code[3]&0xd0)==0xd0 || (code[3]&0xd0)==0x90)
                h717_c_run_window(state,code,4,state->pc,m->sram,SRAM_SIZE,
                                  budget?1:0,limit);
            return true;
        }
    }
#if H717_V3
    if (page && budget > 1 && v3_normal(m) && can_run_2bit(m, 1)) {
        h717_c_run_xip_chain(state, page, offset, m->sram, SRAM_SIZE, budget, limit);
        return true;
    }
#endif
    if (page) h717_c_run_xip_page(state, page, offset, m->sram, SRAM_SIZE, budget, limit);
    return true;
}

static bool flash_offset(const H717Machine *m, uint32_t address, size_t *offset)
{
    if (address >= 0x10000000 && address <= 0x100fffff) {
        *offset = (m->xip_base & 0x00ffffff) + (address - 0x10000000);
        return true;
    }
    if (address >= 0x60000000 && address <= 0x6fffffff) {
        *offset = address - 0x60000000;
        return true;
    }
    return false;
}

static bool flash_byte(H717Machine *m, size_t offset, bool write, uint8_t *value)
{
    size_t page = offset / PAGE_SIZE, within = offset % PAGE_SIZE;
    if (page >= ROM_PAGES) {
        if (!write) *value = 0xff;
        return true;
    }
    const uint8_t *bytes = read_flash_page(m, page);
    if (!bytes) return false;
    if (!write) {
        *value = bytes[within];
        return true;
    }
    if (bytes[within] == *value) return true;
    unsigned i = 0;
    while (i < m->overlay_count && m->overlay[i].page < page) ++i;
    if (i == m->overlay_count || m->overlay[i].page != page) {
        if (m->overlay_count == SAVE_PAGES) {
            m->flash_error = 2;
            m->stats.error = 0x102;
            return false;
        }
        uint8_t *copy = h717_c_ram_alloc(PAGE_SIZE);
        if (!copy) { m->stats.error = 3; return false; }
        memcpy(copy, bytes, PAGE_SIZE);
        memmove(m->overlay + i + 1, m->overlay + i,
                (m->overlay_count - i) * sizeof(*m->overlay));
        m->overlay[i] = (SavePage){(uint32_t)page, copy};
        ++m->overlay_count;
    }
    m->overlay[i].bytes[within] = *value;
    ++m->flash_revision;
    return true;
}

static uint32_t flashctl_read(const H717Machine *m, uint32_t off)
{
    switch (off) {
    case 0: return m->flash.ctrl;
    case 8: return m->flash.erase_hi;
    case 0x0c: return m->flash.erase_lo;
    case 0x10: return m->flash.index;
    case 0x14: return m->flash.config;
    case 0x18: return m->flash.response;
    case 0x100: return m->flash.dma_mem;
    case 0x104: return m->flash.dma_len;
    case 0x108: return m->flash.dma_ctrl & ~UINT32_C(1);
    case 0x10c: return m->flash.dma_offset;
    default: return 0;
    }
}

static bool flashctl_write(H717Machine *m, const h717_c_ram_bus *bus,
                           uint32_t off, uint32_t value)
{
    switch (off) {
    case 0: m->flash.ctrl = value; break;
    case 4: {
        m->flash.command = value;
        if (value & (1u << 11)) m->flash.config = m->flash.write_value;
        size_t address = (((m->flash.erase_hi & 0x7f) << 16) | (m->flash.erase_lo & 0xffff)) << 1;
        size_t size = 0;
        if (value & (1u << 10)) size = 4096;
        else if (value & (1u << 9)) size = 65536;
        else if (value & (1u << 8)) size = ROM_PAGES * PAGE_SIZE;
        if (size) {
            m->flash.erase_offset = (uint32_t)(address & ~(size - 1));
            m->flash.erase_length = (uint32_t)size;
            m->flash.erase_pending = true;
        }
        break;
    }
    case 8: m->flash.erase_hi = value; break;
    case 0x0c: m->flash.erase_lo = value; break;
    case 0x10: m->flash.index = m->flash.write_value = value; break;
    case 0x100: m->flash.dma_mem = value; break;
    case 0x104: m->flash.dma_len = value; break;
    case 0x10c: m->flash.dma_offset = value; break;
    case 0x108:
        m->flash.dma_ctrl = value;
        if (!(value & 1)) break;
        m->flash.last = (h717_c_flash_transfer){m->flash.dma_offset & 0xffffff, m->flash.dma_mem,
                                               m->flash.dma_len, (value & 2) != 0};
        m->flash.has_last = true;
        if (m->flash.transfer_count < H717_C_FLASH_TRANSFERS)
            m->flash.transfers[m->flash.transfer_count++] = m->flash.last;
        if (m->flash.dma_len > (1u << 20)) break;
        for (uint32_t i = 0; i < m->flash.dma_len; ++i) {
            size_t offset = (m->flash.dma_offset & 0xffffff) + i;
            uint32_t address = m->flash.dma_mem + i;
            uint8_t byte = 0;
            if (!flash_byte(m, offset, false, &byte)) return false;
            if (value & 2) {
                if (!h717_c_bus_ram_write(bus, address, 1, byte)) return false;
            } else {
                uint32_t source;
                if (!h717_c_bus_ram_read(bus, address, 1, &source)) return false;
                byte &= (uint8_t)source;
                if (!flash_byte(m, offset, true, &byte)) return false;
            }
        }
        break;
    }
    if (m->flash.erase_pending) {
        m->flash.erase_pending = false;
        for (uint32_t i = 0; i < m->flash.erase_length; ++i) {
            uint8_t erased = 0xff;
            if (!flash_byte(m, (size_t)m->flash.erase_offset + i, true, &erased)) return false;
        }
    }
    return true;
}

static bool system_address(uint32_t address)
{
    return address >= UINT32_C(0xe000e000) && address <= UINT32_C(0xe000efff);
}

static bool gpio_address(uint32_t address)
{
    return address >= UINT32_C(0x40018000) && address < UINT32_C(0x4001b000);
}

static bool unmodeled_peripheral(uint32_t page)
{
    return page == 0x40002000 || page == 0x40003000 ||
           page == 0x40008000 || page == 0x40009000 || page == 0x40024000;
}

static bool peripheral_address(uint32_t address)
{
    uint32_t page = address & ~UINT32_C(0xfff);
    return gpio_address(address) || (page == 0x40007000 && (address & 0xfff) < 0x40) || unmodeled_peripheral(page) || page == 0x40004000 || page == 0x40022000 || page == 0x4003a000 || page == 0x40031000 || page == 0x40038000 || page == 0x4000f000 || page == 0x4000e000 || page == 0x4000a000 || page == 0x4000b000 || page == 0x40001000 || page == 0x45000000 || page == UINT32_C(0x4002f000) ||
           (page >= UINT32_C(0x40040000) && page <= UINT32_C(0x40046000));
}

static uint32_t read_mmio(H717Machine *m, uint32_t aligned)
{
    if (system_address(aligned))
        return h717_c_nvic_read(aligned, m->system, m->irq_enabled, m->irq_pending);
    uint32_t page = aligned & ~UINT32_C(0xfff);
    if (page == 0x40007000) return h717_c_buzzer_read(m->timers.buzzer_regs, aligned & 0xfff);
    if (page == 0x4000a000)
        return h717_c_adc_read(aligned & 0xfff, m->chip.adc[0].channel, m->chip.adc[0].converted, m->chip.adc[0].sample);
    if (page == 0x40031000)
        return h717_c_gpio_buttons_read(aligned & 0xfff, m->chip.legacy_buttons, m->chip.legacy_dial);
    if (page == 0x40038000) {
        unsigned off = aligned & 0xfff;
        return off <= 28 ? m->checksum[off / 4] : 0;
    }
    if (page == 0x40022000) return flashctl_read(m, aligned & 0xfff);
    if (page == 0x4003a000) {
        switch (aligned & 0xfff) {
        case 0: return m->battery_ctrl;
        case 4: return m->battery_cmd & ~UINT32_C(1);
        case 8: return m->battery_sample << 6;
        default: return 0;
        }
    }
    if (page == 0x40004000) return h717_c_sysctrl_read(&m->sysctrl, aligned & 0xfff);
    /* These pages are unmodeled in Capybara and read as zero. */
    if (unmodeled_peripheral(page)) return 0;
    if ((aligned & ~UINT32_C(0xfff)) == 0x4000f000)
        return h717_c_dma_read(&m->dma, aligned & 0xfff);
    if ((aligned & ~UINT32_C(0xfff)) == 0x4000e000) return 0;
    if ((aligned & ~UINT32_C(0xfff)) == 0x4000b000)
        return uart_read(&m->uart, aligned & 0xfff);
    if ((aligned & ~UINT32_C(0xfff)) == 0x40001000)
        return h717_c_pmu_read(aligned & 0xfff, m->pmu);
    if ((aligned & ~UINT32_C(0xfff)) == 0x45000000) {
        uint32_t off = aligned & 0xfff;
        if (off >= 0x30 && off <= 0x3f) {
            if (off == 0x30 || off == 0x34) return m->chip.fuse_words[(off - 0x30) / 4];
            if (!m->chip.device_key_valid) return 0;
            if (off == 0x38) return m->chip.device_key & UINT32_C(0xffff0000);
            return off == 0x3c ? m->chip.device_key : 0;
        }
        if (off == 8) return m->pll_locked ? 0x50 : 0;
        if (off == 0x0c) return (snsys_read(m, off) & ~UINT32_C(0x70)) | ((snsys_read(m, off) & 7) << 4);
        return off == 0x304 ? m->rtc_seconds : snsys_read(m, off);
    }
    if (gpio_address(aligned)) {
        unsigned port = (aligned - UINT32_C(0x40018000)) >> 12;
        return h717_c_gpio_read(aligned & 0xfff, m->ports[port].inputs, m->ports[port].regs);
    }
    if (aligned < UINT32_C(0x40040000))
        return h717_c_xip_read(aligned & 0xfff, m->xip_ctrl, m->xip_base);
    return h717_c_timer_read(&m->timers, aligned & 0xfff);
}

static bool access_memory(H717Machine *m, const h717_c_ram_bus *bus, uint32_t address,
                          unsigned width, bool write, uint32_t *value);

static bool checksum_write(H717Machine *m, const h717_c_ram_bus *bus, unsigned off,
                           uint32_t value)
{
    if (off && off <= 24 && !(off & 3)) m->checksum[off / 4] = value;
    if (off != 0) return true;
    uint32_t before = m->checksum[0];
    m->checksum[0] = (value & ~UINT32_C(0x200)) | (before & 0x200);
    if (!(value & 16) || (before & 16)) return true;
    m->checksum[0] |= 0x200;
    uint32_t length = m->checksum[2];
    if (!length || length > (1u << 20)) return true;
    ++m->checksum_calculations;
    uint32_t config = m->checksum[5];
    uint32_t mask = UINT32_MAX >> (31 - ((config >> 4) & 31));
    uint32_t poly = m->checksum[6] & mask;
    bool sum = (value & 1) != 0;
    uint32_t crc = !sum && (config & 1) ? mask : 0;
    for (uint32_t i = 0; i < length; ++i) {
        uint32_t byte = 0;
        if (!access_memory(m, bus, m->checksum[1] + i, 1, false, &byte)) return false;
        if (sum) {
            crc += byte;
        } else {
            crc ^= byte;
            for (unsigned bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ ((0u - (crc & 1)) & poly);
            crc &= mask;
        }
    }
    m->checksum[7] = !sum && (config & 2) ? crc ^ mask : crc;
    return true;
}

static bool write_mmio(H717Machine *m, const h717_c_ram_bus *bus, uint32_t address, uint32_t value)
{
    if (system_address(address)) {
        m->irq_ready = true;
        m->reset_requested |= h717_c_nvic_write(address, value, m->system,
                                                m->irq_enabled, m->irq_pending) != 0;
    } else if ((address >> 12) == 0x40007) {
        h717_c_buzzer_write(m->timers.buzzer_regs, address & 0xfff, value);
    } else if ((address >> 12) == 0x4000a) {
        m->chip.adc[0].converted |=
            h717_c_adc_write(address & 0xfff, value, &m->chip.adc[0].channel) != 0;
    } else if ((address >> 12) == 0x40031) {
        m->chip.legacy_dial = h717_c_gpio_buttons_write(address & 0xfff, value, m->chip.legacy_dial);
    } else if ((address >> 12) == 0x40038) {
        return checksum_write(m, bus, address & 0xfff, value);
    } else if ((address >> 12) == 0x4003a) {
        unsigned off = address & 0xfff;
        if (off == 0) m->battery_ctrl = value;
        if (off == 4) {
            m->battery_cmd = value;
            if (value & 1) {
                m->battery_running = true;
                m->battery_cycles = 0;
                m->battery_irq = true;
            }
        }
    } else if ((address >> 12) == 0x40022) {
        return flashctl_write(m, bus, address & 0xfff, value);
    } else if ((address >> 12) == 0x40004) {
        h717_c_sysctrl_write(&m->sysctrl, &m->boot_rom_hidden, address & 0xfff, value);
    } else if (unmodeled_peripheral(address & ~UINT32_C(0xfff))) {
        /* Capybara records these writes for diagnostics only. */
        return true;
    } else if ((address & ~UINT32_C(0xfff)) == 0x4000f000) {
        h717_c_dma undo = m->dma;
        uint32_t selected = h717_c_dma_write(&m->dma, address & 0xfff, value);
        if (selected && !h717_c_dma_run(&m->dma, selected - 1, bus, NULL, m->pixels,
                                       LCD_PIXELS, &m->lcd.dirty, &m->lcd.frames)) {
            m->dma = undo;
            return false;
        }
    } else if ((address & ~UINT32_C(0xfff)) == 0x4000e000) {
        if (address == 0x4000e01c) panel_write(m, (uint8_t)value);
    } else if ((address & ~UINT32_C(0xfff)) == 0x4000b000) {
        uart_write(&m->uart, address & 0xfff, value);
    } else if ((address & ~UINT32_C(0xfff)) == 0x40001000) {
        uint32_t off = address & 0xfff;
        if (off > 0x14 || (off & 3)) return false;
        m->pmu_sleep |= h717_c_pmu_write(off, value, m->pmu) != 0;
    } else if ((address & ~UINT32_C(0xfff)) == 0x45000000) {
        uint32_t off = address & 0xfff;
        if (off >= 0x30 && off <= 0x3f) return true;
        if (off == 4 && value == 0xa55a0000) m->pll_locked = true;
        if (off == 0x200) {
            m->rtc_configured = true;
            if (!(value & 0x80)) {
                m->rtc_seconds = 0;
                m->rtc_remainder = 0;
            }
        }
        if (off == 0x304) {
            m->rtc_seconds = value;
            m->rtc_remainder = 0;
        }
        if (!snsys_set(m, off, value)) return false;
    } else if (gpio_address(address)) {
        unsigned port = (address - UINT32_C(0x40018000)) >> 12;
        h717_c_gpio_write(address & 0xfff, value, m->ports[port].regs);
    } else if (address < UINT32_C(0x40040000)) {
        h717_c_xip_write(address & 0xfff, value, &m->xip_ctrl, &m->xip_base);
    } else {
        h717_c_timer_write(&m->timers, address & 0xfff, value);
    }
    return true;
}

static bool access_memory_impl(H717Machine *m, const h717_c_ram_bus *bus, uint32_t address,
                          unsigned width, bool write, uint32_t *value)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint32_t sram_offset = address - UINT32_C(0x18000000);
    if (m->aligned_sram && (width == 2 || width == 4) && !(address & (width - 1)) &&
        sram_offset <= SRAM_SIZE - width) {
        uint8_t *bytes = m->sram + sram_offset;
        if (write) memcpy(bytes, value, width);
        else {
            *value = 0;
            memcpy(value, bytes, width);
        }
        return true;
    }
#endif
    if (write ? h717_c_bus_ram_write(bus, address, width, *value)
              : h717_c_bus_ram_read(bus, address, width, value))
        return true;

    if (boot_rom_address(address)) {
        if (!write) {
            uint32_t result = 0;
            for (unsigned i = 0; i < width; ++i) {
                size_t offset = address - boot_rom_base + i;
                if (m->boot_rom_hidden && offset >= 0x8000 && offset < 0xc000)
                    offset &= 0x3fff;
                if (offset < (m->boot_image ? BOOT_ROM_SIZE : BOOT_CHUNK))
                    result |= (uint32_t)(m->boot_image ? m->boot_image : boot_stub)[offset] << (8 * i);
            }
            *value = result;
        }
        return true;
    }

    uint32_t target, bit;
    if (h717_c_bitband_target(address, &target, &bit)) {
        if (width == 1 && (address & 3)) {
            if (!write) *value = 0;
            return true;
        }
        if (width == 2 && write) {
            uint32_t low = *value & 255, high = (*value >> 8) & 255;
            return access_memory(m, bus, address, 1, true, &low) &&
                   access_memory(m, bus, address + 1, 1, true, &high);
        }
        uint32_t byte = 0;
        if (!access_memory(m, bus, target, 1, false, &byte)) return false;
        if (!write) {
            *value = (byte >> bit) & 1;
            return true;
        }
        byte = (byte & ~(UINT32_C(1) << bit)) | ((*value & 1) << bit);
        return access_memory(m, bus, target, 1, true, &byte);
    }
    size_t offset;
    if (flash_offset(m, address, &offset)) {
        uint32_t result = 0;
        for (unsigned i = 0; i < width; ++i) {
            size_t byte_offset;
            if (!flash_offset(m, address + i, &byte_offset)) return false;
        }
        size_t page = offset / PAGE_SIZE, within = offset % PAGE_SIZE;
        if (!write && m->flash_fast_reads && !m->flash_two_way && page < ROM_PAGES &&
            width <= PAGE_SIZE - within) {
            size_t slot = page % CACHE_SLOTS;
            bool overlay = false;
            for (unsigned i = 0; i < m->overlay_count && m->overlay[i].page <= page; ++i)
                if (m->overlay[i].page == page) overlay = true;
            if (!overlay && m->flash_tags[slot] == page) {
                ++m->flash_metrics[0];
                const uint8_t *bytes = m->flash_page + slot * PAGE_SIZE + within;
                for (unsigned i = 0; i < width; ++i) result |= (uint32_t)bytes[i] << (8 * i);
                *value = result;
                return true;
            }
        }
        for (unsigned i = 0; i < width; ++i) {
            uint8_t byte = (uint8_t)(*value >> (8 * i));
            if (!flash_byte(m, offset + i, write, &byte)) return false;
            result |= (uint32_t)byte << (8 * i);
        }
        if (!write) *value = result;
        return true;
    }

    bool nvic = system_address(address);
    if (!nvic && !peripheral_address(address)) {
        /* Capybara returns zero for unmapped addresses. Keep modeled but
         * unported regions distinguishable from genuinely unmapped memory. */
        if (address >= PRAM_SIZE && address < 0x08000000) {
            if (!write) *value = 0;
            return true;
        }
        return false;
    }
    uint32_t aligned = address & ~UINT32_C(3);
    if (width == 4) {
        if (write) return write_mmio(m, bus, address, *value);
        else *value = read_mmio(m, aligned);
        return true;
    }
    if (write && (address & ~UINT32_C(3)) == 0x4000b000) {
        if (address == 0x4000b000) uart_write(&m->uart, 0, *value);
        return true;
    }
    if (width == 2 && (write || nvic)) {
        if (!(nvic ? system_address(address + 1) : peripheral_address(address + 1))) return false;
        uint32_t low = *value & 255, high = (*value >> 8) & 255;
        if (!access_memory(m, bus, address, 1, write, &low) ||
            !access_memory(m, bus, address + 1, 1, write, &high)) return false;
        if (!write) *value = low | (high << 8);
        return true;
    }
    unsigned shift = (address & 3) * 8;
    uint32_t word = read_mmio(m, aligned);
    if (write)
        return write_mmio(m, bus, aligned, (word & ~(UINT32_C(255) << shift)) | ((*value & 255) << shift));
    else
        *value = (word >> shift) & (width == 1 ? UINT32_C(255) : UINT32_C(65535));
    return true;
}

static uint32_t step_reg_read(const h717_c_state *state, unsigned reg, uint32_t pc)
{
    if (reg < 13) return state->r[reg];
    if (reg == 13) return state->sp;
    if (reg == 14) return state->lr;
    return pc;
}

static void step_reg_write(h717_c_state *state, unsigned reg, uint32_t value)
{
    if (reg < 13) state->r[reg] = value;
    else if (reg == 13) state->sp = value;
    else if (reg == 14) state->lr = value;
    else state->pc = value & ~UINT32_C(1);
}

#if defined(H717_CFG_METRICS) && H717_CFG_BOOT && H717_CFG_COLOR
#define SPEED_TRACE 1
#ifdef H717_NEXT_TRIAL
#ifdef H717_BLOCK_TRIAL
static unsigned block_mode;
static uint64_t block_data[10];
#define BLOCK_ON(bit) (block_mode & (bit))
void h717_block_select(unsigned mode) {
    block_mode=mode;
    memset(block_data,0,sizeof block_data);
}
void h717_block_read(uint64_t *v) { memcpy(v,block_data,sizeof block_data); }
#endif
static unsigned next_mode;
static uint64_t next_stats[8];
void h717_next_select(unsigned mode) {
    static const unsigned mask[]={0,1,2,4,7};
    next_mode=mode<5 ? mask[mode] : 0;
    memset(next_stats,0,sizeof next_stats);
}
void h717_next_read(uint64_t *out) { memcpy(out,next_stats,sizeof next_stats); }
#endif
static unsigned speed_mode;
#if H717_CFG_ADDRESS
static uint64_t speed_stats[13];
#else
static uint64_t speed_stats[10];
#endif
static bool speed_nested;
void h717_speed_select(unsigned mode) {
    speed_mode=mode==4 ? 7 : mode;
    memset(speed_stats,0,sizeof speed_stats);
}
void h717_speed_read(uint64_t *out) { memcpy(out,speed_stats,sizeof speed_stats); }
#endif
static bool access_memory(H717Machine *m, const h717_c_ram_bus *bus, uint32_t address,
                          unsigned width, bool write, uint32_t *value)
{
#ifdef SPEED_TRACE
    /* Count outer peripheral accesses, including bit-band aliases, once. */
    if (!speed_nested && (address >> 28 == 4 || address >> 28 == 14)) {
        speed_nested=true;
        uint32_t start=h717_c_host_cycle_count();
        bool ok=access_memory_impl(m,bus,address,width,write,value);
        speed_stats[1]+=(uint32_t)(h717_c_host_cycle_count()-start);
        ++speed_stats[0];
        speed_nested=false;
        return ok;
    }
#endif
    if (!m->cost_sample || m->cost_nested)
        return access_memory_impl(m, bus, address, width, write, value);
    m->cost_nested = true;
    uint32_t start = h717_c_host_cycle_count();
    bool ok = access_memory_impl(m, bus, address, width, write, value);
    bench_add(&cost_totals[3], h717_c_host_cycle_count() - start);
    m->cost_nested = false;
    return ok;
}

static bool fetch_halfword(H717Machine *m, const h717_c_ram_bus *bus, uint32_t address,
                           uint32_t *value)
{
    uint32_t start = m->cost_sample ? h717_c_host_cycle_count() : 0;
    m->cost_nested = m->cost_sample;
    bool ok = access_memory_impl(m, bus, address, 2, false, value);
    if (m->cost_sample) bench_add(&cost_totals[2], h717_c_host_cycle_count() - start);
    m->cost_nested = false;
    return ok;
}

static bool step_wide_memory(H717Machine *m, const h717_c_ram_bus *bus, h717_c_state *state,
                             uint32_t first)
{
    uint32_t second = 0, pc = state->pc + 4;
    if (!fetch_halfword(m, bus, state->pc + 2, &second)) return false;
    unsigned size = (first >> 5) & 3, rn = first & 15, rd = second >> 12;
    bool load = (first & 16) != 0, sign = (first & 0x100) != 0;
    if (size == 3 || (!load && (sign || rn == 15)) || (sign && size == 2)) return false;
    if (load && rd == 15 && size < 2) {
        state->pc = pc;
        state->cycles = 1;
        state->steps = 1;
        return true;
    }
    uint32_t base = rn == 15 ? pc & ~UINT32_C(3) : step_reg_read(state, rn, pc);
    uint32_t address, updated = base;
    bool writeback = false;
    if (rn == 15 || (first & 128)) {
        uint32_t offset = second & 0xfff;
        address = first & 128 ? base + offset : base - offset;
    } else if (second & 0x800) {
        uint32_t offset = second & 255;
        updated = second & 0x200 ? base + offset : base - offset;
        writeback = (second & 0x100) != 0;
        address = second & 0x400 ? updated : base;
    } else {
        address = base + (step_reg_read(state, second & 15, pc) << ((second >> 4) & 3));
    }
    uint32_t value = step_reg_read(state, rd, pc);
    if (!access_memory(m, bus, address, 1u << size, !load, &value)) return false;
    state->pc = pc;
    if (load) {
        if (sign) {
            uint32_t bit = size == 0 ? 0x80 : 0x8000;
            value = (value ^ bit) - bit;
        }
        step_reg_write(state, rd, value);
    }
    if (writeback) step_reg_write(state, rn, updated);
    state->cycles = 2;
    state->steps = 1;
    return true;
}

static bool step_multiple(H717Machine *m, const h717_c_ram_bus *bus,
                          h717_c_state *state, uint32_t first)
{
    uint32_t pc = state->pc + 4, second = 0;
    if (!fetch_halfword(m, bus, state->pc + 2, &second)) return false;
    unsigned rn = first & 15;
    uint32_t base = step_reg_read(state, rn, pc);
    if ((first & 0xfff0) == 0xe8d0 && (second & 0xffe0) == 0xf000) {
        unsigned width = second & 0x10 ? 2 : 1;
        uint32_t address = base + width * step_reg_read(state, second & 15, pc);
        uint32_t value = 0;
        if (!access_memory(m, bus, address, width, false, &value)) return false;
        state->pc = pc + 2 * value;
        state->cycles = 2;
        state->steps = 1;
        return true;
    }
    if ((first & 0xfe40) == 0xe840 && (first & 0x120)) {
        unsigned rt = second >> 12, rt2 = (second >> 8) & 15;
        uint32_t offset = (second & 255) * 4;
        if (rn == 15) base &= ~UINT32_C(3);
        uint32_t updated = first & 0x80 ? base + offset : base - offset;
        uint32_t address = first & 0x100 ? updated : base;
        bool load = (first & 16) != 0;
        uint32_t a = step_reg_read(state, rt, pc);
        uint32_t b = step_reg_read(state, rt2, pc);
        if (!access_memory(m, bus, address, 4, !load, &a) ||
            !access_memory(m, bus, address + 4, 4, !load, &b)) return false;
        state->pc = pc;
        if (load) {
            step_reg_write(state, rt, a);
            step_reg_write(state, rt2, b);
        }
        if ((first & 0x20) && rn != 15) step_reg_write(state, rn, updated);
        state->cycles = 3;
        state->steps = 1;
        return true;
    }
    unsigned mode = (first >> 7) & 3;
    if ((first & 0xfe40) != 0xe800 || (mode != 1 && mode != 2)) return false;
    unsigned count = 0;
    for (unsigned i = 0; i < 16; ++i) count += (second >> i) & 1;
    uint32_t start = mode == 2 ? base - 4 * count : base;
    bool load = (first & 16) != 0;
    uint32_t words[16] = {0};
    for (unsigned i = 0; i < count; ++i) {
        uint32_t address = start + 4 * i;
        size_t offset;
        if (h717_c_bus_ram_read(bus, address, 4, &words[i])) continue;
        if (!load || !flash_offset(m, address, &offset) ||
            !access_memory(m, bus, address, 4, false, &words[i])) return false;
    }
    state->pc = pc;
    unsigned slot = 0;
    for (unsigned i = 0; i < 16; ++i) {
        if (!(second & (1u << i))) continue;
        if (load) step_reg_write(state, i, words[slot]);
        else h717_c_bus_ram_write(bus, start + 4 * slot, 4, step_reg_read(state, i, pc));
        ++slot;
    }
    if (first & 32) step_reg_write(state, rn, mode == 2 ? start : base + 4 * count);
    state->cycles = 3;
    state->steps = 1;
    return true;
}

static bool step_data_processing(h717_c_state *state, uint32_t first, uint32_t second)
{
    bool shifted = (first & 0xfe00) == 0xea00;
    if (!shifted && ((first & 0xfa00) != 0xf000 || (second & 0x8000))) return false;
    unsigned rn = first & 15, rd = (second >> 8) & 15, op = (first >> 5) & 15;
    uint32_t pc = state->pc + 4;
    uint32_t a = rn == 15 ? 0 : step_reg_read(state, rn, pc);
    uint32_t imm = ((first & 0x400) << 1) | ((second & 0x7000) >> 4) | (second & 255);
    uint32_t b = imm & 255, carry_in = (state->xpsr >> 29) & 1, carry = carry_in;
    uint32_t overflow = (state->xpsr >> 28) & 1, result;
    if (shifted) {
        unsigned amount = ((second >> 10) & 28) | ((second >> 6) & 3);
        unsigned kind = (second >> 4) & 3;
        b = step_reg_read(state, second & 15, pc);
        if (kind == 0) {
            if (amount) { carry = (b >> (32 - amount)) & 1; b <<= amount; }
        } else if (kind == 3) {
            if (amount) {
                b = (b >> amount) | (b << (32 - amount));
                carry = b >> 31;
            } else {
                carry = b & 1;
                b = (b >> 1) | (carry_in << 31);
            }
        } else {
            unsigned shift = amount ? amount : 32;
            carry = (b >> (shift - 1)) & 1;
            uint32_t fill = kind == 2 && (b >> 31) ? UINT32_MAX : 0;
            b = shift == 32 ? fill : (b >> shift) | (fill << (32 - shift));
        }
    } else if (imm >= 1024) {
        unsigned rot = imm >> 7;
        b = 128 | (imm & 127);
        b = (b >> rot) | (b << (32 - rot));
        carry = b >> 31;
    } else {
        switch (imm >> 8) {
        case 1: b |= b << 16; break;
        case 2: b = (b << 24) | (b << 8); break;
        case 3: b *= UINT32_C(0x01010101); break;
        }
    }
    switch (op) {
    case 0: result = a & b; break;
    case 1: result = a & ~b; break;
    case 2: result = a | b; break;
    case 3: result = a | ~b; break;
    case 4: result = a ^ b; break;
    case 8: case 10: case 11: case 13: case 14: {
        unsigned extra = op == 13 || op == 14 ? 1 : op == 8 ? 0 : carry_in;
        if (op == 11 || op == 13) b = ~b;
        if (op == 14) a = ~a;
        uint64_t full = (uint64_t)a + b + extra;
        result = (uint32_t)full;
        carry = (uint32_t)(full >> 32);
        overflow = (~(a ^ b) & (a ^ result)) >> 31;
        break;
    }
    default: return false;
    }
    state->pc = pc;
    if (rd != 15 || (op != 0 && op != 4 && op != 8 && op != 13))
        step_reg_write(state, rd, result);
    if (first & 16)
        state->xpsr = (state->xpsr & UINT32_C(0x0fffffff)) |
                      (result & UINT32_C(0x80000000)) | ((uint32_t)(result == 0) << 30) |
                      (carry << 29) | (overflow << 28);
    state->cycles = 1;
    state->steps = 1;
    return true;
}

static bool step_bitfield(h717_c_state *state, uint32_t first, uint32_t second)
{
    unsigned op = first & 0xfbf0;
    if (op != 0xf340 && op != 0xf360 && op != 0xf3c0) return false;
    unsigned lsb = ((second >> 12) & 7) * 4 + ((second >> 6) & 3);
    unsigned end = second & 31, rn = first & 15, rd = (second >> 8) & 15;
    uint32_t pc = state->pc + 4;
    uint32_t source = step_reg_read(state, rn, pc), result;
    if (op == 0xf360) {
        if (end < lsb) return false;
        uint32_t mask = (UINT32_MAX >> (31 - (end - lsb))) << lsb;
        uint32_t inserted = rn == 15 ? 0 : source << lsb;
        result = (step_reg_read(state, rd, pc) & ~mask) | (inserted & mask);
    } else {
        uint32_t mask = UINT32_MAX >> (31 - end);
        result = (source >> lsb) & mask;
        if (op == 0xf340 && (result & (UINT32_C(1) << end))) result |= ~mask;
    }
    state->pc = pc;
    step_reg_write(state, rd, result);
    state->cycles = 1;
    state->steps = 1;
    return true;
}

static bool step_multiply(h717_c_state *state, uint32_t first, uint32_t second)
{
    unsigned op = (first >> 4) & 15, subop = (second >> 4) & 15;
    unsigned lo = second >> 12, hi = (second >> 8) & 15;
    uint32_t pc = state->pc + 4;
    uint32_t n = step_reg_read(state, first & 15, pc);
    uint32_t m = step_reg_read(state, second & 15, pc);
    uint32_t low = step_reg_read(state, lo, pc), high = step_reg_read(state, hi, pc);
    uint64_t product;
    unsigned cycles = 2;
    bool wide = false;

    switch (op) {
    case 0:
        if (lo != 15 && subop > 1) return false;
        product = n * m;
        if (lo != 15) product = subop == 0 ? low + (uint32_t)product : low - (uint32_t)product;
        cycles = 1;
        break;
    case 9:
        if (subop != 15) return false;
        product = m ? (uint32_t)((int64_t)(int32_t)n / (int32_t)m) : 0;
        break;
    case 11:
        if (subop != 15) return false;
        product = m ? n / m : 0;
        break;
    case 8: case 10: case 12: case 14:
        if (subop != 0) return false;
        product = op == 8 || op == 12 ? (uint64_t)((int64_t)(int32_t)n * (int32_t)m)
                                      : (uint64_t)n * m;
        if (op >= 12) product += ((uint64_t)high << 32) | low;
        wide = true;
        break;
    default: return false;
    }
    state->pc = pc;
    if (wide) step_reg_write(state, lo, (uint32_t)product);
    step_reg_write(state, hi, wide ? (uint32_t)(product >> 32) : (uint32_t)product);
    state->cycles = cycles;
    state->steps = 1;
    return true;
}

static bool step_memory(H717Machine *m, const h717_c_ram_bus *bus, h717_c_state *state)
{
    uint32_t word = 0;
    size_t offset;
    if (state->pc > PRAM_SIZE - 2 && !boot_rom_address(state->pc) &&
        !flash_offset(m, state->pc, &offset)) {
        if (!h717_c_bus_ram_read(bus, state->pc, 2, &word)) return false;
    } else if (!fetch_halfword(m, bus, state->pc, &word)) return false;
    if ((word & 0xff00) == 0xfb00) {
        uint32_t second = 0;
        return fetch_halfword(m, bus, state->pc + 2, &second) &&
               step_multiply(state, word, second);
    }
    if ((word & 0xfe00) == 0xf800) return step_wide_memory(m, bus, state, word);
    if ((word & 0xfe00) == 0xe800) return step_multiple(m, bus, state, word);
    if ((word & 0xf800) == 0xf000 || (word & 0xff80) == 0xfa00) {
        uint32_t second = 0;
        if (!fetch_halfword(m, bus, state->pc + 2, &second)) return false;
        if (!(second & 0x8000) && step_bitfield(state, word, second)) return true;
        h717_c_registers next = *m->regs;
        next.pc += 4;
        uint32_t cycles = h717_c_thumb32_control(&next, (uint16_t)word, (uint16_t)second);
        if (cycles) {
            *m->regs = next;
            state->pc = next.pc;
            state->xpsr = next.xpsr;
            state->sp = next.mode == 0 && (next.control & 2) ? next.psp : next.msp;
            state->lr = next.lr;
            state->cycles = cycles;
            state->steps = 1;
            return true;
        }
        if (step_data_processing(state, word, second)) return true;
    }
    if ((word & 0xfe00) == 0xea00) {
        uint32_t second = 0;
        if (!fetch_halfword(m, bus, state->pc + 2, &second)) return false;
        return step_data_processing(state, word, second);
    }
    if (word >= 0xb000 && word < 0xe800) {
        h717_c_registers next = *m->regs;
        next.pc += 2;
        uint32_t cycles = h717_c_thumb16_control(&next, (uint16_t)word);
        if (cycles) {
            m->regs->primask = next.primask;
            m->regs->itstate = next.itstate;
            state->pc = next.pc;
            state->cycles = cycles;
            state->steps = 1;
            return true;
        }
    }
    if (word < 0x4800 || word >= 0xa000) return false;
    h717_c_registers next = *m->regs;
    next.pc += 2;
    uint32_t address, reg;
    unsigned op = h717_c_thumb16_memory(&next, (uint16_t)word, &address, &reg);
    static const uint8_t widths[] = {4, 2, 1, 1, 4, 2, 1, 2};
    uint32_t value = next.r[reg];
    if (!access_memory(m, bus, address, widths[op], op < 3, &value)) return false;
    if (op >= 3) {
        if (op == 3) value = (value ^ 0x80u) - 0x80u;
        if (op == 7) value = (value ^ 0x8000u) - 0x8000u;
        m->regs->r[reg] = value;
    }
    state->pc = next.pc;
    state->cycles = 2;
    state->steps = 1;
    return true;
}

static atomic_bool pc_sampling;
static _Atomic uint32_t sampled_pc = UINT32_MAX;

bool h717_profiling_available(void)
{
    return true;
}

void h717_pc_sampling(bool enable)
{
    atomic_store_explicit(&sampled_pc, UINT32_MAX, memory_order_relaxed);
    atomic_store_explicit(&pc_sampling, enable, memory_order_relaxed);
}

uint32_t h717_sample_pc(void)
{
    return atomic_load_explicit(&sampled_pc, memory_order_relaxed);
}

uint64_t h717_gameplay_irq_stat(const H717Machine *m, bool hash)
{
    if (!m) return 0;
    return hash ? m->exception_order_hash : m->exception_count;
}

#if defined(H717_SCHED_IRAM) && defined(__XTENSA__)
__attribute__((noinline, section(".iram1.h717_finish_cycles")))
#endif
static void finish_machine_cycles(H717Machine *m, uint32_t cycles)
{
    uint32_t cost_tick = m->cost_sample ? h717_c_host_cycle_count() : 0;
    uint32_t elapsed = h717_c_finish_dma_cycles(&m->stats.cycles, &m->pending_cycles,
                                                cycles, 256, &m->dma,
                                                m->irq_pending, &m->irq_ready);
    if (elapsed) {
        PlayScope play_peripheral = play_scope();
        h717_c_nvic_tick(&m->system[0], &m->system[2], m->system[1], elapsed,
                        &m->systick_pending, &m->irq_ready);
        BenchSample peripheral = bench_sample_begin(2, 0);
        tick_gpio(m, elapsed);
        if (m->chip.tic_period != 0) {
            m->chip.tic_cycles += elapsed;
            if (m->chip.tic_cycles >= m->chip.tic_period) {
                m->chip.tic_cycles -= m->chip.tic_period;
                h717_c_nvic_request(m->irq_pending, &m->irq_ready, m->chip.tic_irq);
            }
        }
        if (m->battery_running) {
            m->battery_cycles += elapsed;
            if (m->battery_cycles >= 20000) {
                m->battery_cycles -= 20000;
                m->battery_irq = true;
            }
        }
        if (m->battery_irq) {
            m->battery_irq = false;
            h717_c_nvic_request(m->irq_pending, &m->irq_ready, 9);
        }
        if (h717_c_timer_tick(&m->timers, elapsed))
            h717_c_nvic_request(m->irq_pending, &m->irq_ready, 16);
        uart_tick(m, elapsed);
        tick_rtc(m, elapsed);
        bench_sample_end(&peripheral);
        play_end(play_peripheral, 4);
    }
    if (m->cost_sample) bench_add(&cost_totals[4], h717_c_host_cycle_count() - cost_tick);
}

static uint32_t te_halfword(const uint8_t *code, unsigned index)
{
    return code[index * 2] | ((uint32_t)code[index * 2 + 1] << 8);
}

/* Thumb BL displacement, including the architectural PC bias. */
static bool te_branch(const uint8_t *code, unsigned index, uint32_t *target)
{
    uint32_t first = te_halfword(code, index), second = te_halfword(code, index + 1);
    if ((first & 0xf800) != 0xf000 || (second & 0xd000) != 0xd000) return false;
    uint32_t sign = (first >> 10) & 1;
    uint32_t j1 = 1 ^ ((second >> 13) & 1) ^ sign;
    uint32_t j2 = 1 ^ ((second >> 11) & 1) ^ sign;
    uint32_t offset = (j1 << 23) | (j2 << 22) | ((first & 0x3ff) << 12) | ((second & 0x7ff) << 1);
    *target = index * 2 + 4 + offset - (sign << 24);
    return true;
}

static bool te_wait_pattern(const uint8_t *code)
{
    static const uint16_t match[] = {
        0xb580, 0xbf00, 0x201a, 0, 0, 0xb110, 0xbf00, 0xe7f9,
        0xbf00, 0x201a, 0, 0, 0x2800, 0xbf18, 0xbd80, 0xe7f7
    };
    for (unsigned i = 0; i < sizeof match / sizeof match[0]; ++i)
        if (match[i] && te_halfword(code, i) != match[i]) return false;
    uint32_t first, second;
    return te_branch(code, 3, &first) && te_branch(code, 10, &second) && first == second;
}

static bool te_flash_bytes(H717Machine *m, size_t offset, uint8_t *out, size_t length)
{
    if (offset >= ROM_PAGES * PAGE_SIZE || length > ROM_PAGES * PAGE_SIZE - offset) return false;
    for (size_t i = 0; i < length; ++i)
        if (!flash_byte(m, offset + i, false, out + i)) return false;
    return true;
}

static bool te_live_wait(H717Machine *m, size_t offset)
{
    uint8_t code[32], stub[10];
    static const uint8_t branch_a[] = {0x15, 0xf0, 0x48, 0xfa};
    static const uint8_t branch_b[] = {0x15, 0xf0, 0x41, 0xfa};
    static const uint8_t gpio_stub[] = {0x42, 0xf2, 0xc5, 0x5c, 0xc0, 0xf2, 0, 0x0c, 0x60, 0x47};
    return te_flash_bytes(m, offset, code, sizeof code) && te_wait_pattern(code) &&
           memcmp(code + 6, branch_a, sizeof branch_a) == 0 &&
           memcmp(code + 20, branch_b, sizeof branch_b) == 0 &&
           te_flash_bytes(m, offset + 0x1549a, stub, sizeof stub) &&
           memcmp(stub, gpio_stub, sizeof stub) == 0;
}

static bool te_scan_wait(H717Machine *m, size_t *found)
{
    uint8_t join[60];
    *found = SIZE_MAX;
    for (size_t page = 0; page < ROM_PAGES; ++page) {
        const uint8_t *data = read_flash_page(m, page);
        if (!data) return false;
        size_t start = page * PAGE_SIZE;
        if (page) {
            memcpy(join + 30, data, 30);
            for (size_t i = 0; i < 30; i += 2) {
                if (!te_wait_pattern(join + i)) continue;
                if (*found != SIZE_MAX) return false;
                *found = start - 30 + i;
            }
        }
        for (size_t i = 0; i <= PAGE_SIZE - 32; i += 2) {
            if (data[i] != 0x80 || !te_wait_pattern(data + i)) continue;
            if (*found != SIZE_MAX) return false;
            *found = start + i;
        }
        memcpy(join, data + PAGE_SIZE - 30, 30);
    }
    return *found != SIZE_MAX;
}

static bool te_overlay_unique(H717Machine *m, size_t expected)
{
    uint8_t code[32];
    for (unsigned p = 0; p < m->overlay_count; ++p) {
        size_t start = (size_t)m->overlay[p].page * PAGE_SIZE;
        size_t begin = start ? start - 30 : 0;
        size_t end = start + PAGE_SIZE;
        if (end > ROM_PAGES * PAGE_SIZE - 30) end = ROM_PAGES * PAGE_SIZE - 30;
        for (size_t offset = begin; offset < end; offset += 2) {
            if (offset == expected) continue;
            if (!te_flash_bytes(m, offset, code, 2)) return false;
            if (te_halfword(code, 0) != 0xb580) continue;
            if (!te_flash_bytes(m, offset, code, sizeof code) || te_wait_pattern(code))
                return false;
        }
    }
    return true;
}

uint32_t h717_glacier_te_setup(H717Machine *m, bool enable, bool use_cache)
{
    if (!m) return 0;
    m->te_enabled = false;
    m->te_filter_enabled = false;
    if (!enable || !glacier_pram_matches(m)) return 0;
    size_t offset = 0x8c808;
    bool cached = use_cache && m->index_crc == UINT32_C(0x17dec99b) &&
                  te_live_wait(m, offset) && te_overlay_unique(m, offset);
    if (!cached && !te_scan_wait(m, &offset)) return 0;
    if (m->stats.error || m->flash_error) return 0;
    m->te_enabled = true;
    m->te_offset = offset;
    m->te_generation = m->pram_generation;
    return cached ? 2 : 1;
}

bool h717_te_setup_cache_requested(void)
{
#ifdef H717_TE_CACHE_PLAY
    return H717_TE_CACHE_PLAY != 0;
#else
    return false;
#endif
}

bool h717_te_setup_bench_available(void)
{
#ifdef __XTENSA__
    /* Both setup paths execute on-device and publish cache work via lab_metrics. */
    return true;
#else
    return false;
#endif
}

bool h717_glacier_te_ab(H717Machine *m, bool enable)
{
    return h717_glacier_te_setup(m, enable, false) != 0;
}

uint64_t h717_glacier_te_steps(const H717Machine *m)
{
    return m ? m->te_cycles : 0;
}

void h717_c_machine_set_te_deadline(H717Machine *m, uint64_t cycles)
{
    if (m) m->te_deadline = cycles;
}

static bool te_wait_address(const H717Machine *m, uint32_t *pc)
{
    size_t base = m->xip_base & 0xffffff;
    if (!m->te_enabled || m->te_offset < base || m->te_offset - base >= 0x100000 - 32)
        return false;
    *pc = UINT32_C(0x10000000) + (uint32_t)(m->te_offset - base);
    return true;
}

bool h717_glacier_te_filter(H717Machine *m, bool enable)
{
    if (!m) return false;
    uint32_t pc;
    m->te_filter_enabled = enable && te_wait_address(m, &pc);
    m->te_filter_base = m->xip_base;
    return m->te_filter_enabled;
}

void h717_c_machine_set_exception_trace(H717Machine *m,
                                         h717_c_exception_trace_fn trace, void *context)
{
    if (!m) return;
    m->exception_trace = trace;
    m->exception_trace_context = context;
}

#if !H717_V3_PLAYER
static void advance_te_wait(H717Machine *m)
{
    uint32_t address;
    if (!te_wait_address(m, &address)) return;
    uint32_t pc = m->regs->pc;
    bool level = pc == address + 4;
    bool found_loop = level || pc == address + 16 || pc == address + 18;
    if (m->te_filter_enabled && m->xip_base == m->te_filter_base && !found_loop) return;
    if (m->te_generation != m->pram_generation) {
        if (!glacier_pram_matches(m)) {
            m->te_enabled = false;
            return;
        }
        m->te_generation = m->pram_generation;
    }
    if (!found_loop || m->dial_count || m->uart.host_tx.count > UART_LINE) return;
    h717_c_checkpoint_gpio *port = &m->ports[1];
    const uint32_t mask = UINT32_C(1) << 10;
    if (!port->periodic || port->periodic_pin != 10 || (port->regs[1] & mask) ||
        ((port->inputs & mask) != 0) != level || !te_live_wait(m, m->te_offset)) return;

    /* Timeline-driven callers must observe the same TE yield on host and board. */
    uint32_t maximum = 4096;
#ifdef ESP_PLATFORM
    if (m->te_deadline == UINT64_MAX) maximum = 800000;
#endif
    uint64_t available = m->te_deadline > m->stats.cycles ? m->te_deadline - m->stats.cycles : 0;
    uint32_t limit = available < maximum ? (uint32_t)available : maximum;
    BenchSample te_sample = bench_sample_begin(1, 0);
    uint32_t advanced = 0;
    while (advanced < limit && !m->halted && !m->reset_requested && !m->regs->itstate &&
           !m->wake_requested && !m->dma.irq &&
           !(m->irq_ready && m->regs->mode == 0 && !m->regs->primask) &&
           ((port->inputs & mask) != 0) == level) {
        uint32_t remaining = limit - advanced;
        uint32_t step = 256 - m->pending_cycles;
        if (step > remaining) step = remaining;
        if (!m->chip.tic_period && !(m->timers.control & 1) && !m->battery_running &&
            !m->uart.tx.count && !m->uart.rx.count && !m->uart.host_tx.count && !m->uart.host_rx.count &&
            (m->system[0] & 1) && m->system[1]) {
            uint64_t period = port->half_period > UINT64_MAX / 2 ? UINT64_MAX : port->half_period * 2;
            if (!period) period = 1;
            uint64_t phase = port->cycles % period;
            uint64_t edge = phase < port->half_period ? port->half_period - phase : period - phase;
            uint64_t systick = m->system[2] ? m->system[2] : (uint64_t)m->system[1] + 1;
            uint64_t next = edge < systick ? edge : systick;
            step = next < remaining ? (uint32_t)next : remaining;
            if (!step) step = 1;
        }
        finish_machine_cycles(m, step);
        advanced += step;
    }
    if (advanced) te_sample.kind = 3;
    bench_sample_end(&te_sample);
    m->te_cycles += advanced;
}

#endif

uint64_t h717_countdown_calls(const H717Machine *m)
{
    return m ? m->countdown_calls : 0;
}

uint64_t h717_countdown_skipped(const H717Machine *m)
{
    return m ? m->countdown_skipped : 0;
}

void h717_bench_disable_countdown(H717Machine *m)
{
    if (m) m->countdown_disabled = true;
}

#ifdef H717_SLICE_TRACE
static bool chain_countdown;
static unsigned chain_hits;
void h717_trial_chain(bool enable) { chain_countdown=enable; chain_hits=0; }
unsigned h717_trial_hits(void) { return chain_hits; }
#endif

static uint32_t step_countdown(H717Machine *m, uint32_t budget)
{
    static const uint8_t loop[] = {0x40, 0x1e, 0, 0xbf, 0xfc, 0xd5};
    h717_c_registers *regs = m->regs;
    uint32_t pc = regs->pc;
    if (m->countdown_disabled || m->flash_error || m->dial_count || m->uart.host_tx.count >= UART_LINE - 32 ||
        pc >= PRAM_SIZE || m->pram[pc] != loop[0]) return 0;
    ++m->countdown_calls;
    if (budget < 3 || !pc || pc > PRAM_SIZE - sizeof loop ||
        memcmp(m->pram + pc, loop, sizeof loop) != 0 ||
        m->halted || m->reset_requested || regs->itstate || m->wake_requested || m->dma.irq ||
        (m->irq_ready && regs->mode == 0 && !regs->primask))
        return 0;
    uint32_t counter = regs->r[0];
    if (!counter || counter > INT32_MAX) return 0;
#ifdef H717_SLICE_TRACE
    /* SUBS r0,#1 / NOP / BPL -8. Taken branch ends exactly on a tick.
     * No instruction after that tick until all entry conditions hold again. */
    if (chain_countdown && !(m->pending_cycles & 3) && m->pending_cycles<256) {
        unsigned n=(256-m->pending_cycles)/4;
        if (counter>=n && budget>=3*n) {
            uint32_t generation=m->pram_generation, done=0;
            do {
                counter-=n;
                regs->r[0]=counter;
                regs->xpsr=(regs->xpsr&0x0fffffffU)|0x20000000U|(counter?0:0x40000000U);
                m->bus_pc=pc+4;
                m->stats.instructions+=3*n;
                m->countdown_skipped+=3*n;
                done+=3*n;
                ++chain_hits;
                finish_machine_cycles(m,4*n);
                n=64;
            } while (budget-done>=192 && counter>=64 && !m->pending_cycles &&
                !m->irq_ready && !m->dma.irq && !m->dial_count && !m->wake_requested &&
                !m->reset_requested && !m->halted && !m->stats.error && !m->flash_error &&
                m->uart.host_tx.count<UART_LINE-32 && m->pram_generation==generation &&
                regs->pc==pc && !regs->itstate);
            return done;
        }
    }
#endif
#if H717_V2_EXEC || defined(H717_V2_TRIAL)
    /* Exact SUBS/NOP/taken BPL triplets. End at the next scheduler tick,
     * never across it. Exclude timed replay and leave partial trips to CX. */
    if (V2_IDLE_ACTIVE && m->te_deadline==UINT64_MAX && m->dispatch_batch &&
        !(m->pending_cycles&3) && m->pending_cycles<256 && !m->irq_ready &&
        !m->stats.error && !regs->mode && !m->cost_sample) {
        unsigned n=(256-m->pending_cycles)/4;
        if (counter>=n && budget>=3*n) {
            regs->r[0]=counter-n;
            regs->xpsr=(regs->xpsr&0x0fffffffu)|0x20000000u|(counter==n?0x40000000u:0);
            m->bus_pc=pc+4;
            m->stats.instructions+=3*n;
            m->countdown_skipped+=3*n;
            finish_machine_cycles(m,4*n);
            return 3*n;
        }
    }
#endif
    uint32_t rounds = (255 - m->pending_cycles) / 4;
    if (rounds > counter) rounds = counter;
    if (rounds > budget / 3) rounds = budget / 3;
    if (!rounds) return 0;
    uint32_t remaining = counter - rounds;
    regs->r[0] = remaining;
    regs->xpsr = (regs->xpsr & UINT32_C(0x0fffffff)) | UINT32_C(0x20000000) |
                 (remaining ? 0 : UINT32_C(0x40000000));
    m->stats.cycles += rounds * 4;
    m->pending_cycles += rounds * 4;
    m->bus_pc = pc + 4;
    m->countdown_skipped += rounds * 3;
    m->stats.instructions += rounds * 3;
    return rounds * 3;
}

bool h717_glacier_4bit_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->pair_enabled = enable && glacier_pram_matches(m);
    return m->pair_enabled;
}

uint64_t h717_glacier_4bit_pairs(const H717Machine *m)
{
    return m ? m->pair_hits : 0;
}

void h717_renderer_stats(const H717Machine *m, uint64_t out[5])
{
    if (!m || !out) return;
    out[0] = m->pair_tries;
    out[1] = m->renderer_hits;
    out[2] = m->renderer_instructions;
    out[3] = m->exception_count;
    out[4] = m->exception_order_hash;
}

static uint8_t *pair_sram(H717Machine *m, uint32_t address, size_t size)
{
    uint32_t offset = address - UINT32_C(0x18000000);
    return offset <= SRAM_SIZE - size ? m->sram + offset : NULL;
}

static bool pair_signature_matches(H717Machine *m)
{
    if (!m->pair_checked || m->pair_generation != m->pram_generation) {
        static const uint16_t ranges[][2] = {
            {0x6c28, 0x6c54}, {0x6cd0, 0x6cda}, {0x6e06, 0x6e6a},
            {0x6e7a, 0x6ede}, {0x6c04, 0x6c28},
        };
        uint32_t digest = UINT32_C(2166136261);
        for (unsigned range = 0; range < sizeof ranges / sizeof ranges[0]; ++range)
            for (size_t index = ranges[range][0]; index < ranges[range][1]; ++index)
                digest = (digest ^ m->pram[index]) * UINT32_C(16777619);
        m->pair_signature_valid = digest == UINT32_C(0x91eeff8c) && glacier_pram_matches(m);
        m->pair_generation = m->pram_generation;
        m->pair_checked = true;
    }
    return m->pair_signature_valid;
}

static uint32_t pair_channel(uint32_t pixel, uint32_t color, uint32_t alpha, uint32_t mask)
{
    uint32_t base = pixel & mask;
    uint32_t product = ((color & mask) - base) * alpha;
    return (base + (product >> 6)) & mask;
}

static uint32_t pair_blend(uint32_t pixel, uint32_t color, uint32_t red_alpha, uint32_t gb_alpha)
{
    return pair_channel(pixel, color, red_alpha, 0xf800) |
           pair_channel(pixel, color, gb_alpha, 0x7e0) |
           pair_channel(pixel, color, gb_alpha, 31);
}

static void renderer_flags(h717_c_registers *regs, uint32_t value, bool carry)
{
    regs->xpsr = (regs->xpsr & UINT32_C(0x0fffffff)) | (value & UINT32_C(0x80000000)) |
                 (value ? 0 : UINT32_C(0x40000000)) | (carry ? UINT32_C(0x20000000) : 0);
}

static uint32_t finish_renderer(H717Machine *m, uint32_t steps, uint32_t cycles, uint32_t last_pc)
{
    m->bus_pc = last_pc;
    ++m->renderer_hits;
    m->renderer_instructions += steps;
    m->stats.instructions += steps;
    finish_machine_cycles(m, cycles);
    return steps;
}

static uint32_t glacier_renderer_slice(H717Machine *m, uint32_t budget)
{
    h717_c_registers *regs = m->regs;
    uint32_t *r = regs->r;
    uint32_t pc = regs->pc;
    if (pc == 0x6c06) {
        uint32_t remaining = r[11] - 1, selector = r[10];
        if (remaining <= 1 || remaining > INT32_MAX || selector > 3 ||
            budget < 10 || m->pending_cycles + 10 >= 256) return 0;
        r[11] = remaining;
        r[5] += 4;
        r[8] += 8;
        r[9] = r[1] + 1;
        r[1] = r[9] + 1;
        renderer_flags(regs, selector - 3, selector == 3);
        regs->pc = 0x6c28;
        return finish_renderer(m, 10, 10, 0x6c26);
    }
    if (pc == 0x6e12) {
        if (budget < 20 || m->pending_cycles + 20 >= 256) return 0;
        uint32_t pixel = r[2], paint = r[3], alpha = r[4];
        uint32_t blue = ((paint & 31) - (pixel & 31)) * alpha;
        r[0] = pair_channel(pixel, paint, alpha, 0xf800) |
               pair_channel(pixel, paint, alpha, 0x7e0);
        r[2] = (pixel + (blue >> 6)) & 31;
        r[3] = blue;
        r[6] = pixel & 0x7e0;
        r[7] = pixel & 31;
        r[12] = r[0] | r[2];
        renderer_flags(regs, blue, (paint & 31) >= (pixel & 31));
        regs->pc = 0x6e54;
        return finish_renderer(m, 20, 20, 0x6e50);
    }
    uint32_t sp = regs->control & 2 ? regs->psp : regs->msp;
    if (budget < 31 || m->pending_cycles + 35 >= 256 || regs->lr > 15 ||
        (sp & 3)) return 0;
    const uint8_t *stack = pair_sram(m, sp, 36);
    const uint8_t *palette = pair_sram(m, UINT32_C(0x1800edb4) + 2 * regs->lr, 2);
    if (!stack || !palette) return 0;
    uint32_t alpha = read_le32(stack + 32);
    uint32_t paint = palette[0] | ((uint32_t)palette[1] << 8);
    uint32_t pixel = r[2] >> 16;
    uint32_t high = pair_blend(pixel, paint, r[4], alpha);
    r[0] = high;
    r[2] = (high << 16) | r[12];
    r[3] = r[4] = alpha;
    r[6] = pixel & 31;
    r[7] = high & 0xffe0;
    renderer_flags(regs, high << 16, false);
    regs->pc = 0x6c04;
    return finish_renderer(m, 31, 35, 0x6eda);
}

bool h717_glacier_hook_filter_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->hook_filter = enable && glacier_pram_matches(m);
    return m->hook_filter;
}

bool h717_hook_bench_available(void)
{
#if defined(__XTENSA__) && defined(H717_HOOK_BENCH)
    return true;
#else
    return false;
#endif
}

bool h717_hook_play_requested(void)
{
#if defined(H717_HOOK_PLAY) || defined(H717_HOOK_AUTOSTART)
    return true;
#else
    return false;
#endif
}

bool h717_hook_autostart_requested(void)
{
#ifdef H717_HOOK_AUTOSTART
    return true;
#else
    return false;
#endif
}

uint64_t h717_c_machine_hook_steps(const H717Machine *m)
{
    return m ? m->hook_steps : 0;
}

bool h717_glacier_palette_ab(H717Machine *m, bool variant)
{
    if (!m) return false;
    m->palette_variant = variant;
    m->palette_pairs = 0;
    m->palette_active = false;
    m->palette_enabled = glacier_pram_matches(m);
    return m->palette_enabled;
}

uint64_t h717_glacier_palette_pairs(const H717Machine *m)
{
    return m ? m->palette_pairs : 0;
}

static uint32_t render_palette_pair(H717Machine *m, uint32_t budget, uint32_t sp,
                                    bool active, bool keyed);

static uint32_t step_palette_pair(H717Machine *m, uint32_t budget)
{
    if (!m->palette_enabled) return 0;
    h717_c_registers *regs = m->regs;
    if (regs->mode != 0) return 0;
    uint32_t sp = (regs->control & 2) ? regs->psp : regs->msp;
    if (m->palette_active && (m->palette_generation != m->pram_generation ||
        (regs->pc == 0x8f10 && sp == m->palette_entry_sp))) m->palette_active = false;
    if (!m->palette_active && regs->pc == 0x612c && (regs->lr & ~UINT32_C(1)) == 0x8f10 &&
        glacier_pram_matches(m)) {
        m->palette_active = true;
        m->palette_generation = m->pram_generation;
        m->palette_entry_sp = sp;
    }
    return render_palette_pair(m, budget, sp, m->palette_active, m->palette_variant);
}

static uint32_t render_palette_pair(H717Machine *m, uint32_t budget, uint32_t sp,
                                    bool active, bool keyed)
{
    h717_c_registers *regs = m->regs;
    if (!active || regs->pc != 0x64dc || m->halted || m->reset_requested ||
        regs->itstate || m->dial_count || m->wake_requested || m->dma.irq || m->flash_error ||
        m->uart.host_tx.count > UART_LINE || (m->irq_ready && !regs->primask) ||
        (sp & 3) || sp > UINT32_MAX - 40) return 0;

    uint32_t first = regs->r[12], second = regs->lr, dst = regs->r[5];
    if (first > 3 || second > 3) return 0;
    const uint8_t *key_bytes = pair_sram(m, sp + 40, 4);
    uint8_t *destination = pair_sram(m, dst, 4);
    const uint8_t *palette = pair_sram(m, UINT32_C(0x1800edb4), 8);
    if (!key_bytes || !destination || !palette) return 0;
    uint32_t key = read_le32(key_bytes);
    bool first_keyed = first == key, second_keyed = second == key;
    uint32_t steps = 16 - (uint32_t)first_keyed - (uint32_t)second_keyed;
    uint32_t cycles = 25 - 2 * (uint32_t)first_keyed - (uint32_t)second_keyed;
    if (budget < steps || m->pending_cycles + cycles >= 256 ||
        (!keyed && (first_keyed || second_keyed || (dst & 3)))) return 0;

    uint32_t old = read_le32(destination);
    uint32_t low = first_keyed ? old & 0xffff :
                   palette[first * 2] | (uint32_t)palette[first * 2 + 1] << 8;
    uint32_t high = second_keyed ? old >> 16 :
                    palette[second * 2] | (uint32_t)palette[second * 2 + 1] << 8;
    uint32_t packed = low | (high << 16);
    for (unsigned i = 0; i < 4; ++i) destination[i] = (uint8_t)(packed >> (8 * i));
    regs->r[0] = second_keyed ? key : UINT32_C(0x1800edb4);
    regs->r[2] = packed;
    regs->r[3] = high << 16;
    renderer_flags(regs, packed, false);
    regs->xpsr |= (((second ^ key) & (second ^ (second - key))) >> 31) << 28;
    regs->pc = 0x648e;
    m->bus_pc = 0x648c;
    ++m->palette_pairs;
    m->stats.instructions += steps;
    finish_machine_cycles(m, cycles);
    return steps;
}

static uint32_t try_glacier_renderer(H717Machine *m, uint32_t budget)
{
    if (!m || m->stats.error) return 0;
    uint32_t palette_steps = step_palette_pair(m, budget);
    if (palette_steps || !m->pair_enabled) return palette_steps;
    h717_c_registers *regs = m->regs;
    uint32_t pc = regs->pc;
    if (pc != 0x6c28 && pc != 0x6c06 && pc != 0x6e12 && pc != 0x6e7a) return 0;
    ++m->pair_tries;
    if (regs->mode != 0 || m->halted || m->reset_requested || regs->itstate || m->dial_count ||
        m->wake_requested || m->dma.irq || m->flash_error || m->uart.host_tx.count > UART_LINE ||
        (m->irq_ready && !regs->primask) || !pair_signature_matches(m))
        return 0;
    if (pc != 0x6c28) return glacier_renderer_slice(m, budget);

    enum { STEPS = 86, CYCLES = 103 };
    uint32_t *r = regs->r;
    uint32_t sp = regs->control & 2 ? regs->psp : regs->msp;
    if (budget < STEPS || r[10] != 1 || r[11] < 3 || r[11] > INT32_MAX ||
        (sp & 3) || m->pending_cycles + CYCLES >= 256)
        return 0;
    const uint8_t *stack = pair_sram(m, sp, 0x2c);
    if (!stack) return 0;
    uint32_t source = read_le32(stack + 0x24);
    uint32_t alpha_hi = read_le32(stack + 0x20);
    uint32_t transparent = read_le32(stack + 0x28);
    if (transparent > 15 || alpha_hi > 64 || r[4] > 64 || (r[5] & 3)) return 0;
    uint32_t offset_a = (uint32_t)((int32_t)r[9] >> 1);
    uint32_t offset_b = (uint32_t)((int32_t)r[1] >> 1);
    const uint8_t *packed_a = pair_sram(m, source + offset_a, 1);
    const uint8_t *packed_b = pair_sram(m, source + offset_b, 1);
    const uint8_t *palette = pair_sram(m, UINT32_C(0x1800edb4), 32);
    uint8_t *destination = pair_sram(m, r[5], 4);
    if (!packed_a || !packed_b || !palette || !destination) return 0;
    unsigned color_a = (*packed_a >> (r[8] & 4)) & 15;
    unsigned color_b = (*packed_b >> ((r[8] + 4) & 4)) & 15;
    if (color_a == transparent || color_b == transparent) return 0;

    uint32_t old = read_le32(destination);
    uint32_t paint_a = palette[color_a * 2] | ((uint32_t)palette[color_a * 2 + 1] << 8);
    uint32_t paint_b = palette[color_b * 2] | ((uint32_t)palette[color_b * 2 + 1] << 8);
    uint32_t low = pair_blend(old & 0xffff, paint_a, r[4], r[4]);
    uint32_t high = pair_blend(old >> 16, paint_b, r[4], alpha_hi);
    uint32_t packed = (high << 16) | low;
    for (unsigned i = 0; i < 4; ++i) destination[i] = (uint8_t)(packed >> (8 * i));

    uint32_t old_r1 = r[1];
    r[0] = high;
    r[1] = old_r1 + 2;
    r[2] = packed;
    r[3] = alpha_hi;
    r[4] = alpha_hi;
    r[5] += 4;
    r[6] = (old >> 16) & 31;
    r[7] = high & 0xffe0;
    r[8] += 8;
    r[9] = old_r1 + 1;
    --r[11];
    r[12] = low;
    regs->lr = color_b;
    regs->xpsr = (regs->xpsr & UINT32_C(0x0fffffff)) | UINT32_C(0x80000000);
    ++m->pair_hits;
    return finish_renderer(m, STEPS, CYCLES, 0x6c26);
}

static bool renderer_gate_skips(const H717Machine *m);

/* These optional legacy hooks are off in the AMOLED player. Keep them
 * callable but favour size over inlining in the trial firmware. */
#if H717_NR && defined(__XTENSA__) && defined(__GNUC__) && !defined(__clang__)
#define NR_LEGACY __attribute__((optimize("Os")))
#else
#define NR_LEGACY
#endif
NR_LEGACY uint32_t h717_c_machine_try_glacier_pair(H717Machine *m, uint32_t budget)
{
    if (m && renderer_gate_skips(m)) return 0;
    PlayScope scope = play_scope();
    bool palette_site = m && m->palette_enabled && m->palette_active && m->regs->pc == 0x64dc;
    uint32_t steps = try_glacier_renderer(m, budget);
    if (scope.active) {
        uint32_t elapsed = h717_c_host_cycle_count() - scope.start;
        play_record(2, elapsed);
        if (palette_site) {
            play_record(steps ? 9 : 10, elapsed);
            if (steps) play_record(14, elapsed);
        }
    }
    return steps;
}

bool h717_glacier_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->glacier_2bit_enabled &= enable;
    return m->glacier_2bit_enabled;
}

uint64_t h717_glacier_hle_steps(const H717Machine *m)
{
    return m ? m->glacier_2bit_steps : 0;
}

static const struct { uint16_t pc, first, second; } glacier_2bit_opcodes[] = {
        {0x648c, 0x602a, 0x0000},
        {0x648e, 0xf1ab, 0x0b01},
        {0x6492, 0x3504, 0x0000},
        {0x6494, 0xf108, 0x0804},
        {0x6498, 0xf1bb, 0x0f01},
        {0x649c, 0xf101, 0x0101},
        {0x64a0, 0xf340, 0x8160},
        {0x64a4, 0x4689, 0x0000},
        {0x64a6, 0xf1ba, 0x0f03},
        {0x64aa, 0xf101, 0x0101},
        {0x64ae, 0xd8ee, 0x0000},
        {0x64b0, 0x9809, 0x0000},
        {0x64b2, 0xea4f, 0x02a9},
        {0x64b6, 0x5c82, 0x0000},
        {0x64b8, 0xf008, 0x0306},
        {0x64bc, 0x40da, 0x0000},
        {0x64be, 0xf002, 0x0c03},
        {0x64c2, 0x108a, 0x0000},
        {0x64c4, 0x5c82, 0x0000},
        {0x64c6, 0xf108, 0x0302},
        {0x64ca, 0xf003, 0x0306},
        {0x64ce, 0x40da, 0x0000},
        {0x64d0, 0xf002, 0x0e03},
        {0x64d4, 0xe8df, 0xf00a},
        {0x64dc, 0x980a, 0x0000},
        {0x64de, 0x4584, 0x0000},
        {0x64e0, 0xf040, 0x80ca},
        {0x64e4, 0x882a, 0x0000},
        {0x64e6, 0xe0cd, 0x0000},
        {0x6678, 0xf64e, 0x50b4},
        {0x667c, 0xf6c1, 0x0000},
        {0x6680, 0xf830, 0x201c},
        {0x6684, 0x980a, 0x0000},
        {0x6686, 0x4586, 0x0000},
        {0x6688, 0xd132, 0x0000},
        {0x668a, 0x886b, 0x0000},
        {0x668c, 0xe036, 0x0000},
        {0x66f0, 0xf64e, 0x50b4},
        {0x66f4, 0xf6c1, 0x0000},
        {0x66f8, 0xf830, 0x301e},
        {0x66fc, 0x041b, 0x0000},
        {0x66fe, 0x431a, 0x0000},
        {0x6700, 0xe6c4, 0x0000},
};

#ifdef H717_RENDERER_BITMAP_AB
static bool renderer_bitmap_selected;
void h717_c_renderer_bitmap_select(bool enabled) { renderer_bitmap_selected = enabled; }
#endif

static bool glacier_2bit_opcode_matches(const H717Machine *m, uint32_t pc, bool verified)
{
#ifdef H717_RENDERER_BITMAP
#ifdef H717_RENDERER_BITMAP_AB
    if (verified && renderer_bitmap_selected) {
#else
    if (verified) {
#endif
        uint32_t offset = pc - UINT32_C(0x648c);
        if ((offset & 1) || offset / 64 >= sizeof m->renderer_pc_bitmap / sizeof m->renderer_pc_bitmap[0])
            return false;
        return (m->renderer_pc_bitmap[offset / 64] >> ((offset / 2) & 31)) & 1u;
    }
#endif
    size_t lo = 0, hi = sizeof glacier_2bit_opcodes / sizeof glacier_2bit_opcodes[0];
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (glacier_2bit_opcodes[mid].pc < pc) lo = mid + 1;
        else hi = mid;
    }
    if (lo == sizeof glacier_2bit_opcodes / sizeof glacier_2bit_opcodes[0] || glacier_2bit_opcodes[lo].pc != pc) return false;
    if (verified) return true;
    const uint8_t *bytes = m->pram + pc;
    uint32_t first = bytes[0] | (uint32_t)bytes[1] << 8;
    return first == glacier_2bit_opcodes[lo].first &&
           (first < 0xe800 || (bytes[2] | (uint32_t)bytes[3] << 8) == glacier_2bit_opcodes[lo].second);
}

bool h717_glacier_renderer_verified_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->renderer_verified_steps = 0;
    m->renderer_verified = enable && glacier_pram_matches(m);
    if (m->renderer_verified) {
#ifdef H717_RENDERER_BITMAP
        memset(m->renderer_pc_bitmap, 0, sizeof m->renderer_pc_bitmap);
#endif
        for (size_t i = 0; i < sizeof glacier_2bit_opcodes / sizeof glacier_2bit_opcodes[0]; ++i) {
            if (!glacier_2bit_opcode_matches(m, glacier_2bit_opcodes[i].pc, false)) {
                m->renderer_verified = false;
                break;
            }
#ifdef H717_RENDERER_BITMAP
            uint32_t offset = glacier_2bit_opcodes[i].pc - UINT32_C(0x648c);
            if ((offset & 1) || offset / 64 >= sizeof m->renderer_pc_bitmap / sizeof m->renderer_pc_bitmap[0]) {
                m->renderer_verified = false;
                break;
            }
            m->renderer_pc_bitmap[offset / 64] |= UINT32_C(1) << ((offset / 2) & 31);
#endif
        }
    }
    m->renderer_verified_generation = m->pram_generation;
    return m->renderer_verified;
}

uint64_t h717_glacier_renderer_verified_steps(const H717Machine *m)
{
    return m ? m->renderer_verified_steps : 0;
}

bool h717_glacier_renderer_bench_available(void)
{
#if defined(__XTENSA__) && defined(H717_RENDERER_BENCH)
    return true;
#else
    return false;
#endif
}

bool h717_glacier_driver_gate_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->driver_gate = enable && glacier_pram_matches(m);
    m->driver_generation = m->pram_generation;
    return m->driver_gate;
}

bool h717_glacier_driver_bench_available(void)
{
#if defined(__XTENSA__) && defined(H717_DRIVER_BENCH) && defined(H717_HOOK_BENCH)
    return true;
#else
    return false;
#endif
}

bool h717_glacier_phase_reference_available(void)
{
#if defined(__XTENSA__) && defined(H717_PHASE_REFERENCE)
    return true;
#else
    return false;
#endif
}

bool h717_lean_bench_available(void)
{
#if defined(__XTENSA__) && defined(H717_LEAN_BENCH) && !defined(H717_BENCH_INSTRUMENTATION)
    return true;
#else
    return false;
#endif
}

bool h717_native_thumb_bench_available(void)
{
    return true;
}

static bool renderer_gate_skips(const H717Machine *m)
{
    uint32_t pc = m->regs->pc;
    return m->driver_gate && m->hook_filter && m->driver_generation == m->pram_generation &&
           (pc < 0x612c || pc > 0x7018) && pc != 0x1007b858 &&
           (!m->palette_active || pc != 0x8f10);
}

static bool can_run_2bit(const H717Machine *m, uint32_t cycles)
{
    const h717_c_registers *r = m->regs;
    return r->mode == 0 && !m->halted && !m->reset_requested && !r->itstate &&
           !m->wake_requested && !m->dial_count && !m->dma.irq && !m->flash_error &&
           m->uart.host_tx.count <= UART_LINE &&
           (!m->irq_ready || r->primask) && cycles < 256 - m->pending_cycles;
}

bool h717_glacier_blitter_ab(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->native_blitter = enable && glacier_pram_matches(m);
    m->native_blitter_generation = m->pram_generation;
    m->native_blitter_call = m->native_blitter_612c = false;
    m->native_blitter_steps[0] = m->native_blitter_steps[1] = 0;
    m->native_blitter_xip_steps = 0;
    return m->native_blitter;
}

uint64_t h717_glacier_blitter_board_steps(const H717Machine *m, size_t index)
{
    return m && index < 2 ? m->native_blitter_steps[index] : 0;
}

bool h717_glacier_blitter_bench_available(void)
{
#if defined(__XTENSA__) && defined(H717_BLITTER_BENCH)
    return true;
#else
    return false;
#endif
}

static void blitter_store32(uint8_t *dst, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) dst[i] = (uint8_t)(value >> (8 * i));
}

static void blitter_cmp(h717_c_registers *regs, uint32_t left, uint32_t right)
{
    uint32_t difference = left - right;
    renderer_flags(regs, difference, left >= right);
    regs->xpsr |= ((left ^ right) & (left ^ difference)) >> 31 << 28;
}

static uint32_t finish_blitter(H717Machine *m, unsigned index, uint32_t steps,
                               uint32_t cycles, uint32_t last_pc)
{
    m->native_blitter_steps[index] += steps;
    m->stats.instructions += steps;
    m->bus_pc = last_pc;
    finish_machine_cycles(m, cycles);
    return steps;
}

static uint32_t blitter_frame(H717Machine *m, uint32_t *sp, unsigned index)
{
    h717_c_registers *regs = m->regs;
    uint32_t pc = regs->pc;
    bool push = pc == 0x612c || pc == 0x68a4;
    uint8_t *stack = pair_sram(m, push ? *sp - 36 : *sp, 36);
    const uint8_t *opcode = m->pram + pc;
    static const uint8_t enter[] = {0x2d, 0xe9, 0xf0, 0x4f};
    static const uint8_t leave[] = {0xbd, 0xe8, 0xf0, 0x8f};
    if ((*sp & 3) || !stack || memcmp(opcode, push ? enter : leave, sizeof enter) ||
        !can_run_2bit(m, 3)) return 0;
    if (push) {
        for (unsigned i = 0; i < 8; ++i) blitter_store32(stack + 4 * i, regs->r[4 + i]);
        blitter_store32(stack + 32, regs->lr);
        *sp -= 36;
        regs->pc += 4;
    } else {
        for (unsigned i = 0; i < 8; ++i) regs->r[4 + i] = read_le32(stack + 4 * i);
        regs->pc = read_le32(stack + 32) & ~UINT32_C(1);
        *sp += 36;
    }
    return finish_blitter(m, index, 1, 3, pc);
}

static uint32_t blitter_key_test(H717Machine *m, uint32_t sp, uint32_t budget)
{
    h717_c_registers *regs = m->regs;
    uint32_t pc = regs->pc;
    bool low = pc == 0x6cd0;
    static const uint8_t low_code[] = {0x0a,0x98,0x2a,0x68,0x84,0x45,0x40,0xf0,0x96,0x80};
    static const uint8_t high_code[] = {0x0a,0x98,0x2a,0x68,0x86,0x45,0x0e,0xd1};
    if (budget < 4 || !can_run_2bit(m, low ? 8 : 7) || sp > UINT32_MAX - 40 ||
        ((sp | regs->r[5]) & 3) ||
        memcmp(m->pram + pc, low ? low_code : high_code, low ? sizeof low_code : sizeof high_code))
        return 0;
    const uint8_t *key = pair_sram(m, sp + 40, 4);
    const uint8_t *pixel = pair_sram(m, regs->r[5], 4);
    if (!key || !pixel) return 0;
    regs->r[0] = read_le32(key);
    regs->r[2] = read_le32(pixel);
    uint32_t selector = low ? regs->r[12] : regs->lr;
    blitter_cmp(regs, selector, regs->r[0]);
    bool taken = selector != regs->r[0];
    regs->pc = low ? (taken ? 0x6e06 : 0x6cda) : (taken ? 0x6e7a : 0x6e5c);
    return finish_blitter(m, 1, 4, 6 + (taken ? (low ? 2 : 1) : 0), low ? 0x6cd6 : 0x6e5a);
}

static uint32_t blitter_dispatch(H717Machine *m, unsigned kernel)
{
    h717_c_registers *regs = m->regs;
    uint32_t pc = regs->pc;
    if (regs->r[10] >= 4 || !can_run_2bit(m, 2)) return 0;
    static const uint8_t code[] = {0xdf, 0xe8, 0x0a, 0xf0};
    if (memcmp(m->pram + pc, code, sizeof code)) return 0;
    uint32_t base = pc + sizeof code;
    regs->pc = base + 2u * m->pram[base + regs->r[10]];
    return finish_blitter(m, kernel, 1, 2, pc);
}

static uint32_t blitter_unpack(H717Machine *m, uint32_t sp, uint32_t budget, bool two_bit)
{
    if (budget < 12 || !can_run_2bit(m, 15) || (sp & 3) || sp > UINT32_MAX - 36) return 0;
    static const uint8_t unpack[][36] = {
        {0x09,0x98,0x4f,0xea,0x69,0x02,0x82,0x5c,0x08,0xf0,0x04,0x03,
         0xda,0x40,0x02,0xf0,0x0f,0x0c,0x4a,0x10,0x82,0x5c,0x08,0xf1,
         0x04,0x03,0x03,0xf0,0x04,0x03,0xda,0x40,0x02,0xf0,0x0f,0x0e},
        {0x09,0x98,0x4f,0xea,0xa9,0x02,0x82,0x5c,0x08,0xf0,0x06,0x03,
         0xda,0x40,0x02,0xf0,0x03,0x0c,0x8a,0x10,0x82,0x5c,0x08,0xf1,
         0x02,0x03,0x03,0xf0,0x06,0x03,0xda,0x40,0x02,0xf0,0x03,0x0e},
    };
    h717_c_registers *regs = m->regs;
    if (memcmp(m->pram + regs->pc, unpack[two_bit], sizeof unpack[0])) return 0;
    const uint8_t *stack = pair_sram(m, sp + 36, 4);
    if (!stack) return 0;
    uint32_t source = read_le32(stack);
    unsigned divisor = two_bit ? 2 : 1;
    const uint8_t *first = pair_sram(m, source + (uint32_t)((int32_t)regs->r[9] >> divisor), 1);
    const uint8_t *second = pair_sram(m, source + (uint32_t)((int32_t)regs->r[1] >> divisor), 1);
    if (!first || !second) return 0;
    uint32_t increment = two_bit ? 2 : 4;
    uint32_t shift_mask = two_bit ? 6 : 4;
    uint32_t pixel_mask = two_bit ? 3 : 15;
    uint32_t shift_first = regs->r[8] & shift_mask;
    uint32_t shift_second = (regs->r[8] + increment) & shift_mask;
    uint32_t value = *second >> shift_second;
    bool carry = shift_second ? (*second >> (shift_second - 1)) & 1 :
                                (regs->r[1] >> (divisor - 1)) & 1;
    regs->r[0] = source;
    regs->r[2] = value;
    regs->r[3] = shift_second;
    regs->r[12] = (*first >> shift_first) & pixel_mask;
    regs->lr = value & pixel_mask;
    uint32_t overflow = regs->xpsr & UINT32_C(0x10000000);
    renderer_flags(regs, value, carry);
    regs->xpsr |= overflow;
    regs->pc += sizeof unpack[0];
    return finish_blitter(m, two_bit ? 0 : 1, 12, 15, regs->pc - 4);
}

uint64_t h717_c_machine_blitter_xip_steps(const H717Machine *m)
{
    return m ? m->native_blitter_xip_steps : 0;
}

static bool blitter_xip_matches(H717Machine *m)
{
    static const uint8_t signature[] = {
        0x32,0x46,0x10,0x78,0x11,0x46,0x80,0xea,0x05,0x07,0x40,0x45,
        0x28,0x46,0xed,0xd0,0x7a,0xb2,0xb2,0xf1,0xff,0x3f,0x01,0xf1,
        0x01,0x02,0x11,0xdd,0x3b,0x06,0x01,0xf1,0x02,0x06,0xed,0xd0,
        0x11,0x78,0xc0,0xb2,0x81,0xea,0x00,0x02,0xf9,0xb2,0x20,0x46,
        0x15,0xf0,0xcc,0xf9,0x78,0x1e,0xc0,0xb2,0x20,0x44,0x44,0x1c,
        0xe0,0xe7,0x00,0xbf,0x17,0xf0,0x7f,0x01,0xdd,0xd0,0x00,0xbf,
        0x12,0xf8,0x01,0x3b,0x01,0x39,0x43,0x40,0x0f,0x06,0x04,0xf8,
        0x01,0x3b,0xf7,0xd1,0xd3,0xe7,
    };
    size_t offset;
    if (!m->flash_page || !h717_c_xip_offset(0x1007ba48, m->xip_base,
                                            ROM_PAGES * PAGE_SIZE, &offset)) return false;
    size_t page = offset / PAGE_SIZE, within = offset % PAGE_SIZE;
    if (within + sizeof signature + 2 > PAGE_SIZE) return false;
    for (unsigned i = 0; i < m->overlay_count && m->overlay[i].page <= page; ++i)
        if (m->overlay[i].page == page) return false;
    size_t slot = page % CACHE_SLOTS;
    if (m->flash_two_way) {
        slot = page % (CACHE_SLOTS / 2);
        if (m->flash_tags[slot] != page) slot += CACHE_SLOTS / 2;
    }
    if (m->flash_tags[slot] != page ||
        memcmp(m->flash_page + slot * PAGE_SIZE + within, signature, sizeof signature)) return false;
    if (m->flash_two_way) m->flash_recent[slot % (CACHE_SLOTS / 2)] = slot < CACHE_SLOTS / 2;
    return true;
}

static uint32_t blitter_xip(H717Machine *m, uint32_t budget)
{
    const uint32_t base = UINT32_C(0x10070000);
    if (!blitter_xip_matches(m)) return 0;
    h717_c_registers *regs = m->regs;
    uint32_t *r = regs->r;
    uint32_t pc = regs->pc - base, next = pc, last = pc, steps, cycles;
    bool zero = (regs->xpsr & UINT32_C(0x40000000)) != 0;
    switch (pc) {
        case 0xba48: steps = 6; cycles = 7; break;
        case 0xba4a: steps = 5; cycles = 6; break;
        case 0xba4e: steps = 3; cycles = 3; break;
        case 0xba56: steps = 1; cycles = 1 + zero; break;
        case 0xba58: steps = 4; cycles = 4 + ((r[7] & 128) != 0); break;
        case 0xba64: steps = 3; cycles = 3 + ((uint8_t)r[7] == 0); break;
        case 0xba6c: steps = 5; cycles = 6; break;
        case 0xba7c: steps = 5; cycles = 6; break;
        case 0xba88: steps = (r[7] & 127) ? 3 : 2; cycles = 3; break;
        case 0xba90: steps = 6; cycles = 8 + ((uint8_t)(r[1] - 1) != 0); break;
        case 0xbaa0: steps = 1; cycles = 2; break;
        default: return 0;
    }
    if (steps > budget || !can_run_2bit(m, cycles)) return 0;
    switch (pc) {
        case 0xba48: case 0xba4a: case 0xba4e:
            if (pc != 0xba4e) {
                uint32_t address = pc == 0xba48 ? r[6] : r[2];
                const uint8_t *source = pair_sram(m, address, 1);
                if (!source) return 0;
                r[0] = *source;
                r[1] = r[2] = address;
            }
            r[7] = r[0] ^ r[5];
            blitter_cmp(regs, r[0], r[8]);
            r[0] = r[5];
            next = 0xba56; last = 0xba54;
            break;
        case 0xba56:
            next = zero ? 0xba34 : 0xba58;
            break;
        case 0xba58: {
            uint32_t sign = (uint32_t)(int32_t)(int8_t)r[7];
            blitter_cmp(regs, sign, UINT32_MAX);
            r[2] = r[1] + 1;
            next = (sign >> 31) ? 0xba88 : 0xba64; last = 0xba62;
            break;
        }
        case 0xba64: {
            uint32_t overflow = regs->xpsr & UINT32_C(0x10000000);
            r[3] = r[7] << 24;
            renderer_flags(regs, r[3], (r[7] & 256) != 0);
            regs->xpsr |= overflow;
            r[6] = r[1] + 2;
            next = r[3] ? 0xba6c : 0xba48; last = 0xba6a;
            break;
        }
        case 0xba6c: {
            const uint8_t *source = pair_sram(m, r[2], 1);
            if (!source) return 0;
            r[2] = *source ^ (uint8_t)r[0];
            r[1] = (uint8_t)r[7];
            r[0] = r[4];
            next = 0xba78; last = 0xba76;
            break;
        }
        case 0xba7c:
            r[0] = r[4] + (uint8_t)(r[7] - 1);
            r[4] = r[0] + 1;
            renderer_flags(regs, r[4], r[0] == UINT32_MAX);
            regs->xpsr |= r[0] == INT32_MAX ? UINT32_C(0x10000000) : 0;
            next = 0xba48; last = 0xba84;
            break;
        case 0xba88:
            r[1] = r[7] & 127;
            regs->xpsr = (regs->xpsr & UINT32_C(0x3fffffff)) | (r[1] ? 0 : UINT32_C(0x40000000));
            next = r[1] ? 0xba90 : 0xba4a; last = r[1] ? 0xba8e : 0xba8c;
            break;
        case 0xba90: {
            const uint8_t *source = pair_sram(m, r[2], 1);
            uint8_t *dest = pair_sram(m, r[4], 1);
            if (!source || !dest) return 0;
            uint32_t old = r[1]--;
            ++r[2];
            r[3] = *source ^ r[0];
            ++r[4];
            r[7] = r[1] << 24;
            renderer_flags(regs, r[7], (r[1] & 256) != 0);
            regs->xpsr |= old == UINT32_C(0x80000000) ? UINT32_C(0x10000000) : 0;
            *dest = (uint8_t)r[3];
            next = r[7] ? 0xba90 : 0xbaa0; last = 0xba9e;
            break;
        }
        case 0xbaa0: next = 0xba4a; break;
    }
    regs->pc = base + next;
    m->bus_pc = base + last;
    m->native_blitter_xip_steps += steps;
    m->stats.instructions += steps;
    finish_machine_cycles(m, cycles);
    return steps;
}

NR_LEGACY uint32_t h717_c_machine_try_blitter(H717Machine *m, uint32_t budget)
{
    if (!m || !m->native_blitter || m->native_blitter_generation != m->pram_generation ||
        !budget || m->stats.error || m->regs->mode != 0) return 0;
    h717_c_registers *regs = m->regs;
    uint32_t pc = regs->pc;
    if (pc >= 0x1007ba48 && pc <= 0x1007baa0) return blitter_xip(m, budget);
    uint32_t *sp = regs->control & 2 ? &regs->psp : &regs->msp;
    if (m->native_blitter_call && pc == m->native_blitter_return && *sp == m->native_blitter_sp)
        m->native_blitter_call = false;
    if (pc == 0x68a4 && !m->native_blitter_call) {
        m->native_blitter_return = regs->lr & ~UINT32_C(1);
        m->native_blitter_sp = *sp;
        m->native_blitter_call = true;
    }
    if (m->native_blitter_612c && pc == 0x8f10 && *sp == m->native_blitter_612c_sp)
        m->native_blitter_612c = false;
    if (pc == 0x612c && (regs->lr & ~UINT32_C(1)) == 0x8f10) {
        m->native_blitter_612c = true;
        m->native_blitter_612c_sp = *sp;
        if (m->palette_enabled && !m->palette_active) {
            m->palette_active = true;
            m->palette_generation = m->pram_generation;
            m->palette_entry_sp = *sp;
        }
    }
    if (m->native_blitter_call) {
        if (pc == 0x68a4 || pc == 0x7018) return blitter_frame(m, sp, 1);
        if (pc == 0x6cd0 || pc == 0x6e54) return blitter_key_test(m, *sp, budget);
        if (pc == 0x6ab2 || pc == 0x6c4c || pc == 0x6f0e) return blitter_dispatch(m, 1);
        if (pc == 0x6c28 && !m->pair_enabled) return blitter_unpack(m, *sp, budget, false);
    }
    if (m->native_blitter_612c) {
        if (pc == 0x612c || pc == 0x68a0) return blitter_frame(m, sp, 0);
        if (pc == 0x633a || pc == 0x64d4 || pc == 0x6796) return blitter_dispatch(m, 0);
        if (pc == 0x64b0 && regs->r[10] == 0) return blitter_unpack(m, *sp, budget, true);
        if (pc == 0x64dc) {
            uint32_t steps = step_palette_pair(m, budget);
            m->native_blitter_steps[0] += steps;
            return steps;
        }
    }
    return 0;
}

typedef struct {
    uint32_t pc, last_pc;
    uint8_t length, steps, cycles;
    int16_t stack_low, stack_high;
    const char *source;
    uint32_t (*run)(h717_c_registers *, uint32_t *, uint8_t *);
#ifdef H717_AOT_LEADING_SRAM
    struct { bool enabled, load; uint8_t reg, base; } head;
#endif
#ifdef H717_AOT_TERMINAL_SRAM
    struct {
        uint8_t size, load, reg, base, index;
        uint16_t offset;
        uint8_t width;
    } tail;
#endif
} AotBlock;

enum { AOT_COST_SLOTS = 10, AOT_PC_SLOTS = 128 };
typedef struct {
    _Atomic uint32_t pc, cpu, read, count;
} AotPcCost;

static _Atomic uint32_t aot_sequence, aot_calls[AOT_COST_SLOTS], aot_ticks[AOT_COST_SLOTS];
static AotPcCost aot_pc[AOT_PC_SLOTS];

typedef struct { bool sampled; uint32_t start, reads; } AotSample;

static inline AotSample aot_sample(const H717Machine *m, bool enabled)
{
    AotSample sample = {0};
    if (enabled && !m->quiet_metrics && !(atomic_fetch_add_explicit(&aot_sequence, 1, memory_order_relaxed) & 63)) {
        sample.sampled = true;
        sample.start = h717_c_host_cycle_count();
        sample.reads = m->flash_metrics[2];
    }
    return sample;
}

static void aot_record(unsigned index, uint32_t elapsed)
{
    bench_add(&aot_calls[index], 1);
    bench_add(&aot_ticks[index], elapsed);
}

static void aot_fallback(const H717Machine *m, uint32_t pc, AotSample sample)
{
    if (!sample.sampled) return;
    uint32_t elapsed = h717_c_host_cycle_count() - sample.start;
    uint32_t reads = m->flash_metrics[2] - sample.reads;
    if (reads > elapsed) reads = elapsed;
    aot_record(6, elapsed);
    aot_record(9, reads);
    size_t hash = ((pc >> 1) * UINT32_C(0x9e3779b9)) >> 25;
    for (size_t probe = 0; probe < 8; ++probe) {
        AotPcCost *cost = &aot_pc[(hash + probe) & (AOT_PC_SLOTS - 1)];
        uint32_t tag = bench_load(&cost->pc);
        if (tag == pc || (tag == 0 && atomic_compare_exchange_strong_explicit(
                &cost->pc, &tag, pc, memory_order_relaxed, memory_order_relaxed))) {
            bench_add(&cost->cpu, elapsed - reads);
            bench_add(&cost->read, reads);
            bench_add(&cost->count, 1);
            break;
        }
    }
}

uint64_t h717_aot_cost_take(size_t index)
{
    if (index >= AOT_COST_SLOTS) return 0;
    uint32_t count = bench_drain(&aot_calls[index]);
    return (uint64_t)count << 32 | bench_drain(&aot_ticks[index]);
}

void h717_aot_pc_take(size_t index, uint32_t out[4])
{
    if (!out) return;
    if (index >= AOT_PC_SLOTS) {
        memset(out, 0, 4 * sizeof(*out));
        return;
    }
    AotPcCost *cost = &aot_pc[index];
    out[0] = bench_drain(&cost->pc);
    out[1] = bench_drain(&cost->cpu);
    out[2] = bench_drain(&cost->read);
    out[3] = bench_drain(&cost->count);
}

#ifdef H717_GLACIER_AOT
static inline uint32_t aot_load(const uint8_t *p, unsigned size)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < size; ++i) value |= (uint32_t)p[i] << (8 * i);
    return value;
}

static inline void aot_store(uint8_t *p, unsigned size, uint32_t value)
{
    for (unsigned i = 0; i < size; ++i) p[i] = (uint8_t)(value >> (8 * i));
}

static inline void aot_nz(h717_c_registers *regs, uint32_t value)
{
    regs->xpsr = (regs->xpsr & UINT32_C(0x3fffffff)) | (value & UINT32_C(0x80000000)) |
                 (value ? 0 : UINT32_C(0x40000000));
}

static inline void aot_arith_from(h717_c_registers *regs, unsigned dest, unsigned src,
                                  uint32_t rhs, bool subtract, bool write)
{
    uint32_t lhs = regs->r[src], result = subtract ? lhs - rhs : lhs + rhs;
    uint32_t sign = subtract ? lhs ^ rhs : ~(lhs ^ rhs);
    if (write) regs->r[dest] = result;
    renderer_flags(regs, result, subtract ? lhs >= rhs : result < lhs);
    regs->xpsr |= (sign & (lhs ^ result)) >> 31 << 28;
}

static inline void aot_arith(h717_c_registers *regs, unsigned reg, uint32_t rhs, bool sub, bool write)
{
    aot_arith_from(regs, reg, reg, rhs, sub, write);
}

static inline uint32_t aot_reg(const h717_c_registers *regs, unsigned index)
{
    if (index == 13) return regs->control & 2 ? regs->psp : regs->msp;
    return index == 14 ? regs->lr : regs->r[index];
}

static inline void aot_compare(h717_c_registers *regs, unsigned lhs, unsigned rhs)
{
    blitter_cmp(regs, aot_reg(regs, lhs), aot_reg(regs, rhs));
}

static inline void aot_shift_imm(h717_c_registers *regs, unsigned rd, unsigned rm,
                                 unsigned amount, unsigned kind)
{
    uint32_t value = regs->r[rm];
    bool carry = (regs->xpsr >> 29) & 1;
    uint32_t result = value;
    if (kind == 0) {
        if (amount) carry = (value >> (32 - amount)) & 1;
        result = value << amount;
    } else {
        carry = (value >> (amount ? amount - 1 : 31)) & 1;
        result = kind == 1 ? (amount ? value >> amount : 0) :
                 (uint32_t)((int32_t)value >> (amount ? amount : 31));
    }
    regs->r[rd] = result;
    regs->xpsr = (regs->xpsr & ~UINT32_C(0x20000000)) | (uint32_t)carry << 29;
    aot_nz(regs, result);
}

static inline void aot_shift_register_lsr(h717_c_registers *regs, unsigned rd, unsigned rm)
{
    uint32_t value = regs->r[rd], shift = regs->r[rm] & 255;
    if (shift) {
        bool carry = shift <= 32 && ((value >> (shift - 1)) & 1);
        regs->xpsr = (regs->xpsr & ~UINT32_C(0x20000000)) | (uint32_t)carry << 29;
    }
    regs->r[rd] = shift < 32 ? value >> shift : 0;
    aot_nz(regs, regs->r[rd]);
}

#if defined(__XTENSA__) && defined(__GNUC__) && !defined(__clang__)
#define H717_AOT_BLOCK __attribute__((optimize("Os")))
#else
#define H717_AOT_BLOCK
#endif
#ifdef H717_AOT_INLINE_CONDITION
#define h717_c_eval_condition h717_c_eval_condition_inline
#endif
#include "h717_glacier_aot.inc"
#ifdef H717_AOT_INLINE_CONDITION
#undef h717_c_eval_condition
#endif
#undef H717_AOT_BLOCK

#ifdef H717_AOT_COMPARE
static bool aot_use_reference;

void h717_c_aot_select_reference(bool reference)
{
    aot_use_reference = reference;
}
#endif

static const AotBlock *find_aot_block(uint32_t pc)
{
#ifdef H717_AOT_XIP
    if (pc >= UINT32_C(0x10000000) && pc < UINT32_C(0x10100000)) {
        size_t low = 0, high = sizeof aot_xip_blocks / sizeof aot_xip_blocks[0];
        const size_t count = high;
        while (low < high) {
            size_t mid = low + (high - low) / 2;
            if (aot_xip_blocks[mid].pc < pc) low = mid + 1;
            else high = mid;
        }
        return low < count && aot_xip_blocks[low].pc == pc ? &aot_xip_blocks[low] : NULL;
    }
#endif
    if (pc >= PRAM_SIZE) return NULL;
    const AotBlock *table = aot_blocks;
    const uint16_t *offsets = aot_page_offsets;
#ifdef H717_AOT_COMPARE
    if (aot_use_reference) {
        table = aot_reference_blocks;
        offsets = aot_reference_page_offsets;
    }
#endif
    size_t page = pc >> 8;
    size_t low = offsets[page], high = offsets[page + 1];
    const size_t end = high;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (table[mid].pc < pc) low = mid + 1;
        else high = mid;
    }
    return low < end && table[low].pc == pc ? &table[low] : NULL;
}
#else
static const AotBlock *find_aot_block(uint32_t pc)
{
    (void)pc;
    return NULL;
}
#endif

bool h717_glacier_hot_aot_available(void)
{
#ifdef H717_GLACIER_AOT
    return true;
#else
    return false;
#endif
}

bool h717_glacier_recomp(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->recomp_enabled = enable && h717_glacier_hot_aot_available() && glacier_pram_matches(m);
#ifdef H717_GLACIER_AOT
    if (m->recomp_enabled && m->recomp_hot) {
        /* The identity/CRC filter is cheap. Check the actual bytes once as
         * well, then invalidate dispatch on the first PRAM generation change. */
        const AotBlock *table = aot_blocks;
        size_t count = sizeof aot_blocks / sizeof aot_blocks[0];
#ifdef H717_AOT_COMPARE
        if (aot_use_reference) {
            table = aot_reference_blocks;
            count = sizeof aot_reference_blocks / sizeof aot_reference_blocks[0];
        }
#endif
        for (size_t i = 0; i < count; ++i) {
            const AotBlock *block = &table[i];
            if (block->length > PRAM_SIZE - block->pc ||
                memcmp(m->pram + block->pc, block->source, block->length)) {
                m->recomp_enabled = false;
                break;
            }
        }
    }
#endif
    return m->recomp_enabled;
}

bool h717_glacier_hot_aot(H717Machine *m, bool enable)
{
    if (!m) return false;
    m->recomp_hot = enable;
    m->recomp_generation = m->pram_generation;
    return h717_glacier_recomp(m, enable);
}

void h717_recomp_profile(H717Machine *m, uint64_t *out)
{
    if (!m || !h717_glacier_hot_aot_available()) return;
    if (!out) {
        m->recomp_profile_enabled = true;
    } else if (m->recomp_profile_enabled) {
        memcpy(out, m->recomp_counts, sizeof m->recomp_counts);
        memset(m->recomp_counts, 0, sizeof m->recomp_counts);
    }
}

#ifdef H717_AOT_LEADING_SRAM_AB
static bool aot_leading_sram_enabled;

void h717_c_aot_select_leading_sram(bool enabled)
{
    aot_leading_sram_enabled = enabled;
}
#endif

uint32_t h717_c_machine_try_aot(H717Machine *m, uint32_t budget)
{
    if (!m || !m->recomp_enabled || m->stats.error || !budget ||
        (m->recomp_hot && m->recomp_generation != m->pram_generation)) return 0;
    uint32_t pc = m->regs->pc;
#ifdef H717_AOT_XIP
    bool xip = pc >= UINT32_C(0x10000000) && pc < UINT32_C(0x10100000);
    if (xip && (m->xip_base & 0xffffff) != H717_AOT_XIP_BASE) return 0;
#else
    const bool xip = false;
#endif
    if (pc >= PRAM_SIZE && !xip) return 0;
    uint64_t *counts = NULL;
    if (m->recomp_profile_enabled && !m->recomp_hot) {
        if ((pc >> 8) == 0x6c) counts = m->recomp_counts[0];
        if ((pc >> 8) == 0x6e) counts = m->recomp_counts[1];
    }
    AotSample lookup = aot_sample(m, m->recomp_hot);
    const AotBlock *block = find_aot_block(pc);
    if (lookup.sampled) aot_record(block != NULL, h717_c_host_cycle_count() - lookup.start);
#ifdef H717_AOT_LEADING_SRAM_AB
    if (block && block->head.enabled && !aot_leading_sram_enabled) return 0;
#endif
    if (!block) {
        if (counts) ++counts[0];
        return 0;
    }

    AotSample sample = aot_sample(m, m->recomp_hot);
    uint32_t *sp = m->regs->control & 2 ? &m->regs->psp : &m->regs->msp;
    uint8_t *stack = NULL;
    unsigned reason = 5;
    if (block->steps > budget) reason = 1;
    else if (!can_run_2bit(m, block->cycles)) reason = 2;
    else if (!xip && !m->recomp_hot && memcmp(m->pram + pc, block->source, block->length)) reason = 3;
#ifdef H717_AOT_XIP
    if (reason == 5 && xip) {
        size_t offset;
        if (!h717_c_xip_offset(pc, m->xip_base, ROM_PAGES * PAGE_SIZE, &offset) ||
            (m->te_enabled && offset / PAGE_SIZE == m->te_offset / PAGE_SIZE) ||
            block->length > PAGE_SIZE - offset % PAGE_SIZE) {
            reason = 3;
        } else {
            const uint8_t *page = read_flash_page(m, offset / PAGE_SIZE);
            if (!page || memcmp(page + offset % PAGE_SIZE, block->source, block->length)) reason = 3;
        }
    }
#endif
    if (reason == 5 && block->stack_low != block->stack_high) {
        uint32_t address = *sp + block->stack_low;
        stack = (address & 3) ? NULL : pair_sram(m, address, block->stack_high - block->stack_low);
        if (!stack) reason = 4;
    }
#ifdef H717_AOT_LEADING_SRAM
    uint8_t *head_data = NULL;
    if (reason == 5 && block->head.enabled) {
        uint32_t address = m->regs->r[block->head.base];
        if (!(address & 3)) head_data = pair_sram(m, address, 4);
        if (!head_data) reason = 4;
    }
#endif
    if (counts) ++counts[reason];
    if (reason != 5) {
        if (sample.sampled) aot_record(2, h717_c_host_cycle_count() - sample.start);
        return 0;
    }
#ifdef H717_AOT_LEADING_SRAM
    if (head_data) {
        uint32_t *reg = &m->regs->r[block->head.reg];
        if (block->head.load) *reg = aot_load(head_data, 4);
        else aot_store(head_data, 4, *reg);
    }
#endif
    uint32_t cycles = block->run(m->regs, sp, stack);
    uint32_t steps = block->steps;
    m->bus_pc = block->last_pc;
#ifdef H717_AOT_TERMINAL_SRAM
    /* The prefix has no MMIO. Fuse the terminal transfer only when it
     * would also finish before the next peripheral tick, using plain SRAM. */
    if (block->tail.size && steps < budget && can_run_2bit(m, cycles + 2)) {
        h717_c_registers *regs = m->regs;
        uint32_t address = regs->r[block->tail.base] + block->tail.offset;
        if (block->tail.index != UINT8_MAX) address += regs->r[block->tail.index];
        uint8_t *data = (address & (block->tail.size - 1)) ? NULL :
                        pair_sram(m, address, block->tail.size);
        if (data) {
            if (block->tail.load) regs->r[block->tail.reg] = aot_load(data, block->tail.size);
            else aot_store(data, block->tail.size, regs->r[block->tail.reg]);
            m->bus_pc = regs->pc;
            regs->pc += block->tail.width;
            ++steps;
            cycles += 2;
        }
    }
#endif
    m->stats.instructions += steps;
#ifdef H717_AOT_COMPARE
    m->stats.recompiled_instructions += steps;
#endif
    finish_machine_cycles(m, cycles);
    if (sample.sampled) aot_record(3, h717_c_host_cycle_count() - sample.start);
    return steps;
}

static uint32_t glacier_2bit_skip(H717Machine *m, uint32_t budget)
{
    h717_c_registers *regs = m->regs;
    uint32_t *r = regs->r, selector = r[10], count = r[11];
    if (regs->pc != 0x648e || selector <= 3 || count < 3 || count > INT32_MAX ||
        !can_run_2bit(m, 0)) return 0;
    static const uint8_t code[] = {
        0xab,0xf1,0x01,0x0b,0x04,0x35,0x08,0xf1,0x04,0x08,0xbb,0xf1,0x01,0x0f,0x01,0xf1,
        0x01,0x01,0x40,0xf3,0x60,0x81,0x89,0x46,0xba,0xf1,0x03,0x0f,0x01,0xf1,0x01,0x01,0xee,0xd8
    };
    if (memcmp(m->pram + 0x648e, code, sizeof code) != 0) return 0;
    uint32_t rounds = (255 - m->pending_cycles) / 11;
    if (rounds > count - 2) rounds = count - 2;
    if (rounds > budget / 10) rounds = budget / 10;
    if (!rounds) return 0;
    r[11] -= rounds;
    r[5] += rounds * 4;
    r[8] += rounds * 4;
    r[1] += rounds * 2;
    r[9] = r[1] - 1;
    uint32_t result = selector - 3;
    renderer_flags(regs, result, true);
    regs->xpsr |= (((selector ^ 3) & (selector ^ result)) >> 31) << 28;
    m->bus_pc = 0x64ae;
    m->stats.instructions += rounds * 10;
    finish_machine_cycles(m, rounds * 11);
    return rounds * 10;
}

#ifdef H717_RENDERER_PREFIX
/* Pure register prefix of the selector-zero path. Stop at 0x64b0,
 * before the first pixel read. Both conditional branches fall through. */
static uint32_t glacier_2bit_prefix(H717Machine *m, uint32_t budget)
{
    h717_c_registers *regs = m->regs;
    uint32_t *r = regs->r;
    enum { steps = 10, cycles = 10 };
    if (regs->pc != 0x648e || r[10] != 0 || r[11] < 3 ||
        r[11] > INT32_MAX || budget < steps || !can_run_2bit(m, cycles))
        return 0;
    if (!m->renderer_verified || m->renderer_verified_generation != m->pram_generation)
        return 0;
    /* Validation of this generation covered every instruction in the prefix. */
    --r[11];
    r[5] += 4;
    r[8] += 4;
    r[1] += 2;
    r[9] = r[1] - 1;
    renderer_flags(regs, UINT32_C(0xfffffffd), false);
    regs->pc = 0x64b0;
    m->bus_pc = 0x64ae;
    m->stats.instructions += steps;
    m->renderer_verified_steps += steps;
    finish_machine_cycles(m, cycles);
    return steps;
}

#endif

#include "region2.inc"

#ifndef H717_DISABLE_RENDER_BLOCKS
/* The entire block stays within one peripheral tick. Replay deadlines
 * and single stepping retain the exact instruction path. */
static unsigned glacier_render_blocks(H717Machine *m, unsigned budget)
{
    h717_c_registers *regs = m->regs;
    if (regs->r[10] > 3 || m->te_deadline != UINT64_MAX || !m->dispatch_batch ||
        m->palette_enabled || m->native_blitter || m->pair_enabled ||
        !can_run_2bit(m, 0) || !glacier_pram_matches(m)) return 0;

    unsigned done = 0;
    while (done < budget) {
        unsigned steps;
        if (regs->pc == 0x64dc) {
            if (regs->r[10] || !can_run_2bit(m, 26) || (regs->r[5] & 3)) break;
            uint32_t sp = regs->control & 2 ? regs->psp : regs->msp;
            steps = render_palette_pair(m, budget - done, sp, true, true);
        } else if (regs->pc == 0x648c || regs->pc == 0x648e || regs->pc == 0x64b0) {
            if (!can_run_2bit(m, 30)) break;
            steps = region2(m, budget - done);
        } else break;
        if (!steps) break;
        done += steps;
    }
    return done;
}
#endif

#if H717_V2_INNER
#include "pair_v2.inc"
#endif

uint32_t h717_c_machine_try_glacier_2bit(H717Machine *m, uint32_t budget)
{
    if (!m || !m->glacier_2bit_enabled || m->stats.error || budget < 2 ||
        m->regs->pc < 0x648c || m->regs->pc > 0x6700) return 0;
#if !defined(H717_DISABLE_RENDER_BLOCKS) && !defined(H717_REGION_AB)
    unsigned block_steps = glacier_render_blocks(m, budget);
    if (block_steps) {
        m->glacier_2bit_steps += block_steps;
        return block_steps;
    }
#endif
#ifdef H717_RENDERER_PREFIX
    uint32_t completed = glacier_2bit_prefix(m, budget);
    uint32_t skipped = completed ? 0 : glacier_2bit_skip(m, budget);
    if (skipped) completed = skipped;
    if (!skipped) {
#else
    uint32_t completed = glacier_2bit_skip(m, budget);
    if (!completed) {
#endif
        const h717_c_ram_bus bus = {
            .pram = m->pram, .sram = m->sram, .mailbox = m->mailbox,
            .pram_size = PRAM_SIZE, .sram_size = SRAM_SIZE, .mailbox_size = PAGE_SIZE,
            .pram_generation = &m->pram_generation,
        };
        h717_c_registers *r = m->regs;
        while (completed < budget && can_run_2bit(m, 4)) {
            uint32_t pc = r->pc;
            if (completed && m->palette_enabled && (pc == 0x64dc || pc == 0x66f0 || pc == 0x66fc))
                break;
            bool verified = m->renderer_verified && m->renderer_verified_generation == m->pram_generation;
#if H717_V2_INNER
            /* An entry here may be reached from the middle of a pair,
             * after the top-level renderer had declined the original PC. */
            if (!r->r[10] && (pc==0x648c || pc==0x648e || pc==0x64b0 || pc==0x64dc)) {
                unsigned n=pair_v2(m,pc,budget-completed);
                if (n) {
                    completed+=n;
                    if (verified) m->renderer_verified_steps+=n;
                    continue;
                }
            }
#endif
            if ((pc >= 0x648e && pc <= 0x64d4 && r->r[10]) || !glacier_2bit_opcode_matches(m, pc, verified))
                break;
            uint32_t *sp = r->control & 2 ? &r->psp : &r->msp;
            h717_c_state state = {.r = r->r, .pc = pc, .xpsr = r->xpsr, .sp = *sp, .lr = r->lr};
            m->bus_pc = pc;
            h717_c_run_window(&state, m->pram, PRAM_SIZE, 0, m->sram, SRAM_SIZE, 1, 4);
            if (!state.steps && !m->stats.error) step_memory(m, &bus, &state);
            if (!state.steps) break;
            r->pc = state.pc;
            r->xpsr = state.xpsr;
            r->lr = state.lr;
            *sp = state.sp;
            ++m->stats.instructions;
            ++completed;
            m->renderer_verified_steps += verified;
            finish_machine_cycles(m, state.cycles);
        }
    }
    m->glacier_2bit_steps += completed;
    return completed;
}


#if H717_GLACIER_CFG
#include "glacier_region.inc"
#if H717_V3
#include "v3_regions.inc"
#endif
#endif
#ifndef H717_BLOCK_TRIAL
#define BLOCK_ON(bit) 1
#endif
#ifdef H717_NEXT_TRIAL
#define NEXT_ON(bit) (next_mode & (bit))
#else
#define NEXT_ON(bit) 1
#endif
#if H717_BLOCK_LINK && defined(H717_LINK_TEST)
static unsigned test_live_links;
#endif
#ifdef H717_NR_PROFILE
#include "nr_profile.inc"
#endif
#if defined(H717_STEP_IRAM) && defined(__XTENSA__)
__attribute__((section(".iram1.h717_step")))
#endif
int h717_step(H717Machine *m, uint32_t budget)
{
    if (!m) return 3;
    if (m->stats.error) return m->stats.error >= 0x100 ? 3 : (int)m->stats.error;
    if (budget > 100000) budget = 100000;
    const h717_c_ram_bus bus = {
        .pram = m->pram, .sram = m->sram, .mailbox = m->mailbox,
        .pram_size = PRAM_SIZE, .sram_size = SRAM_SIZE, .mailbox_size = PAGE_SIZE,
        .pram_generation = &m->pram_generation,
    };
    bool sampling = atomic_load_explicit(&pc_sampling, memory_order_relaxed);
    PlayScope whole_step = play_scope();
#if H717_BLOCK_LINK
    /* One CPU owner. Hook configuration is fixed for this invocation.
     * Never cache an address or instruction across a bus access. */
    const bool link = BLOCK_ON(1) && !sampling && !m->hook_filter &&
        !m->native_blitter && !m->pair_enabled && !m->palette_enabled &&
        !m->recomp_enabled && !bench_active() &&
        m->dispatch_batch;
#endif
    BenchSample loop = {0};
    for (; budget; bench_loop_mark(&loop, BENCH_LOOP_SECTIONS)) {
        if (budget > 1 && m->stats.cycles >= m->te_deadline) break;
        loop = bench_loop_begin();
#ifdef H717_NR_PROFILE
        NrSample trace={0};
        if (nr_rows && !(++nr_seq%127)) {
            trace.pc=m->regs->pc;
            trace.start=h717_c_host_cycle_count();
        }
#endif
        if (!sampling) {
            budget -= step_countdown(m, budget);
            if (!budget) break;
        }
        bench_loop_mark(&loop, 1);
        tick_dial(m);
        bench_loop_mark(&loop, 2);
        h717_c_registers *regs = m->regs;
        if (sampling) atomic_store_explicit(&sampled_pc, regs->pc, memory_order_relaxed);
        if (m->wake_requested) {
            m->wake_requested = false;
            wake(m, true);
        }
#if !H717_V3_PLAYER
        PlayScope te = play_scope();
        advance_te_wait(m);
        play_end(te, 3);
#endif
        bench_loop_mark(&loop, 3);
        if (m->reset_requested) {
            uint64_t cycles = m->stats.cycles;
            reset_cpu(m);
            memset(m->timers.buzzer_regs, 0, sizeof m->timers.buzzer_regs);
            m->stats.cycles = cycles + 1;
            ++m->stats.instructions;
            --budget;
            continue;
        }
        if (m->halted) {
            m->stats.error = 1;
            break;
        }
        if (regs->pc >= UINT32_C(0xfffffff0) && regs->mode == 1) {
            if (!h717_c_return_exception_ram(regs, &bus)) {
                m->stats.error = 2;
                break;
            }
            ++m->stats.instructions;
            --budget;
            continue;
        }
        if (!regs->pc || regs->pc >= UINT32_C(0xfffffff0)) {
            m->halted = true;
            m->stats.error = 1;
            break;
        }
        if (m->irq_ready && regs->mode == 0 && regs->primask == 0) {
            uint32_t exception = h717_c_nvic_poll(m->irq_enabled, m->irq_pending,
                                                 &m->systick_pending, &m->irq_ready);
            if (exception != UINT32_MAX) {
                ++m->exception_count;
                m->exception_order_hash = (m->exception_order_hash ^ exception) * UINT64_C(0x100000001b3);
                uint32_t interrupted_pc = regs->pc;
                if (!h717_c_enter_exception_ram(regs, &bus, m->system[3], exception, m->irq_pending)) {
                    m->stats.error = 2;
                    break;
                }
                if (m->exception_trace)
                    m->exception_trace(m->exception_trace_context, m->stats.cycles, exception,
                                       interrupted_pc, regs->pc);
                ++m->stats.instructions;
                --budget;
                continue;
            }
        }
        bench_loop_mark(&loop, 4);
#if H717_V3
        if (!sampling && regs->pc - V3_WAIT < 32) {
            unsigned done = v3_poll(m, budget);
            if (done) {
                budget -= done;
                continue;
            }
        }
#endif
#ifdef H717_REGION_AB
        if (!sampling && region_on && (regs->pc==0x648c || regs->pc==0x648e || regs->pc==0x64b0)) {
            unsigned n=region2(m,budget);
            if(n){budget-=n;continue;}
        }
#endif
        uint32_t pair_steps=0;
#if H717_V3_PLAYER
        /* Only this renderer is enabled at ROM load. Pair, blitter and
         * experimental recompilation are opt-in via the bench harness. */
        if (!sampling && m->glacier_2bit_enabled && regs->pc-0x648cu <= 0x274u)
            pair_steps = h717_c_machine_try_glacier_2bit(m, budget);
#else
#if H717_NEXT_DISPATCH
        if (NEXT_ON(4)) {
            /* Preserve precedence and every active hook. The pair hook
             * also owns palette mode, even when pair mode is disabled. */
            if (!sampling) {
                if (m->native_blitter) pair_steps=h717_c_machine_try_blitter(m,budget);
                if (!pair_steps && (m->pair_enabled || m->palette_enabled))
                    pair_steps=h717_c_machine_try_glacier_pair(m,budget);
                if (!pair_steps && m->glacier_2bit_enabled && regs->pc-0x648cu<=0x274u)
                    pair_steps=h717_c_machine_try_glacier_2bit(m,budget);
                if (!pair_steps && m->recomp_enabled) pair_steps=h717_c_machine_try_aot(m,budget);
            }
        } else
#endif
        {
            pair_steps = sampling ? 0 : h717_c_machine_try_blitter(m, budget);
            if (!pair_steps && !sampling) pair_steps = h717_c_machine_try_glacier_pair(m, budget);
            if (!pair_steps && !sampling) pair_steps = h717_c_machine_try_glacier_2bit(m, budget);
            if (!pair_steps && !sampling) pair_steps = h717_c_machine_try_aot(m, budget);
        }
#endif
        if (pair_steps) {
#ifdef H717_NR_PROFILE
            nr_record(trace,1,pair_steps,0,0);
#endif
            budget-=pair_steps;
            continue;
        }
        bench_loop_mark(&loop, 5);
#if H717_BLOCK_LINK
dispatch_next:
#endif
        (void)0;
#if H717_GLACIER_CFG
        if (!sampling && (
#if H717_JQ_CHAIN
                          ((regs->pc==0xaee || regs->pc==0x3cdc) && JQ_ENABLED(1)) ||
#endif
                          regs->pc == 0x6c04 || regs->pc == 0x6c48 ||
                          regs->pc == 0x648c || regs->pc == 0x64d0
#if H717_V2_RENDER || defined(H717_V2_TRIAL)
                          || (regs->pc == 0x64a4 && V2_RENDER_ACTIVE)
#endif
#if H717_CFG_UNPACK
                          || (regs->pc == 0x6c28 && BLOCK_ON(2))
#endif
#if H717_CFG_PALETTE
                          || regs->pc == 0x6cd0 || regs->pc == 0x6e7a
#endif
#if H717_CFG_ADDRESS
                          || regs->pc == 0x25c4
#endif
#if H717_NR
                          || (regs->pc==0x2600 && JQ_ENABLED(8))
#endif
#if H717_CFG_BOOT
                          || regs->pc == 0x2602
#endif
#if H717_CFG_COLOR
                          || regs->pc == 0x6e86
#endif
#if H717_NEXT_BOOT
                          || (regs->pc == 0x291c && NEXT_ON(1))
#endif
#if H717_NEXT_RGB
                          || (regs->pc == 0x6e06 && NEXT_ON(2))
#endif
                         )
#ifdef H717_CFG_METRICS
            && cfg_enabled
#endif
            ) {
#ifdef H717_CFG_METRICS
            uint32_t ct=h717_c_host_cycle_count();
#endif
#ifdef SPEED_TRACE
            unsigned region=regs->pc==0x2602?1:regs->pc==0x6e86?2:0;
#if H717_CFG_ADDRESS
            if (regs->pc==0x25c4) region=4;
#endif
            if (!region || (speed_mode & region)) {
#endif
#if defined(H717_NEXT_TRIAL) || H717_NR
            uint32_t entry=regs->pc;
#endif
            unsigned n=cfg_execute(m,budget);
#if H717_V3
            if (n && budget - n >= 10)
                n += v3_follow(m, entry, budget - n);
#else
#if H717_NR && H717_CFG_PALETTE && H717_NEXT_RGB && H717_CFG_COLOR
            /* A key comparison or palette load may feed the blend directly.
             * Its own guard validates every byte and remaining cycle budget. */
            if (JQ_ENABLED(8) && n && !m->hook_filter && !m->native_blitter &&
                !m->recomp_enabled && !m->pair_enabled && !m->palette_enabled &&
                !m->irq_ready && !m->cost_sample &&
                ((entry==0x6cd0 && regs->pc==0x6e06 && NEXT_ON(2) && budget-n>=58) ||
                 (entry==0x6e7a && regs->pc==0x6e86 && budget-n>=28))) {
                unsigned more=cfg_execute(m,budget-n);
                n+=more;
                JQ_ADD(jq_chain,more);
            }
#endif
#if H717_JQ_CHAIN && H717_CFG_UNPACK
            /* The only permitted edges are blend -> store -> unpack.
             * The successor rechecks its own deadline, code and SRAM
             * bounds. Never follow TBB or chain past a peripheral tick. */
            if (JQ_ENABLED(1) && n && budget-n>=11 && !m->hook_filter &&
#if H717_NR
                entry!=0x2600 &&
#endif
                !m->native_blitter && !m->recomp_enabled && !m->pair_enabled &&
                !m->palette_enabled && !m->irq_ready && !m->cost_sample &&
                (regs->pc==0x6c04 || (regs->pc==0x6c28 && BLOCK_ON(2)))) {
                unsigned k=cfg_execute(m,budget-n);
                n+=k;
                JQ_ADD(jq_chain,k);
            }
#endif
#endif /* H717_V3 */
#ifdef H717_NEXT_TRIAL
#ifdef H717_BLOCK_TRIAL
            if (entry==0x6c28) {
                ++block_data[1]; block_data[2]+=n;
                block_data[3]+=(uint32_t)(h717_c_host_cycle_count()-ct);
            }
#endif
            if (entry==0x291c || entry==0x6e06) {
                unsigned ix=entry==0x291c?0:3;
                ++next_stats[ix];
                next_stats[ix+1]+=n;
                next_stats[ix+2]+=(uint32_t)(h717_c_host_cycle_count()-ct);
            }
#endif
#ifdef SPEED_TRACE
            if (region) {
                unsigned ix=region==1?4:region==2?7:10;
                speed_stats[ix]++;
                speed_stats[ix+1]+=n;
                speed_stats[ix+2]+=(uint32_t)(h717_c_host_cycle_count()-ct);
            }
#endif
#ifdef H717_CFG_METRICS
            cfg_stats[0]++;
            cfg_stats[1]+=n;
            cfg_stats[2+(n==0)]+=(uint32_t)(h717_c_host_cycle_count()-ct);
            cfg_stats[4]+=n==0;
#endif
            if (n) {
#ifdef H717_NR_PROFILE
                nr_record(trace,2,n,0,0);
#endif
                budget-=n;
                continue;
            }
#ifdef SPEED_TRACE
            }
#endif
        }
#endif
        bool in_it = (regs->itstate & 15) != 0;
        uint32_t opcode = 0;
        bool execute = true;
        if (in_it) {
            size_t offset;
            if ((!h717_c_bus_ram_read(&bus, regs->pc, 2, &opcode) &&
                 ((!boot_rom_address(regs->pc) && !flash_offset(m, regs->pc, &offset)) ||
                  !access_memory(m, &bus, regs->pc, 2, false, &opcode)))) {
                if (!m->stats.error) m->stats.error = 2;
                break;
            }
            execute = h717_c_it_advance(regs);
        }
        uint32_t *sp = regs->mode == 0 && (regs->control & 2) ? &regs->psp : &regs->msp;
        h717_c_state state = {
            .r = regs->r, .pc = regs->pc, .xpsr = regs->xpsr,
            .sp = *sp, .lr = regs->lr,
        };
        uint32_t limit = 256 - m->pending_cycles;
        uint32_t slice = !m->dispatch_batch || limit <= 3 || m->dial_count || in_it || sampling ? 1 : budget;
        limit = slice == 1 ? 3 : limit - 1;
        bool profile_aot = m->recomp_enabled && m->recomp_hot &&
                           m->recomp_generation == m->pram_generation;
        AotSample register_block = aot_sample(m, profile_aot && execute);
        bool native_sample = execute && !m->quiet_metrics && !(m->native_thumb_metrics[0] & 255);
        uint32_t native_start = native_sample ? h717_c_host_cycle_count() : 0;
#ifdef SPEED_TRACE
        uint32_t dispatch_cc=h717_c_host_cycle_count();
#endif
#ifdef H717_NR_PROFILE
        uint32_t nr_window=trace.start?h717_c_host_cycle_count():0, nr_bus=0;
#endif
        if (!execute) {
            state.pc += opcode >= 0xe800 ? 4 : 2;
            state.steps = state.cycles = 1;
        } else if (regs->pc < PRAM_SIZE) {
            if (m->hook_filter && slice >= 2 && regs->pc && regs->pc < PRAM_SIZE - 1 &&
                m->pram[regs->pc + 1] <= 0x43) {
                h717_c_run_register_window(&state, m->pram, PRAM_SIZE, slice, limit);
                m->hook_steps += state.steps;
            }
            if (!state.steps) {
                uint32_t pc = state.pc;
                bool hot = m->pram_window && m->pram_window_generation == m->pram_generation &&
                    (pc - H717_PRAM_WINDOW_FIRST < H717_PRAM_WINDOW_SIZE ||
                     pc - H717_PRAM_WINDOW_SECOND < H717_PRAM_WINDOW_SIZE);
                /* Chaining changes scheduler boundaries for cycle-addressed replay. */
                const bool timed = m->te_deadline != UINT64_MAX;
                if (hot || timed) {
                    h717_c_run_pram_window(&state, m->pram, hot ? m->pram_window : NULL,
                                           m->sram, SRAM_SIZE, slice, limit, !timed);
                    m->pram_window_dispatches += hot && state.steps != 0;
                } else {
                    h717_c_run_window(&state, m->pram, PRAM_SIZE, 0, m->sram, SRAM_SIZE, slice, limit);
                }
            }
        } else if (boot_rom_address(regs->pc)) {
            size_t offset = regs->pc - boot_rom_base;
            uint32_t segment = 0, source = 0;
            size_t size = BOOT_ROM_SIZE;
            if (m->boot_rom_hidden) {
                if (offset < 0x8000) {
                    size = 0x8000;
                } else {
                    segment = offset < 0xc000 ? 0x8000 : 0xc000;
                    source = segment == 0xc000 ? segment : 0;
                    size = 0x4000;
                }
            }
            const uint8_t *rom = m->boot_image;
            if (!rom) {
                /* Apply the hidden segment alias before choosing a chunk.
                 * The tail is entirely 16-bit zero opcodes. */
                size_t chunk = (offset - segment) & ~(size_t)(BOOT_CHUNK - 1);
                source = (source || chunk) ? BOOT_CHUNK : 0;
                segment += chunk;
                size = BOOT_CHUNK;
                rom = boot_stub;
            }
            h717_c_run_window(&state, rom + source, size, boot_rom_base + segment,
                           m->sram, SRAM_SIZE, slice, limit);
        } else {
            run_xip(m, &state, slice, limit);
        }
#ifdef SPEED_TRACE
        uint32_t window_cc=(uint32_t)(h717_c_host_cycle_count()-dispatch_cc);
        speed_stats[3]+=window_cc;
#ifdef H717_BLOCK_TRIAL
        unsigned k=regs->pc<PRAM_SIZE ? 4 : (regs->pc>>20)==0x100 ? 6 : 8;
        ++block_data[k]; block_data[k+1]+=window_cc;
#endif
        ++speed_stats[2];
#endif
#if H717_BLOCK_LINK
        const bool plain = state.steps && !in_it && !m->dma.irq;
#endif
        if (register_block.sampled) {
            uint32_t elapsed = h717_c_host_cycle_count() - register_block.start;
            aot_record(state.steps ? 5 : 4, elapsed);
            if (regs->pc >= 0x612c && regs->pc < 0x68a4) aot_record(7, elapsed);
        }
        m->bus_pc = state.steps && execute && state.last_pc ? state.last_pc : regs->pc;
        if (execute && !m->quiet_metrics) {
            ++m->native_thumb_metrics[0];
            m->native_thumb_metrics[1] += state.steps == 0;
            m->native_thumb_metrics[2] += state.steps;
#ifdef __XTENSA__
            if (native_sample) {
                m->native_thumb_metrics[3] += h717_c_host_cycle_count() - native_start;
                ++m->native_thumb_metrics[4];
            }
#else
            (void)native_start;
#endif
        }
#ifdef H717_NR_PROFILE
        if(trace.start) nr_window=h717_c_host_cycle_count()-nr_window;
#endif
        bench_loop_mark(&loop, 6);
        PlayScope interpreter = play_scope();
        if (!state.steps && !m->stats.error) {
            AotSample aot_interpreter = aot_sample(m, profile_aot);
            uint32_t aot_pc_before = regs->pc;
            BenchSample fallback = bench_sample_begin(0, regs->pc);
            cost_begin(m);
            bool sample = !m->quiet_metrics && !(m->interpreter_metrics[0]++ & 255);
            uint32_t start = sample ? h717_c_host_cycle_count() : 0;
#ifdef H717_CFG_METRICS
            uint32_t ft=h717_c_host_cycle_count();
#endif
#ifdef H717_NR_PROFILE
            if(trace.start) nr_bus=h717_c_host_cycle_count();
#endif
            step_memory(m, &bus, &state);
#ifdef H717_NR_PROFILE
            if(trace.start) nr_bus=h717_c_host_cycle_count()-nr_bus;
#endif
#ifdef H717_CFG_METRICS
            cfg_stats[5]++;
            cfg_stats[6]+=(uint32_t)(h717_c_host_cycle_count()-ft);
#endif
            aot_fallback(m, aot_pc_before, aot_interpreter);
            if (aot_interpreter.sampled && aot_pc_before >= 0x612c && aot_pc_before < 0x68a4)
                aot_record(8, h717_c_host_cycle_count() - aot_interpreter.start);
            bench_sample_end(&fallback);
            if (sample) {
                ++m->interpreter_metrics[1];
                m->interpreter_metrics[2] += h717_c_host_cycle_count() - start;
            }
        }
        play_end(interpreter, 1);
        bench_loop_mark(&loop, 7);
        if (!state.steps) {
            cost_end(m);
            if (!m->stats.error) m->stats.error = 2;
            break;
        }

        unsigned alu = (opcode >> 6) & 15;
        bool implicit_flags = opcode < 0x2000 ||
            (opcode < 0x4000 && (opcode & 0xf800) != 0x2800) ||
            ((opcode & 0xfc00) == 0x4000 && alu != 8 && alu != 10 && alu != 11);
        if (in_it && implicit_flags)
            state.xpsr = (state.xpsr & UINT32_C(0x0fffffff)) | (regs->xpsr & UINT32_C(0xf0000000));
        regs->pc = state.pc;
        regs->xpsr = state.xpsr;
        regs->lr = state.lr;
        if (regs->mode == 0 && (regs->control & 2)) regs->psp = state.sp;
        else regs->msp = state.sp;
        m->stats.instructions += state.steps;
#if H717_NEXT_DISPATCH
        /* Exact no-event case of h717_c_finish_dma_cycles. An MMIO
         * access may have raised DMA during this instruction. */
        if (NEXT_ON(4) && !m->dma.irq && !m->cost_sample &&
            m->pending_cycles+state.cycles<256) {
            m->stats.cycles+=state.cycles;
            m->pending_cycles+=state.cycles;
#ifdef H717_NEXT_TRIAL
            ++next_stats[6];
#endif
        } else
#endif
        finish_machine_cycles(m, state.cycles);
        cost_end(m);
        bench_loop_mark(&loop, 8);
#ifdef H717_NR_PROFILE
        nr_record(trace,nr_bus?4:3,state.steps,nr_window,nr_bus);
#endif
        budget -= state.steps;
#if H717_BLOCK_LINK
        /* A window touched only registers and SRAM. No peripheral tick
         * if pending is nonzero. A bus fallback (including self-modifying
         * PRAM), exceptions and any event must enter via the scheduler.
         * Re-fetch live code on every edge. Leave the countdown and the
         * entire XIP address space to the normal entry (TE polling). */
        if (link && plain && budget>1 && m->pending_cycles && !m->irq_ready &&
            !m->dial_count && !m->wake_requested && !m->reset_requested &&
            !m->flash_error && m->uart.host_tx.count<=UART_LINE &&
            state.pc && state.pc<PRAM_SIZE && !(state.pc&1) &&
            /* Keep the entire 2-bit renderer range on normal entry.
             * The renderer is enabled from power-on on Glacier. */
            state.pc-0x648cu>0x274u &&
            m->pram[state.pc]!=0x40 && m->stats.cycles<m->te_deadline &&
            (!m->te_enabled || m->te_generation==m->pram_generation)) {
#ifdef H717_BLOCK_TRIAL
            ++block_data[0];
#endif
#ifdef H717_LINK_TEST
            ++test_live_links;
#endif
#ifdef H717_NR_PROFILE
            trace=(NrSample){0};
#endif
            goto dispatch_next;
        }
#endif
        if (m->flash_error || m->uart.host_tx.count > UART_LINE) {
            m->stats.error = 3;
            break;
        }
    }
    bench_loop_mark(&loop, BENCH_LOOP_SECTIONS);
    play_end(whole_step, 0);
    if (sampling) atomic_store_explicit(&sampled_pc, UINT32_MAX, memory_order_relaxed);
    return m->stats.error >= 0x100 ? 3 : (int)m->stats.error;
}

#ifdef H717_SLICE_TRACE
/* Side effect free. Do not fetch MMIO/XIP for diagnostics. */
uint32_t h717_slice_snapshot(H717Machine *m)
{
    uint32_t pc=m->regs->pc;
    uint32_t op=pc<PRAM_SIZE-1 ? (unsigned)m->pram[pc] | ((unsigned)m->pram[pc+1]<<8) : 0xffff;
    return op | ((uint32_t)m->irq_ready<<16) | ((uint32_t)m->systick_pending<<17)
        | ((uint32_t)!!m->dma.irq<<18) | ((uint32_t)sleeping(m)<<19);
}
#endif
