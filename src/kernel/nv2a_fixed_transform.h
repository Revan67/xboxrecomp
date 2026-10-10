#ifndef XBOXRECOMP_NV2A_FIXED_TRANSFORM_H
#define XBOXRECOMP_NV2A_FIXED_TRANSFORM_H
#include <math.h>

/* NV097 composite upload order: each group of four is one output dot
 * product. With skinning off, the composite already includes model/view.
 * The fixed-function pipeline divides XY by W, then adds viewport offset;
 * viewport scale is already in the composite (do not apply it twice).
 * Reference: xemu pgraph/glsl/vsh-ff.c. Unsupported clip-plane/perspective
 * cases return failure rather than inventing a screen-space position. */
static inline int nv2a_fixed_position(const float matrix[16],
                                     const float viewport[4],
                                     const float input[4], float output[4])
{
    float clip[4];
    for (unsigned i = 0; i < 4; i++) {
        clip[i] = 0;
        for (unsigned j = 0; j < 4; j++)
            clip[i] += matrix[4*i+j] * input[j];
        if (!isfinite(clip[i])) return 0;
    }
    /* Full homogeneous clipping is not implemented by this rasterizer. */
    if (clip[3] <= 0.0f) return 0;
    output[0] = clip[0] / clip[3] + viewport[0];
    output[1] = clip[1] / clip[3] + viewport[1];
    output[2] = clip[2] / clip[3];
    output[3] = clip[3];
    if (!isfinite(output[0]) || !isfinite(output[1]) || !isfinite(output[2]) ||
        fabsf(output[0]) > 1.0e9f || fabsf(output[1]) > 1.0e9f) return 0;
    /* NV2A screen coordinates truncate to a four-bit fractional part. */
    output[0] = truncf(output[0] * 16.0f) / 16.0f;
    output[1] = truncf(output[1] * 16.0f) / 16.0f;
    return 1;
}
#endif
