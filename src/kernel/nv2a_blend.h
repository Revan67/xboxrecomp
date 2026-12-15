#ifndef XBOXRECOMP_NV2A_BLEND_H
#define XBOXRECOMP_NV2A_BLEND_H

#include <stdint.h>

static inline uint32_t nv2a_blend_argb_add(uint32_t src, uint32_t dst,
                                          unsigned src_factor, unsigned dst_factor)
{
    uint32_t output = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        unsigned value = (((src >> shift) & 255u) * src_factor +
                          ((dst >> shift) & 255u) * dst_factor + 127u) / 255u;
        if (value > 255u) value = 255u;
        output |= value << shift;
    }
    return output;
}

#endif
