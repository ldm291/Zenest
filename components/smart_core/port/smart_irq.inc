/* SPDX-License-Identifier: GPL-2.0-or-later */
#if SMART_REGION && SMART_TIMER
/* Timer ISR, including masked nested IRQs. No guest writes to the code map are
 * possible within these fragments. Inspect the live words on each entry,
 * including a chained target. No speculative bus access, cached signature
 * or folded interrupt acknowledgement. The normal loop handles partial
 * fragments, new code, hooks, FIQ and takeable nested interrupts. */
static UNSP_HOT __attribute__((noinline)) unsigned
sm_irq_region(UnspCore *c, uint32_t pc, unsigned left, uint64_t limit)
{
    /* A nesting enable bit alone does not imply preemption. None of
     * the accepted MMIO words can change sirq, priority or enables.
     * The scheduler re-evaluates lines at the next deadline. */
    if (c->fiq || (c->sirq && unsp_irq_takeable(c)) ||
        (c->hook && c->hookhi[0x90])) return 0;
    const uint16_t *page=fl_tbl[0];
    if (!page) return 0;
    unsigned n=0;
    while (n<left && c->cycles<limit && !c->stop) {
        if (pc-0x9095u>0x43u) break;
        const uint16_t *p=page+(pc-0x9000);
        if (pc==0x9095 && p[0]==0xd288 && c->r[U_SP]<RAM_FAST_N) {
            PCR=++pc;
            c->cycles+=6;
            push(c,c->r[U_R1],U_SP);
            ++n;
        } else if (pc==0x90d8 && p[0]==0x9088 && p[1]==0x9a98 &&
                   left-n>=2 && limit-c->cycles>6 && c->r[U_SP]<RAM_FAST_N-4) {
            /* POP R1 and RETI. An IRQ is never taken on RETI itself. */
            c->r[U_R1]=pop(c,U_SP);
            if (c->ine) set_fr(c,pop(c,U_SP));
            SR=pop(c,U_SP);
            PCR=pop(c,U_SP);
            c->irq=0;
            c->cycles+=14;
            return n+2;
        } else if (p[0]==0x9311 && left-n>=3 && limit-c->cycles>11) {
            if (pc==0x90a2 || pc==0x90af || pc==0x90bc || pc==0x90c2) {
                unsigned a=pc==0x90a2?0x7a00:pc==0x90af?0x7a08:pc==0x90bc?0x7a10:0x7a18;
                if (p[1]!=a || p[2]!=0xa309 || p[3]!=0x8000 ||
                    p[4]!=0xd319 || p[5]!=a) break;
                /* LOAD, OR, STORE. The flags from LOAD are dead before
                 * STORE. Keep PC and cycle stamps at both MMIO calls. */
                PCR=pc+2;
                c->cycles+=7;
                uint16_t v=rd16(c,a)|0x8000;
                c->r[U_R1]=v;
                update_nz(c,v);
                pc+=6;
                PCR=pc;
                c->cycles+=11;
                wr16(c,a,v);
            } else {
                if (!sm_status_words(c,pc,p)) break;
                pc=PCR;
            }
            n+=3;
        } else break;
    }
    return n;
}
#endif
