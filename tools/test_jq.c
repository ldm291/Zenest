/* SPDX-License-Identifier: GPL-3.0-only
 * Read-only ROM. Exercise the actual page fill, not a mock decoder. */
#include <assert.h>
#include <stdio.h>
#include "h717_machine.c"
typedef struct { FILE *fp; unsigned mode, calls, large; } Reader;
static bool rd(void *p,uint32_t o,uint8_t *dst,size_t len)
{
    Reader *r=p;
    ++r->calls;
    if (len>4096 && r->mode) {
        ++r->large;
        if (r->mode==2) return false;
    }
    if (fseek(r->fp,o,SEEK_SET) || fread(dst,1,len,r->fp)!=len) return false;
    if ((len>4096 && r->mode==3) || r->mode==4) memset(dst,0,len);
    return true;
}
static H717Machine *make(Reader *r)
{
    r->mode=0;
    assert(!fseek(r->fp,0,SEEK_END));
    H717Machine *m=h717_create_reader(rd,r,ftell(r->fp)); assert(m);
    r->large=r->calls=0;
    return m;
}
static void test_read(Reader *r)
{
    uint8_t ref[32][4096];
    h717_jq_select(0);
    H717Machine *m=make(r);
    for (unsigned i=0;i<32;i++) memcpy(ref[i],read_flash_page(m,i),4096);
    assert(r->calls==32);
    h717_destroy(m);
    h717_jq_select(2);
    for (unsigned k=1;k<=3;k++){
        m=make(r);r->mode=k;
        for(unsigned i=0;i<32;i++) {
            const uint8_t *p=read_flash_page(m,i);
            assert(p && !memcmp(ref[i],p,4096));
        }
        assert(r->large && !m->stats.error);
        assert(k==1 ? r->calls<32 : m->span_disabled);
        assert(read_flash_page(m,4094) && read_flash_page(m,4095));
        printf("mode=%u reader=%u bulk=%u OK\n",k,r->calls,r->large);
        h717_destroy(m);
    }
    m=make(r); r->mode=4;
    assert(!read_flash_page(m,0) && m->stats.error && m->flash_tags[0]==SIZE_MAX);
    h717_destroy(m);
    m=make(r);
    assert(read_flash_page(m,0));
    memset(m->index+24,0xff,4);
    assert(read_flash_page(m,1));
    assert(!read_flash_page(m,2) && m->flash_tags[2]==SIZE_MAX);
    h717_destroy(m);
}
static void test_paths(Reader *r)
{
    H717Machine *a=make(r),*b=make(r);
    for (unsigned k=0;k<1024;k++) {
        unsigned n=(k%9+1)*5;
        if(k&1)n=26;
        for (unsigned j=0;j<2;j++) {
            H717Machine *m=j?b:a;
            h717_c_registers *g=m->regs;
            *g=(h717_c_registers){.pc=k&1?0x3cdc:0xaee,.msp=0x18001000,
                .lr=~(k*177u),.xpsr=(k%5?0x31000000:0x01000000)};
            g->r[0]=0x18002000;g->r[1]=k%4?k*17u:(k%31)+1;
            g->r[2]=k;g->r[3]=k*101u;g->r[12]=k^65535;
            blitter_store32(m->sram+0x1020,0x18002000);
            memset(m->sram+0x2000,0xab,512);
            m->sram[0x2014]=0;m->sram[0x201a]=k%3?16:32;
            m->pending_cycles=k%256;
            m->stats.cycles=0;m->stats.instructions=0;
            m->te_deadline=UINT64_MAX;
            h717_jq_select(j);
            /* Keep the fall-through tail outside the comparison. */
            if (!(k&1) && (g->r[1]<n/5*32 || !(g->xpsr&0x20000000))) n=5;
            assert(!h717_step(m,n));
        }
        assert(!memcmp(a->regs,b->regs,sizeof *a->regs));
        assert(a->stats.cycles==b->stats.cycles && a->pending_cycles==b->pending_cycles);
        assert(a->stats.instructions==b->stats.instructions && a->bus_pc==b->bus_pc);
        assert(!memcmp(a->sram,b->sram,SRAM_SIZE));
    }
    h717_c_registers *g=b->regs;
    *g=(h717_c_registers){.pc=0xaee,.xpsr=0x21000000};
    g->r[0]=0x18001000; g->r[1]=192;
    b->pending_cycles=0;b->te_deadline=b->stats.cycles+10;
    assert(!cfg_execute(b,50));
    b->te_deadline++;
    assert(cfg_execute(b,50)==5);
    b->te_deadline=UINT64_MAX;
    b->irq_ready=true;assert(!cfg_execute(b,50));b->irq_ready=false;
    g->itstate=8;assert(!cfg_execute(b,50));g->itstate=0;
    b->dma.irq=1;assert(!cfg_execute(b,50));b->dma.irq=0;
    g->r[0]=0x40000000;assert(!cfg_execute(b,50));g->r[0]=0x18001000;
    b->pram[0xaf4]^=1; b->pram_generation++;
    assert(!cfg_execute(b,50));
    h717_destroy(a);h717_destroy(b);
    puts("1024 paired states, NZCV, DMA, IRQ, deadlines, MMIO, IT, PRAM OK");
}
int main(int argc,char **argv)
{
    assert(argc==2);
    Reader r={.fp=fopen(argv[1],"rb")};assert(r.fp);
    test_read(&r);
    test_paths(&r);
    fclose(r.fp);
}
