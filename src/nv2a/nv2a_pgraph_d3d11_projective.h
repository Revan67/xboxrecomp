#ifndef NV2A_PGRAPH_D3D11_PROJECTIVE_H
#define NV2A_PGRAPH_D3D11_PROJECTIVE_H

#include <stdint.h>

enum { PGRAPH_PROJECTIVE_MIPS = 15 };

typedef struct {
    float position[4]; /* Pixel X/Y, Xbox 24-bit Z, reciprocal W. */
    float uv[2];       /* Base-level texel units. */
    float diffuse[4];
} PgraphProjectiveVertex;

/* One textured, depth-tested, unblended triangle list. Surfaces are tightly
 * packed Xbox A8R8G8B8 and Z24S8. Texture bytes are linear BC1 mip blocks. */
typedef struct {
    uint32_t width, height;
    uint32_t left, top, right, bottom;
    uint32_t texture_width, texture_height, mip_count, mip_first, mip_last;
    uint32_t address_u, address_v;
    uint32_t depth_func, depth_write, alpha_func, alpha_ref;
    uint32_t vertex_count, texture_bytes, filter_linear;
} PgraphProjectiveDraw;

/* Offscreen comparison, with an independent context. There is no swap chain
 * or change to guest memory. Returns a D3D11 HRESULT. */
long pgraph_d3d11_projective_compare(const PgraphProjectiveDraw *draw,
                                    const PgraphProjectiveVertex *vertices,
                                    const void *bc1, const uint32_t *color_in,
                                    const uint32_t *depth_in, uint32_t *color_out,
                                    uint32_t *depth_out, unsigned *hardware_vendor);

#endif
