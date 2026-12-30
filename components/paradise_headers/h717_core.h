#ifndef H717_CORE_H
#define H717_CORE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct H717Machine H717Machine;
typedef bool (*H717Read)(void *context, uint32_t offset, uint8_t *out, size_t length);
typedef struct {
    uint64_t cycles, instructions, recompiled_instructions;
    uint32_t pc, frames, baud, sleeping, error;
} H717Stats;
/* All calls on a machine must run on its owning task, never concurrently.
 * Reader/context remain valid until destroy. Memory buffers must be valid for
 * their documented length and must not overlap machine-owned memory. */
H717Machine *h717_create_reader(H717Read read, void *context, size_t image_length);
bool h717_glacier_4bit_ab(H717Machine *machine, bool enable);
uint64_t h717_glacier_4bit_pairs(const H717Machine *machine);
bool h717_lab_metrics(const H717Machine *machine, uint32_t out[7]);
void h717_renderer_stats(const H717Machine *machine, uint64_t out[5]);
uint32_t h717_glacier_te_setup(H717Machine *machine, bool enable, bool use_cache);
bool h717_glacier_rom_ab(H717Machine *machine, bool enable);
bool h717_glacier_dispatch_ab(H717Machine *machine, bool enable);
bool h717_glacier_exec_ab(H717Machine *machine, bool enable);
bool h717_glacier_palette_ab(H717Machine *machine, bool variant);
uint64_t h717_glacier_palette_pairs(const H717Machine *machine);
bool h717_glacier_exec_bench_available(void);
uint64_t h717_native_thumb_stat(const H717Machine *machine, size_t index);
bool h717_glacier_te_ab(H717Machine *machine, bool enable);
bool h717_te_setup_cache_requested(void);
bool h717_te_setup_bench_available(void);
bool h717_glacier_te_filter(H717Machine *machine, bool enable);
uint64_t h717_glacier_te_steps(const H717Machine *machine);
uint64_t h717_countdown_calls(const H717Machine *machine);
uint64_t h717_countdown_skipped(const H717Machine *machine);
void h717_bench_disable_countdown(H717Machine *machine);
bool h717_bench_available(void);
void h717_bench_cost_enable(bool enable);
uint32_t h717_bench_loop_take(size_t index);
uint32_t h717_bench_flash_counter(size_t index);
uint32_t h717_bench_peak_flash_take(size_t index);
uint64_t h717_bench_interp_max_take(void);
uint64_t h717_bench_cost_take(size_t kind);
void h717_cost_enable(bool enable);
uint32_t h717_cost_counter(size_t index);
void h717_play_ccount_enable(bool enable);
uint64_t h717_play_ccount_take(size_t section);
bool h717_play_timing_available(void);
bool h717_glacier_ab(H717Machine *machine, bool enable);
uint64_t h717_glacier_hle_steps(const H717Machine *machine);
bool h717_glacier_renderer_verified_ab(H717Machine *machine, bool enable);
uint64_t h717_glacier_renderer_verified_steps(const H717Machine *machine);
bool h717_rom_cache_ab(H717Machine *machine, bool enable);
bool h717_glacier_recomp(H717Machine *machine, bool enable);
bool h717_glacier_hot_aot(H717Machine *machine, bool enable);
bool h717_glacier_hot_aot_available(void);
void h717_recomp_profile(H717Machine *machine, uint64_t *out);
uint64_t h717_aot_cost_take(size_t slot);
void h717_aot_pc_take(size_t slot, uint32_t out[4]);
bool h717_glacier_blitter_ab(H717Machine *machine, bool enable);
uint64_t h717_glacier_blitter_board_steps(const H717Machine *machine, size_t index);
bool h717_glacier_blitter_bench_available(void);
bool h717_glacier_driver_gate_ab(H717Machine *machine, bool enable);
bool h717_glacier_hook_filter_ab(H717Machine *machine, bool enable);
bool h717_hook_bench_available(void);
bool h717_hook_play_requested(void);
bool h717_hook_autostart_requested(void);
bool h717_pram_window_ab(H717Machine *machine, bool enable);
unsigned h717_pram_window_dispatches(const H717Machine *machine);
void h717_destroy(H717Machine *machine);
int h717_step(H717Machine *machine, uint32_t instructions);
void h717_buttons(H717Machine *machine, uint8_t mask); /* A B C wheel bits 0..3 */
void h717_dial(H717Machine *machine, int32_t delta);
bool h717_frame(H717Machine *machine, uint16_t *rgb565_128x128);
/* Read-only presentation hint. Does not consume dirty state or change guest timing. */
/* Current display transfer and visibility, for the launcher only. */
unsigned h717_display_progress(const H717Machine *machine);
bool h717_frame_due(const H717Machine *machine, uint32_t last_frame, uint64_t elapsed_us);
size_t h717_uart_rx(H717Machine *machine, const uint8_t *bytes, size_t length);
size_t h717_uart_tx(H717Machine *machine, uint8_t *bytes, size_t capacity);
#ifdef ESP_PLATFORM
void h717_log_execution(const H717Machine *machine);
#endif
void h717_stats(H717Machine *machine, H717Stats *stats);
/* Optional Glacier AOT blocks; disabled by default and guarded by ROM/PRAM. */
bool h717_glacier_recomp(H717Machine *machine, bool enable);
/* Seconds since this host boot; supplies battery-backed RTC during guest sleep.
 * First call establishes a baseline; call periodically with monotonic seconds. */
void h717_clock(H717Machine *machine, uint32_t seconds);
uint32_t h717_audio_frequency(H717Machine *machine, bool jade_forest);
void h717_clock_rebase(H717Machine *machine);
/* Save contains changed flash pages and battery RTC, not a CPU snapshot.
 * Query required bytes with out=NULL,capacity=0. Buffer too small returns 0.
 * Restore BEFORE executing the guest; CRC/ROM mismatch returns false. */
size_t h717_save(H717Machine *machine, uint8_t *out, size_t capacity);
bool h717_restore_save(H717Machine *machine, const uint8_t *data, size_t length);
typedef bool (*H717CheckpointWrite)(void *context, const uint8_t *data, size_t length);
bool h717_checkpoint_write(const H717Machine *machine, H717CheckpointWrite write, void *context);
bool h717_checkpoint_restore(H717Machine *machine, const uint8_t *data, size_t length);

#ifdef __cplusplus
}
#endif
#endif
