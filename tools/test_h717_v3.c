/* SPDX-License-Identifier: GPL-3.0-only
 * Read-only Glacier tests. Run with tools/test_h717_v3.sh. */
#include <assert.h>
#include <stdio.h>
#include "h717_machine.c"

static bool rd(void *f, uint32_t off, uint8_t *dst, size_t len)
{
    return !fseek(f, off, SEEK_SET) && fread(dst, 1, len, f) == len;
}

static uint8_t *warm(H717Machine *m, unsigned pc)
{
    size_t off;
    assert(h717_c_xip_offset(pc, m->xip_base, ROM_PAGES * PAGE_SIZE, &off));
    assert(read_flash_page(m, off / PAGE_SIZE));
    return m->flash_page + off % (CACHE_SLOTS * PAGE_SIZE);
}

static void init_poll(H717Machine *m, unsigned off, unsigned level, unsigned pending)
{
    *m->regs = (h717_c_registers){
        .pc=V3_WAIT+off, .xpsr=0xf9000000, .lr=0x1235, .msp=0x18001000,
        .psp=0x18002000, .control=(level ? 2 : 0)
    };
    m->regs->r[7]=0x12345678;
    m->regs->r[12]=0xabababab;
    memset(m->sram,0x53,0x2010);
    blitter_store32(m->sram+0x1c3b0,0);
    m->ports[1].inputs = level ? 1024 : 0;
    m->stats.cycles = m->stats.instructions = 0;
    m->pending_cycles = pending;
    m->bus_pc = 0;
}

/* The reference commits one instruction at a time, including skipped IT. */
static void check_poll(H717Machine *a, H717Machine *b)
{
    init_poll(b,4,1,0);
    assert(b->glacier_2bit_enabled && !v3_poll(b,90));
    uint8_t *code=warm(b,V3_WAIT), *stub=warm(b,V3_STUB);
    assert(v3_wait_code(b));
    for (unsigned i=0; i<42; ++i) {
        uint8_t *p = i<32 ? code+i : stub+i-32;
        *p ^= 1;
        assert(!v3_poll(b,90));
        *p ^= 1;
    }
    ++b->xip_base; assert(!v3_poll(b,90)); --b->xip_base;
    b->overlay[0]=(SavePage){.page=0x8c,.bytes=code};
    b->overlay_count=1; assert(!v3_poll(b,90)); b->overlay_count=0;
    b->te_deadline=10; assert(!v3_poll(b,90)); b->te_deadline=UINT64_MAX;
    b->irq_ready=true; assert(!v3_poll(b,90)); b->irq_ready=false;
    b->dma.irq=1; assert(!v3_poll(b,90)); b->dma.irq=0;
    b->regs->itstate=8; assert(!v3_poll(b,90)); b->regs->itstate=0;
    b->pram[0x25c4]^=1; ++b->pram_generation;
    assert(v3_poll(b,90)==5 && b->regs->pc==0x25c4);
    b->pram[0x25c4]^=1;
    init_poll(b,4,1,0);
    b->pram[0x2600]^=1;
    assert(v3_poll(b,90)==72 && b->regs->pc==0x2600);
    b->pram[0x2600]^=1;
    unsigned tested=0, full=0;
    const unsigned entries[]={4,16,18};
    for (unsigned k=0;k<3;++k) for(unsigned level=0;level<2;++level)
    for (unsigned pend=0;pend<256;pend+=17) for(unsigned budget=1;budget<=90;++budget) {
        unsigned off=entries[k];
        init_poll(a,off,level,pend);
        init_poll(b,off,level,pend);
        unsigned n=v3_poll(b,budget);
        assert(n<=budget && b->pending_cycles<256);
        if (budget==90 && pend==0) {
            unsigned want=off==4 ? (level ? 85 : 83) : 82+(off==16)+(level ? 0 : 4);
            assert(n==want);
            ++full;
        }
        for (unsigned i=0;i<n;++i) assert(h717_step(a,1)==0);
        assert(!memcmp(a->regs,b->regs,sizeof *a->regs));
        assert(a->bus_pc==b->bus_pc && a->stats.instructions==b->stats.instructions);
        assert(a->pending_cycles==b->pending_cycles && a->stats.cycles==b->stats.cycles);
        assert(!memcmp(a->ports,b->ports,sizeof a->ports));
        assert(!memcmp(a->sram,b->sram,SRAM_SIZE));
        ++tested;
    }
    printf("GPIO calls %u, full edges %u, mutation, IRQ/DMA and deadline guards OK\n",tested,full);
}

static void check_render(H717Machine *a, H717Machine *b)
{
    for (unsigned i=0; i<64; ++i) {
        for (unsigned j=0; j<2; ++j) {
            H717Machine *m=j ? b : a;
            init_poll(m,4,0,0);
            h717_c_registers *g=m->regs;
            g->pc=0x6e7a;
            g->lr=i&15;
            g->r[2]=0x1db44000u+i*0x201015u;
            g->r[4]=i%33;
            g->r[5]=0x18000300;
            g->r[10]=i&3;
            g->r[11]=4;
            g->r[12]=0xc55a;
            blitter_store32(m->sram+0x1020,32-i%33);
            blitter_store32(m->sram+0x1024,0x18000000);
            blitter_store32(m->sram+0xedb4+2*g->lr,0xafe2u*i);
        }
        unsigned n=cfg_execute(b,55);
        assert(n==3);
        if (i==0) b->pram[0x6c28]^=1;
        n+=v3_follow(b,0x6e7a,55-n);
        if (i==0) b->pram[0x6c28]^=1;
        assert(n==(i ? 55 : 42));
        for(unsigned j=0;j<n;++j) assert(h717_step(a,1)==0);
        assert(!memcmp(a->regs,b->regs,sizeof *a->regs));
        assert(a->bus_pc==b->bus_pc && a->stats.instructions==b->stats.instructions);
        assert(a->pending_cycles==b->pending_cycles && a->stats.cycles==b->stats.cycles);
        assert(!memcmp(a->sram,b->sram,SRAM_SIZE));
    }
    puts("64 palette/blend/store/unpack cases, including invalidation before unpack OK");
}

static void check_boot(H717Machine *m)
{
    static uint8_t image[65536] = {[2]=1,[3]=32,[4]=0x41,[7]=8,[65]=0xbf,
                                  [66]=1,[67]=0x20,[68]=0xfe,[69]=0xe7};
    h717_c_ram_bus bus={0};
    assert(boot_is_default(image));
    for(unsigned custom=0;custom<2;++custom) {
        if (custom) {
            image[65535]=0xab; image[32768]=7;
            assert(!boot_is_default(image));
            m->boot_image=image;
        }
        for(unsigned hide=0;hide<2;++hide) {
            m->boot_rom_hidden=hide;
            for(unsigned p=0;p<65536;++p) {
                uint32_t val=0,expect=0;
                for(unsigned i=0;i<4 && p+i<65536;++i) {
                    unsigned j=p+i;
                    if(hide && j>=0x8000 && j<0xc000) j &= 0x3fff;
                    expect |= (uint32_t)image[j]<<(8*i);
                }
                assert(access_memory(m,&bus,boot_rom_base+p,4,false,&val));
                assert(val==expect);
            }
        }
    }
    m->boot_image=NULL;
    puts("Boot image, hidden alias, custom tail and end-of-ROM reads OK");
}

static void check_xip(void)
{
    uint8_t page[4096]={0};
    uint32_t r[13]={0};
    /* ADD r0,#1 followed by a backward branch to the previous halfword. */
    page[8]=1;page[9]=0x30;page[10]=0xfd;page[11]=0xe7;
    h717_c_state x={.r=r,.pc=0x10000002};
    h717_c_run_xip_chain(&x,page,10,NULL,0,10,6);
    assert(x.steps==4 && x.cycles==6 && r[0]==2 && x.pc==0x10000002);
    x.pc=0x10000000;
    h717_c_run_xip_chain(&x,page,10,NULL,0,10,10);
    assert(x.steps==1 && x.pc==0x0ffffffe);
    x.pc=0x100ffffe;
    h717_c_run_xip_chain(&x,page,8,NULL,0,10,10);
    assert(x.steps==1 && x.pc==0x10100000);
    page[4095]=0xf0;
    x.pc=0x10002ffe;
    h717_c_run_xip_chain(&x,page,4094,NULL,0,10,10);
    assert(!x.steps && !x.cycles && x.pc==0x10002ffe);
    puts("XIP backward edge, nonaligned mapping and wide page boundary OK");
}

int main(int argc,char **argv)
{
    assert(argc==2);
    FILE *f=fopen(argv[1],"rb");
    assert(f && !fseek(f,0,SEEK_END));
    long size=ftell(f);
    H717Machine *a=h717_create_reader(rd,f,size), *b=h717_create_reader(rd,f,size);
    assert(a && b);
    check_poll(a,b);
    check_render(a,b);
    check_boot(a);
    check_xip();
    h717_destroy(a);h717_destroy(b);fclose(f);
}
