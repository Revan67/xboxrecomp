#include "nv2a_fixed_transform.h"
#include <stdio.h>
#include <string.h>
static int close_to(float a, float b) { return fabsf(a-b)<0.0001f; }
#include "nv2a_projective_clip.h"
#include "nv2a_texture_address.h"

static int test_projective_clip(void)
{
    const float bounds[4] = {0, 10, 0, 10};
    Nv2aClipVertex triangle[3] = {
        {{-1, 2, 1, 1}, {{0, 0}}, {0, 0, 0, 0}},
        {{ 3, 2, 5, 1}, {{1, 0}}, {1, 0, 0, 1}},
        {{ 3, 6, 5, 1}, {{1, 1}}, {1, 0, 0, 1}}
    };
    Nv2aClipVertex output[NV2A_CLIPPED_TRIANGLE_MAX];
    unsigned count = nv2a_clip_triangle(triangle, bounds, output);
    if (count != 4 || !close_to(output[1].position[0], 0) ||
        !close_to(output[1].position[2], 2) || !close_to(output[1].uv[0][0], 0.25f) ||
        !close_to(output[1].diffuse[3], 0.25f))
        return 0;

    triangle[0].position[3] = -1;
    count = nv2a_clip_triangle(triangle, bounds, output);
    if (count < 3) return 0;
    for (unsigned i = 0; i < count; ++i) {
        float w = output[i].position[3];
        if (w <= 0 || output[i].position[0] / w < -0.0001f ||
            output[i].position[1] / w > 10.0001f) return 0;
    }

    for (unsigned i = 0; i < 3; ++i) triangle[i].position[3] = -1;
    return nv2a_clip_triangle(triangle, bounds, output) == 0;
}
#include "nv2a_bc1_filter.h"
#include "nv2a_color_mask.h"
#include "nv2a_blend.h"

static int test_bc1_filter(void)
{
    const float horse_bias = nv2a_bc1_lod_bias(0x02063eecu);
    if (horse_bias != -1.078125f || nv2a_bc1_lod_bias(0x02060180u) != 1.5f ||
        nv2a_bc1_lod_bias(0x02060000u) != 0 ||
        nv2a_bc1_biased_lod(16, horse_bias) != 0.921875f ||
        nv2a_bc1_biased_lod(4, horse_bias) != 0 ||
        nv2a_bc1_biased_lod(0.25f, 1.5f) != 0.5f ||
        nv2a_bc1_biased_lod(0, 1.5f) != 0) return 0;
    unsigned char blocks[48] = {0};
    Nv2aBc1Filter filter = {.base = blocks, .last = 2, .address_u = 1, .address_v = 1};
    if (!nv2a_bc1_mips(filter.levels, 3, 8, 8, sizeof(blocks)) ||
        filter.levels[1].offset != 32 || filter.levels[2].offset != 40 ||
        filter.levels[2].width != 2 || filter.levels[2].height != 2 ||
        nv2a_bc1_mips(filter.levels, 3, 8, 8, sizeof(blocks) - 1)) return 0;
    for (unsigned i = 0; i < 32; i += 8) blocks[i + 1] = 0xf8;
    blocks[32] = 0x1f;
    blocks[40] = 0xe0; blocks[41] = 0x07;
    if (nv2a_bc1_trilinear(&filter, 0.5f, 0.5f, 0) != 0xffff0000 ||
        nv2a_bc1_trilinear(&filter, 0.5f, 0.5f, 0.5f) != 0xff800080 ||
        nv2a_bc1_trilinear(&filter, 0.5f, 0.5f, 8) != 0xff00ff00) return 0;
    blocks[0] = 0x1f; blocks[1] = 0;
    uint32_t uncached = nv2a_bc1_trilinear(&filter, 0, 0.5f, 0);
    if (uncached != 0xff800080) return 0;
    static Nv2aBc1Cache cache;
    filter.cache = &cache;
    if (nv2a_bc1_trilinear(&filter, 0, 0.5f, 0) != uncached ||
        nv2a_bc1_trilinear(&filter, 0, 0.5f, 0) != uncached ||
        !cache.hits || !cache.misses) return 0;
    blocks[0] = 0; blocks[1] = 0xf8;
    return nv2a_bc1_trilinear(&filter, 0, 0.5f, 0) == 0xffff0000;
}

int main(void)
{
    /* Non-square viewport, translated coordinates, and z != 1: the narrow
     * old normalized-coordinate heuristic must not define this transform. */
    float m[16]={576,0,0,0, 0,448,0,0, 0,0,1,0, 0,0,0,1};
    float viewport[4]={32,16,0,0},p[4]={0,0,0.1f,1},out[4];
    unsigned cases=0;
    for(unsigned y=0;y<=16;y++)for(unsigned x=0;x<=16;x++) {
        p[0]=x/16.0f;p[1]=y/16.0f;
        if(!nv2a_fixed_position(m,viewport,p,out)||
            !close_to(out[0],32+36.0f*x)||!close_to(out[1],16+28.0f*y)||
            !close_to(out[2],0.1f)||!close_to(out[3],1))return 1;
        cases++;
    }
    /* Asymmetric rows expose accidental transpose and duplicate scale. */
    float asymmetric[16]={1,2,3,4, 5,6,7,8, 9,10,11,12, 0,0,0,2};
    float sample[4]={1,2,3,1};
    if(!nv2a_fixed_position(asymmetric,viewport,sample,out)||
       !close_to(out[0],41)||!close_to(out[1],39)||!close_to(out[2],37)||!close_to(out[3],2))return 2;
    asymmetric[15]=0;
    if(nv2a_fixed_position(asymmetric,viewport,sample,out))return 3;
    asymmetric[15]=-1;
    if(nv2a_fixed_position(asymmetric,viewport,sample,out))return 4;
    asymmetric[15]=1;asymmetric[0]=NAN;
    if(nv2a_fixed_position(asymmetric,viewport,sample,out))return 5;
    float identity[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    float zero[4]={0},fractional[4]={0.1f,-0.1f,0,1};
    if(!nv2a_fixed_position(identity,zero,fractional,out)||
        !close_to(out[0],0.0625f)||!close_to(out[1],-0.0625f))return 6;
    if (!test_projective_clip()) return 7;
    const float origin[2] = {0,0}, right[2] = {2,0}, bottom[2] = {0,2};
    if (!nv2a_projective_top_left(origin,right,4) ||
        !nv2a_projective_top_left(bottom,origin,4) ||
        nv2a_projective_top_left(right,bottom,4) ||
        !nv2a_projective_top_left(right,origin,-4) ||
        nv2a_projective_top_left(bottom,right,-4)) return 11;

    if (nv2a_address_texel(-0.1f, 8, 1) != 7 ||
        nv2a_address_texel(-8.5f, 8, 1) != 7 ||
        nv2a_address_texel(-0.1f, 8, 2) != 0 ||
        nv2a_address_texel(-8.5f, 8, 2) != 7 ||
        nv2a_address_texel(9.5f, 8, 2) != 6 ||
        nv2a_address_texel(-0.1f, 8, 3) != 0) return 8;
    if (!test_bc1_filter()) return 9;
    if (nv2a_blend_argb_add(0xffa04020, 0xff030a10, 128, 0) != 0x80502010 ||
        nv2a_blend_argb_add(0xffa04020, 0xff030a10, 0, 0) != 0 ||
        nv2a_blend_argb_add(0xffa04020, 0xff030a10, 255, 0) != 0xffa04020 ||
        nv2a_blend_argb_add(0xffffffff, 0xffffffff, 255, 255) != 0xffffffff) return 13;
    const uint32_t old = 0x11223344, result = 0xaabbccdd;
    if (nv2a_mask_color(old,result,nv2a_color_write_mask(0)) != old ||
        nv2a_mask_color(old,result,nv2a_color_write_mask(0x01000000)) != 0xaa223344 ||
        nv2a_mask_color(old,result,nv2a_color_write_mask(0x00010101)) != 0x11bbccdd ||
        nv2a_mask_color(old,result,nv2a_color_write_mask(0x01010101)) != result ||
        nv2a_color_write_mask_rgb565(nv2a_color_write_mask(0x00010001)) != 0xf81f ||
        nv2a_color_write_mask_rgb565(nv2a_color_write_mask(0x01000000)) != 0) return 12;

    const float colors[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 1}, {0, 0, 1, 1}};
    const float weights[3] = {2, 1, 1};
    nv2a_projective_diffuse(colors, weights, 4, out);
    if (!close_to(out[0], 0.5f) || !close_to(out[1], 0.25f) ||
        !close_to(out[2], 0.25f) || !close_to(out[3], 0.5f)) return 10;
    Nv2aClipVertex programmed = {0};
    const float program_position[4] = {10.10f, -2.10f, 4096, 12};
    if (!nv2a_clip_program_output(&programmed, program_position) ||
        !close_to(programmed.position[0] / programmed.position[3], 10.0625f) ||
        !close_to(programmed.position[1] / programmed.position[3], -2.0625f) ||
        !close_to(programmed.position[2] / programmed.position[3], 4096) ||
        !close_to(programmed.position[3], 12)) return 11;
    printf("PASS: %u fixed-function grid cases, row order, perspective divide and invalid inputs\n",cases);
    return 0;
}
