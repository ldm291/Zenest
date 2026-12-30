/* SPDX-License-Identifier: GPL-3.0-only */
#include "h717_cpu.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    uint32_t r[13] = {0};
    uint8_t page[4096] = {0};
    h717_c_state st = {.pc=0x100ffffe, .r=r};
    page[4094] = 42;
    page[4095] = 0x20; /* MOVS r0,#42 at the last addressable halfword */
    h717_c_run_xip_page(&st, page, 4094, NULL, 0, 2, 2);
    assert(st.pc==0x10100000 && st.steps==1 && st.cycles==1 && r[0]==42);
    page[4094]=0; page[4095]=0xf0;
    st.pc=0x10000ffe;
    h717_c_run_xip_page(&st,page,4094,NULL,0,2,3);
    assert(!st.steps && st.pc==0x10000ffe); /* needs adjacent page */
    page[4092]=0; page[4093]=0xf0; page[4094]=0; page[4095]=0xf8;
    st.pc=0x100ffffc;
    h717_c_run_xip_page(&st,page,4092,NULL,0,2,2);
    assert(!st.steps && st.pc==0x100ffffc);
    h717_c_run_xip_page(&st,page,4092,NULL,0,2,3);
    assert(st.steps==1 && st.cycles==3 && st.lr==0x10100001 && st.pc==0x10100000);

    /* Stable transcript for differential comparison with the original. */
    const uint32_t values[]={0,1,0xffffffff,0x7fffffff,0x80000000,0x81234567};
    for (uint32_t word=0;word<0x4000;word++) {
        const uint8_t code[]={(uint8_t)word,word>>8};
        for(unsigned i=0;i<6;i++) for(unsigned f=0;f<16;f++){
            for(unsigned j=0;j<13;j++) r[j]=values[(i+j)%6];
            st=(h717_c_state){.r=r,.pc=0x100,.xpsr=(f<<28)|0x01000041};
            h717_c_run_window(&st,code,2,0x100,NULL,0,1,1);
            assert(st.pc==0x102 && st.last_pc==0x100 && st.steps==1 && st.cycles==1);
            assert((st.xpsr&0x0fffffff)==0x01000041);
            assert(fwrite(r,1,32,stdout)==32 && fwrite(&st.xpsr,1,4,stdout)==4);
        }
    }
    return ferror(stdout);
}
