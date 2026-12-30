/* SPDX-License-Identifier: GPL-2.0-or-later
 * Smart u'nSP 2.0. Keep the uncommon decoders out of the instruction
 * loop. All use the same CPU, bus callbacks and cycle rules as before.
 * Only the ESP Smart machine includes this, without TR or FAST. */
#if SMART_DIFFERENTIAL
static unsigned sm_executor;
void smart_executor_select(unsigned mode) { sm_executor=mode; }
#endif

static __attribute__((noinline)) void sm_cold_op(UnspCore *c, uint16_t op)
{
    if ((op>>12)==15) execute_fxxx(c,op);
    else if ((op>>12)==14) execute_exxx(c,op);
    else execute_remaining(c,op);
}

#if SMART_TIMER
/* Only the timer/status reads at the start of these IRQ tests are
 * side-effect free. The following call/acknowledgement/RETI are separate.
 * A descriptor can never survive a guest flash write or restore. */
static inline __attribute__((always_inline)) int sm_status_words(UnspCore *c,uint32_t pc,const uint16_t *p)
{
#if SMART_DIFFERENTIAL
    if(sm_executor!=2) return 0;
#endif
    if(pc!=0x9096 && pc!=0x909b && pc!=0x90a8 && pc!=0x90b5 && pc!=0x90c8) return 0;
    uint16_t a=p[1], branch=p[4];
    if(p[2]!=0xc309 || (branch&0xffc0)!=0x5e00 ||
       (a!=0x78a2 && a!=0x7a00 && a!=0x7a08 && a!=0x7a10 && a!=0x7b85)) return 0;
    PCR=pc+2;
    c->cycles+=7;
    uint16_t v=rd16(c,a);
    c->r[U_R1]=v;
    uint16_t test=v&p[3];
    update_nz(c,test);
    PCR=pc+5+(test?0:(branch&63));
    c->cycles+=4+(test?2:4);
    return 1;
}
static __attribute__((noinline)) int sm_status_test(UnspCore *c,uint32_t pc)
{
    if (pc-0x9096u>0x32u) return 0;
    if((c->hook && c->hookhi[0x90] &&
        (c->hookmask[(pc+2)&255] || c->hookmask[(pc+4)&255])) ||
       (c->sirq && unsp_irq_takeable(c))) return 0;
    /* The opcode was already fetched. Only use that live, mapped page. */
    const uint16_t *p=fl_tbl[0];
    if(!p) return 0;
    p+=pc-0x9000;
    return sm_status_words(c,pc,p);
}
#endif

#include "smart_irq.inc"
#if SMART_LEAF
#include "smart_leaf.inc"
#endif

#if SMART_V4
#include "smart_v4_generated.inc"
#endif
#if SMART_V4_PROBE
static unsigned v4_mode, v4_native, v4_calls, v4_declines, v4_tree, v4_window_ins;
#define V4_COUNT(x) do { x; } while (0)
#else
#define V4_COUNT(x) ((void)0)
#endif

#if SMART_V4_WINDOW
#include "smart_window.inc"
#endif

/* Keep one code-page mapping local to this slice. A Smart flash page
 * never moves until session close. Guest writes update the same page.
 * Load every word live. RAM and MMIO keep using the ordinary bus. */
typedef struct {
    uint32_t base;
    const uint16_t *words;
} SmartFetch;
static inline __attribute__((always_inline)) uint16_t sm_fetch(UnspCore *c,SmartFetch *f,uint32_t pc)
{
    if(pc-f->base<2048u) return f->words[pc-f->base];
    if(pc<0x9000) return rd16(c,pc);
    const uint32_t page=(pc-0x9000u)>>11;
    const uint16_t *live=fl_tbl[page];
    if(!live) return rd16(c,pc);
    f->base=pc&~2047u;
    f->words=live;
    return live[pc&2047u];
}
static inline __attribute__((always_inline)) void sm_advance(UnspCore *c,uint32_t pc)
{
    PCR=(pc+1)&0xffffu;
    if(__builtin_expect(!PCR,0)) SR=(SR&0xffc0u)|(((pc+1)>>16)&63u);
}

static UNSP_HOT __attribute__((noinline)) uint64_t sm_execute(UnspCore *c,uint32_t count,uint64_t limit)
{
#if !SMART_V4_WINDOW
    SmartFetch fetch={0x400000u,NULL};
#endif
    uint32_t n=0;
    c->limit=limit; c->stop=0;
    while(n<count && c->cycles<limit && !c->stop) {
        uint32_t pc=((SR&63u)<<16)|(PCR&0xffffu);
        if(__builtin_expect(c->hookmask[pc&255]!=0,0) &&
           c->hookhi[((pc>>8)^(pc>>16))&255] && c->hook && c->hook(c,pc)) {
            ++n;
            continue;
        }
#if SMART_V4
        if (__builtin_expect(pc==0xffa6,0)
#if SMART_V4_PROBE
            && v4_mode==4
#endif
        ) {
            unsigned done=sm_v4_call(c,count-n,limit);
            V4_COUNT(++v4_calls);
            if (done) {
                V4_COUNT(v4_native+=done; ++v4_tree);
                n+=done;
                continue;
            }
            V4_COUNT(++v4_declines);
        }
#endif
#if SMART_LEAF
        if (__builtin_expect(pc==0x1ffed,0)
#if SMART_V4_PROBE
            && v4_mode>=3
#endif
        ) {
            unsigned retired=sm_mul_leaf(c,count-n,limit);
            if (retired) { V4_COUNT(v4_native+=retired); n+=retired; continue; }
        }
#endif
#if SMART_V4_WINDOW
        /* The page is valid until we leave the CPU for a bus operation,
         * a hook or an event. Look it up again at every such boundary. */
        const uint16_t *page=pc>=0x9000 ? fl_tbl[(pc-0x9000u)>>11] : NULL;
        const uint32_t region=pc>>8;
        if (page && region!=0x90 && region!=0xff && region!=0x1ff &&
            !(c->hook && c->hookhi[(region^(region>>8))&255]) &&
            !(c->sirq && unsp_irq_takeable(c))) {
            unsigned done=sm_window(c,page,pc,count-n,limit);
            V4_COUNT(v4_window_ins+=done);
            if (done) {
                n+=done;
                if (n==count || c->cycles>=limit) break;
                /* A crossing can enter an AOT function or a hook. Within
                 * this region the exit instruction goes straight to V2. */
                pc=LPC(c);
                if ((pc>>8)!=region) continue;
            }
        }
        uint16_t op=page ? page[pc&2047u] : rd16(c,pc);
#else
        uint16_t op=sm_fetch(c,&fetch,pc);
#endif
#if SMART_REGION && SMART_TIMER
        if (pc-0x9095u<=0x43u && (op==0xd288 || op==0x9311 || op==0x9088)
#if SS_TEST
            && (ss_mode&1)
#endif
        ) {
            unsigned done=sm_irq_region(c,pc,count-n,limit);
            if (done) { V4_COUNT(v4_native+=done); n+=done; continue; }
        }
#endif
#if SMART_TIMER
        /* At +11 the branch may not start. It may retire past limit
         * only if its start precedes limit, exactly as in unsp_run_lim. */
        if(op==0x9311 && count-n>=3 && limit-c->cycles>11 && sm_status_test(c,pc)) {
            n+=3;
            continue;
        }
#endif
        sm_advance(c,pc);
        unsigned group=op>>12;
        if(group!=15 && (op&0x0f80)==0x0e00) execute_jumps(c,op);
        else if(group<14 && fast_rem_ok(op)) fast_rem(c,op);
        else sm_cold_op(c,op);
        ++n;
        /* During a non-nested IRQ the same line often stays asserted.
         * Only a FIQ can enter then. Keep the normal RETI boundary. */
        if(c->sirq && (c->enable_irq|c->enable_fiq) && op!=0x9a98 &&
           (!c->irq || c->ine || (c->sirq&1u))) check_irqs(c);
    }
    c->instr+=n;
    unsp_n_interp+=n;
    return n;
}
