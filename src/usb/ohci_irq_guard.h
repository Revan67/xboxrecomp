/* Host diagnostic guard, not USB interrupt acknowledgement semantics. */
#ifndef OHCI_IRQ_GUARD_H
#define OHCI_IRQ_GUARD_H
#include <stdint.h>

typedef struct {
    uint32_t pending;
    unsigned repeats;
} OhciIrqGuard;

/* Observe delivered sources AFTER the ISR. A newly raised frame next tick
 * must not count against an earlier frame which the guest already cleared.
 * Keep the existing >200 repeated-unacknowledged-observation safety bound. */
static inline int ohci_irq_guard_observe(OhciIrqGuard *guard,
                                        uint32_t delivered, uint32_t after)
{
    uint32_t pending = delivered & after;
    if (!pending) {
        guard->pending = 0;
        guard->repeats = 0;
        return 0;
    }
    if (pending == guard->pending) {
        if (guard->repeats <= 200) ++guard->repeats;
    } else {
        guard->pending = pending;
        guard->repeats = 0;
    }
    return guard->repeats > 200;
}
#endif
