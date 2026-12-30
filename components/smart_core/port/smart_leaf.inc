/* SPDX-License-Identifier: GPL-2.0-or-later
 * Smart ENG, 22-bit word PC 0x1ffed. An atomic leaf only when the whole
 * interval has no observable intermediate boundary. No MMIO, flash writes,
 * trace hooks, taken exceptions or scheduler events inside the interval.
 * Decline before touching state if any precondition fails. */
static __attribute__((noinline)) unsigned
sm_mul_leaf(UnspCore *c, unsigned left, uint64_t limit)
{
    enum { PC=0x1ffed, PAGE=(PC-0x9000)>>11, N=17, LAST_START=102, COST=110 };
    static const uint16_t signature[] = {
        0xda88,0x0b08,0x0001,0x9203,0x9405,0xe20a,0x9303,0x9504,
        0x9603,0x9806,0xf70c,0x0503,0x9604,0x9805,0xf70c,0x0503,0x9888,0x9a90
    };
    uint32_t sp=c->r[U_SP];
    /* PUSH at SP=0 wraps to 0xffff. BP and POP wrap back to zero.
     * Require all effective addresses, including RETF, in plain RAM. */
    if (left<N || c->cycles>=limit || limit-c->cycles<=LAST_START ||
        sp>=RAM_FAST_N-6 || (c->hook && c->hookhi[((PC>>8)^(PC>>16))&255]) ||
        (c->sirq && unsp_irq_takeable(c))) return 0;
    const uint16_t *page=fl_tbl[PAGE];
    if (!page || memcmp(page+(PC&2047),signature,sizeof signature)) return 0;
    /* In private plain RAM only. BP is saved at [sp], restored at exit.
     * All arithmetic flags are dead at RETF. The low halves of the signed
     * cross products are added into R2. R4:R3 retains the last product. */
    uint16_t *f=ram_lo+sp;
    f[0]=(uint16_t)c->r[U_BP];
    uint32_t lo=(uint32_t)f[3]*f[5];
    int32_t cross1=(int32_t)(int16_t)f[3]*(int16_t)f[6];
    int32_t cross2=(int32_t)(int16_t)f[4]*(int16_t)f[5];
    c->r[U_R1]=(uint16_t)lo;
    c->r[U_R2]=(uint16_t)((lo>>16)+(uint32_t)cross1+(uint32_t)cross2);
    c->r[U_R3]=(uint16_t)cross2;
    c->r[U_R4]=(uint32_t)cross2>>16;
    c->r[U_BP]=f[0];
    SR=f[1]; PCR=f[2]; c->r[U_SP]=sp+2;
    c->cycles+=COST;
    return N;
}
