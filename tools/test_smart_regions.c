/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "smart_session.h"
#include "smart_machine.c"
static unsigned seed=167;
static unsigned rnd(void){return seed=seed*1664525u+1013904223u;}
static void check_ppu(void)
{
    static uint16_t a[128*128],b[128*128];
    unsigned pixels=0;
    for(int k=0;k<1024;k++) palram[k]=rnd()>>16;
    for(int k=0;k<0x2800;k++) ram_lo[k]=rnd()>>16;
    RAM(0x7022)=0;
    for(unsigned i=0;i<128;i++){
        RAM(0x7042)=((unsigned[]){0,1,3,0x101,0xff03,0x8001,0x103,3})[i&7];
        RAM(0x7010)=rnd()>>16; RAM(0x7011)=rnd()>>16;
        RAM(0x7012)=(i&3)<<12;
        RAM(0x7013)=(i&8)?0x11a:0;
        RAM(0x7014)=0;RAM(0x7015)=0;
        for(int n=0;n<256;n++){
            unsigned j=0x400+4*n;
            RAM(j)=(rnd()>>16)&7;
            RAM(j+1)=n<8?100:(rnd()>>16)&511;
            RAM(j+2)=n<8?85:(rnd()>>16)&511;
            RAM(j+3)=rnd()>>16;
        }
        RAM(0x707e)=(i%5)==3; RAM(0x7070)=0x400;RAM(0x7071)=0;
        wr(&LC,0x7072,1023);
        int x0=i%3?96:0,y0=i%2?56:0;
        ss_mode=0;ppu_render_win(a,x0,y0,128,128);
        ss_mode=2;ppu_render_win(b,x0,y0,128,128);
        assert(!memcmp(a,b,sizeof a));
        for(int j=0;j<16384;j++)pixels+=a[j]!=0;
    }
    assert(pixels);
    printf("128 DMA + overlap/clip/scroll/blend cases, 2097152 RGB565 pixels matched (%u nonzero)\n",pixels);
}
static void check_irq(void)
{
    assert(fl_tbl[0] || fl_load(0));
    const unsigned entries[]={0x9095,0x9096,0x909b,0x90a2,0x90a8,0x90af,0x90b5,0x90bc,0x90c2,0x90c8,0x90d8};
    const unsigned regs[]={0x8a2,0xa00,0xa08,0xa10,0xa18};
    unsigned cases=0;
    for(unsigned e=0;e<sizeof entries/sizeof *entries;e++){
        unsigned pc=entries[e];
        for(unsigned i=0;i<2400;i++){
            UnspCore start=LC,ref;
            start.r[U_PC]=pc;start.r[U_SR]=rnd()&0xffc0;
            start.r[U_SP]=0x25fc; start.r[U_R1]=rnd()&65535;
            start.irq=1;start.ine=(i%2==1);start.fiq=0;
            start.enable_irq=1;start.pri=i%11==1?7:4; start.sirq=i%11==2?1:32;
            start.enable_fiq=i%11==2;
            uint16_t stack[12],expect[12],vals[5],out[5];
            for(int j=0;j<12;j++)stack[j]=rnd()&65535;
            for(int j=0;j<5;j++)vals[j]=rnd()>>16;
            unsigned n=1+(i/120)%20,delta=i%120;
            /* Stop at arbitrary control transfers before executing their targets. */
            for(int mode=0;mode<=1;mode++){
                memcpy(ram_lo+0x25f4,stack,sizeof stack);
                for(int j=0;j<5;j++)io[regs[j]]=vals[j];
                LC=start;ss_mode=mode;smart_executor_select(mode?2:0);
                uint64_t end=LC.cycles+delta;LC.limit=end;LC.stop=0;
                if(mode){
                    unsigned retired=sm_irq_region(&LC,pc,n,end);
                    assert(retired<=n);
                    if(!retired)continue;
                    LC.instr+=retired;
                    ref=start;
                    UnspCore fast=LC;
                    memcpy(expect,ram_lo+0x25f4,sizeof expect);
                    for(int j=0;j<5;j++){out[j]=io[regs[j]];io[regs[j]]=vals[j];}
                    memcpy(ram_lo+0x25f4,stack,sizeof stack);
                    smart_executor_select(0);
                    assert(unsp_run_lim(&ref,retired,end)==retired);
                    assert(!memcmp(&fast,&ref,sizeof ref));
                    assert(!memcmp(ram_lo+0x25f4,expect,sizeof expect));
                    for(int j=0;j<5;j++)assert(io[regs[j]]==out[j]);
                    cases++;
                }
            }
            LC=start;
        }
    }
    assert(cases>16000);
    LC.sirq=0;LC.ine=0;LC.irq=1;LC.r[U_PC]=0x90bc;
    for(unsigned k=0;k<6;k++){
        uint16_t *p=fl_tbl[0]+0xbc+k;
        *p^=1;
        assert(!sm_irq_region(&LC,0x90bc,3,LC.cycles+12));
        *p^=1;
    }
    uint16_t *page=fl_tbl[0];fl_tbl[0]=NULL;
    assert(!sm_irq_region(&LC,0x90bc,3,LC.cycles+12));fl_tbl[0]=page;
    printf("%u native IRQ prefixes matched interpreter, mutation and unmap passed\n",cases);
}
static void check_mul(void)
{
    const unsigned pc=0x1ffed,pg=(pc-0x9000)>>11;
    uint16_t *page=fl_tbl[pg]?fl_tbl[pg]:fl_load(pg);
    assert(page);
    UnspCore from=LC;
    from.r[U_PC]=pc&65535;from.sirq=0;from.irq=0;
    for(unsigned i=0;i<8192;i++){
        uint16_t stack[7],expected[7];
        for(int k=0;k<7;k++)stack[k]=rnd()>>16;
        unsigned sp=i?0x2400+(i%997):0;
        from.r[U_SP]=sp;from.r[U_SR]=(rnd()&0xffc0)|1u;
        from.r[U_BP]=rnd()>>16;
        from.cycles=0xffffffc0ull+i;
        uint64_t end=from.cycles+103;
        memcpy(ram_lo+sp,stack,sizeof stack);
        LC=from;smart_executor_select(0);
        assert(unsp_run_lim(&LC,17,end)==17);
        UnspCore ref=LC;memcpy(expected,ram_lo+sp,sizeof stack);
        memcpy(ram_lo+sp,stack,sizeof stack);
        LC=from;LC.limit=end;LC.stop=0;
        assert(sm_mul_leaf(&LC,17,end)==17);
        LC.instr+=17;
        assert(!memcmp(&ref,&LC,sizeof LC));
        assert(!memcmp(expected,ram_lo+sp,sizeof stack));
    }
    LC=from;LC.stop=0;
    for(unsigned i=0;i<18;i++){
        uint16_t *w=page+(pc&2047)+i;
        *w^=1;
        assert(!sm_mul_leaf(&LC,17,LC.cycles+110));
        *w^=1;
    }
    for(unsigned i=0;i<=102;i++)assert(!sm_mul_leaf(&LC,17,LC.cycles+i));
    assert(!sm_mul_leaf(&LC,16,LC.cycles+110));
    LC.enable_fiq=1;LC.fiq=0;LC.sirq=1;
    assert(!sm_mul_leaf(&LC,17,LC.cycles+110));
    LC.sirq=0;LC.r[U_SP]=0x27fa;
    assert(!sm_mul_leaf(&LC,17,LC.cycles+110));
    LC.r[U_SP]=0x2400;
    fl_tbl[pg]=NULL;assert(!sm_mul_leaf(&LC,17,LC.cycles+110));fl_tbl[pg]=page;
    puts("8192 native arithmetic leaf comparisons passed, plus guard failures");
}
static void check_snapshot(void)
{
    static uint16_t a[16384],b[16384];
    assert(sm_frame_snap_request());
    RAM(0x7042)=3;
    RAM(0x707e)=0;
    snap_take();
    assert(sm_frame_snap_ready());
    ss_mode=0;sm_picture565_snap(a);
    /* Replace live OAM and scroll after the latch. Never run a concurrent
       guest writer against the renderer. The tile memory is still live. */
    RAM(0x7070)=0x500;RAM(0x7071)=0;wr(&LC,0x7072,1023);
    RAM(0x7042)=0;RAM(0x7010)^=127;
    ss_mode=2;sm_picture565_snap(b);
    assert(!memcmp(a,b,sizeof a));
    ss_mode=0;sm_picture565(a);ss_mode=2;sm_picture565(b);
    assert(!memcmp(a,b,sizeof a));
    puts("Latched OAM and live rendering after video DMA matched");
}
static void check_dispatch(void)
{
    UnspCore base=LC;
    const unsigned entry[]={0x9095,0x90bc,0x90d8,0x1ffed};
    unsigned count=0;
    for (unsigned e=0;e<4;e++) for(unsigned iter=0;iter<1024;iter++) {
        unsigned pc=entry[e], sp=0x2400;
        uint16_t initial[16],expected[16];
        for(int k=0;k<16;k++)initial[k]=rnd()>>16;
        UnspCore original=base;
        original.r[U_PC]=pc&65535;
        original.r[U_SR]=(rnd()&0xffc0)|(pc>>16);
        original.r[U_SP]=sp;
        original.irq=1;original.ine=iter&1;original.sirq=32;
        original.enable_irq=1;original.pri=4;original.fiq=0;
        unsigned budget=e==3?17:e==2?2:4;
        uint16_t timer=rnd()>>16,endtimer=0;
        uint64_t limit=original.cycles+iter%128;
        UnspCore ref;
        for(int mode=0;mode<2;mode++){
            LC=original;memcpy(ram_lo+sp-1,initial,sizeof initial);
            io[0xa10]=timer;io[0x8a2]=0;
            smart_executor_select(mode?2:0);ss_mode=mode;
            unsp_run_lim(&LC,budget,limit);
            if(!mode){
                ref=LC;memcpy(expected,ram_lo+sp-1,sizeof expected);
                endtimer=io[0xa10];
            } else {
                assert(!memcmp(&LC,&ref,sizeof LC));
                assert(!memcmp(expected,ram_lo+sp-1,sizeof expected));
                assert(io[0xa10]==endtimer);
            }
        }
        ++count;
    }
    printf("%u integrated executor comparisons across cycle deadlines passed\n",count);
}
int main(int argc,char **argv){
    assert(argc==2);sm_session_clock_mode(false);
    assert(smart_session_open(argv[1]));
    check_ppu();check_snapshot();check_irq();check_mul();check_dispatch();
    smart_session_close();
}
