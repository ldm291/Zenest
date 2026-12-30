/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "smart_session.h"
#include "smart_machine.c"

static uint16_t initial[RAM_FAST_N], expected[RAM_FAST_N];
static unsigned seed=173;
static unsigned rand16(void) {
    seed=seed*1664525u+1013904223u;
    return seed>>16;
}

static UnspCore make_state(unsigned pc) {
    UnspCore start=LC;
    for(int k=0;k<6;k++) start.r[k]=0x0200+(rand16()&0xfff);
    start.r[U_SR]=(pc>>16)|(rand16()&0x3c0);
    start.r[U_PC]=pc&0xffff;
    start.sb=rand16()&15;
    start.cycles=0x1ffffffffULL-(rand16()&31);
    start.limit=start.cycles+400;
    start.stop=0; start.sirq=0;
    start.hook=NULL;
    return start;
}

static void equal_state(const UnspCore *a,const UnspCore *b,unsigned pc,unsigned op){
    if(memcmp(a,b,sizeof *a)||memcmp(ram_lo,expected,sizeof expected)){
        fprintf(stderr,"mismatch pc=%x opcode=%04x cycles=%llu vs %llu\n",pc,op,
                (unsigned long long)a->cycles,(unsigned long long)b->cycles);
        for(int j=0;j<8;j++)fprintf(stderr,"r%d %x %x\n",j,a->r[j],b->r[j]);
        for(int j=0;j<RAM_FAST_N;j++)if(ram_lo[j]!=expected[j])
            fprintf(stderr,"addr %x %x %x\n",j,ram_lo[j],expected[j]);
        abort();
    }
}

/* Rejected instructions must not partially update SP, RAM, flags or SB.
 * Only execute accepted encodings on the reference, as some other bit
 * patterns are undefined instructions with real peripheral side effects. */
static void encodings(uint16_t *page) {
    unsigned pc=0x9204, accepted=0;
    for(unsigned i=0;i<65536;i++) {
        UnspCore before=make_state(pc), actual=before, ref=before;
        page[0x204]=i; page[0x205]=rand16()&0x1fff;
        memcpy(ram_lo,initial,sizeof initial);
        unsigned done=sm_window(&actual,page,pc,1,before.limit);
        assert(done<=1);
        if(done) {
            ++accepted;
            actual.instr+=done;
            memcpy(expected,ram_lo,sizeof expected);
            memcpy(ram_lo,initial,sizeof initial);
            assert(sm_reference_run(&ref,1,before.limit)==1);
        } else memcpy(expected,initial,sizeof initial);
        equal_state(&actual,&ref,pc,i);
    }
    assert(accepted>20000);
    printf("65536 encodings: %u accepted matched V2, others declined unchanged\n",accepted);
}

static unsigned hooks;
static int on_hook(UnspCore *c,unsigned pc) {
    assert(pc==0x9202);
    ++hooks;
    c->stop=1;
    return 1;
}

static void compare(UnspCore start,unsigned count,unsigned budget) {
    uint64_t limit=start.cycles+budget;
    unsigned pc=LPC(&start);
    UnspCore ref=start,actual=start;
    memcpy(ram_lo,initial,sizeof initial);
    unsigned n=sm_reference_run(&ref,count,limit);
    memcpy(expected,ram_lo,sizeof expected);
    memcpy(ram_lo,initial,sizeof initial);
    assert(sm_execute(&actual,count,limit)==n);
    equal_state(&actual,&ref,pc,0);
}

/* Use unmodified mapped ROM words at the three entry points that informed
 * the executor design. Stop before the first external call or bus access. */
static void live_rom(void) {
    static const struct { unsigned pc, instructions; } regions[]={
        {0x60270,18}, {0x567e5,18}, {0x56961,11}
    };
    for (unsigned k=0;k<sizeof regions/sizeof *regions;k++){
        unsigned pc=regions[k].pc, page=(pc-0x9000)>>11;
        assert(fl_tbl[page] || fl_load(page));
        unsigned old=v4_window_ins;
        for(unsigned i=0;i<1024;i++){
            UnspCore c=make_state(pc);
            c.r[U_BP]=0x2400;
            c.r[U_SP]=0x2380;
            for(unsigned j=0;j<24;j++)initial[0x2400+j]=rand16();
            compare(c,regions[k].instructions,1+i%127);
        }
        assert(v4_window_ins>old);
    }
    puts("3072 live Smart ENG ROM prefixes matched across deadlines");
}

static void calls(uint16_t *page) {
    uint16_t *p=page+0x200;
    p[0]=0xf040; p[1]=0x9210; p[2]=0x9443;
    p[16]=0xda88; p[17]=0xf040; p[18]=0x9220; p[19]=0x9898;
    p[32]=0x9245; p[33]=0x9a90;
    for(unsigned i=0;i<1024;i++) {
        UnspCore c=make_state(0x9200);
        c.r[U_SP]=RAM_FAST_N-1;
        compare(c,7,1+i%80);
    }
    UnspCore c=make_state(0x9200);
    assert(sm_window(&c,page,0x9200,7,c.limit)==7);
    assert(LPC(&c)==0x9203 && c.r[1]==5 && c.r[2]==3);
    c=make_state(0x9200);
    c.r[U_SP]=1;
    assert(!sm_window(&c,page,0x9200,1,c.limit));
    p[0]=0x9a90;
    c.r[U_SP]=RAM_FAST_N-2;
    assert(!sm_window(&c,page,0x9200,1,c.limit));
    p[0]=0x9a98;
    c.r[U_SP]=0x2020;
    assert(!sm_window(&c,page,0x9200,1,c.limit));
    unsigned last=(0x2fffe - 0x9000)>>11;
    assert(fl_tbl[last] || fl_load(last));
    fl_tbl[last][2046]=0xf040; fl_tbl[last][2047]=0x9200;
    compare(make_state(0x2fffe),1,10);
    p[255]=0xf040; p[256]=0x9200;
    compare(make_state(0x92ff),1,10);
    puts("Nested CALL/RETF, 1024 deadlines, RETI exclusion and saved bank carry passed");
}

static void streams(uint16_t *page) {
    static const uint16_t body[]={
        0x9603,0x993b,0x993c,0x993c,0x993c,0xc75b,0x998c,0x974b,
        0x0601,0x1802,0x0641,0x1840,0xd604,0xd805,0x9604,0x9805,
        0x0642,0x1840,0x0309,0x2345,0x1440,0x4840,0x4e57
    };
    uint16_t *p=page+0x200;
    memcpy(p,body,sizeof body);
    for(unsigned i=0;i<8192;i++){
        UnspCore c=make_state(0x9200);
        if(i&1) { c.irq=1; c.ine=1; c.pri=4; c.sirq=32; c.enable_irq=1; }
        compare(c,1+rand16()%22,1+i%100);
    }
    p[22]=0xee57; /* JMP back 23 words. Do not skip any iteration. */
    for(unsigned i=0;i<128;i++)compare(make_state(0x9200),120,1+i*5);
    UnspCore c=make_state(0x9200);
    memset(c.hookmask,0,sizeof c.hookmask);
    c.hook=on_hook; c.hookmask[2]=1; c.hookhi[0x92]=1;
    compare(c,8,100);assert(hooks==2);
    c=make_state(0x9200);
    c.sirq=2;c.enable_irq=1;c.irq=0;c.pri=8;
    compare(c,1,100);
    p[0]=0x9241; p[1]=0x9311; p[2]=0x7b40; /* MMIO with read side effect */
    uint16_t old=io[0xb40];
    UnspCore r=make_state(0x9200),v=r;
    assert(sm_reference_run(&r,2,r.limit)==2);
    uint16_t changed=io[0xb40];
    assert(changed!=old);
    io[0xb40]=old;
    assert(sm_execute(&v,2,v.limit)==2);
    assert(!memcmp(&r,&v,sizeof v) && io[0xb40]==changed);
    p[1]=0x9242;compare(make_state(0x9200),2,100);
    p[1]=0x9243;compare(make_state(0x9200),2,100);
    uint16_t alt[2048]={0}; alt[0x200]=0x9244;
    fl_tbl[0]=alt;compare(make_state(0x9200),1,100);fl_tbl[0]=page;
    assert(fl_tbl[1] || fl_load(1));
    page[2047]=0x9309;fl_tbl[1][0]=0xabcdu;
    compare(make_state(0x97ff),1,100);
    page[2047]=0x9242;fl_tbl[1][0]=0x9443;
    compare(make_state(0x97ff),2,100);
    assert(fl_tbl[45] || fl_load(45));
    /* Cross a 16-bit PC bank from a non-special window via a branch. */
    unsigned last=(0x2ffff-0x9000)>>11;
    assert(fl_tbl[last] || fl_load(last));
    fl_tbl[last][2047]=0xee03;
    compare(make_state(0x2ffff),1,100);
    fl_tbl[last][2047]=0xee44;
    compare(make_state(0x2ffff),1,100);
    assert(v4_window_ins>0);
    puts("Mixed arithmetic, shifts, branches, deadlines, IRQ, hook, MMIO, live writes, remap and PC/page boundaries passed");
}
int main(int argc,char **argv){
    assert(argc==2);sm_session_clock_mode(false);
    assert(smart_session_open(argv[1]));
    smart_executor_select(2);v4_mode=4;ss_mode=3;
    assert(fl_tbl[0] || fl_load(0));
    for(unsigned k=0;k<RAM_FAST_N;k++)initial[k]=rand16();
    live_rom(); encodings(fl_tbl[0]); calls(fl_tbl[0]); streams(fl_tbl[0]);
    smart_session_close();
}
