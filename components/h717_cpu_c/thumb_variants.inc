/* SPDX-License-Identifier: GPL-3.0-only
 * Guarded bench only. Change the selector between machines, never per op. */
#undef H717_THUMB_MODE
#undef H717_FAST_CMP
#define H717_THUMB_MODE 0
#define H717_FAST_CMP 0
#define H717_WINDOW run_a
#include "thumb_window.inc"
#undef H717_WINDOW
#undef H717_THUMB_MODE
#define H717_THUMB_MODE 1
#define H717_WINDOW run_b
#include "thumb_window.inc"
#undef H717_WINDOW
#undef H717_THUMB_MODE
#define H717_THUMB_MODE 2
#define H717_WINDOW run_c
#include "thumb_window.inc"
#undef H717_WINDOW
#undef H717_THUMB_MODE
#undef H717_FAST_CMP
#define H717_THUMB_MODE 0
#define H717_FAST_CMP 1
#define H717_WINDOW run_d
#include "thumb_window.inc"
#undef H717_WINDOW

static __typeof__(&run_a) run_code = run_a;
void h717_bench_variant(unsigned id)
{
    static __typeof__(&run_a) const variants[] = {run_a,run_b,run_c,run_d};
    run_code = variants[id < 4 ? id : 0];
}
