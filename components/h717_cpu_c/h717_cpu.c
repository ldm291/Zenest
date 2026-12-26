/* SPDX-License-Identifier: GPL-3.0-only */
#if defined(H717_HOST_PROFILE) && !defined(__XTENSA__)
#define _POSIX_C_SOURCE 200809L
#include <time.h>
#endif
#include "h717_cpu.h"
#include <string.h>

static uint32_t nz(uint32_t value)
{
    return (value & UINT32_C(0x80000000)) | ((uint32_t)(value == 0) << 30);
}

static uint32_t alu_register(uint32_t word, uint32_t *r, uint32_t flags)
{
    unsigned op = (word >> 6) & 15, rd = word & 7;
    uint32_t a = r[rd], b = r[(word >> 3) & 7];
    uint32_t carry = (flags >> 29) & 1, overflow = (flags >> 28) & 1;
    uint32_t result = a;
    switch (op) {
    case 0: case 8: result = a & b; break;
    case 1: result = a ^ b; break;
    case 2: case 3: case 4: case 7: {
        unsigned shift = b & 255;
        if (!shift) break;
        if (op == 2) {
            carry = shift <= 32 ? (a >> (32 - shift)) & 1 : 0;
            result = shift < 32 ? a << shift : 0;
        } else if (op == 7) {
            shift &= 31;
            if (shift) result = (a >> shift) | (a << (32 - shift));
            carry = result >> 31;
        } else {
            uint32_t fill = op == 4 && (a >> 31) ? UINT32_MAX : 0;
            carry = shift <= 32 ? (a >> (shift - 1)) & 1 : fill & 1;
            result = shift < 32 ? (a >> shift) | (fill << (32 - shift)) : fill;
        }
        break;
    }
    case 5: case 6: case 9: case 10: case 11: {
        uint32_t input = carry;
        if (op == 6 || op == 10) b = ~b;
        if (op == 9) { a = ~b; b = 0; }
        if (op == 9 || op == 10) input = 1;
        if (op == 11) input = 0;
        uint32_t sum = a + b;
        result = sum + input;
        carry = (sum < a) | (result < sum);
        overflow = (~(a ^ b) & (a ^ result)) >> 31;
        break;
    }
    case 12: result = a | b; break;
    case 13: result = a * b; break;
    case 14: result = a & ~b; break;
    case 15: result = ~b; break;
    }
    if (op != 8 && op != 10 && op != 11) r[rd] = result;
    return (flags & UINT32_C(0x0fffffff)) | nz(result) | (carry << 29) | (overflow << 28);
}

/* Ordinary SRAM has no MMIO or executable-memory side effects. */
static int sram_transfer(uint32_t *reg, uint8_t *ram, size_t length, uint32_t address,
                         unsigned size, int load, int sign_extend)
{
    uint32_t offset = address - UINT32_C(0x18000000);
    if (offset >= length || length - offset < size)
        return 0;
    if (load) {
        uint32_t value = 0;
        for (unsigned i = 0; i < size; ++i)
            value |= (uint32_t)ram[offset + i] << (8 * i);
        if (sign_extend) {
            uint32_t sign = UINT32_C(1) << (8 * size - 1);
            value = (value ^ sign) - sign;
        }
        *reg = value;
    } else {
        uint32_t value = *reg;
        for (unsigned i = 0; i < size; ++i)
            ram[offset + i] = (uint8_t)(value >> (8 * i));
    }
    return 1;
}

static unsigned thumb32(uint32_t first, uint32_t second, uint32_t *r,
                        uint8_t *ram, size_t length, uint32_t remaining, uint32_t flags, uint32_t *sp)
{
    uint32_t kind = first & 0xfbf0;
    if (!(second & 0x8000) && (kind == 0xf240 || kind == 0xf2c0)) {
        unsigned rd = (second >> 8) & 15;
        if (rd >= 13) return 0;
        uint32_t imm = ((first & 15) << 12) | ((first & 0x400) << 1) |
                       ((second & 0x7000) >> 4) | (second & 255);
        r[rd] = kind == 0xf2c0 ? (r[rd] & 0xffff) | (imm << 16) : imm;
        return 1;
    }
    int immediate = (first & 0xfa00) == 0xf000 && !(second & 0x8000);
    int shifted = (first & 0xfe00) == 0xea00 && !(second & 0x8000);
    if ((immediate || shifted) && !(first & 16)) {
        unsigned rn = first & 15, rd = (second >> 8) & 15;
        unsigned op = (first >> 5) & 15;
        if ((rn >= 13 && rn != 15) || rd >= 13) return 0;
        uint32_t a = rn == 15 ? 0 : r[rn], b;
        if (immediate) {
            unsigned imm = ((first & 0x400) << 1) | ((second & 0x7000) >> 4) | (second & 255);
            b = imm & 255;
            if (imm >= 1024) {
                unsigned rot = imm >> 7;
                b = 128 | (imm & 127);
                b = (b >> rot) | (b << (32 - rot));
            } else {
                switch (imm >> 8) {
                case 1: b |= b << 16; break;
                case 2: b = (b << 24) | (b << 8); break;
                case 3: b *= UINT32_C(0x01010101); break;
                }
            }
        } else {
            unsigned rm = second & 15;
            if (rm >= 13) return 0;
            unsigned n = ((second >> 10) & 28) | ((second >> 6) & 3);
            b = r[rm];
            switch ((second >> 4) & 3) {
            case 0: b <<= n; break;
            case 1: b = n ? b >> n : 0; break;
            case 2: {
                uint32_t fill = 0u - (b >> 31);
                b = n ? (b >> n) | (fill << (32 - n)) : fill;
                break;
            }
            case 3: b = n ? (b >> n) | (b << (32 - n)) :
                             (b >> 1) | ((flags & UINT32_C(0x20000000)) << 2); break;
            }
        }
        switch (op) {
        case 0: r[rd] = a & b; break;
        case 1: r[rd] = a & ~b; break;
        case 2: r[rd] = a | b; break;
        case 3: r[rd] = a | ~b; break;
        case 4: r[rd] = a ^ b; break;
        case 8: r[rd] = a + b; break;
        case 10: r[rd] = a + b + ((flags >> 29) & 1); break;
        case 11: r[rd] = a + ~b + ((flags >> 29) & 1); break;
        case 13: r[rd] = a - b; break;
        case 14: r[rd] = b - a; break;
        default: return 0;
        }
        return 1;
    }
    if (!(second & 0x8000) &&
        (kind == 0xf340 || kind == 0xf360 || kind == 0xf3c0)) {
        unsigned rn = first & 15, rd = (second >> 8) & 15;
        unsigned low = ((second >> 10) & 28) | ((second >> 6) & 3);
        unsigned end = second & 31;
        if (rd >= 13 || (rn >= 13 && !(kind == 0xf360 && rn == 15))) return 0;
        if (kind == 0xf360) {
            if (end < low) return 0;
            unsigned width = end - low + 1;
            uint32_t mask = (UINT32_MAX >> (32 - width)) << low;
            uint32_t inserted = rn == 15 ? 0 : r[rn] << low;
            r[rd] = (r[rd] & ~mask) | (inserted & mask);
        } else {
            unsigned width = end + 1;
            if (width > 32 - low) return 0;
            uint32_t mask = UINT32_MAX >> (32 - width);
            uint32_t result = (r[rn] >> low) & mask;
            uint32_t sign = UINT32_C(1) << (width - 1);
            r[rd] = kind == 0xf340 ? (result ^ sign) - sign : result;
        }
        return 1;
    }
    if (((first & 0xfff0) == 0xfa90 && (second & 0xf0c0) == 0xf080) ||
        ((first & 0xfff0) == 0xfab0 && (second & 0xf0f0) == 0xf080)) {
        unsigned rm = first & 15, rd = (second >> 8) & 15;
        if (rm >= 13 || rd >= 13) return 0;
        uint32_t value = r[rm];
        if ((first & 0xfff0) == 0xfab0) {
            r[rd] = value ? (uint32_t)__builtin_clz((unsigned)value) : 32;
        } else {
            unsigned op = (second >> 4) & 3;
            uint32_t swapped = ((value & UINT32_C(0x00ff00ff)) << 8) |
                               ((value & UINT32_C(0xff00ff00)) >> 8);
            switch (op) {
            case 0: r[rd] = (swapped >> 16) | (swapped << 16); break;
            case 1: r[rd] = swapped; break;
            case 2:
                value = ((value >> 1) & UINT32_C(0x55555555)) | ((value & UINT32_C(0x55555555)) << 1);
                value = ((value >> 2) & UINT32_C(0x33333333)) | ((value & UINT32_C(0x33333333)) << 2);
                value = ((value >> 4) & UINT32_C(0x0f0f0f0f)) | ((value & UINT32_C(0x0f0f0f0f)) << 4);
                r[rd] = __builtin_bswap32(value);
                break;
            default: r[rd] = ((swapped & 65535) ^ 32768) - 32768; break;
            }
        }
        return 1;
    }
    if ((first & 0xff80) == 0xfa00 && (second & 0xf080) == 0xf080) {
        unsigned rn = first & 15, rm = second & 15, rd = (second >> 8) & 15;
        unsigned op = first & 0xf0;
        if (rm >= 13 || rd >= 13 || (rn >= 13 && rn != 15) ||
            (op != 0 && op != 0x10 && op != 0x40 && op != 0x50))
            return 0;
        unsigned rot = ((second >> 4) & 3) * 8;
        uint32_t value = r[rm];
        if (rot) value = (value >> rot) | (value << (32 - rot));
        uint32_t mask = op & 0x40 ? 255 : 65535;
        value &= mask;
        if (!(op & 0x10)) {
            uint32_t sign = (mask + 1) >> 1;
            value = (value ^ sign) - sign;
        }
        r[rd] = value + (rn == 15 ? 0 : r[rn]);
        return 1;
    }
    if ((first & 0xfff0) == 0xfb00) {
        unsigned rn = first & 15, rm = second & 15;
        unsigned rd = (second >> 8) & 15, ra = second >> 12;
        unsigned op = (second >> 4) & 15;
        if (rn >= 13 || rm >= 13 || rd >= 13 || (ra >= 13 && ra != 15) ||
            (ra != 15 && op > 1))
            return 0;
        uint32_t product = r[rn] * r[rm];
        r[rd] = ra == 15 ? product : op == 0 ? r[ra] + product : r[ra] - product;
        return 1;
    }
    if ((first & 0xff80) == 0xfb80 && remaining >= 2) {
        unsigned rn = first & 15, rm = second & 15;
        unsigned hi = (second >> 8) & 15, lo = second >> 12;
        if (rn >= 13 || rm >= 13 || hi >= 13) return 0;
        uint32_t a = r[rn], b = r[rm];
        unsigned kind = first & 0xfff0, op = (second >> 4) & 15;
        if ((kind == 0xfb90 || kind == 0xfbb0) && op == 15) {
            if (!b) r[hi] = 0;
            else if (kind == 0xfbb0) r[hi] = a / b;
            else if (a == UINT32_C(0x80000000) && b == UINT32_MAX) r[hi] = a;
            else r[hi] = (uint32_t)((int32_t)a / (int32_t)b);
            return 2;
        }
        if (lo >= 13 || op != 0) return 0;
        uint64_t result;
        switch (kind) {
        case 0xfb80: case 0xfbc0:
            result = (uint64_t)((int64_t)(int32_t)a * (int64_t)(int32_t)b);
            break;
        case 0xfba0: case 0xfbe0:
            result = (uint64_t)a * b;
            break;
        default: return 0;
        }
        if (kind == 0xfbc0 || kind == 0xfbe0)
            result += ((uint64_t)r[hi] << 32) | r[lo];
        r[lo] = (uint32_t)result;
        r[hi] = (uint32_t)(result >> 32);
        return 2;
    }
    if ((first & 0xfe00) == 0xf800 && remaining >= 2) {
        unsigned rn = first & 15, rd = second >> 12;
        unsigned size_code = (first >> 5) & 3;
        int load = (first & 16) != 0, sign_extend = (first & 0x100) != 0;
        if (rn >= 14 || rd >= 13 || size_code == 3 ||
            (sign_extend && (!load || size_code >= 2)))
            return 0;
        uint32_t *base = rn == 13 ? sp : &r[rn];
        uint32_t address = *base;
        uint32_t updated = address;
        int writeback = 0;
        if (first & 0x80) {
            address += second & 0xfff;
        } else if (second & 0x0800) {
            uint32_t offset = second & 255;
            updated = (second & 0x0200) ? address + offset : address - offset;
            writeback = (second & 0x0100) != 0;
            if (second & 0x0400) address = updated;
        } else {
            unsigned rm = second & 15;
            if ((second & 0x0fc0) || rm >= 13) return 0;
            address += r[rm] << ((second >> 4) & 3);
        }
        if (!sram_transfer(&r[rd], ram, length, address, 1u << size_code, load, sign_extend))
            return 0;
        if (writeback) *base = updated;
        return 2;
    }
    return 0;
}

static int sram_words_fit(size_t capacity, uint32_t address, unsigned words)
{
    if (!words) return 1;
    uint32_t offset = address - UINT32_C(0x18000000);
    return !(address & 3) && offset <= capacity && capacity - offset >= 4 * words;
}

static unsigned count_low_registers(unsigned mask)
{
    unsigned count = 0;
    while (mask) {
        mask &= mask - 1;
        ++count;
    }
    return count;
}

int h717_c_eval_condition(unsigned cond, uint32_t flags)
{
    return h717_c_eval_condition_inline(cond, flags);
}

static uint32_t thumb_high_read(const uint32_t *r, unsigned reg,
                                uint32_t pc, uint32_t sp, uint32_t lr)
{
    if (reg < 13) return r[reg];
    if (reg == 13) return sp;
    if (reg == 14) return lr;
    return pc + 4;
}

/* Profiled PRAM control-flow regions. No cached code, no MMIO, and
 * no extension of the caller's instruction/cycle budget. Renderer and TE
 * entries remain dispatcher boundaries. */
static inline bool chain_region(uint32_t pc)
{
    return (pc >= 0x2900 && pc < 0x3e00) ||
           (pc >= 0x5000 && pc < 0x59c4) ||
           (pc >= 0xaa00 && pc < 0xab00);
}

#if defined(H717_RUN_CODE_IRAM) && defined(__XTENSA__)
__attribute__((noinline, section(".iram1.h717_run_code")))
#endif
static void run_code(h717_c_state *s, const uint8_t *code, size_t code_size,
                     uint32_t code_base, uint8_t *ram, size_t ram_size,
                     uint32_t max_steps, uint32_t max_cycles, bool defer_renderer, bool register_only)
{
    uint32_t pc = s->pc, flags = s->xpsr, sp = s->sp, lr = s->lr;
    uint32_t steps = 0, cycles = 0;
#ifdef H717_CONTROL_CHAIN
    bool chain = code_base == 0 && code_size == 65536 && !defer_renderer && !register_only;
#else
    const bool chain = false;
#endif
    while (steps < max_steps && cycles < max_cycles) {
        uint32_t index = pc - code_base;
        if (!pc || (pc & 1) || pc < code_base || index >= code_size || code_size - index < 2 ||
            (defer_renderer && pc >= 0x59c4 && pc < 0x701c))
            break;
        uint32_t word = code[index] | ((uint32_t)code[index + 1] << 8);
        if (register_only && word > 0x43ff) break;
        uint32_t cost = 1;
        unsigned width = 2;
        if (word >= 0xe800) {
            if (code_size - index < 4) break;
            uint32_t second = code[index + 2] | ((uint32_t)code[index + 3] << 8);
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
                s->last_pc = pc;
                pc = pc + 4 + offset;
                cycles += 3;
                ++steps;
                if (chain && chain_region(s->last_pc) && chain_region(pc)) continue;
                break;
            }
            cost = thumb32(word, second, s->r, ram, ram_size, max_cycles - cycles, flags, &sp);
            if (!cost) break;
            width = 4;
        } else if ((word & 0xe000) == 0x2000) {
            unsigned op = (word >> 11) & 3, rd = (word >> 8) & 7;
            uint32_t a = s->r[rd], b = word & 255, result = b;
            if (op == 0) {
                flags &= UINT32_C(0x3fffffff);
            } else {
                result = op == 2 ? a + b : a - b;
                uint32_t carry = op == 2 ? result < a : a >= b;
                uint32_t overflow = (a ^ result) & (op == 2 ? ~(a ^ b) : a ^ b);
                flags = (flags & UINT32_C(0x0fffffff)) | (carry << 29) |
                        ((overflow >> 31) << 28);
            }
            if (op != 1)
                s->r[rd] = result;
            flags |= nz(result);
        } else if (word < 0x1800) {
            unsigned op = word >> 11, shift = (word >> 6) & 31;
            uint32_t value = s->r[(word >> 3) & 7], result = value;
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
            s->r[word & 7] = result;
            flags = (flags & UINT32_C(0x1fffffff)) | (carry << 29) | nz(result);
        } else if (word < 0x2000) {
            uint32_t a = s->r[(word >> 3) & 7];
            unsigned operand = (word >> 6) & 7;
            uint32_t b = (word & 0x0400) ? operand : s->r[operand];
            unsigned sub = word & 0x0200;
            uint32_t result = sub ? a - b : a + b;
            uint32_t carry = sub ? a >= b : result < a;
            uint32_t overflow = (a ^ result) & (sub ? a ^ b : ~(a ^ b));
            s->r[word & 7] = result;
            flags = (flags & UINT32_C(0x0fffffff)) | nz(result) |
                    (carry << 29) | ((overflow >> 31) << 28);
        } else if ((word & 0xfc00) == 0x4000) {
            flags = alu_register(word, s->r, flags);
        } else if (chain && chain_region(pc) && (word & 0xf500) == 0xb100) {
            bool nonzero = s->r[word & 7] != 0;
            if (nonzero == ((word & 0x0800) != 0)) {
                if (max_cycles - cycles < 2) break;
                s->last_pc = pc;
                pc += 4 + ((word & 0x0200) >> 3) + ((word & 0x00f8) >> 2);
                cycles += 2;
                ++steps;
                if (chain_region(pc)) continue;
                break;
            }
        } else if ((word & 0xff00) == 0xb200) {
            unsigned op = (word >> 6) & 3;
            uint32_t mask = op & 1 ? 255 : 65535;
            uint32_t result = s->r[(word >> 3) & 7] & mask;
            uint32_t sign = (mask + 1) >> 1;
            s->r[word & 7] = op < 2 ? (result ^ sign) - sign : result;
        } else if ((word & 0xff00) == 0xba00) {
            unsigned op = (word >> 6) & 3;
            if (op == 2) break;
            uint32_t value = s->r[(word >> 3) & 7];
            uint32_t swapped = ((value & UINT32_C(0x00ff00ff)) << 8) |
                               ((value & UINT32_C(0xff00ff00)) >> 8);
            if (op == 0) swapped = (swapped >> 16) | (swapped << 16);
            if (op == 3) swapped = ((swapped & 65535) ^ 32768) - 32768;
            s->r[word & 7] = swapped;
        } else if ((word & 0xff00) == 0xb000) {
            uint32_t amount = (word & 127) * 4;
            sp = (word & 128) ? sp - amount : sp + amount;
        } else if ((word & 0xf000) == 0xa000) {
            uint32_t base = (word & 0x0800) ? sp : (pc + 4) & ~UINT32_C(3);
            s->r[(word >> 8) & 7] = base + (word & 255) * 4;
        } else if ((word & 0xfc00) == 0x4400) {
            unsigned op = (word >> 8) & 3;
            unsigned rd = (word & 7) | ((word >> 4) & 8);
            unsigned rm = (word >> 3) & 15;
            uint32_t source = thumb_high_read(s->r, rm, pc, sp, lr);
            if (op == 3) {
                if (max_cycles - cycles < 2) break;
                if (word & 0x80) lr = (pc + 2) | 1;
                s->last_pc = pc;
                pc = source & ~UINT32_C(1);
                cycles += 2;
                ++steps;
                if (chain && rm == 14 && !(word & 0x80) && (source & 1) &&
                    chain_region(s->last_pc) && chain_region(pc)) continue;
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
                if (rd < 13) s->r[rd] = result;
                else if (rd == 13) sp = result;
                else if (rd == 14) lr = result;
                else {
                    s->last_pc = pc;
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
            uint32_t base = s->r[rn];
            unsigned size;
            uint32_t offset;
            int load, sign_extend = 0;
            if (word < 0x6000) {
                static const uint8_t sizes[] = {4, 2, 1, 1, 4, 2, 1, 2};
                unsigned op = (word >> 9) & 7;
                size = sizes[op];
                load = op >= 3;
                sign_extend = op == 3 || op == 7;
                offset = s->r[(word >> 6) & 7];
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
            if (!sram_transfer(&s->r[rd], ram, ram_size, base + offset,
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
                    sram_transfer(&s->r[i], ram, ram_size, address, 4, 1, 0);
                    address += 4;
                }
                if (extra) {
                    uint32_t target = 0;
                    sram_transfer(&target, ram, ram_size, address, 4, 1, 0);
                    sp = address + 4;
                    s->last_pc = pc;
                    pc = target & ~UINT32_C(1);
                    cycles += 2;
                    ++steps;
                    if (chain && (target & 1) && chain_region(s->last_pc) && chain_region(pc)) continue;
                    break;
                }
                sp = address;
            } else {
                uint32_t cursor = sp;
                if (extra) {
                    cursor -= 4;
                    sram_transfer(&lr, ram, ram_size, cursor, 4, 0, 0);
                }
                for (unsigned i = 8; i != 0; --i) {
                    if (!(list & (1u << (i - 1)))) continue;
                    cursor -= 4;
                    sram_transfer(&s->r[i - 1], ram, ram_size, cursor, 4, 0, 0);
                }
                sp = cursor;
            }
            cost = 2;
        } else if ((word & 0xf000) == 0xc000) {
            if (max_cycles - cycles < 2) break;
            unsigned list = word & 255, rn = (word >> 8) & 7;
            int load = (word & 0x0800) != 0;
            uint32_t address = s->r[rn];
            if (!sram_words_fit(ram_size, address, count_low_registers(list))) break;
            for (unsigned i = 0; i < 8; ++i) {
                if (!(list & (1u << i))) continue;
                sram_transfer(&s->r[i], ram, ram_size, address, 4, load, 0);
                address += 4;
            }
            if (!load || !(list & (1u << rn))) s->r[rn] = address;
            cost = 2;
        } else if ((word & 0xf000) == 0xd000 && ((word >> 8) & 15) < 14) {
            if (h717_c_eval_condition((word >> 8) & 15, flags)) {
                if (max_cycles - cycles < 2) break;
                uint32_t immediate = word & 255;
                uint32_t offset = ((immediate ^ 128u) - 128u) * 2;
                s->last_pc = pc;
                pc = pc + 4 + offset;
                cycles += 2;
                ++steps;
                if (chain && chain_region(s->last_pc) && chain_region(pc)) continue;
                break;
            }
        } else if ((word & 0xf800) == 0xe000) {
            if (max_cycles - cycles < 2) break;
            uint32_t immediate = word & 0x7ff;
            uint32_t offset = ((immediate ^ 0x400u) - 0x400u) * 2;
            s->last_pc = pc;
            pc = pc + 4 + offset;
            cycles += 2;
            ++steps;
            if (chain && chain_region(s->last_pc) && chain_region(pc)) continue;
            break;
        } else if ((word & 0xff0f) != 0xbf00) {
            break;
        }
        ++steps;
        pc += width;
        s->last_pc = pc - width;
        cycles += cost;
    }
    s->pc = pc;
    s->sp = sp;
    s->lr = lr;
    s->xpsr = flags;
    s->steps = steps;
    s->cycles = cycles;
}

void h717_c_run(h717_c_state *s, const uint8_t *code, size_t code_size,
                uint8_t *ram, size_t ram_size, uint32_t max_steps, uint32_t max_cycles)
{
    run_code(s, code, code_size, 0, ram, ram_size, max_steps, max_cycles, true, false);
}

void h717_c_run_window(h717_c_state *s, const uint8_t *code, size_t size, uint32_t base,
                    uint8_t *ram, size_t ram_size, uint32_t steps, uint32_t cycles)
{
    run_code(s, code, size, base, ram, ram_size, steps, cycles, false, false);
}

void h717_c_run_register_window(h717_c_state *state, const uint8_t *code, size_t size,
                               uint32_t steps, uint32_t cycles)
{
    run_code(state, code, size, 0, NULL, 0, steps, cycles, false, true);
}

void h717_c_run_xip_page(h717_c_state *s, const uint8_t page[4096],
                        size_t flash_offset, uint8_t *ram, size_t ram_size,
                        uint32_t max_steps, uint32_t max_cycles)
{
    s->steps = 0;
    s->cycles = 0;
    if (s->pc < UINT32_C(0x10000000) || s->pc >= UINT32_C(0x100fffff)) return;
    size_t within = flash_offset % 4096;
    size_t window_left = UINT32_C(0x100fffff) - s->pc;
    size_t length = 4096 - within;
    if (length > window_left) length = window_left;
    run_code(s, page + within, length, s->pc, ram, ram_size, max_steps, max_cycles, false, false);
}

/* Same counter transition as Capybara NVIC. Exception stacking stays with CPU. */
uint32_t h717_c_systick(uint32_t *csr, uint32_t *cvr, uint32_t rvr, uint32_t cycles)
{
    if (!(*csr & 1) || !cycles || (!*cvr && !rvr))
        return 0;
    uint32_t period = rvr + 1;
    uint32_t until = *cvr ? *cvr : period;
    if (until > cycles) {
        *cvr = until - cycles;
        return 0;
    }
    uint32_t after = (cycles - until) % period;
    *cvr = after ? period - after : 0;
    *csr |= UINT32_C(1) << 16;
    return (*csr & 2) != 0;
}

uint32_t h717_c_pending_irq(const uint32_t *enabled, const uint32_t *pending)
{
    for (unsigned word = 0; word < 8; ++word) {
        uint32_t active = enabled[word] & pending[word];
        if (active) {
            unsigned bit = 0;
            while (!(active & 1)) { active >>= 1; ++bit; }
            return word * 32 + bit;
        }
    }
    return UINT32_MAX;
}

/* Only aligned ordinary SRAM frames may bypass the modeled bus. */
uint32_t h717_c_exception_frame(uint8_t *ram, size_t length, uint32_t address,
                                uint32_t *frame, uint32_t load)
{
    uint32_t offset = address - UINT32_C(0x18000000);
    if ((address & 3) || offset >= length || length - offset < 32)
        return 0;
    if (load) {
        for (unsigned i = 0; i < 8; ++i)
            sram_transfer(&frame[i], ram, length, address + 4 * i, 4, 1, 0);
    } else {
        for (unsigned i = 8; i != 0; --i)
            sram_transfer(&frame[i - 1], ram, length, address + 4 * (i - 1), 4, 0, 0);
    }
    return 1;
}

/* System register array: CSR, RVR, CVR, VTOR, AIRCR.PRIGROUP.
 * Like Capybara, reads leave COUNTFLAG untouched. */
uint32_t h717_c_nvic_read(uint32_t addr, const uint32_t *s,
                         const uint32_t *enabled, const uint32_t *pending)
{
    switch (addr) {
    case 0xe000e010: return s[0];
    case 0xe000e014: return s[1];
    case 0xe000e018: return s[2];
    case 0xe000ed08: return s[3];
    case 0xe000ed0c: return UINT32_C(0xfa050000) | s[4];
    default: break;
    }
    if (addr >= 0xe000e100 && addr <= 0xe000e11c) return enabled[(addr - 0xe000e100) / 4];
    if (addr >= 0xe000e200 && addr <= 0xe000e21c) return pending[(addr - 0xe000e200) / 4];
    return 0;
}

uint32_t h717_c_nvic_write(uint32_t addr, uint32_t value, uint32_t *s,
                          uint32_t *enabled, uint32_t *pending)
{
    switch (addr) {
    case 0xe000e010: s[0] = value & 7; return 0;
    case 0xe000e014: s[1] = value & UINT32_C(0x00ffffff); return 0;
    case 0xe000e018: s[2] = 0; return 0;
    case 0xe000ed08: s[3] = value & UINT32_C(0xffffff80); return 0;
    case 0xe000ed0c:
        if (value >> 16 != 0x05fa) return 0;
        s[4] = value & 0x700;
        return (value & 4) != 0;
    default: break;
    }
    if (addr >= 0xe000e100 && addr <= 0xe000e11c) enabled[(addr - 0xe000e100) / 4] |= value;
    else if (addr >= 0xe000e180 && addr <= 0xe000e19c) enabled[(addr - 0xe000e180) / 4] &= ~value;
    else if (addr >= 0xe000e200 && addr <= 0xe000e21c) pending[(addr - 0xe000e200) / 4] |= value;
    else if (addr >= 0xe000e280 && addr <= 0xe000e29c) pending[(addr - 0xe000e280) / 4] &= ~value;
    return 0;
}

uint32_t h717_c_exception_psr(uint32_t xpsr, uint32_t it)
{
    return (xpsr & ~UINT32_C(0x0600fc00)) |
           ((it & 3) << 25) | (((it >> 2) & 63) << 10);
}

uint32_t h717_c_exception_it(uint32_t xpsr)
{
    return ((xpsr >> 25) & 3) | (((xpsr >> 10) & 63) << 2);
}

bool h717_c_nvic_tick(uint32_t *csr, uint32_t *cvr, uint32_t rvr, uint32_t cycles,
                      bool *systick_pending, bool *irq_ready)
{
    if (!h717_c_systick(csr, cvr, rvr, cycles)) return false;
    *systick_pending = true;
    *irq_ready = true;
    return true;
}

uint32_t h717_c_nvic_poll(const uint32_t enabled[8], const uint32_t pending[8],
                          bool *systick_pending, bool *irq_ready)
{
    if (*systick_pending) {
        *systick_pending = false;
        return 15;
    }
    uint32_t irq = h717_c_pending_irq(enabled, pending);
    if (irq != UINT32_MAX) return irq + 16;
    *irq_ready = false;
    return UINT32_MAX;
}

void h717_c_nvic_request(uint32_t pending[8], bool *irq_ready, uint32_t irq)
{
    *irq_ready = true;
    if (irq < 240) pending[irq / 32] |= UINT32_C(1) << (irq % 32);
}

void h717_c_nvic_ack(uint32_t pending[8], uint32_t irq)
{
    if (irq < 240) pending[irq / 32] &= ~(UINT32_C(1) << (irq % 32));
}

uint32_t h717_c_gpio_read(uint32_t offset, uint32_t inputs, const uint32_t *regs)
{
    switch (offset) {
    case 0x00: return (regs[0] & regs[1]) | (inputs & ~regs[1]);
    case 0x04: return regs[1];
    case 0x08: return regs[2];
    case 0x18: return regs[3];
    case 0x1c: return regs[4];
    default: return 0;
    }
}

void h717_c_gpio_write(uint32_t offset, uint32_t value, uint32_t *regs)
{
    switch (offset) {
    case 0x00: regs[0] = value; break;
    case 0x04: regs[1] = value; break;
    case 0x08: regs[2] = value; break;
    case 0x18: regs[3] = value; break;
    case 0x20: regs[4] &= ~value; break;
    default: break;
    }
}

/* Capybara uses a fixed EXC_RETURN value and enters Handler outside IT. */
void h717_c_exception_enter(uint32_t vtor, uint32_t exception, uint32_t *transition)
{
    transition[0] = vtor + exception * 4;
    transition[1] = UINT32_C(0xfffffff9);
    transition[2] = 0;
    transition[3] = 1;
}

void h717_c_exception_resume(const uint32_t *frame, uint32_t *registers,
                             uint32_t *transition)
{
    for (unsigned i = 0; i < 4; ++i) registers[i] = frame[i];
    registers[12] = frame[4];
    transition[0] = frame[6] & ~UINT32_C(1);
    transition[1] = frame[5];
    transition[2] = h717_c_exception_it(frame[7]);
    transition[3] = 0;
}

uint32_t h717_c_buzzer_read(uint32_t *regs, uint32_t offset)
{
    if (offset >= 64) return 0;
    if (!offset && (regs[0] & 2)) {
        regs[0] &= ~UINT32_C(2);
        regs[2] = 0;
    }
    return regs[offset / 4];
}

void h717_c_buzzer_write(uint32_t *regs, uint32_t offset, uint32_t value)
{
    if (offset >= 64) return;
    if (!offset && (value & 2)) {
        regs[0] = value & ~UINT32_C(2);
        regs[2] = 0;
    } else {
        regs[offset / 4] = value;
    }
}

/* H717CP01 stores the little-endian JSON length and CRC32 after its magic. */
void h717_c_checkpoint_header(uint8_t *out, uint32_t length, uint32_t crc)
{
    static const uint8_t magic[8] = {'H', '7', '1', '7', 'C', 'P', '0', '1'};
    for (unsigned i = 0; i < 8; ++i) out[i] = magic[i];
    for (unsigned i = 0; i < 4; ++i) {
        out[8 + i] = (uint8_t)(length >> (8 * i));
        out[12 + i] = (uint8_t)(crc >> (8 * i));
    }
}

uint32_t h717_c_checkpoint_header_matches(const uint8_t *header,
                                           uint32_t length, uint32_t crc)
{
    uint8_t expected[16];
    h717_c_checkpoint_header(expected, length, crc);
    for (unsigned i = 0; i < sizeof expected; ++i)
        if (header[i] != expected[i]) return 0;
    return 1;
}

static uint32_t wire_read32(const uint8_t *bytes)
{
    return bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static void wire_write32(uint8_t *bytes, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) bytes[i] = (uint8_t)(value >> (8 * i));
}

static const uint8_t save_magic[] = {'H','7','1','7','S','A','V','1'};

void h717_c_save_header(uint8_t *header, uint32_t identity, uint32_t seconds,
                        uint32_t registers, uint32_t pages, uint32_t length)
{
    for (unsigned i = 0; i < sizeof save_magic; ++i) header[i] = save_magic[i];
    wire_write32(header + 8, identity);
    wire_write32(header + 12, seconds);
    wire_write32(header + 16, registers);
    wire_write32(header + 20, pages);
    wire_write32(header + 24, length);
    wire_write32(header + 28, 0);
}

uint32_t h717_c_save_validate(const uint8_t *bytes, size_t length,
                              uint32_t identity, uint32_t checksum)
{
    if (length < 32 || length > 1024 * 1024) return 0;
    for (unsigned i = 0; i < sizeof save_magic; ++i)
        if (bytes[i] != save_magic[i]) return 0;
    if (wire_read32(bytes + 8) != identity || wire_read32(bytes + 24) != length ||
        wire_read32(bytes + 28) != checksum) return 0;
    uint32_t registers = wire_read32(bytes + 16), pages = wire_read32(bytes + 20);
    if (registers > 256 || pages > 64 || 32 + 8 * registers + 4100 * pages != length)
        return 0;
    size_t cursor = 32 + 8 * registers;
    uint32_t previous = 0;
    for (uint32_t i = 0; i < pages; ++i, cursor += 4100) {
        uint32_t page = wire_read32(bytes + cursor);
        if (page >= 4096 || (i && page <= previous)) return 0;
        previous = page;
    }
    return 1;
}

void h717_c_save_register_write(uint8_t *record, uint32_t key, uint32_t value)
{
    wire_write32(record, key);
    wire_write32(record + 4, value);
}

void h717_c_save_register_read(const uint8_t *record, uint32_t *pair)
{
    pair[0] = wire_read32(record);
    pair[1] = wire_read32(record + 4);
}

void h717_c_save_page_write(uint8_t *record, uint32_t page, const uint8_t *bytes)
{
    wire_write32(record, page);
    for (unsigned i = 0; i < 4096; ++i) record[i + 4] = bytes[i];
}

uint32_t h717_c_save_page_read(const uint8_t *record, uint8_t *bytes)
{
    for (unsigned i = 0; i < 4096; ++i) bytes[i] = record[i + 4];
    return wire_read32(record);
}

uint32_t h717_c_pmu_read(uint32_t offset, const uint32_t *regs)
{
    return offset <= 0x14 && !(offset & 3) ? regs[offset / 4] : 0;
}

uint32_t h717_c_pmu_write(uint32_t offset, uint32_t value, uint32_t *regs)
{
    if (offset > 0x14 || (offset & 3)) return 0;
    if (offset == 4) regs[1] &= ~value;
    else regs[offset / 4] = value;
    return offset == 0 && (value & 3);
}

/* Legacy checkpoint byte arrays use decimal JSON numbers, in byte order. */
size_t h717_c_json_encode_bytes(const uint8_t *bytes, size_t length, uint8_t *out)
{
    size_t cursor = 0;
    out[cursor++] = '[';
    for (size_t i = 0; i < length; ++i) {
        unsigned value = bytes[i];
        if (i) out[cursor++] = ',';
        if (value >= 100) out[cursor++] = (uint8_t)('0' + value / 100);
        if (value >= 10) out[cursor++] = (uint8_t)('0' + value / 10 % 10);
        out[cursor++] = (uint8_t)('0' + value % 10);
    }
    out[cursor++] = ']';
    return cursor;
}

static size_t json_skip_space(const uint8_t *json, size_t length, size_t cursor)
{
    while (cursor < length) {
        uint8_t c = json[cursor];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
        ++cursor;
    }
    return cursor;
}

size_t h717_c_json_decode_bytes(const uint8_t *json, size_t length, uint8_t *out, size_t capacity)
{
    size_t cursor = json_skip_space(json, length, 0), count = 0;
    if (cursor == length || json[cursor++] != '[') return SIZE_MAX;
    cursor = json_skip_space(json, length, cursor);
    if (cursor < length && json[cursor] == ']')
        return json_skip_space(json, length, cursor + 1) == length ? 0 : SIZE_MAX;

    for (;;) {
        if (cursor == length || json[cursor] < '0' || json[cursor] > '9') return SIZE_MAX;
        unsigned value = json[cursor++] - '0';
        if (value != 0) {
            while (cursor < length && json[cursor] >= '0' && json[cursor] <= '9') {
                value = value * 10 + json[cursor++] - '0';
                if (value > 255) return SIZE_MAX;
            }
        }
        if (count == capacity) return SIZE_MAX;
        out[count++] = (uint8_t)value;
        cursor = json_skip_space(json, length, cursor);
        if (cursor == length) return SIZE_MAX;
        if (json[cursor] == ']')
            return json_skip_space(json, length, cursor + 1) == length ? count : SIZE_MAX;
        if (json[cursor++] != ',') return SIZE_MAX;
        cursor = json_skip_space(json, length, cursor);
    }
}


uint32_t h717_c_xip_read(uint32_t offset, uint32_t ctrl, uint32_t base)
{
    return offset == 0 ? ctrl : offset == 4 ? base : 0;
}

void h717_c_xip_write(uint32_t offset, uint32_t value, uint32_t *ctrl, uint32_t *base)
{
    if (offset == 0) *ctrl = value;
    if (offset == 4) *base = value;
}

static size_t json_u32_write(uint8_t *out, uint32_t value)
{
    uint8_t digits[10];
    size_t n = 0;
    do {
        digits[n++] = (uint8_t)('0' + value % 10);
        value /= 10;
    } while (value);
    for (size_t i = 0; i < n; ++i) out[i] = digits[n - i - 1];
    return n;
}

static int json_literal(const uint8_t *json, size_t length, size_t *cursor,
                        const char *literal)
{
    size_t pos = json_skip_space(json, length, *cursor);
    for (; *literal; ++literal)
        if (pos == length || json[pos++] != (uint8_t)*literal) return 0;
    *cursor = pos;
    return 1;
}

static int json_u32_read(const uint8_t *json, size_t length, size_t *cursor, uint32_t *out)
{
    size_t pos = json_skip_space(json, length, *cursor);
    if (pos == length || json[pos] < '0' || json[pos] > '9') return 0;
    uint32_t value = json[pos++] - '0';
    if (value != 0) {
        while (pos < length && json[pos] >= '0' && json[pos] <= '9') {
            uint32_t digit = json[pos++] - '0';
            if (value > (UINT32_MAX - digit) / 10) return 0;
            value = value * 10 + digit;
        }
    }
    *cursor = pos;
    *out = value;
    return 1;
}

/* The canonical XIP object occupies at most 37 bytes. */
size_t h717_c_xip_json_encode(uint8_t *out, uint32_t ctrl, uint32_t base)
{
    static const char prefix[] = "{\"ctrl\":";
    static const char separator[] = ",\"base\":";
    size_t pos = 0;
    for (size_t i = 0; i < sizeof prefix - 1; ++i) out[pos++] = prefix[i];
    pos += json_u32_write(out + pos, ctrl);
    for (size_t i = 0; i < sizeof separator - 1; ++i) out[pos++] = separator[i];
    pos += json_u32_write(out + pos, base);
    out[pos++] = '}';
    return pos;
}

uint32_t h717_c_xip_json_decode(const uint8_t *json, size_t length, uint32_t *values)
{
    size_t pos = 0;
    uint32_t ctrl, base;
    if (!json_literal(json, length, &pos, "{") ||
        !json_literal(json, length, &pos, "\"ctrl\"") ||
        !json_literal(json, length, &pos, ":") ||
        !json_u32_read(json, length, &pos, &ctrl) ||
        !json_literal(json, length, &pos, ",") ||
        !json_literal(json, length, &pos, "\"base\"") ||
        !json_literal(json, length, &pos, ":") ||
        !json_u32_read(json, length, &pos, &base) ||
        !json_literal(json, length, &pos, "}") ||
        json_skip_space(json, length, pos) != length) return 0;
    values[0] = ctrl;
    values[1] = base;
    return 1;
}

uint32_t h717_c_adc_read(uint32_t offset, uint32_t channel, uint32_t ready, uint32_t value)
{
    if (offset == 0) return channel;
    if (offset == 0x14 && ready) return 0x40 | (value & 0xfff);
    return 0;
}

uint32_t h717_c_adc_write(uint32_t offset, uint32_t value, uint32_t *channel)
{
    if (offset != 0) return 0;
    *channel = value;
    return 1;
}

/* Values are already encoded JSON. Keys come from the fixed checkpoint schema. */
void h717_c_json_write_member(uint8_t *out, const uint8_t *key, size_t key_length,
                              const uint8_t *value, size_t value_length, uint32_t first)
{
    size_t offset = 0;
    out[offset++] = first ? '{' : ',';
    out[offset++] = '"';
    for (size_t i = 0; i < key_length; ++i) out[offset++] = key[i];
    out[offset++] = '"';
    out[offset++] = ':';
    for (size_t i = 0; i < value_length; ++i) out[offset++] = value[i];
}

/* Canonical checkpoint keys are fixed ASCII. Return one complete value slice;
 * the field codec still validates its JSON and type. */
uint32_t h717_c_json_next_field(const uint8_t *json, size_t length, size_t *cursor,
                                const uint8_t *key, size_t key_length, uint32_t first,
                                size_t *begin, size_t *end)
{
    size_t pos = *cursor;
    if (!json_literal(json, length, &pos, first ? "{" : ",") ||
        !json_literal(json, length, &pos, "\"")) return 0;
    if (key_length >= length - pos) return 0;
    for (size_t i = 0; i < key_length; ++i)
        if (json[pos + i] != key[i]) return 0;
    pos += key_length;
    if (json[pos++] != '"' || !json_literal(json, length, &pos, ":")) return 0;
    pos = json_skip_space(json, length, pos);
    *begin = pos;
    size_t depth = 0;
    int quoted = 0;
    while (pos < length) {
        uint8_t c = json[pos];
        if (quoted) {
            if (c == '\\') {
                if (length - pos < 2) return 0;
                pos += 2;
                continue;
            }
            if (c == '"') quoted = 0;
        } else if (c == '"') {
            quoted = 1;
        } else if (c == '[' || c == '{') {
            ++depth;
        } else if (c == ']' || c == '}') {
            if (!depth) break;
            --depth;
        } else if (c == ',' && !depth) {
            break;
        }
        ++pos;
    }
    if (quoted || depth || pos == *begin || pos == length) return 0;
    *end = pos;
    *cursor = pos;
    return 1;
}

uint32_t h717_c_json_object_end(const uint8_t *json, size_t length, size_t cursor)
{
    return json_literal(json, length, &cursor, "}") &&
           json_skip_space(json, length, cursor) == length;
}

size_t h717_c_json_u64(uint8_t *out, uint64_t value)
{
    uint8_t digits[20];
    size_t count = 0;
    do {
        digits[count++] = (uint8_t)('0' + value % 10);
        value /= 10;
    } while (value);
    for (size_t i = 0; i < count; ++i) out[i] = digits[count - i - 1];
    return count;
}

uint32_t h717_c_json_parse_u64(const uint8_t *json, size_t length, uint64_t *out)
{
    size_t pos = json_skip_space(json, length, 0);
    if (pos == length || json[pos] < '0' || json[pos] > '9') return 0;
    uint64_t value = json[pos++] - '0';
    if (value) {
        while (pos < length && json[pos] >= '0' && json[pos] <= '9') {
            unsigned digit = json[pos++] - '0';
            if (value > (UINT64_MAX - digit) / 10) return 0;
            value = value * 10 + digit;
        }
    }
    if (json_skip_space(json, length, pos) != length) return 0;
    *out = value;
    return 1;
}

uint32_t h717_c_json_parse_bool(const uint8_t *json, size_t length, uint64_t *out)
{
    size_t pos = 0;
    if (json_literal(json, length, &pos, "true")) *out = 1;
    else if (json_literal(json, length, &pos, "false")) *out = 0;
    else return 0;
    return json_skip_space(json, length, pos) == length;
}

static size_t checkpoint_encode_words(uint8_t *out, const uint32_t *words, size_t count)
{
    size_t size = 0;
    out[size++] = '[';
    for (size_t i = 0; i < count; ++i) {
        if (i) out[size++] = ',';
        size += h717_c_json_u64(out + size, words[i]);
    }
    out[size++] = ']';
    return size;
}

static bool checkpoint_decode_words(const uint8_t *json, size_t length, uint32_t *words,
                                     size_t count)
{
    size_t pos = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!json_literal(json, length, &pos, i == 0 ? "[" : ",")) return false;
        pos = json_skip_space(json, length, pos);
        size_t begin = pos;
        while (pos < length && json[pos] >= '0' && json[pos] <= '9') ++pos;
        uint64_t value;
        if (!h717_c_json_parse_u64(json + begin, pos - begin, &value) ||
            value > UINT32_MAX) return false;
        words[i] = (uint32_t)value;
    }
    return json_literal(json, length, &pos, "]") &&
           json_skip_space(json, length, pos) == length;
}

/* The register object occupies at most 384 bytes with decimal u32 values. */
size_t h717_c_checkpoint_encode_regs(uint8_t out[384], const h717_c_registers *regs)
{
    const char *keys[] = {"msp", "psp", "lr", "pc", "xpsr", "primask", "basepri",
                          "faultmask", "control", "itstate"};
    const uint32_t values[] = {regs->msp, regs->psp, regs->lr, regs->pc, regs->xpsr,
                               regs->primask, regs->basepri, regs->faultmask,
                               regs->control, regs->itstate};
    uint8_t array[144], decimal[20];
    size_t count = checkpoint_encode_words(array, regs->r, 13);
    h717_c_json_write_member(out, (const uint8_t *)"r", 1, array, count, 1);
    size_t cursor = count + 5;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        size_t key_length = strlen(keys[i]);
        count = h717_c_json_u64(decimal, values[i]);
        h717_c_json_write_member(out + cursor, (const uint8_t *)keys[i], key_length,
                                decimal, count, 0);
        cursor += key_length + count + 4;
    }
    const char *mode = regs->mode == 0 ? "\"Thread\"" : "\"Handler\"";
    count = strlen(mode);
    h717_c_json_write_member(out + cursor, (const uint8_t *)"mode", 4,
                            (const uint8_t *)mode, count, 0);
    cursor += count + 8;
    out[cursor++] = '}';
    return cursor;
}

bool h717_c_checkpoint_decode_regs(const uint8_t *json, size_t length, h717_c_registers *regs)
{
    h717_c_registers candidate = {0};
    const char *keys[] = {"msp", "psp", "lr", "pc", "xpsr", "primask", "basepri",
                          "faultmask", "control", "itstate"};
    uint32_t *values[] = {&candidate.msp, &candidate.psp, &candidate.lr, &candidate.pc,
                          &candidate.xpsr, &candidate.primask, &candidate.basepri,
                          &candidate.faultmask, &candidate.control};
    size_t cursor = 0, begin, end;
    if (!h717_c_json_next_field(json, length, &cursor, (const uint8_t *)"r", 1, 1,
                                &begin, &end)) return false;
    if (!checkpoint_decode_words(json + begin, end - begin, candidate.r, 13)) return false;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        uint64_t value;
        if (!h717_c_json_next_field(json, length, &cursor, (const uint8_t *)keys[i],
                                    strlen(keys[i]), 0, &begin, &end) ||
            !h717_c_json_parse_u64(json + begin, end - begin, &value)) return false;
        if (i < sizeof(values) / sizeof(values[0])) {
            if (value > UINT32_MAX) return false;
            *values[i] = (uint32_t)value;
        } else {
            if (value > UINT8_MAX) return false;
            candidate.itstate = (uint8_t)value;
        }
    }
    if (!h717_c_json_next_field(json, length, &cursor, (const uint8_t *)"mode", 4, 0,
                                &begin, &end)) return false;
    size_t pos = begin;
    if (json_literal(json, end, &pos, "\"Handler\"")) candidate.mode = 1;
    else if (!json_literal(json, end, &pos, "\"Thread\"")) return false;
    if (json_skip_space(json, end, pos) != end ||
        !h717_c_json_object_end(json, length, cursor)) return false;
    *regs = candidate;
    return true;
}

static const char *const checkpoint_nvic_keys[] = {
    "iser", "icer", "ispr", "icpr", "syst_csr", "syst_rvr", "syst_cvr", "vtor",
    "aircr_prigroup", "reset_requested", "systick_pending", "en_attente"
};

size_t h717_c_checkpoint_encode_nvic(uint8_t out[576], const h717_c_checkpoint_nvic *nvic)
{
    const uint32_t *const banks[] = {nvic->iser, nvic->icer, nvic->ispr, nvic->icpr};
    const uint8_t flags[] = {nvic->reset_requested, nvic->systick_pending, nvic->en_attente};
    size_t cursor = 0;
    for (size_t i = 0; i < sizeof(checkpoint_nvic_keys) / sizeof(checkpoint_nvic_keys[0]); ++i) {
        uint8_t value[89];
        size_t count;
        if (i < 4) {
            count = checkpoint_encode_words(value, banks[i], 8);
        } else if (i < 9) {
            count = h717_c_json_u64(value, nvic->system[i - 4]);
        } else {
            const char *flag = flags[i - 9] ? "true" : "false";
            count = strlen(flag);
            memcpy(value, flag, count);
        }
        const char *key = checkpoint_nvic_keys[i];
        size_t key_length = strlen(key);
        h717_c_json_write_member(out + cursor, (const uint8_t *)key, key_length, value, count, i == 0);
        cursor += key_length + count + 4;
    }
    out[cursor++] = '}';
    return cursor;
}

bool h717_c_checkpoint_decode_nvic(const uint8_t *json, size_t length, h717_c_checkpoint_nvic *nvic)
{
    h717_c_checkpoint_nvic candidate = {0};
    uint32_t *const banks[] = {candidate.iser, candidate.icer, candidate.ispr, candidate.icpr};
    uint8_t *const flags[] = {&candidate.reset_requested, &candidate.systick_pending, &candidate.en_attente};
    size_t cursor = 0;
    for (size_t i = 0; i < sizeof(checkpoint_nvic_keys) / sizeof(checkpoint_nvic_keys[0]); ++i) {
        const char *key = checkpoint_nvic_keys[i];
        size_t begin, end;
        if (!h717_c_json_next_field(json, length, &cursor, (const uint8_t *)key, strlen(key),
                                    i == 0, &begin, &end)) return false;
        uint64_t value;
        if (i < 4) {
            if (!checkpoint_decode_words(json + begin, end - begin, banks[i], 8)) return false;
        } else if (i < 9) {
            if (!h717_c_json_parse_u64(json + begin, end - begin, &value) || value > UINT32_MAX)
                return false;
            candidate.system[i - 4] = (uint32_t)value;
        } else {
            if (!h717_c_json_parse_bool(json + begin, end - begin, &value)) return false;
            *flags[i - 9] = (uint8_t)value;
        }
    }
    if (!h717_c_json_object_end(json, length, cursor)) return false;
    *nvic = candidate;
    return true;
}

bool h717_c_checkpoint_decode_cpu(const uint8_t *json, size_t length,
                                  h717_c_checkpoint_cpu *cpu, size_t *cursor)
{
    h717_c_checkpoint_cpu candidate = {0};
    size_t pos = 0, begin, end;
    uint64_t value;
    if (!h717_c_json_next_field(json, length, &pos, (const uint8_t *)"identity", 8, 1, &begin, &end) ||
        !h717_c_json_parse_u64(json + begin, end - begin, &value) || value > UINT32_MAX)
        return false;
    candidate.identity = (uint32_t)value;
    if (!h717_c_json_next_field(json, length, &pos, (const uint8_t *)"regs", 4, 0, &begin, &end) ||
        !h717_c_checkpoint_decode_regs(json + begin, end - begin, &candidate.regs))
        return false;
    if (!h717_c_json_next_field(json, length, &pos, (const uint8_t *)"nvic", 4, 0, &begin, &end) ||
        !h717_c_checkpoint_decode_nvic(json + begin, end - begin, &candidate.nvic))
        return false;
    if (!h717_c_json_next_field(json, length, &pos, (const uint8_t *)"cycles", 6, 0, &begin, &end) ||
        !h717_c_json_parse_u64(json + begin, end - begin, &candidate.cycles))
        return false;
    if (!h717_c_json_next_field(json, length, &pos, (const uint8_t *)"pending_cycles", 14, 0, &begin, &end) ||
        !h717_c_json_parse_u64(json + begin, end - begin, &value) || value >= 256)
        return false;
    candidate.pending_cycles = (uint32_t)value;
    if (!h717_c_json_next_field(json, length, &pos, (const uint8_t *)"halted", 6, 0, &begin, &end) ||
        !h717_c_json_parse_bool(json + begin, end - begin, &value))
        return false;
    candidate.halted = (uint8_t)value;
    *cpu = candidate;
    *cursor = pos;
    return true;
}

size_t h717_c_checkpoint_encode_page(uint8_t out[16399], uint32_t page,
                                     const uint8_t bytes[4096])
{
    size_t cursor = 0;
    out[cursor++] = '[';
    cursor += h717_c_json_u64(out + cursor, page);
    out[cursor++] = ',';
    cursor += h717_c_json_encode_bytes(bytes, 4096, out + cursor);
    out[cursor++] = ']';
    return cursor;
}

bool h717_c_checkpoint_decode_pages(const uint8_t *json, size_t length, uint32_t rom_pages,
                                    uint8_t scratch[4096], h717_c_checkpoint_page_sink sink,
                                    void *context)
{
    size_t cursor = 0;
    uint32_t seen[64];
    size_t count = 0;
    if (!sink || !json_literal(json, length, &cursor, "[")) return false;
    size_t end = cursor;
    if (json_literal(json, length, &end, "]"))
        return json_skip_space(json, length, end) == length;

    do {
        if (count == sizeof(seen) / sizeof(seen[0]) ||
            !json_literal(json, length, &cursor, "[")) return false;
        cursor = json_skip_space(json, length, cursor);
        size_t begin = cursor;
        while (cursor < length && json[cursor] >= '0' && json[cursor] <= '9') ++cursor;
        uint64_t page;
        if (!h717_c_json_parse_u64(json + begin, cursor - begin, &page) || page >= rom_pages ||
            !json_literal(json, length, &cursor, ",")) return false;
        for (size_t i = 0; i < count; ++i)
            if (seen[i] == page) return false;

        begin = json_skip_space(json, length, cursor);
        cursor = begin;
        while (cursor < length && json[cursor] != ']') ++cursor;
        if (cursor == length ||
            h717_c_json_decode_bytes(json + begin, ++cursor - begin, scratch, 4096) != 4096 ||
            !json_literal(json, length, &cursor, "]") || !sink(context, (uint32_t)page, scratch))
            return false;
        seen[count++] = (uint32_t)page;
    } while (json_literal(json, length, &cursor, ","));

    return json_literal(json, length, &cursor, "]") &&
           json_skip_space(json, length, cursor) == length;
}

static bool checkpoint_field_null(h717_c_checkpoint_field field)
{
    size_t cursor = 0;
    return json_literal(field.json, field.length, &cursor, "null") &&
           json_skip_space(field.json, field.length, cursor) == field.length;
}

static bool checkpoint_field_bool(h717_c_checkpoint_field field, bool *out)
{
    uint64_t value;
    if (!h717_c_json_parse_bool(field.json, field.length, &value)) return false;
    *out = value != 0;
    return true;
}

static bool checkpoint_field_u32(h717_c_checkpoint_field field, uint32_t *out)
{
    uint64_t value;
    if (!h717_c_json_parse_u64(field.json, field.length, &value) || value > UINT32_MAX)
        return false;
    *out = (uint32_t)value;
    return true;
}

static bool checkpoint_decode_dial(h717_c_checkpoint_field field, h717_c_checkpoint_metadata *out)
{
    const uint8_t *json = field.json;
    size_t length = field.length, cursor = 0;
    if (!json_literal(json, length, &cursor, "[")) return false;
    size_t end = cursor;
    if (json_literal(json, length, &end, "]"))
        return json_skip_space(json, length, end) == length;

    do {
        if (out->dial_count == sizeof out->dial || !json_literal(json, length, &cursor, "["))
            return false;
        uint8_t edge = 0;
        for (unsigned bit = 0; bit < 2; ++bit) {
            if (bit && !json_literal(json, length, &cursor, ",")) return false;
            if (json_literal(json, length, &cursor, "true")) edge |= (uint8_t)(1u << bit);
            else if (!json_literal(json, length, &cursor, "false")) return false;
        }
        if (!json_literal(json, length, &cursor, "]")) return false;
        out->dial[out->dial_count++] = edge;
    } while (json_literal(json, length, &cursor, ","));
    return json_literal(json, length, &cursor, "]") &&
           json_skip_space(json, length, cursor) == length;
}

bool h717_c_checkpoint_decode_metadata(const h717_c_checkpoint_view *view,
                                       h717_c_checkpoint_metadata *metadata)
{
    h717_c_checkpoint_metadata candidate = {0};
    uint32_t buttons;
    if (!checkpoint_decode_words(view->erase_registers.json, view->erase_registers.length,
                                  candidate.erase_registers, 2) ||
        !checkpoint_field_bool(view->uart_diagnostic, &candidate.uart_diagnostic) ||
        !checkpoint_field_bool(view->pram_loaded, &candidate.pram_loaded) ||
        !checkpoint_field_bool(view->boot_hidden, &candidate.boot_hidden) ||
        !checkpoint_field_u32(view->bus_pc, &candidate.bus_pc) ||
        !checkpoint_field_u32(view->flash_error, &candidate.flash_error) ||
        !checkpoint_field_u32(view->stop, &candidate.stop) ||
        !checkpoint_field_u32(view->buttons, &buttons) || buttons > 15)
        return false;
    candidate.buttons = (uint8_t)buttons;
    if (!h717_c_json_parse_u64(view->flash_revision.json, view->flash_revision.length,
                               &candidate.flash_revision) ||
        !h717_c_json_parse_u64(view->instructions.json, view->instructions.length,
                               &candidate.instructions) ||
        !h717_c_json_parse_u64(view->dial_due.json, view->dial_due.length, &candidate.dial_due) ||
        !checkpoint_decode_dial(view->dial, &candidate))
        return false;

    candidate.erase_pending = !checkpoint_field_null(view->erase_pending);
    candidate.wall_valid = !checkpoint_field_null(view->wall);
    candidate.shown_valid = !checkpoint_field_null(view->shown_enabled);
    if ((candidate.erase_pending &&
         !checkpoint_decode_words(view->erase_pending.json, view->erase_pending.length,
                                   candidate.erase_span, 2)) ||
        (candidate.wall_valid &&
         !checkpoint_decode_words(view->wall.json, view->wall.length, candidate.wall, 2)) ||
        (candidate.shown_valid &&
         !checkpoint_field_bool(view->shown_enabled, &candidate.shown_enabled)))
        return false;
    *metadata = candidate;
    return true;
}

static bool checkpoint_next(h717_c_checkpoint_field object, size_t *cursor, const char *key,
                             h717_c_checkpoint_field *field)
{
    size_t begin, end;
    if (!h717_c_json_next_field(object.json, object.length, cursor, (const uint8_t *)key,
                                strlen(key), *cursor == 0, &begin, &end)) return false;
    *field = (h717_c_checkpoint_field){object.json + begin, end - begin};
    return true;
}

bool h717_c_checkpoint_display_field(h717_c_checkpoint_field peripherals,
                                      h717_c_checkpoint_field *display)
{
    size_t cursor = 0;
    h717_c_checkpoint_field ignored;
    return checkpoint_next(peripherals, &cursor, "sys", &ignored) &&
           checkpoint_next(peripherals, &cursor, "fuses", &ignored) &&
           checkpoint_next(peripherals, &cursor, "snsys", &ignored) &&
           checkpoint_next(peripherals, &cursor, "display", display);
}

static bool checkpoint_regs(h717_c_checkpoint_field field, h717_c_checkpoint_devices *devices)
{
    size_t pos = 0;
    if (!json_literal(field.json, field.length, &pos, "{")) return false;
    size_t empty = pos;
    if (json_literal(field.json, field.length, &empty, "}"))
        return json_skip_space(field.json, field.length, empty) == field.length;
    do {
        if (devices->snsys_count == H717_C_SNSYS_REGS ||
            !json_literal(field.json, field.length, &pos, "\"")) return false;
        size_t start = pos;
        while (pos < field.length && field.json[pos] >= '0' && field.json[pos] <= '9') ++pos;
        uint64_t key;
        if (!h717_c_json_parse_u64(field.json + start, pos - start, &key) || key > UINT32_MAX ||
            pos == field.length || field.json[pos++] != '"' ||
            !json_literal(field.json, field.length, &pos, ":")) return false;
        start = json_skip_space(field.json, field.length, pos);
        pos = start;
        while (pos < field.length && field.json[pos] >= '0' && field.json[pos] <= '9') ++pos;
        uint64_t value;
        if (!h717_c_json_parse_u64(field.json + start, pos - start, &value) || value > UINT32_MAX)
            return false;
        unsigned count = devices->snsys_count;
        /* Serde serializes BTreeMap keys in numeric order. */
        if (count && key <= devices->snsys[count - 1].key) return false;
        devices->snsys[count] = (h717_c_checkpoint_reg){(uint32_t)key, (uint32_t)value};
        devices->snsys_count = count + 1;
    } while (json_literal(field.json, field.length, &pos, ","));
    return json_literal(field.json, field.length, &pos, "}") &&
           json_skip_space(field.json, field.length, pos) == field.length;
}

static bool checkpoint_value(h717_c_checkpoint_field object, size_t *cursor, const char *key,
                              uint32_t *out)
{
    h717_c_checkpoint_field value;
    return checkpoint_next(object, cursor, key, &value) && checkpoint_field_u32(value, out);
}

static bool checkpoint_counter(h717_c_checkpoint_field object, size_t *cursor, const char *key,
                                uint64_t *out)
{
    h717_c_checkpoint_field value;
    return checkpoint_next(object, cursor, key, &value) &&
           h717_c_json_parse_u64(value.json, value.length, out);
}

static bool checkpoint_flag(h717_c_checkpoint_field object, size_t *cursor, const char *key,
                             bool *out)
{
    h717_c_checkpoint_field value;
    return checkpoint_next(object, cursor, key, &value) && checkpoint_field_bool(value, out);
}

static bool checkpoint_rtc(h717_c_checkpoint_field rtc, h717_c_checkpoint_devices *devices)
{
    h717_c_checkpoint_field regs;
    size_t cursor = 0;
    return checkpoint_next(rtc, &cursor, "regs", &regs) && checkpoint_regs(regs, devices) &&
           checkpoint_flag(rtc, &cursor, "pll_locked", &devices->pll_locked) &&
           checkpoint_value(rtc, &cursor, "secondes", &devices->rtc_seconds) &&
           checkpoint_counter(rtc, &cursor, "reste", &devices->rtc_remainder) &&
           devices->rtc_remainder < UINT64_C(96000000) &&
           checkpoint_flag(rtc, &cursor, "reveil_demande", &devices->wake_requested) &&
           checkpoint_flag(rtc, &cursor, "power_down_requested", &devices->power_down) &&
           h717_c_json_object_end(rtc.json, rtc.length, cursor);
}

static bool checkpoint_periodic(h717_c_checkpoint_field item, h717_c_checkpoint_gpio *port)
{
    port->periodic = !checkpoint_field_null(item);
    if (!port->periodic) return true;
    const uint8_t *json = item.json;
    size_t length = item.length, cursor = 0;
    uint64_t values[2];
    for (unsigned i = 0; i < 2; ++i) {
        if (!json_literal(json, length, &cursor, i == 0 ? "[" : ",")) return false;
        cursor = json_skip_space(json, length, cursor);
        size_t begin = cursor;
        while (cursor < length && json[cursor] >= '0' && json[cursor] <= '9') ++cursor;
        if (!h717_c_json_parse_u64(json + begin, cursor - begin, &values[i])) return false;
    }
    if (values[0] >= 32 || !json_literal(json, length, &cursor, "]") ||
        json_skip_space(json, length, cursor) != length) return false;
    port->periodic_pin = (uint32_t)values[0];
    port->half_period = values[1];
    return true;
}

static bool checkpoint_gpio(h717_c_checkpoint_field gpio, h717_c_checkpoint_gpio *port)
{
    size_t cursor = 0;
    h717_c_checkpoint_field periodic;
    return checkpoint_value(gpio, &cursor, "entrees", &port->inputs) &&
           checkpoint_value(gpio, &cursor, "sorties", &port->regs[0]) &&
           checkpoint_value(gpio, &cursor, "direction", &port->regs[1]) &&
           checkpoint_value(gpio, &cursor, "mode", &port->regs[2]) &&
           checkpoint_next(gpio, &cursor, "periodique", &periodic) && checkpoint_periodic(periodic, port) &&
           checkpoint_value(gpio, &cursor, "irq_enable", &port->regs[3]) &&
           checkpoint_value(gpio, &cursor, "irq_status", &port->regs[4]) &&
           checkpoint_counter(gpio, &cursor, "cycles", &port->cycles) &&
           h717_c_json_object_end(gpio.json, gpio.length, cursor);
}

static bool checkpoint_pmu(h717_c_checkpoint_field pmu, h717_c_checkpoint_devices *devices)
{
    static const char *const keys[] = {"ctrl", "status", "wakeup_en", "latch_p0", "latch_p1", "latch_p2"};
    size_t cursor = 0;
    for (unsigned i = 0; i < 6; ++i)
        if (!checkpoint_value(pmu, &cursor, keys[i], &devices->pmu[i])) return false;
    return checkpoint_flag(pmu, &cursor, "deep_sleep_active", &devices->pmu_sleep) &&
           h717_c_json_object_end(pmu.json, pmu.length, cursor);
}

static bool checkpoint_dma(h717_c_checkpoint_field object, h717_c_dma *dma)
{
    size_t cursor = 0;
    h717_c_checkpoint_field channels;
    if (!checkpoint_next(object, &cursor, "canaux", &channels)) return false;
    size_t index = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!json_literal(channels.json, channels.length, &index, i == 0 ? "[" : ",")) return false;
        index = json_skip_space(channels.json, channels.length, index);
        size_t begin = index;
        while (index < channels.length && channels.json[index] != '}') ++index;
        if (index == channels.length) return false;
        h717_c_checkpoint_field channel = {channels.json + begin, index + 1 - begin};
        ++index;
        h717_c_dma_channel *out = &dma->channels[i];
        size_t pos = 0;
        if (!checkpoint_value(channel, &pos, "ctrl", &out->ctrl) ||
            !checkpoint_value(channel, &pos, "config", &out->config) ||
            !checkpoint_value(channel, &pos, "source", &out->source) ||
            !checkpoint_value(channel, &pos, "destination", &out->destination) ||
            !checkpoint_value(channel, &pos, "reserve", &out->reserved) ||
            !checkpoint_value(channel, &pos, "compte", &out->count) ||
            !h717_c_json_object_end(channel.json, channel.length, pos)) return false;
    }
    return json_literal(channels.json, channels.length, &index, "]") &&
           json_skip_space(channels.json, channels.length, index) == channels.length &&
           checkpoint_value(object, &cursor, "status", &dma->status) &&
           checkpoint_value(object, &cursor, "commande", &dma->command) &&
           checkpoint_flag(object, &cursor, "irq_a_lever", &dma->irq) &&
           h717_c_json_object_end(object.json, object.length, cursor);
}

bool h717_c_checkpoint_decode_devices(h717_c_checkpoint_field peripherals,
                                      h717_c_checkpoint_devices *devices)
{
    /* A failed decode leaves only the caller's temporary staging object dirty. */
    memset(devices, 0, sizeof(*devices));
    size_t cursor = 0, pos = 0;
    h717_c_checkpoint_field ignored, rtc, crc, battery, dma, gpio, pmu;
    if (!checkpoint_next(peripherals, &cursor, "sys", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "fuses", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "snsys", &rtc) ||
        !checkpoint_next(peripherals, &cursor, "display", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "gpio", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "uart", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "timers", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "xip", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "adc", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "flashctl", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "crc", &crc) ||
        !checkpoint_next(peripherals, &cursor, "adc_pile", &battery) ||
        !checkpoint_next(peripherals, &cursor, "tic", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "dma", &dma) ||
        !checkpoint_rtc(rtc, devices) || !checkpoint_dma(dma, &devices->dma))
        return false;
    static const char *const ports[] = {"port0", "port1", "port2"};
    for (unsigned i = 0; i < 3; ++i) {
        if (!checkpoint_next(peripherals, &cursor, ports[i], &gpio) ||
            !checkpoint_gpio(gpio, &devices->ports[i])) return false;
    }
    if (!checkpoint_next(peripherals, &cursor, "spi0", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "pmu", &pmu) ||
        !checkpoint_pmu(pmu, devices) ||
        !checkpoint_value(battery, &pos, "ctrl", &devices->battery_ctrl) ||
        !checkpoint_value(battery, &pos, "commande", &devices->battery_cmd) ||
        !checkpoint_value(battery, &pos, "echantillon", &devices->battery_sample) ||
        !checkpoint_flag(battery, &pos, "irq_a_lever", &devices->battery_irq) ||
        !checkpoint_flag(battery, &pos, "en_marche", &devices->battery_running) ||
        !checkpoint_counter(battery, &pos, "cycles", &devices->battery_cycles) ||
        !h717_c_json_object_end(battery.json, battery.length, pos))
        return false;

    pos = 0;
    return checkpoint_value(crc, &pos, "ctrl", &devices->crc[0]) &&
           checkpoint_value(crc, &pos, "source", &devices->crc[1]) &&
           checkpoint_value(crc, &pos, "length", &devices->crc[2]) &&
           checkpoint_value(crc, &pos, "config", &devices->crc[5]) &&
           checkpoint_value(crc, &pos, "polynome", &devices->crc[6]) &&
           checkpoint_value(crc, &pos, "resultat", &devices->crc[7]) &&
           checkpoint_value(crc, &pos, "mode_a", &devices->crc[3]) &&
           checkpoint_value(crc, &pos, "mode_b", &devices->crc[4]) &&
           checkpoint_counter(crc, &pos, "calculs", &devices->checksum_calculations) &&
           h717_c_json_object_end(crc.json, crc.length, pos);
}

bool h717_c_checkpoint_decode_timing(h717_c_checkpoint_field peripherals,
                                     h717_c_checkpoint_timing *timing)
{
    h717_c_checkpoint_timing candidate = {0};
    h717_c_checkpoint_field sys, timers, xip, field;
    size_t cursor = 0;
    if (!checkpoint_next(peripherals, &cursor, "sys", &sys) ||
        !checkpoint_next(peripherals, &cursor, "fuses", &field) ||
        !checkpoint_next(peripherals, &cursor, "snsys", &field) ||
        !checkpoint_next(peripherals, &cursor, "display", &field) ||
        !checkpoint_next(peripherals, &cursor, "gpio", &field) ||
        !checkpoint_next(peripherals, &cursor, "uart", &field) ||
        !checkpoint_next(peripherals, &cursor, "timers", &timers) ||
        !checkpoint_next(peripherals, &cursor, "xip", &xip))
        return false;

    cursor = 0;
    if (!checkpoint_next(sys, &cursor, "osc_ctrl", &field) ||
        !checkpoint_field_u32(field, &candidate.sys.osc_ctrl) ||
        !checkpoint_next(sys, &cursor, "pinctrl", &field) ||
        !checkpoint_field_u32(field, &candidate.sys.pinctrl) ||
        !checkpoint_next(sys, &cursor, "clk_ctrl", &field) ||
        !checkpoint_field_u32(field, &candidate.sys.clk_ctrl) ||
        !h717_c_json_object_end(sys.json, sys.length, cursor)) return false;

    cursor = 0;
    if (!checkpoint_next(xip, &cursor, "ctrl", &field) ||
        !checkpoint_field_u32(field, &candidate.xip_ctrl) ||
        !checkpoint_next(xip, &cursor, "base", &field) ||
        !checkpoint_field_u32(field, &candidate.xip_base) ||
        !h717_c_json_object_end(xip.json, xip.length, cursor)) return false;

    cursor = 0;
    if (!checkpoint_next(timers, &cursor, "timer0_count", &field) ||
        !checkpoint_field_u32(field, &candidate.timers.count) ||
        !checkpoint_next(timers, &cursor, "timer0_reload", &field) ||
        !checkpoint_field_u32(field, &candidate.timers.reload) ||
        !checkpoint_next(timers, &cursor, "timer0_ctrl", &field) ||
        !checkpoint_field_u32(field, &candidate.timers.control) ||
        !checkpoint_next(timers, &cursor, "wdt_count", &field) ||
        !checkpoint_field_u32(field, &candidate.timers.watchdog_count) ||
        !checkpoint_next(timers, &cursor, "wdt_enabled", &field) ||
        !checkpoint_field_bool(field, &candidate.timers.watchdog_enabled))
        return false;
    if (checkpoint_next(timers, &cursor, "buzzer_regs", &field) &&
        !checkpoint_decode_words(field.json, field.length, candidate.timers.buzzer_regs, 16))
        return false;
    if (!h717_c_json_object_end(timers.json, timers.length, cursor)) return false;
    *timing = candidate;
    return true;
}

static bool checkpoint_display_pixels(h717_c_checkpoint_field field, uint16_t *pixels)
{
    size_t cursor = 0;
    const uint8_t *json = field.json;
    size_t length = field.length;
    for (size_t i = 0; i < H717_C_LCD_PIXELS; ++i) {
        if (!json_literal(json, length, &cursor, i ? "," : "[")) return false;
        cursor = json_skip_space(json, length, cursor);
        size_t begin = cursor;
        while (cursor < length && json[cursor] >= '0' && json[cursor] <= '9') ++cursor;
        uint64_t value;
        if (!h717_c_json_parse_u64(json + begin, cursor - begin, &value) || value > UINT16_MAX)
            return false;
        pixels[i] = (uint16_t)value;
    }
    return json_literal(json, length, &cursor, "]") &&
           json_skip_space(json, length, cursor) == length;
}

static bool checkpoint_panel_stream(h717_c_checkpoint_field object, h717_c_lcd_checkpoint *lcd)
{
    size_t cursor = 0;
    uint32_t scalar, words[2];
    h717_c_checkpoint_field field;
    if (!checkpoint_next(object, &cursor, "command", &field) ||
        !checkpoint_field_u32(field, &scalar) || scalar > UINT8_MAX) return false;
    lcd->command = (uint8_t)scalar;
    if (!checkpoint_next(object, &cursor, "params", &field)) return false;
    size_t count = h717_c_json_decode_bytes(field.json, field.length, lcd->params, sizeof lcd->params);
    if (count == SIZE_MAX) return false;
    lcd->param_count = (uint8_t)count;

    if (!checkpoint_next(object, &cursor, "columns", &field) ||
        !checkpoint_decode_words(field.json, field.length, words, 2) ||
        words[0] > UINT16_MAX || words[1] > UINT16_MAX) return false;
    lcd->columns[0] = (uint16_t)words[0];
    lcd->columns[1] = (uint16_t)words[1];

    if (!checkpoint_next(object, &cursor, "rows", &field) ||
        !checkpoint_decode_words(field.json, field.length, words, 2) ||
        words[0] > UINT16_MAX || words[1] > UINT16_MAX) return false;
    lcd->rows[0] = (uint16_t)words[0];
    lcd->rows[1] = (uint16_t)words[1];

    if (!checkpoint_next(object, &cursor, "x", &field) ||
        !checkpoint_field_u32(field, &scalar) || scalar > UINT16_MAX) return false;
    lcd->x = (uint16_t)scalar;
    if (!checkpoint_next(object, &cursor, "y", &field) ||
        !checkpoint_field_u32(field, &scalar) || scalar > UINT16_MAX) return false;
    lcd->y = (uint16_t)scalar;
    if (!checkpoint_next(object, &cursor, "high", &field)) return false;
    lcd->high_pending = !checkpoint_field_null(field);
    if (lcd->high_pending) {
        if (!checkpoint_field_u32(field, &scalar) || scalar > UINT8_MAX) return false;
        lcd->high = (uint8_t)scalar;
    }
    return h717_c_json_object_end(object.json, object.length, cursor);
}

bool h717_c_checkpoint_decode_display(h717_c_checkpoint_field object,
                                       h717_c_lcd_checkpoint *lcd, uint16_t pixels[H717_C_LCD_PIXELS])
{
    h717_c_lcd_checkpoint candidate = {0};
    h717_c_checkpoint_field field, vram;
    size_t cursor = 0;
    uint32_t width, height;
    bool my_lab;
    if (!checkpoint_next(object, &cursor, "ctrl", &field) ||
        !checkpoint_field_u32(field, &candidate.ctrl) ||
        !checkpoint_next(object, &cursor, "fb_base_addr", &field) ||
        !checkpoint_field_u32(field, &candidate.fb_base_addr) ||
        !checkpoint_next(object, &cursor, "width", &field) ||
        !checkpoint_field_u32(field, &width) || width != 128 ||
        !checkpoint_next(object, &cursor, "height", &field) ||
        !checkpoint_field_u32(field, &height) || height != 128 ||
        !checkpoint_next(object, &cursor, "vram", &vram) ||
        !checkpoint_next(object, &cursor, "is_enabled", &field) ||
        !checkpoint_field_bool(field, &candidate.enabled) ||
        !checkpoint_next(object, &cursor, "dirty", &field) ||
        !checkpoint_field_bool(field, &candidate.dirty) ||
        !checkpoint_next(object, &cursor, "trames", &field) ||
        !h717_c_json_parse_u64(field.json, field.length, &candidate.frames) ||
        !checkpoint_next(object, &cursor, "stream", &field) ||
        !checkpoint_panel_stream(field, &candidate) ||
        !checkpoint_next(object, &cursor, "my_lab", &field) ||
        !checkpoint_field_bool(field, &my_lab) || my_lab ||
        !h717_c_json_object_end(object.json, object.length, cursor) ||
        !checkpoint_display_pixels(vram, pixels))
        return false;
    *lcd = candidate;
    return true;
}

static size_t checkpoint_write_field(uint8_t *out, size_t cursor, const char *key,
                                      const uint8_t *value, size_t length)
{
    size_t key_length = strlen(key);
    h717_c_json_write_member(out + cursor, (const uint8_t *)key, key_length, value, length, cursor == 0);
    return cursor + key_length + length + 4;
}

static size_t checkpoint_write_num(uint8_t *out, size_t cursor, const char *key, uint64_t number)
{
    uint8_t value[20];
    size_t length = h717_c_json_u64(value, number);
    return checkpoint_write_field(out, cursor, key, value, length);
}

static size_t checkpoint_write_token(uint8_t *out, size_t cursor, const char *key, const char *value)
{
    return checkpoint_write_field(out, cursor, key, (const uint8_t *)value, strlen(value));
}

static bool checkpoint_uart_queue(h717_c_checkpoint_field object, size_t *cursor,
                                  const char *key, h717_c_uart_queue *queue,
                                  uint8_t *bytes, size_t capacity)
{
    h717_c_checkpoint_field field;
    if (!checkpoint_next(object, cursor, key, &field)) return false;
    size_t count = h717_c_json_decode_bytes(field.json, field.length, bytes, capacity);
    if (count == SIZE_MAX) return false;
    *queue = (h717_c_uart_queue){.count = (unsigned)count};
    return true;
}

static bool checkpoint_uart_history(h717_c_checkpoint_field item, h717_c_uart *uart)
{
    size_t pos = 0;
    if (!json_literal(item.json, item.length, &pos, "\"")) return false;
    while (pos < item.length) {
        uint8_t byte = item.json[pos++];
        if (byte == '"') return json_skip_space(item.json, item.length, pos) == item.length;
        if (byte == '\\') {
            if (pos == item.length) return false;
            byte = item.json[pos++];
            if (byte == 'n') byte = '\n';
            else if (byte != '"' && byte != '\\') return false;
        } else if (byte < 32 || byte > 126) {
            return false;
        }
        if (uart->history_length == H717_C_UART_HISTORY) return false;
        uart->history[uart->history_length++] = byte;
    }
    return false;
}

bool h717_c_checkpoint_decode_uart(h717_c_checkpoint_field peripherals, h717_c_uart *uart)
{
    size_t cursor = 0;
    h717_c_checkpoint_field ignored, object, history;
    static const char *const preceding[] = {"sys", "fuses", "snsys", "display", "gpio"};
    for (size_t i = 0; i < sizeof preceding / sizeof preceding[0]; ++i)
        if (!checkpoint_next(peripherals, &cursor, preceding[i], &ignored)) return false;
    if (!checkpoint_next(peripherals, &cursor, "uart", &object)) return false;

    memset(uart, 0, sizeof(*uart));
    cursor = 0;
    uint32_t dll, dlm;
    if (!checkpoint_value(object, &cursor, "dll", &dll) || dll > UINT8_MAX ||
        !checkpoint_value(object, &cursor, "dlm", &dlm) || dlm > UINT8_MAX ||
        !checkpoint_value(object, &cursor, "ier", &uart->ier) ||
        !checkpoint_value(object, &cursor, "fcr", &uart->fcr) ||
        !checkpoint_value(object, &cursor, "lcr", &uart->lcr) ||
        !checkpoint_value(object, &cursor, "scr", &uart->scr) ||
        !checkpoint_value(object, &cursor, "abctrl", &uart->abctrl) ||
        !checkpoint_value(object, &cursor, "fdr", &uart->fdr) ||
        !checkpoint_value(object, &cursor, "ctrl", &uart->ctrl) ||
        !checkpoint_value(object, &cursor, "hden", &uart->hden))
        return false;
    uart->dll = (uint8_t)dll;
    uart->dlm = (uint8_t)dlm;
    return checkpoint_uart_queue(object, &cursor, "tx_fifo", &uart->tx, uart->tx_fifo, sizeof uart->tx_fifo) &&
           checkpoint_uart_queue(object, &cursor, "tx_out", &uart->host_tx, uart->out, sizeof uart->out) &&
           checkpoint_uart_queue(object, &cursor, "rx_fifo", &uart->rx, uart->rx_fifo, sizeof uart->rx_fifo) &&
           checkpoint_uart_queue(object, &cursor, "rx_in", &uart->host_rx, uart->in, sizeof uart->in) &&
           checkpoint_next(object, &cursor, "console_history", &history) &&
           checkpoint_uart_history(history, uart) &&
           checkpoint_flag(object, &cursor, "irq_pending", &uart->irq_pending) &&
           checkpoint_counter(object, &cursor, "tx_perdus", &uart->tx_dropped) &&
           checkpoint_flag(object, &cursor, "refus_emis", &uart->refused) &&
           checkpoint_counter(object, &cursor, "rx_jetes", &uart->rx_discarded) &&
           checkpoint_counter(object, &cursor, "tx_phase", &uart->tx_phase) &&
           checkpoint_counter(object, &cursor, "rx_phase", &uart->rx_phase) &&
           h717_c_json_object_end(object.json, object.length, cursor);
}

static size_t checkpoint_write_uart_queue(uint8_t *out, size_t cursor, const char *key,
                                           h717_c_uart_queue queue, const uint8_t *ring,
                                           size_t capacity)
{
    size_t length = strlen(key);
    out[cursor++] = ',';
    out[cursor++] = '"';
    memcpy(out + cursor, key, length);
    cursor += length;
    out[cursor++] = '"';
    out[cursor++] = ':';
    out[cursor++] = '[';
    for (unsigned i = 0; i < queue.count; ++i) {
        if (i) out[cursor++] = ',';
        cursor += h717_c_json_u64(out + cursor, ring[(queue.head + i) % capacity]);
    }
    out[cursor++] = ']';
    return cursor;
}

size_t h717_c_checkpoint_encode_uart(uint8_t out[H717_C_UART_JSON_MAX], const h717_c_uart *uart)
{
    size_t cursor = checkpoint_write_num(out, 0, "dll", uart->dll);
    cursor = checkpoint_write_num(out, cursor, "dlm", uart->dlm);
    cursor = checkpoint_write_num(out, cursor, "ier", uart->ier);
    cursor = checkpoint_write_num(out, cursor, "fcr", uart->fcr);
    cursor = checkpoint_write_num(out, cursor, "lcr", uart->lcr);
    cursor = checkpoint_write_num(out, cursor, "scr", uart->scr);
    cursor = checkpoint_write_num(out, cursor, "abctrl", uart->abctrl);
    cursor = checkpoint_write_num(out, cursor, "fdr", uart->fdr);
    cursor = checkpoint_write_num(out, cursor, "ctrl", uart->ctrl);
    cursor = checkpoint_write_num(out, cursor, "hden", uart->hden);
    cursor = checkpoint_write_uart_queue(out, cursor, "tx_fifo", uart->tx, uart->tx_fifo, sizeof uart->tx_fifo);
    cursor = checkpoint_write_uart_queue(out, cursor, "tx_out", uart->host_tx, uart->out, sizeof uart->out);
    cursor = checkpoint_write_uart_queue(out, cursor, "rx_fifo", uart->rx, uart->rx_fifo, sizeof uart->rx_fifo);
    cursor = checkpoint_write_uart_queue(out, cursor, "rx_in", uart->host_rx, uart->in, sizeof uart->in);
    static const char key[] = ",\"console_history\":\"";
    memcpy(out + cursor, key, sizeof key - 1);
    cursor += sizeof key - 1;
    for (size_t i = 0; i < uart->history_length; ++i) {
        uint8_t byte = uart->history[i];
        if (byte == '\n' || byte == '"' || byte == '\\') out[cursor++] = '\\';
        out[cursor++] = byte == '\n' ? 'n' : byte;
    }
    out[cursor++] = '"';
    cursor = checkpoint_write_token(out, cursor, "irq_pending", uart->irq_pending ? "true" : "false");
    cursor = checkpoint_write_num(out, cursor, "tx_perdus", uart->tx_dropped);
    cursor = checkpoint_write_token(out, cursor, "refus_emis", uart->refused ? "true" : "false");
    cursor = checkpoint_write_num(out, cursor, "rx_jetes", uart->rx_discarded);
    cursor = checkpoint_write_num(out, cursor, "tx_phase", uart->tx_phase);
    cursor = checkpoint_write_num(out, cursor, "rx_phase", uart->rx_phase);
    out[cursor++] = '}';
    return cursor;
}

static bool checkpoint_flash_transfer(h717_c_checkpoint_field field, size_t *cursor,
                                      h717_c_flash_transfer *transfer, bool direction)
{
    uint32_t *words[] = {&transfer->offset, &transfer->memory, &transfer->length};
    for (unsigned i = 0; i < 3; ++i) {
        if (!json_literal(field.json, field.length, cursor, i == 0 ? "[" : ",")) return false;
        size_t start = json_skip_space(field.json, field.length, *cursor);
        *cursor = start;
        while (*cursor < field.length && field.json[*cursor] >= '0' && field.json[*cursor] <= '9')
            ++*cursor;
        uint64_t number;
        if (!h717_c_json_parse_u64(field.json + start, *cursor - start, &number) || number > UINT32_MAX)
            return false;
        *words[i] = (uint32_t)number;
    }
    if (direction) {
        if (!json_literal(field.json, field.length, cursor, ",")) return false;
        if (json_literal(field.json, field.length, cursor, "true")) transfer->to_memory = true;
        else if (!json_literal(field.json, field.length, cursor, "false")) return false;
    }
    return json_literal(field.json, field.length, cursor, "]");
}

bool h717_c_checkpoint_decode_flashctl(h717_c_checkpoint_field peripherals, h717_c_flashctl *flash)
{
    static const char *const preceding[] = {"sys", "fuses", "snsys", "display", "gpio",
                                             "uart", "timers", "xip", "adc"};
    size_t cursor = 0;
    h717_c_checkpoint_field ignored, object, last, journal;
    for (size_t i = 0; i < sizeof preceding / sizeof preceding[0]; ++i)
        if (!checkpoint_next(peripherals, &cursor, preceding[i], &ignored)) return false;
    if (!checkpoint_next(peripherals, &cursor, "flashctl", &object)) return false;
    memset(flash, 0, sizeof(*flash));
    cursor = 0;
    if (!checkpoint_value(object, &cursor, "ctrl", &flash->ctrl) ||
        !checkpoint_value(object, &cursor, "command", &flash->command) ||
        !checkpoint_value(object, &cursor, "index", &flash->index) ||
        !checkpoint_value(object, &cursor, "reponse", &flash->response) ||
        !checkpoint_value(object, &cursor, "registre", &flash->config) ||
        !checkpoint_value(object, &cursor, "valeur_a_ecrire", &flash->write_value) ||
        !checkpoint_value(object, &cursor, "dma_mem_addr", &flash->dma_mem) ||
        !checkpoint_value(object, &cursor, "dma_len", &flash->dma_len) ||
        !checkpoint_value(object, &cursor, "dma_flash_addr", &flash->dma_offset) ||
        !checkpoint_value(object, &cursor, "dma_ctrl", &flash->dma_ctrl) ||
        !checkpoint_next(object, &cursor, "last_transfer", &last) ||
        !checkpoint_next(object, &cursor, "transferts", &journal) ||
        !h717_c_json_object_end(object.json, object.length, cursor)) return false;
    flash->has_last = !checkpoint_field_null(last);
    size_t pos = 0;
    if (flash->has_last &&
        (!checkpoint_flash_transfer(last, &pos, &flash->last, false) ||
         json_skip_space(last.json, last.length, pos) != last.length)) return false;

    pos = 0;
    if (!json_literal(journal.json, journal.length, &pos, "[")) return false;
    size_t empty = pos;
    if (json_literal(journal.json, journal.length, &empty, "]"))
        return json_skip_space(journal.json, journal.length, empty) == journal.length;
    do {
        if (flash->transfer_count == H717_C_FLASH_TRANSFERS ||
            !checkpoint_flash_transfer(journal, &pos, &flash->transfers[flash->transfer_count], true))
            return false;
        ++flash->transfer_count;
    } while (json_literal(journal.json, journal.length, &pos, ","));
    return json_literal(journal.json, journal.length, &pos, "]") &&
           json_skip_space(journal.json, journal.length, pos) == journal.length;
}

static size_t checkpoint_write_transfer(uint8_t *out, const h717_c_flash_transfer *transfer,
                                       bool direction)
{
    uint32_t words[] = {transfer->offset, transfer->memory, transfer->length};
    size_t length = checkpoint_encode_words(out, words, 3);
    if (direction) {
        const char *suffix = transfer->to_memory ? ",true]" : ",false]";
        size_t count = strlen(suffix);
        memcpy(out + length - 1, suffix, count);
        length += count - 1;
    }
    return length;
}

size_t h717_c_checkpoint_encode_flashctl(uint8_t out[H717_C_FLASHCTL_JSON_MAX], const h717_c_flashctl *f)
{
    size_t cursor = checkpoint_write_num(out, 0, "ctrl", f->ctrl);
    cursor = checkpoint_write_num(out, cursor, "command", f->command);
    cursor = checkpoint_write_num(out, cursor, "index", f->index);
    cursor = checkpoint_write_num(out, cursor, "reponse", f->response);
    cursor = checkpoint_write_num(out, cursor, "registre", f->config);
    cursor = checkpoint_write_num(out, cursor, "valeur_a_ecrire", f->write_value);
    cursor = checkpoint_write_num(out, cursor, "dma_mem_addr", f->dma_mem);
    cursor = checkpoint_write_num(out, cursor, "dma_len", f->dma_len);
    cursor = checkpoint_write_num(out, cursor, "dma_flash_addr", f->dma_offset);
    cursor = checkpoint_write_num(out, cursor, "dma_ctrl", f->dma_ctrl);
    if (f->has_last) {
        uint8_t last[34];
        size_t length = checkpoint_write_transfer(last, &f->last, false);
        cursor = checkpoint_write_field(out, cursor, "last_transfer", last, length);
    } else {
        cursor = checkpoint_write_token(out, cursor, "last_transfer", "null");
    }
    static const char key[] = ",\"transferts\":[";
    memcpy(out + cursor, key, sizeof key - 1);
    cursor += sizeof key - 1;
    for (unsigned i = 0; i < f->transfer_count; ++i) {
        if (i) out[cursor++] = ',';
        cursor += checkpoint_write_transfer(out + cursor, &f->transfers[i], true);
    }
    out[cursor++] = ']';
    out[cursor++] = '}';
    return cursor;
}

static bool checkpoint_legacy_gpio(h717_c_checkpoint_field object, h717_c_checkpoint_chip *chip)
{
    size_t cursor = 0;
    h717_c_checkpoint_field field;
    static const char *const buttons[] = {"btn_a", "btn_b", "btn_c"};
    if (!checkpoint_value(object, &cursor, "pin_data", &chip->legacy_pin_data)) return false;
    for (unsigned i = 0; i < 3; ++i) {
        bool pressed;
        if (!checkpoint_flag(object, &cursor, buttons[i], &pressed)) return false;
        if (pressed) chip->legacy_buttons |= (uint8_t)(1u << i);
    }
    if (!checkpoint_next(object, &cursor, "dial_counter", &field)) return false;
    size_t start = json_skip_space(field.json, field.length, 0);
    bool negative = start < field.length && field.json[start] == '-';
    if (negative) ++start;
    uint64_t magnitude;
    if (!h717_c_json_parse_u64(field.json + start, field.length - start, &magnitude) ||
        magnitude > (negative ? UINT64_C(2147483648) : INT32_MAX)) return false;
    chip->legacy_dial = negative ? 0u - (uint32_t)magnitude : (uint32_t)magnitude;
    return h717_c_json_object_end(object.json, object.length, cursor);
}

bool h717_c_checkpoint_decode_chip(h717_c_checkpoint_field peripherals, h717_c_checkpoint_chip *chip)
{
    size_t cursor = 0, pos = 0;
    h717_c_checkpoint_field fuses, key, adc, tic, gpio, ignored;
    static const char *const before_adc[] = {"uart", "timers", "xip"};
    if (!checkpoint_next(peripherals, &cursor, "sys", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "fuses", &fuses) ||
        !checkpoint_next(peripherals, &cursor, "snsys", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "display", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "gpio", &gpio)) return false;
    for (size_t i = 0; i < sizeof before_adc / sizeof before_adc[0]; ++i)
        if (!checkpoint_next(peripherals, &cursor, before_adc[i], &ignored)) return false;
    if (!checkpoint_next(peripherals, &cursor, "adc", &adc) ||
        !checkpoint_next(peripherals, &cursor, "flashctl", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "crc", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "adc_pile", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "tic", &tic)) return false;

    *chip = (h717_c_checkpoint_chip){0};
    if (!checkpoint_legacy_gpio(gpio, chip) || !checkpoint_next(fuses, &pos, "device_key", &key))
        return false;
    chip->device_key_valid = !checkpoint_field_null(key);
    if ((chip->device_key_valid && !checkpoint_field_u32(key, &chip->device_key)) ||
        !checkpoint_value(fuses, &pos, "feuse0", &chip->fuse_words[0]) ||
        !checkpoint_value(fuses, &pos, "feuse1", &chip->fuse_words[1]) ||
        !h717_c_json_object_end(fuses.json, fuses.length, pos)) return false;

    pos = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!json_literal(adc.json, adc.length, &pos, i == 0 ? "[" : ",")) return false;
        pos = json_skip_space(adc.json, adc.length, pos);
        size_t start = pos;
        while (pos < adc.length && adc.json[pos] != '}') ++pos;
        if (pos == adc.length) return false;
        h717_c_checkpoint_field item = {adc.json + start, pos + 1 - start};
        ++pos;
        size_t cursor_item = 0;
        h717_c_sar_state *sar = &chip->adc[i];
        if (!checkpoint_value(item, &cursor_item, "channel", &sar->channel) ||
            !checkpoint_flag(item, &cursor_item, "converted", &sar->converted) ||
            !checkpoint_value(item, &cursor_item, "valeur", &sar->sample) ||
            !h717_c_json_object_end(item.json, item.length, cursor_item)) return false;
    }
    if (!json_literal(adc.json, adc.length, &pos, "]") ||
        json_skip_space(adc.json, adc.length, pos) != adc.length) return false;
    pos = 0;
    return checkpoint_value(tic, &pos, "irq", &chip->tic_irq) &&
           checkpoint_counter(tic, &pos, "periode", &chip->tic_period) &&
           checkpoint_counter(tic, &pos, "cycles", &chip->tic_cycles) &&
           h717_c_json_object_end(tic.json, tic.length, pos);
}

size_t h717_c_checkpoint_encode_fuses(uint8_t out[128], const h717_c_checkpoint_chip *chip)
{
    size_t cursor = chip->device_key_valid ? checkpoint_write_num(out, 0, "device_key", chip->device_key)
                                           : checkpoint_write_token(out, 0, "device_key", "null");
    cursor = checkpoint_write_num(out, cursor, "feuse0", chip->fuse_words[0]);
    cursor = checkpoint_write_num(out, cursor, "feuse1", chip->fuse_words[1]);
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_adc(uint8_t out[192], const h717_c_checkpoint_chip *chip)
{
    size_t cursor = 0;
    out[cursor++] = '[';
    for (unsigned i = 0; i < 2; ++i) {
        const h717_c_sar_state *sar = &chip->adc[i];
        uint8_t *item = out + cursor;
        size_t size = checkpoint_write_num(item, 0, "channel", sar->channel);
        size = checkpoint_write_token(item, size, "converted", sar->converted ? "true" : "false");
        size = checkpoint_write_num(item, size, "valeur", sar->sample);
        cursor += size;
        out[cursor++] = '}';
        if (!i) out[cursor++] = ',';
    }
    out[cursor++] = ']';
    return cursor;
}

size_t h717_c_checkpoint_encode_legacy_gpio(uint8_t out[160], const h717_c_checkpoint_chip *chip)
{
    static const char *const buttons[] = {"btn_a", "btn_b", "btn_c"};
    size_t cursor = checkpoint_write_num(out, 0, "pin_data", chip->legacy_pin_data);
    for (unsigned i = 0; i < 3; ++i)
        cursor = checkpoint_write_token(out, cursor, buttons[i], chip->legacy_buttons & (1u << i) ? "true" : "false");
    uint8_t value[12];
    size_t length = 0;
    bool negative = chip->legacy_dial > INT32_MAX;
    if (negative) value[length++] = '-';
    length += h717_c_json_u64(value + length, negative ? 0u - chip->legacy_dial : chip->legacy_dial);
    cursor = checkpoint_write_field(out, cursor, "dial_counter", value, length);
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_tic(uint8_t out[128], const h717_c_checkpoint_chip *chip)
{
    size_t cursor = checkpoint_write_num(out, 0, "irq", chip->tic_irq);
    cursor = checkpoint_write_num(out, cursor, "periode", chip->tic_period);
    cursor = checkpoint_write_num(out, cursor, "cycles", chip->tic_cycles);
    out[cursor++] = '}';
    return cursor;
}

static const char *const spi_keys[] = {"ctrl", "clkdiv", "stat", "ie", "ris"};
static const char *const spi_queues[] = {"tx_fifo", "rx_fifo"};
static const char *const usb_keys[] = {
    "ctrl", "int_en", "int_stat", "dev_addr", "ep0_csr", "ep0_count", "ep1_csr", "ep1_count"
};
static const char *const usb_queues[] = {"ep0_rx", "ep0_tx", "ep1_rx", "ep1_tx"};

static bool checkpoint_spi_queue(h717_c_checkpoint_field queue, uint16_t *words, size_t *count)
{
    size_t pos = 0;
    if (!json_literal(queue.json, queue.length, &pos, "[")) return false;
    size_t empty = pos;
    if (json_literal(queue.json, queue.length, &empty, "]"))
        return json_skip_space(queue.json, queue.length, empty) == queue.length;
    do {
        if (*count == H717_C_SPI_WORDS) return false;
        size_t begin = json_skip_space(queue.json, queue.length, pos);
        pos = begin;
        while (pos < queue.length && queue.json[pos] >= '0' && queue.json[pos] <= '9') ++pos;
        uint64_t value;
        if (!h717_c_json_parse_u64(queue.json + begin, pos - begin, &value) || value > UINT16_MAX)
            return false;
        words[(*count)++] = (uint16_t)value;
    } while (json_literal(queue.json, queue.length, &pos, ","));
    return json_literal(queue.json, queue.length, &pos, "]") &&
           json_skip_space(queue.json, queue.length, pos) == queue.length;
}

bool h717_c_checkpoint_decode_bus_io(h717_c_checkpoint_field peripherals,
                                    h717_c_checkpoint_bus_io *io)
{
    static const char *const preceding[] = {
        "sys", "fuses", "snsys", "display", "gpio", "uart", "timers", "xip", "adc",
        "flashctl", "crc", "adc_pile", "tic", "dma", "port0", "port1", "port2"
    };
    size_t cursor = 0;
    h717_c_checkpoint_field ignored, spi, usb;
    for (size_t i = 0; i < sizeof preceding / sizeof preceding[0]; ++i)
        if (!checkpoint_next(peripherals, &cursor, preceding[i], &ignored)) return false;
    if (!checkpoint_next(peripherals, &cursor, "spi0", &spi) ||
        !checkpoint_next(peripherals, &cursor, "pmu", &ignored) ||
        !checkpoint_next(peripherals, &cursor, "usb", &usb) ||
        !h717_c_json_object_end(peripherals.json, peripherals.length, cursor)) return false;
    memset(io, 0, sizeof(*io));
    cursor = 0;
    for (unsigned i = 0; i < 5; ++i)
        if (!checkpoint_value(spi, &cursor, spi_keys[i], &io->spi[i])) return false;
    for (unsigned i = 0; i < 2; ++i) {
        h717_c_checkpoint_field queue;
        if (!checkpoint_next(spi, &cursor, spi_queues[i], &queue) ||
            !checkpoint_spi_queue(queue, io->spi_queue[i], &io->spi_count[i])) return false;
    }
    if (!checkpoint_counter(spi, &cursor, "total_octets_emis", &io->spi_bytes) ||
        !h717_c_json_object_end(spi.json, spi.length, cursor)) return false;
    cursor = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (!checkpoint_value(usb, &cursor, usb_keys[i], &io->usb[i])) return false;
    for (unsigned i = 0; i < 4; ++i)
        if (!checkpoint_uart_queue(usb, &cursor, usb_queues[i], &io->usb_count[i],
                                   io->usb_queue[i], H717_C_USB_BYTES)) return false;
    return checkpoint_flag(usb, &cursor, "est_connecte", &io->usb_connected) &&
           h717_c_json_object_end(usb.json, usb.length, cursor);
}

size_t h717_c_checkpoint_encode_spi(uint8_t out[H717_C_BUS_IO_JSON_MAX],
                                    const h717_c_checkpoint_bus_io *io)
{
    size_t cursor = 0;
    for (unsigned i = 0; i < 5; ++i)
        cursor = checkpoint_write_num(out, cursor, spi_keys[i], io->spi[i]);
    for (unsigned i = 0; i < 2; ++i) {
        size_t size = strlen(spi_queues[i]);
        out[cursor++] = ',';
        out[cursor++] = '"';
        memcpy(out + cursor, spi_queues[i], size);
        cursor += size;
        out[cursor++] = '"';
        out[cursor++] = ':';
        out[cursor++] = '[';
        for (size_t k = 0; k < io->spi_count[i]; ++k) {
            if (k) out[cursor++] = ',';
            cursor += h717_c_json_u64(out + cursor, io->spi_queue[i][k]);
        }
        out[cursor++] = ']';
    }
    cursor = checkpoint_write_num(out, cursor, "total_octets_emis", io->spi_bytes);
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_usb(uint8_t out[H717_C_BUS_IO_JSON_MAX],
                                    const h717_c_checkpoint_bus_io *io)
{
    size_t cursor = 0;
    for (unsigned i = 0; i < 8; ++i)
        cursor = checkpoint_write_num(out, cursor, usb_keys[i], io->usb[i]);
    for (unsigned i = 0; i < 4; ++i)
        cursor = checkpoint_write_uart_queue(out, cursor, usb_queues[i], io->usb_count[i],
                                             io->usb_queue[i], H717_C_USB_BYTES);
    cursor = checkpoint_write_token(out, cursor, "est_connecte", io->usb_connected ? "true" : "false");
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_snsys(uint8_t out[H717_C_SNSYS_JSON_MAX],
                                     const h717_c_checkpoint_devices *devices)
{
    static const char prefix[] = "{\"regs\":{";
    memcpy(out, prefix, sizeof prefix - 1);
    size_t cursor = sizeof prefix - 1;
    for (unsigned i = 0; i < devices->snsys_count; ++i) {
        if (i) out[cursor++] = ',';
        out[cursor++] = '"';
        cursor += h717_c_json_u64(out + cursor, devices->snsys[i].key);
        out[cursor++] = '"';
        out[cursor++] = ':';
        cursor += h717_c_json_u64(out + cursor, devices->snsys[i].value);
    }
    out[cursor++] = '}';
    cursor = checkpoint_write_token(out, cursor, "pll_locked", devices->pll_locked ? "true" : "false");
    cursor = checkpoint_write_num(out, cursor, "secondes", devices->rtc_seconds);
    cursor = checkpoint_write_num(out, cursor, "reste", devices->rtc_remainder);
    cursor = checkpoint_write_token(out, cursor, "reveil_demande",
                                    devices->wake_requested ? "true" : "false");
    cursor = checkpoint_write_token(out, cursor, "power_down_requested",
                                    devices->power_down ? "true" : "false");
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_gpio(uint8_t out[320], const h717_c_checkpoint_gpio *port)
{
    size_t cursor = checkpoint_write_num(out, 0, "entrees", port->inputs);
    cursor = checkpoint_write_num(out, cursor, "sorties", port->regs[0]);
    cursor = checkpoint_write_num(out, cursor, "direction", port->regs[1]);
    cursor = checkpoint_write_num(out, cursor, "mode", port->regs[2]);
    if (port->periodic) {
        uint8_t pair[34];
        size_t count = 0;
        pair[count++] = '[';
        count += h717_c_json_u64(pair + count, port->periodic_pin);
        pair[count++] = ',';
        count += h717_c_json_u64(pair + count, port->half_period);
        pair[count++] = ']';
        cursor = checkpoint_write_field(out, cursor, "periodique", pair, count);
    } else {
        cursor = checkpoint_write_token(out, cursor, "periodique", "null");
    }
    cursor = checkpoint_write_num(out, cursor, "irq_enable", port->regs[3]);
    cursor = checkpoint_write_num(out, cursor, "irq_status", port->regs[4]);
    cursor = checkpoint_write_num(out, cursor, "cycles", port->cycles);
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_pmu(uint8_t out[256],
                                   const h717_c_checkpoint_devices *devices)
{
    static const char *const keys[] = {"ctrl", "status", "wakeup_en", "latch_p0", "latch_p1", "latch_p2"};
    size_t cursor = 0;
    for (unsigned i = 0; i < 6; ++i)
        cursor = checkpoint_write_num(out, cursor, keys[i], devices->pmu[i]);
    cursor = checkpoint_write_token(out, cursor, "deep_sleep_active",
                                    devices->pmu_sleep ? "true" : "false");
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_dma(uint8_t out[512], const h717_c_dma *dma)
{
    static const char prefix[] = "{\"canaux\":[";
    memcpy(out, prefix, sizeof prefix - 1);
    size_t cursor = sizeof prefix - 1;
    for (unsigned i = 0; i < 2; ++i) {
        const h717_c_dma_channel *channel = &dma->channels[i];
        size_t start = cursor;
        size_t length = checkpoint_write_num(out + start, 0, "ctrl", channel->ctrl);
        length = checkpoint_write_num(out + start, length, "config", channel->config);
        length = checkpoint_write_num(out + start, length, "source", channel->source);
        length = checkpoint_write_num(out + start, length, "destination", channel->destination);
        length = checkpoint_write_num(out + start, length, "reserve", channel->reserved);
        length = checkpoint_write_num(out + start, length, "compte", channel->count);
        cursor += length;
        out[cursor++] = '}';
        if (!i) out[cursor++] = ',';
    }
    out[cursor++] = ']';
    cursor = checkpoint_write_num(out, cursor, "status", dma->status);
    cursor = checkpoint_write_num(out, cursor, "commande", dma->command);
    cursor = checkpoint_write_token(out, cursor, "irq_a_lever", dma->irq ? "true" : "false");
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_crc(uint8_t out[320], const h717_c_checkpoint_devices *devices)
{
    static const char *const keys[] = {
        "ctrl", "source", "length", "config", "polynome", "resultat", "mode_a", "mode_b"
    };
    static const unsigned slots[] = {0, 1, 2, 5, 6, 7, 3, 4};
    size_t cursor = 0;
    for (unsigned i = 0; i < 8; ++i)
        cursor = checkpoint_write_num(out, cursor, keys[i], devices->crc[slots[i]]);
    cursor = checkpoint_write_num(out, cursor, "calculs", devices->checksum_calculations);
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_battery(uint8_t out[256], const h717_c_checkpoint_devices *devices)
{
    size_t cursor = checkpoint_write_num(out, 0, "ctrl", devices->battery_ctrl);
    cursor = checkpoint_write_num(out, cursor, "commande", devices->battery_cmd);
    cursor = checkpoint_write_num(out, cursor, "echantillon", devices->battery_sample);
    cursor = checkpoint_write_token(out, cursor, "irq_a_lever", devices->battery_irq ? "true" : "false");
    cursor = checkpoint_write_token(out, cursor, "en_marche", devices->battery_running ? "true" : "false");
    cursor = checkpoint_write_num(out, cursor, "cycles", devices->battery_cycles);
    out[cursor++] = '}';
    return cursor;
}

size_t h717_c_checkpoint_encode_display(uint8_t out[H717_C_LCD_JSON_MAX], const h717_c_lcd_checkpoint *lcd,
                                        const uint16_t pixels[H717_C_LCD_PIXELS])
{
    size_t cursor = checkpoint_write_num(out, 0, "ctrl", lcd->ctrl);
    cursor = checkpoint_write_num(out, cursor, "fb_base_addr", lcd->fb_base_addr);
    cursor = checkpoint_write_num(out, cursor, "width", 128);
    cursor = checkpoint_write_num(out, cursor, "height", 128);
    memcpy(out + cursor, ",\"vram\":[", 9);
    cursor += 9;
    for (size_t i = 0; i < H717_C_LCD_PIXELS; ++i) {
        if (i) out[cursor++] = ',';
        cursor += h717_c_json_u64(out + cursor, pixels[i]);
    }
    out[cursor++] = ']';
    cursor = checkpoint_write_token(out, cursor, "is_enabled", lcd->enabled ? "true" : "false");
    cursor = checkpoint_write_token(out, cursor, "dirty", lcd->dirty ? "true" : "false");
    cursor = checkpoint_write_num(out, cursor, "trames", lcd->frames);

    uint8_t stream[192], values[24];
    size_t length = checkpoint_write_num(stream, 0, "command", lcd->command);
    size_t count = h717_c_json_encode_bytes(lcd->params, lcd->param_count, values);
    length = checkpoint_write_field(stream, length, "params", values, count);
    uint32_t pairs[2] = {lcd->columns[0], lcd->columns[1]};
    count = checkpoint_encode_words(values, pairs, 2);
    length = checkpoint_write_field(stream, length, "columns", values, count);
    pairs[0] = lcd->rows[0];
    pairs[1] = lcd->rows[1];
    count = checkpoint_encode_words(values, pairs, 2);
    length = checkpoint_write_field(stream, length, "rows", values, count);
    length = checkpoint_write_num(stream, length, "x", lcd->x);
    length = checkpoint_write_num(stream, length, "y", lcd->y);
    length = lcd->high_pending ? checkpoint_write_num(stream, length, "high", lcd->high)
                               : checkpoint_write_token(stream, length, "high", "null");
    stream[length++] = '}';
    cursor = checkpoint_write_field(out, cursor, "stream", stream, length);
    cursor = checkpoint_write_token(out, cursor, "my_lab", "false");
    out[cursor++] = '}';
    return cursor;
}

uint32_t h717_c_gpio_buttons_read(uint32_t offset, uint32_t pressed, uint32_t dial)
{
    if (offset == 0) return ~pressed;
    return offset == 4 ? dial : 0;
}

uint32_t h717_c_gpio_buttons_write(uint32_t offset, uint32_t value, uint32_t dial)
{
    return offset == 4 ? value : dial;
}

/* H717ROM1 layout and LZ4 block decoding ported from Capybara's flash.rs. */
static uint32_t rom_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

bool h717_c_rom_layout(const uint8_t header[64], size_t length)
{
    size_t pram = rom_u32(header + 36), mailbox = rom_u32(header + 40);
    size_t index = rom_u32(header + 44), data = rom_u32(header + 48);
    return length >= 64 && length <= 12 * 1024 * 1024 &&
           memcmp(header, "H717ROM1", 8) == 0 &&
           rom_u32(header + 8) == 1 && rom_u32(header + 12) == length &&
           rom_u32(header + 28) == 4096 && rom_u32(header + 32) == 4096 &&
           pram >= 64 && pram <= mailbox && mailbox - pram == 65536 &&
           mailbox <= index && index - mailbox == 4096 &&
           index <= data && data - index == 4096 * 12 && data <= length;
}

bool h717_c_rom_entry(const uint8_t record[12], size_t data_offset, size_t length)
{
    size_t offset = rom_u32(record), size = rom_u32(record + 4);
    return size > 0 && size <= 4096 && offset >= data_offset &&
           offset <= length && size <= length - offset;
}

static bool rom_lz4_length(const uint8_t *source, size_t size, size_t *cursor,
                           size_t *length)
{
    if (*length != 15) {
        return true;
    }
    uint8_t next;
    do {
        if (*cursor == size) {
            return false;
        }
        next = source[(*cursor)++];
        if (*length > SIZE_MAX - next) {
            return false;
        }
        *length += next;
    } while (next == 255);
    return true;
}

bool h717_c_rom_decode(const uint8_t *source, size_t source_size,
                       uint8_t *page, size_t page_size)
{
    size_t input = 0, output = 0;
    while (input < source_size) {
        uint8_t token = source[input++];
        size_t literals = token >> 4, matches = token & 15;
        if (!rom_lz4_length(source, source_size, &input, &literals) ||
            literals > source_size - input || literals > page_size - output) {
            return false;
        }
        if (literals != 0) {
            memcpy(page + output, source + input, literals);
        }
        input += literals;
        output += literals;
        if (input == source_size) {
            return output == page_size;
        }
        if (source_size - input < 2) {
            return false;
        }
        size_t distance = source[input] | (size_t)source[input + 1] << 8;
        input += 2;
        if (!rom_lz4_length(source, source_size, &input, &matches) ||
            distance == 0 || distance > output || page_size - output < 4 ||
            matches > page_size - output - 4) {
            return false;
        }
        matches += 4;
        for (size_t i = 0; i < matches; ++i) {
            page[output + i] = page[output + i - distance];
        }
        output += matches;
    }
    return output == page_size;
}

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
extern void *h717_alloc(size_t size, size_t align);
extern void h717_free(void *data, size_t size, size_t align);
#else
#include <stdlib.h>
#endif

uint8_t *h717_c_ram_alloc(size_t size)
{
#ifdef ESP_PLATFORM
    uint8_t *data = h717_alloc(size, 1);
    if (data != NULL) {
        memset(data, 0, size);
    }
    return data;
#else
    return calloc(size, 1);
#endif
}

void h717_c_ram_free(uint8_t *data, size_t size)
{
#ifdef ESP_PLATFORM
    h717_free(data, size, 1);
#else
    (void)size;
    free(data);
#endif
}

uint32_t h717_c_scheduler_advance(uint64_t *total, uint32_t *pending,
                                  uint32_t cycles, uint32_t grain)
{
    *total += cycles;
    uint32_t elapsed = *pending + cycles;
    if (elapsed < grain) {
        *pending = elapsed;
        return 0;
    }
    *pending = 0;
    return elapsed;
}

enum h717_step_boundary {
    H717_EXECUTE, H717_RESET, H717_HALT, H717_EXCEPTION_RETURN, H717_POLL_IRQ
};

uint32_t h717_c_step_boundary(const h717_c_registers *regs, bool reset,
                              bool halted, bool pending)
{
    const bool handler = regs->mode == 1;
    if (reset) {
        return H717_RESET;
    }
    if (halted) {
        return H717_HALT;
    }
    if (regs->pc >= UINT32_C(0xfffffff0)) {
        return handler ? H717_EXCEPTION_RETURN : H717_HALT;
    }
    if (regs->pc == 0) {
        return H717_HALT;
    }
    return pending && !handler && regs->primask == 0 ? H717_POLL_IRQ : H717_EXECUTE;
}

bool h717_c_bitband_target(uint32_t addr, uint32_t *target, uint32_t *bit)
{
    uint32_t source;
    switch (addr & UINT32_C(0xfe000000)) {
    case UINT32_C(0x22000000):
        source = UINT32_C(0x20000000);
        break;
    case UINT32_C(0x42000000):
        source = UINT32_C(0x40000000);
        break;
    default:
        return false;
    }
    uint32_t offset = addr & UINT32_C(0x01ffffff);
    *target = source + (offset >> 5);
    *bit = (offset >> 2) & 7;
    return true;
}

bool h717_c_it_advance(h717_c_registers *regs)
{
    uint8_t state = regs->itstate;
    unsigned condition = state >> 4;
    bool execute = condition >= 14 || h717_c_eval_condition(condition, regs->xpsr);
    regs->itstate = (state & 7) == 0 ? 0 : (state & 0xe0) | ((state << 1) & 0x1f);
    return execute;
}

/* Mirrors Timers in peripherals/timers.rs. Checkpoints serialize fields. */

uint32_t h717_c_timer_read(const h717_c_timers *timers, uint32_t offset)
{
    switch (offset) {
    case 0: return timers->count;
    case 4: return timers->reload;
    case 8: return timers->control;
    case 0x10: return timers->watchdog_count;
    default: return 0;
    }
}

void h717_c_timer_write(h717_c_timers *timers, uint32_t offset, uint32_t value)
{
    switch (offset) {
    case 0: timers->count = value; break;
    case 4: timers->reload = value; break;
    case 8: timers->control = value; break;
    case 0x10:
        timers->watchdog_count = value;
        timers->watchdog_enabled = value != 0;
        break;
    default: break;
    }
}

bool h717_c_timer_tick(h717_c_timers *timers, uint32_t cycles)
{
    if ((timers->control & 1) == 0) {
        return false;
    }
    if (timers->count <= cycles) {
        timers->count = timers->reload;
        return true;
    }
    timers->count -= cycles;
    return false;
}

/* Decode Thumb16 single-register memory operations after advancing PC.
 * Return the register-offset operation number for the shared memory bus. */
uint32_t h717_c_thumb16_memory(const h717_c_registers *regs, uint16_t word,
                              uint32_t *address, uint32_t *reg)
{
    unsigned group = word >> 12;
    unsigned imm8 = (word & 255) * 4;
    if (group == 4 || group == 9) {
        bool use_psp = regs->mode == 0 && (regs->control & 2) != 0;
        uint32_t sp = use_psp ? regs->psp : regs->msp;
        *reg = (word >> 8) & 7;
        *address = (group == 4 ? ((regs->pc + 2) & ~UINT32_C(3)) : sp) + imm8;
        return (word & 0x0800) != 0 ? 4 : 0;
    }

    uint32_t base = regs->r[(word >> 3) & 7];
    *reg = word & 7;
    if (group == 5) {
        *address = base + regs->r[(word >> 6) & 7];
        return (word >> 9) & 7;
    }

    unsigned size = group == 8 ? 2 : group == 7 ? 1 : 4;
    unsigned store_op = group == 8 ? 1 : group == 7 ? 2 : 0;
    *address = base + ((word >> 6) & 31) * size;
    return store_op + ((word & 0x0800) != 0 ? 4 : 0);
}

/* PC already points past the instruction, as in the reference decoder. */
uint32_t h717_c_thumb16_control(h717_c_registers *regs, uint16_t word)
{
    if ((word & 0xf000) == 0xd000 && ((word >> 8) & 15) < 14) {
        if (!h717_c_eval_condition((word >> 8) & 15, regs->xpsr)) return 1;
        uint32_t immediate = word & 255;
        regs->pc += 2 + 2 * ((immediate ^ 128u) - 128u);
        return 2;
    }
    if ((word & 0xf800) == 0xe000) {
        uint32_t immediate = word & 0x7ff;
        regs->pc += 2 + 2 * ((immediate ^ 0x400u) - 0x400u);
        return 2;
    }
    if ((word & 0xf500) == 0xb100) {
        bool nonzero = regs->r[word & 7] != 0;
        if (nonzero == ((word & 0x0800) != 0)) {
            regs->pc += 2 + ((word & 0x0200) >> 3) + ((word & 0x00f8) >> 2);
            return 2;
        }
        return 1;
    }
    if ((word & 0xffe0) == 0xb660) {
        regs->primask = (word >> 4) & 1;
        return 1;
    }
    if ((word & 0xff00) == 0xbf00) {
        if (word & 15) regs->itstate = (uint8_t)word;
        return 1;
    }
    return 0;
}

static uint32_t *h717_c_active_sp(h717_c_registers *regs)
{
    return regs->mode == 0 && (regs->control & 2) ? &regs->psp : &regs->msp;
}

/* The scalar dispatcher has already advanced architectural PC. */
uint32_t h717_c_thumb32_control(h717_c_registers *regs, uint16_t first, uint16_t second)
{
    unsigned condition = (first >> 6) & 15;
    if ((first & 0xf800) == 0xf000 && (second & 0xd000) == 0x8000 && condition < 14) {
        if (!h717_c_eval_condition(condition, regs->xpsr)) return 1;
        uint32_t offset = ((first & 0x400) << 10) | ((second & 0x800) << 8) |
                          ((second & 0x2000) << 5) | ((first & 63) << 12) |
                          ((second & 0x7ff) << 1);
        regs->pc += (offset ^ UINT32_C(0x100000)) - UINT32_C(0x100000);
        return 3;
    }
    if ((first == 0xf3bf && (second & 0xff00) == 0x8f00) ||
        (first == 0xf3af && (second & 0xff00) == 0x8000))
        return 1;
    if ((second & 0xf000) == 0x8000) {
        unsigned sys = second & 255;
        if ((first & 0xfff0) == 0xf380) {
            unsigned rn = first & 15;
            uint32_t value = rn < 13 ? regs->r[rn] : rn == 13 ? *h717_c_active_sp(regs) :
                             rn == 14 ? regs->lr : regs->pc;
            switch (sys) {
            case 0: case 1: case 2: case 3:
                regs->xpsr = (regs->xpsr & UINT32_C(0x07ffffff)) | (value & UINT32_C(0xf8000000));
                break;
            case 8: regs->msp = value & ~UINT32_C(3); break;
            case 9: regs->psp = value & ~UINT32_C(3); break;
            case 16: regs->primask = value & 1; break;
            case 17: case 18: regs->basepri = value & 255; break;
            case 19: regs->faultmask = value & 1; break;
            case 20: regs->control = value & 3; break;
            }
            return 2;
        }
        if (first == 0xf3ef) {
            unsigned rd = (second >> 8) & 15;
            uint32_t value = 0;
            switch (sys) {
            case 0: value = regs->xpsr & UINT32_C(0xf8000000); break;
            case 1: value = regs->xpsr & UINT32_C(0xf80001ff); break;
            case 2: value = regs->xpsr & UINT32_C(0xf9000000); break;
            case 3: case 7: value = regs->xpsr; break;
            case 5: value = regs->xpsr & 511; break;
            case 6: value = regs->xpsr & UINT32_C(0x01000000); break;
            case 8: value = regs->msp; break;
            case 9: value = regs->psp; break;
            case 16: value = regs->primask; break;
            case 17: case 18: value = regs->basepri; break;
            case 19: value = regs->faultmask; break;
            case 20: value = regs->control; break;
            }
            if (rd < 13) regs->r[rd] = value;
            else if (rd == 13) *h717_c_active_sp(regs) = value;
            else if (rd == 14) regs->lr = value;
            else regs->pc = value & ~UINT32_C(1);
            return 2;
        }
    }
    if ((first & 0xff80) == 0xfa00 && (second & 0xf0f0) == 0xf000) {
        unsigned rn = first & 15, rm = second & 15, rd = (second >> 8) & 15;
        uint32_t value = rn < 13 ? regs->r[rn] : rn == 13 ? *h717_c_active_sp(regs) :
                         rn == 14 ? regs->lr : regs->pc;
        unsigned amount = (rm < 13 ? regs->r[rm] : rm == 13 ? *h717_c_active_sp(regs) :
                           rm == 14 ? regs->lr : regs->pc) & 255;
        uint32_t carry = (regs->xpsr >> 29) & 1, result = value;
        if (amount) {
            unsigned op = (first >> 5) & 3;
            if (op == 0) {
                carry = amount <= 32 ? (value >> (32 - amount)) & 1 : 0;
                result = amount < 32 ? value << amount : 0;
            } else if (op == 3) {
                amount &= 31;
                if (amount) result = (value >> amount) | (value << (32 - amount));
                carry = result >> 31;
            } else {
                uint32_t fill = op == 2 && (value >> 31) ? UINT32_MAX : 0;
                carry = amount <= 32 ? (value >> (amount - 1)) & 1 : fill & 1;
                result = amount < 32 ? (value >> amount) | (fill << (32 - amount)) : fill;
            }
        }
        if (rd < 13) regs->r[rd] = result;
        else if (rd == 13) *h717_c_active_sp(regs) = result;
        else if (rd == 14) regs->lr = result;
        else regs->pc = result & ~UINT32_C(1);
        if (first & 16)
            regs->xpsr = (regs->xpsr & UINT32_C(0x1fffffff)) | (carry << 29) | nz(result);
        return 1;
    }
    if (second & 0x8000) return 0;

    unsigned kind = first & 0xfbf0;
    unsigned rd = (second >> 8) & 15;
    uint32_t imm = ((first & 0x400) << 1) | ((second & 0x7000) >> 4) |
                   (second & 255);
    uint32_t *reg = rd < 13 ? &regs->r[rd] : rd == 13 ? h717_c_active_sp(regs) :
                    rd == 14 ? &regs->lr : &regs->pc;
    uint32_t value;
    switch (kind) {
    case 0xf240: value = ((uint32_t)(first & 15) << 12) | imm; break;
    case 0xf2c0: value = (*reg & 0xffff) | ((uint32_t)(first & 15) << 28) |
                         (imm << 16); break;
    case 0xf200:
    case 0xf2a0: {
        unsigned rn = first & 15;
        uint32_t base = rn < 13 ? regs->r[rn] : rn == 13 ? *h717_c_active_sp(regs) :
                        rn == 14 ? regs->lr : regs->pc & ~UINT32_C(3);
        value = kind == 0xf2a0 ? base - imm : base + imm;
        break;
    }
    default: return 0;
    }
    *reg = rd == 15 ? value & ~UINT32_C(1) : value;
    return 1;
}

uint32_t h717_c_execute_fetched(h717_c_registers *regs, uint16_t first, uint16_t second,
                                void *context, h717_c_execute execute)
{
    bool wide = first >= 0xe800;
    regs->pc += wide ? 4 : 2;
    bool in_it = (regs->itstate & 15) != 0;
    if (in_it && !h717_c_it_advance(regs)) return 1;

    uint32_t flags = regs->xpsr & UINT32_C(0xf0000000);
    uint32_t result = execute(context, first, wide ? second : 0, wide);
    unsigned alu = (first >> 6) & 15;
    bool implicit_flags = first < 0x2000 ||
        (first < 0x4000 && (first & 0xf800) != 0x2800) ||
        ((first & 0xfc00) == 0x4000 && alu != 8 && alu != 10 && alu != 11);
    if (in_it && !wide && implicit_flags)
        regs->xpsr = (regs->xpsr & UINT32_C(0x0fffffff)) | flags;
    return result;
}

h717_c_registers *h717_c_registers_create(const h717_c_registers *initial)
{
#ifdef ESP_PLATFORM
    h717_c_registers *regs = heap_caps_malloc(sizeof(*regs), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    h717_c_registers *regs = malloc(sizeof(*regs));
#endif
    if (regs) memcpy(regs, initial, sizeof(*regs));
    return regs;
}

void h717_c_registers_destroy(h717_c_registers *regs)
{
#ifdef ESP_PLATFORM
    heap_caps_free(regs);
#else
    free(regs);
#endif
}

bool h717_c_fetch_pram(const uint8_t *data, size_t length, uint32_t pc, uint32_t *pair)
{
    if (pc >= 0xffff || pc >= length || length - pc < 4) return false;
    *pair = wire_read32(data + pc);
    return true;
}

bool h717_c_xip_offset(uint32_t pc, uint32_t base, size_t flash_size, size_t *offset)
{
    uint32_t window = pc - UINT32_C(0x10000000);
    if (window >= UINT32_C(0x000fffff)) return false;
    size_t at = (base & UINT32_C(0x00ffffff)) + window;
    if (at >= flash_size || flash_size - at < 4) return false;
    *offset = at;
    return true;
}

bool h717_c_rom_cached_fetch(size_t offset, const uint8_t *bytes, const size_t tags[256],
                             bool recent[128], bool two_way, uint32_t *word)
{
    size_t within = offset % 4096;
    if (within > 4096 - 4) return false;
    size_t page = offset / 4096;
    size_t slot = page % (two_way ? 128u : 256u);
    size_t set = slot;
    if (two_way && tags[slot] != page) slot += 128;
    if (tags[slot] != page) return false;
    *word = wire_read32(bytes + slot * 4096 + within);
    if (two_way) recent[set] = slot == set;
    return true;
}

uint32_t h717_c_crc32_update(uint32_t crc, const uint8_t *data, size_t length)
{
    static const uint32_t table[256] = {
        0x00000000, 0x77073096, 0xee0e612c, 0x990951ba, 0x076dc419, 0x706af48f, 0xe963a535, 0x9e6495a3,
        0x0edb8832, 0x79dcb8a4, 0xe0d5e91e, 0x97d2d988, 0x09b64c2b, 0x7eb17cbd, 0xe7b82d07, 0x90bf1d91,
        0x1db71064, 0x6ab020f2, 0xf3b97148, 0x84be41de, 0x1adad47d, 0x6ddde4eb, 0xf4d4b551, 0x83d385c7,
        0x136c9856, 0x646ba8c0, 0xfd62f97a, 0x8a65c9ec, 0x14015c4f, 0x63066cd9, 0xfa0f3d63, 0x8d080df5,
        0x3b6e20c8, 0x4c69105e, 0xd56041e4, 0xa2677172, 0x3c03e4d1, 0x4b04d447, 0xd20d85fd, 0xa50ab56b,
        0x35b5a8fa, 0x42b2986c, 0xdbbbc9d6, 0xacbcf940, 0x32d86ce3, 0x45df5c75, 0xdcd60dcf, 0xabd13d59,
        0x26d930ac, 0x51de003a, 0xc8d75180, 0xbfd06116, 0x21b4f4b5, 0x56b3c423, 0xcfba9599, 0xb8bda50f,
        0x2802b89e, 0x5f058808, 0xc60cd9b2, 0xb10be924, 0x2f6f7c87, 0x58684c11, 0xc1611dab, 0xb6662d3d,
        0x76dc4190, 0x01db7106, 0x98d220bc, 0xefd5102a, 0x71b18589, 0x06b6b51f, 0x9fbfe4a5, 0xe8b8d433,
        0x7807c9a2, 0x0f00f934, 0x9609a88e, 0xe10e9818, 0x7f6a0dbb, 0x086d3d2d, 0x91646c97, 0xe6635c01,
        0x6b6b51f4, 0x1c6c6162, 0x856530d8, 0xf262004e, 0x6c0695ed, 0x1b01a57b, 0x8208f4c1, 0xf50fc457,
        0x65b0d9c6, 0x12b7e950, 0x8bbeb8ea, 0xfcb9887c, 0x62dd1ddf, 0x15da2d49, 0x8cd37cf3, 0xfbd44c65,
        0x4db26158, 0x3ab551ce, 0xa3bc0074, 0xd4bb30e2, 0x4adfa541, 0x3dd895d7, 0xa4d1c46d, 0xd3d6f4fb,
        0x4369e96a, 0x346ed9fc, 0xad678846, 0xda60b8d0, 0x44042d73, 0x33031de5, 0xaa0a4c5f, 0xdd0d7cc9,
        0x5005713c, 0x270241aa, 0xbe0b1010, 0xc90c2086, 0x5768b525, 0x206f85b3, 0xb966d409, 0xce61e49f,
        0x5edef90e, 0x29d9c998, 0xb0d09822, 0xc7d7a8b4, 0x59b33d17, 0x2eb40d81, 0xb7bd5c3b, 0xc0ba6cad,
        0xedb88320, 0x9abfb3b6, 0x03b6e20c, 0x74b1d29a, 0xead54739, 0x9dd277af, 0x04db2615, 0x73dc1683,
        0xe3630b12, 0x94643b84, 0x0d6d6a3e, 0x7a6a5aa8, 0xe40ecf0b, 0x9309ff9d, 0x0a00ae27, 0x7d079eb1,
        0xf00f9344, 0x8708a3d2, 0x1e01f268, 0x6906c2fe, 0xf762575d, 0x806567cb, 0x196c3671, 0x6e6b06e7,
        0xfed41b76, 0x89d32be0, 0x10da7a5a, 0x67dd4acc, 0xf9b9df6f, 0x8ebeeff9, 0x17b7be43, 0x60b08ed5,
        0xd6d6a3e8, 0xa1d1937e, 0x38d8c2c4, 0x4fdff252, 0xd1bb67f1, 0xa6bc5767, 0x3fb506dd, 0x48b2364b,
        0xd80d2bda, 0xaf0a1b4c, 0x36034af6, 0x41047a60, 0xdf60efc3, 0xa867df55, 0x316e8eef, 0x4669be79,
        0xcb61b38c, 0xbc66831a, 0x256fd2a0, 0x5268e236, 0xcc0c7795, 0xbb0b4703, 0x220216b9, 0x5505262f,
        0xc5ba3bbe, 0xb2bd0b28, 0x2bb45a92, 0x5cb36a04, 0xc2d7ffa7, 0xb5d0cf31, 0x2cd99e8b, 0x5bdeae1d,
        0x9b64c2b0, 0xec63f226, 0x756aa39c, 0x026d930a, 0x9c0906a9, 0xeb0e363f, 0x72076785, 0x05005713,
        0x95bf4a82, 0xe2b87a14, 0x7bb12bae, 0x0cb61b38, 0x92d28e9b, 0xe5d5be0d, 0x7cdcefb7, 0x0bdbdf21,
        0x86d3d2d4, 0xf1d4e242, 0x68ddb3f8, 0x1fda836e, 0x81be16cd, 0xf6b9265b, 0x6fb077e1, 0x18b74777,
        0x88085ae6, 0xff0f6a70, 0x66063bca, 0x11010b5c, 0x8f659eff, 0xf862ae69, 0x616bffd3, 0x166ccf45,
        0xa00ae278, 0xd70dd2ee, 0x4e048354, 0x3903b3c2, 0xa7672661, 0xd06016f7, 0x4969474d, 0x3e6e77db,
        0xaed16a4a, 0xd9d65adc, 0x40df0b66, 0x37d83bf0, 0xa9bcae53, 0xdebb9ec5, 0x47b2cf7f, 0x30b5ffe9,
        0xbdbdf21c, 0xcabac28a, 0x53b39330, 0x24b4a3a6, 0xbad03605, 0xcdd70693, 0x54de5729, 0x23d967bf,
        0xb3667a2e, 0xc4614ab8, 0x5d681b02, 0x2a6f2b94, 0xb40bbe37, 0xc30c8ea1, 0x5a05df1b, 0x2d02ef8d,
    };
    for (size_t i = 0; i < length; ++i)
        crc = (crc >> 8) ^ table[(crc ^ data[i]) & 255];
    return crc;
}

static uint32_t wire_crc32(const uint8_t *data, size_t length)
{
    return ~h717_c_crc32_update(UINT32_MAX, data, length);
}

bool h717_c_checkpoint_open(const uint8_t *data, size_t length, h717_c_checkpoint_view *view)
{
    const size_t header = 16, limit = 4 * 1024 * 1024;
    if (!data || !view || length < header || length - header > limit) return false;
    const uint8_t *json = data + header;
    length -= header;
    if (!h717_c_checkpoint_header_matches(data, (uint32_t)length, wire_crc32(json, length)))
        return false;

    h717_c_checkpoint_view candidate;
    size_t cursor;
    if (!h717_c_checkpoint_decode_cpu(json, length, &candidate.cpu, &cursor)) return false;
#define CHECKPOINT_FIELD(name) do { \
        size_t begin, end; \
        if (!h717_c_json_next_field(json, length, &cursor, (const uint8_t *)#name, \
                                    sizeof(#name) - 1, 0, &begin, &end)) return false; \
        candidate.name = (h717_c_checkpoint_field){json + begin, end - begin}; \
    } while (0)
    CHECKPOINT_FIELD(peripherals);
    CHECKPOINT_FIELD(erase_registers);
    CHECKPOINT_FIELD(erase_pending);
    CHECKPOINT_FIELD(uart_diagnostic);
    CHECKPOINT_FIELD(pram);
    CHECKPOINT_FIELD(pram_loaded);
    CHECKPOINT_FIELD(sram);
    CHECKPOINT_FIELD(mailbox);
    CHECKPOINT_FIELD(boot_rom);
    CHECKPOINT_FIELD(boot_hidden);
    CHECKPOINT_FIELD(bus_pc);
    CHECKPOINT_FIELD(flash_revision);
    CHECKPOINT_FIELD(flash_error);
    CHECKPOINT_FIELD(pages);
    CHECKPOINT_FIELD(instructions);
    CHECKPOINT_FIELD(stop);
    CHECKPOINT_FIELD(buttons);
    CHECKPOINT_FIELD(dial);
    CHECKPOINT_FIELD(dial_due);
    CHECKPOINT_FIELD(wall);
    CHECKPOINT_FIELD(shown_enabled);
#undef CHECKPOINT_FIELD
    if (!h717_c_json_object_end(json, length, cursor)) return false;
    *view = candidate;
    return true;
}

uint32_t h717_c_host_cycle_count(void)
{
#ifdef __XTENSA__
    uint32_t ticks;
    __asm__ volatile ("rsr.ccount %0" : "=a"(ticks));
    return ticks;
#elif defined(H717_HOST_PROFILE)
    struct timespec now;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now) != 0) return 0;
    return (uint32_t)((uint64_t)now.tv_sec * UINT64_C(1000000000) + now.tv_nsec);
#else
    return 0;
#endif
}

bool h717_c_rom_fill_profiled(h717_c_rom_reader read, void *context, size_t image_size,
                              uint32_t offset, size_t length, uint32_t crc, uint8_t scratch[4096],
                              uint8_t page[4096], size_t *tag, size_t page_number,
                              uint32_t *read_cycles, uint32_t *decode_cycles, uint32_t *crc_cycles)
{
    *tag = SIZE_MAX;
    if (read && length > 0 && length <= 4096 && offset <= image_size && length <= image_size - offset) {
        uint32_t start = read_cycles ? h717_c_host_cycle_count() : 0;
        bool read_ok = read(context, offset, length == 4096 ? page : scratch, length);
        uint32_t middle = read_cycles || decode_cycles ? h717_c_host_cycle_count() : 0;
        bool decoded = read_ok && (length == 4096 || h717_c_rom_decode(scratch, length, page, 4096));
        if (read_cycles) *read_cycles += middle - start;
        if (decode_cycles) *decode_cycles += h717_c_host_cycle_count() - middle;
        uint32_t crc_start = crc_cycles ? h717_c_host_cycle_count() : 0;
        bool valid = decoded && wire_crc32(page, 4096) == crc;
        if (crc_cycles && decoded) *crc_cycles += h717_c_host_cycle_count() - crc_start;
        if (valid) {
            *tag = page_number;
            return true;
        }
    }
    memset(page, 0xff, 4096);
    return false;
}

bool h717_c_rom_fill(h717_c_rom_reader read, void *context, size_t image_size,
                     uint32_t offset, size_t length, uint32_t crc, uint8_t scratch[4096],
                     uint8_t page[4096], size_t *tag, size_t page_number)
{
    return h717_c_rom_fill_profiled(read, context, image_size, offset, length, crc, scratch,
                                     page, tag, page_number, NULL, NULL, NULL);
}

uint32_t h717_c_sysctrl_read(const h717_c_sysctrl *state, uint32_t offset)
{
    switch (offset) {
    case 0x00: return state->osc_ctrl;
    case 0x20: return state->pinctrl;
    case 0x24: return state->clk_ctrl;
    default: return 0;
    }
}

void h717_c_sysctrl_write(h717_c_sysctrl *state, bool *boot_rom_hidden,
                          uint32_t offset, uint32_t value)
{
    switch (offset) {
    case 0x00:
        if ((value & 8) && !(state->osc_ctrl & 8)) *boot_rom_hidden = true;
        state->osc_ctrl |= value & 8;
        break;
    case 0x20: state->pinctrl = value; break;
    case 0x24: state->clk_ctrl = value; break;
    default: break;
    }
}

uint32_t h717_c_dma_read(const h717_c_dma *dma, uint32_t offset)
{
    if (offset == 0) return dma->status;
    if (offset == 0x10) return dma->command;
    if (offset < 0x100 || offset >= 0x140) return 0;

    const h717_c_dma_channel *c = &dma->channels[(offset - 0x100) / 0x20];
    switch (offset & 31) {
    case 0x00: return c->ctrl & ~UINT32_C(1);
    case 0x04: return c->config;
    case 0x08: return c->source;
    case 0x0c: return c->destination;
    case 0x10: return c->reserved;
    case 0x14: return c->count;
    default: return 0;
    }
}

uint32_t h717_c_dma_write(h717_c_dma *dma, uint32_t offset, uint32_t value)
{
    if (offset == 8) dma->status &= ~value;
    if (offset == 0x10) dma->command = value;
    if (offset < 0x100 || offset >= 0x140) return 0;

    uint32_t channel = (offset - 0x100) / 0x20;
    h717_c_dma_channel *c = &dma->channels[channel];
    switch (offset & 31) {
    case 0x00:
        c->ctrl = value;
        if (value & 1) {
            dma->status |= UINT32_C(1) << channel;
            return channel + 1;
        }
        break;
    case 0x04: c->config = value; break;
    case 0x08: c->source = value; break;
    case 0x0c: c->destination = value; break;
    case 0x10: c->reserved = value; break;
    case 0x14: c->count = value; break;
    }
    return 0;
}

static uint8_t *ram_span(const h717_c_ram_bus *bus, uint32_t address, size_t count)
{
    uint8_t *data;
    size_t size;
    uint32_t offset;
    if (address <= UINT32_C(0x0000ffff)) {
        data = bus->pram;
        size = bus->pram_size;
        offset = address;
    } else if (address >= UINT32_C(0x18000000) && address <= UINT32_C(0x1801ffff)) {
        data = bus->sram;
        size = bus->sram_size;
        offset = address - UINT32_C(0x18000000);
    } else if (address >= UINT32_C(0x20000000) && address <= UINT32_C(0x20000fff)) {
        data = bus->mailbox;
        size = bus->mailbox_size;
        offset = address - UINT32_C(0x20000000);
    } else {
        return NULL;
    }
    if (!data || offset >= size || count > size - offset) return NULL;
    return data + offset;
}

bool h717_c_bus_ram_read(const h717_c_ram_bus *bus, uint32_t address,
                         unsigned width, uint32_t *value)
{
    if (width != 1 && width != 2 && width != 4) return false;
    const uint8_t *data = ram_span(bus, address, width);
    if (!data) return false;
    uint32_t word = 0;
    for (unsigned i = 0; i < width; ++i) word |= (uint32_t)data[i] << (8 * i);
    *value = word;
    return true;
}

bool h717_c_bus_ram_write(const h717_c_ram_bus *bus, uint32_t address,
                          unsigned width, uint32_t value)
{
    if (width != 1 && width != 2 && width != 4) return false;
    uint8_t *data = ram_span(bus, address, width);
    if (!data) return false;
    bool writes_code = address <= UINT32_C(0x0000ffff);
    if (writes_code && !bus->pram_generation) return false;
    for (unsigned i = 0; i < width; ++i) {
        uint8_t byte = (uint8_t)(value >> (8 * i));
        if (writes_code && data[i] != byte) ++*bus->pram_generation;
        data[i] = byte;
    }
    return true;
}

static bool dma_boot_span(const h717_c_dma_io *io, uint32_t address, size_t bytes)
{
    uint32_t offset = address - UINT32_C(0x08000000);
    return io && io->boot_rom && offset < 65536 && bytes <= 65536 - offset &&
           (!io->boot_rom_hidden || io->boot_rom_size >= 16384);
}

static uint8_t dma_boot_byte(const h717_c_dma_io *io, uint32_t address)
{
    uint32_t offset = address - UINT32_C(0x08000000);
    if (io->boot_rom_hidden && offset >= 0x8000 && offset < 0xc000) offset &= 0x3fff;
    return offset < io->boot_rom_size ? io->boot_rom[offset] : 0;
}

static uint32_t *dma_xip_register(const h717_c_dma_io *io, uint32_t address)
{
    if (!io || (address & 1)) return NULL;
    switch (address & ~UINT32_C(3)) {
    case 0x4002f000: return io->xip_ctrl;
    case 0x4002f004: return io->xip_base;
    default: return NULL;
    }
}

bool h717_c_dma_run(h717_c_dma *dma, uint32_t channel, const h717_c_ram_bus *bus,
                    const h717_c_dma_io *io, uint16_t *pixels, size_t pixel_count,
                    bool *dirty, uint64_t *frames)
{
    if (channel >= 2) return false;
    h717_c_dma_channel *c = &dma->channels[channel];
    size_t count = c->count & UINT32_C(0x003fffff);
    if (count == 0 || count > (UINT32_C(1) << 20)) {
        dma->irq = true;
        return true;
    }

    size_t bytes = count * 2;
    const uint8_t *src = ram_span(bus, c->source, bytes);
    bool boot = !src && dma_boot_span(io, c->source, bytes);
    uint32_t *src_reg = dma_xip_register(io, c->source);
    uint32_t *dst_reg = dma_xip_register(io, c->destination);
    if (!src && !boot && !src_reg && io && io->flash && c->source == io->flash_base &&
        bytes <= io->flash_size) {
        /* Changing the XIP base mid-transfer invalidates this resolved span. */
        if (dst_reg && dst_reg == io->xip_base && c->source < UINT32_C(0x60000000)) return false;
        src = io->flash;
    }
    if (!src && !boot && !src_reg) return false;

    bool panel = c->destination == UINT32_C(0x4000e01c);
    uint8_t *dst = ram_span(bus, c->destination, bytes);
    if ((!panel && !dst_reg && !dst) || (panel && (!dirty || !frames || src_reg))) return false;
    bool writes_code = dst && c->destination <= UINT32_C(0x0000ffff);
    if (writes_code && !bus->pram_generation) return false;
    if (panel && count > pixel_count) count = pixel_count;
    unsigned src_shift = (c->source & 2) * 8;
    unsigned dst_shift = (c->destination & 2) * 8;
    uint32_t dst_mask = UINT32_C(0xffff) << dst_shift;
    for (size_t i = 0; i < count; ++i) {
        size_t at = i * 2;
        uint16_t value;
        if (src) {
            value = (uint16_t)(src[at] | ((uint16_t)src[at + 1] << 8));
        } else if (boot) {
            uint32_t address = c->source + (uint32_t)at;
            value = (uint16_t)(dma_boot_byte(io, address) |
                               ((uint16_t)dma_boot_byte(io, address + 1) << 8));
        } else {
            value = (uint16_t)(*src_reg >> src_shift);
        }

        if (panel) {
            pixels[i] = value;
        } else if (dst_reg) {
            *dst_reg = (*dst_reg & ~dst_mask) | ((uint32_t)value << dst_shift);
        } else {
            uint8_t low = (uint8_t)value, high = (uint8_t)(value >> 8);
            if (writes_code) {
                *bus->pram_generation += (dst[at] != low) + (dst[at + 1] != high);
            }
            dst[at] = low;
            dst[at + 1] = high;
        }
    }
    if (panel) {
        *dirty = true;
        ++*frames;
    }
    c->ctrl &= ~UINT32_C(1);
    dma->irq = true;
    return true;
}

uint32_t h717_c_finish_dma_cycles(uint64_t *total, uint32_t *pending_cycles,
                                  uint32_t cycles, uint32_t grain, h717_c_dma *dma,
                                  uint32_t irq_pending[8], bool *irq_ready)
{
    uint32_t elapsed = h717_c_scheduler_advance(total, pending_cycles, cycles, grain);
    if (dma->irq) {
        dma->irq = false;
        h717_c_nvic_request(irq_pending, irq_ready, 58);
    }
    return elapsed;
}

bool h717_c_enter_exception_ram(h717_c_registers *regs, const h717_c_ram_bus *bus,
                                uint32_t vtor, uint32_t exception, uint32_t pending[8])
{
    uint32_t *sp = h717_c_active_sp(regs);
    if (*sp < 32) return false;
    uint32_t address = *sp - 32;
    uint32_t vector_address = vtor + 4 * exception;
    const uint8_t *vector = ram_span(bus, vector_address, 4);
    if (!vector || !ram_span(bus, address, 32) ||
        (address <= UINT32_C(0x0000ffff) && !bus->pram_generation)) return false;

    const uint32_t frame[] = { regs->r[0], regs->r[1], regs->r[2], regs->r[3],
        regs->r[12], regs->lr, regs->pc,
        h717_c_exception_psr(regs->xpsr, regs->itstate) };
    for (unsigned i = 8; i != 0; --i)
        h717_c_bus_ram_write(bus, address + 4 * (i - 1), 4, frame[i - 1]);

    *sp = address;
    regs->lr = UINT32_C(0xfffffff9);
    regs->itstate = 0;
    regs->mode = 1;
    /* Read after stacking so vector/stack aliasing matches the interpreter. */
    regs->pc = wire_read32(vector) & ~UINT32_C(1);
    if (exception >= 16) h717_c_nvic_ack(pending, exception - 16);
    return true;
}

bool h717_c_return_exception_ram(h717_c_registers *regs, const h717_c_ram_bus *bus)
{
    uint32_t address = *h717_c_active_sp(regs);
    const uint8_t *bytes = ram_span(bus, address, 32);
    if (!bytes) return false;

    for (unsigned i = 0; i < 4; ++i) regs->r[i] = wire_read32(bytes + 4 * i);
    regs->r[12] = wire_read32(bytes + 16);
    regs->lr = wire_read32(bytes + 20);
    regs->xpsr = wire_read32(bytes + 28);
    regs->itstate = (uint8_t)h717_c_exception_it(regs->xpsr);
    regs->mode = 0;
    *h717_c_active_sp(regs) = address + 32;
    regs->pc = wire_read32(bytes + 24) & ~UINT32_C(1);
    return true;
}

bool h717_c_rtc_advance(uint32_t *seconds, uint64_t *remainder, uint32_t elapsed,
                        uint32_t alarm)
{
    uint64_t cycles = *remainder + elapsed;
    if (cycles < UINT64_C(96000000)) {
        *remainder = cycles;
        return false;
    }
    uint32_t previous = *seconds;
    *seconds += (uint32_t)(cycles / UINT64_C(96000000));
    *remainder = cycles % UINT64_C(96000000);
    return alarm != 0 && previous <= alarm && *seconds > alarm;
}
