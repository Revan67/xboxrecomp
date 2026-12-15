#ifndef XBOXRECOMP_NV2A_TEXTURE_ADDRESS_H
#define XBOXRECOMP_NV2A_TEXTURE_ADDRESS_H
#include <math.h>
#include <stdint.h>

/* Address a point sample in texel units. Floor before repeat or mirror so
 * coordinates immediately below zero sample the opposite edge when wrapping. */
static inline uint32_t nv2a_address_texel(float coordinate, uint32_t size, unsigned mode)
{
    if (!size || !isfinite(coordinate)) return 0;
    if (coordinate >= 0 && coordinate < (float)size) return (uint32_t)coordinate;
    if (mode == 1 || mode == 2) {
        double period = mode == 2 ? 2.0 * size : size;
        double wrapped = fmod(floor((double)coordinate), period);
        if (wrapped < 0) wrapped += period;
        if (wrapped >= size) wrapped = period - 1 - wrapped;
        return (uint32_t)wrapped;
    }
    return coordinate < 0 ? 0 : size - 1;
}
#endif
