/* Narrow original-title descriptor validation, not a DMA engine.
 * Only the narrow padded-24-bit diagnostic control profile is accepted. Unknown controls
 * fail rather than inheriting an emulator's permissive/placeholder behavior. */
#pragma once
#include "apu_dsp_dma_address.h"
typedef struct McpxDspDmaDescriptor {
    uint32_t next, control, count, scratch_offset, scratch_base, scratch_limit;
    McpxDspDmaAddress data;
    bool to_scratch, end_of_list, circular, offset_writeback;
    unsigned sample_format;
} McpxDspDmaDescriptor;
static inline bool mcpx_dsp_dma_descriptor_experiments(bool gp, const uint32_t words[7],
    McpxDspDmaDescriptor *out, bool effects_msb, bool experimental_bit9,
    bool experimental_gp_59d2)
{
    if (!words || !out) return false;
    for (unsigned i = 0; i < 7; ++i) if (words[i] > 0xffffff) return false;
    if (words[1] != 0x5be0 && words[1] != 0x5be2 &&
        words[1] != 0x5bd0 && words[1] != 0x5bd2 &&
        !(effects_msb && (words[1] == 0x4bd0 || words[1] == 0x4bd2)) &&
        !(experimental_bit9 && gp && (words[1] == 0x59e0 || words[1] == 0x59e2)) &&
        !(experimental_gp_59d2 && gp && words[1] == 0x59d2)) return false;
    if (words[0] & ~0x7fffu) return false;
    McpxDspDmaDescriptor d = {0};
    if (!mcpx_dsp_dma_address(gp, words[3], words[2], &d.data)) return false;
    d.end_of_list = (words[0] & 0x4000) != 0;
    if (!d.end_of_list) {
        McpxDspDmaAddress next;
        if (!mcpx_dsp_dma_address(gp, words[0] & 0x3fff, 7, &next)) return false;
    }
    d.next = words[0]; d.control = words[1]; d.count = words[2];
    d.sample_format = (words[1] >> 10) & 7;
    d.to_scratch = (words[1] & 2) != 0;
    d.circular = ((words[1] >> 5) & 15) == 14;
    d.offset_writeback = (words[1] & 0x10) != 0;
    d.scratch_offset = words[4]; d.scratch_base = words[5];
    d.scratch_limit = words[6];
    /* Out-of-ring initial offsets and nonzero linear bases have conflicting
     * RE descriptions. Reject these diagnostic cases instead of choosing an
     * emulator's fallback. This is an adapter limit, not a hardware legality rule. */
    if (d.circular ? d.scratch_offset > d.scratch_limit : d.scratch_base != 0)
        return false;
    *out = d;
    return true;
}
/* Separate authorization: exact GP 59D2 behaves like 5BD2. Assumption only;
 * does not enable 59D0, EP, or other unknown controls. */
static inline bool mcpx_dsp_dma_descriptor_experiment(bool gp, const uint32_t words[7],
    McpxDspDmaDescriptor *out, bool effects_msb, bool experimental_bit9)
{
    return mcpx_dsp_dma_descriptor_experiments(gp,words,out,effects_msb,experimental_bit9,false);
}
/* User-authorized GP-only approximation: exact 59E0/59E2 keep original control
 * intact but assume bit-9-clear controls behave like the accepted bit-9-set
 * counterparts (59E0/59E2 versus 5BE0/5BE2). NOT a hardware fact.
 * Existing profiles never select this approximation implicitly. */
static inline bool mcpx_dsp_dma_descriptor_profile(bool gp, const uint32_t words[7],
    McpxDspDmaDescriptor *out, bool effects_msb)
{
    return mcpx_dsp_dma_descriptor_experiment(gp, words, out, effects_msb, false);
}
/* Existing callers keep strict format-6 acceptance. Effects profile is an
 * explicit diagnostic selection, not a silent expansion of the live path. */
static inline bool mcpx_dsp_dma_descriptor(bool gp, const uint32_t words[7],
    McpxDspDmaDescriptor *out)
{
    return mcpx_dsp_dma_descriptor_profile(gp, words, out, false);
}
