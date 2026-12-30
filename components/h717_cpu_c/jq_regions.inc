/* SPDX-License-Identifier: GPL-3.0-only
 * Entry from cfg_execute only. Every signature covers the complete path.
 * No tick, code write or pending exception can occur between iterations. */
    case 0xaee: {
        static const uint16_t sig[]={0xbf22,0xe8a0,0x500c,0xe8a0,0x500c,
            0xf1b1,0x0120,0xf4bf,0xaff7};
        /* ITTT HS / STMIA x 2 / SUBS.W / BHS.W. Consume whole IT
         * blocks only. Leave the non-taken IT and tail to the interpreter. */
        if (budget<5 || !(g->xpsr&0x20000000u) || (r[0]&3) ||
            !cfg_ready(m,11) || memcmp(m->pram+pc,sig,sizeof sig)) return 0;
        unsigned n=0, cost=0;
        uint32_t count=r[1], dest=r[0],before;
        do {
            uint8_t *dst=pair_sram(m,dest,32);
            if (!dst) break;
            const uint32_t values[4]={r[2],r[3],r[12],g->lr};
            memcpy(dst,values,16);
            memcpy(dst+16,values,16);
            dest+=32;
            before=count;
            count-=32;
            n+=5;
            cost+=before>=32 ? 11 : 9;
        } while (before>=32 && budget-n>=5 && cfg_ready(m,cost+11));
        if (!n) return 0;
        r[0]=dest; r[1]=count;
        blitter_cmp(g,before,32);
        JQ_ADD(jq_fill,n);
        return cfg_commit(m,before>=32 ? pc : 0xb00,0xafc,n,cost);
    }
    case 0x3cdc: {
        /* Zero flag path of the repeated transfer setup. All stack loads
         * read a single immutable SRAM pointer. Stop before either tail. */
        static const uint16_t sig[]={0xe7ff,0x9808,0x7d00,0x2800,0xd160,0xe7ff,
            0x9908,0x2003,0xf881,0x0038,0x9908,0x2000,0xf881,0x0039,0x9908,
            0x6308,0x9908,0x6288,0x9908,0x8588,0x9908,0x85c8,0x9908,0x6348,
            0x9808,0x7e80,0x2810,0xd103};
        uint32_t sp=(g->control&2) ? g->psp : g->msp;
        if (budget<26 || (sp&3) || !cfg_ready(m,47) ||
            memcmp(m->pram+pc,sig,sizeof sig)) return 0;
        const uint8_t *slot=pair_sram(m,sp,36);
        if (!slot) return 0;
        uint32_t a=read_le32(slot+32);
        uint8_t *dst=pair_sram(m,a,58);
        if (!dst || (a&3) || dst[20] || (a+40<sp+36 && sp+32<a+58)) return 0;
        dst[56]=3; dst[57]=0; memset(dst+40,0,16);
        r[1]=a; r[0]=dst[26]; blitter_cmp(g,r[0],16);
        JQ_ADD(jq_init,26);
        return cfg_commit(m,r[0]==16?0x3d14:0x3d1c,0x3d12,26,46+(r[0]!=16));
    }
