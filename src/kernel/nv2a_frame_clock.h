#ifndef NV2A_FRAME_CLOCK_H
#define NV2A_FRAME_CLOCK_H

#include <stdint.h>

/* Host-tick deadline accumulator for the current 60 Hz bring-up mode.
 * Units are host ticks * 60: this preserves the fractional frame period
 * without resetting the deadline to the (possibly late) polling time.
 * A delayed poll asserts at most once; missed frames are not replayed as
 * a burst of artificial guest interrupts. This is not video-mode emulation. */
typedef struct Nv2aFrameClock {
    uint64_t next_scaled;
    int initialized;
} Nv2aFrameClock;

static int nv2a_frame_clock_poll(Nv2aFrameClock *clock, uint64_t now,
                                  uint64_t frequency)
{
    uint64_t scaled = now * 60u;
    if (!frequency) return 0;
    if (!clock->initialized) {
        clock->initialized = 1;
        clock->next_scaled = scaled + frequency;
        return 1;
    }
    if (scaled < clock->next_scaled) return 0;
    clock->next_scaled += ((scaled - clock->next_scaled) / frequency + 1u)
                          * frequency;
    return 1;
}

#endif
