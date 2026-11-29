/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline immutable ownership map. Caller leases every host span for the entire
 * transfer, serializes CPU/DSP accesses, and supplies actual allocation records.
 * This validates spans, NOT lifetime/coherence; no live allocation binding.
 */
#pragma once
#include "../../src/apu/apu_dsp_sg.h"

typedef struct DspOfflineSpan {
    uint32_t physical;
    size_t length;
    uint8_t *host;
    bool writable;
} DspOfflineSpan;
typedef struct DspOfflineBacking {
    const DspOfflineSpan *spans;
    size_t count;
} DspOfflineBacking;

static inline bool dsp_offline_backing_valid(const DspOfflineBacking *b)
{
    if (!b || !b->spans || !b->count || b->count > 4096) return false;
    for (size_t i = 0; i < b->count; ++i) {
        const DspOfflineSpan *a = &b->spans[i];
        if (!a->host || !a->length || a->length > UINT64_C(0x100000000) - a->physical)
            return false;
        uint64_t end = (uint64_t)a->physical + a->length;
        for (size_t j = 0; j < i; ++j) {
            const DspOfflineSpan *c = &b->spans[j];
            if (a->physical < (uint64_t)c->physical + c->length && c->physical < end)
                return false; /* ambiguous physical ownership, even same host */
        }
    }
    return true;
}
static inline uint8_t *dsp_offline_backing_resolve(void *opaque,
    uint32_t physical, size_t length, bool write)
{
    const DspOfflineBacking *b = opaque;
    if (!length || !dsp_offline_backing_valid(b) ||
        length > UINT64_C(0x100000000) - physical) return NULL;
    for (size_t i = 0; i < b->count; ++i) {
        const DspOfflineSpan *a = &b->spans[i];
        if (physical < a->physical) continue;
        uint64_t offset = (uint64_t)physical - a->physical;
        if (offset <= a->length && length <= a->length - offset && (!write || a->writable))
            return a->host + (size_t)offset;
    }
    return NULL; /* no masked-address or adjacent-allocation fallback */
}
