/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdio.h>
#include "h717_machine.c"

static bool image(void *f,uint32_t offset,uint8_t *buf,size_t n)
{
    return !fseek(f,offset,SEEK_SET) && fread(buf,1,n,f)==n;
}

static void unpack(H717Machine *m)
{
    h717_c_registers *g=m->regs;
    m->dispatch_batch=true;
    m->glacier_2bit_enabled=false;
    for (unsigned i=0;i<128;i++) {
        g->pc=0x64a4;
        g->msp=0x18001000;
        g->mode=g->itstate=g->control=0;
        g->r[1]=(i&15)-8u;
        g->r[8]=(i>>2)*2;
        g->r[10]=i%4;
        g->xpsr=(i<<28)|0x09000000u;
        m->pending_cycles=0;
        m->te_deadline=m->stats.cycles+19;
        blitter_store32(m->sram+0x1024,0x18002000);
        memset(m->sram+0x1ff0,i*31,32);
        h717_c_registers before=*g;
        assert(!cfg_execute(m,15));
        m->te_deadline--;
        assert(!cfg_execute(m,16));
        m->te_deadline++;
        m->pram[0x64ce]^=1;
        assert(!cfg_execute(m,16));
        m->pram[0x64ce]^=1;
        m->dma.irq=1;
        assert(!cfg_execute(m,16));
        m->dma.irq=0;
        g->itstate=8;
        assert(!cfg_execute(m,16));
        g->itstate=0;
        m->pending_cycles=237;
        assert(!cfg_execute(m,16));
        m->pending_cycles=0;
        blitter_store32(m->sram+0x1024,0x40000000);
        assert(!cfg_execute(m,16));
        blitter_store32(m->sram+0x1024,0x18002000);
        assert(!memcmp(g,&before,sizeof before));
        H717Machine original=*m;
        assert(cfg_execute(m,16)==16);
        h717_c_registers after=*g;
        uint64_t cycles=m->stats.cycles;
        *m=original;
        *g=before;
        for (unsigned j=0;j<16;j++) assert(!h717_step(m,1));
        assert(!memcmp(g,&after,sizeof after));
        assert(cycles==m->stats.cycles && m->pending_cycles==19 && m->bus_pc==0x64d0);
    }
}

int main(int argc,char **argv)
{
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb");
    assert(f && !fseek(f,0,SEEK_END));
    H717Machine *m=h717_create_reader(image,f,ftell(f));
    assert(m);
    unpack(m);
    h717_destroy(m);
    fclose(f);
    puts("128 unpack cases, budget, deadline, DMA, IT, PRAM, MMIO OK");
}
