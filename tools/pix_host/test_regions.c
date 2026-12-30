/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdio.h>
#include "pix_cpu.c"

/* Execute a short taken branch into each path with and without folding.
 * Include the exact budget cut, all shorter slices and both carry inputs. */
static uint32_t code[1024],data[1024];
static void run(unsigned pc,unsigned count,const void *ops,unsigned size)
{
    uint32_t page=pc&~4095u,base=0x300012e4;
    uint8_t *p=(uint8_t*)code+(pc&4095);
    memcpy(p,ops,size);
    ST16(p-6,0xe001);
    ST32((uint8_t*)code+0xef4,base);
    for (unsigned i=0;i<400;i++) for (unsigned n=1;n<=count;n++) {
        __typeof__(cpu) expected;
        uint32_t word=0,after=0;
        for (int on=0;on<=1;on++) {
            memset(&cpu,0,sizeof cpu);
            arm_tlb_flush(); attn=0;
            tlb[TLB_IX(page)]=(Tlb){page,page,(uint8_t*)code};
            tlb[TLB_IX(base)]=(Tlb){base&~4095u,base&~4095u,(uint8_t*)data};
            data[0x2e8/4]=i==0?1:i==1?UINT32_MAX:i;
            cpu.c=i&1; cpu.v=(i>>1)&1; cpu.r[0]=i<32?1u<<i:i*0xab36943u;
            cpu.r[1]=((1054-i%33)<<20)|(i*17);
            pix_regions_select(on);
            uint32_t next=fast_run(pc-6,n+1,page,(uint8_t*)code);
            assert(left==0);
            if (!on) { expected=cpu; word=data[0x2e8/4]; after=next; }
            else {
                assert(next==after && word==data[0x2e8/4]);
                assert(!memcmp(cpu.r,expected.r,15*4));
                assert(cpu.basepri==expected.basepri && cpu.itstate==expected.itstate);
                assert(cpu.n==expected.n && cpu.z==expected.z && cpu.c==expected.c && cpu.v==expected.v);
                if(n==count) assert(px_folded[0]+px_folded[1]+px_folded[2]+px_folded[3]==count);
            }
        }
    }
    cpu.itstate=8; assert(!pix_region(pc,p,count)); cpu.itstate=0;
    p[0]^=1; assert(!pix_region(pc,p,count)); p[0]^=1;
    if (pc==0x4e12) {
        cpu.pending[15]=1; assert(!pix_region(pc,p,count)); cpu.pending[15]=0;
        tlb[TLB_IX(base)].wtag=0;
        assert(!pix_region(pc,p,count));
    }
    printf("%04x %u budgets * 400 pairs OK\n",pc,count);
}
int main(void)
{
    pix_sys_select(1); pix_fetch_select(1); pix_branch_select(1);
    pix_v2_select(1); pix_umull_select(1);
    run(0xa924,8,px_norm_code,sizeof px_norm_code);
    run(0xa89c,10,px_bits_code,sizeof px_bits_code);
    run(0x4e12,9,px_enter_code,sizeof px_enter_code);
    run(0x4e4a,7,px_leave_code,sizeof px_leave_code);
}
