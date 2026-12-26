#ifndef TAMAFUSION_PARADISE_ADAPTER_H
#define TAMAFUSION_PARADISE_ADAPTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "h717_core.h"

typedef struct {
    H717Machine *machine;
    H717Read reader;
    void *reader_context;
} ParadiseAdapter;

/* Reader/context are borrowed and must outlive paradise_adapter_destroy().
 * All operations on one adapter must stay on its owning task. */
bool paradise_adapter_create(ParadiseAdapter *adapter, H717Read reader,
                             void *reader_context, size_t image_length);
bool paradise_adapter_core_link_smoke(void);
void paradise_adapter_destroy(ParadiseAdapter *adapter);
int paradise_adapter_step(ParadiseAdapter *adapter, uint32_t instruction_budget);
void paradise_adapter_buttons(ParadiseAdapter *adapter, uint8_t mask);
void paradise_adapter_dial(ParadiseAdapter *adapter, int32_t delta);
bool paradise_adapter_frame(ParadiseAdapter *adapter, uint16_t *rgb565_128x128);
size_t paradise_adapter_uart_rx(ParadiseAdapter *adapter, const uint8_t *bytes,
                                size_t length);
size_t paradise_adapter_uart_tx(ParadiseAdapter *adapter, uint8_t *bytes,
                                size_t capacity);
bool paradise_adapter_stats(ParadiseAdapter *adapter, H717Stats *stats);
void paradise_adapter_clock(ParadiseAdapter *adapter, uint32_t monotonic_seconds);
size_t paradise_adapter_save(ParadiseAdapter *adapter, uint8_t *out, size_t capacity);
bool paradise_adapter_restore_save(ParadiseAdapter *adapter, const uint8_t *data,
                                   size_t length);

#endif
