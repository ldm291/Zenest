/* SPDX-License-Identifier: GPL-2.0-or-later
 * A run of plain instructions shares one live code mapping, one check of
 * the hook/IRQ masks, one local status register and a 32-bit cycle budget.
 * Only the Smart worker mutates guest state. Interrupt sources are updated
 * at scheduler boundaries or by bus operations. Neither is reachable here.
 * Stop BEFORE any non-RAM access, system operation or unmodelled alias.
 * No descriptors, extra heap, translated RAM code or retained pointers.
 */
static UNSP_HOT __attribute__((noinline)) unsigned
sm_window(UnspCore *c, const uint16_t *page, uint32_t pc, unsigned left, uint64_t limit)
{
    const uint32_t base=pc & ~255u;
    const uint16_t *code=page+(base & 2047u);
    uint32_t pos=pc-base;
    uint64_t remain=limit-c->cycles;
    /* An instruction can retire past the deadline. Leave room for its
     * full cost even when the caller has supplied UINT64_MAX. */
    const uint32_t budget=remain>0x7fffffffu ? 0x7fffffffu : (uint32_t)remain;
    uint32_t spent=0, n=0;
    uint32_t *r=c->r;
    /* t_alu only accesses SR for these forms. Other registers already
     * live in internal DRAM, so no full register-file copy on entry. */
    TrRegs flags;
    flags.r[U_SR]=SR;
    while (pos<256 && n<left && spent<budget) {
        unsigned op=code[pos], group=op>>12, dst=(op>>9)&7;
        unsigned form=(op>>6)&7, mode=(op>>3)&7, src=op&7;
        unsigned next=pos+1, cost;
        if (dst==7 && form<2 && group<15) {
            if (unsp_branch_taken(group,flags.r[U_SR])) {
                unsigned dist=op&63;
                next=form ? next-dist : next+dist;
                cost=4;
            } else cost=2;
        } else if ((op & 0xf3c0)==0xf040) {
            /* CALL a22. The saved bank is that of the instruction AFTER
             * the extension. The target may be back in this window. */
            unsigned sp=r[U_SP];
            if (next>=256 || sp<2 || sp>=RAM_FAST_N) break;
            uint32_t ret=base+pos+2;
            uint32_t target=((op&63u)<<16)|code[next];
            ram_lo[sp]=(uint16_t)ret;
            ram_lo[sp-1]=(uint16_t)((flags.r[U_SR]&0xffc0u)|((ret>>16)&63u));
            r[U_SP]=sp-2;
            next=target-base;
            cost=10;
        } else if ((op & 0xffc0)==0xfe00) {
            flags.r[U_SR]=(flags.r[U_SR]&0x3ffu)|((op&63u)<<10);
            cost=1;
        } else if ((op & 0xf1f8)==0xf028 && src<U_SR) {
            flags.r[U_SR]=(flags.r[U_SR]&0x3ffu)|((r[src]&63u)<<10);
            cost=1;
        } else if (group>=14 || group==5 || group==7 || dst>=U_SR) {
            break;
        } else if (form==2) {
            /* Only plain SP pushes/pops. RETI is 0x9a98 (dst+mode=8)
             * and must restore the interrupt state through V2. */
            unsigned sp=r[U_SP];
            if (src || !mode || sp>=RAM_FAST_N) break;
            if (group==13 && dst>=mode && sp>=mode) {
                for (unsigned j=0;j<mode;++j) ram_lo[sp-j]=(uint16_t)r[dst-j];
                r[U_SP]=sp-mode;
            } else if (group==9 && dst+mode==U_PC && sp+mode<RAM_FAST_N) {
                /* RETF, optionally restoring registers before SR:PC.
                 * SR contains no interrupt enables or nesting state. */
                for (unsigned j=1;j<mode-1;++j) r[dst+j]=ram_lo[sp+j];
                flags.r[U_SR]=ram_lo[sp+mode-1];
                next=(((flags.r[U_SR]&63u)<<16)|ram_lo[sp+mode])-base;
                r[U_SP]=sp+mode;
            } else if (group==9 && dst+mode<U_SR && sp+mode<RAM_FAST_N) {
                for (unsigned j=1;j<=mode;++j) r[dst+j]=ram_lo[sp+j];
                r[U_SP]=sp+mode;
            } else break;
            cost=4+2*mode;
        } else {
            uint16_t a=r[dst], b=0;
            uint32_t addr=0, value=0;
            bool load=false, writeback=false;
            if (form==0 || form==7) {
                addr=op&63;
                if (form==0) addr=(uint16_t)(addr+r[U_BP]);
                if (addr>=RAM_FAST_N) break;
                cost=form==0 ? 6 : 5;
                load=true;
            } else if (form==1) {
                if (group==13) break;
                b=op&63;
                cost=2;
            } else if (form==3) {
                if (src>=U_SR || ((mode&4) && (flags.r[U_SR]>>10))) break;
                unsigned ls=mode&3;
                addr=(uint16_t)r[src];
                /* Exclude address wrap, including DS carry/borrow. */
                if (ls==3) ++addr;
                if (addr>=RAM_FAST_N || (ls==1 && !addr)) break;
                if (ls) r[src]=ls==3 ? addr : ls==2 ? addr+1 : addr-1;
                cost=6;
                load=true;
            } else if (form==4 && mode<4) {
                if (src>=U_SR || (group==13 && mode<2)) break;
                b=r[src];
                cost=3;
                if (mode) {
                    if (next>=256) break;
                    unsigned ext=code[next++];
                    a=r[src];
                    if (mode==1) {
                        b=ext;
                        cost=4;
                    } else {
                        if (ext>=RAM_FAST_N) break;
                        addr=ext;
                        load=mode==2;
                        writeback=mode==3;
                        b=r[dst];
                        cost=7;
                    }
                }
            } else {
                /* Shift and rotate forms use the original ALU, including
                 * the four-bit shift buffer. No bus access is permitted. */
                if (src>=U_SR || group==13) break;
                b=t_shift_operand(c,r[src],form,mode);
                cost=3;
            }
            if (group==13) {
                ram_lo[addr]=a;
            } else {
                if (load) b=ram_lo[addr];
                if (t_alu(c,&flags,group,&value,&a,&b,&addr,15)) {
                    if (writeback) ram_lo[addr]=(uint16_t)value;
                    else r[dst]=(uint16_t)value;
                }
            }
        }
        pos=next;
        spent+=cost;
        ++n;
    }
    if (n) {
        uint32_t dest=(base+pos)&0x3fffffu;
        SR=(flags.r[U_SR]&~63u)|(dest>>16);
        PCR=dest&65535u;
        c->cycles+=spent;
    }
    return n;
}
