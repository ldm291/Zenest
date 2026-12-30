/* SPDX-License-Identifier: GPL-3.0-only
 * Diagnostic only. End the sample before touching the PSRAM histogram.
 * Includes the transition to the next dispatch and any intervening native.
 * The sentinel for leaving fast_run is not an instruction-page crossing. */
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
typedef struct { uint32_t from, to, n, cc, cross, wide, phase; } PxEdge;
static PxEdge *px_edges;
static uint32_t px_from, px_wide, px_phase, px_lost;
void pix_sample_phase(unsigned phase)
{
    if (!px_edges) px_edges=heap_caps_calloc(8192,sizeof(PxEdge),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    px_phase=phase;
}
static void px_record(uint32_t pc,uint32_t cc)
{
    if (!px_edges) { ++px_lost; return; }
    uint32_t a=px_from,b=pc&~31u;
    unsigned slot=((a*2654435761u)^(b*2246822519u)^(px_phase*3266489917u))>>19;
    for (unsigned j=0;j<32;j++,slot=(slot+1)&8191) {
        PxEdge *e=px_edges+slot;
        if (!e->n) {e->from=a;e->to=b;e->phase=px_phase;}
        if (e->from!=a || e->to!=b || e->phase!=px_phase) continue;
        e->n++; e->cc+=cc; e->wide+=px_wide;
        e->cross+=pc!=UINT32_MAX && (pc>>12)!=(px_from>>12);
        return;
    }
    ++px_lost;
}
static void px_report_edges(void)
{
    printf("PXLOST n=%u\n",px_lost);
    if (!px_edges) return;
    for (int i=0;i<8192;i++) {
        if ((i&127)==0) vTaskDelay(1);
        PxEdge e=px_edges[i];
        if(e.n) printf("PED %u %08x %08x %u %u %u %u\n",e.phase,e.from,e.to,e.n,e.cc,e.wide,e.cross);
    }
    heap_caps_free(px_edges); px_edges=NULL; px_lost=0;
}
