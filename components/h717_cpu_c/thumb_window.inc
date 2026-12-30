/* SPDX-License-Identifier: GPL-3.0-only
 * One compile-time specialization. Included once in normal firmware. */
#if defined(H717_RUN_CODE_IRAM) && defined(__XTENSA__)
__attribute__((noinline, section(".iram1.h717_run_code")))
#endif
static void H717_WINDOW(h717_c_state *s, const uint8_t *code, size_t code_size,
                     uint32_t code_base, uint8_t *ram, size_t ram_size,
                     uint32_t max_steps, uint32_t max_cycles, bool defer_renderer, bool register_only,
                     const uint8_t *pram_window, bool allow_chain)
{
#if H717_V2_EXEC
    /* Single owner. These aliases never escape the window. MMIO, exception
     * handling and any unsupported op return to the machine before execution. */
    uint32_t *const window_regs = s->r;
    uint32_t last = 0;
#define WINDOW_LAST last
#define WINDOW_REGS window_regs
#define WINDOW_WIDE wide_v2
#else
#define WINDOW_LAST s->last_pc
#define WINDOW_REGS s->r
#define WINDOW_WIDE thumb32
#endif
#if H717_V2_BUS
#define WINDOW_RAM transfer_v2
#define WINDOW_FETCH(p) fetch_v2(p)
#else
#define WINDOW_RAM sram_transfer
#define WINDOW_FETCH(p) ((p)[0] | ((uint32_t)(p)[1] << 8))
#endif
    uint32_t pc = s->pc, flags = s->xpsr, sp = s->sp, lr = s->lr;
    uint32_t steps = 0, cycles = 0;
#ifdef H717_CONTROL_CHAIN
    bool chain = allow_chain && code_base == 0 && code_size == 65536 && !defer_renderer && !register_only;
#else
    const bool chain = false;
#endif
#if H717_V3
    const bool xip = allow_chain && code_base >= 0x10000000u && code_base < 0x10100000u;
#endif
    while (steps < max_steps && cycles < max_cycles) {
        uint32_t index = pc - code_base;
        if (!pc || (pc & 1) || pc < code_base || index >= code_size || code_size - index < 2 ||
            (defer_renderer && pc >= 0x59c4 && pc < 0x701c))
            break;
        const uint8_t *instruction = code + index;
        if (pram_window) {
            const uint32_t first = pc - H717_PRAM_WINDOW_FIRST;
            const uint32_t second = pc - H717_PRAM_WINDOW_SECOND;
            /* Leave the final halfword to canonical PRAM for wide fetches. */
            if (first <= H717_PRAM_WINDOW_SIZE - 4)
                instruction = pram_window + first;
            else if (second <= H717_PRAM_WINDOW_SIZE - 4)
                instruction = pram_window + H717_PRAM_WINDOW_SIZE + second;
        }
        uint32_t word = WINDOW_FETCH(instruction);
        /* LDR r0,[sp,#n]; LDR r1,[sp,#m]; STR r0,[r1]; B next.
         * Read canonical halfwords across cache boundaries. Commit only
         * after all SRAM bounds and both budgets have been checked. */
        if (chain && (word & 0xff00) == 0x9800 && code_size-index >= 8 &&
            code[index+3] == 0x99 && code[index+4] == 8 && code[index+5] == 0x60 &&
            code[index+6] == 0xff && code[index+7] == 0xe7 &&
            max_steps-steps >= 4 && max_cycles-cycles >= 8) {
            uint32_t value, dst;
            if (WINDOW_RAM(&value,ram,ram_size,sp+4*(word&255),4,1,0) &&
                WINDOW_RAM(&dst,ram,ram_size,sp+4*code[index+2],4,1,0) &&
                WINDOW_RAM(&value,ram,ram_size,dst,4,0,0)) {
                WINDOW_REGS[0]=value;
                WINDOW_REGS[1]=dst;
                WINDOW_LAST=pc+6;
                pc+=8;
                steps+=4;
                cycles+=8;
                continue;
            }
        }
        if (register_only && word > 0x43ff) break;
        uint32_t cost = 1;
        unsigned width = 2;
#if H717_THUMB_MODE == 2
        if (word < 0x4000) {
            /* Use Pix's actual ALU labels, with packed xPSR and the original
             * H717 window guards on every next fetch (including XIP tails). */
            static const void *const dispatch[8] = {
                &&f_lsl, &&f_lsr, &&f_asr, &&f_addsub, &&f_movs, &&f_cmp, &&f_adds, &&f_subs
            };
            uint32_t *r = s->r, op = word, a, b, x;
            goto *dispatch[op >> 11];
#define TH_C(v) (flags = (flags & ~UINT32_C(0x20000000)) | ((v) << 29))
#define TH_NZ(v) (flags = (flags & UINT32_C(0x3fffffff)) | nz(v))
#define TH_ADD(a,b,c) h717_add_c(a,b,c,&flags)
#define TH_NEXT() do { WINDOW_LAST = pc; pc += 2; ++cycles; ++steps; goto next_fetch; } while (0)
#include "../thumb_shared/pix_alu.inc"
#undef TH_NEXT
#undef TH_ADD
#undef TH_NZ
#undef TH_C
        }
#endif
#if H717_V2_EXEC
        /* The unoptimised guest repeatedly spills low registers. Avoid
         * the general decoder for immediate word transfers. */
        if ((word & 0xf000) == 0x9000 || (word & 0xf000) == 0x6000) {
            if (max_cycles - cycles < 2) break;
            bool stack = word & 0x8000;
            unsigned rd = stack ? (word >> 8) & 7 : word & 7;
            uint32_t address = stack ? sp + 4*(word & 255) :
                WINDOW_REGS[(word >> 3) & 7] + 4*((word >> 6) & 31);
            if (!WINDOW_RAM(&WINDOW_REGS[rd],ram,ram_size,address,4,!!(word & 0x800),0)) break;
            WINDOW_LAST = pc;
            pc += 2;
            cycles += 2;
            ++steps;
            continue;
        }
#endif
        if (word >= 0xe800) {
            if (code_size - index < 4) break;
            uint32_t second = WINDOW_FETCH(instruction+2);
#if H717_FAST_CMP
            /* CMP.W R0..R12,#imm8 only. The baseline falls back to
             * step_data_processing for this flag-setting form. No extra
             * fetch, register write or side effect besides NZCV and PC. */
            if ((word & 0xfff0) == 0xf1b0 && (second & 0xff00) == 0x0f00 &&
                (word & 15) < 13) {
                h717_add_c(WINDOW_REGS[word & 15], ~(second & 255u), 1, &flags);
                WINDOW_LAST = pc;
                pc += 4;
                ++cycles;
                ++steps;
                continue;
            }
#endif
            /* PC-relative TBB/TBH tables in PRAM can be read directly.
             * Leave tables outside the current code window to the bus. */
            if (chain && chain_region(pc) && word == 0xe8df && (second & 0xffe0) == 0xf000 &&
                (second & 15) < 13) {
                if (max_cycles - cycles < 2) break;
                unsigned width = second & 16 ? 2 : 1;
                uint32_t entry = WINDOW_REGS[second & 15];
                if (entry >= (code_size - index - 4) / width) break;
                size_t table = index + 4 + entry * width;
                unsigned offset = code[table];
                if (width == 2) offset |= (unsigned)code[table + 1] << 8;
                WINDOW_LAST = pc;
                pc += 4 + 2 * offset;
                cycles += 2;
                ++steps;
                if (chain_region(pc)) continue;
                break;
            }
            unsigned branch = second & 0xd000;
            if ((word & 0xf800) == 0xf000 && (branch == 0xd000 || branch == 0x9000)) {
                if (max_cycles - cycles < 3) break;
                uint32_t sign = (word >> 10) & 1;
                uint32_t i1 = 1 ^ ((second >> 13) & 1) ^ sign;
                uint32_t i2 = 1 ^ ((second >> 11) & 1) ^ sign;
                uint32_t offset = (sign << 24) | (i1 << 23) | (i2 << 22) |
                                  ((word & 0x3ff) << 12) | ((second & 0x7ff) << 1);
                if (sign) offset |= UINT32_C(0xfe000000);
                if (branch == 0xd000) lr = (pc + 4) | 1;
                WINDOW_LAST = pc;
                pc = pc + 4 + offset;
                cycles += 3;
                ++steps;
#if H717_V3
                if (xip && pc - code_base < code_size) continue;
#endif
                if (chain && chain_region(WINDOW_LAST) && chain_region(pc)) continue;
                break;
            }
            cost = WINDOW_WIDE(word, second, WINDOW_REGS, ram, ram_size, max_cycles - cycles, flags, &sp);
            if (!cost) break;
            width = 4;
#if H717_THUMB_MODE != 2
        } else if ((word & 0xe000) == 0x2000) {
            unsigned op = (word >> 11) & 3, rd = (word >> 8) & 7;
            uint32_t a = WINDOW_REGS[rd], b = word & 255, result = b;
            if (op == 0) {
                flags &= UINT32_C(0x3fffffff);
            } else {
#if H717_THUMB_MODE == 1
                result = op == 2 ? h717_add_c(a, b, 0, &flags) : h717_add_c(a, ~b, 1, &flags);
#else
                result = op == 2 ? a + b : a - b;
                uint32_t carry = op == 2 ? result < a : a >= b;
                uint32_t overflow = (a ^ result) & (op == 2 ? ~(a ^ b) : a ^ b);
                flags = (flags & UINT32_C(0x0fffffff)) | (carry << 29) |
                        ((overflow >> 31) << 28);
#endif
            }
            if (op != 1)
                WINDOW_REGS[rd] = result;
            flags |= nz(result);
        } else if (word < 0x1800) {
            unsigned op = word >> 11, shift = (word >> 6) & 31;
            uint32_t value = WINDOW_REGS[(word >> 3) & 7], result = value;
            uint32_t carry = (flags >> 29) & 1;
            if (op == 0 && shift) {
                carry = (value >> (32 - shift)) & 1;
                result = value << shift;
            } else if (op != 0) {
                unsigned count = shift ? shift : 32;
                carry = (value >> (count - 1)) & 1;
                uint32_t fill = op == 2 && (value >> 31) ? UINT32_MAX : 0;
                result = count == 32 ? fill : (value >> count) | (fill << (32 - count));
            }
            WINDOW_REGS[word & 7] = result;
            flags = (flags & UINT32_C(0x1fffffff)) | (carry << 29) | nz(result);
        } else if (word < 0x2000) {
            uint32_t a = WINDOW_REGS[(word >> 3) & 7];
            unsigned operand = (word >> 6) & 7;
            uint32_t b = (word & 0x0400) ? operand : WINDOW_REGS[operand];
            unsigned sub = word & 0x0200;
#if H717_THUMB_MODE == 1
            WINDOW_REGS[word & 7] = sub ? h717_add_c(a, ~b, 1, &flags) : h717_add_c(a, b, 0, &flags);
#else
            uint32_t result = sub ? a - b : a + b;
            uint32_t carry = sub ? a >= b : result < a;
            uint32_t overflow = (a ^ result) & (sub ? a ^ b : ~(a ^ b));
            WINDOW_REGS[word & 7] = result;
            flags = (flags & UINT32_C(0x0fffffff)) | nz(result) |
                    (carry << 29) | ((overflow >> 31) << 28);
#endif
#endif
        } else if ((word & 0xfc00) == 0x4000) {
            flags = alu_register(word, s->r, flags);
        } else if (chain && chain_region(pc) && (word & 0xf500) == 0xb100) {
            bool nonzero = WINDOW_REGS[word & 7] != 0;
            if (nonzero == ((word & 0x0800) != 0)) {
                if (max_cycles - cycles < 2) break;
                WINDOW_LAST = pc;
                pc += 4 + ((word & 0x0200) >> 3) + ((word & 0x00f8) >> 2);
                cycles += 2;
                ++steps;
                if (chain_region(pc)) continue;
                break;
            }
        } else if ((word & 0xff00) == 0xb200) {
            unsigned op = (word >> 6) & 3;
            uint32_t mask = op & 1 ? 255 : 65535;
            uint32_t result = WINDOW_REGS[(word >> 3) & 7] & mask;
            uint32_t sign = (mask + 1) >> 1;
            WINDOW_REGS[word & 7] = op < 2 ? (result ^ sign) - sign : result;
        } else if ((word & 0xff00) == 0xba00) {
            unsigned op = (word >> 6) & 3;
            if (op == 2) break;
            uint32_t value = WINDOW_REGS[(word >> 3) & 7];
            uint32_t swapped = ((value & UINT32_C(0x00ff00ff)) << 8) |
                               ((value & UINT32_C(0xff00ff00)) >> 8);
            if (op == 0) swapped = (swapped >> 16) | (swapped << 16);
            if (op == 3) swapped = ((swapped & 65535) ^ 32768) - 32768;
            WINDOW_REGS[word & 7] = swapped;
        } else if ((word & 0xff00) == 0xb000) {
            uint32_t amount = (word & 127) * 4;
            sp = (word & 128) ? sp - amount : sp + amount;
        } else if ((word & 0xf000) == 0xa000) {
            uint32_t base = (word & 0x0800) ? sp : (pc + 4) & ~UINT32_C(3);
            WINDOW_REGS[(word >> 8) & 7] = base + (word & 255) * 4;
        } else if ((word & 0xfc00) == 0x4400) {
            unsigned op = (word >> 8) & 3;
            unsigned rd = (word & 7) | ((word >> 4) & 8);
            unsigned rm = (word >> 3) & 15;
            uint32_t source = thumb_high_read(s->r, rm, pc, sp, lr);
            if (op == 3) {
                if (max_cycles - cycles < 2) break;
                if (word & 0x80) lr = (pc + 2) | 1;
                WINDOW_LAST = pc;
                pc = source & ~UINT32_C(1);
                cycles += 2;
                ++steps;
                if (chain && rm == 14 && !(word & 0x80) && (source & 1) &&
                    chain_region(WINDOW_LAST) && chain_region(pc)) continue;
                break;
            }
            uint32_t dest = thumb_high_read(s->r, rd, pc, sp, lr);
            if (op == 1) {
                uint32_t result = dest - source;
                uint32_t overflow = ((dest ^ source) & (dest ^ result)) >> 31;
                flags = (flags & UINT32_C(0x0fffffff)) | nz(result) |
                        ((uint32_t)(dest >= source) << 29) | (overflow << 28);
            } else {
                uint32_t result = op == 0 ? dest + source : source;
                if (rd < 13) WINDOW_REGS[rd] = result;
                else if (rd == 13) sp = result;
                else if (rd == 14) lr = result;
                else {
                    WINDOW_LAST = pc;
                    pc = result & ~UINT32_C(1);
                    ++cycles;
                    ++steps;
                    break;
                }
            }
        } else if (word >= 0x5000 && word < 0xa000) {
            if (max_cycles - cycles < 2)
                break;
            unsigned rd = word & 7, rn = (word >> 3) & 7;
            uint32_t base = WINDOW_REGS[rn];
            unsigned size;
            uint32_t offset;
            int load, sign_extend = 0;
            if (word < 0x6000) {
                static const uint8_t sizes[] = {4, 2, 1, 1, 4, 2, 1, 2};
                unsigned op = (word >> 9) & 7;
                size = sizes[op];
                load = op >= 3;
                sign_extend = op == 3 || op == 7;
                offset = WINDOW_REGS[(word >> 6) & 7];
            } else if (word >= 0x9000) {
                rd = (word >> 8) & 7;
                base = sp;
                size = 4;
                load = (word & 0x0800) != 0;
                offset = (word & 255) * 4;
            } else {
                size = word < 0x7000 ? 4 : word < 0x8000 ? 1 : 2;
                load = (word & 0x0800) != 0;
                offset = ((word >> 6) & 31) * size;
            }
            if (!WINDOW_RAM(&WINDOW_REGS[rd], ram, ram_size, base + offset,
                               size, load, sign_extend))
                break;
            cost = 2;
        } else if ((word & 0xfe00) == 0xb400 || (word & 0xfe00) == 0xbc00) {
            if (max_cycles - cycles < 2) break;
            unsigned list = word & 255, extra = (word >> 8) & 1;
            unsigned count = count_low_registers(list) + extra;
            int load = (word & 0x0800) != 0;
            if (!load && sp < 4 * count) break;
            uint32_t address = load ? sp : sp - 4 * count;
            if (!sram_words_fit(ram_size, address, count)) break;
            if (load) {
                for (unsigned i = 0; i < 8; ++i) {
                    if (!(list & (1u << i))) continue;
                    WINDOW_RAM(&WINDOW_REGS[i], ram, ram_size, address, 4, 1, 0);
                    address += 4;
                }
                if (extra) {
                    uint32_t target = 0;
                    WINDOW_RAM(&target, ram, ram_size, address, 4, 1, 0);
                    sp = address + 4;
                    WINDOW_LAST = pc;
                    pc = target & ~UINT32_C(1);
                    cycles += 2;
                    ++steps;
                    if (chain && (target & 1) && chain_region(WINDOW_LAST) && chain_region(pc)) continue;
                    break;
                }
                sp = address;
            } else {
                uint32_t cursor = sp;
                if (extra) {
                    cursor -= 4;
                    WINDOW_RAM(&lr, ram, ram_size, cursor, 4, 0, 0);
                }
                for (unsigned i = 8; i != 0; --i) {
                    if (!(list & (1u << (i - 1)))) continue;
                    cursor -= 4;
                    WINDOW_RAM(&WINDOW_REGS[i - 1], ram, ram_size, cursor, 4, 0, 0);
                }
                sp = cursor;
            }
            cost = 2;
        } else if ((word & 0xf000) == 0xc000) {
            if (max_cycles - cycles < 2) break;
            unsigned list = word & 255, rn = (word >> 8) & 7;
            int load = (word & 0x0800) != 0;
            uint32_t address = WINDOW_REGS[rn];
            if (!sram_words_fit(ram_size, address, count_low_registers(list))) break;
            for (unsigned i = 0; i < 8; ++i) {
                if (!(list & (1u << i))) continue;
                WINDOW_RAM(&WINDOW_REGS[i], ram, ram_size, address, 4, load, 0);
                address += 4;
            }
            if (!load || !(list & (1u << rn))) WINDOW_REGS[rn] = address;
            cost = 2;
        } else if ((word & 0xf000) == 0xd000 && ((word >> 8) & 15) < 14) {
            if (h717_c_eval_condition((word >> 8) & 15, flags)) {
                if (max_cycles - cycles < 2) break;
                uint32_t immediate = word & 255;
                uint32_t offset = ((immediate ^ 128u) - 128u) * 2;
                WINDOW_LAST = pc;
                pc = pc + 4 + offset;
                cycles += 2;
                ++steps;
#if H717_V3
                if (xip && pc - code_base < code_size) continue;
#endif
                if (chain && chain_region(WINDOW_LAST) && chain_region(pc)) continue;
                break;
            }
        } else if ((word & 0xf800) == 0xe000) {
            if (max_cycles - cycles < 2) break;
            uint32_t immediate = word & 0x7ff;
            uint32_t offset = ((immediate ^ 0x400u) - 0x400u) * 2;
            WINDOW_LAST = pc;
            pc = pc + 4 + offset;
            cycles += 2;
            ++steps;
#if H717_V3
            if (xip && pc - code_base < code_size) continue;
#endif
            if (chain && chain_region(WINDOW_LAST) && chain_region(pc)) continue;
            break;
        } else if ((word & 0xff0f) != 0xbf00) {
            break;
        }
        ++steps;
        pc += width;
        WINDOW_LAST = pc - width;
        cycles += cost;
#if H717_THUMB_MODE == 2
next_fetch:
        ;
#endif
    }
#if H717_V2_EXEC
    if (steps) s->last_pc = last;
#endif
#undef WINDOW_FETCH
#undef WINDOW_RAM
#undef WINDOW_WIDE
#undef WINDOW_REGS
#undef WINDOW_LAST
    s->pc = pc;
    s->sp = sp;
    s->lr = lr;
    s->xpsr = flags;
    s->steps = steps;
    s->cycles = cycles;
}
