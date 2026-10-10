#ifndef XBOXRECOMP_NV2A_PRIMITIVE_H
#define XBOXRECOMP_NV2A_PRIMITIVE_H
#include <stdint.h>

/* Raw NV097_SET_BEGIN_END values, not D3D primitive enum values.
 * Verified against xemu hw/xbox/nv2a/nv2a_regs.h. */
enum {
    NV_PRIM_TRIANGLES = 5,
    NV_PRIM_TRIANGLE_STRIP = 6,
    NV_PRIM_TRIANGLE_FAN = 7,
    NV_PRIM_QUADS = 8,
    NV_PRIM_QUAD_STRIP = 9,
    NV_PRIM_POLYGON = 10
};

/* Enumerate positions in the input index stream, not vertex indices.
 * Incomplete final primitives are ignored. No allocation or guest memory. */
static inline int nv2a_primitive_triangle(uint32_t mode, uint32_t count,
                                         uint32_t triangle, uint32_t out[3])
{
    uint32_t first;
    switch (mode) {
    case NV_PRIM_TRIANGLES:
        if (triangle >= count / 3) return 0;
        first = triangle * 3;
        out[0] = first; out[1] = first + 1; out[2] = first + 2;
        return 1;
    case NV_PRIM_TRIANGLE_STRIP:
        if (count < 3 || triangle >= count - 2) return 0;
        out[0] = triangle + (triangle & 1);
        out[1] = triangle + 1 - (triangle & 1);
        out[2] = triangle + 2;
        return 1;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        if (count < 3 || triangle >= count - 2) return 0;
        out[0] = 0; out[1] = triangle + 1; out[2] = triangle + 2;
        return 1;
    case NV_PRIM_QUADS:
        if (triangle >= (count / 4) * 2) return 0;
        first = (triangle / 2) * 4;
        out[0] = first;
        out[1] = first + 1 + (triangle & 1);
        out[2] = first + 2 + (triangle & 1);
        return 1;
    case NV_PRIM_QUAD_STRIP:
        if (count < 4 || triangle >= (count / 2 - 1) * 2) return 0;
        first = (triangle / 2) * 2;
        /* Same diagonal as xemu's filled quad-strip geometry shader. */
        out[0] = first + ((triangle & 1) ? 2 : 0);
        out[1] = first + 1;
        out[2] = first + 2 + (triangle & 1);
        return 1;
    default:
        return 0; /* END, points, lines and unsupported modes */
    }
}
#endif
