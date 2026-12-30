/* SPDX-License-Identifier: GPL-3.0-only
 * Direct edges from Glacier's XIP polling routine to the existing guarded
 * GPIO regions. No cycle skipping. A side exit resumes at the first unexecuted
 * instruction, including when only the call prefix fitted. */
enum { V3_WAIT = 0x1007b808, V3_STUB = 0x10090ca2 };

/* The normal 2-bit renderer only owns PRAM 0x648c..0x6700.
 * Its enable flag is set for Glacier even while running unrelated code. */
static inline bool v3_normal(const H717Machine *m)
{
    return !m->te_enabled && !m->hook_filter && !m->native_blitter &&
           !m->pair_enabled && !m->palette_enabled &&
           !m->recomp_enabled && !m->irq_ready && !m->cost_sample &&
           m->te_deadline == UINT64_MAX && m->dispatch_batch;
}

/* Never trigger a speculative SD read or retain a pointer across an access.
 * A cold, split or overlaid page takes the normal instruction fetch path. */
static bool v3_code(const H717Machine *m, uint32_t pc, const uint8_t *sig, size_t size)
{
    size_t offset;
    if (!m->flash_page || m->flash_two_way ||
        !h717_c_xip_offset(pc, m->xip_base, ROM_PAGES * PAGE_SIZE, &offset)) return false;
    size_t page = offset / PAGE_SIZE, pos = offset % PAGE_SIZE, slot = page % CACHE_SLOTS;
    if (pos > PAGE_SIZE - size || m->flash_tags[slot] != page) return false;
    for (unsigned i = 0; i < m->overlay_count && m->overlay[i].page <= page; ++i)
        if (m->overlay[i].page == page) return false;
    return !memcmp(m->flash_page + slot * PAGE_SIZE + pos, sig, size);
}

static bool v3_wait_code(const H717Machine *m)
{
    static const uint8_t code[] = {
        0x80,0xb5, 0x00,0xbf, 0x1a,0x20, 0x15,0xf0,0x48,0xfa,
        0x10,0xb1, 0x00,0xbf, 0xf9,0xe7, 0x00,0xbf, 0x1a,0x20,
        0x15,0xf0,0x41,0xfa, 0x00,0x28, 0x18,0xbf, 0x80,0xbd, 0xf7,0xe7
    };
    return v3_code(m, V3_WAIT, code, sizeof code);
}

/* Only follow explicit direct edges. Each destination checks its live
 * signature and both budgets before touching guest state. The longest
 * path is palette -> blend -> store -> unpack. Stop at TBB and POP. */
static unsigned v3_follow(H717Machine *m, uint32_t from, unsigned remaining)
{
    if (!v3_normal(m)) return 0;
    unsigned total = 0;
    while (remaining >= 10) {
        uint32_t next = m->regs->pc;
        if (!((from == 0x25c4 && next == 0x2600) ||
              (from == 0x6cd0 && next == 0x6e06) ||
              (from == 0x6e7a && next == 0x6e86) ||
              ((from == 0x6e06 || from == 0x6e86) && next == 0x6c04) ||
              (from == 0x6c04 && next == 0x6c28))) break;
        unsigned n = cfg_execute(m, remaining);
        if (!n) break;
        total += n;
        remaining -= n;
        if (next == 0x2600 || next == 0x6c28 || m->irq_ready) break;
        from = next;
    }
    return total;
}

/* Resume after the real bit-band read. On the exit edge leave the
 * conditional POP (including exception returns) entirely to the CPU. */
static unsigned v3_tail(H717Machine *m, unsigned budget)
{
    h717_c_registers *g = m->regs;
    if (g->pc == V3_WAIT + 10) {
        if (!g->r[0]) {
            if (budget < 1 || !cfg_ready(m, 2)) return 0;
            return cfg_commit(m, V3_WAIT + 18, g->pc, 1, 2); /* CBZ */
        }
        if (budget < 3 || !cfg_ready(m, 4)) return 0;
        return cfg_commit(m, V3_WAIT + 4, V3_WAIT + 14, 3, 4); /* CBZ, NOP, B */
    }
    if (g->pc != V3_WAIT + 24 || g->r[0] || budget < 4 || !cfg_ready(m, 5)) return 0;
    /* CMP 0, IT NE, skipped POP and back edge. IT is empty at both ends. */
    blitter_cmp(g, 0, 0);
    return cfg_commit(m, V3_WAIT + 16, V3_WAIT + 30, 4, 5);
}

static __attribute__((noinline)) unsigned v3_poll(H717Machine *m, unsigned budget)
{
    static const uint8_t stub[] = {0x42,0xf2,0xc5,0x5c,0xc0,0xf2,0,0x0c,0x60,0x47};
    h717_c_registers *g = m->regs;
    unsigned off = g->pc - V3_WAIT;
    if (!v3_normal(m) || !cfg_ready(m, 1) || !v3_wait_code(m)) return 0;
    if (off == 10 || off == 24) return v3_tail(m, budget);
    if (off != 4 && off != 16 && off != 18) return 0;
    unsigned count = 5 + (off == 16), cycles = 8 + (off == 16);
    if (budget < count || !cfg_ready(m, cycles) || !v3_code(m, V3_STUB, stub, sizeof stub))
        return 0;
    /* Optional NOP, MOVS, BL, MOVW, MOVT, BX. MOVS clears N and Z only. */
    g->r[0] = 26;
    g->xpsr &= UINT32_C(0x3fffffff);
    g->lr = V3_WAIT + (off == 4 ? 11 : 25);
    g->r[12] = 0x25c5;
    cfg_commit(m, 0x25c4, V3_STUB + 8, count, cycles);

    /* Both regions revalidate live PRAM, stack, budgets and event boundaries.
     * First commits address setup. Second does exactly one bus read. */
    unsigned n = cfg_execute(m, budget - count);
    count += n;
    if (!n || g->pc != 0x2600) return count;
    n = v3_follow(m, 0x25c4, budget - count);
    count += n;
    if (n && v3_normal(m) && v3_wait_code(m)) count += v3_tail(m, budget - count);
    return count;
}
