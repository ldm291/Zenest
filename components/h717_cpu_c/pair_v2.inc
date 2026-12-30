/* SPDX-License-Identifier: GPL-3.0-only
 * Fold only complete, side-effect-free SRAM spans of the inner 2-bit loop.
 * Keep the outer dispatch boundary identical. In particular, never execute
 * a final operation that CX would have refused at can_run_2bit(m,4). */
#ifdef H717_V2_TRIAL
unsigned h717_inner_ins;
#endif
static inline unsigned pair_v2(H717Machine *m, uint32_t pc, unsigned left)
{
#ifdef H717_V2_TRIAL
    if (h717_trial_mode!=8 && h717_trial_mode!=9) return 0;
#endif
    if (!m->dispatch_batch || m->palette_enabled || m->native_blitter || m->pair_enabled ||
        !can_run_2bit(m,32) || m->stats.cycles>=m->te_deadline ||
        m->te_deadline-m->stats.cycles<29 || !glacier_pram_matches(m)) return 0;
    h717_c_registers *g=m->regs;
    unsigned n;
    if (pc==0x64dc) {
        if (g->r[5]&3) return 0;
        n=render_palette_pair(m,left,g->control&2 ? g->psp : g->msp,true,true);
    } else {
        /* A full PRAM match includes the TBB byte at 0x64d8. */
        n=region2(m,left);
    }
#ifdef H717_V2_TRIAL
    h717_inner_ins+=n;
#endif
    return n;
}
