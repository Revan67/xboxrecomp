/* Explicit diagnostic physical bindings, not a hardware address map.
 * Caller supplies verified ownership, stable storage and synchronization.
 * Never infer a bank from address masking, contents, or lookup order. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct McpxDspPhysicalBinding {
    uint32_t physical;
    uint8_t *bytes;
    size_t length;
    bool writable;
} McpxDspPhysicalBinding;

static inline uint8_t *mcpx_dsp_physical_lookup(
    const McpxDspPhysicalBinding *bindings, size_t count,
    uint32_t physical, size_t length, bool write)
{
    const uint64_t limit = UINT64_C(0x100000000);
    if (!bindings || !count || !length || length > limit - physical) return NULL;
    uint64_t end = (uint64_t)physical + length;
    const McpxDspPhysicalBinding *owner = NULL;
    for (size_t i = 0; i < count; ++i) {
        const McpxDspPhysicalBinding *b = &bindings[i];
        if (!b->bytes || !b->length || b->length > limit - b->physical) return NULL;
        uint64_t bound_end = (uint64_t)b->physical + b->length;
        if (physical >= bound_end || end <= b->physical) continue;
        /* Even partial overlap makes ownership ambiguous or spans bindings.
         * Reject rather than silently select an otherwise containing bank. */
        if (owner || physical < b->physical || end > bound_end) return NULL;
        owner = b;
    }
    if (!owner || (write && !owner->writable)) return NULL;
    return owner->bytes + (physical - owner->physical);
}
