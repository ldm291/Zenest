/* SPDX-License-Identifier: GPL-3.0-only
 * ARM AddWithCarry from Tamacube Pix add_c. cin is 0 or 1.
 * Keep the result separate from each machine's representation of NZCV. */
#ifndef ZENEST_THUMB_ALU_H
#define ZENEST_THUMB_ALU_H
#include <stdint.h>

typedef struct { uint32_t value, carry, overflow; } ThumbSum;

static inline ThumbSum thumb_add_c(uint32_t a, uint32_t b, uint32_t cin)
{
    uint32_t v = a + b + cin;
    return (ThumbSum){v, cin ? v <= a : v < a, (~(a ^ b) & (a ^ v)) >> 31};
}
#endif
