#pragma once
#include <stdbool.h>
#include <stdint.h>

/* The four touch channels in sm_input(), in the game's orientation. */
static inline uint8_t smart_touch_mask(int x, int y, int origin, int area)
{
    x -= origin;
    y -= origin;
    if (x < 0 || y < 0 || x >= area || y >= area) return 0;
    if (x < area / 2) return y < area / 2 ? 4 : 8;
    return y < area / 2 ? 2 : 1;
}

typedef struct {
    uint8_t active, pending[4], head, count;
    bool blocked;
} SmartTouch;

/* Latch zone entries while the guest is busy. A held finger remains
 * down, and a release between steps still delivers the preceding tap. */
static inline void smart_touch_sample(SmartTouch *t, uint8_t mask, bool down)
{
    if (t->blocked) {
        if (!down) t->blocked = false;
        return;
    }
    if (mask == t->active) return;
    t->active = mask;
    if (mask && t->count < 4) {
        t->pending[(t->head + t->count) & 3] = mask;
        ++t->count;
    }
}

static inline uint8_t smart_touch_take(SmartTouch *t)
{
    if (!t->count) return t->active;
    uint8_t mask = t->pending[t->head];
    t->head = (t->head + 1) & 3;
    --t->count;
    return mask;
}
