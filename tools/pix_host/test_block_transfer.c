/* SPDX-License-Identifier: GPL-3.0-only
 * Compile in place of pix_cpu.c to get access to its private TLB. */
#include <assert.h>
#include <stdio.h>
#include "pix_cpu.c"

int main(void)
{
    static uint32_t page[1024];
    uint32_t base=0x18014000u, regs[16]={0};
    Tlb *slot=&tlb[TLB_IX(base)];
    *slot=(Tlb){base,base,(uint8_t*)page};
    for (unsigned mask=0;mask<=65535;mask++) {
        int accept=!(mask&0xa001) && (mask&(mask-1));
        for (unsigned i=0;i<16;i++) regs[i]=i+100;
        regs[0]=base+64;
        memset(page,0,sizeof page);
        unsigned count=0;
        for (unsigned i=0;i<16;i++) count+=mask>>i&1;
        assert(pix_block_transfer(regs,0xe920,mask)==accept);
        if (!accept) {
            assert(regs[0]==base+64);
            for (unsigned i=0;i<16;i++) assert(page[i]==0);
            continue;
        }
        assert(regs[0]==base+64-4*count);
        for (unsigned i=1;i<16;i++) regs[i]=0;
        assert(pix_block_transfer(regs,0xe8b0,mask)==1);
        assert(regs[0]==base+64);
        unsigned pos=16-count;
        for(unsigned i=1;i<16;i++) {
            unsigned selected=mask>>i&1;
            assert(regs[i]==(selected?i+100:0));
            if (selected) assert(page[pos++]==regs[i]);
        }
    }
    regs[0]=base+4092;
    assert(!pix_block_transfer(regs,0xe9d0,0x1200));
    assert(!pix_block_transfer(regs,0xe8b0,6));
    regs[0]=base+4;
    assert(!pix_block_transfer(regs,0xe920,6));
    regs[0]=base+11;
    assert(!pix_block_transfer(regs,0xe9d0,0x1200));
    regs[0]=base+8;
    slot->wtag=1;
    assert(!pix_block_transfer(regs,0xe920,6));
    page[2]=77;page[3]=78;
    assert(pix_block_transfer(regs,0xe9d0,0x0100));
    assert(regs[0]==77 && regs[1]==78);
    assert(!pix_block_transfer(regs,0xe9d0,0x1200));
    for (unsigned n=0;n<32;n++) {
        uint32_t h=(n>>2)<<12 | (n&3)<<6 | 0x304;
        regs[3]=0x8701ff01u; regs[4]=0x8535e617u;
        assert(pix_shifted(regs,0xeb03,h));
        assert(regs[3]==0x8701ff01u+(regs[4]<<n));
        assert(pix_shifted(regs,0xea4f,h));
        assert(regs[3]==regs[4]<<n);
        assert(!pix_shifted(regs,0xeb13,h));
        assert(!pix_shifted(regs,0xeb03,h|16));
        assert(!pix_shifted(regs,0xea4f,h|0xf00));
        assert(!pix_shifted(regs,0xeb0d,h));
        assert(regs[3]==regs[4]<<n);
    }
    puts("32 shifts plus flag-setting, SP and PC fallback OK");
    puts("65536 masks, write-watch, alignment, page splits, overlap OK");
}
