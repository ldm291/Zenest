/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdio.h>
#include "pix_cpu.c"
static uint32_t vars[1024], code[1024], data[1024], saved[1024], msp[1024], saved_msp[1024];
static const uint16_t out_ops[]={0xf3ef,0x8009,0xf3bf,0x8f6f,0x4b0f,0x681a,0xe920,0x0ff0,0x6010,0xb508,0xf04f,0x0030,0xf380,0x8811,0xf3bf,0x8f4f,0xf3bf,0x8f6f};
static const uint16_t in_ops[]={0xf04f,0x0000,0xf380,0x8811,0xe8bd,0x4008,0x6819,0x6808,0xe8b0,0x0ff0,0xf380,0x8809,0xf3bf,0x8f6f};
int main(void)
{
    pix_sys_select(1); pix_fetch_select(1); pix_branch_select(1); pix_v2_select(1);
    pix_umull_select(1); pix_regions_select(1);
    for(int kcase=0;kcase<3;kcase++) {
        int load=kcase==1, suffix=kcase==2;
        unsigned pc=load?0x358:suffix?0x334:0x330, limit=load?8:suffix?10:11;
        uint8_t *p=(uint8_t*)code+pc;
        memcpy(p-4*suffix,load?in_ops:out_ops,load?sizeof in_ops:sizeof out_ops);
        ST16(p-6,0xe001);
        for(unsigned split=0;split<2;split++) for(unsigned i=0;i<64;i++) for(unsigned n=1;n<=limit;n++) {
            __typeof__(cpu) ref;
            unsigned after=0;
            for(int on=0;on<2;on++) {
                memset(&cpu,0,sizeof cpu); arm_tlb_flush(); attn=0;
                tlb[TLB_IX(0)]=(Tlb){0,0,(uint8_t*)code};
                const uint32_t base=split?0x30011000:0x30001000;
                tlb[TLB_IX(base)]=(Tlb){base,base,(uint8_t*)data};
                /* Party puts the exception stack in a separate RAM bank. */
                memset(msp,0x5a,sizeof msp);
                if(split) tlb[TLB_IX(0x18014000)]=(Tlb){0x18014000,0x18014000,(uint8_t*)msp};
                code[0x378/4]=RTOS_VARS;
                if(split) {
                    tlb[TLB_IX(RTOS_VARS)]=(Tlb){0x30001000,0x30001000,(uint8_t*)vars};
                    vars[0x2e4/4]=base+0x500;
                }
                for(int j=0;j<1024;j++) data[j]=i*0x7654321u+j;
                data[0x2e4/4]=base+0x500; data[0x500/4]=base+0x600;
                uint32_t *sp=split?msp+0xcb8/4:data+0x700/4;
                sp[0]=RTOS_VARS;sp[1]=0xfffffffd;
                for(unsigned k=0;k<13;k++) cpu.r[k]=i*234567u+k;
                cpu.r[13]=split?0x18014cb8:base+0x700;cpu.r[14]=0xfffffffd;cpu.psp_bank=base+((split && suffix)?0x660:0x620);
                if(suffix) cpu.r[0]=base+0x620;
                cpu.ipsr=14;cpu.c=i&1;cpu.n=(i>>1)&1;cpu.v=(i>>2)&1;
                pix_nr_select(on);
                if(on && n==limit) {
                    __typeof__(cpu) before=cpu;
                    uint32_t copy[1024]; memcpy(copy,data,sizeof copy);
                    cpu.pending[15]=1; assert(!pix_region(pc,p,n)); cpu.pending[15]=0;
                    cpu.ipsr=0; assert(!pix_region(pc,p,n)); cpu.ipsr=14;
                    attn=ATTN_PAGE; assert(!pix_region(pc,p,n)); attn=0;
                    p[0]^=1; assert(!pix_region(pc,p,n)); p[0]^=1;
                    if(!load) {
                        Tlb *e=&tlb[TLB_IX(base)];
                        e->wtag=0; assert(!pix_region(pc,p,n)); e->wtag=base;
                        cpu.psp_bank=cpu.r[0]=base+0x1010; assert(!pix_region(pc,p,n));
                        cpu.r[0]=before.r[0];
                        cpu.psp_bank=before.psp_bank;
                    } else {
                        data[0x500/4]=base+0xff0; assert(!pix_region(pc,p,n));
                        data[0x500/4]=base+0x600;
                    }
                    assert(!memcmp(&before,&cpu,sizeof cpu) && !memcmp(copy,data,sizeof copy));
                }
                unsigned next=fast_run(i&1 ? pc : pc-6,n+!(i&1),0,(uint8_t*)code);
                assert(!left);
                if(!on){ref=cpu;after=next;memcpy(saved,data,sizeof data);memcpy(saved_msp,msp,sizeof msp);}
                else {
                    assert(!memcmp(saved_msp,msp,sizeof msp));
                    assert(next==after && !memcmp(saved,data,sizeof data));
                    assert(!memcmp(cpu.r,ref.r,15*4));
                    assert(cpu.c==ref.c && cpu.n==ref.n && cpu.v==ref.v && cpu.z==ref.z);
                    assert(cpu.psp_bank==ref.psp_bank && cpu.basepri==ref.basepri);
                    assert(cpu.itstate==ref.itstate && cpu.irq_check==ref.irq_check);
                    assert(pix_nr_count()==(n==limit?limit:0));
                }
            }
        }
        printf("%04x all budgets x 64 matched for same/split banks\n",pc);
    }
}
