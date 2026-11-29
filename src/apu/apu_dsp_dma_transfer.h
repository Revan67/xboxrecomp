/* Isolated one-descriptor payload transport. Caller owns backing/descriptor
 * lifetime and synchronization. No DMA register, EOL, IRQ or ACK is changed. */
#pragma once
#include "apu_dsp_dma_descriptor.h"
#include "apu_dsp_memory.h"
#include "apu_dsp_sg.h"
static inline uint32_t mcpx_dsp_dma_host_offset(McpxDspDmaAddress a)
{
    if (a.space == 2) return 0xa000 + a.word * 4;
    if (a.space == 1) return 0x6000 + a.word * 4;
    if (a.word >= 0x1400) return 0x5000 + (a.word - 0x1400) * 4;
    return a.word * 4;
}
static inline bool mcpx_dsp_dma_transfer(DSPState *dsp, const uint32_t words[7],
                                          McpxDspResolve resolve, void *opaque,
                                          uint32_t table, uint32_t max_sge)
{
    McpxDspDmaDescriptor d;
    if (!dsp || !mcpx_dsp_dma_descriptor(dsp->is_gp, words, &d) ||
        d.offset_writeback) return false; /* payload-only API cannot commit a descriptor */
    uint64_t scratch = (uint64_t)d.scratch_base + d.scratch_offset;
    size_t bytes = (size_t)d.count * 4;
    if (scratch + bytes > UINT64_C(0x100000000)) return false;
    /* Resolve all DSP words before any transfer or write. */
    uint32_t **dest = malloc(d.count * sizeof(*dest));
    uint8_t *stage = malloc(bytes);
    if (!dest || !stage) { free(dest); free(stage); return false; }
    bool valid = true;
    for (uint32_t i = 0; i < d.count; ++i) {
        McpxDspDmaAddress a = d.data; a.word += i;
        dest[i] = mcpx_dsp_host_word(dsp, mcpx_dsp_dma_host_offset(a), 4, NULL);
        if (!dest[i]) { valid = false; break; }
        if (d.to_scratch) {
            uint32_t v = *dest[i];
            if (v > 0xffffff) { valid = false; break; }
            for (unsigned b = 0; b < 4; ++b) stage[i * 4 + b] = (uint8_t)(v >> (b * 8));
        }
    }
    if (valid) valid = mcpx_dsp_sg_transfer(resolve, opaque, table, max_sge,
                                           (uint32_t)scratch, stage, bytes, d.to_scratch);
    if (valid && !d.to_scratch) {
        for (uint32_t i = 0; i < d.count; ++i) {
            *dest[i] = (uint32_t)stage[i * 4] | ((uint32_t)stage[i * 4 + 1] << 8) |
                       ((uint32_t)stage[i * 4 + 2] << 16);
            if (d.data.space == 2) dsp->core.pram_opcache[d.data.word + i] = NULL;
        }
    }
    free(dest); free(stage);
    return valid;
}
