/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "smart_session.h"
#include "smart_machine.c"

static unsigned seed=42;
static unsigned rand16(void) {
    seed=seed*1664525u+1013904223u;
    return seed>>16;
}

int main(int argc,char **argv) {
    assert(argc==2);
    sm_session_clock_mode(false);
    assert(smart_session_open(argv[1]));
    const unsigned pcs[]={0xffa6,0x1ffed}, sizes[]={26,18};
    for(int i=0;i<2;i++) {
        unsigned p=(pcs[i]-0x9000)>>11;
        assert(fl_tbl[p] || fl_load(p));
    }
    UnspCore start=LC;
    start.r[U_PC]=0xffa6;
    start.r[U_SR]=0;
    start.r[U_SP]=0x2400;
    start.sirq=0;
    start.stop=0;
    for(int i=0;i<2;i++) {
        uint16_t **page=fl_tbl+((pcs[i]-0x9000)>>11);
        uint16_t *ptr=*page;
        *page=NULL;
        assert(!sm_v4_call(&start,36,UINT64_MAX));
        *page=ptr;
        for(unsigned j=0;j<sizes[i];j++){
            uint16_t *w=ptr+(pcs[i]&2047)+j;
            *w^=1;
            assert(!sm_v4_call(&start,36,UINT64_MAX));
            *w^=1;
        }
    }
    unsigned hits=0;
    for(unsigned i=0;i<16384;i++) {
        unsigned sp=0x2000+rand16()%0x7fe;
        start.r[0]=sp;
        for(int j=1;j<6;j++)start.r[j]=rand16();
        start.r[6]=rand16()&0xffc0;
        start.cycles=0x100000000ULL+rand16();
        start.irq=i&1;
        uint16_t initial[RAM_FAST_N],expect[RAM_FAST_N];
        for(int j=-9;j<=2;j++) ram_lo[sp+j]=rand16();
        ram_lo[0x60e]=rand16(); ram_lo[0x60f]=rand16();
        memcpy(initial,ram_lo,sizeof initial);
        unsigned count=i%4?36:i%37;
        uint64_t limit=start.cycles+(i%3?210:i%211);
        LC=start;
        smart_executor_select(0);
        unsp_run_lim(&LC,count,limit);
        UnspCore ref=LC;
        memcpy(expect,ram_lo,sizeof expect);
        memcpy(ram_lo,initial,sizeof initial);
        LC=start;
        smart_executor_select(2);
        v4_mode=4;
        unsp_run_lim(&LC,count,limit);
        if(memcmp(&ref,&LC,sizeof LC)||memcmp(expect,ram_lo,sizeof expect)){
            printf("diff i=%u cycles=%llu/%llu pc=%x/%x\n",i,(unsigned long long)ref.cycles,(unsigned long long)LC.cycles,ref.r[7],LC.r[7]);
            for(int k=0;k<8;k++)printf("%x/%x ",ref.r[k],LC.r[k]);
            for(int k=0;k<RAM_FAST_N;k++)if(expect[k]!=ram_lo[k])printf("mem %x %x/%x ",k,expect[k],ram_lo[k]);
            puts("");return 1;
        }
        hits+=count==36 && limit-start.cycles>196;
    }
    assert(v4_tree==hits && hits>8000);
    LC=start;
    LC.irq=0;LC.enable_irq=1;LC.pri=7;LC.sirq=2;
    assert(!sm_v4_call(&LC,36,UINT64_MAX));
    printf("16384 CPU and low RAM comparisons matched, %u native trees, %u declines, 44 code mutations and both page misses passed\n",hits,v4_declines);
    smart_session_close();
}
