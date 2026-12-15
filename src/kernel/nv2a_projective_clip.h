#ifndef XBOXRECOMP_NV2A_PROJECTIVE_CLIP_H
#define XBOXRECOMP_NV2A_PROJECTIVE_CLIP_H

#include <math.h>

enum { NV2A_CLIPPED_TRIANGLE_MAX = 8 };

typedef struct Nv2aClipVertex {
    /* X and Y are homogeneous window coordinates. Z is guest depth times W. */
    float position[4];
    float uv[4][2], diffuse[4];
} Nv2aClipVertex;

static inline int nv2a_clip_position(Nv2aClipVertex *v, const float matrix[16],
                                     const float viewport[4], const float input[4])
{
    for (unsigned row = 0; row < 4; ++row) {
        float sum = 0;
        for (unsigned col = 0; col < 4; ++col)
            sum += matrix[row * 4 + col] * input[col];
        v->position[row] = sum;
    }
    v->position[0] += viewport[0] * v->position[3];
    v->position[1] += viewport[1] * v->position[3];
    for (unsigned row = 0; row < 4; ++row)
        if (!isfinite(v->position[row])) return 0;
    return 1;
}

/* Vertex programs produce screen-space XY and depth. Reconstruct the
 * homogeneous values before clipping, without dividing already divided XY. */
static inline int nv2a_clip_program_output(Nv2aClipVertex *v, const float output[4])
{
    for (unsigned i = 0; i < 4; ++i)
        if (!isfinite(output[i])) return 0;
    float w = copysignf(fminf(fmaxf(fabsf(output[3]), 0x1p-64f), 0x1p64f), output[3]);
    v->position[0] = (truncf(output[0] * 16) / 16) * w;
    v->position[1] = (truncf(output[1] * 16) / 16) * w;
    v->position[2] = output[2] * w;
    v->position[3] = w;
    return isfinite(v->position[0]) && isfinite(v->position[1]) &&
           isfinite(v->position[2]);
}

static inline float nv2a_clip_distance(const Nv2aClipVertex *v, unsigned plane,
                                       const float bounds[4])
{
    const float *p = v->position;
    /* Keep the reconstructed vertices safe to divide at the eye plane. */
    if (plane == 0) return p[3] - 1.0e-6f;
    unsigned edge = plane - 1;
    float distance = p[edge / 2] - bounds[edge] * p[3];
    return (edge & 1) ? -distance : distance;
}

static inline Nv2aClipVertex nv2a_clip_interpolate(const Nv2aClipVertex *a,
                                                  const Nv2aClipVertex *b,
                                                  float t)
{
    Nv2aClipVertex result;
    for (unsigned i = 0; i < 4; ++i) {
        result.position[i] = (1 - t) * a->position[i] + t * b->position[i];
        result.diffuse[i] = (1 - t) * a->diffuse[i] + t * b->diffuse[i];
        for (unsigned j = 0; j < 2; ++j)
            result.uv[i][j] = (1 - t) * a->uv[i][j] + t * b->uv[i][j];
    }
    return result;
}

/* Weights have already been multiplied by each vertex's reciprocal W. */
/* Positive-area edges use guest screen coordinates (Y increases down).
 * Reverse the oriented edge for a negative-area triangle. */
static inline int nv2a_projective_top_left(const float a[2], const float b[2],
                                          float area)
{
    if (area < 0.0f) {
        const float *swap = a;
        a = b;
        b = swap;
    }
    return b[1] < a[1] || (b[1] == a[1] && b[0] > a[0]);
}

static inline void nv2a_projective_diffuse(const float colors[3][4], const float weights[3],
                                          float divisor, float result[4])
{
    for (unsigned channel = 0; channel < 4; ++channel)
        result[channel] = (weights[0] * colors[0][channel] +
                           weights[1] * colors[1][channel] +
                           weights[2] * colors[2][channel]) / divisor;
}

/* Bounds are left, right, top, bottom. Depth cull/clamp is applied to
 * interpolated guest depth by the rasterizer, outside this helper. */
static inline unsigned nv2a_clip_triangle(
    const Nv2aClipVertex triangle[3], const float bounds[4],
    Nv2aClipVertex output[NV2A_CLIPPED_TRIANGLE_MAX])
{
    Nv2aClipVertex scratch[NV2A_CLIPPED_TRIANGLE_MAX], *current = output, *next = scratch;
    unsigned count = 3;
    for (unsigned i = 0; i < count; ++i) output[i] = triangle[i];
    for (unsigned plane = 0; plane < 5 && count; ++plane) {
        unsigned used = 0;
        const Nv2aClipVertex *a = &current[count - 1];
        float da = nv2a_clip_distance(a, plane, bounds);
        for (unsigned i = 0; i < count; ++i) {
            const Nv2aClipVertex *b = &current[i];
            float db = nv2a_clip_distance(b, plane, bounds);
            if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
                next[used++] = nv2a_clip_interpolate(a, b, da / (da - db));
                if (plane == 0) next[used - 1].position[3] = 1.0e-6f;
            }
            if (db >= 0) next[used++] = *b;
            a = b;
            da = db;
        }
        count = used;
        Nv2aClipVertex *previous = current;
        current = next;
        next = previous;
    }
    if (current != output)
        for (unsigned i = 0; i < count; ++i) output[i] = current[i];
    return count;
}

#endif
