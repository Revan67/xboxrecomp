#ifndef NV2A_DMA_DECODE_H
#define NV2A_DMA_DECODE_H
#include <stdint.h>
#include <stddef.h>

/* Bounded direct-frame DMA decoding, shared with the Mercenaries bring-up.
 * No title addresses: RAMHT, channel and descriptor are supplied by runtime.
 * Page-table walking and tiled targets are not implemented. */
static int nv2a_dma_instance(const uint32_t *ramin, size_t bytes,
                            uint32_t ramht, uint32_t handle,
                            uint32_t channel, uint32_t *instance)
{
    uint32_t base = (ramht & 0x1F0u) << 8;
    uint32_t size = 4096u << ((ramht >> 16) & 3u);
    if (!handle || channel > 31 || (uint64_t)base + size > bytes) return 0;
    for (uint32_t at = base; at < base + size; at += 8) {
        uint32_t context = ramin[at / 4 + 1];
        if (ramin[at / 4] == handle && (context & 0x80000000u)
                && ((context >> 24) & 31u) == channel
                && !(context & 0x30000u)) {
            uint32_t obj = (context & 0xFFFFu) << 4;
            if ((uint64_t)obj + 12 > bytes) return 0;
            *instance = obj;
            return 1;
        }
    }
    return 0;
}

static int nv2a_dma_direct_span(const uint32_t descriptor[3], uint32_t offset,
                               uint64_t bytes, uint32_t memory_bytes,
                               uint32_t *physical)
{
    uint32_t flags = descriptor[0], limit = descriptor[1];
    uint32_t target = (flags >> 16) & 3u;
    uint32_t base = (descriptor[2] & 0xFFFFF000u) | (flags >> 20);
    uint64_t address = (uint64_t)base + offset;
    if ((flags & 0xFFFu) != 0x3Du || !(flags & 0x2000u) || target == 1 ||
        (address & 3u) || offset > limit || address >= memory_bytes ||
        !bytes || bytes > (uint64_t)limit - offset + 1 ||
        bytes > memory_bytes - address)
        return 0;
    *physical = (uint32_t)address;
    return 1;
}

static int nv2a_dma_release_address(const uint32_t descriptor[3],
                                    uint32_t offset, uint32_t memory_bytes,
                                    uint32_t *physical)
{
    return nv2a_dma_direct_span(descriptor, offset, 4, memory_bytes, physical);
}
#endif
