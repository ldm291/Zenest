/* SPDX-License-Identifier: GPL-3.0-only
 * Only the diagnostic image links multiple executors. */
#undef H717_FAST_CMP
#define H717_FAST_CMP 1
#undef H717_V2_EXEC
#undef H717_V2_BUS
#define H717_V2_EXEC 0
#define H717_V2_BUS 0
#define H717_WINDOW run_a
#include "thumb_window.inc"
#undef H717_WINDOW
#undef H717_V2_EXEC
#undef H717_V2_BUS
#define H717_V2_EXEC 1
#define H717_V2_BUS 0
#define H717_WINDOW run_b
#include "thumb_window.inc"
#undef H717_WINDOW
#undef H717_V2_EXEC
#undef H717_V2_BUS
#define H717_V2_EXEC 0
#define H717_V2_BUS 1
#define H717_WINDOW run_c
#include "thumb_window.inc"
#undef H717_WINDOW
#undef H717_V2_EXEC
#undef H717_V2_BUS
#define H717_V2_EXEC 0
#define H717_V2_BUS 0
#define H717_RUN_CODE_IRAM 1
#define H717_WINDOW run_d
#include "thumb_window.inc"
#undef H717_WINDOW
#undef H717_RUN_CODE_IRAM
#undef H717_V2_EXEC
#undef H717_V2_BUS
#define H717_V2_EXEC 1
#define H717_V2_BUS 1
#define H717_WINDOW run_f
#include "thumb_window.inc"
#undef H717_WINDOW

static __typeof__(&run_a) run_code = run_a;
unsigned h717_trial_mode;
void h717_bench_variant(unsigned id)
{
    static __typeof__(&run_a) const variants[] = {run_a,run_b,run_c,run_d,run_a,run_f,run_a,run_a,run_a,run_b};
    h717_trial_mode = id < sizeof variants / sizeof *variants ? id : 0;
    run_code = variants[h717_trial_mode];
}
