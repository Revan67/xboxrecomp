/**
 * Execute the parts of the title's pushbuffer that produce visible pixels.
 *
 * The title builds NV2A commands in guest RAM and advances DMA_PUT; without
 * something consuming them the framebuffer stays whatever it was, which is how
 * a fully booted title renders a black screen. This walks the same command
 * stream nv2a_pb_scan.c surveys and carries out the subset that decides what is
 * on screen: which surface is being drawn into, and clearing it.
 *
 * It also rasterises geometry, but only the part that can be drawn honestly:
 * batches whose attribute 0 is already in screen space, flat-shaded, straight
 * into the same guest framebuffer the clear writes. Titles draw their UI, HUD
 * and 2D overlays that way, so it is the first geometry to appear. Batches that
 * need a vertex program executed are counted and skipped rather than drawn
 * somewhere wrong -- see raster_batch(). A bounded vertex-program and
 * register-combiner interpreter now serves the exercised UI/movie path.
 * Depth/stencil, perspective interpolation and full shader/texture coverage
 * remain outside this software bring-up renderer.
 *
 * Everything this does not handle is counted and ranked by
 * nv2a_pb_exec_report(), so what remains is a list rather than a guess.
 *
 * Enabled with RECOMP_PB_EXEC. RECOMP_RASTER_TEST draws one known triangle
 * after every clear, which separates "the pixel path is broken" from "the title
 * has not given us any vertices". RECOMP_FB_DUMP=<prefix> writes the surface to
 * <prefix>NNN.bmp, so the result can be looked at without a display.
 */
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "kernel.h"   /* XBOX_CONTIG_BASE / XBOX_CONTIG_SIZE */
#include "xbox_memory_layout.h"   /* xbox_Nv2aFrameCounterFlip */
#include "nv2a_primitive.h"
#include "nv2a_fixed_transform.h"
#include "nv2a_projective_clip.h"
#include "nv2a_texture_address.h"
#include "nv2a_bc1_filter.h"
#include "nv2a_color_mask.h"
#include "nv2a_blend.h"
#include "nv2a_dma_decode.h"
#include "nv2a_vertex_program.h"
#include "nv2a_combiner.h"
/* The swizzle decoder the D3D8 layer already uses -- one implementation of
 * Morton order, not a second one that can disagree with it. */
#include "../d3d/d3d8_swizzle.h"

#define NV097_NO_OPERATION  0x0100u
#define NV097_WAIT_FOR_IDLE 0x0110u

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch);
extern void xbox_FramebufferWindowPresent(uint32_t fb_va, uint32_t pitch);
extern void xbox_FramebufferWindowStart(void);
extern uint32_t g_xbox_image_lo, g_xbox_image_hi;

/* Would writing this surface land on the title's own image?
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset within the colour DMA object,
 * not a guest virtual address, and this executor has always used it as one.
 * That is harmless while the two happen to agree and catastrophic when they do
 * not: the Xbox Dashboard names surface 0x00088000 at 1280x960x4, so clearing
 * it wrote 4.9 MB of opaque black from 0x00088000 to 0x00538000 -- straight
 * over its own code, its D3D context at 0x000BBFC0 and the register-block
 * pointer at 0x000BE2C4. The symptom was a title that submitted one perfect
 * frame and then spun forever in a pushbuffer-full loop, three layers away,
 * with every D3D global reading 0xFF000000: the clear colour.
 *
 * So refuse, and say so. Getting the address right needs the DMA object base
 * this ignores (NV097_SET_CONTEXT_DMA_COLOR); until that exists, writing
 * nothing is strictly better than writing over the guest, and a title that
 * cannot draw is easier to debug than one that has been overwritten.
 */
static int surface_hits_image(uint32_t base, uint32_t bytes)
{
    if (!g_xbox_image_hi || !bytes)
        return 0;
    return base < g_xbox_image_hi && base + bytes > g_xbox_image_lo;
}

/* Where a DMA-object offset actually lives.
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset inside the colour DMA object,
 * and for a framebuffer that object covers physical memory -- so the offset
 * is a physical address, not a guest VA. Those are the same number in this
 * runtime, which is why treating it as a VA works until it does not: on
 * hardware the image is mapped at VA 0x00010000 from arbitrary physical
 * pages, so a framebuffer at physical 0x84000 does not overlap it. Here it
 * would.
 *
 * The title tells us which it is by where it allocated. Half-Life 2's
 * framebuffer comes from MmAllocateContiguousMemory, which this runtime
 * serves from the window at XBOX_CONTIG_BASE, so physical P is visible at
 * XBOX_CONTIG_BASE + P -- clear of the image, and the same bytes the title's
 * own writes and the framebuffer window reach.
 *
 * So: use the offset as a VA when that is credible, and fall back to the
 * physical mirror exactly when it is not. Titles whose surfaces already sit
 * in ordinary RAM (Wreckless renders to the tiled alias of physical
 * 0x01954000) keep the first path and are unaffected.
 */
static uint32_t dma_resolve(uint32_t offset)
{
    extern uint32_t xbox_ContiguousAllocatedBytes(void);

    /* Did this runtime hand the offset out as contiguous memory? Then the
     * bytes live in the window, and that is not a guess: the arena is a bump
     * allocator from XBOX_CONTIG_BASE, so everything below its high-water
     * mark is memory some MmAllocateContiguousMemory call returned. The
     * title's own writes go through the window, so the executor's must too.
     *
     * Checking this BEFORE the image test is the whole point. The image test
     * only catches an offset that would land on the title's code, and whether
     * it does is an accident of where the image happens to end: Half-Life 2's
     * colour surface is physical 0x00A6C000, which clears the image by 700 KB.
     * So it looked like an ordinary VA, and the executor cleared 1.2 MB of
     * black straight through the guest heap -- which faulted the title three
     * frames later on a pointer that had been overwritten, while the real
     * framebuffer at 0x80A6C000 stayed untouched and the screen stayed black. */
    if (offset < xbox_ContiguousAllocatedBytes())
        return XBOX_CONTIG_BASE + offset;
    if (!surface_hits_image(offset, 1))
        return offset;
    if ((uint64_t)offset < XBOX_CONTIG_SIZE)
        return XBOX_CONTIG_BASE + offset;
    return offset;                         /* nothing better to offer */
}

static int surface_write_refused(uint32_t base, uint32_t bytes, const char *what)
{
    static int said;

    if (!surface_hits_image(base, bytes))
        return 0;
    if (!said) {
        said = 1;
        fprintf(stderr,
                "  [GPU] REFUSING to %s surface 0x%08X..0x%08X: that overlaps "
                "the loaded image (0x%08X..0x%08X).\n"
                "  [GPU]   SET_SURFACE_COLOR_OFFSET is a DMA-object offset, not "
                "a guest VA, and this executor treats it as one. Writing here "
                "would destroy the title's own code and globals.\n",
                what, base, base + bytes, g_xbox_image_lo, g_xbox_image_hi);
        fflush(stderr);
    }
    return 1;
}

/* NV097 methods this executor acts on. */
#define NV097_SET_SURFACE_CLIP_HORIZONTAL 0x0200
#define NV097_SET_SURFACE_CLIP_VERTICAL   0x0204
#define NV097_SET_SURFACE_FORMAT          0x0208
#define NV097_SET_SURFACE_PITCH           0x020C
#define NV097_SET_SURFACE_COLOR_OFFSET    0x0210
#define NV097_SET_COLOR_MASK              0x0358
#define NV097_SET_BLEND_ENABLE            0x0304
#define NV097_SET_BLEND_FUNC_SFACTOR      0x0344
#define NV097_SET_BLEND_FUNC_DFACTOR      0x0348
#define NV097_SET_BLEND_COLOR              0x034C
#define NV097_SET_BLEND_EQUATION           0x0350
#define NV097_BLEND_FUNC_ADD               0x8006
#define NV097_BLEND_CONSTANT_ALPHA         0x8003
#define NV097_BLEND_ZERO                  0x0000
#define NV097_BLEND_ONE                   0x0001
#define NV097_BLEND_SRC_ALPHA             0x0302
#define NV097_BLEND_ONE_MINUS_SRC_ALPHA   0x0303
#define NV097_SET_COLOR_CLEAR_VALUE       0x1D90
#define NV097_CLEAR_SURFACE               0x1D94
#define NV097_SET_CLEAR_RECT_HORIZONTAL   0x1D98
#define NV097_SET_CLEAR_RECT_VERTICAL     0x1D9C
#define NV097_SET_VERTEX_DATA_ARRAY_OFFSET 0x1720   /* +i*4, 16 attributes */
#define NV097_SET_VERTEX_DATA_ARRAY_FORMAT 0x1760   /* +i*4 */
#define NV097_SET_BEGIN_END               0x17FC
#define NV097_SET_TEXTURE_OFFSET          0x1B00   /* +i*0x40 */
#define NV097_SET_TEXTURE_FORMAT          0x1B04
#define NV097_SET_TEXTURE_ADDRESS         0x1B08
#define NV097_SET_TEXTURE_CONTROL1        0x1B10
#define NV097_SET_TEXTURE_IMAGE_RECT      0x1B1C
/* The buffer flip. A title double-buffers by telling the GPU which buffer
 * the CRTC reads and which it draws into, advancing the write index and
 * then stalling until the flip has happened. Ignoring these means the
 * stall never clears: Half-Life 2's loader submits its initialisation,
 * asks for a flip, and waits for it in a loop that makes no kernel calls
 * and burns no dispatch, which reads as a hang with no cause.
 *
 * ponytail: the flip completes the moment it is asked for, because there is
 * no scanout to be in the middle of. That makes every frame land instantly
 * and a title that paces itself on the flip runs as fast as it can draw.
 * Pacing wants the vblank clock in the kernel, not a sleep in here. */
#define NV097_SET_FLIP_READ               0x0120
#define NV097_SET_FLIP_WRITE              0x0124
#define NV097_SET_FLIP_MODULO             0x0128
#define NV097_FLIP_INCREMENT_WRITE        0x012C
#define NV097_FLIP_STALL                  0x0130
#define NV097_ARRAY_ELEMENT16             0x1800
/* Draw a run of vertices straight out of the arrays, with no index list:
 * bits 0..23 are the first vertex, bits 24..31 the count minus one. It may
 * appear several times inside one BEGIN_END to draw a longer run. */
#define NV097_DRAW_ARRAYS                 0x1810
#define NV097_INLINE_ARRAY                0x1818
/* Immediate-mode vertices. SET_VERTEX3F/4F carry the position, and writing
 * its last component completes a vertex using whatever the SET_VERTEX_DATA*
 * registers currently hold for the other attributes. This is how Half-Life
 * 2's Xbox loader and the game's own 2D drawing submit every quad -- neither
 * uses INLINE_ARRAY -- so without these the executor saw SET_BEGIN_END pairs
 * with nothing attached and reported `draws 0` while a million and a half
 * textured quads a minute went past it. */
#define NV097_SET_VERTEX3F                0x1500   /* +0..0x08, 3 floats */
#define NV097_SET_VERTEX4F                0x1518   /* +0..0x0C, 4 floats */
#define NV097_SET_VERTEX_DATA2F_M         0x1880   /* + attr*8,  2 floats */
#define NV097_SET_VERTEX_DATA4F_M         0x1A00   /* + attr*16, 4 floats */
#define NV097_SET_VERTEX_DATA4UB          0x1940   /* + attr*4,  D3DCOLOR */

/* One immediate vertex, as this file packs it for the shared draw path:
 * position float4, diffuse D3DCOLOR, texcoord0 float2. */
#define IMM_VERTEX_DWORDS 7

#define NV097_CLEAR_COLOR_MASK            0xF0   /* R,G,B,A bits */

/* One vertex attribute stream, as the title describes it. Attribute 0 is
 * position; the rest are colours, texture coordinates and so on. */
typedef struct {
    uint32_t offset;      /* guest address of element 0 */
    uint32_t type;        /* NV097 data type nibble */
    uint32_t size;        /* components per element */
    uint32_t stride;      /* bytes between elements */
} VertexAttr;

#define NV_VERTEX_ATTRS 16
#define NV_MAX_INDICES  4096
#define NV_MAX_INLINE   4096            /* dwords of INLINE_ARRAY per batch */

/* Per-stage texture state decoded from the title's commands. */
typedef struct {
    uint32_t offset;                    /* guest address of texel (0,0)  */
    uint32_t width, height;             /* from IMAGE_RECT               */
    uint32_t pitch;                     /* bytes per row, from CONTROL1  */
    uint32_t color;                     /* NV097 colour-format code      */
    uint32_t addr_u, addr_v;            /* wrap mode per axis            */
    uint32_t control, format_word, filter;
    int      valid;
} Texture;

static struct {
    VertexAttr attr[NV_VERTEX_ATTRS];
    uint32_t   prim;                    /* SET_BEGIN_END parameter, 0 = ended */
    uint16_t   idx[NV_MAX_INDICES];
    uint32_t   idx_count;
    /* INLINE_ARRAY payload: vertices written straight into the pushbuffer
     * instead of into a buffer the title points at. Same vertex format, a
     * different place to read them from. */
    uint32_t   inline_buf[NV_MAX_INLINE];
    uint32_t   inline_count;
    /* Current values of the immediate-mode attributes, and how many complete
     * vertices they have produced in this batch. */
    float      imm_pos[4];
    uint32_t   imm_diffuse;
    float      imm_tex[2];
    uint32_t   imm_count;
    int        inline_active;
    uint32_t   draws, verts, nonzero_draws;
    float      min_x, max_x, min_y, max_y;
    uint32_t color_offset, color_base, pitch, format;
    uint32_t zeta_handle, zeta_offset, zeta_pitch, clear_zeta;
    uint32_t depth_func, depth_enabled, depth_write, depth_clamp;
    uint32_t alpha_func, alpha_ref, alpha_enabled, shade_mode;
    float depth_min, depth_max;
    unsigned depth_range_written, zeta_clears;
    uint64_t zeta_passed, zeta_rejected, zeta_written;
    /* The surface the last batch actually drew into. A double-buffered title
     * has already pointed color_offset at the next buffer and cleared it by
     * the time the flip arrives, so dumping the current one dumps the frame
     * that has not been drawn yet -- which is how a correctly rendered
     * sequence came out as 12 black BMPs. */
    uint32_t drawn_offset, drawn_pitch;
    uint64_t pixels;
    uint32_t pixel_max;   /* brightest value any pixel write carried */
    uint32_t clip_x, clip_w, clip_y, clip_h;
    uint32_t clear_color;
    uint32_t clear_x0, clear_x1, clear_y0, clear_y1;
    uint32_t clear_rect_valid;
    uint32_t blend_enable, blend_sfactor, blend_dfactor;
    uint32_t blend_color, blend_equation;
    int blend_constant_alpha;
    uint32_t color_write_disabled;
    uint32_t clears, unhandled_total;
    uint32_t flip_read, flip_write, flip_modulo, flips;
    uint32_t tris_drawn, tris_skipped_offscreen, batches_untransformed;
    uint32_t batches_normalized;
    uint32_t transform_mode, transform_mode_known, skin_mode;
    uint32_t composite_written, viewport_written;
    float composite[16], viewport_offset[4];
    Nv2aVertexProgram vertex_program;
    /* Why a batch came out flat. "Untextured" has two causes that look
     * identical on screen and want opposite fixes: the batch carried no
     * texture coordinates, or it did and the stage was not usable. */
    uint32_t batches_textured, batches_no_uv, batches_no_tex;
    Texture  tex;
    Texture extra_tex[3];
    Nv2aCombiner combiner;
    unsigned combiner_ready, sample_mask;
} s_gpu;

static Texture *texture_stage(unsigned stage)
{
    return stage ? &s_gpu.extra_tex[stage-1] : &s_gpu.tex;
}

/* Unhandled methods, ranked. The interesting output is not that something was
 * skipped but which things dominate, because that is the order to implement
 * them in. */
#define PB_EXEC_MAX_UNHANDLED 2048
typedef struct { uint32_t method, count, last_param; } PbUnhandled;
static PbUnhandled s_unhandled[PB_EXEC_MAX_UNHANDLED];
static int s_unhandled_count;

/* Raw per-stage registers retained for opt-in diagnostic reports. */
#define NV_TEX_FIRST 0x1B00
#define NV_TEX_LAST  0x1BFC
static uint32_t s_tex_reg[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];
static uint8_t  s_tex_set[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];

/* Formats whose dimensions come from the format word and whose coordinates
 * arrive normalised, rather than from a pitch and SET_TEXTURE_IMAGE_RECT with
 * coordinates in texels. Swizzled and block-compressed are both in this group,
 * and every place that used to test only for swizzled needs the pair. */
static int tex_size_from_format(uint32_t fmt)
{
    return d3d8_format_is_swizzled(fmt) || d3d8_format_dxt_block_bytes(fmt);
}

static void record_tex_reg(uint32_t method, uint32_t param)
{
    s_tex_reg[(method - NV_TEX_FIRST) / 4] = param;
    s_tex_set[(method - NV_TEX_FIRST) / 4] = 1;
    /* A pitch is a linear texture's property. A swizzled one has no rows and
     * so no pitch, and requiring one here refused every swizzled texture --
     * which is nearly all of them, since swizzled is the Xbox default. That
     * left the title's own textures unsampled and every textured quad drawn in
     * flat vertex colour. */
    s_gpu.tex.valid = (s_gpu.tex.control & 0x40000000) && s_gpu.tex.offset && s_gpu.tex.width && s_gpu.tex.height
                   && (tex_size_from_format(s_gpu.tex.color)
                       || s_gpu.tex.pitch);
}

/* Each stage owns its format, pitch, dimensions, enable and coordinates. */
static void update_texture_stage(uint32_t method, uint32_t value)
{
    unsigned stage=(method-0x1b00)/64, off=(method-0x1b00)%64;
    Texture *t=texture_stage(stage);
    switch(off) {
    case 0:t->offset=dma_resolve(value);break;
    case 4:
        t->format_word=value;
        t->color=(value>>8)&255;
        if(tex_size_from_format(t->color)) {t->width=1u<<((value>>20)&15);t->height=1u<<((value>>24)&15);}
        break;
    case 8:t->addr_u=value&15;t->addr_v=(value>>8)&15;break;
    case 12:t->control=value;break;
    case 16:t->pitch=value>>16;break;
    case 20:t->filter=value;break;
    case 28:t->width=value>>16;t->height=value&65535;break;
    }
    record_tex_reg(method,value);
    t->valid=(t->control&0x40000000) && t->offset && t->width && t->height
        && (tex_size_from_format(t->color) || t->pitch);
}

/* Every distinct texture a batch was drawn with, and how many batches used it.
 *
 * The per-draw verbose print shows the first few draws of the first frame,
 * which is enough to see that texturing works at all and not enough to answer
 * "is a font page ever bound". This is the same shape as the unhandled-method
 * table below it: a small set, ranked, printed with the rest of the report. */
#define PB_EXEC_MAX_TEXTURES 64
typedef struct {
    uint32_t offset, color, width, height, batches;
} PbTexUse;
static PbTexUse s_tex_use[PB_EXEC_MAX_TEXTURES];
static int s_tex_use_count;

/* Defined below, next to the sampler it goes through. */
static void dump_texture_bmp(uint32_t seq);

static void note_texture_use(void)
{
    int i;

    if (!s_gpu.tex.valid)
        return;
    for (i = 0; i < s_tex_use_count; i++) {
        if (s_tex_use[i].offset == s_gpu.tex.offset
         && s_tex_use[i].color  == s_gpu.tex.color) {
            s_tex_use[i].batches++;
            return;
        }
    }
    if (s_tex_use_count < PB_EXEC_MAX_TEXTURES) {
        s_tex_use[s_tex_use_count].offset  = s_gpu.tex.offset;
        s_tex_use[s_tex_use_count].color   = s_gpu.tex.color;
        s_tex_use[s_tex_use_count].width   = s_gpu.tex.width;
        s_tex_use[s_tex_use_count].height  = s_gpu.tex.height;
        s_tex_use[s_tex_use_count].batches = 1;
        s_tex_use_count++;
        dump_texture_bmp((uint32_t)s_tex_use_count - 1);
    }
}

static void note_unhandled(uint32_t method, uint32_t param)
{
    int i;

    s_gpu.unhandled_total++;
    for (i = 0; i < s_unhandled_count; i++) {
        if (s_unhandled[i].method == method) {
            s_unhandled[i].count++;
            s_unhandled[i].last_param = param;
            return;
        }
    }
    if (s_unhandled_count < PB_EXEC_MAX_UNHANDLED) {
        s_unhandled[s_unhandled_count].method = method;
        s_unhandled[s_unhandled_count].count = 1;
        s_unhandled[s_unhandled_count].last_param = param;
        s_unhandled_count++;
    }
}

/* Read attribute `a` of vertex `index` as floats. Only the float and the
 * normalised-byte types appear in practice; anything else returns 0 so a
 * caller sees a degenerate vertex rather than reading past the array. */
static int fetch_attr(const VertexAttr *a, uint32_t index, float out[4])
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t i;

    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (!a->size || !a->stride)
        return 0;
    if (s_gpu.inline_active) {
        /* The batch arrived as INLINE_ARRAY, so `offset` is a byte offset into
         * the buffered payload rather than a guest address -- and 0 is a legal
         * one there, which is why the offset test is on the other side of this
         * branch. */
        size_t at = (size_t)a->offset + (size_t)index * a->stride;
        if (at + 4 > (size_t)s_gpu.inline_count * 4)
            return 0;
        p = (const uint8_t *)s_gpu.inline_buf + at;
    } else {
        if (!a->offset)
            return 0;
        p = mem + a->offset + (size_t)index * a->stride;
    }

    switch (a->type) {
    case 0:                                  /* D3DCOLOR */
        /* A DWORD 0xAARRGGBB, so little-endian bytes are B,G,R,A -- not the
         * component order of every other format here. Returned as R,G,B,A so
         * callers need not know which format the title chose. */
        out[0] = (float)p[2] / 255.0f;
        out[1] = (float)p[1] / 255.0f;
        out[2] = (float)p[0] / 255.0f;
        out[3] = (float)p[3] / 255.0f;
        return 1;
    case 2:                                  /* float */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const float *)p)[i];
        return 1;
    case 4:                                  /* unsigned byte, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)p[i] / 255.0f;
        return 1;
    default:
        return 0;
    }
}

static uint32_t surface_bpp(void)
{
    /* The pitch and the clip width together give the pixel size, which is more
     * reliable than decoding the format field: the format's colour code is
     * only meaningful alongside a type the title also sets, while the pitch is
     * always exactly how many bytes a row occupies. */
    if (!s_gpu.clip_w)
        return 0;
    return s_gpu.pitch / s_gpu.clip_w;
}


/* Write the current surface out as a 24-bit BMP.
 *
 * A framebuffer window needs someone watching it. A file does not, which makes
 * this the only way to check what a title actually rendered on a machine you
 * are not sitting at -- and the only way to put a picture in a bug report.
 *
 * ponytail: bottom-up 24bpp BMP, no palette, no compression. That is the one
 * format every viewer reads and it is 30 lines; PNG would need a dependency.
 */
static void dump_surface_bmp(void)
{
    const char *prefix = getenv("RECOMP_FB_DUMP");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    static int seq;
    char path[512];
    uint32_t w = s_gpu.clip_w, h = s_gpu.clip_h, y, x;
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    FILE *f;

    if (!prefix || !w || !h || (bpp != 2 && bpp != 4) || !s_gpu.color_offset)
        return;

    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%03d.bmp", prefix, seq++);
    f = fopen(path, "wb");
    if (!f)
        return;

    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    /* BMP rows run bottom-up. */
    for (y = h; y-- > 0; ) {
        const uint8_t *row = mem + dma_resolve(s_gpu.drawn_offset
                                                ? s_gpu.drawn_offset
                                                : s_gpu.color_offset)
                           + (size_t)(s_gpu.clip_y + y) * s_gpu.pitch;
        for (x = 0; x < w; x++) {
            uint8_t bgr[3];
            if (bpp == 4) {
                uint32_t v = ((const uint32_t *)row)[s_gpu.clip_x + x];
                bgr[0] = (uint8_t)(v);
                bgr[1] = (uint8_t)(v >> 8);
                bgr[2] = (uint8_t)(v >> 16);
            } else {
                uint16_t v = ((const uint16_t *)row)[s_gpu.clip_x + x];
                bgr[0] = (uint8_t)(( v        & 0x1F) << 3);
                bgr[1] = (uint8_t)(((v >>  5) & 0x3F) << 2);
                bgr[2] = (uint8_t)(((v >> 11) & 0x1F) << 3);
            }
            fwrite(bgr, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    if (seq == 1)
        fprintf(stderr, "  [GPU] framebuffer dump: %s (%ux%u from 0x%08X %ubpp)\n",
                path, w, h, s_gpu.color_offset, bpp);
}

/* Defined below, next to the rest of the rasteriser; the clear path uses it
 * for RECOMP_RASTER_TEST. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[4][3][2], const float reciprocal_w[3], const float depth[3],
                            uint8_t *zeta, const float colors[3][4]);

static int projective_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *option = getenv("RECOMP_NV2A_PROJECTIVE");
        enabled = option && strcmp(option, "1") == 0;
    }
    return enabled;
}

static uint8_t *zeta_surface(uint32_t x_end, uint32_t y_end)
{
    uintptr_t memory = (uintptr_t)xbox_GetMemoryOffset();
    const uint32_t *ramin = (const uint32_t *)(memory + 0xFD700000u);
    uint32_t ramht = *(volatile uint32_t *)(memory + 0xFD002210u);
    uint32_t channel = *(volatile uint32_t *)(memory + 0xFD003204u) & 31u;
    uint32_t instance, physical;
    if ((s_gpu.format & 0xff0u) != 0x120u || !x_end || !y_end ||
        (s_gpu.zeta_pitch & 3u) || (uint64_t)x_end * 4 > s_gpu.zeta_pitch ||
        !nv2a_dma_instance(ramin, 0x100000, ramht, s_gpu.zeta_handle, channel, &instance) ||
        !nv2a_dma_direct_span(ramin + instance / 4, s_gpu.zeta_offset,
            (uint64_t)(y_end - 1) * s_gpu.zeta_pitch + (uint64_t)x_end * 4,
            xbox_ContiguousAllocatedBytes(), &physical)) {
        static unsigned reports;
        if (reports++ < 4)
            fprintf(stderr, "[ZETA] unresolved pitched span fmt=%x handle=%x offset=%x pitch=%u\n",
                    s_gpu.format, s_gpu.zeta_handle, s_gpu.zeta_offset, s_gpu.zeta_pitch);
        return NULL;
    }
    static unsigned resolved;
    if (!resolved++)
        fprintf(stderr, "[ZETA] resolved handle=%x physical=%x pitch=%u verified_extent=%ux%u\n",
                s_gpu.zeta_handle, physical, s_gpu.zeta_pitch, x_end, y_end);
    return (uint8_t *)(memory + XBOX_CONTIG_BASE + physical);
}

static int fragment_compare(uint32_t func, uint32_t depth, uint32_t stored)
{
    switch (func) {
    case 0x0200: return 0;
    case 0x0201: return depth < stored;
    case 0x0202: return depth == stored;
    case 0x0203: return depth <= stored;
    case 0x0204: return depth > stored;
    case 0x0205: return depth != stored;
    case 0x0206: return depth >= stored;
    case 0x0207: return 1;
    default: return 0;
    }
}

static void clear_surface(uint32_t param)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    uint32_t y, x, x0, x1, y0, y1;

    if (!s_gpu.clip_w || !s_gpu.clip_h)
        return;

    /* CLEAR_RECT stores inclusive endpoints. Intersect it with the active
     * surface clip, just as the hardware does. Older traces may reach a clear
     * before both rectangle registers have been written, in which case the
     * clip remains the only trustworthy extent. */
    x0 = s_gpu.clip_x;
    x1 = s_gpu.clip_x + s_gpu.clip_w - 1;
    y0 = s_gpu.clip_y;
    y1 = s_gpu.clip_y + s_gpu.clip_h - 1;
    if (s_gpu.clear_rect_valid == 3) {
        if (s_gpu.clear_x0 > x0) x0 = s_gpu.clear_x0;
        if (s_gpu.clear_x1 < x1) x1 = s_gpu.clear_x1;
        if (s_gpu.clear_y0 > y0) y0 = s_gpu.clear_y0;
        if (s_gpu.clear_y1 < y1) y1 = s_gpu.clear_y1;
    }
    if (x0 > x1 || y0 > y1)
        return;
    if ((param & 3u) && projective_enabled()) {
        uint8_t *zeta = zeta_surface(x1 + 1, y1 + 1);
        uint32_t mask = ((param & 1u) ? 0xffffff00u : 0) |
                        ((param & 2u) ? 0xffu : 0);
        if (zeta) {
            ++s_gpu.zeta_clears;
            for (y = y0; y <= y1; ++y) {
                uint32_t *row = (uint32_t *)(zeta + (size_t)y * s_gpu.zeta_pitch);
                for (x = x0; x <= x1; ++x)
                    row[x] = (row[x] & ~mask) | (s_gpu.clear_zeta & mask);
            }
        }
    }
    if (!(param & NV097_CLEAR_COLOR_MASK) ||
        !s_gpu.color_offset || !s_gpu.pitch || bpp == 0)
        return;
    {
        uint32_t base = dma_resolve(s_gpu.color_offset);
        if (surface_write_refused(base,
                                  (y1 + 1) * s_gpu.pitch,
                                  "clear"))
            return;
        s_gpu.color_base = base;
    }

    for (y = y0; y <= y1; y++) {
        uint8_t *row = mem + s_gpu.color_base
                     + (size_t)y * s_gpu.pitch;
        if (bpp == 4) {
            uint32_t *p = (uint32_t *)row + x0;
            for (x = 0; x <= x1 - x0; x++)
                p[x] = s_gpu.clear_color;
        } else if (bpp == 2) {
            /* The clear value is always given as A8R8G8B8; a 16-bit surface
             * takes the same colour reduced to 5:6:5. */
            uint16_t v = (uint16_t)(((s_gpu.clear_color >> 8) & 0xF800)
                                  | ((s_gpu.clear_color >> 5) & 0x07E0)
                                  | ((s_gpu.clear_color >> 3) & 0x001F));
            uint16_t *p = (uint16_t *)row + x0;
            for (x = 0; x <= x1 - x0; x++)
                p[x] = v;
        }
    }
    s_gpu.clears++;
    /* Progress markers, interleaved with everything else in the log. The
     * summary says drawing stopped; only a marker next to the surrounding
     * activity says what the title was doing when it stopped. */
    if ((s_gpu.clears % 100) == 0)
        fprintf(stderr, "  [GPU] clear #%u\n", s_gpu.clears);
    /* Distinct clear colours actually used. "Cleared to black" and "the clear
     * never ran" look identical in the framebuffer, and only one of them is a
     * bug -- so record what was asked for, not just how often. */
    {
        static uint32_t seen[8];
        static int n;
        int i;
        for (i = 0; i < n; i++)
            if (seen[i] == s_gpu.clear_color) break;
        if (i == n && n < 8) {
            seen[n++] = s_gpu.clear_color;
            fprintf(stderr, "  [GPU] clear colour 0x%08X -> surface 0x%08X"
                            " (%ubpp)\n",
                    s_gpu.clear_color, s_gpu.color_offset, surface_bpp());
        }
    }

    /* Prove the pixel path end to end, independent of whether the title has
     * given us any geometry yet.
     *
     * "Nothing on screen" has three very different causes -- the surface
     * address or pitch is wrong, the rasteriser is broken, or the title's
     * vertex buffers are empty -- and they are indistinguishable from a black
     * window. RECOMP_RASTER_TEST draws one known triangle into the surface
     * just cleared, so a visible triangle rules out the first two and leaves
     * only the third. On Wreckless it is the third: attribute 0 decodes
     * correctly (float, size 2, stride 16) and the buffer it points at stays
     * zero.
     *
     * ponytail: bring-up aid, not a feature. It costs one branch per clear. */
    if (getenv("RECOMP_RASTER_TEST")) {
        static int announced;
        /* Every clear, not once: the title clears each frame and double-buffers,
         * so a triangle drawn a single time is erased before anyone sees it. */
        if (s_gpu.clip_w && s_gpu.clip_h) {
            float a[2], b[2], c[2];
            a[0] = s_gpu.clip_w * 0.5f; a[1] = s_gpu.clip_h * 0.15f;
            b[0] = s_gpu.clip_w * 0.85f; b[1] = s_gpu.clip_h * 0.85f;
            c[0] = s_gpu.clip_w * 0.15f; c[1] = s_gpu.clip_h * 0.85f;
            raster_triangle(a, b, c, 0xFFFF00FFu, NULL, NULL, NULL, NULL, NULL);  /* magenta: never a clear colour */
            if (announced++ == 0)
            fprintf(stderr, "  [GPU] raster self-test: triangle (%.0f,%.0f)"
                            " (%.0f,%.0f) (%.0f,%.0f) into 0x%08X %ubpp\n",
                    a[0], a[1], b[0], b[1], c[0], c[1],
                    s_gpu.color_offset, surface_bpp());
        }
    }

    /* Show the surface actually being drawn into. A title that double-buffers
     * renders into the back buffer, so following AvSetDisplayMode's address
     * would show the one nothing is writing. */
    /* The window has to read where the pixels actually are, which is the
     * resolved address rather than the DMA-object offset. */
    /* Before the first draw, a clear is the only trustworthy surface. Once
     * geometry has landed, do not let a later clear of the next backbuffer
     * steal scanout from the completed frame. raster_batch() and FLIP_STALL
     * move the window to drawn_offset instead. */
    if (!s_gpu.drawn_offset)
        xbox_FramebufferWindowSet(dma_resolve(s_gpu.color_offset), s_gpu.pitch);

    /* And open the window, rather than waiting for AvSetDisplayMode to do it.
     *
     * That was the only caller, so a title which draws before setting a display
     * mode -- or never sets one at all -- got no window however much it
     * rendered. The Xbox Dashboard clears a 1280x960 surface at 0x00088000 on
     * its first frame and had not called AvSetDisplayMode by then, so
     * RECOMP_FB_WINDOW=1 was set, the executor knew the address and the pitch,
     * and nothing appeared.
     *
     * Here is the better trigger anyway: this runs when a surface address is
     * known to be real, because a clear just used it. Idempotent and gated on
     * RECOMP_FB_WINDOW, so the cost is one interlocked compare per clear. */
    xbox_FramebufferWindowStart();
}


/* ── Rasteriser ──────────────────────────────────────────────────────────
 *
 * Fills triangles straight into the guest framebuffer, the same memory
 * clear_surface() writes and the framebuffer window already shows. That is the
 * whole reason it is done on the CPU rather than through D3D: nothing new has
 * to be plumbed for the result to be visible.
 *
 * ponytail: flat-shaded, no depth buffer, no texturing, no perspective
 * correction, and only batches whose attribute 0 is already in screen space.
 * A title running a vertex program hands over object-space positions that mean
 * nothing without executing the program, so those batches are counted and
 * skipped rather than drawn somewhere wrong. Upgrade path is the D3D11
 * translator in src/nv2a/nv2a_pgraph_d3d11.c once vertex programs are
 * translated; this exists to get the first geometry on screen for every title,
 * which in practice is UI, HUD and 2D overlays -- all pre-transformed.
 */

/* One texel, in the title's own format.
 *
 * The codes are the NV097 colour field, which is the Xbox D3DFMT_ enum --
 * src/d3d/d3d8_xbox.h is the table, and it is the table to check against
 * rather than recollection: 0x1E is LIN_X8R8G8B8 and not, as this first read
 * it, a byte-reversed BGRA. Getting that one wrong turned an opaque black
 * render target into a screen of pure blue, which is the kind of wrong that
 * looks like content.
 *
 * Only the linear (LIN_) formats are read. A swizzled texture stores its
 * texels in Morton order rather than in rows, so reading one as if it had a
 * pitch does not give a slightly wrong colour, it gives a different image --
 * and inventing that image is exactly what this is not for. An unsupported
 * format samples nothing and the caller keeps the vertex colour, which is
 * visibly wrong rather than quietly wrong.
 *
 * ponytail: nearest texel, no filtering, whatever SET_TEXTURE_FILTER asked
 * for. Bilinear when a title's output actually depends on it.
 */
/* Off the edge of the texture, the way the title asked for.
 *
 * Refusing to sample instead is not neutral: it hands the caller back the
 * vertex colour, so a pass whose coordinates reach the last texel by half a
 * texel gets a bright line down the edge of the screen. The dashboard's
 * resolve does exactly that -- its last column and last row, 1119 pixels of
 * white on a black frame, from a rounding step at the boundary.
 */
static uint32_t wrap_coord(uint32_t c, uint32_t size, uint32_t mode)
{
    if (!size)
        return 0;
    if (mode == 1)                         /* wrap */
        return c % size;
    return c >= size ? size - 1 : c;       /* clamp, and everything else */
}

static uint32_t expand(uint32_t v, uint32_t bits)
{
    return d3d8_expand_channel(v, bits);
}

/* The linear format that decodes the same texels as a swizzled one.
 *
 * Swizzling changes where a texel lives, not what it says: A8R8G8B8 (0x06) and
 * LIN_A8R8G8B8 (0x12) are the same four bytes in the same order. So the whole
 * difference is the address calculation, and one of those lets every format
 * below serve both. Pairs read off the table in d3d8_xbox.h rather than
 * recalled -- the comment above this one is about getting exactly that wrong. */
static uint32_t linear_twin(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: return 0x13;                /* L8        -> LIN_L8        */
    case 0x02: return 0x10;                /* A1R5G5B5  -> LIN_A1R5G5B5  */
    case 0x03: return 0x1C;                /* X1R5G5B5  -> LIN_X1R5G5B5  */
    case 0x04: return 0x1D;                /* A4R4G4B4  -> LIN_A4R4G4B4  */
    case 0x05: return 0x11;                /* R5G6B5    -> LIN_R5G6B5    */
    case 0x06: return 0x12;                /* A8R8G8B8  -> LIN_A8R8G8B8  */
    case 0x07: return 0x1E;                /* X8R8G8B8  -> LIN_X8R8G8B8  */
    case 0x19: return 0x1F;                /* A8        -> LIN_A8        */
    default:   return fmt;                 /* already linear, or unhandled */
    }
}

static int sample_texture_stage(const Texture *tex, uint32_t u, uint32_t v, uint32_t *argb)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t fmt;

    if (!tex->valid)
        return 0;
    u = wrap_coord(u, tex->width,  tex->addr_u);
    v = wrap_coord(v, tex->height, tex->addr_v);

    fmt = tex->color;
    if (d3d8_format_dxt_block_bytes(fmt))
        return d3d8_dxt_decode_texel(mem + tex->offset, fmt, u, v,
                                     tex->width, argb);
    if (d3d8_format_is_swizzled(fmt)) {
        /* Morton order: a texel's index is interleaved from x and y instead of
         * v*pitch + u, so index from the base of the image. The switch below
         * casts to each format's own width, which makes that index a texel
         * index for every one of them. */
        fmt = linear_twin(fmt);
        p = mem + tex->offset;
        u = swizzle_offset(u, v, tex->width, tex->height);
    } else {
        p = mem + tex->offset + (size_t)v * tex->pitch;
    }

    switch (fmt) {

    case 0x1B: /* Linear AY8: the byte is replicated into all four channels. */
        *argb = nv2a_rc_ay8(p[u]);
        return 1;

    /* 32-bit, alpha-red-green-blue in the dword. */
    case 0x12:                                      /* LIN_A8R8G8B8 */
        *argb = ((const uint32_t *)p)[u];
        return 1;
    case 0x1E:                                      /* LIN_X8R8G8B8 */
        *argb = ((const uint32_t *)p)[u] | 0xFF000000u;
        return 1;

    /* 32-bit, other channel orders. The name gives the byte order from the
     * top of the dword down, so each is a permutation of the same four. */
    case 0x3F: {                                    /* LIN_A8B8G8R8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = (t & 0xFF00FF00u) | ((t & 0xFF) << 16) | ((t >> 16) & 0xFF);
        return 1;
    }
    case 0x40: {                                    /* LIN_B8G8R8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24)                 /* A, from the bottom */
              | (((t >>  8) & 0xFFu) << 16)         /* R */
              | (((t >> 16) & 0xFFu) <<  8)         /* G */
              |  ((t >> 24) & 0xFFu);               /* B, from the top */
        return 1;
    }
    case 0x41: {                                    /* LIN_R8G8B8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24) | (t >> 8);
        return 1;
    }

    /* 16-bit. */
    case 0x10: {                                    /* LIN_A1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = ((t & 0x8000u) ? 0xFF000000u : 0u)
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1C: {                                    /* LIN_X1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x11: {                                    /* LIN_R5G6B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 11) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x3F, 6) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1D: {                                    /* LIN_A4R4G4B4 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = (expand((t >> 12) & 0x0F, 4) << 24)
              | (expand((t >>  8) & 0x0F, 4) << 16)
              | (expand((t >>  4) & 0x0F, 4) <<  8)
              |  expand( t        & 0x0F, 4);
        return 1;
    }

    /* 8-bit. */
    case 0x13: {                                    /* LIN_L8 */
        uint32_t t = p[u];
        *argb = 0xFF000000u | (t << 16) | (t << 8) | t;
        return 1;
    }
    case 0x1F:                                      /* LIN_A8 */
        *argb = ((uint32_t)p[u] << 24) | 0x00FFFFFFu;
        return 1;

    default:
        return 0;
    }
}

static int sample_projective_texture(const Texture *tex, float u, float v, uint32_t *argb)
{
    if (!isfinite(u) || !isfinite(v)) return 0;
    return sample_texture_stage(tex, nv2a_address_texel(u, tex->width, tex->addr_u),
                                nv2a_address_texel(v, tex->height, tex->addr_v), argb);
}

typedef struct ProjectiveTextureFilter {
    Nv2aBc1Filter sampler;
    float u_gradient[2], v_gradient[2];
    float lod_bias;
} ProjectiveTextureFilter;

static uint64_t s_filtered_samples, s_filtered_mips;
static Nv2aBc1Cache s_bc1_cache;

static int render_cache_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("RECOMP_NV2A_RENDER_CACHE");
        enabled = value && strcmp(value, "1") == 0;
    }
    return enabled;
}

static void prepare_projective_filter(ProjectiveTextureFilter *out, const Texture *tex,
                                      const float uv[3][2], const float weights[2][3])
{
    uint32_t levels = (tex->format_word >> 16) & 15;
    uint32_t available = xbox_ContiguousAllocatedBytes();
    static unsigned diagnostic;
    if (tex->color == 0x0c && diagnostic++ < 8)
        fprintf(stderr, "[BC1-PREP] valid=%d format=%08x filter=%08x modes=%u,%u addr=%08x extent=%ux%u available=%x levels=%u\n",
                tex->valid, tex->format_word, tex->filter, tex->addr_u, tex->addr_v,
                tex->offset, tex->width, tex->height, available, levels);
    if (!tex->valid || tex->color != 0x0c ||
        (tex->format_word & 0xf4) != 0x20 ||
        (tex->filter & 0x0fff0000) != 0x02060000 ||
        tex->addr_u < 1 || tex->addr_u > 3 || tex->addr_v < 1 || tex->addr_v > 3 ||
        tex->offset < XBOX_CONTIG_BASE) return;
    uint32_t offset = tex->offset - XBOX_CONTIG_BASE;
    if (offset >= available ||
        !nv2a_bc1_mips(out->sampler.levels, levels, tex->width, tex->height, available - offset))
        return;
    unsigned last = (tex->control >> 6) & 0xfff;
    unsigned first = (tex->control >> 18) & 0xfff;
    out->sampler.last = last < levels - 1 ? last : levels - 1;
    out->sampler.first = first < out->sampler.last ? first : out->sampler.last;
    out->lod_bias = nv2a_bc1_lod_bias(tex->filter);
    out->sampler.address_u = tex->addr_u;
    out->sampler.address_v = tex->addr_v;
    out->sampler.base = (const uint8_t *)xbox_GetMemoryOffset() + tex->offset;
    out->sampler.cache = render_cache_enabled() ? &s_bc1_cache : NULL;
    for (unsigned axis = 0; axis < 2; ++axis) {
        for (unsigned i = 0; i < 3; ++i) {
            out->u_gradient[axis] += weights[axis][i] * uv[i][0];
            out->v_gradient[axis] += weights[axis][i] * uv[i][1];
        }
    }
}

static int sample_projective_filter(const ProjectiveTextureFilter *filter,
                                     const float w_gradient[2], float divisor,
                                     float u, float v, uint32_t *argb)
{
    if (!isfinite(u) || !isfinite(v)) return 0;
    float rho2 = 0;
    for (unsigned axis = 0; axis < 2; ++axis) {
        float du = (filter->u_gradient[axis] - u * w_gradient[axis]) / divisor;
        float dv = (filter->v_gradient[axis] - v * w_gradient[axis]) / divisor;
        rho2 = fmaxf(rho2, du * du + dv * dv);
    }
    float lod = nv2a_bc1_biased_lod(rho2, filter->lod_bias);
    ++s_filtered_samples;
    if (lod > 0 && filter->sampler.last > 0) ++s_filtered_mips;
    *argb = nv2a_bc1_trilinear(&filter->sampler, u, v, lod);
    return 1;
}

static int sample_texture(uint32_t u,uint32_t v,uint32_t *argb)
{
    return sample_texture_stage(&s_gpu.tex,u,v,argb);
}

/* Write a bound texture out as a BMP, through the sampler rather than around it.
 *
 * "Which texture is this" is not answerable from an address and a format, and
 * it is the question behind most of the ones that matter -- is that a font
 * page or an icon atlas, did the swizzle decode, is the alpha inverted. Going
 * through sample_texture means the file shows exactly what the rasteriser
 * sees, so a decode bug appears here rather than only as a wrong-looking
 * triangle.
 *
 * ponytail: RGB only, alpha dropped. A glyph page is alpha and would come out
 * black, so alpha is composited onto mid-grey to stay legible; that is a
 * viewing choice, not a decode. One file per distinct texture, first use only.
 */
static void dump_texture_bmp(uint32_t seq)
{
    const char *prefix = getenv("RECOMP_TEX_DUMP");
    uint32_t w = s_gpu.tex.width, h = s_gpu.tex.height, x, y;
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    char path[512];
    FILE *f;

    if (!prefix || !w || !h || w > 4096 || h > 4096)
        return;
    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%02u_%08X_fmt%02X.bmp",
             prefix, seq, s_gpu.tex.offset, s_gpu.tex.color);
    f = fopen(path, "wb");
    if (!f)
        return;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint32_t argb = 0, a;
            uint8_t px[3];
            if (!sample_texture(x, h - 1 - y, &argb))
                argb = 0;
            a = (argb >> 24) & 0xFFu;
            /* over mid-grey, so an alpha-only page is visible either way */
            px[0] = (uint8_t)(((argb & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[1] = (uint8_t)((((argb >> 8) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[2] = (uint8_t)((((argb >> 16) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            fwrite(px, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    fprintf(stderr, "  [TEXDUMP] %s (%ux%u fmt 0x%02X)\n",
            path, w, h, s_gpu.tex.color);
    fflush(stderr);
}

/* The surface, resolved once per batch.
 *
 * dma_resolve consults the contiguous arena's high-water mark and
 * surface_hits_image walks the image range; both were being done per pixel
 * -- dma_resolve twice -- which cost more than the rasterisation they
 * guarded. Neither answer can change inside a batch, because the colour
 * offset arrives as a method and a method cannot arrive mid-triangle.
 *
 * This is not a micro-optimisation for its own sake: the loader's video
 * paces on frames actually presented, so the rasteriser's throughput is the
 * playback rate. */
static uint8_t *s_surface;          /* host address of surface row 0 */

static uint32_t modulate_argb(uint32_t a, uint32_t b)
{
    uint32_t aa = (a >> 24) & 0xFFu, ar = (a >> 16) & 0xFFu;
    uint32_t ag = (a >>  8) & 0xFFu, ab = a & 0xFFu;
    uint32_t ba = (b >> 24) & 0xFFu, br = (b >> 16) & 0xFFu;
    uint32_t bg = (b >>  8) & 0xFFu, bb = b & 0xFFu;

    return (((aa * ba + 127u) / 255u) << 24)
         | (((ar * br + 127u) / 255u) << 16)
         | (((ag * bg + 127u) / 255u) <<  8)
         |  ((ab * bb + 127u) / 255u);
}

static uint32_t blend_argb(uint32_t src, uint32_t dst)
{
    uint32_t sa = (src >> 24) & 0xFFu;
    uint32_t sf = 255u, df = 0u;

    if (!s_gpu.blend_enable)
        return src;

    /* The common Xbox UI path, including Third Age's loading spinner. Keep
     * ONE/ZERO as well so opaque passes remain exact when blending is toggled
     * without changing the factors. Unknown factors fall back to replace. */
    switch (s_gpu.blend_sfactor) {
    case NV097_BLEND_ZERO: sf = 0; break;
    case NV097_BLEND_ONE: sf = 255; break;
    case NV097_BLEND_SRC_ALPHA: sf = sa; break;
    case NV097_BLEND_ONE_MINUS_SRC_ALPHA: sf = 255u - sa; break;
    case NV097_BLEND_CONSTANT_ALPHA:
        if (!s_gpu.blend_constant_alpha || s_gpu.blend_equation != NV097_BLEND_FUNC_ADD) return src;
        sf = s_gpu.blend_color >> 24;
        break;
    default: return src;
    }
    switch (s_gpu.blend_dfactor) {
    case NV097_BLEND_ZERO: df = 0; break;
    case NV097_BLEND_ONE: df = 255; break;
    case NV097_BLEND_SRC_ALPHA: df = sa; break;
    case NV097_BLEND_ONE_MINUS_SRC_ALPHA: df = 255u - sa; break;
    case NV097_BLEND_CONSTANT_ALPHA:
        if (!s_gpu.blend_constant_alpha || s_gpu.blend_equation != NV097_BLEND_FUNC_ADD) return src;
        df = s_gpu.blend_color >> 24;
        break;
    default: return src;
    }
    return nv2a_blend_argb_add(src, dst, sf, df);
}

static int surface_begin_batch(const uint8_t *mem)
{
    uint32_t base = dma_resolve(s_gpu.color_offset);

    if (surface_hits_image(base, (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch))
        return 0;
    s_surface = (uint8_t *)mem + base;
    return 1;
}

static void put_pixel(uint8_t *mem, uint32_t bpp, int x, int y, uint32_t argb)
{
    uint8_t *row;

    (void)mem;
    if (x < (int)s_gpu.clip_x || x >= (int)(s_gpu.clip_x + s_gpu.clip_w))
        return;
    if (y < (int)s_gpu.clip_y || y >= (int)(s_gpu.clip_y + s_gpu.clip_h))
        return;
    const uint32_t mask = ~s_gpu.color_write_disabled;
    if (!mask || (bpp == 2 && !(mask & UINT32_C(0x00ffffff))))
        return;
    s_gpu.pixels++;
    if ((argb & 0x00FFFFFFu) > (s_gpu.pixel_max & 0x00FFFFFFu))
        s_gpu.pixel_max = argb;
    row = s_surface + (size_t)y * s_gpu.pitch;
    if (bpp == 4) {
        uint32_t *p = (uint32_t *)row + x;
        *p = nv2a_mask_color(*p, blend_argb(argb, *p), mask);
    } else if (bpp == 2) {
        uint16_t old = ((uint16_t *)row)[x];
        uint32_t dst = 0xFF000000u
                     | (((old >> 11) & 0x1Fu) * 255u / 31u << 16)
                     | (((old >>  5) & 0x3Fu) * 255u / 63u <<  8)
                     |  (( old        & 0x1Fu) * 255u / 31u);
        argb = blend_argb(argb, dst);
        uint16_t packed = (uint16_t)(((argb >> 8) & 0xF800)
                                    | ((argb >> 5) & 0x07E0)
                                    | ((argb >> 3) & 0x001F));
        ((uint16_t *)row)[x] =
            (uint16_t)nv2a_mask_color(old, packed, nv2a_color_write_mask_rgb565(mask));
    }
}

static uint64_t s_projective_alpha_discards, s_smooth_fragments;

static void write_raster_fragment(uint8_t *memory, uint32_t bpp, int x, int y,
                                  uint32_t color, int alpha_test,
                                  uint32_t *zeta_word, uint32_t packed_depth)
{
    if (alpha_test && !fragment_compare(s_gpu.alpha_func, color >> 24, s_gpu.alpha_ref)) {
        ++s_projective_alpha_discards;
        return;
    }
    if (zeta_word && s_gpu.depth_write) {
        *zeta_word = packed_depth;
        ++s_gpu.zeta_written;
    }
    put_pixel(memory, bpp, x, y, color);
}

/* Half-space fill. Barycentric edge functions rather than scanline slopes:
 * the same test decides both windings, so a title that emits clockwise
 * triangles does not silently render nothing. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[4][3][2], const float reciprocal_w[3], const float depth[3],
                            uint8_t *zeta, const float colors[3][4])
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    float area;
    int minx, maxx, miny, maxy, x, y;
    int textured = uv && s_gpu.tex.valid;
    int combine = uv && s_gpu.combiner_ready;
    int double_modulate = combine && nv2a_rc_is_double_modulate(&s_gpu.combiner);
    static int signed_uv = -1;
    if (signed_uv < 0) {
        const char *option = getenv("RECOMP_NV2A_SIGNED_UV");
        signed_uv = option && strcmp(option, "1") == 0;
    }
    int signed_projective = signed_uv && reciprocal_w;
    static int alpha_opt_in = -1;
    if (alpha_opt_in < 0) {
        const char *option = getenv("RECOMP_NV2A_PROJECTIVE_ALPHA");
        alpha_opt_in = option && strcmp(option, "1") == 0;
    }
    int alpha_test = alpha_opt_in && reciprocal_w && s_gpu.alpha_enabled;
    static int filter_opt_in = -1;
    if (filter_opt_in < 0) {
        const char *option = getenv("RECOMP_NV2A_BC1_FILTER");
        filter_opt_in = option && strcmp(option, "1") == 0;
    }
    float diffuse[4],specular[4]={0};
    nv2a_rc_unpack(argb,diffuse);

    if (bpp != 4 && bpp != 2)
        return;

    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    if (area == 0.0f)
        return;                            /* degenerate */

    /* Where this batch writes. The same check the per-pixel path made, made
     * once: a surface address landing on the title's own image is no safer
     * one pixel at a time than 4.9 MB at once. */
    if (!surface_begin_batch(mem))
        return;

    minx = (int)floorf(fminf(a[0], fminf(b[0], c[0])));
    maxx = (int)ceilf (fmaxf(a[0], fmaxf(b[0], c[0])));
    miny = (int)floorf(fminf(a[1], fminf(b[1], c[1])));
    maxy = (int)ceilf (fmaxf(a[1], fmaxf(b[1], c[1])));

    if (minx < (int)s_gpu.clip_x) minx = (int)s_gpu.clip_x;
    if (miny < (int)s_gpu.clip_y) miny = (int)s_gpu.clip_y;
    if (maxx > (int)(s_gpu.clip_x + s_gpu.clip_w)) maxx = (int)(s_gpu.clip_x + s_gpu.clip_w);
    if (maxy > (int)(s_gpu.clip_y + s_gpu.clip_h)) maxy = (int)(s_gpu.clip_y + s_gpu.clip_h);
    if (minx >= maxx || miny >= maxy) {
        s_gpu.tris_skipped_offscreen++;
        return;
    }

    if(combine && !colors && nv2a_rc_flat_color(&s_gpu.combiner,s_gpu.sample_mask,diffuse,specular,&argb)) {
        combine=0;
        textured=0;
    }

    ProjectiveTextureFilter filters[4] = {0};
    float w_gradient[2] = {0};
    if (filter_opt_in && reciprocal_w && (textured || combine)) {
        float gradient[2][3] = {
            {b[1] - c[1], c[1] - a[1], a[1] - b[1]},
            {c[0] - b[0], a[0] - c[0], b[0] - a[0]}
        };
        for (unsigned axis = 0; axis < 2; ++axis)
            for (unsigned i = 0; i < 3; ++i) {
                gradient[axis][i] *= reciprocal_w[i];
                w_gradient[axis] += gradient[axis][i];
            }
        unsigned mask = combine ? s_gpu.sample_mask : 1;
        for (unsigned i = 0; i < 4; ++i)
            if (mask & (1u << i))
                prepare_projective_filter(&filters[i], texture_stage(i), uv[i],
                                          (const float (*)[3])gradient);
    }

    static int edge_opt_in = -1;
    if (edge_opt_in < 0) {
        const char *option = getenv("RECOMP_NV2A_PROJECTIVE_EDGE_RULE");
        edge_opt_in = option && strcmp(option, "1") == 0;
    }
    const int top_left = edge_opt_in && reciprocal_w && depth;
    const int edge0 = !top_left || nv2a_projective_top_left(a, b, area);
    const int edge1 = !top_left || nv2a_projective_top_left(b, c, area);
    const int edge2 = !top_left || nv2a_projective_top_left(c, a, area);
    for (y = miny; y < maxy; y++) {
        for (x = minx; x < maxx; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float w0 = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
            float w1 = (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0]);
            float w2 = (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0]);
            if (!((w0 >= 0 && w1 >= 0 && w2 >= 0)
               || (w0 <= 0 && w1 <= 0 && w2 <= 0)) ||
                (w0 == 0 && !edge0) || (w1 == 0 && !edge1) || (w2 == 0 && !edge2))
                continue;
            uint32_t *zeta_word = NULL, packed_depth = 0;
            if (depth) {
                float z = (w1 * depth[0] + w2 * depth[1] + w0 * depth[2]) / area;
                float low = (s_gpu.depth_range_written & 1) ? s_gpu.depth_min : 0;
                float high = (s_gpu.depth_range_written & 2) ? s_gpu.depth_max : 16777215.0f;
                if (!isfinite(z) || !isfinite(low) || !isfinite(high) || low > high) continue;
                if (z < low || z > high) {
                    if (!s_gpu.depth_clamp) continue;
                    z = fminf(fmaxf(z, low), high);
                }
                if (zeta) {
                    zeta_word = (uint32_t *)(zeta + (size_t)y * s_gpu.zeta_pitch) + x;
                    uint32_t value = (uint32_t)floor((double)fminf(fmaxf(z, 0), 16777215.0f) + 0.5);
                    if (!fragment_compare(s_gpu.depth_func, value, *zeta_word >> 8)) {
                        ++s_gpu.zeta_rejected;
                        continue;
                    }
                    ++s_gpu.zeta_passed;
                    packed_depth = (value << 8) | (*zeta_word & 0xffu);
                }
            }
            float divisor = area;
            if (reciprocal_w) {
                w1 *= reciprocal_w[0];
                w2 *= reciprocal_w[1];
                w0 *= reciprocal_w[2];
                divisor = w1 + w2 + w0;
                if (!isfinite(divisor) || divisor == 0.0f) continue;
            }
            uint32_t fragment_argb = argb;
            if (colors) {
                const float weights[3] = {w1, w2, w0};
                nv2a_projective_diffuse(colors, weights, divisor, diffuse);
                if (!combine) fragment_argb = nv2a_rc_pack(diffuse);
                ++s_smooth_fragments;
            }
            if (combine) {
                float textures[4][4]={{0,0,0,1},{0,0,0,1},{0,0,0,1},{0,0,0,1}}, color[4];
                int valid=1;
                for(unsigned stage=0;stage<4;++stage) if(s_gpu.sample_mask&(1u<<stage)) {
                    float su=(w1*uv[stage][0][0]+w2*uv[stage][1][0]+w0*uv[stage][2][0])/divisor;
                    float sv=(w1*uv[stage][0][1]+w2*uv[stage][1][1]+w0*uv[stage][2][1])/divisor;
                    uint32_t texel;
                    const Texture *tex = texture_stage(stage);
                    int sampled = filters[stage].sampler.base
                        ? sample_projective_filter(&filters[stage], w_gradient, divisor, su, sv, &texel)
                        : signed_projective ? sample_projective_texture(tex, su, sv, &texel)
                        : sample_texture_stage(tex, (uint32_t)(su > 0 ? su : 0),
                                              (uint32_t)(sv > 0 ? sv : 0), &texel);
                    if (!sampled) {valid=0;break;}
                    nv2a_rc_unpack(texel,textures[stage]);
                }
                if(valid) {
                    if (double_modulate) nv2a_rc_double_modulate(textures[0], diffuse, color);
                    else nv2a_rc_run(&s_gpu.combiner,textures,diffuse,specular,color);
                    write_raster_fragment(mem, bpp, x, y, nv2a_rc_pack(color), alpha_test,
                                          zeta_word, packed_depth);
                }
                continue;
            }
            if (textured) {
                /* Barycentric, straight from the edge functions already
                 * computed: w1 is the area opposite a, w2 opposite b, w0
                 * opposite c, and the three sum to the whole triangle.
                 *
                 * No perspective divide. These are screen-space vertices with
                 * no w to divide by -- which is exactly the case a full-screen
                 * pass is, and the only case that reaches here. */
                uint32_t texel;
                float su = (w1 * uv[0][0][0] + w2 * uv[0][1][0] + w0 * uv[0][2][0]) / divisor;
                float sv = (w1 * uv[0][0][1] + w2 * uv[0][1][1] + w0 * uv[0][2][1]) / divisor;
                int sampled = filters[0].sampler.base
                    ? sample_projective_filter(&filters[0], w_gradient, divisor, su, sv, &texel)
                    : signed_projective ? sample_projective_texture(&s_gpu.tex, su, sv, &texel)
                    : sample_texture((uint32_t)(su > 0 ? su : 0), (uint32_t)(sv > 0 ? sv : 0), &texel);
                if (sampled) {
                    write_raster_fragment(mem, bpp, x, y, modulate_argb(texel, fragment_argb), alpha_test,
                                          zeta_word, packed_depth);
                    continue;
                }
            }
            write_raster_fragment(mem, bpp, x, y, fragment_argb, alpha_test, zeta_word, packed_depth);
        }
    }
    s_gpu.tris_drawn++;
    s_gpu.drawn_offset = s_gpu.color_offset;
    s_gpu.drawn_pitch = s_gpu.pitch;
}

/* Attribute 3 is diffuse colour in every NV2A layout that sets one. Absent it,
 * white -- a visible wrong colour beats an invisible correct one during
 * bring-up. */
/* Which attribute carries the colour.
 *
 * Slot 3 is diffuse by convention and titles that follow it are read straight
 * from there. Half-Life 2 does not: its vertex is position, colour, texcoord
 * at stride 24, and the colour arrives in slot 5. So fall back to the format
 * rather than the slot number -- D3DCOLOR is the one attribute type that is
 * only ever a colour, which makes it a stronger signal than the convention. */
static const VertexAttr *color_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[3].offset && s_gpu.attr[3].stride)
        return &s_gpu.attr[3];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 0 && s_gpu.attr[a].size == 4
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[3];
}

/* Attribute 9 is texture coordinate 0 in the NV2A vertex layout, the same way
 * 0 is position and 3 is diffuse -- for a title that follows the convention.
 *
 * Half-Life 2 does not, in either place. Its menu and HUD vertex is position,
 * colour, texcoord at stride 24, with the colour in slot 5 and the texcoords
 * in slot 7, so reading slot 9 found nothing and every batch drew untextured.
 * That is invisible rather than wrong-looking: the menu paints a full-screen
 * quad and then draws its text over it, and with no sampling both come out
 * white, so the screen is blank white and nothing suggests the text was ever
 * drawn.
 *
 * Falling back to the format works because the three attributes of such a
 * vertex are distinguishable: position is float3, colour is D3DCOLOR, and a
 * float2 is a texture coordinate and nothing else.
 *
 * ponytail: takes the first float2 it finds, so a title with two texcoord sets
 * gets stage 0's -- which is what this single-texture rasteriser samples
 * anyway. Multi-texture wants the D3D11 translator, not another heuristic. */
static const VertexAttr *texcoord_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[9].offset && s_gpu.attr[9].stride)
        return &s_gpu.attr[9];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 2 && s_gpu.attr[a].size == 2
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[9];
}

/* Texel coordinates, whichever convention the title used.
 *
 * The two are not interchangeable and the format decides which is in force: a
 * swizzled texture is addressed in [0,1], a linear one in texels. Both are
 * scaled to texels here so that everything downstream -- the barycentric
 * interpolation and the sampler -- works in one unit.
 *
 * This mattered the moment swizzled formats became samplable. Normalised
 * coordinates truncated to a texel index land on texel 0 for any coordinate
 * below 1.0, so a whole quad sampled a single texel and came out flat: the
 * background painted one near-black colour, which looks like a texture that
 * decoded wrong rather than one that was never indexed. */
static int programmable_position(void)
{
    return s_gpu.transform_mode_known && (s_gpu.transform_mode & 3u) == 2;
}

static int run_vertex_program(uint32_t index, Nv2aVertexOutput *output)
{
    float inputs[16][4];
    for (unsigned a = 0; a < 16; ++a) {
        inputs[a][0] = inputs[a][1] = inputs[a][2] = 0;
        inputs[a][3] = 1;
        if (s_gpu.attr[a].size && !fetch_attr(&s_gpu.attr[a], index, inputs[a])) return 0;
    }
    return nv2a_vp_run(&s_gpu.vertex_program, inputs, output);
}

static void texcoord_to_texel(unsigned stage, const float input[4], float out[2])
{
    const Texture *tex = texture_stage(stage);
    out[0] = input[0];
    out[1] = input[1];
    if (tex_size_from_format(tex->color)) {
        out[0] *= (float)tex->width;
        out[1] *= (float)tex->height;
    }
}

static int fetch_texcoord_stage(uint32_t index,unsigned stage,float out[2])
{
    float t[4];
    if (programmable_position()) {
        Nv2aVertexOutput output;
        if (!run_vertex_program(index, &output) || (output.mask[9+stage] & 12) != 12) return 0;
        memcpy(t, output.reg[9+stage], sizeof(t));
    } else if (!fetch_attr(stage?&s_gpu.attr[9+stage]:texcoord_attr(), index, t)) return 0;
    texcoord_to_texel(stage, t, out);
    return 1;
}

static int fetch_texcoord(uint32_t index,float out[2])
{
    return fetch_texcoord_stage(index,0,out);
}

static uint32_t vertex_color(uint32_t index)
{
    float c[4];
    if (programmable_position()) {
        Nv2aVertexOutput output;
        if (!run_vertex_program(index, &output) || output.mask[3] != 15) return 0xFFFFFFFFu;
        memcpy(c, output.reg[3], sizeof(c));
    } else if (!fetch_attr(color_attr(), index, c)) return 0xFFFFFFFFu;
    for (unsigned j = 0; j < 4; ++j) c[j] = fminf(fmaxf(c[j], 0), 1);
    return ((uint32_t)(c[3] * 255.0f) << 24)
         | ((uint32_t)(c[0] * 255.0f) << 16)
         | ((uint32_t)(c[1] * 255.0f) <<  8)
         |  (uint32_t)(c[2] * 255.0f);
}

/* An untransformed batch drawn as if it were screen space smears a few pixels
 * into the corner, so the batch has to be classified before it is rasterised.
 *
 * This used to demand that every vertex land inside the surface, which is a
 * different question and the wrong one: geometry that extends past the
 * viewport is ordinary, and clipping it is raster_triangle's job (it clamps
 * its span to the clip rect). The dashboard is exactly the case that exposed
 * it -- a full-screen pass drawn as one oversized triangle, vertices at
 * (-0.5,-0.5), (2*w,-0.5), (-0.5,2*h), all correct and all rejected.
 *
 * What actually separates the two is scale. Object-space positions are model
 * units, a handful either side of the origin; screen-space ones are measured
 * in pixels of a surface hundreds of pixels wide. So: the batch has to be able
 * to touch the surface at all, and it has to be bigger than object space.
 *
 * ponytail: a genuinely tiny screen-space sprite reads as object space and is
 * skipped. It is counted as skipped rather than silently dropped, and the
 * unambiguous answer needs the vertex-program state, which is not tracked yet.
 */
#define OBJECT_SPACE_SPAN 8.0f

static int fixed_transform_available(void)
{
    return s_gpu.transform_mode_known && (s_gpu.transform_mode & 3u) == 0 &&
           s_gpu.skin_mode == 0 && s_gpu.composite_written == 0xFFFFu &&
           (s_gpu.viewport_written & 3u) == 3u;
}

static int fixed_position_ready(void)
{
    return fixed_transform_available() &&
           s_gpu.composite[12] == 0 && s_gpu.composite[13] == 0 &&
           s_gpu.composite[14] == 0 && s_gpu.composite[15] > 0;
}

static int fetch_position(uint32_t index, float out[4])
{
    float input[4];
    if (programmable_position()) {
        Nv2aVertexOutput output;
        if (!run_vertex_program(index, &output)) return 0;
        memcpy(out, output.reg[0], sizeof(output.reg[0]));
        out[0] = truncf(out[0] * 16) / 16;
        out[1] = truncf(out[1] * 16) / 16;
        return isfinite(out[0]) && isfinite(out[1]) && fabsf(out[0]) < 1.0e9f && fabsf(out[1]) < 1.0e9f;
    }
    if (!fetch_attr(&s_gpu.attr[0], index, input)) return 0;
    if (fixed_position_ready())
        return nv2a_fixed_position(s_gpu.composite, s_gpu.viewport_offset, input, out);
    memcpy(out, input, sizeof(input));
    return 1;
}

static int batch_is_screen_space(void)
{
    float p[4], lo_x, hi_x, lo_y, hi_y;
    uint32_t i;

    if (!s_gpu.clip_w || !s_gpu.clip_h || !s_gpu.idx_count)
        return 0;
    if (!fetch_attr(&s_gpu.attr[0], s_gpu.idx[0], p))
        return 0;
    lo_x = hi_x = p[0];
    lo_y = hi_y = p[1];
    for (i = 1; i < s_gpu.idx_count; i++) {
        if (!fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], p))
            return 0;
        if (p[0] < lo_x) lo_x = p[0];
        if (p[0] > hi_x) hi_x = p[0];
        if (p[1] < lo_y) lo_y = p[1];
        if (p[1] > hi_y) hi_y = p[1];
    }

    /* Entirely off the surface: nothing to draw under either reading. */
    if (hi_x < (float)s_gpu.clip_x
     || lo_x > (float)(s_gpu.clip_x + s_gpu.clip_w)
     || hi_y < (float)s_gpu.clip_y
     || lo_y > (float)(s_gpu.clip_y + s_gpu.clip_h))
        return 0;

    /* Small enough to be model units rather than pixels. */
    if (hi_x - lo_x < OBJECT_SPACE_SPAN && hi_y - lo_y < OBJECT_SPACE_SPAN)
        return 0;

    return 1;
}

/* Third Age's loading/UI vertex program consumes quads in [0,1] and expands
 * them across the active viewport.  The software path does not execute that
 * program yet, but this input is unambiguous: every position is float4 with
 * z=w=1 and x/y confined to the normalized viewport.  Object-space geometry
 * does not satisfy all four conditions, so keep this deliberately narrow. */
static int batch_is_normalized_viewport(void)
{
    float p[4];
    uint32_t i;

    if (!s_gpu.clip_w || !s_gpu.clip_h || !s_gpu.idx_count
            || s_gpu.attr[0].type != 2 || s_gpu.attr[0].size != 4)
        return 0;
    for (i = 0; i < s_gpu.idx_count; i++) {
        if (!fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], p))
            return 0;
        if (p[0] < -0.01f || p[0] > 1.01f
         || p[1] < -0.01f || p[1] > 1.01f
         || fabsf(p[2] - 1.0f) > 0.001f
         || fabsf(p[3] - 1.0f) > 0.001f)
            return 0;
    }
    return 1;
}

/* How many post-draw captures to keep: enough to see whether the geometry
 * is stable from frame to frame, few enough not to fill a directory. */
#define FB_DUMP_AFTER_DRAW 8
static int s_drawn_dumps;

static void dump_surface_bmp(void);

/* One triangle by vertex index: gather position and, if the batch has one,
 * texture coordinate 0. A vertex whose position cannot be read is not drawn;
 * a batch whose texcoords cannot be read is drawn untextured rather than not
 * at all, so a missing coordinate stream costs the colour and not the shape.
 */
static int projective_diffuse_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *option = getenv("RECOMP_NV2A_PROJECTIVE_DIFFUSE");
        enabled = option && strcmp(option, "1") == 0;
    }
    return enabled && s_gpu.shade_mode == 0x1d01;
}

static void raster_clipped(const Nv2aClipVertex vertices[3], uint32_t argb,
                           int smooth, int textured, uint8_t *zeta)
{
    Nv2aClipVertex clipped[NV2A_CLIPPED_TRIANGLE_MAX];
    const float bounds[4] = {
        (float)s_gpu.clip_x, (float)s_gpu.clip_x + s_gpu.clip_w,
        (float)s_gpu.clip_y, (float)s_gpu.clip_y + s_gpu.clip_h
    };
    unsigned count = nv2a_clip_triangle(vertices, bounds, clipped);
    for (unsigned i = 1; i + 1 < count; ++i) {
        const Nv2aClipVertex *triangle[3] = {&clipped[0], &clipped[i], &clipped[i + 1]};
        float screen[3][2], reciprocal_w[3], depth[3], texcoords[4][3][2], colors[3][4];
        for (unsigned j = 0; j < 3; ++j) {
            reciprocal_w[j] = 1.0f / triangle[j]->position[3];
            depth[j] = triangle[j]->position[2] * reciprocal_w[j];
            if (smooth) memcpy(colors[j], triangle[j]->diffuse, sizeof(colors[j]));
            for (unsigned axis = 0; axis < 2; ++axis)
                screen[j][axis] = truncf(triangle[j]->position[axis] * reciprocal_w[j] * 16) / 16;
            if (textured)
                for (unsigned stage = 0; stage < 4; ++stage)
                    memcpy(texcoords[stage][j], triangle[j]->uv[stage], sizeof(texcoords[stage][j]));
        }
        raster_triangle(screen[0], screen[1], screen[2], argb,
                        textured ? (const float (*)[3][2])texcoords : NULL, reciprocal_w, depth, zeta,
                        smooth ? (const float (*)[4])colors : NULL);
    }
}

static void raster_projective(const uint32_t indices[3], uint32_t argb,
                              const float uv[4][3][2], uint8_t *zeta)
{
    Nv2aClipVertex vertices[3] = {0};
    int smooth = projective_diffuse_enabled();
    for (unsigned i = 0; i < 3; ++i) {
        float input[4];
        if (!fetch_attr(&s_gpu.attr[0], indices[i], input) ||
            !nv2a_clip_position(&vertices[i], s_gpu.composite, s_gpu.viewport_offset, input))
            return;
        if (smooth) {
            if (!fetch_attr(color_attr(), indices[i], vertices[i].diffuse))
                nv2a_rc_unpack(0xffffffffu, vertices[i].diffuse);
            for (unsigned channel = 0; channel < 4; ++channel)
                vertices[i].diffuse[channel] = fminf(fmaxf(vertices[i].diffuse[channel], 0), 1);
        }
        if (uv)
            for (unsigned stage = 0; stage < 4; ++stage)
                memcpy(vertices[i].uv[stage], uv[stage][i], sizeof(vertices[i].uv[stage]));
    }
    raster_clipped(vertices, argb, smooth, uv != NULL, zeta);
}

static uint64_t s_program_projective_tris, s_program_projective_rejected;

typedef struct ProgramVertexSlot {
    uint32_t generation, index;
    int valid;
    Nv2aClipVertex vertex;
} ProgramVertexSlot;

static ProgramVertexSlot s_program_vertices[NV_MAX_INDICES];
static uint32_t s_program_generation;
static uint64_t s_program_cache_hits, s_program_cache_misses;

static int prepare_program_vertex(uint32_t index, unsigned mask, Nv2aClipVertex *vertex)
{
    Nv2aVertexOutput output;
    if (!run_vertex_program(index, &output) || output.mask[0] != 15 ||
        !nv2a_clip_program_output(vertex, output.reg[0])) return 0;

    if (output.mask[3] == 15) {
        for (unsigned channel = 0; channel < 4; ++channel)
            vertex->diffuse[channel] = fminf(fmaxf(output.reg[3][channel], 0), 1);
    } else {
        nv2a_rc_unpack(0xffffffffu, vertex->diffuse);
    }
    for (unsigned stage = 0; stage < 4; ++stage) {
        if (!(mask & (1u << stage))) continue;
        const float *texcoord = output.reg[9 + stage];
        unsigned written = output.mask[9 + stage];
        if ((written & 12) != 12 || ((written & 1) && texcoord[3] != 1) ||
            !isfinite(texcoord[0]) || !isfinite(texcoord[1])) return 0;
        texcoord_to_texel(stage, texcoord, vertex->uv[stage]);
    }
    return 1;
}

static int fetch_program_vertex(uint32_t index, unsigned mask, Nv2aClipVertex *vertex)
{
    if (!render_cache_enabled()) return prepare_program_vertex(index, mask, vertex);
    ProgramVertexSlot *slot = &s_program_vertices[index & (NV_MAX_INDICES - 1)];
    if (slot->generation == s_program_generation && slot->index == index) {
        ++s_program_cache_hits;
    } else {
        ++s_program_cache_misses;
        slot->generation = s_program_generation;
        slot->index = index;
        memset(&slot->vertex, 0, sizeof(slot->vertex));
        slot->valid = prepare_program_vertex(index, mask, &slot->vertex);
    }
    if (!slot->valid) return 0;
    *vertex = slot->vertex;
    return 1;
}

static void raster_program_projective(const uint32_t indices[3], uint8_t *zeta)
{
    Nv2aClipVertex vertices[3] = {0};
    int smooth = projective_diffuse_enabled();
    unsigned mask = s_gpu.combiner_ready ? s_gpu.sample_mask : s_gpu.tex.valid ? 1u : 0u;
    for (unsigned i = 0; i < 3; ++i) {
        if (!fetch_program_vertex(indices[i], mask, &vertices[i])) {
            ++s_program_projective_rejected;
            return;
        }
    }
    ++s_program_projective_tris;
    raster_clipped(vertices, nv2a_rc_pack(vertices[0].diffuse), smooth,
                   mask != 0 || s_gpu.combiner_ready, zeta);
}

static void raster_indexed(uint32_t i0, uint32_t i1, uint32_t i2, uint32_t argb,
                           int projective, uint8_t *zeta)
{
    float p[3][4], uv[4][3][2]={0};
    if (projective == 2) {
        const uint32_t indices[3] = {i0, i1, i2};
        raster_program_projective(indices, zeta);
        return;
    }
    int textured;

    if (!projective && (!fetch_position(i0, p[0])
     || !fetch_position(i1, p[1])
     || !fetch_position(i2, p[2])))
        return;

    if (s_gpu.batches_normalized) {
        uint32_t i;
        for (i = 0; i < 3; i++) {
            p[i][0] = (float)s_gpu.clip_x + p[i][0] * (float)s_gpu.clip_w;
            p[i][1] = (float)s_gpu.clip_y + p[i][1] * (float)s_gpu.clip_h;
        }
    }

    if(s_gpu.combiner_ready) {
        textured=1;
        for(unsigned stage=0;stage<4;++stage) if(s_gpu.sample_mask&(1u<<stage)) {
            if(!fetch_texcoord_stage(i0,stage,uv[stage][0]) || !fetch_texcoord_stage(i1,stage,uv[stage][1]) || !fetch_texcoord_stage(i2,stage,uv[stage][2])) {
                static unsigned shown;
                if(shown++<4) fprintf(stderr,"[PSH] missing texture coordinates for stage %u; triangle skipped\n",stage);
                return;
            }
        }
    } else textured = fetch_texcoord(i0, uv[0][0])
            && fetch_texcoord(i1, uv[0][1])
            && fetch_texcoord(i2, uv[0][2]);

    const float (*coordinates)[3][2] = textured ? (const float (*)[3][2])uv : NULL;
    if (projective) {
        const uint32_t indices[3] = {i0, i1, i2};
        raster_projective(indices, argb, coordinates, zeta);
    } else {
        raster_triangle(p[0], p[1], p[2], argb, coordinates, NULL, NULL, NULL, NULL);
    }
}

static void raster_batch(void)
{
    uint32_t i;
    uint32_t before = s_gpu.tris_drawn;
    int normalized;
    static int program_opt_in = -1;
    if (program_opt_in < 0) {
        const char *option = getenv("RECOMP_NV2A_PROGRAM_PROJECTIVE");
        program_opt_in = option && strcmp(option, "1") == 0;
    }
    int projective = projective_enabled() && fixed_transform_available() &&
                     !fixed_position_ready();
    uint8_t *zeta = NULL;

    if (s_gpu.idx_count < 3)
        return;
    s_gpu.combiner_ready=nv2a_rc_valid(&s_gpu.combiner);
    s_gpu.sample_mask=0;
    if(s_gpu.combiner.configured && !s_gpu.combiner_ready) {
        static unsigned shown;
        if(shown++<4) fprintf(stderr,"[PSH] unsupported combiner control=%08X shader=%08X; batch skipped\n",s_gpu.combiner.control,s_gpu.combiner.shader);
        return;
    }
    if(s_gpu.combiner_ready) for(unsigned stage=0;stage<4;++stage)
        if(((s_gpu.combiner.shader>>(stage*5))&31)==1 && texture_stage(stage)->valid) s_gpu.sample_mask|=1u<<stage;
    normalized = !projective && !programmable_position() && !fixed_position_ready() && batch_is_normalized_viewport();
    if (programmable_position()) {
        Nv2aVertexOutput output;
        if (!run_vertex_program(s_gpu.idx[0], &output)) {
            static unsigned shown;
            if (shown++ < 4) fprintf(stderr, "[VSH] unsupported/incomplete program at %u; batch skipped\n", s_gpu.vertex_program.start);
            s_gpu.batches_untransformed++;
            return;
        }
        if (program_opt_in && s_gpu.depth_enabled && output.mask[0] == 15) {
            zeta = zeta_surface(s_gpu.clip_x + s_gpu.clip_w, s_gpu.clip_y + s_gpu.clip_h);
            if (!zeta) return;
            projective = 2;
            if (render_cache_enabled() && ++s_program_generation == 0) {
                memset(s_program_vertices, 0, sizeof(s_program_vertices));
                s_program_generation = 1;
            }
        }
    } else if (projective) {
        if (s_gpu.depth_enabled) {
            zeta = zeta_surface(s_gpu.clip_x + s_gpu.clip_w, s_gpu.clip_y + s_gpu.clip_h);
            if (!zeta) return;
        }
    } else if (!fixed_position_ready() && !normalized && !batch_is_screen_space()) {
        s_gpu.batches_untransformed++;
        return;
    }

    /* Used only while this batch is synchronously rasterised. */
    s_gpu.batches_normalized = normalized ? 1u : 0u;

    /* Count why, once per batch: the texture stage cannot change inside one. */
    {
        const VertexAttr *tc = texcoord_attr();

        float uv[2];
        if (!(programmable_position() ? fetch_texcoord(s_gpu.idx[0], uv) : (tc->offset && tc->stride)))
            s_gpu.batches_no_uv++;
        else if (!s_gpu.tex.valid)
            s_gpu.batches_no_tex++;
        else {
            s_gpu.batches_textured++;
            note_texture_use();
        }
    }

    for (i = 0; ; i++) {
        uint32_t t[3];
        if (!nv2a_primitive_triangle(s_gpu.prim, s_gpu.idx_count, i, t))
            break;
        raster_indexed(s_gpu.idx[t[0]], s_gpu.idx[t[1]], s_gpu.idx[t[2]],
                       projective == 2 ? 0 : vertex_color(s_gpu.idx[t[0]]), projective, zeta);
    }

    if (s_gpu.tris_drawn && (s_gpu.tris_drawn % 500) == 0)
        fprintf(stderr, "  [GPU] %u triangles rasterised\n", s_gpu.tris_drawn);

    /* Capture the surface while the geometry is still on it.
     *
     * The periodic report dumps too, but a title clears every frame and draws
     * in only some of them, so a report almost always lands on a surface that
     * was wiped a moment ago -- which reads as "nothing was drawn" when the
     * triangles went down correctly just before it. A few frames that actually
     * contain geometry are worth more than any number of clears. */
    if (s_gpu.tris_drawn != before && s_drawn_dumps < FB_DUMP_AFTER_DRAW) {
        s_drawn_dumps++;
        dump_surface_bmp();
    }
    /* END completes a batch, not a frame. Publishing here exposes clears,
     * overlays and partly assembled UI to the asynchronous window thread.
     * Capture the finished surface at FLIP_STALL instead. */
    s_gpu.batches_normalized = 0;
}

/* What a batch actually contains. Before anything can be rasterised, the
 * question is what space attribute 0 arrives in: a title running a vertex
 * program hands over object-space positions that mean nothing without running
 * it, while pre-transformed screen-space coordinates can be drawn directly. */
static void draw_primitive(void)
{
    float v[4];
    uint32_t i;

    if (!s_gpu.prim || !s_gpu.idx_count)
        return;
    s_gpu.draws++;
    if ((s_gpu.draws % 200) == 0)
        fprintf(stderr, "  [GPU] draw #%u\n", s_gpu.draws);
    s_gpu.verts += s_gpu.idx_count;

    /* Opt-in, bounded per-draw evidence: summaries can hide a topology or
     * attribute change after a title's loading animation. */
    if (getenv("RECOMP_PB_DRAW_TRACE") && s_gpu.draws <= 96) {
        fprintf(stderr, "  [DRAW] n=%u prim=%u count=%u inline=%d clip=%u,%u,%u,%u tex=%08X fmt=%02X valid=%d\n",
            s_gpu.draws, s_gpu.prim, s_gpu.idx_count, s_gpu.inline_active,
            s_gpu.clip_x, s_gpu.clip_y, s_gpu.clip_w, s_gpu.clip_h,
            s_gpu.tex.offset, s_gpu.tex.color, s_gpu.tex.valid);
        fprintf(stderr, "  [DRAW] transform=%u fixed=%d matrixMask=%04X viewport=%.6g,%.6g\n",
            s_gpu.transform_mode, fixed_position_ready(), s_gpu.composite_written,
            s_gpu.viewport_offset[0], s_gpu.viewport_offset[1]);
        if (fixed_position_ready()) {
            for (unsigned row = 0; row < 4; row++)
                fprintf(stderr, "  [DRAW] matrix%u=%.6g,%.6g,%.6g,%.6g\n", row,
                    s_gpu.composite[row*4], s_gpu.composite[row*4+1],
                    s_gpu.composite[row*4+2], s_gpu.composite[row*4+3]);
        }
        for (uint32_t a = 0; a < NV_VERTEX_ATTRS; a++) {
            const VertexAttr *at = &s_gpu.attr[a];
            if (!at->size) continue;
            fprintf(stderr, "  [DRAW] attr=%u off=%08X type=%u size=%u stride=%u\n",
                a, at->offset, at->type, at->size, at->stride);
        }
        for (uint32_t k = 0; k < s_gpu.idx_count && k < 8; k++) {
            float p[4] = {0}, uv[2] = {0};
            int pos_ok = fetch_attr(&s_gpu.attr[0], s_gpu.idx[k], p);
            int uv_ok = fetch_texcoord(s_gpu.idx[k], uv);
            fprintf(stderr, "  [DRAW] v=%u idx=%u pos=%d:%.6g,%.6g,%.6g,%.6g uv=%d:%.6g,%.6g color=%08X\n",
                k, s_gpu.idx[k], pos_ok, p[0], p[1], p[2], p[3],
                uv_ok, uv[0], uv[1], vertex_color(s_gpu.idx[k]));
        }
    }

    /* How many batches carry coordinates at all, and what range they span.
     * A pipeline that decodes perfectly and draws nothing is indistinguishable
     * from one that never ran, unless the vertices themselves are measured. */
    {
        float p[4];
        if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[0], p)) {
            if (p[0] != 0.0f || p[1] != 0.0f || p[2] != 0.0f) {
                s_gpu.nonzero_draws++;
                if (p[0] < s_gpu.min_x) s_gpu.min_x = p[0];
                if (p[0] > s_gpu.max_x) s_gpu.max_x = p[0];
                if (p[1] < s_gpu.min_y) s_gpu.min_y = p[1];
                if (p[1] > s_gpu.max_y) s_gpu.max_y = p[1];
            }
        }
    }

    raster_batch();

    if (getenv("RECOMP_PB_EXEC_VERBOSE")) {
        static int shown;
        if (shown++ < 6) {
            fprintf(stderr, "  [GPU] prim %u, %u indices, pos attr:"
                            " off 0x%08X type %u size %u stride %u\n",
                    s_gpu.prim, s_gpu.idx_count, s_gpu.attr[0].offset,
                    s_gpu.attr[0].type, s_gpu.attr[0].size, s_gpu.attr[0].stride);
            /* The texture stage, for either kind of batch. This used to print
             * only for inline batches, which meant a title drawing through
             * vertex arrays -- Half-Life 2's menu, for one -- showed no
             * texture state at all, and the reason a quad sampled flat was
             * invisible. */
            fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                            " colour 0x%02X swizzled %d valid %d\n",
                    s_gpu.tex.offset, s_gpu.tex.width, s_gpu.tex.height,
                    s_gpu.tex.pitch, s_gpu.tex.color,
                    d3d8_format_is_swizzled(s_gpu.tex.color), s_gpu.tex.valid);
            {
                uint32_t k;
                for (k = 0; k < s_gpu.idx_count && k < 3; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
            }
            /* An inline batch has no guest buffer to go and look at -- the
             * vertices are the payload -- so print the payload too. */
            if (s_gpu.inline_active) {
                uint32_t k;
                fprintf(stderr, "  [GPU]   inline %u dwords:", s_gpu.inline_count);
                for (k = 0; k < s_gpu.inline_count && k < 16; k++)
                    fprintf(stderr, " %08X", s_gpu.inline_buf[k]);
                fprintf(stderr, "\n");
                for (k = 0; k < s_gpu.idx_count && k < 4; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
                fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                                " colour 0x%02X valid %d\n",
                        s_gpu.tex.offset, s_gpu.tex.width, s_gpu.tex.height,
                        s_gpu.tex.pitch, s_gpu.tex.color, s_gpu.tex.valid);
            }
            {
                /* Every attribute the batch has, not just position. If the
                 * other streams carry data and position does not, the problem
                 * is one buffer rather than the whole vertex path. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t a, k;
                for (a = 0; a < NV_VERTEX_ATTRS; a++) {
                    const VertexAttr *at = &s_gpu.attr[a];
                    uint32_t nz = 0;
                    if (!at->offset || !at->size)
                        continue;
                    for (k = 0; k < 64; k++)
                        if (mem[at->offset + k]) nz++;
                    fprintf(stderr, "  [GPU]   attr%-2u off 0x%08X type %u"
                                    " size %u stride %-3u  %u/64 bytes set\n",
                            a, at->offset, at->type, at->size, at->stride, nz);
                }
            }
            {
                /* Raw bytes at the array, in case the values read as zero:
                 * that looks the same whether the offset is wrong or the
                 * buffer genuinely has not been filled yet. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t k;
                fprintf(stderr, "  [GPU]   bytes @0x%08X:", s_gpu.attr[0].offset);
                for (k = 0; k < 32; k++)
                    fprintf(stderr, " %02X", mem[s_gpu.attr[0].offset + k]);
                fprintf(stderr, "\n");
                fprintf(stderr, "  [GPU]   indices:");
                for (k = 0; k < s_gpu.idx_count && k < 8; k++)
                    fprintf(stderr, " %u", s_gpu.idx[k]);
                fprintf(stderr, "\n");
            }
            for (i = 0; i < s_gpu.idx_count && i < 3; i++) {
                if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], v))
                    fprintf(stderr, "  [GPU]   v[%u] = %.3f %.3f %.3f %.3f\n",
                            s_gpu.idx[i], v[0], v[1], v[2], v[3]);
            }
        }
    }
}

/* Draw the vertices the title wrote straight into the pushbuffer.
 *
 * INLINE_ARRAY carries no offsets and no indices: the dwords between BEGIN and
 * END *are* the vertex buffer, packed in attribute order using the same
 * SET_VERTEX_DATA_ARRAY_FORMAT registers an ordinary array would use. So the
 * whole batch is describable as a vertex array whose base happens to be that
 * payload, which means synthesising the layout and handing it to the existing
 * path -- rather than a second copy of the topology and rasterisation code.
 *
 * The title's own attribute table is saved and put back: these offsets and
 * strides are ours, and it has not stopped using its.
 *
 * ponytail: each attribute is padded to a whole dword. That is exact for the
 * float and D3DCOLOR formats every inline batch actually uses; a packed
 * sub-dword attribute would need the unpadded layout.
 */
static void draw_inline_array(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t off = 0, a, i, vsize, count;

    memcpy(saved, s_gpu.attr, sizeof saved);

    for (a = 0; a < NV_VERTEX_ATTRS; a++) {
        uint32_t bytes;
        if (!s_gpu.attr[a].size)
            continue;
        switch (s_gpu.attr[a].type) {
        case 0:  bytes = 4;                        break;  /* D3DCOLOR   */
        case 2:  bytes = 4 * s_gpu.attr[a].size;   break;  /* float      */
        case 4:  bytes = s_gpu.attr[a].size;       break;  /* ubyte norm */
        default: bytes = 4 * s_gpu.attr[a].size;   break;
        }
        s_gpu.attr[a].offset = off;
        off += (bytes + 3u) & ~3u;
    }
    vsize = off;
    if (!vsize)
        goto out;

    count = (s_gpu.inline_count * 4) / vsize;
    if (count < 3 || count > NV_MAX_INDICES)
        goto out;
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].size)
            s_gpu.attr[a].stride = vsize;

    for (i = 0; i < count; i++)
        s_gpu.idx[i] = (uint16_t)i;
    s_gpu.idx_count = count;

    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

out:
    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
}

/* Draw the vertices SET_VERTEX3F/4F completed.
 *
 * Same trick as draw_inline_array: rather than a second copy of the topology
 * and rasterisation code, describe what was accumulated as an ordinary vertex
 * array and hand it to the existing path. The layout is ours and fixed, so
 * the attribute table is written out here rather than derived from the
 * title's format registers.
 *
 * The title's own table is saved and put back -- it has not stopped using it.
 *
 * ponytail: position, diffuse and texcoord0 only. That is what a 2D quad
 * carries and what this rasteriser samples; a second texcoord set or a normal
 * would need the D3D11 translator, not more slots here.
 */
static void draw_immediate(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t i;

    if (s_gpu.imm_count < 3)
        return;

    memcpy(saved, s_gpu.attr, sizeof saved);
    memset(s_gpu.attr, 0, sizeof s_gpu.attr);
    /* Offsets are byte offsets into inline_buf here, not guest addresses --
     * fetch_attr reads them that way while inline_active is set, which is
     * also why 0 is a legal offset for position. */
    s_gpu.attr[0].type = 2; s_gpu.attr[0].size = 4;   /* position float4  */
    s_gpu.attr[0].offset = 0;
    /* SET_VERTEX_DATA4UB supplies RGBA in byte order. This is distinct
     * from the D3DCOLOR layout used by vertex arrays. */
    static int immediate_rgba = -1;
    if (immediate_rgba < 0) {
        const char *option = getenv("RECOMP_NV2A_IMMEDIATE_RGBA");
        immediate_rgba = option && strcmp(option, "1") == 0;
    }
    s_gpu.attr[3].type = immediate_rgba ? 4 : 0;
    s_gpu.attr[3].size = 4;
    s_gpu.attr[3].offset = 16;
    s_gpu.attr[9].type = 2; s_gpu.attr[9].size = 2;   /* texcoord0 float2 */
    s_gpu.attr[9].offset = 20;
    s_gpu.attr[0].stride = s_gpu.attr[3].stride = s_gpu.attr[9].stride =
        IMM_VERTEX_DWORDS * 4;

    for (i = 0; i < s_gpu.imm_count && i < NV_MAX_INDICES; i++)
        s_gpu.idx[i] = (uint16_t)i;
    s_gpu.idx_count = i;

    /* fetch_attr bounds-checks against inline_count dwords. */
    s_gpu.inline_count = s_gpu.imm_count * IMM_VERTEX_DWORDS;
    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
    s_gpu.inline_count = 0;
}

/* A vertex is complete: append it in the layout draw_immediate describes. */
static void imm_emit_vertex(void)
{
    uint32_t at = s_gpu.imm_count * IMM_VERTEX_DWORDS;

    if (!s_gpu.prim || at + IMM_VERTEX_DWORDS > NV_MAX_INLINE)
        return;
    memcpy(&s_gpu.inline_buf[at],     s_gpu.imm_pos, 4 * sizeof(float));
    memcpy(&s_gpu.inline_buf[at + 4], &s_gpu.imm_diffuse, sizeof(uint32_t));
    memcpy(&s_gpu.inline_buf[at + 5], s_gpu.imm_tex, 2 * sizeof(float));
    s_gpu.imm_count++;
}

/* The immediate-mode writes. Returns 1 if `method` was one of them.
 *
 * Split out because it is a range test against five separate bases, and that
 * reads better than five more cases in an already long switch.
 */
static int imm_vertex_method(uint32_t method, uint32_t param)
{
    union { uint32_t u; float f; } v;
    v.u = param;

    if (method >= NV097_SET_VERTEX4F && method < NV097_SET_VERTEX4F + 16) {
        uint32_t c = (method - NV097_SET_VERTEX4F) / 4;
        s_gpu.imm_pos[c] = v.f;
        if (c == 3)                      /* w completes the vertex */
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX3F && method < NV097_SET_VERTEX3F + 12) {
        uint32_t c = (method - NV097_SET_VERTEX3F) / 4;
        s_gpu.imm_pos[c] = v.f;
        if (c == 2) {                    /* z completes it, w is implicitly 1 */
            s_gpu.imm_pos[3] = 1.0f;
            imm_emit_vertex();
        }
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2F_M
            && method < NV097_SET_VERTEX_DATA2F_M + NV_VERTEX_ATTRS * 8) {
        uint32_t off = method - NV097_SET_VERTEX_DATA2F_M;
        if (off / 8 == 9)                /* attribute 9 is texture coord 0 */
            s_gpu.imm_tex[(off % 8) / 4] = v.f;
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4F_M
            && method < NV097_SET_VERTEX_DATA4F_M + NV_VERTEX_ATTRS * 16) {
        uint32_t off = method - NV097_SET_VERTEX_DATA4F_M;
        uint32_t attr = off / 16, c = (off % 16) / 4;
        if (attr == 0) {
            s_gpu.imm_pos[c] = v.f;
            if (c == 3)
                imm_emit_vertex();
        } else if (attr == 9 && c < 2) {
            s_gpu.imm_tex[c] = v.f;
        }
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4UB
            && method < NV097_SET_VERTEX_DATA4UB + NV_VERTEX_ATTRS * 4) {
        if ((method - NV097_SET_VERTEX_DATA4UB) / 4 == 3)   /* diffuse */
            s_gpu.imm_diffuse = param;
        return 1;
    }
    return 0;
}
void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param)
{
    static uint32_t semaphore_handle, semaphore_offset;
    static int inited;
    static int trace_vertex_shader = -1, verbose_methods;
    if (trace_vertex_shader < 0) {
        trace_vertex_shader = getenv("RECOMP_VSH_TRACE") != NULL;
        verbose_methods = getenv("RECOMP_PB_EXEC_VERBOSE") != NULL;
    }
    int vertex_upload_handled = subch == 0
        && nv2a_vp_upload(&s_gpu.vertex_program, method, param);
    if(subch==0 && nv2a_rc_upload(&s_gpu.combiner,method,param)) return;
    if(subch==0 && method>=0x1b00 && method<=0x1bfc) {
        update_texture_stage(method,param);
        return;
    }

    /* Preserve the actual fixed-function position state. These methods used
     * to be counted as unhandled, leaving normalized UI quads near (0,0). */
    if (method >= 0x0680u && method < 0x06C0u) {
        unsigned slot = (method - 0x0680u) / 4;
        memcpy(&s_gpu.composite[slot], &param, sizeof(param));
        s_gpu.composite_written |= 1u << slot;
        return;
    }
    if (method >= 0x0A20u && method < 0x0A30u) {
        unsigned slot = (method - 0x0A20u) / 4;
        memcpy(&s_gpu.viewport_offset[slot], &param, sizeof(param));
        s_gpu.viewport_written |= 1u << slot;
        return;
    }
    if (method == 0x1E94u) {
        s_gpu.transform_mode = param;
        s_gpu.transform_mode_known = 1;
    }
    if (method == 0x0328u) s_gpu.skin_mode = param;

    /* Shader programs reuse the same upload slots. A frequency summary keeps
     * only the last word written to each method and can therefore splice two
     * different programs into one impossible program. Keep this deliberately
     * narrow trace available for title bring-up so upload order, load/start
     * boundaries and execution mode survive in the log. */
    if (trace_vertex_shader
            && ((method >= 0x0B00u && method < 0x0C00u)
             || (method >= 0x0A20u && method < 0x0A30u)
             || (method >= 0x0AF0u && method < 0x0B00u)
             || method == NV097_SET_BEGIN_END
             || (method >= 0x1E94u && method <= 0x1EA4u))) {
        fprintf(stderr, "  [VSH] subch %u method 0x%04X = 0x%08X\n",
                subch, method, param);
    }

    /* These methods have already updated the active vertex state. Preserve
     * ordered tracing above, but do not also report them as missing renderer
     * behavior. Unknown methods must still reach the unhandled accounting. */
    if (vertex_upload_handled
            || (subch == 0 && (method == 0x1E94u || method == 0x0328u)))
        return;

    if (!inited) {
        inited = 1;
        s_gpu.min_x = s_gpu.min_y = 1e30f;
        s_gpu.max_x = s_gpu.max_y = -1e30f;
    }
    /* Bring-up: the first parameters each surface method carries. A wrong
     * pitch or clip is indistinguishable from a method never arriving unless
     * the values are visible. */
    if (verbose_methods) {
        static int shown[8];
        int slot = -1;
        switch (method) {
        case NV097_SET_SURFACE_CLIP_HORIZONTAL: slot = 0; break;
        case NV097_SET_SURFACE_CLIP_VERTICAL:   slot = 1; break;
        case NV097_SET_SURFACE_FORMAT:          slot = 2; break;
        case NV097_SET_SURFACE_PITCH:           slot = 3; break;
        case NV097_SET_SURFACE_COLOR_OFFSET:    slot = 4; break;
        case NV097_SET_COLOR_CLEAR_VALUE:       slot = 5; break;
        case NV097_CLEAR_SURFACE:               slot = 6; break;
        default: break;
        }
        if (slot >= 0 && shown[slot]++ < 4)
            fprintf(stderr, "  [GPU] subch %u method 0x%04X param 0x%08X\n",
                    subch, method, param);
    }

    /* D3D binds its context-pattern object on subchannel 5. Its colour0
     * method writes the real PGRAPH_PATT_COLOR0 register, which the
     * push-buffer allocator reads back as a hardware progress/coherency
     * handshake. Dropping all non-3D subchannels leaves that register zero
     * and strands the CPU in sub_0022BE80 after the first submission. */
    if (subch == 5 && method == 0x0310u) {
        volatile uint32_t *patt = (volatile uint32_t *)(
            (uintptr_t)0xFD400B10u + xbox_GetMemoryOffset());
        *patt = param;
        return;
    }

    if (subch != 0) {                      /* 3D class lives on subchannel 0 */
        note_unhandled(method, param);
        return;
    }
    switch (method) {
    case 0x01A4: /* SET_CONTEXT_DMA_SEMAPHORE: object handle, not an address */
        semaphore_handle = param;
        return;
    case 0x1D6C: /* SET_SEMAPHORE_OFFSET */
        semaphore_offset = param;
        return;
    case 0x1D70: { /* BACK_END_WRITE_SEMAPHORE_RELEASE */
        uintptr_t memory = (uintptr_t)xbox_GetMemoryOffset();
        const uint32_t *ramin = (const uint32_t *)(memory + 0xFD700000u);
        uint32_t ramht = *(volatile uint32_t *)(memory + 0xFD002210u);
        uint32_t channel = *(volatile uint32_t *)(memory + 0xFD003204u) & 31u;
        uint32_t instance, physical;
        if (!nv2a_dma_instance(ramin, 0x100000, ramht, semaphore_handle,
                              channel, &instance)
                || !nv2a_dma_release_address(ramin + instance / 4,
                    semaphore_offset, XBOX_CONTIG_SIZE, &physical)) {
            static unsigned errors;
            if (errors++ < 4)
                fprintf(stderr, "[SEMAPHORE] rejected handle=%08X offset=%08X\n",
                        semaphore_handle, semaphore_offset);
            note_unhandled(method, param);
            return;
        }
        /* Raster operations are synchronous here. Publish after preceding
         * work, not on a timer or from a truncated PGRAPH reference. */
        MemoryBarrier();
        *(volatile uint32_t *)(memory + XBOX_CONTIG_BASE + physical) = param;
        if (getenv("RECOMP_SEMAPHORE_TRACE")) {
            static unsigned shown;
            if (shown++ < 16)
                fprintf(stderr, "[SEMAPHORE] handle=%08X instance=%05X "
                        "destination=%08X value=%08X\n", semaphore_handle,
                        instance, XBOX_CONTIG_BASE + physical, param);
        }
        return;
    }
    case NV097_NO_OPERATION:
        /* A non-zero Kelvin NOP is an Xbox software method. Hardware traps it
         * and raises PGRAPH ERROR/NOTIFICATION; the D3D ISR decodes the
         * payload. Treating it as an inert method leaves D3D's flip and
         * push-buffer bookkeeping permanently stale. */
        if (param)
            xbox_Nv2aQueueSoftwareMethod(subch, param);
        break;

    case NV097_WAIT_FOR_IDLE:
        /* This executor is synchronous, so all work seen before this method
         * is already complete. */
        break;

    case NV097_SET_SURFACE_CLIP_HORIZONTAL:
        s_gpu.clip_x = param & 0xFFFF;
        s_gpu.clip_w = (param >> 16) & 0xFFFF;
        break;
    case NV097_SET_SURFACE_CLIP_VERTICAL:
        s_gpu.clip_y = param & 0xFFFF;
        s_gpu.clip_h = (param >> 16) & 0xFFFF;
        break;
    case NV097_SET_SURFACE_FORMAT:
        s_gpu.format = param;
        break;
    case NV097_SET_SURFACE_PITCH:
        s_gpu.pitch = param & 0xFFFF;
        s_gpu.zeta_pitch = param >> 16;
        break;
    case 0x0198: s_gpu.zeta_handle = param; return;
    case 0x0214: s_gpu.zeta_offset = param; return;
    case 0x0300: s_gpu.alpha_enabled = param != 0; return;
    case 0x033C: s_gpu.alpha_func = param; return;
    case 0x0340: s_gpu.alpha_ref = param & 0xffu; return;
    case 0x037C: s_gpu.shade_mode = param; return;
    case 0x030C: s_gpu.depth_enabled = param != 0; return;
    case 0x0354: s_gpu.depth_func = param; return;
    case 0x035C: s_gpu.depth_write = param != 0; return;
    case 0x0394:
        memcpy(&s_gpu.depth_min, &param, sizeof(param));
        s_gpu.depth_range_written |= 1;
        return;
    case 0x0398:
        memcpy(&s_gpu.depth_max, &param, sizeof(param));
        s_gpu.depth_range_written |= 2;
        return;
    case 0x1D78: s_gpu.depth_clamp = (param & 0xf0u) == 0x10u; return;
    case 0x1D8C: s_gpu.clear_zeta = param; return;
    case NV097_SET_SURFACE_COLOR_OFFSET:
        s_gpu.color_offset = param;
        break;
    case NV097_SET_COLOR_CLEAR_VALUE:
        s_gpu.clear_color = param;
        break;
    case NV097_SET_CLEAR_RECT_HORIZONTAL:
        s_gpu.clear_x0 = param & 0xFFFFu;
        s_gpu.clear_x1 = param >> 16;
        s_gpu.clear_rect_valid |= 1u;
        break;
    case NV097_SET_CLEAR_RECT_VERTICAL:
        s_gpu.clear_y0 = param & 0xFFFFu;
        s_gpu.clear_y1 = param >> 16;
        s_gpu.clear_rect_valid |= 2u;
        break;
    case NV097_SET_COLOR_MASK: {
        static int honor_mask = -1;
        if (honor_mask < 0) {
            const char *option = getenv("RECOMP_NV2A_COLOR_MASK");
            honor_mask = option && strcmp(option, "1") == 0;
        }
        if (honor_mask) s_gpu.color_write_disabled = ~nv2a_color_write_mask(param);
        else note_unhandled(method, param);
        return;
    }
    case NV097_SET_BLEND_COLOR: {
        static int allow_constant_alpha = -1;
        if (allow_constant_alpha < 0) {
            const char *option = getenv("RECOMP_NV2A_CONSTANT_ALPHA_BLEND");
            allow_constant_alpha = option && strcmp(option, "1") == 0;
        }
        if (allow_constant_alpha) {
            s_gpu.blend_color = param;
            s_gpu.blend_constant_alpha = 1;
        } else note_unhandled(method, param);
        return;
    }
    case NV097_SET_BLEND_EQUATION:
        s_gpu.blend_equation = param;
        if (!s_gpu.blend_constant_alpha || param != NV097_BLEND_FUNC_ADD)
            note_unhandled(method, param);
        return;
    case NV097_SET_BLEND_ENABLE:
        s_gpu.blend_enable = param != 0;
        break;
    case NV097_SET_BLEND_FUNC_SFACTOR:
        s_gpu.blend_sfactor = param;
        break;
    case NV097_SET_BLEND_FUNC_DFACTOR:
        s_gpu.blend_dfactor = param;
        break;
    case NV097_CLEAR_SURFACE:
        clear_surface(param);
        break;

    case NV097_SET_BEGIN_END:
        if (param) {
            s_gpu.prim = param;
            s_gpu.idx_count = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        } else {
            /* Three ways a batch can have arrived, and only one is in use at
             * a time: vertices completed by SET_VERTEX4F, a payload written
             * with INLINE_ARRAY, or indices into the title's own arrays. */
            if (s_gpu.imm_count)
                draw_immediate();
            else if (s_gpu.inline_count)
                draw_inline_array();
            else
                draw_primitive();
            s_gpu.prim = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        }
        break;

    case NV097_INLINE_ARRAY:
        /* Vertex data, not a pointer to it. Buffered rather than decoded here
         * because the format is only fully known at END. */
        if (s_gpu.prim && s_gpu.inline_count < NV_MAX_INLINE)
            s_gpu.inline_buf[s_gpu.inline_count++] = param;
        break;

    case NV097_DRAW_ARRAYS: {
        /* The method this title actually draws with, and the reason the
         * executor reported zero draws while geometry was being submitted the
         * whole time: BEGIN_END arrived, END arrived, and in between came a
         * run description rather than the index list the draw path wanted, so
         * every batch ended with idx_count == 0 and was dropped in silence.
         *
         * Expanded into indices because that is what the rasteriser consumes,
         * and an implicit run is just the indices start..start+count-1. */
        uint32_t start = param & 0x00FFFFFFu;
        uint32_t count = ((param >> 24) & 0xFFu) + 1u;
        uint32_t i;

        if (!s_gpu.prim)
            break;
        for (i = 0; i < count && s_gpu.idx_count < NV_MAX_INDICES; i++)
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(start + i);
        break;
    }

    case NV097_ARRAY_ELEMENT16:
        /* Two 16-bit indices per parameter word. */
        if (s_gpu.prim && s_gpu.idx_count + 2 <= NV_MAX_INDICES) {
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param & 0xFFFF);
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param >> 16);
        }
        break;
    case NV097_SET_TEXTURE_OFFSET:
        /* A texture offset is a DMA-object offset, exactly like a surface or a
         * vertex array offset -- physical, and reachable only through the
         * contiguous window when it names contiguous memory. */
        s_gpu.tex.offset = dma_resolve(param);
        record_tex_reg(method, param);
        break;

    case NV097_SET_FLIP_READ:
        s_gpu.flip_read = param;
        return;

    case NV097_SET_FLIP_WRITE:
        s_gpu.flip_write = param;
        return;

    case NV097_SET_FLIP_MODULO:
        s_gpu.flip_modulo = param;
        return;

    case NV097_FLIP_INCREMENT_WRITE:
        s_gpu.flip_write = s_gpu.flip_modulo
                         ? (s_gpu.flip_write + 1) % s_gpu.flip_modulo
                         : s_gpu.flip_write + 1;
        s_gpu.flips++;
        return;

    case NV097_FLIP_STALL:
        /* The stall ends when the buffer being read is the one just finished.
         * There is no scanout here to wait for, so that is now. */
        s_gpu.flip_read = s_gpu.flip_write;
        /* Scan out the buffer which actually received the completed frame.
         * A double-buffered title may select and clear its next backbuffer
         * before FLIP_STALL arrives. Following color_offset from that clear
         * shows an entirely valid black next frame while the finished pixels
         * remain in drawn_offset. Hardware flips the completed front buffer,
         * so make the framebuffer window follow the same surface here. */
        if (s_gpu.drawn_offset && s_gpu.drawn_pitch) {
            xbox_FramebufferWindowPresent(dma_resolve(s_gpu.drawn_offset),
                                          s_gpu.drawn_pitch);
        }
        /* And this is a completed swap, which is what a title's own swap
         * counter counts -- see xbox_Nv2aFrameCounterFlip. */
        xbox_Nv2aFrameCounterFlip();
        if (getenv("RECOMP_PB_EXEC_VERBOSE")) {
            static unsigned n;
            if (n++ < 8) {
                fprintf(stderr, "  [GPU] flip %u: read=%u write=%u\n",
                        s_gpu.flips, s_gpu.flip_read, s_gpu.flip_write);
                fflush(stderr);
            }
        }
        return;

    case NV097_SET_TEXTURE_FORMAT:
        s_gpu.tex.color = (param >> 8) & 0xFF;
        /* A swizzled texture carries its own dimensions here, as log2 in
         * BASE_SIZE_U/V (nv2a_regs.h: 0x00F00000 / 0x0F000000). It has to:
         * SET_TEXTURE_IMAGE_RECT describes a linear image, and a title that
         * only uses swizzled textures never sends one -- this title sends it
         * once and sets a format 3,176 times. Without this the width and
         * height stayed zero and nothing was ever sampled. */
        if (tex_size_from_format((param >> 8) & 0xFF)) {
            s_gpu.tex.width  = 1u << ((param >> 20) & 0xF);
            s_gpu.tex.height = 1u << ((param >> 24) & 0xF);
        }
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_ADDRESS:
        /* Four bits per axis. 1 is wrap, 3 is clamp-to-edge; the rest (mirror,
         * border) fall back to clamp, which is wrong at an edge rather than
         * wrong everywhere. */
        s_gpu.tex.addr_u =  param        & 0xF;
        s_gpu.tex.addr_v = (param >>  8) & 0xF;
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_CONTROL1:
        /* Pitch lives in the top half. Only meaningful for a linear format; a
         * swizzled texture has no pitch because it has no rows. */
        s_gpu.tex.pitch = param >> 16;
        record_tex_reg(method, param);
        break;

    case NV097_SET_TEXTURE_IMAGE_RECT:
        s_gpu.tex.width  = param >> 16;
        s_gpu.tex.height = param & 0xFFFF;
        record_tex_reg(method, param);
        break;

    default:
        if (method >= NV_TEX_FIRST && method <= NV_TEX_LAST)
            record_tex_reg(method, param);
        if (method >= NV097_SET_VERTEX_DATA_ARRAY_OFFSET
                && method < NV097_SET_VERTEX_DATA_ARRAY_OFFSET + NV_VERTEX_ATTRS * 4) {
            /* Resolved here, once, so every consumer -- the rasteriser's
             * attribute reads and the diagnostics alike -- sees the same
             * address. A vertex array offset is a DMA-object offset exactly
             * like a surface offset: physical, and addressable only through
             * the window when it names contiguous memory. */
            s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_OFFSET) / 4].offset =
                dma_resolve(param);
        } else if (method >= NV097_SET_VERTEX_DATA_ARRAY_FORMAT
                && method < NV097_SET_VERTEX_DATA_ARRAY_FORMAT + NV_VERTEX_ATTRS * 4) {
            VertexAttr *a = &s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_FORMAT) / 4];
            a->type   =  param        & 0x0F;
            a->size   = (param >> 4)  & 0x0F;
            a->stride = (param >> 8)  & 0xFF;
        } else if (!imm_vertex_method(method, param)) {
            note_unhandled(method, param);
        }
        break;
    }
}

/* Find where the title actually wrote its quad.
 *
 * The GPU is pointed at a buffer that stays zero, which says the data went
 * somewhere else -- and the only way to find somewhere else is to look for the
 * data. A screen-space quad for a 640x480 target contains 640.0f and 480.0f as
 * floats, which is a distinctive enough pair to search guest RAM for. Whatever
 * address that turns up is where the title's writes are landing, and the
 * difference from the programmed offset is the bug. */
static void find_quad_vertices(void)
{
    const uint32_t W = 0x44200000u;   /* 640.0f */
    const uint32_t H = 0x43F00000u;   /* 480.0f */
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for 640.0f/480.0f pairs...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 8 && hits < 12; i++) {
        if (ram[i] != W && ram[i] != H)
            continue;
        /* Both values within a few words of each other: a lone 640.0f is
         * common, the pair much less so. */
        {
            int has_w = 0, has_h = 0;
            uint32_t k;
            for (k = 0; k < 8; k++) {
                if (ram[i + k] == W) has_w = 1;
                if (ram[i + k] == H) has_h = 1;
            }
            if (!has_w || !has_h)
                continue;
        }
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 8; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 8;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none found -- the quad is not in RAM in"
                        " that form\n");
    fflush(stderr);
}

/* Locate NaN-filled transform matrices in guest RAM.
 *
 * A matrix arriving as NaN says the maths went wrong somewhere upstream, and
 * the only way to find where is to find the matrix and watch who writes it.
 * Three consecutive real-indefinite values is a distinctive enough signature:
 * ordinary data does not contain runs of 0xFFC00000. */
static void find_nan_matrices(void)
{
    const uint32_t NAN_NEG = 0xFFC00000u;
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for NaN matrices...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 20 && hits < 10; i++) {
        if (ram[i] != NAN_NEG || ram[i + 1] != NAN_NEG || ram[i + 2] != NAN_NEG)
            continue;
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 16; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 16;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none in RAM -- the NaNs are computed into"
                        " registers, not stored\n");
    fflush(stderr);
}

/* Print guest dwords named by RECOMP_PEEK, as hex and as float.
 *
 * Chasing a value backwards means reading it, and a value that is only wrong
 * for one frame in a thousand cannot be caught by stopping. Both
 * interpretations are printed because the question is usually "is this a
 * pointer or a number", and guessing wrong costs a run. */
static void peek_addresses(void)
{
    const char *spec = getenv("RECOMP_PEEK");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256];
    char *tok, *ctx = NULL;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t va = (uint32_t)strtoul(tok, NULL, 0);
        uint32_t v;
        float f;
        if (va < 0x1000u || va >= 0x04000000u)
            continue;
        v = *(const uint32_t *)(mem + va);
        memcpy(&f, &v, 4);
        fprintf(stderr, "  [PEEK] 0x%08X = %08X  (%g)\n", va, v, f);
    }
    fflush(stderr);
}

/* Walk a pointer chain and print every step.
 *
 * RECOMP_PEEK_CHAIN="0x1315A8,8,0x10,0" starts at that address, and for each
 * offset dereferences the current pointer and adds it. Following a chain by
 * hand costs one run per level; this costs one run for the whole chain, and
 * prints where it goes wrong when a level is null.
 */
static void peek_chain(void)
{
    const char *spec = getenv("RECOMP_PEEK_CHAIN");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256], *tok, *ctx = NULL;
    uint32_t cur = 0;
    int step = 0;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;

    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t off = (uint32_t)strtoul(tok, NULL, 0);
        if (step == 0) {
            cur = off;
            fprintf(stderr, "  [CHAIN] start 0x%08X\n", cur);
        } else {
            if (cur < 0x1000u || cur + 4 >= 0x04000000u) {
                fprintf(stderr, "  [CHAIN] step %d: 0x%08X is not a guest"
                                " pointer -- chain ends\n", step, cur);
                return;
            }
            cur = *(const uint32_t *)(mem + cur) + off;
            fprintf(stderr, "  [CHAIN] step %d: deref +0x%X -> 0x%08X\n",
                    step, off, cur);
        }
        step++;
    }
    if (cur >= 0x1000u && cur + 4 < 0x04000000u)
        fprintf(stderr, "  [CHAIN] final value at 0x%08X = 0x%08X\n",
                cur, *(const uint32_t *)(mem + cur));
    fflush(stderr);
}

void nv2a_pb_exec_report(void)
{
    if (render_cache_enabled())
        fprintf(stderr, "[RENDER-CACHE] flips=%u vertex=%llu/%llu bc1=%llu/%llu\n",
                s_gpu.flips, (unsigned long long)s_program_cache_hits,
                (unsigned long long)s_program_cache_misses,
                (unsigned long long)s_bc1_cache.hits, (unsigned long long)s_bc1_cache.misses);
    if (s_program_projective_tris || s_program_projective_rejected)
        fprintf(stderr, "[PROGRAM-PROJECTIVE] triangles=%llu rejected=%llu\n",
                (unsigned long long)s_program_projective_tris,
                (unsigned long long)s_program_projective_rejected);
    if (s_smooth_fragments)
        fprintf(stderr, "[PROJECTIVE-DIFFUSE] fragments=%llu\n",
                (unsigned long long)s_smooth_fragments);
    if (s_projective_alpha_discards)
        fprintf(stderr, "[PROJECTIVE-ALPHA] discards=%llu\n",
                (unsigned long long)s_projective_alpha_discards);
    if (s_filtered_samples)
        fprintf(stderr, "[BC1-FILTER] samples=%llu minified=%llu\n",
                (unsigned long long)s_filtered_samples, (unsigned long long)s_filtered_mips);
    if (projective_enabled())
        fprintf(stderr, "[ZETA] clears=%u pass=%llu reject=%llu writes=%llu\n",
                s_gpu.zeta_clears, (unsigned long long)s_gpu.zeta_passed,
                (unsigned long long)s_gpu.zeta_rejected, (unsigned long long)s_gpu.zeta_written);
    peek_addresses();
    peek_chain();
    if (getenv("RECOMP_FIND_NAN")) {
        /* Every report, not once: the matrix is fine early on and only turns
         * to NaN later, so a single scan at startup finds nothing and says
         * nothing. */
        find_nan_matrices();
    }
    if (getenv("RECOMP_FIND_QUAD")) {
        static int done;
        if (!done) { done = 1; find_quad_vertices(); }
    }
    int i, j;

    fprintf(stderr, "[GPU] surface 0x%08X pitch %u clip %ux%u+%u+%u"
                    " clears %u | %u unhandled methods (%d distinct)\n",
            s_gpu.color_offset, s_gpu.pitch, s_gpu.clip_w, s_gpu.clip_h,
            s_gpu.clip_x, s_gpu.clip_y, s_gpu.clears,
            s_gpu.unhandled_total, s_unhandled_count);
    fprintf(stderr, "[GPU] draws %u (%u with coordinates), %u indices;"
                    " x %.1f..%.1f  y %.1f..%.1f\n",
            s_gpu.draws, s_gpu.nonzero_draws, s_gpu.verts,
            s_gpu.min_x, s_gpu.max_x, s_gpu.min_y, s_gpu.max_y);
    /* One picture per report rather than per clear: a title clears hundreds of
     * times a second and nobody wants that many files. */
    dump_surface_bmp();

    /* Drawn and skipped separately: "nothing appeared" and "every batch needed
     * a vertex program we do not run" look identical on screen, and only one
     * of them means the rasteriser is broken. */
    fprintf(stderr, "[GPU] brightest pixel written 0x%08X\n", s_gpu.pixel_max);
    fprintf(stderr, "[GPU] %llu pixels written; draw surface 0x%08X"
                    " -> 0x%08X, clear surface 0x%08X -> 0x%08X\n",
            (unsigned long long)s_gpu.pixels, s_gpu.drawn_offset,
            dma_resolve(s_gpu.drawn_offset), s_gpu.color_offset,
            dma_resolve(s_gpu.color_offset));
    fprintf(stderr, "[GPU] rasterised %u triangles; %u batches skipped as not"
                    " screen-space, %u triangles fully off-surface\n",
            s_gpu.tris_drawn, s_gpu.batches_untransformed,
            s_gpu.tris_skipped_offscreen);

    /* And of the batches that did rasterise, how many sampled anything. A menu
     * that draws its background from one texture and its text from another
     * shows both as flat colour if either half is missing, so the split is
     * what says which half. */
    fprintf(stderr, "[GPU] batches: %u textured, %u with no texcoords,"
                    " %u with texcoords but no usable stage\n",
            s_gpu.batches_textured, s_gpu.batches_no_uv, s_gpu.batches_no_tex);
    for (i = 0; i < s_tex_use_count; i++)
        fprintf(stderr, "  [TEXUSE] 0x%08X %ux%u fmt 0x%02X%s: %u batches\n",
                s_tex_use[i].offset, s_tex_use[i].width, s_tex_use[i].height,
                s_tex_use[i].color,
                d3d8_format_dxt_block_bytes(s_tex_use[i].color) ? " dxt"
                    : d3d8_format_is_swizzled(s_tex_use[i].color) ? " swz" : " lin",
                s_tex_use[i].batches);

    if (getenv("RECOMP_TEX_STATE")) {
        uint32_t k;
        for (k = 0; k < sizeof s_tex_set / sizeof s_tex_set[0]; k++)
            if (s_tex_set[k])
                fprintf(stderr, "  [TEX] 0x%04X = 0x%08X\n",
                        (unsigned)(NV_TEX_FIRST + k * 4), s_tex_reg[k]);
    }

    /* Top ten by frequency: selection sort over a small table, once every few
     * seconds, is not worth a better algorithm.
     *
     * RECOMP_PB_UNHANDLED_ALL lists every one instead. Ten is the right
     * default -- the tail is a long list of state registers nobody needs to
     * read -- but when a title stops and the question is which method it
     * stopped on, the answer is as likely to be the one seen twice as the
     * one seen a thousand times, and ten hides it. */
    {
        int shown = getenv("RECOMP_PB_UNHANDLED_ALL") ? s_unhandled_count : 10;
    for (i = 0; i < shown && i < s_unhandled_count; i++) {
        int best = i;
        for (j = i + 1; j < s_unhandled_count; j++)
            if (s_unhandled[j].count > s_unhandled[best].count)
                best = j;
        if (best != i) {
            PbUnhandled t = s_unhandled[i];
            s_unhandled[i] = s_unhandled[best];
            s_unhandled[best] = t;
        }
        {
            /* The value as well as the count. A method nobody decoded is
             * a guess until you see what it carried: screen coordinates,
             * a 0..1 texcoord and a packed colour are told apart at a
             * glance, and that is what says which vertex encoding a title
             * is using. */
            union { uint32_t u; float f; } v;
            v.u = s_unhandled[i].last_param;
            fprintf(stderr, "  [GPU]   0x%04X x%-8u last=0x%08X (%.4f)\n",
                    s_unhandled[i].method, s_unhandled[i].count,
                    v.u, v.f);
        }
    }
    }    fflush(stderr);
}
