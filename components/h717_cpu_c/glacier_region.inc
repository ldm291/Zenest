/* SPDX-License-Identifier: GPL-3.0-only
 * Single CPU owner. Never chain into MMIO, IT, handler or an indirect target.
 * Each entry validates live code, even if a restored generation is reused. */
#if defined(H717_CFG_METRICS)
static uint64_t cfg_stats[7];
static bool cfg_enabled;
void h717_cfg_reset(bool on) { memset(cfg_stats,0,sizeof cfg_stats); cfg_enabled=on; }
void h717_cfg_read(uint64_t *v) { memcpy(v,cfg_stats,sizeof cfg_stats); }
#endif
#ifdef H717_V2_TRIAL
unsigned h717_v2_pixels;
#endif
static bool cfg_ready(const H717Machine *m, unsigned cost)
{
    return m->dispatch_batch && can_run_2bit(m,cost) &&
           m->stats.cycles < m->te_deadline && m->te_deadline-m->stats.cycles >= cost;
}

static unsigned cfg_commit(H717Machine *m,uint32_t pc,uint32_t last,unsigned n,unsigned cost)
{
    m->regs->pc=pc;
    m->bus_pc=last;
    m->stats.instructions+=n;
    finish_machine_cycles(m,cost);
    return n;
}

#if H717_JQ_NEON && (H717_CFG_ADDRESS || H717_NEXT_BOOT)
/* Neon has a different BL and 5 MOVW literals. Check the full caller
 * and all 256 callee bytes every time, including untaken TBB arms.
 * No address or literal is taken from an unvalidated instruction. */
static __attribute__((noinline)) bool cfg_neon_gpio(const uint8_t *pram,
                                                   const uint8_t *ref, bool write)
{
    unsigned len=write ? 48 : 60, bl=write ? 44 : 32;
    const uint8_t *src=pram+(write ? 0x291c : 0x25c4);
    if (!JQ_ENABLED(4) ||
        read_le32(src+bl)!=(write ? 0xf9d0f003u : 0xfb82f003u) ||
        memcmp(src,ref,bl) ||
        memcmp(src+bl+4,ref+bl+4,len-bl-4)) return false;
    ref+=len;
    src=pram+0x5cec;
    unsigned prev=0;
    for (unsigned i=0x52;i<=0xc2;i+=28) {
        if (read_le32(src+i)!=0x20ccf64bu || memcmp(src+prev,ref+prev,i-prev))
            return false;
        prev=i+4;
    }
    return !memcmp(src+prev,ref+prev,256-prev);
}
#endif

static __attribute__((noinline)) unsigned cfg_execute(H717Machine *m,unsigned budget)
{
    h717_c_registers *g=m->regs;
    uint32_t pc=g->pc,*r=g->r;
    switch (pc) {
#if H717_NR
    case 0x2600: {
        /* GPIO bit-band LDR through the real bus, CMP/IT NE, local byte,
         * reload, epilogue and POP. Only read-only GPIO is admissible.
         * All guards precede the single access. No cached PRAM signature. */
        static const uint16_t sig[]={0x5840,0x2800,0xbf18,0x2001,0xf88d,0x000e,
            0xe7ff,0xf89d,0x000e,0xf000,0x0001,0xb004,0xbd80};
        uint32_t *sp=g->control&2 ? &g->psp : &g->msp;
        uint32_t addr=r[0]+r[1],target,bit,value=0;
        if (!JQ_ENABLED(8) || budget<10 || !cfg_ready(m,15) || m->irq_ready ||
            m->hook_filter || m->cost_sample || ((*sp|addr)&3) ||
            !h717_c_bitband_target(addr,&target,&bit) || !gpio_address(target) ||
            memcmp(m->pram+pc,sig,sizeof sig)) return 0;
        uint8_t *stack=pair_sram(m,*sp,24);
        if (!stack) return 0;
        uint32_t ret=read_le32(stack+20);
        if (!(ret&1) || ret>=0xf0000000u) return 0;
        const h717_c_ram_bus bus={
            .pram=m->pram,.sram=m->sram,.mailbox=m->mailbox,
            .pram_size=PRAM_SIZE,.sram_size=SRAM_SIZE,.mailbox_size=PAGE_SIZE,
            .pram_generation=&m->pram_generation,
        };
        if (!access_memory(m,&bus,addr,4,false,&value)) return 0;
        blitter_cmp(g,value,0);
        stack[14]=r[0]=value!=0;
        r[7]=read_le32(stack+16);
        *sp+=24;
        return cfg_commit(m,ret&~1u,0x2618,10,15);
    }
#endif
#if H717_JQ_CHAIN
#include "jq_regions.inc"
#endif
#include "glacier_cfg.inc"
#if H717_V2_RENDER || defined(H717_V2_TRIAL)
#include "unpack_v2.inc"
#endif
#if H717_CFG_PALETTE
    case 0x6cd0: {
        /* Reuse the existing signature-checked stack/pixel comparator.
         * Its worst case is a taken conditional branch (8 cycles). */
        if (!cfg_ready(m,8)) return 0;
        return blitter_key_test(m,g->control&2 ? g->psp : g->msp,budget);
    }
    case 0x6e7a: {
        /* MOVW/MOVT r0, palette base, then LDRH.W r0,[r0,lr,LSL #1]. */
        if (budget<3 || !cfg_ready(m,4) || g->lr>15 ||
            read_le32(m->pram+pc)!=0x50b4f64eu ||
            read_le32(m->pram+pc+4)!=0x0000f6c1u ||
            read_le32(m->pram+pc+8)!=0x001ef830u) return 0;
        const uint8_t *src=pair_sram(m,UINT32_C(0x1800edb4)+2*g->lr,2);
        if (!src) return 0;
        r[0]=src[0]|((uint32_t)src[1]<<8);
        return cfg_commit(m,pc+12,pc+8,3,4);
    }
#endif
    default: return 0;
    }
}
