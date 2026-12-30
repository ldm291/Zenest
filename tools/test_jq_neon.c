/* SPDX-License-Identifier: GPL-3.0-only
 * Compare a full Neon GPIO call against the original interpreter. */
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
    FILE *fp=fopen(argv[1],"rb");
    assert(fp && !fseek(fp,0,SEEK_END));
    H717Machine *a=h717_create_reader(rd,fp,ftell(fp));
    assert(!fseek(fp,0,SEEK_END));
    H717Machine *b=h717_create_reader(rd,fp,ftell(fp));
    assert(a && b);
    unsigned paths=0,guards=0;
    for (unsigned w=0;w<2;w++) {
        unsigned pc=w?0x291c:0x25c4,n=w?63:67,cc=w?106:112;
        for (unsigned id=0;id<80;id++) {
            for(unsigned j=0;j<2;j++) {
                H717Machine *m=j?b:a;
                *m->regs=(h717_c_registers){.pc=pc,.lr=0x1235,.control=id&2,
                    .xpsr=0xf9000000,.msp=0x18001100,.psp=0x18001100};
                uint32_t *r=m->regs->r;
                r[0]=0xabc00000u|id;
                r[1]=id+11; r[2]=id+19; r[3]=id*71273; r[7]=0xdeadbeef;
                memset(m->sram+0x1000,0xac,256);
                blitter_store32(m->sram+0x1bacc+(id>>4)*4,id*2654435761u);
                m->pending_cycles=0;m->stats.cycles=0;m->stats.instructions=0;
                m->te_deadline=UINT64_MAX;
                h717_jq_select(1);
                assert(!cfg_execute(m,n));
                h717_jq_select(5);
                if (id==0x24) {assert(!cfg_execute(m,n));continue;}
                if(!j) {
                    for(unsigned k=0;k<n;k++) assert(!h717_step(m,1));
                    continue;
                }
                assert(!cfg_execute(m,n-1));
                m->te_deadline=cc-1;assert(!cfg_execute(m,n));
                m->te_deadline=cc;
                m->irq_ready=true;assert(!cfg_execute(m,n));m->irq_ready=false;
                m->dma.irq=1;assert(!cfg_execute(m,n));m->dma.irq=0;
                m->regs->itstate=8;assert(!cfg_execute(m,n));m->regs->itstate=0;
                if(!id) {
                    for(unsigned k=0;k<256+(w?48:60);k++) {
                        uint8_t *byte=m->pram+(k<256?0x5cec+k:pc+k-256);
                        *byte^=1;
                        assert(!cfg_execute(m,n));
                        *byte^=1;
                        ++guards;
                    }
                }
                assert(cfg_execute(m,n)==n);
            }
            if(id==0x24) continue;
            assert(!memcmp(a->regs,b->regs,sizeof *a->regs));
            assert(a->bus_pc==b->bus_pc && a->stats.cycles==b->stats.cycles);
            assert(a->pending_cycles==b->pending_cycles && a->stats.instructions==b->stats.instructions);
            assert(!memcmp(a->sram,b->sram,SRAM_SIZE));
            paths++;
        }
    }
    printf("Neon %u paths, %u PRAM byte guards, fallback + peripheral boundaries matched\n",paths,guards);
    h717_destroy(a);h717_destroy(b);fclose(fp);
}
