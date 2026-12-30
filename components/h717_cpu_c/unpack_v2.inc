/* SPDX-License-Identifier: GPL-3.0-only
 * Glacier after untaken BLE.W: decode two 2-bpp indices. Stop before
 * TBB, including on modified tables. The CX window exits at this PC. */
    case 0x64a4: {
        static const uint8_t signature[] = {
            0x89,0x46,0xba,0xf1,0x03,0x0f,0x01,0xf1,0x01,0x01,0xee,0xd8,
            0x09,0x98,0x4f,0xea,0xa9,0x02,0x82,0x5c,0x08,0xf0,0x06,0x03,
            0xda,0x40,0x02,0xf0,0x03,0x0c,0x8a,0x10,0x82,0x5c,0x08,0xf1,
            0x02,0x03,0x03,0xf0,0x06,0x03,0xda,0x40,0x02,0xf0,0x03,0x0e
        };
        uint32_t sp=(g->control&2)?g->psp:g->msp;
        if (budget<16 || !cfg_ready(m,19) || r[10]>3 || (sp&3) ||
            memcmp(m->pram+pc,signature,sizeof signature)) return 0;
        const uint8_t *stack=pair_sram(m,sp,40);
        if (!stack) return 0;
        uint32_t src=read_le32(stack+36), a=r[1], b=a+1;
        const uint8_t *x=pair_sram(m,src+(uint32_t)((int32_t)a>>2),1);
        const uint8_t *y=pair_sram(m,src+(uint32_t)((int32_t)b>>2),1);
        if (!x || !y) return 0;
        uint32_t shift=(r[8]+2)&6, value=*y>>shift;
        /* ASRS #2 supplies C if LSRS uses zero. CMP.W of 0..3 vs 3 clears V. */
        unsigned carry=shift?(*y>>(shift-1))&1:(b>>1)&1;
        r[12]=(*x>>(r[8]&6))&3;
        r[0]=src; r[9]=a; r[1]=b; r[2]=value; r[3]=shift;
        g->lr=value&3;
        g->xpsr=(g->xpsr&0x0fffffffu)|(carry<<29)|(!value?0x40000000u:0);
#ifdef H717_V2_TRIAL
        h717_v2_pixels+=2;
#endif
        return cfg_commit(m,0x64d4,0x64d0,16,19);
    }
