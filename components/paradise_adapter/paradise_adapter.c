#include "paradise_adapter.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "paradise_core";
static bool creating_machine;

typedef struct {
    H717Machine *(*create_reader)(H717Read, void *, size_t);
    void (*destroy)(H717Machine *);
    int (*step)(H717Machine *, uint32_t);
    void (*buttons)(H717Machine *, uint8_t);
    void (*dial)(H717Machine *, int32_t);
    bool (*frame)(H717Machine *, uint16_t *);
    size_t (*uart_rx)(H717Machine *, const uint8_t *, size_t);
    size_t (*uart_tx)(H717Machine *, uint8_t *, size_t);
    void (*stats)(H717Machine *, H717Stats *);
    void (*clock)(H717Machine *, uint32_t);
    size_t (*save)(H717Machine *, uint8_t *, size_t);
    bool (*restore_save)(H717Machine *, const uint8_t *, size_t);
} H717ApiRefs;

/* Volatile pointers keep every public ABI entry visible to the linker until
 * the task/menu wiring calls them; the smoke check reads but never invokes a
 * function with an invalid machine handle. */
static volatile H717ApiRefs g_h717_api = {
    .create_reader = h717_create_reader,
    .destroy = h717_destroy,
    .step = h717_step,
    .buttons = h717_buttons,
    .dial = h717_dial,
    .frame = h717_frame,
    .uart_rx = h717_uart_rx,
    .uart_tx = h717_uart_tx,
    .stats = h717_stats,
    .clock = h717_clock,
    .save = h717_save,
    .restore_save = h717_restore_save,
};

/* The Xtensa no_std build delegates Rust alloc/dealloc/panic to this C ABI.
 * Keep small guest state internal when there is headroom; place large caches
 * in PSRAM and fall back to the other heap if the preferred region is full. */
void *h717_alloc(size_t size, size_t alignment)
{
    if (alignment < sizeof(void *)) {
        alignment = sizeof(void *);
    }
    if ((alignment & (alignment - 1u)) != 0u || size > SIZE_MAX - (alignment - 1u)) {
        return NULL;
    }

    size = (size + alignment - 1u) & ~(alignment - 1u);
    if (size == 0) {
        size = alignment;
    }
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const bool prefer_internal = creating_machine &&
        (size <= 8u * 1024u || size == 64u * 1024u) &&
        heap_caps_get_free_size(internal) >= size + 64u * 1024u;
    uint32_t preferred = prefer_internal ? internal : external;
    void *memory = heap_caps_aligned_alloc(alignment, size, preferred);
    if (memory == NULL) {
        memory = heap_caps_aligned_alloc(alignment, size,
                                         prefer_internal ? external : internal);
    }
    return memory;
}

void h717_free(void *memory, size_t size, size_t alignment)
{
    (void)size;
    (void)alignment;
    heap_caps_free(memory);
}

void h717_panic(void)
{
    ESP_LOGE(TAG, "Capybara H717 Rust core panicked; aborting firmware task");
    abort();
}

bool paradise_adapter_core_link_smoke(void)
{
    /* Capybara's current ABI defines destroying a null handle as a no-op.
     * This pulls the adapter object and Rust ABI archive into the firmware ELF. */
    h717_destroy(NULL);
    return g_h717_api.create_reader != NULL && g_h717_api.destroy != NULL &&
           g_h717_api.step != NULL && g_h717_api.buttons != NULL &&
           g_h717_api.dial != NULL && g_h717_api.frame != NULL &&
           g_h717_api.uart_rx != NULL && g_h717_api.uart_tx != NULL &&
           g_h717_api.stats != NULL && g_h717_api.clock != NULL &&
           g_h717_api.save != NULL && g_h717_api.restore_save != NULL;
}

bool paradise_adapter_create(ParadiseAdapter *adapter, H717Read reader,
                             void *reader_context, size_t image_length)
{
    if (adapter == NULL || reader == NULL || image_length == 0) {
        return false;
    }

    memset(adapter, 0, sizeof(*adapter));
    creating_machine = true;
    H717Machine *machine = h717_create_reader(reader, reader_context, image_length);
    creating_machine = false;
    if (machine == NULL) {
        return false;
    }

    adapter->machine = machine;
    adapter->reader = reader;
    adapter->reader_context = reader_context;
    return true;
}

void paradise_adapter_destroy(ParadiseAdapter *adapter)
{
    if (adapter == NULL) {
        return;
    }
    if (adapter->machine != NULL) {
        h717_destroy(adapter->machine);
    }
    memset(adapter, 0, sizeof(*adapter));
}

int paradise_adapter_step(ParadiseAdapter *adapter, uint32_t instruction_budget)
{
    return (adapter != NULL && adapter->machine != NULL)
               ? h717_step(adapter->machine, instruction_budget)
               : -1;
}

void paradise_adapter_buttons(ParadiseAdapter *adapter, uint8_t mask)
{
    if (adapter != NULL && adapter->machine != NULL) {
        h717_buttons(adapter->machine, mask);
    }
}

void paradise_adapter_dial(ParadiseAdapter *adapter, int32_t delta)
{
    if (adapter != NULL && adapter->machine != NULL) {
        h717_dial(adapter->machine, delta);
    }
}

bool paradise_adapter_frame(ParadiseAdapter *adapter, uint16_t *rgb565_128x128)
{
    return adapter != NULL && adapter->machine != NULL && rgb565_128x128 != NULL &&
           h717_frame(adapter->machine, rgb565_128x128);
}

size_t paradise_adapter_uart_rx(ParadiseAdapter *adapter, const uint8_t *bytes,
                                size_t length)
{
    if (adapter == NULL || adapter->machine == NULL || (length != 0 && bytes == NULL)) {
        return 0;
    }
    return h717_uart_rx(adapter->machine, bytes, length);
}

size_t paradise_adapter_uart_tx(ParadiseAdapter *adapter, uint8_t *bytes,
                                size_t capacity)
{
    if (adapter == NULL || adapter->machine == NULL || (capacity != 0 && bytes == NULL)) {
        return 0;
    }
    return h717_uart_tx(adapter->machine, bytes, capacity);
}

bool paradise_adapter_stats(ParadiseAdapter *adapter, H717Stats *stats)
{
    if (adapter == NULL || adapter->machine == NULL || stats == NULL) {
        return false;
    }
    h717_stats(adapter->machine, stats);
    return true;
}

void paradise_adapter_clock(ParadiseAdapter *adapter, uint32_t monotonic_seconds)
{
    if (adapter != NULL && adapter->machine != NULL) {
        h717_clock(adapter->machine, monotonic_seconds);
    }
}

size_t paradise_adapter_save(ParadiseAdapter *adapter, uint8_t *out, size_t capacity)
{
    return (adapter != NULL && adapter->machine != NULL)
               ? h717_save(adapter->machine, out, capacity)
               : 0;
}

bool paradise_adapter_restore_save(ParadiseAdapter *adapter, const uint8_t *data,
                                   size_t length)
{
    return adapter != NULL && adapter->machine != NULL &&
           h717_restore_save(adapter->machine, data, length);
}
