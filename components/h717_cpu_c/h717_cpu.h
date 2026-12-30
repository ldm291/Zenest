#ifndef H717_CPU_H
#define H717_CPU_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    H717_PRAM_WINDOW_SIZE = 2048,
    H717_PRAM_WINDOW_FIRST = 0x3800,
    H717_PRAM_WINDOW_SECOND = 0x5000
};

typedef struct {
    uint32_t *r;
    uint32_t pc, xpsr, steps, cycles, last_pc, sp, lr;
} h717_c_state;

/* r points to at least thirteen guest registers, disjoint from code and RAM.
 * The caller supplies a deadline strictly before the next observable event. */
void h717_c_run(h717_c_state *state, const uint8_t *code, size_t code_size,
                uint8_t *ram, size_t ram_size, uint32_t steps, uint32_t cycles);
void h717_c_run_register_window(h717_c_state *state, const uint8_t *code, size_t size,
                               uint32_t steps, uint32_t cycles);
void h717_c_run_pram_window(h717_c_state *state, const uint8_t *pram, const uint8_t *window,
                           uint8_t *ram, size_t ram_size, uint32_t steps, uint32_t cycles, bool allow_chain);
void h717_c_run_window(h717_c_state *state, const uint8_t *code, size_t size, uint32_t base,
                    uint8_t *ram, size_t ram_size, uint32_t steps, uint32_t cycles);
uint32_t h717_c_systick(uint32_t *csr, uint32_t *cvr, uint32_t rvr, uint32_t cycles);
uint32_t h717_c_pending_irq(const uint32_t *enabled, const uint32_t *pending);
/* Validate H717ROM1 layout after the caller checks the header CRC. */
bool h717_c_rom_layout(const uint8_t header[64], size_t length);
bool h717_c_rom_entry(const uint8_t record[12], size_t data_offset, size_t length);
bool h717_c_rom_decode(const uint8_t *source, size_t source_size,
                       uint8_t *page, size_t page_size);
uint8_t *h717_c_ram_alloc(size_t size);
void h717_c_ram_free(uint8_t *data, size_t size);

/* Return elapsed cycles to deliver to peripherals, or zero before the deadline. */
uint32_t h717_c_scheduler_advance(uint64_t *total, uint32_t *pending,
                                  uint32_t cycles, uint32_t grain);
/* Matches the repr(C) Cpu::Registers layout. Checkpoint encoding is field-based. */
typedef struct {
    uint32_t r[13];
    uint32_t msp, psp, lr, pc, xpsr, primask, basepri, faultmask, control;
    uint8_t itstate, mode;
} h717_c_registers;

size_t h717_c_checkpoint_encode_regs(uint8_t out[384], const h717_c_registers *regs);
bool h717_c_checkpoint_decode_regs(const uint8_t *json, size_t length, h717_c_registers *regs);

typedef struct {
    uint32_t iser[8], icer[8], ispr[8], icpr[8];
    uint32_t system[5];
    uint8_t reset_requested, systick_pending, en_attente;
} h717_c_checkpoint_nvic;

size_t h717_c_checkpoint_encode_nvic(uint8_t out[576], const h717_c_checkpoint_nvic *nvic);
bool h717_c_checkpoint_decode_nvic(const uint8_t *json, size_t length, h717_c_checkpoint_nvic *nvic);

typedef struct {
    h717_c_registers regs;
    h717_c_checkpoint_nvic nvic;
    uint64_t cycles;
    uint32_t identity, pending_cycles;
    uint8_t halted;
} h717_c_checkpoint_cpu;

/* Decode the canonical CPU prefix and return the cursor before peripherals. */
bool h717_c_checkpoint_decode_cpu(const uint8_t *json, size_t length,
                                  h717_c_checkpoint_cpu *cpu, size_t *cursor);

typedef bool (*h717_c_checkpoint_page_sink)(void *context, uint32_t page,
                                            const uint8_t bytes[4096]);
/* The sink owns any staging required to commit a whole checkpoint atomically. */
bool h717_c_checkpoint_decode_pages(const uint8_t *json, size_t length, uint32_t rom_pages,
                                    uint8_t scratch[4096], h717_c_checkpoint_page_sink sink,
                                    void *context);
size_t h717_c_checkpoint_encode_page(uint8_t out[16399], uint32_t page,
                                     const uint8_t bytes[4096]);

typedef struct {
    const uint8_t *json;
    size_t length;
} h717_c_checkpoint_field;

typedef struct {
    h717_c_checkpoint_cpu cpu;
    h717_c_checkpoint_field peripherals, erase_registers, erase_pending, uart_diagnostic;
    h717_c_checkpoint_field pram, pram_loaded, sram, mailbox, boot_rom, boot_hidden;
    h717_c_checkpoint_field bus_pc, flash_revision, flash_error, pages;
    h717_c_checkpoint_field instructions, stop, buttons, dial, dial_due, wall, shown_enabled;
} h717_c_checkpoint_view;

typedef struct {
    uint64_t flash_revision, instructions, dial_due;
    uint32_t erase_registers[2], erase_span[2], wall[2];
    uint32_t bus_pc, flash_error, stop;
    uint8_t buttons, dial[64], dial_count;
    bool erase_pending, wall_valid, shown_valid, shown_enabled;
    bool pram_loaded, boot_hidden, uart_diagnostic;
} h717_c_checkpoint_metadata;

bool h717_c_checkpoint_decode_metadata(const h717_c_checkpoint_view *view,
                                       h717_c_checkpoint_metadata *metadata);

/* Validate the wire envelope and locate canonical fields without allocating. */
bool h717_c_checkpoint_open(const uint8_t *data, size_t length, h717_c_checkpoint_view *view);
void h717_c_checkpoint_header(uint8_t *out, uint32_t length, uint32_t crc);
size_t h717_c_json_u64(uint8_t *out, uint64_t value);
size_t h717_c_json_encode_bytes(const uint8_t *bytes, size_t length, uint8_t *out);

size_t h717_c_json_decode_bytes(const uint8_t *json, size_t length, uint8_t *out, size_t capacity);

struct H717Machine;

enum {
    H717_C_UART_FIFO = 16,
    H717_C_UART_LINE = 8192,
    H717_C_UART_TX_RING = 16384,
    H717_C_UART_HISTORY = 10000,
    H717_C_UART_JSON_MAX = 4 * (H717_C_UART_FIFO * 2 + H717_C_UART_LINE + H717_C_UART_TX_RING)
                          + 2 * H717_C_UART_HISTORY + 512
};

typedef struct { unsigned head, count; } h717_c_uart_queue;

typedef struct {
    uint8_t dll, dlm;
    uint32_t ier, fcr, lcr, scr, abctrl, fdr, ctrl, hden;
    h717_c_uart_queue tx, rx, host_tx, host_rx;
    uint8_t tx_fifo[H717_C_UART_FIFO], rx_fifo[H717_C_UART_FIFO];
    uint8_t out[H717_C_UART_TX_RING], in[H717_C_UART_LINE];
    uint8_t history[H717_C_UART_HISTORY + 1];
    size_t history_length;
    uint64_t tx_phase, rx_phase, tx_dropped, rx_discarded;
    bool diagnostic, irq_pending, refused;
} h717_c_uart;

bool h717_c_checkpoint_decode_uart(h717_c_checkpoint_field peripherals, h717_c_uart *uart);
size_t h717_c_checkpoint_encode_uart(uint8_t out[H717_C_UART_JSON_MAX], const h717_c_uart *uart);
size_t h717_c_machine_checkpoint_write_uart(const struct H717Machine *machine,
                                            uint8_t out[H717_C_UART_JSON_MAX]);

enum { H717_C_FLASH_TRANSFERS = 200, H717_C_FLASHCTL_JSON_MAX = 10000 };

typedef struct {
    uint32_t offset, memory, length;
    bool to_memory;
} h717_c_flash_transfer;

typedef struct {
    uint32_t ctrl, command, index, response, config, write_value;
    uint32_t dma_mem, dma_len, dma_offset, dma_ctrl;
    uint32_t erase_hi, erase_lo, erase_offset, erase_length;
    bool erase_pending, has_last;
    h717_c_flash_transfer last, transfers[H717_C_FLASH_TRANSFERS];
    unsigned transfer_count;
} h717_c_flashctl;

bool h717_c_checkpoint_decode_flashctl(h717_c_checkpoint_field peripherals,
                                       h717_c_flashctl *flash);
size_t h717_c_checkpoint_encode_flashctl(uint8_t out[H717_C_FLASHCTL_JSON_MAX],
                                         const h717_c_flashctl *flash);
size_t h717_c_machine_checkpoint_write_flashctl(const struct H717Machine *machine,
                                               uint8_t out[H717_C_FLASHCTL_JSON_MAX]);

typedef struct { uint32_t channel, sample; bool converted; } h717_c_sar_state;
typedef struct {
    h717_c_sar_state adc[2];
    uint32_t fuse_words[2], device_key, tic_irq, legacy_pin_data, legacy_dial;
    uint8_t legacy_buttons;
    uint64_t tic_period, tic_cycles;
    bool device_key_valid;
} h717_c_checkpoint_chip;

bool h717_c_checkpoint_decode_chip(h717_c_checkpoint_field peripherals, h717_c_checkpoint_chip *chip);
size_t h717_c_checkpoint_encode_fuses(uint8_t out[128], const h717_c_checkpoint_chip *chip);
size_t h717_c_checkpoint_encode_adc(uint8_t out[192], const h717_c_checkpoint_chip *chip);
size_t h717_c_checkpoint_encode_legacy_gpio(uint8_t out[160], const h717_c_checkpoint_chip *chip);
size_t h717_c_checkpoint_encode_tic(uint8_t out[128], const h717_c_checkpoint_chip *chip);
void h717_c_machine_checkpoint_capture_chip(const struct H717Machine *machine,
                                            h717_c_checkpoint_chip *chip);

enum { H717_C_SPI_WORDS = 1024, H717_C_USB_BYTES = 4096, H717_C_BUS_IO_JSON_MAX = 66048 };

typedef struct {
    uint32_t spi[5], usb[8];
    uint16_t spi_queue[2][H717_C_SPI_WORDS];
    uint8_t usb_queue[4][H717_C_USB_BYTES];
    size_t spi_count[2];
    h717_c_uart_queue usb_count[4];
    uint64_t spi_bytes;
    bool usb_connected;
} h717_c_checkpoint_bus_io;

bool h717_c_checkpoint_decode_bus_io(h717_c_checkpoint_field peripherals,
                                    h717_c_checkpoint_bus_io *io);
size_t h717_c_checkpoint_encode_spi(uint8_t out[H717_C_BUS_IO_JSON_MAX],
                                    const h717_c_checkpoint_bus_io *io);
size_t h717_c_checkpoint_encode_usb(uint8_t out[H717_C_BUS_IO_JSON_MAX],
                                    const h717_c_checkpoint_bus_io *io);
size_t h717_c_machine_checkpoint_write_bus_io(const struct H717Machine *machine,
                                             uint8_t out[H717_C_BUS_IO_JSON_MAX], bool usb);

enum { H717_C_LCD_PIXELS = 128 * 128, H717_C_LCD_JSON_MAX = H717_C_LCD_PIXELS * 6 + 512 };

typedef struct {
    uint64_t frames;
    uint32_t ctrl, fb_base_addr;
    uint16_t columns[2], rows[2], x, y;
    uint8_t command, params[4], param_count, high;
    bool enabled, dirty, high_pending;
} h717_c_lcd_checkpoint;

bool h717_c_checkpoint_display_field(h717_c_checkpoint_field peripherals,
                                      h717_c_checkpoint_field *display);
bool h717_c_checkpoint_decode_display(h717_c_checkpoint_field display,
                                       h717_c_lcd_checkpoint *lcd,
                                       uint16_t pixels[H717_C_LCD_PIXELS]);
size_t h717_c_checkpoint_encode_display(uint8_t out[H717_C_LCD_JSON_MAX],
                                        const h717_c_lcd_checkpoint *lcd,
                                        const uint16_t pixels[H717_C_LCD_PIXELS]);

/* CPU, memory and standard LCD commit for a staged snapshot. */
typedef void (*h717_c_exception_trace_fn)(void *context, uint64_t cycles, uint32_t exception,
                                           uint32_t interrupted_pc, uint32_t vector_pc);
void h717_c_machine_set_exception_trace(struct H717Machine *machine,
                                         h717_c_exception_trace_fn trace, void *context);
void h717_c_machine_set_te_deadline(struct H717Machine *machine, uint64_t cycles);
uint32_t h717_c_crc32_update(uint32_t crc, const uint8_t *data, size_t length);
#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline int h717_c_eval_condition_inline(unsigned cond, uint32_t flags)
{
    unsigned n = flags >> 31, z = (flags >> 30) & 1;
    unsigned c = (flags >> 29) & 1, v = (flags >> 28) & 1;
    int result;
    switch (cond >> 1) {
    case 0: result = z; break;
    case 1: result = c; break;
    case 2: result = n; break;
    case 3: result = v; break;
    case 4: result = c && !z; break;
    case 5: result = n == v; break;
    default: result = !z && n == v; break;
    }
    return result ^ (cond & 1);
}

int h717_c_eval_condition(unsigned condition, uint32_t flags);
uint32_t h717_c_machine_try_aot(struct H717Machine *machine, uint32_t budget);
uint64_t h717_c_machine_blitter_xip_steps(const struct H717Machine *machine);
uint32_t h717_c_machine_try_blitter(struct H717Machine *machine, uint32_t budget);
uint32_t h717_c_machine_try_glacier_2bit(struct H717Machine *machine, uint32_t budget);
uint32_t h717_c_machine_try_glacier_pair(struct H717Machine *machine, uint32_t budget);
uint64_t h717_c_machine_hook_steps(const struct H717Machine *machine);
void h717_c_machine_quiet_metrics(struct H717Machine *machine, bool quiet);
uint64_t h717_c_machine_frame_hash(const struct H717Machine *machine);
bool h717_c_machine_checkpoint_load_core_lcd(struct H717Machine *machine,
                                         const h717_c_checkpoint_view *view);
bool h717_c_machine_checkpoint_load_display(struct H717Machine *machine,
                                            h717_c_checkpoint_field display);
size_t h717_c_machine_checkpoint_write_display(const struct H717Machine *machine,
                                               uint8_t out[H717_C_LCD_JSON_MAX]);

uint32_t h717_c_step_boundary(const h717_c_registers *regs, bool reset,
                              bool halted, bool pending);
bool h717_c_bitband_target(uint32_t addr, uint32_t *target, uint32_t *bit);
/* Evaluate and advance an active Thumb IT block. */
bool h717_c_it_advance(h717_c_registers *regs);
/* Returns zero for encodings handled by another decoder. */
uint32_t h717_c_thumb16_control(h717_c_registers *regs, uint16_t word);
uint32_t h717_c_thumb32_control(h717_c_registers *regs, uint16_t first, uint16_t second);
/* Callback executes one decoded instruction and returns the scalar step result. */
typedef uint32_t (*h717_c_execute)(void *context, uint16_t first, uint16_t second, bool wide);
uint32_t h717_c_execute_fetched(h717_c_registers *regs, uint16_t first, uint16_t second,
                                void *context, h717_c_execute execute);
/* Exclusive storage for one register bank. */
h717_c_registers *h717_c_registers_create(const h717_c_registers *initial);
void h717_c_registers_destroy(h717_c_registers *regs);
/* Direct PRAM fetch. Only writes pair on success. */
bool h717_c_fetch_pram(const uint8_t *data, size_t length, uint32_t pc, uint32_t *pair);
/* Resolve the XIP window for a four-byte instruction fetch. */
bool h717_c_xip_offset(uint32_t pc, uint32_t base, size_t flash_size, size_t *offset);
bool h717_c_rom_cached_fetch(size_t offset, const uint8_t *bytes, const size_t tags[256],
                             bool recent[128], bool two_way, uint32_t *word);
/* Run within one already-resolved flash page. Stops before the next page. */
#if H717_V3
void h717_c_run_xip_chain(h717_c_state *s, const uint8_t page[4096],
                        size_t flash_offset, uint8_t *ram, size_t ram_size,
                        uint32_t max_steps, uint32_t max_cycles);
#endif
void h717_c_run_xip_page(h717_c_state *s, const uint8_t page[4096],
                        size_t flash_offset, uint8_t *ram, size_t ram_size,
                        uint32_t max_steps, uint32_t max_cycles);
typedef bool (*h717_c_rom_reader)(void *context, uint32_t offset, uint8_t *out, size_t length);
bool h717_c_rom_fill(h717_c_rom_reader read, void *context, size_t image_size,
                     uint32_t offset, size_t length, uint32_t crc, uint8_t scratch[4096],
                     uint8_t page[4096], size_t *tag, size_t page_number);
uint32_t h717_c_host_cycle_count(void);
bool h717_c_rom_fill_profiled(h717_c_rom_reader read, void *context, size_t image_size,
                              uint32_t offset, size_t length, uint32_t crc, uint8_t scratch[4096],
                              uint8_t page[4096], size_t *tag, size_t page_number,
                              uint32_t *read_cycles, uint32_t *decode_cycles, uint32_t *crc_cycles);

typedef struct {
    uint32_t osc_ctrl, pinctrl, clk_ctrl;
} h717_c_sysctrl;
uint32_t h717_c_sysctrl_read(const h717_c_sysctrl *state, uint32_t offset);
void h717_c_sysctrl_write(h717_c_sysctrl *state, bool *boot_rom_hidden,
                          uint32_t offset, uint32_t value);
typedef struct { uint32_t ctrl, config, source, destination, reserved, count; } h717_c_dma_channel;
typedef struct {
    h717_c_dma_channel channels[2];
    uint32_t status, command;
    bool irq;
} h717_c_dma;
enum { H717_C_SNSYS_REGS = 256 };
typedef struct { uint32_t key, value; } h717_c_checkpoint_reg;

typedef struct {
    uint32_t inputs, regs[5], periodic_pin;
    uint64_t cycles, half_period;
    bool periodic;
} h717_c_checkpoint_gpio;

typedef struct {
    h717_c_checkpoint_reg snsys[H717_C_SNSYS_REGS];
    unsigned snsys_count;
    uint32_t rtc_seconds, pmu[6], crc[8];
    uint32_t battery_ctrl, battery_cmd, battery_sample;
    uint64_t rtc_remainder, battery_cycles, checksum_calculations;
    bool pll_locked, wake_requested, power_down, pmu_sleep, battery_running, battery_irq;
    h717_c_checkpoint_gpio ports[3];
    h717_c_dma dma;
} h717_c_checkpoint_devices;

void h717_c_machine_checkpoint_capture_devices(const struct H717Machine *machine,
                                               h717_c_checkpoint_devices *devices);
bool h717_c_checkpoint_decode_devices(h717_c_checkpoint_field peripherals,
                                      h717_c_checkpoint_devices *devices);

enum { H717_C_SNSYS_JSON_MAX = H717_C_SNSYS_REGS * 24 + 192 };

size_t h717_c_checkpoint_encode_snsys(uint8_t out[H717_C_SNSYS_JSON_MAX],
                                     const h717_c_checkpoint_devices *devices);
size_t h717_c_checkpoint_encode_gpio(uint8_t out[320], const h717_c_checkpoint_gpio *port);
size_t h717_c_checkpoint_encode_pmu(uint8_t out[256],
                                   const h717_c_checkpoint_devices *devices);

size_t h717_c_checkpoint_encode_dma(uint8_t out[512], const h717_c_dma *dma);
size_t h717_c_checkpoint_encode_crc(uint8_t out[320], const h717_c_checkpoint_devices *devices);
size_t h717_c_checkpoint_encode_battery(uint8_t out[256], const h717_c_checkpoint_devices *devices);

uint32_t h717_c_dma_read(const h717_c_dma *dma, uint32_t offset);
/* Returns channel + 1 if this write starts a transfer. */
uint32_t h717_c_dma_write(h717_c_dma *dma, uint32_t offset, uint32_t value);
typedef struct {
    uint8_t *pram, *sram, *mailbox;
    size_t pram_size, sram_size, mailbox_size;
    uint64_t *pram_generation;
} h717_c_ram_bus;

bool h717_c_bus_ram_read(const h717_c_ram_bus *bus, uint32_t address,
                         unsigned width, uint32_t *value);
bool h717_c_bus_ram_write(const h717_c_ram_bus *bus, uint32_t address,
                          unsigned width, uint32_t value);

typedef struct {
    const uint8_t *boot_rom, *flash;
    size_t boot_rom_size, flash_size;
    uint32_t flash_base;
    bool boot_rom_hidden;
    uint32_t *xip_ctrl, *xip_base;
} h717_c_dma_io;

bool h717_c_dma_run(h717_c_dma *dma, uint32_t channel, const h717_c_ram_bus *bus,
                    const h717_c_dma_io *io, uint16_t *pixels, size_t pixel_count,
                    bool *dirty, uint64_t *frames);
uint32_t h717_c_finish_dma_cycles(uint64_t *total, uint32_t *pending_cycles,
                                  uint32_t cycles, uint32_t grain, h717_c_dma *dma,
                                  uint32_t irq_pending[8], bool *irq_ready);
bool h717_c_nvic_tick(uint32_t *csr, uint32_t *cvr, uint32_t rvr, uint32_t cycles,
                      bool *systick_pending, bool *irq_ready);
uint32_t h717_c_nvic_poll(const uint32_t enabled[8], const uint32_t pending[8],
                          bool *systick_pending, bool *irq_ready);
void h717_c_nvic_request(uint32_t pending[8], bool *irq_ready, uint32_t irq);
void h717_c_nvic_ack(uint32_t pending[8], uint32_t irq);
bool h717_c_enter_exception_ram(h717_c_registers *regs, const h717_c_ram_bus *bus,
                                uint32_t vtor, uint32_t exception, uint32_t pending[8]);
bool h717_c_return_exception_ram(h717_c_registers *regs, const h717_c_ram_bus *bus);
bool h717_c_rtc_advance(uint32_t *seconds, uint64_t *remainder, uint32_t elapsed,
                        uint32_t alarm);
uint32_t h717_c_thumb16_memory(const h717_c_registers *regs, uint16_t word,
                              uint32_t *address, uint32_t *reg);
uint32_t h717_c_nvic_read(uint32_t addr, const uint32_t *system,
                         const uint32_t *enabled, const uint32_t *pending);
uint32_t h717_c_nvic_write(uint32_t addr, uint32_t value, uint32_t *system,
                          uint32_t *enabled, uint32_t *pending);
uint32_t h717_c_xip_read(uint32_t offset, uint32_t ctrl, uint32_t base);
void h717_c_xip_write(uint32_t offset, uint32_t value, uint32_t *ctrl, uint32_t *base);
typedef struct {
    uint32_t count, reload, control, watchdog_count;
    bool watchdog_enabled;
    uint32_t buzzer_regs[16];
} h717_c_timers;

typedef struct {
    h717_c_sysctrl sys;
    h717_c_timers timers;
    uint32_t xip_ctrl, xip_base;
} h717_c_checkpoint_timing;

bool h717_c_checkpoint_decode_timing(h717_c_checkpoint_field peripherals,
                                     h717_c_checkpoint_timing *timing);

uint32_t h717_c_timer_read(const h717_c_timers *timers, uint32_t offset);
void h717_c_timer_write(h717_c_timers *timers, uint32_t offset, uint32_t value);
bool h717_c_timer_tick(h717_c_timers *timers, uint32_t cycles);
uint32_t h717_c_gpio_buttons_read(uint32_t offset, uint32_t pressed, uint32_t dial);
uint32_t h717_c_gpio_buttons_write(uint32_t offset, uint32_t value, uint32_t dial);
uint32_t h717_c_gpio_read(uint32_t offset, uint32_t inputs, const uint32_t *regs);
void h717_c_gpio_write(uint32_t offset, uint32_t value, uint32_t *regs);
uint32_t h717_c_pmu_read(uint32_t offset, const uint32_t *regs);
uint32_t h717_c_pmu_write(uint32_t offset, uint32_t value, uint32_t *regs);
void h717_c_save_header(uint8_t *header, uint32_t identity, uint32_t seconds,
                        uint32_t registers, uint32_t pages, uint32_t length);
uint32_t h717_c_save_validate(const uint8_t *bytes, size_t length,
                             uint32_t identity, uint32_t checksum);
void h717_c_save_register_write(uint8_t *record, uint32_t key, uint32_t value);
void h717_c_save_page_write(uint8_t *record, uint32_t page, const uint8_t *bytes);
uint32_t h717_c_adc_read(uint32_t offset, uint32_t channel, uint32_t ready, uint32_t value);
uint32_t h717_c_adc_write(uint32_t offset, uint32_t value, uint32_t *channel);
uint32_t h717_c_buzzer_read(uint32_t *regs, uint32_t offset);
void h717_c_buzzer_write(uint32_t *regs, uint32_t offset, uint32_t value);
#endif
