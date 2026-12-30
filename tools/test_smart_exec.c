/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "smart_session.h"
#include "smart_machine.c"

static unsigned counts;
static void check(uint32_t pc,unsigned src,unsigned n,unsigned delta,unsigned irq)
{
    UnspCore from=LC,ref;
    from.r[U_PC]=pc;
    from.r[U_SR]=U_C|U_Z|U_N|U_S;
    from.r[U_SP]=0x1200;
    from.r[U_R1]=0x2345;
    from.irq=1;from.ine=irq==2;from.enable_irq=!!irq;
    from.sirq=irq?32:0;from.pri=7;from.enable_fiq=0;
    uint16_t stack[5], prior[5];
    memcpy(prior,&ram_lo[0x11fc],sizeof prior);
    unsigned a=fl_tbl[0][pc+1-0x9000];
    io[a&4095]=src;
    for(unsigned mode=0;mode<=2;mode++) {
        LC=from;memcpy(&ram_lo[0x11fc],prior,sizeof prior);
        smart_executor_select(mode);
        uint64_t k=unsp_run_lim(&LC,n,LC.cycles+delta);
        assert(k<=n);
        if(!mode){ref=LC;memcpy(stack,&ram_lo[0x11fc],sizeof stack);}
        else {
            assert(!memcmp(&LC,&ref,sizeof LC));
            assert(!memcmp(stack,&ram_lo[0x11fc],sizeof stack));
        }
    }
    memcpy(&ram_lo[0x11fc],prior,sizeof prior);
    LC=from; counts++;
}
int main(int argc,char **argv)
{
    assert(argc==2);
    sm_session_clock_mode(false);
    assert(smart_session_open(argv[1]));
    assert(fl_tbl[0] || fl_load(0));
    uint32_t start[]={0x9096,0x909b,0x90a8,0x90b5,0x90c8};
    for(unsigned i=0;i<5;i++) {
        uint32_t pc=start[i];
        uint16_t *op=fl_tbl[0]+(pc-0x9000);
        assert(op[0]==0x9311 && op[2]==0xc309);
        for(unsigned lim=0;lim<17;lim++) for(unsigned n=1;n<=3;n++)
            for(unsigned irq=0;irq<3;irq++) for(unsigned j=0;j<4;j++)
                check(pc, (unsigned[]){0,0x8000,0x4000,0xffff}[j],n,lim,irq);
        op[2]^=0x1000; /* mutate TEST in the test page, guard must decline */
        LC.r[U_PC]=pc;
        assert(!sm_status_test(&LC,pc));
        op[2]^=0x1000;
    }
    /* No stale mappings or signatures across instruction page edges. */
    SmartFetch f={0x400000u,NULL};
    const uint32_t addresses[]={0x10,0x9000,0x97ff,0x9800,0x9801,0xffff,0x10000,0x3fffff,0};
    for(unsigned i=0;i<sizeof addresses/sizeof addresses[0];i++) {
        uint32_t pc=addresses[i];
        uint16_t w=rd16(&LC,pc);
        assert(sm_fetch(&LC,&f,pc)==w);
        if(pc>=0x9000) {
            uint16_t *v=fl_tbl[(pc-0x9000)>>11]+(pc&2047);
            *v^=0x5454;
            assert(sm_fetch(&LC,&f,pc)==(w^0x5454));
            *v=w;
        }
        LC.r[U_PC]=pc&0xffff;
        LC.r[U_SR]=0xffc0u|(pc>>16);
        UnspCore original=LC;
        sm_advance(&LC,pc);add_lpc(&original,1);
        assert(!memcmp(&original,&LC,sizeof LC));
    }
    puts("Live fetch, RAM, page changes, 16-bit and 22-bit wrap passed");
    assert(smart_session_restart());
    halted=sleeping=1;
    uint64_t before=LC.cycles;
    sm_run(before+80);
    assert(LC.cycles==before+80);
    io[0x86f]|=4;
    sm_input(16);
    assert(!sleeping && (io[0x8ab]&0x400));
    smart_session_close();
    printf("%u timer differential cases and flash mutation, halt, wake line passed\n",counts);
}
