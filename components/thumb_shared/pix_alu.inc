/* SPDX-License-Identifier: GPL-3.0-only
 * Tamacube Pix fast_run handlers for Thumb 0x0000..0x3fff.
 * Caller owns dispatch, flag storage, and retirement. Inputs: op, r.
 * Scratch: a, b, x. TH_NEXT must transfer control. */
f_lsl:                                                  // LSL imm (imm 0: MOVS, carry unchanged)
    a = r[(op >> 3) & 7]; x = (op >> 6) & 31;
    if (x) { TH_C((a >> (32 - x)) & 1); a <<= x; }
    r[op & 7] = a; TH_NZ(a); TH_NEXT();
f_lsr:                                                  // LSR imm (0 = 32)
    a = r[(op >> 3) & 7]; x = (op >> 6) & 31;
    if (x) { TH_C((a >> (x - 1)) & 1); a >>= x; } else { TH_C(a >> 31); a = 0; }
    r[op & 7] = a; TH_NZ(a); TH_NEXT();
f_asr:                                                  // ASR imm (0 = 32)
    a = r[(op >> 3) & 7]; x = (op >> 6) & 31;
    if (x) { TH_C((a >> (x - 1)) & 1); a = (uint32_t)((int32_t)a >> x); }
    else { TH_C(a >> 31); a = (uint32_t)((int32_t)a >> 31); }
    r[op & 7] = a; TH_NZ(a); TH_NEXT();
f_addsub:
    a = r[(op >> 3) & 7]; b = (op >> 6) & 7;
    if (!(op & 0x400)) b = r[b];
    r[op & 7] = (op & 0x200) ? TH_ADD(a, ~b, 1) : TH_ADD(a, b, 0);
    TH_NEXT();
f_movs: a = op & 0xff; r[(op >> 8) & 7] = a; TH_NZ(a); TH_NEXT();
f_cmp: TH_ADD(r[(op >> 8) & 7], ~(op & 0xff), 1); TH_NEXT();
f_adds: x = (op >> 8) & 7; r[x] = TH_ADD(r[x], op & 0xff, 0); TH_NEXT();
f_subs: x = (op >> 8) & 7; r[x] = TH_ADD(r[x], ~(op & 0xff), 1); TH_NEXT();
