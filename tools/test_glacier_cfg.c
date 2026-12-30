/* SPDX-License-Identifier: GPL-3.0-only
 * Compile with -DH717_GLACIER_CFG=1 and link to h717_cpu.c. */
#include <assert.h>
#include <stdio.h>
#ifndef H717_NEXT_BOOT
#define H717_NEXT_BOOT 0
#endif
#ifndef H717_NEXT_RGB
#define H717_NEXT_RGB 0
#endif
#define H717_LINK_TEST 1
#include "h717_machine.c"

static bool image(void *f,uint32_t offset,uint8_t *buf,size_t n)
{
    return !fseek(f,offset,SEEK_SET) && fread(buf,1,n,f)==n;
}

static void check_return(void)
{
    uint8_t stack[32]={0};
    h717_c_ram_bus bus={.sram=stack,.sram_size=sizeof stack};
    h717_c_registers g={.mode=1,.msp=0x18000004};
    assert(!h717_c_return_exception_ram(&g,&bus));
    assert(g.mode==1 && g.msp==0x18000004);
    g.msp-=4;
    blitter_store32(stack+20,0x10203);
    blitter_store32(stack+24,0x6c05);
    blitter_store32(stack+28,0x83000800);
    assert(h717_c_return_exception_ram(&g,&bus));
    assert(!g.mode && g.pc==0x6c04 && g.msp==0x18000020 && g.lr==0x10203);
    assert(g.xpsr==0x83000800 && g.itstate==9);
}

int main(int argc,char **argv)
{
    assert(argc==2);
    check_return();
    FILE *f=fopen(argv[1],"rb");
    assert(f && !fseek(f,0,SEEK_END));
#if H717_BLOCK_LINK
    /* Guard against a globally disabled link path with Glacier 2-bit
       rendering active. This must execute real links, even on cold boot. */
    H717Machine *probe=h717_create_reader(image,f,ftell(f));
    assert(probe && probe->glacier_2bit_enabled);
    for(unsigned i=0;i<40 && !test_live_links;i++) assert(!h717_step(probe,8192));
    assert(test_live_links>0);
    h717_destroy(probe);
    assert(!fseek(f,0,SEEK_END));
#endif
    H717Machine *m=h717_create_reader(image,f,ftell(f));
    assert(m);
    h717_c_registers *g=m->regs;
    const unsigned pc[]={0x648c,0x6c04,0x64d0,0x6c48};
    const uint32_t count[]={0,1,2,3,4,0x80000000,0x80000001,0xffffffff};
    for(unsigned j=0;j<4;j++)
    for(unsigned k=0;k<8;k++)
    for(unsigned selector=0;selector<(j<2?5:4);selector++) {
        g->pc=pc[j]; g->mode=0; g->itstate=0; g->msp=0x18001000;
        g->r[1]=UINT32_MAX-k; g->r[2]=0x89abcdef; g->r[5]=0x18002000;
        g->r[8]=UINT32_MAX; g->r[10]=selector; g->r[11]=count[k];
        g->xpsr=0x99000000;
        m->pending_cycles=0;
        m->te_deadline=UINT64_MAX;
        m->dispatch_batch=true;
        memset(m->sram+0x2000,0x22,4);
        H717Machine original=*m;
        h717_c_registers before=*g;
        unsigned n=cfg_execute(m,11);
        assert(n==(j>=2?2:((int32_t)(count[k]-1)<=1?7:11)));
        h717_c_registers after=*g;
        uint32_t saved=read_le32(m->sram+0x2000);
        uint64_t cycles=m->stats.cycles;
        unsigned pending=m->pending_cycles;
        *m=original; *g=before;
        memset(m->sram+0x2000,0x22,4);
        for(unsigned i=0;i<n;i++)assert(!h717_step(m,1));
        assert(!memcmp(&after,g,sizeof after));
        assert(cycles==m->stats.cycles && pending==m->pending_cycles);
        assert(saved==read_le32(m->sram+0x2000));
        *m=original; *g=before;
        assert(!cfg_execute(m,1));
        m->pending_cycles=254; assert(!cfg_execute(m,11)); m->pending_cycles=0;
        m->te_deadline=m->stats.cycles+2; assert(!cfg_execute(m,11)); m->te_deadline=UINT64_MAX;
        m->dma.irq=true; assert(!cfg_execute(m,11)); m->dma.irq=false;
        g->itstate=8; assert(!cfg_execute(m,11)); g->itstate=0;
        g->mode=1; assert(!cfg_execute(m,11)); g->mode=0;
        m->pram[pc[j]+3]^=1; ++m->pram_generation;
        assert(!cfg_execute(m,11)); m->pram[pc[j]+3]^=1;
        if(j<2) g->r[5]=0x40000000; else g->r[10]=4;
        assert(!cfg_execute(m,11));
    }
#if H717_CFG_PALETTE
    for(unsigned j=0;j<32;j++) {
        g->pc=(j&1)?0x6e7a:0x6cd0;
        g->msp=0x18001000; g->control=0; g->r[5]=0x18002000;
        g->r[12]=j&2; g->lr=j/2;
        blitter_store32(m->sram+0x1028,2);
        blitter_store32(m->sram+0x2000,0x89abcdef);
        m->sram[0xedb4+2*g->lr]=j; m->sram[0xedb5+2*g->lr]=0xfe;
        H717Machine orig=*m; h717_c_registers before=*g;
        unsigned n=cfg_execute(m,11);
        assert(n==((j&1)?3:4));
        h717_c_registers after=*g; uint32_t pending=m->pending_cycles;
        uint64_t cycles=m->stats.cycles;
        *m=orig; *g=before;
        for(unsigned i=0;i<n;i++)assert(!h717_step(m,1));
        assert(!memcmp(&after,g,sizeof after) && m->pending_cycles==pending && m->stats.cycles==cycles);
        *m=orig; *g=before;
        if(j&1)g->lr=16;else g->r[5]=0x40000000;
        assert(!cfg_execute(m,11));
    }
    puts("32 extra key and palette paths passed");
#endif
#ifndef H717_CFG_BOOT
#define H717_CFG_BOOT 0
#endif
#ifndef H717_CFG_COLOR
#define H717_CFG_COLOR 0
#endif
#if H717_CFG_BOOT || H717_CFG_COLOR
    unsigned tested=0;
    for(unsigned j=0;j<512;j++) {
        bool boot=j&1;
        if (boot ? !H717_CFG_BOOT : !H717_CFG_COLOR) continue;
        unsigned pc0=boot?0x2602:0x6e86,steps=boot?8:28;
        uint32_t x=j*2654435761u;
        g->pc=pc0; g->msp=g->psp=0x18001000; g->control=j&2;
        g->r[0]=(j&4)?0:x; g->r[2]=x*37; g->r[4]=j>>2; g->r[12]=x^0x1234;
        g->xpsr=(x&0xf8000000)|0x01000000;
        blitter_store32(m->sram+0x1020,(j&8)?x:64);
        uint8_t prev[36],now[36];
        memcpy(prev,m->sram+0x1000,sizeof prev);
        H717Machine orig=*m; h717_c_registers before=*g;
        unsigned n=cfg_execute(m,steps);
        assert(n==steps);
        memcpy(now,m->sram+0x1000,sizeof now);
        h717_c_registers after=*g;
        uint64_t cycles=m->stats.cycles;
        unsigned pending=m->pending_cycles;
        *m=orig; *g=before;
        memcpy(m->sram+0x1000,prev,sizeof prev);
        for(unsigned i=0;i<n;i++)assert(!h717_step(m,1));
        if(memcmp(&after,g,sizeof after)||pending!=m->pending_cycles||cycles!=m->stats.cycles){
            fprintf(stderr,"pc=%x j=%u expected pc=%x flags=%x pending=%u actual pc=%x flags=%x pending=%u\n",
                    pc0,j,after.pc,after.xpsr,pending,g->pc,g->xpsr,m->pending_cycles);
            abort();
        }
        assert(!memcmp(now,m->sram+0x1000,sizeof now));
        *m=orig; *g=before;
        assert(!cfg_execute(m,steps-1));
        m->te_deadline=m->stats.cycles+(boot?10:30); assert(!cfg_execute(m,steps)); *m=orig;
        m->pending_cycles=250; assert(!cfg_execute(m,steps)); *m=orig;
        m->dma.irq=true; assert(!cfg_execute(m,steps)); *m=orig;
        m->irq_ready=true; g->primask=0; assert(!cfg_execute(m,steps)); *m=orig;
        g->itstate=8; assert(!cfg_execute(m,steps)); *g=before;
        g->mode=1; assert(!cfg_execute(m,steps)); *g=before;
        g->msp=g->psp=0x40000000; assert(!cfg_execute(m,steps)); *g=before;
        unsigned off=pc0+(j/2)%(boot?22:86);
        m->pram[off]^=1; assert(!cfg_execute(m,steps)); m->pram[off]^=1;
        ++tested;
    }
    printf("%u new differential paths and guards passed\n",tested);
#endif
#if H717_CFG_ADDRESS
    for (unsigned id=0;id<80;id++) {
        g->pc=0x25c4; g->control=id&2; g->msp=g->psp=0x18001100;
        g->r[0]=0xabcd0000|id; g->r[7]=0xdeadbeef; g->lr=0x1235;
        g->xpsr=0xf9000000;
        unsigned k=0x1c3ac+(id>>4)*4;
        blitter_store32(m->sram+k, id*2654435761u);
        uint8_t actual[52], *s=m->sram+0x1100-52;
        memset(s,0xac,52);
        H717Machine orig=*m; h717_c_registers before=*g;
        unsigned n=cfg_execute(m,67);
        if(id==0x24){assert(!n);continue;}
        assert(n==67);
        h717_c_registers after=*g;
        memcpy(actual,s,sizeof actual);
        unsigned pending=m->pending_cycles;
        uint64_t cycles=m->stats.cycles;
        *m=orig; *g=before;
        memset(s,0xac,52);
        for(unsigned i=0;i<n;i++)assert(!h717_step(m,1));
        if (memcmp(g,&after,sizeof after)||pending!=m->pending_cycles||
            cycles!=m->stats.cycles||memcmp(actual,s,52)) {
            fprintf(stderr,"pin %x pc=%x cycles=%u flags=%x expected=%x\n",id,g->pc,m->pending_cycles,g->xpsr,after.xpsr);
            for(unsigned b=0;b<52;b++) if(actual[b]!=s[b])fprintf(stderr,"offset=%u %x/%x\n",b,actual[b],s[b]);
            abort();
        }
        *m=orig; *g=before;
        assert(!cfg_execute(m,66));
        m->pram[0x590e]^=1; assert(!cfg_execute(m,67)); m->pram[0x590e]^=1;
        m->pram[0x25d4]^=1; assert(!cfg_execute(m,67)); m->pram[0x25d4]^=1;
        m->te_deadline=cycles-1; assert(!cfg_execute(m,67)); *m=orig;
        g->msp=g->psp=0x18000000+k+4; assert(!cfg_execute(m,67)); *g=before;
        g->r[0]=0xff; assert(!cfg_execute(m,67)); *g=before;
    }
    puts("80 GPIO selector paths and guards passed");
#endif
#if H717_NEXT_BOOT || H717_NEXT_RGB
    for(unsigned id=0;id<2048;id++) {
        bool boot=id&1;
        if (boot ? !H717_NEXT_BOOT : !H717_NEXT_RGB) continue;
        uint32_t sp0=0x18001100, pc0=boot?0x291c:0x6e06;
        g->pc=pc0; g->control=id&2; g->msp=g->psp=sp0;
        uint32_t x=0x9e3779b9u*id;
        unsigned pin=(id/2)%80;
        if(pin==0x24)pin=0;
        g->r[0]=boot?pin:x;
        g->r[1]=~x; g->r[2]=x; g->r[3]=x>>2; g->r[4]=id;
        g->r[5]=0x18002000; g->r[7]=x*13; g->lr=(id>>1)%16; g->r[12]=(id>>5)%16;
        for(unsigned i=0;i<32;i++) m->sram[0xedb4+i]=(x>>(i%23))^i;
        g->xpsr=0xf9000000;
        blitter_store32(m->sram+0x1c3ac+(pin>>4)*4,x);
        blitter_store32(m->sram+0x2000,~x);
        blitter_store32(m->sram+0x1120,id&4?x:37);
        blitter_store32(m->sram+0x1128,31);
        memset(m->sram+0x1100-60,0xac,60);
        H717Machine orig=*m; h717_c_registers before=*g;
        unsigned n=0;
        do {
            assert(!h717_step(m,1));
            assert(++n<90);
        } while(g->pc!=(boot?0x294c:0x6c04));
        h717_c_registers expected=*g;
        unsigned cost=m->pending_cycles;
        uint64_t cyc=m->stats.cycles;
        uint8_t mem[60];
        memcpy(mem,m->sram+0x1100-60,60);
        *m=orig; *g=before;
        memset(m->sram+0x1100-60,0xac,60);
        unsigned got=cfg_execute(m,n);
        if(got!=n || memcmp(&expected,g,sizeof expected) ||
           m->pending_cycles!=cost || m->stats.cycles!=cyc ||
           memcmp(mem,m->sram+0x1100-60,60)) {
            fprintf(stderr,"id=%u pc=%x steps=%u/%u cost=%u/%u flags=%x/%x\n",
                    id,pc0,got,n,m->pending_cycles,cost,g->xpsr,expected.xpsr);
            abort();
        }
        *m=orig; *g=before;
        assert(!cfg_execute(m,n-1));
        m->te_deadline=cyc-1; assert(!cfg_execute(m,n)); *m=orig;
        m->pending_cycles=256-cost; assert(!cfg_execute(m,n)); *m=orig;
        if(!boot) {
            blitter_store32(m->sram+0x1128,g->lr);
            assert(!cfg_execute(m,n));
            blitter_store32(m->sram+0x1128,31);
        }
        m->irq_ready=true; assert(!cfg_execute(m,n)); *m=orig;
        m->dma.irq=true; assert(!cfg_execute(m,n)); *m=orig;
        g->itstate=8; assert(!cfg_execute(m,n)); *g=before;
        unsigned off=boot?0x590e:0x6e86;
        m->pram[off]^=1; assert(!cfg_execute(m,n)); m->pram[off]^=1;
        g->msp=g->psp=0x40000000; assert(!cfg_execute(m,n)); *g=before;
        if(boot)g->r[0]=0x24;else g->r[5]=0x40000000;
        assert(!cfg_execute(m,n)); *g=before;
    }
    puts("new guarded paths passed");
#endif
#if H717_CFG_UNPACK
    /* Compare all selector arms, both nibble lanes, both stacks, C-in and
     * signed indexing against thirteen individual interpreter steps. */
    for (unsigned k=0;k<256;k++) {
        *g=(h717_c_registers){.pc=0x6c28,.control=k&2,.msp=0x18001000,
            .psp=0x18001000,.xpsr=0xf9000000u};
        g->r[10]=k%4; g->r[1]=k&32 ? 0u-k : k;
        g->r[8]=k;g->r[9]=(k*17)&255;
        m->pending_cycles=0;m->te_deadline=UINT64_MAX;
        blitter_store32(m->sram+0x1024,0x18004000);
        for(unsigned j=0;j<256;j++)m->sram[0x3f80+j]=(uint8_t)(j*73+k);
        H717Machine orig=*m;h717_c_registers before=*g;
        for(unsigned i=0;i<13;i++)assert(!h717_step(m,1));
        h717_c_registers expected=*g;
        uint32_t cost=m->pending_cycles;
        *m=orig;*g=before;
        assert(cfg_execute(m,13)==13);
        if(memcmp(g,&expected,sizeof expected)||m->pending_cycles!=cost){
            fprintf(stderr,"unpack k=%u xpsr=%08x/%08x cost=%u/%u pc=%x/%x\n",
                k,g->xpsr,expected.xpsr,m->pending_cycles,cost,g->pc,expected.pc);abort();
        }
        *m=orig;*g=before;
        assert(!cfg_execute(m,12));
        m->pending_cycles=256-cost;assert(!cfg_execute(m,13));*m=orig;
        m->te_deadline=m->stats.cycles+cost-1;assert(!cfg_execute(m,13));*m=orig;
        m->dma.irq=true;assert(!cfg_execute(m,13));*m=orig;
        m->irq_ready=true;assert(!cfg_execute(m,13));*m=orig;
        g->itstate=8;assert(!cfg_execute(m,13));*g=before;
        m->pram[0x6c32]^=1;assert(!cfg_execute(m,13));m->pram[0x6c32]^=1;
        blitter_store32(m->sram+0x1024,0x40018000);
        assert(!cfg_execute(m,13) && !memcmp(g,&before,sizeof before));
    }
    puts("256 unpack paths, invalidation, GPIO fallback and events passed");
#endif
    /* Exercise the machine-level wake and reset paths without touching
     * device storage. A pending reset must win over a matching region. */
    for (unsigned rtc=0;rtc<2;rtc++) {
        g->pc=0x6e86;
        m->pmu_sleep=true;
        m->power_down=true;
        m->wake_requested=true;
        assert(sleeping(m) && !cfg_execute(m,32));
        wake(m,rtc!=0);
        assert(!sleeping(m) && !m->wake_requested && !m->pending_cycles);
        assert(g->pc==(read_le32(m->pram+4)&~1u) && g->msp==read_le32(m->pram));
        assert(!g->mode && !g->itstate && g->xpsr==0x01000000);
        g->pc=0x2602;
        m->reset_requested=true;
        uint64_t t=m->stats.cycles;
        assert(!cfg_execute(m,32) && !h717_step(m,1));
        assert(m->stats.cycles==t+1 && !m->reset_requested);
        assert(g->pc==(read_le32(m->pram+4)&~1u));
    }
    puts("RTC, external wake and pending reset passed");
    h717_destroy(m); fclose(f);
    puts("144 differential paths and guards passed");
}
