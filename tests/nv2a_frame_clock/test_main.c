#include "nv2a_frame_clock.h"
#include <stdio.h>
#include <stdlib.h>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { \
    fprintf(stderr, "failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void)
{
    Nv2aFrameClock c = {0};
    unsigned count = 0;
    uint64_t t;
    CHECK(!nv2a_frame_clock_poll(&c, 0, 0));
    CHECK(!c.initialized);
    /* A non-integer millisecond frame period must not drift over a minute. */
    for (t = 0; t <= 600000; t += 10) {
        count += nv2a_frame_clock_poll(&c, t, 10000);
        CHECK(count <= 1 + t * 60 / 10000);
    }
    CHECK(count == 3601);
    /* Jittered polling faster than one frame preserves the absolute grid. */
    c = (Nv2aFrameClock){0}; count = 0;
    for (t = 0; t <= 600000; t += (t % 7 + 1) * 3) {
        count += nv2a_frame_clock_poll(&c, t, 10000);
        CHECK(count == 1 + t * 60 / 10000);
    }
    /* Pauses skip elapsed deadlines, rather than generating catch-up IRQs. */
    c = (Nv2aFrameClock){0};
    CHECK(nv2a_frame_clock_poll(&c, 100, 10000));
    CHECK(nv2a_frame_clock_poll(&c, 10100, 10000));
    CHECK(!nv2a_frame_clock_poll(&c, 10100, 10000));
    CHECK(!nv2a_frame_clock_poll(&c, 10266, 10000));
    CHECK(nv2a_frame_clock_poll(&c, 10267, 10000));
    /* Typical QPC rates, including one not divisible by 60. */
    for (uint64_t f = 10000000; f <= 10000001; ++f) {
        c = (Nv2aFrameClock){0};
        CHECK(nv2a_frame_clock_poll(&c, f * 1000, f));
        for (uint64_t frame = 1; frame < 1000; ++frame) {
            uint64_t due = f * 1000 + (frame * f + 59) / 60;
            CHECK(!nv2a_frame_clock_poll(&c, due - 1, f));
            CHECK(nv2a_frame_clock_poll(&c, due, f));
        }
    }
    printf("%u frame-clock checks passed\n", checks);
    return 0;
}
