/* SPDX-License-Identifier: GPL-3.0-only
 * Hand translation of Glacier's two-index path. Single-owner benchmark. */
#ifdef H717_REGION_AB
static bool region_on;
static unsigned probes, accepts, translated;
void h717_region_start(bool on) { region_on=on; probes=accepts=translated=0; }
void h717_region_counts(unsigned *v) { v[0]=probes;v[1]=accepts;v[2]=translated; }

#endif

static __attribute__((noinline)) unsigned region2(H717Machine *m,unsigned budget)
{
    h717_c_registers *g=m->regs;
    uint32_t *r=g->r;
    bool store=g->pc==0x648c;
    bool prefix=store||g->pc==0x648e;
    unsigned cost=prefix?27:17, steps=prefix?23:13;
    if(store){cost+=2; ++steps;}
#ifdef H717_REGION_AB
    ++probes;
#endif
    if (budget<steps || !can_run_2bit(m,cost) || r[10]>3 ||
        (prefix && (r[11]<3 || r[11]>INT32_MAX)) ||
        m->stats.cycles>=m->te_deadline || m->te_deadline-m->stats.cycles<cost ||
        !glacier_pram_matches(m)) return 0;
    uint32_t sp=(g->control&2)?g->psp:g->msp;
    if ((sp&3) || sp>UINT32_MAX-36) return 0;
    const uint8_t *stack=pair_sram(m,sp+36,4);
    if (!stack) return 0;
    uint8_t *dst=store?pair_sram(m,r[5],4):NULL;
    if(store && (!dst || (r[5]&3) || dst==stack))return 0;
    uint32_t src=read_le32(stack);
    uint32_t a=prefix?r[1]+1:r[9], b=prefix?r[1]+2:r[1], x=r[8]+(prefix?4:0);
    const uint8_t *p=pair_sram(m,src+(uint32_t)((int32_t)a>>2),1);
    const uint8_t *q=pair_sram(m,src+(uint32_t)((int32_t)b>>2),1);
    if (!p || !q) return 0;
    /* Reject aliasing with either source byte before the first side effect. */
    if(store){
        if((p>=dst && p<dst+4)||(q>=dst && q<dst+4))return 0;
        blitter_store32(dst,r[2]);
    }
    /* 64d4 TBB uses PC+4 and an unsigned byte offset in halfwords. */
    uint32_t target=0x64d8+2u*m->pram[0x64d8+r[10]];
    unsigned shift=(x+2)&6, value=*q>>shift;
    bool carry=shift?((*q>>(shift-1))&1):((b>>1)&1);
    uint32_t v=prefix?0:g->xpsr&0x10000000u;
    if (prefix) { --r[11]; r[5]+=4; r[8]=x; r[9]=a; r[1]=b; }
    r[0]=src; r[2]=value; r[3]=shift; r[12]=(*p>>(x&6))&3;
    g->lr=value&3;
    renderer_flags(g,value,carry);
    g->xpsr|=v;
    g->pc=target;
    m->bus_pc=0x64d4;
    m->stats.instructions+=steps;
    finish_machine_cycles(m,cost);
#ifdef H717_REGION_AB
    ++accepts; translated+=steps;
#endif
    return steps;
}
#if defined(ESP_PLATFORM) && defined(H717_REGION_AB)
/* Checkpoint-only placement, before the first step. Never evict DMA buffers. */
int h717_region_place(H717Machine *m,bool promote)
{
    if (esp_ptr_internal(m->pram)) return 1;
    if (!promote || heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT)<2*PRAM_SIZE) return 0;
    uint8_t *p=heap_caps_malloc(PRAM_SIZE,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
    if (!p) return 0;
    memcpy(p,m->pram,PRAM_SIZE);
    uint8_t *old=m->pram;
    m->pram=p;
    h717_c_ram_free(old,PRAM_SIZE);
    return 1;
}
#endif
