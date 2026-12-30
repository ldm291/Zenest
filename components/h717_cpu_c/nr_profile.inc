/* Diagnostic only. Sample complete dispatches before updating the histogram. */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
typedef struct { uint32_t pc,start; } NrSample;
typedef struct {
    uint32_t pc,kind,n,ins;
    uint64_t total,window,bus;
} NrRow;
static NrRow *nr_rows;
static unsigned nr_seq,nr_lost;
bool nr_begin(void)
{
    nr_seq=nr_lost=0;
    nr_rows=heap_caps_calloc(8192,sizeof(NrRow),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    return nr_rows!=NULL;
}
static void nr_record(NrSample s,unsigned kind,unsigned steps,uint32_t window,uint32_t bus)
{
    if(!s.start) return;
    uint32_t elapsed=h717_c_host_cycle_count()-s.start;
    unsigned pos=((s.pc^kind)*2654435761u)>>19;
    for(unsigned i=0;i<64;i++,pos=(pos+1)&8191) {
        NrRow *row=nr_rows+pos;
        if(row->n && (row->pc!=s.pc || row->kind!=kind)) continue;
        row->pc=s.pc;
        row->kind=kind;
        row->n++;
        row->ins+=steps;
        row->total+=elapsed;
        row->window+=window;
        row->bus+=bus;
        return;
    }
    nr_lost++;
}
void nr_finish(void)
{
    for(unsigned i=0;i<8192;i++) {
        if(!(i&63)) vTaskDelay(1);
        NrRow r=nr_rows[i];
        if(r.n) printf("NRPC %08x %u %u %u %llu %llu %llu\n",r.pc,r.kind,r.n,r.ins,r.total,r.window,r.bus);
    }
    printf("NRLOST %u\n",nr_lost);
    heap_caps_free(nr_rows);
    nr_rows=NULL;
}
