/* SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <assert.h>
#include "h717_machine.c"
static bool rd(void *fp,uint32_t off,uint8_t *dst,size_t len)
{
    return !fseek(fp,off,SEEK_SET) && fread(dst,1,len,fp)==len;
}
int main(int argc,char **argv)
{
    assert(argc==2);
    FILE *fp=fopen(argv[1],"rb"); assert(fp && !fseek(fp,0,SEEK_END));
    long len=ftell(fp);
    H717Machine *a=h717_create_reader(rd,fp,len), *b=h717_create_reader(rd,fp,len);
    assert(a && b);
    for(unsigned i=0;i<128;i++) {
        for(unsigned j=0;j<2;j++) {
            H717Machine *m=j?b:a;
            *m->regs=(h717_c_registers){.pc=0x2600,.lr=0x25e9,.control=i&2,
                .xpsr=0xf9000000,.msp=0x18001100,.psp=0x18001100};
            uint32_t *r=m->regs->r;
            r[0]=0x300000+(i%3)*0x20000+(i%32)*4; r[1]=0x42000000;
            m->ports[i%3].inputs=i&32 ? 0xffff : 0;
            memset(m->sram+0x1100,0xac,24);
            blitter_store32(m->sram+0x1114,0x10003123);
            m->pending_cycles=0;m->stats.cycles=0;m->stats.instructions=0;
            m->te_deadline=UINT64_MAX;
            h717_jq_select(5);
            assert(!cfg_execute(m,10));
            if(!j) {
                for(unsigned k=0;k<10;k++) assert(!h717_step(m,1));
                continue;
            }
            h717_jq_select(13);
            assert(!cfg_execute(m,9));
            m->te_deadline=14; assert(!cfg_execute(m,10));m->te_deadline=15;
            m->irq_ready=true; assert(!cfg_execute(m,10));m->irq_ready=false;
            m->dma.irq=1; assert(!cfg_execute(m,10));m->dma.irq=0;
            m->regs->itstate=8;assert(!cfg_execute(m,10));m->regs->itstate=0;
            m->pending_cycles=241;assert(!cfg_execute(m,10));m->pending_cycles=0;
            blitter_store32(m->sram+0x1114,0xfffffff9);
            assert(!cfg_execute(m,10)); blitter_store32(m->sram+0x1114,0x10003123);
            r[1]=0;assert(!cfg_execute(m,10));r[1]=0x42000000;
            for(unsigned k=0;k<26;k++) {
                m->pram[0x2600+k]^=1;assert(!cfg_execute(m,10));m->pram[0x2600+k]^=1;
            }
            assert(cfg_execute(m,10)==10);
        }
        assert(!memcmp(a->regs,b->regs,sizeof *a->regs));
        assert(a->bus_pc==b->bus_pc && a->stats.cycles==b->stats.cycles);
        assert(a->pending_cycles==b->pending_cycles && a->stats.instructions==b->stats.instructions);
        assert(!memcmp(a->ports,b->ports,sizeof a->ports));
        assert(!memcmp(a->sram,b->sram,SRAM_SIZE));
    }
    if(read_le32(b->pram+0x6cd0)==0x682a980au) {
        for(unsigned i=0;i<6;i++) {
            H717Machine *m=b;
            *m->regs=(h717_c_registers){.pc=i==0?0x2600:0x6cd0,.lr=3,
                .msp=0x18001100,.xpsr=0x01000000};
            uint32_t *r=m->regs->r;
            r[0]=0x300000; r[1]=0x42000000; r[5]=0x18001300; r[12]=2;
            memset(m->sram+0x1100,0,128);
            blitter_store32(m->sram+0x1114,0x6e07);
            m->pending_cycles=0; m->stats.cycles=0; m->stats.instructions=0;
            m->te_deadline=i==3?8:UINT64_MAX;
            h717_jq_select(13);
            if(i==4) m->pram[0x6eda]^=1;
            if(i==5) m->pending_cycles=230;
            unsigned n=i==0?68:i==2?61:62;
            /* With 26 cycles to the tick the 58-instruction edge must
             * decline. After the tick the 28-instruction suffix is legal. */
            assert(!h717_step(m,n));
            if(i==4) m->pram[0x6eda]^=1;
            assert(jq_chain==(i==1?58:i==5?28:0));
            if(i==5) assert(m->pending_cycles==48 && m->regs->pc==0x6c04);
            if(i==3) assert(m->stats.instructions==4 && m->regs->pc==0x6e06);
        }
        puts("Direct blend edge, indirect POP, deadline, short slice, PRAM and tick guards OK");
    }
    puts("128 GPIO paths + code, budget, deadline, DMA, IT, IRQ, exception guards OK");
    h717_destroy(a); h717_destroy(b); fclose(fp);
}
