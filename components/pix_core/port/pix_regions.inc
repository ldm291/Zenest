/* SPDX-License-Identifier: GPL-3.0-only
 * Fold whole paths only at taken branch destinations, after the native,
 * debugger, page and IT guards. Return sequential byte and cycle counts.
 * No caching of pointers or signatures across mappings or writes. */
#ifdef PIX_SYS_AB
static unsigned px_regions_on, px_folded[4];
void pix_regions_select(int enabled)
{
    px_regions_on=enabled;
    memset(px_folded,0,sizeof px_folded);
}
void pix_regions_counts(unsigned *out) { memcpy(out,px_folded,sizeof px_folded); }
#define PX_FOLD(i,bytes,ticks) do { px_folded[i]+=(ticks); return ((bytes)<<8)|(ticks); } while(0)
#else
#define px_regions_on 1
#define PX_FOLD(i,bytes,ticks) return ((bytes)<<8)|(ticks)
#endif
#if PIX_NR
#ifdef PIX_SYS_AB
static unsigned px_nr_on,px_context;
void pix_nr_select(unsigned on) { px_nr_on=on;px_context=0; }
unsigned pix_nr_count(void) { return px_context; }
#define PX_CONTEXT(n) (px_context+=(n))
#else
#define px_nr_on 1
#define PX_CONTEXT(n) ((void)0)
#endif
/* PendSV caller only. The BL, scheduler and exception return remain outside.
 * Only direct SRAM hits, no page fault, MMIO, watched store or pending IRQ. */
/* RAM ranges from pix_machine.c. Exception MSP and thread PSP need
 * not be in the same bank. Keep each whole span inside a single bank. */
static inline int px_ram_span(uint32_t a,unsigned n)
{
    return a-0x18000000u<=0x40000u-n || a-0x30000000u<=0x800000u-n;
}
static unsigned pix_context(uint32_t pc,const uint8_t *p,unsigned n)
{
    static const uint16_t save[]={0xf3ef,0x8009,0xf3bf,0x8f6f,0x4b0f,0x681a,
        0xe920,0x0ff0,0x6010,0xb508,0xf04f,0x0030,0xf380,0x8811,0xf3bf,0x8f4f,0xf3bf,0x8f6f};
    static const uint16_t load[]={0xf04f,0x0000,0xf380,0x8811,0xe8bd,0x4008,
        0x6819,0x6808,0xe8b0,0x0ff0,0xf380,0x8809,0xf3bf,0x8f6f};
    uint32_t *r=cpu.r,sp=r[13];
    if(!px_nr_on || cpu.ipsr!=14 || (sp&3) || !px_ram_span(sp,8) || irq_any()) return 0;
    if(pc==0x330 || pc==0x334) {
        /* A cold instruction page executes MRS in the interpreter. At
         * 0x334 use its live r0, even on a direct branch into the suffix. */
        unsigned skip=pc==0x334;
        p-=4*skip; /* Both start PCs are in the same 4 KiB page. */
        if(n<11-skip || memcmp(p,save,sizeof save) || LD32(p+0x48)!=RTOS_VARS) return 0;
        const uint8_t *vars=ptr(RTOS_VARS,4);
        if(!vars) return 0;
        uint32_t task=LD32(vars),dst=(skip?r[0]:cpu.psp_bank)-32;
        if(((task|dst)&3) || !px_ram_span(task,4) || !px_ram_span(dst,32) || !px_ram_span(sp-8,8)) return 0;
        uint8_t *a=wptr_fast(dst,32),*b=wptr_fast(task,4),*c=wptr_fast(sp-8,8);
        if(!a || !b || !c) return 0;
        memcpy(a,r+4,32);
        ST32(b,dst); ST32(c,RTOS_VARS); ST32(c+4,r[14]);
        r[0]=cpu.basepri=48; r[2]=task; r[3]=RTOS_VARS; r[13]=sp-8;
        PX_CONTEXT(11-skip);
        return ((sizeof save-4*skip)<<8)|(11-skip);
    }
    if(n<8 || memcmp(p,load,sizeof load)) return 0;
    const uint8_t *stk=ptr(sp,8),*vars=ptr(RTOS_VARS,4);
    if(!stk || LD32(stk)!=RTOS_VARS || !vars) return 0;
    uint32_t task=LD32(vars);
    if((task&3) || !px_ram_span(task,4)) return 0;
    const uint8_t *tcb=ptr(task,4);
    if(!tcb) return 0;
    uint32_t src=LD32(tcb);
    if((src&3) || !px_ram_span(src,32)) return 0;
    const uint8_t *frame=ptr(src,32);
    if(!frame) return 0;
    cpu.basepri=0; r[13]=sp+8; r[14]=LD32(stk+4); r[3]=RTOS_VARS;
    r[1]=task; memcpy(r+4,frame,32); r[0]=cpu.psp_bank=src+32;
    PX_CONTEXT(8);
    return (sizeof load<<8)|8;
}
#endif
static const uint16_t px_norm_code[]={0xfab0,0xf380,0xfa10,0xf103,0xd00a,0xf1c3,0x031d,
            0xf503,0x6380,0xea4f,0x5041,0xea4f,0x5203,0xeb02,0x21d1};
static const uint16_t px_bits_code[]={0xea4f,0x5311,0xf5a3,0x6380,0xf1d3,0x031e,
            0xbfa8,0xf1d3,0x0c20,0xdb08,0xf04f,0x4200,0xea42,0x22c1,0xea52,
            0x5250,0xfa32,0xf003};
static const uint16_t px_enter_code[]={0x2030,0xf380,0x8811,0xf3bf,0x8f4f,0xf3bf,
            0x8f6f,0x4934,0x6848,0x1c40,0x6048,0x2801};
static const uint16_t px_leave_code[]={0x492a,0x6848,0x2800,0xd006,0x1e40,0x6048,0x2800};
static __attribute__((noinline)) unsigned pix_region(uint32_t pc,const uint8_t *p,unsigned left_in)
{
    uint32_t *r=cpu.r;
    if (!px_regions_on || cpu.itstate || attn) return 0;
    switch (pc) {
#if PIX_NR
    case 0x330: case 0x334: case 0x358: return pix_context(pc,p,left_in);
#endif
    case 0xa924: {
        /* CLZ, LSLS, untaken BEQ and mantissa/exponent packing.
         * Zero takes a different path. LSLS #0 preserves incoming C. */
        uint32_t a=r[0];
        if (!a || left_in<8 || memcmp(p,px_norm_code,sizeof px_norm_code)) return 0;
        unsigned shift=__builtin_clz(a);
        uint32_t norm=a<<shift;
        NZ(norm);
        if (shift) cpu.c=(a>>(32-shift))&1;
        r[3]=1053-shift; r[2]=r[3]<<20;
        r[0]=norm<<21; r[1]=r[2]+(norm>>11);
        PX_FOLD(0,sizeof px_norm_code,8);
    }
    case 0xa89c: {
        /* Only the GE path of the single-instruction IT, BLT untaken.
         * Both signed differences fit. ORRS supplies C when LSRS shifts 0. */
        uint32_t hi=r[1],lo=r[0],shift=1054u-(hi>>20);
        if (shift>32 || left_in<10 || memcmp(p,px_bits_code,sizeof px_bits_code)) return 0;
        uint32_t bits=0x80000000u|(hi<<11)|(lo>>21);
        cpu.v=0; cpu.c=shift ? (bits>>(shift-1))&1 : (lo>>20)&1;
        r[12]=32-shift; r[3]=shift; r[2]=bits;
        r[0]=shift==32 ? 0 : bits>>shift;
        NZ(r[0]);
        PX_FOLD(1,sizeof px_bits_code,10);
    }
    case 0x4e12: case 0x4e4a: {
        /* Never consume the conditional exit, exception return or MMIO.
         * The entry MSR must take exactly the no-pending FAST_SYS path.
         * Both literals live at 4ef4. Reject write watches and aliases. */
        int inc=pc==0x4e12;
        if (inc ? (left_in<9 || memcmp(p,px_enter_code,sizeof px_enter_code) || irq_any()) :
                  (left_in<7 || memcmp(p,px_leave_code,sizeof px_leave_code))) return 0;
        const uint8_t *lit=ptr(0x4ef4,4);
        if (!lit) return 0;
        uint32_t base=LD32(lit);
        if ((base&3) || (base>>16)!=0x3000) return 0;
        uint8_t *word=wptr_fast(base+4,4);
        if (!word || word!=ptr(base+4,4)) return 0;
        uint32_t old=LD32(word);
        if (!inc && !old) return 0;
        if (inc) cpu.basepri=0x30;
        r[1]=base; r[0]=inc ? old+1 : old-1;
        ST32(word,r[0]);
        add_c(r[0],~(uint32_t)inc,1,1);
        if (inc) PX_FOLD(2,sizeof px_enter_code,9);
        PX_FOLD(3,sizeof px_leave_code,7);
    }
    default: return 0;
    }
}
#undef PX_FOLD
