#ifndef XBOXRECOMP_NV2A_BC1_FILTER_H
#define XBOXRECOMP_NV2A_BC1_FILTER_H

#include "nv2a_texture_address.h"
#include "../d3d/d3d8_swizzle.h"

enum { NV2A_BC1_MAX_LEVELS = 15 };

typedef struct Nv2aBc1Level {
    uint32_t offset, width, height;
} Nv2aBc1Level;

enum { NV2A_BC1_CACHE_ENTRIES = 1024 };

typedef struct Nv2aBc1CacheEntry {
    uint64_t compressed;
    uint32_t texels[16];
    int valid;
} Nv2aBc1CacheEntry;

typedef struct Nv2aBc1Cache {
    Nv2aBc1CacheEntry entries[NV2A_BC1_CACHE_ENTRIES];
    uint64_t hits, misses;
} Nv2aBc1Cache;

typedef struct Nv2aBc1Filter {
    const uint8_t *base;
    Nv2aBc1Cache *cache;
    Nv2aBc1Level levels[NV2A_BC1_MAX_LEVELS];
    unsigned first, last, address_u, address_v;
} Nv2aBc1Filter;

static inline float nv2a_bc1_lod_bias(uint32_t texture_filter)
{
    int bias = (int)(texture_filter & 0x1fffu);
    if (bias >= 0x1000) bias -= 0x2000;
    return (float)bias / 256.0f;
}

static inline float nv2a_bc1_biased_lod(float rho2, float bias)
{
    if (rho2 <= 0) return 0;
    if (rho2 <= 1 && bias <= 0) return 0;
    return fmaxf(0, 0.5f * log2f(rho2) + bias);
}

static inline int nv2a_bc1_mips(Nv2aBc1Level *mips, unsigned levels,
                                uint32_t width, uint32_t height, uint64_t bytes)
{
    if (!width || !height || width > 32768 || height > 32768 ||
        !levels || levels > NV2A_BC1_MAX_LEVELS) return 0;
    uint32_t offset = 0;
    for (unsigned i = 0; i < levels; ++i) {
        uint32_t span = ((width + 3) / 4) * ((height + 3) / 4) * 8;
        if ((uint64_t)offset + span > bytes) return 0;
        mips[i] = (Nv2aBc1Level){offset, width, height};
        offset += span;
        if (width > 1) width /= 2;
        if (height > 1) height /= 2;
    }
    return 1;
}

static inline uint32_t nv2a_bc1_tap(const Nv2aBc1Filter *filter,
                                     const Nv2aBc1Level *level, uint32_t x, uint32_t y)
{
    const uint8_t *base = filter->base + level->offset;
    uint32_t color;
    if (!filter->cache) {
        d3d8_dxt_decode_texel(base, 0x0c, x, y, level->width, &color);
        return color;
    }
    const uint8_t *block = base + ((size_t)(y / 4) * ((level->width + 3) / 4) + x / 4) * 8;
    uint64_t compressed;
    memcpy(&compressed, block, sizeof(compressed));
    /* Exact byte key, independent of guest address, texture or mip changes. */
    uint64_t hash = (compressed ^ (compressed >> 29)) * UINT64_C(0x9e3779b97f4a7c15);
    Nv2aBc1CacheEntry *entry = &filter->cache->entries[hash >> 54];
    if (!entry->valid || entry->compressed != compressed) {
        ++filter->cache->misses;
        for (unsigned i = 0; i < 16; ++i)
            d3d8_dxt_decode_texel((const uint8_t *)&compressed, 0x0c, i % 4, i / 4, 4, &entry->texels[i]);
        entry->compressed = compressed;
        entry->valid = 1;
    } else {
        ++filter->cache->hits;
    }
    return entry->texels[(y & 3u) * 4 + (x & 3u)];
}

static inline void nv2a_bc1_bilinear(const Nv2aBc1Filter *filter, unsigned index,
                                     float u, float v, float color[4])
{
    const Nv2aBc1Level *level = &filter->levels[index];
    /* Normalized-coordinate tent filtering is centered on texel centers. */
    float scale = ldexpf(1.0f, -(int)index);
    u = u * scale - 0.5f;
    v = v * scale - 0.5f;
    float x = floorf(u), y = floorf(v), fx = u - x, fy = v - y;
    uint32_t xs[2] = {nv2a_address_texel(x, level->width, filter->address_u),
                      nv2a_address_texel(x + 1, level->width, filter->address_u)};
    uint32_t ys[2] = {nv2a_address_texel(y, level->height, filter->address_v),
                      nv2a_address_texel(y + 1, level->height, filter->address_v)};
    uint32_t pixels[4];
    for (unsigned j = 0; j < 2; ++j)
        for (unsigned i = 0; i < 2; ++i)
            pixels[j * 2 + i] = nv2a_bc1_tap(filter, level, xs[i], ys[j]);
    for (unsigned channel = 0; channel < 4; ++channel) {
        unsigned shift = channel * 8;
        float a = (float)((pixels[0] >> shift) & 255);
        float b = (float)((pixels[1] >> shift) & 255);
        float c = (float)((pixels[2] >> shift) & 255);
        float d = (float)((pixels[3] >> shift) & 255);
        a += (b - a) * fx;
        c += (d - c) * fx;
        color[channel] = a + (c - a) * fy;
    }
}

static inline uint32_t nv2a_bc1_trilinear(const Nv2aBc1Filter *filter,
                                         float u, float v, float lod)
{
    lod = fminf(fmaxf(lod, (float)filter->first), (float)filter->last);
    unsigned lower = (unsigned)lod;
    float color[4], high[4];
    nv2a_bc1_bilinear(filter, lower, u, v, color);
    float fraction = lod - lower;
    if (fraction > 0) nv2a_bc1_bilinear(filter, lower + 1, u, v, high);
    uint32_t argb = 0;
    for (unsigned channel = 0; channel < 4; ++channel) {
        if (fraction > 0) color[channel] += (high[channel] - color[channel]) * fraction;
        argb |= (uint32_t)(color[channel] + 0.5f) << (channel * 8);
    }
    return argb;
}

#endif
