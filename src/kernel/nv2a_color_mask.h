#ifndef XBOXRECOMP_NV2A_COLOR_MASK_H
#define XBOXRECOMP_NV2A_COLOR_MASK_H

#include <stdint.h>

/* NV097_SET_COLOR_MASK has one enable at the low bit of each ARGB byte. */
static inline uint32_t nv2a_color_write_mask(uint32_t method_word)
{
    return (method_word & UINT32_C(0x01010101)) * 255u;
}

static inline uint16_t nv2a_color_write_mask_rgb565(uint32_t argb_mask)
{
    return (uint16_t)(((argb_mask >> 8) & 0xf800u) |
                      ((argb_mask >> 5) & 0x07e0u) |
                      ((argb_mask >> 3) & 0x001fu));
}

static inline uint32_t nv2a_mask_color(uint32_t old, uint32_t color, uint32_t mask)
{
    return (old & ~mask) | (color & mask);
}

#endif
