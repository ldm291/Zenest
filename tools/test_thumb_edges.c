/* SPDX-License-Identifier: GPL-3.0-only
 * Link to h717_cpu.c, not a second copy of h717_machine.c. */
#include <assert.h>
#include <stdio.h>
#include "h717_machine.c"

static void compare_immediate(void)
{
    const uint32_t edge[]={0,1,127,255,256,0xffffffff,0x80000000,0x7fffffff};
    for(unsigned rn=0;rn<13;rn++) for(unsigned imm=0;imm<256;imm++)
    for(unsigned i=0;i<sizeof(edge)/sizeof(edge[0]);i++) {
        uint8_t op[]={0xb0+rn,0xf1,imm,0x0f};
        uint32_t a[13]={0},b[13]={0};
        a[rn]=b[rn]=edge[i];
        h717_c_state ref={.r=a,.pc=0x6498,.xpsr=0xf1000041}, fast=ref;
        fast.r=b;
        assert(step_data_processing(&ref,0xf1b0+rn,0x0f00+imm));
        h717_c_run_window(&fast,op,4,fast.pc,NULL,0,1,0);
        assert(!fast.steps && fast.pc==0x6498 && fast.xpsr==0xf1000041);
        h717_c_run_window(&fast,op,4,fast.pc,NULL,0,1,1);
#if H717_FAST_CMP
        assert(fast.steps==1 && fast.last_pc==0x6498);
#else
        assert(!fast.steps);
        assert(step_data_processing(&fast,0xf1b0+rn,0x0f00+imm));
#endif
        assert(fast.pc==ref.pc && fast.xpsr==ref.xpsr && fast.cycles==ref.cycles);
        assert(!memcmp(a,b,sizeof a));
    }
}

static void split_branch(void)
{
    static H717Machine m;
    static uint8_t pages[3*PAGE_SIZE];
    m.flash_page=pages;
    m.flash_tags[1]=1;
    m.flash_tags[2]=2;
    uint32_t r[13]={0};
    const uint32_t pc=0x10001ffe;
    for(unsigned link=0;link<2;link++) {
        pages[8190]=0; pages[8191]=0xf0;
        pages[8192]=0; pages[8193]=link ? 0xf8 : 0xb8;
        h717_c_state s={.r=r,.pc=pc,.lr=17};
        assert(run_xip(&m,&s,2,2));
        assert(!s.steps && s.pc==pc && s.lr==17);
        assert(run_xip(&m,&s,2,3));
        assert(s.steps==1 && s.pc==pc+4 && s.cycles==3);
        assert(s.lr==(link ? (pc+4)|1 : 17));
    }
    /* A split data-processing instruction must go through the bus. */
    pages[8190]=0xbb; pages[8191]=0xf1; pages[8192]=1; pages[8193]=0x0f;
    h717_c_state s={.r=r,.pc=pc};
    assert(run_xip(&m,&s,1,3) && !s.steps && s.pc==pc);
}

/* Glacier 0x64a0 BLE.W 0x6764. A wide branch must not alias a
 * bitfield operation in the interpreter, with or without a skipped IT. */
static void glacier_ble(void)
{
    const uint8_t code[]={0x40,0xf3,0x60,0x81};
    for(unsigned nzcv=0;nzcv<16;nzcv++) {
        uint32_t flags=(nzcv<<28)|0x01000000u;
        h717_c_registers g={.pc=0x64a4,.lr=0x1235,.xpsr=flags};
        bool take=(nzcv&4) || ((nzcv>>3)!=(nzcv&1));
        h717_c_state s={.pc=0x64a0,.r=g.r,.lr=g.lr,.xpsr=flags};
        h717_c_run_window(&s,code,4,0x64a0,NULL,0,1,3);
        assert(!s.steps && s.pc==0x64a0 && s.xpsr==flags);
        assert(h717_c_thumb32_control(&g,0xf340,0x8160)==(take?3:1));
        assert(g.pc==(take?0x6764:0x64a4) && g.xpsr==flags && g.lr==0x1235);
        g.itstate=0x0c; /* ITE EQ */
        assert(h717_c_it_advance(&g)==!!(nzcv&4) && g.itstate==0x18);
        assert(h717_c_it_advance(&g)==!(nzcv&4) && !g.itstate);
    }
}

int main(void)
{
    glacier_ble();
    compare_immediate();
    split_branch();
    /* At the very end of the XIP aperture even a cached next page
     * must not be used for a split 32-bit instruction. */
    uint8_t page[4096]={0}; uint32_t regs[13]={0};
    h717_c_state t={.pc=0x100ffffe,.r=regs,.lr=19};
    page[4095]=0xf0;
    h717_c_run_xip_page(&t,page,4094,NULL,0,8,10);
    assert(!t.steps && t.pc==0x100ffffe && t.lr==19);
    page[4094]=42;page[4095]=0x20;
    h717_c_run_xip_page(&t,page,4094,NULL,0,8,10);
    assert(t.steps==1 && t.pc==0x10100000 && regs[0]==42);
    h717_c_run_xip_page(&t,page,0,NULL,0,8,10);
    assert(!t.steps && !t.cycles);
    puts("BLE.W, IT, CMP.W and XIP edges passed");
}
