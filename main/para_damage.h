#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* Keep input and audio polling at each slice. Bound the time between yields. */
static inline bool para_should_yield(int64_t elapsed_us, bool sleeping)
{
    return sleeping || elapsed_us >= 4000;
}

/* Only valid for a stable, point-sampled viewport, without overlapping UI.
 * Compare every mapped source row, including rows shared by adjacent strips. */
static inline bool para_strip_same(const uint16_t *prev, const uint16_t *frame,
                                   unsigned first, unsigned last)
{
    return prev && first <= last && last < 128 &&
           !memcmp(prev + 128*first, frame + 128*first, (last-first+1)*256);
}
