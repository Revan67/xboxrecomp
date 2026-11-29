#pragma once
#include <stddef.h>
#include <stdint.h>

/* Resolve one sample within an SGE whose original guest page was recorded
 * at publication. The caller owns the entry and backing lifetimes. */
static inline const uint8_t *mcpx_vp_sample_backing(
    uint32_t guest_page, uint32_t physical_page, size_t offset, size_t bytes,
    const uint8_t *low, size_t low_size,
    const uint8_t *contiguous, size_t contiguous_size)
{
    if ((guest_page | physical_page) & 0xfff || !bytes ||
        offset >= 0x1000 || bytes > 0x1000 - offset)
        return NULL;
    const int is_contiguous = guest_page >= 0x80000000u &&
                              guest_page < 0x84000000u;
    const uint32_t expected = is_contiguous ? guest_page - 0x80000000u : guest_page;
    const uint8_t *bank = is_contiguous ? contiguous : low;
    const size_t bank_size = is_contiguous ? contiguous_size : low_size;
    const uint64_t address = (uint64_t)physical_page + offset;
    if (!bank || physical_page != expected || address > bank_size ||
        bytes > bank_size - address)
        return NULL;
    return bank + (size_t)address;
}
