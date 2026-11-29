/* SPDX-License-Identifier: GPL-2.0-or-later
 * Isolated 16-bit output-FIFO payload transport, not live APU execution.
 * Original EP P:29A/P:2B1 and Xbox DSP RE docs establish these descriptor
 * fields. Caller supplies audited FIFO/SG backing and holds lifetime/locks.
 * The gp argument MUST match the VM's processor configuration.
 * No clock, completion, IRQ, guest gate or host audio submission is simulated.
 */
#pragma once
#include "dsp/dsp_exec.h"
#include "apu_dsp_dma_address.h"
#include "apu_dsp_sg.h"

typedef struct McpxDspFifoRing {
    uint32_t table, max_sge, base, end, current;
} McpxDspFifoRing;

static inline bool mcpx_dsp_fifo16_output(DspExec *vm, bool gp,
                                         const uint32_t words[5],
                                         McpxDspResolve resolve, void *opaque,
                                         McpxDspFifoRing rings[4])
{
    if (!dsp_exec_matches_processor(vm, gp) || !words || !rings || !resolve) return false;
    for (unsigned i = 0; i < 5; ++i) if (words[i] > 0xffffff) return false;
    if (words[0] & ~0x7fffu) return false;
    uint32_t control = words[1], fifo = (control >> 5) & 15;
    bool interleave = (control & 1) != 0;
    /* Known output/16-bit/bit9=1 profile only. Unknown bits and input FIFO
     * directions are not accepted. Word 4 is unused for FIFO transport. */
    if (fifo >= 4 || (control & 0x3fff) != (0x602u | (fifo << 5) | (interleave ? 1u : 0u)))
        return false;
    uint32_t step = control >> 14;
    uint32_t channels = interleave ? (words[2] & 15) + 1 : 1;
    uint32_t blocks = interleave ? words[2] >> 4 : words[2];
    uint64_t samples = (uint64_t)blocks * channels;
    /* The RE format table requires pairs for 16-bit samples. Until skipped
     * transfer/completion behavior is verified, reject odd counts explicitly. */
    if (!samples || (samples & 1) || samples > 0x8000) return false;
    /* 0x8000 samples is a diagnostic staging budget, not a hardware limit. */
    McpxDspFifoRing *ring = &rings[fifo];
    if (ring->end <= ring->base || ring->current < ring->base || ring->current >= ring->end)
        return false; /* unsupported invalid-pointer recovery, not a clamp */
    uint8_t *stage = malloc((size_t)samples * 2);
    if (!stage) return false;
    bool valid = true;
    /* Validate every address before reading any DSP operand. In particular,
     * word-3 bit14 is not silently stripped or interpreted as Y selection. */
    for (uint32_t b = 0; b < blocks && valid; ++b) for (uint32_t c = 0; c < channels; ++c) {
        uint64_t address = (uint64_t)words[3] +
            (interleave ? (uint64_t)b + (uint64_t)c * step : (uint64_t)b * step);
        McpxDspDmaAddress a;
        if (address > 0xffffff || !mcpx_dsp_dma_address(gp, (uint32_t)address, 1, &a)) {
            valid = false; break;
        }
    }
    for (uint32_t b = 0; b < blocks && valid; ++b) for (uint32_t c = 0; c < channels; ++c) {
        uint32_t address = words[3] + (interleave ? b + c * step : b * step), v;
        McpxDspDmaAddress a;
        if (!mcpx_dsp_dma_address(gp, address, 1, &a) || !dsp_exec_read(vm, a.space, a.word, &v)) {
            valid = false; break;
        }
        size_t sample = (size_t)b * channels + c;
        stage[sample * 2] = (uint8_t)(v >> 8);
        stage[sample * 2 + 1] = (uint8_t)(v >> 16);
    }
    uint32_t next;
    if (valid) valid = mcpx_dsp_sg_ring_transfer(resolve, opaque,
        ring->table, ring->max_sge, ring->base, ring->end - ring->base,
        ring->current - ring->base, stage, (size_t)samples * 2, true, &next);
    if (valid) ring->current = ring->base + next; /* after entire data commit */
    free(stage);
    return valid;
}
