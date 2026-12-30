/* SPDX-License-Identifier: GPL-3.0-only
 * Compare the timed inner loop with CX at each *return*, including short
 * budgets near tick boundaries. Do not compare host-only metric counters. */
#include <assert.h>
#include <stdio.h>
#include "h717_machine.c"

static bool reader(void *f, uint32_t off, uint8_t *dst, size_t n)
{
    return !fseek(f,off,SEEK_SET) && fread(dst,1,n,f)==n;
}

int main(int argc,char **argv)
{
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb");
    assert(f && !fseek(f,0,SEEK_END));
    H717Machine *m=h717_create_reader(reader,f,ftell(f));
    assert(m && m->glacier_2bit_enabled);
    m->dispatch_batch=true;
    h717_c_registers *g=m->regs;
    for (unsigned i=0;i<4096;i++) {
        *g=(h717_c_registers){.pc=0x648c,.xpsr=0x11000000,.msp=0x18001000};
        g->r[5]=0x18002000;
        g->r[8]=i&7;
        g->r[11]=3+i%50;
        g->r[1]=(i%3)-1;
        g->r[2]=i*0x527b43u;
        blitter_store32(m->sram+0x1024,0x18003000);
        blitter_store32(m->sram+0x1028,i%5);
        memset(m->sram+0x2ff0,i,64);
        memset(m->sram+0x2000,5,128);
        blitter_store32(m->sram+0xedb4,i*0x10023u);
        blitter_store32(m->sram+0xedb8,~(i*0x30001u));
        m->pending_cycles=(i*17)%256;
        m->te_deadline=m->stats.cycles+(i%127);
        if (i%13==0) m->dma.irq=1;
        if (i%17==0) g->itstate=8;
        unsigned left=2+i%141;
        unsigned n=h717_c_machine_try_glacier_2bit(m,left);
        assert(n<=left && !m->stats.error);
        printf("%u %u %llu %u %x %x %x",i,n,(unsigned long long)m->stats.cycles,
               m->pending_cycles,m->bus_pc,g->pc,g->xpsr);
        for (unsigned k=0;k<13;k++) printf(" %x",g->r[k]);
        printf(" %x %x %x\n",g->lr,g->msp,crc32(m->sram+0x2000,128));
        m->dma.irq=0;
    }
#if H717_V2_INNER
    g->pc=0x648c;g->r[10]=0;g->r[11]=8;g->itstate=0;
    m->pending_cycles=0;m->te_deadline=m->stats.cycles+100;
    assert(glacier_pram_matches(m));
    m->pram[0x64d8]^=1;
    ++m->pram_generation;
    assert(!pair_v2(m,0x648c,100));
#endif
    h717_destroy(m);
    fclose(f);
}
