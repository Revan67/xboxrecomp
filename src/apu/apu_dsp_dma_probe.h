/* GPL-2.0-or-later. Diagnostic DMA controller, not live hardware emulation.
 * Explicit service calls perform real payload copies; status reads never
 * advance transfers. FIFO transport supports only the audited 16-bit output
 * profile; counter, live FIFO consumption, reset and clock remain unsupported. */
#pragma once
#include "dsp/dsp_exec.h"
#include "apu_dsp_dma_descriptor.h"
#include "apu_dsp_sg.h"
#include "apu_dsp_fifo_transfer.h"
#include "apu_dsp_padded24.h"
typedef struct McpxDspDmaProbe {
    DspExec *vm;
    bool gp, running, failed, frozen;
    bool effects_msb; /* opt-in RE format-2 circular profile, offline only */
    bool experimental_bit9; /* explicit GP 59E0/59E2 no-extra-effect assumption */
    bool experimental_gp_59d2; /* separately selected exact circular output assumption */
    uint32_t next, start, status, table, max_sge;
    unsigned serviced;
    McpxDspResolve resolve;
    void *opaque;
    McpxDspFifoRing output[4]; /* explicit diagnostic FIFO backing, not MMIO */
} McpxDspDmaProbe;
static inline bool mcpx_dsp_dma_probe_read(void *opaque, uint32_t address, uint32_t *value)
{
    McpxDspDmaProbe *p = opaque;
    switch (address) {
    case 0xffffc5: *value = p->status; return true;
    case 0xffffd4: *value = p->next; return true;
    case 0xffffd5: *value = p->start; return true;
    case 0xffffd6: *value = (p->running ? 0x10 : 0) | (p->frozen ? 8 : 0); return true;
    case 0xffffd7: *value = 0; return true;
    default: return false;
    }
}
static inline bool mcpx_dsp_dma_probe_write(void *opaque, uint32_t address, uint32_t value)
{
    McpxDspDmaProbe *p = opaque;
    if (address == 0xffffc5 && !(value & ~0xfffu)) {
        p->status &= ~value; return true;
    }
    if (address == 0xffffd7) return value == 0; /* no unsupported configuration success */
    if (address == 0xffffd4 || address == 0xffffd5) {
        if (p->running || value > 0x7fff) return false;
        McpxDspDmaAddress a;
        if (!(value & 0x4000) && !mcpx_dsp_dma_address(p->gp, value, 5, &a)) return false;
        if (address == 0xffffd4) p->next = value;
        else p->start = value;
        return true;
    }
    if (address == 0xffffd6 && value == 1 && !p->running && !p->failed && !(p->next & 0x4000)) {
        p->running = true; return true;
    }
    if (address == 0xffffd6 && value == 2) {
        /* Service is synchronous and serialized. STOP prevents further node
         * service; it does not publish EOL or rewrite the pending pointer. */
        p->running = false; return true;
    }
    if (address == 0xffffd6 && value == 3) { p->frozen = true; return true; }
    if (address == 0xffffd6 && value == 4) { p->frozen = false; return true; }
    return false;
}
static inline bool mcpx_dsp_dma_probe_service(McpxDspDmaProbe *p)
{
    if (!p || !p->vm || !p->running || p->failed || p->frozen) return false;
    McpxDspDmaAddress a;
    uint32_t words[7]; McpxDspDmaDescriptor d;
    uint8_t *stage = NULL;
    if (!dsp_exec_matches_processor(p->vm, p->gp)) goto fail;
    if (p->serviced >= 4096 || !mcpx_dsp_dma_address(p->gp, p->next, 5, &a)) goto fail;
    for (unsigned i = 0; i < 5; ++i)
        if (!dsp_exec_read(p->vm, a.space, a.word + i, &words[i])) goto fail;
    if (((words[1] >> 5) & 15) < 4) {
        McpxDspDmaAddress next;
        if ((words[0] & ~0x7fffu) ||
            (!(words[0] & 0x4000) && !mcpx_dsp_dma_address(p->gp, words[0], 5, &next))) goto fail;
        if (!mcpx_dsp_fifo16_output(p->vm, p->gp, words, p->resolve, p->opaque, p->output)) goto fail;
        goto complete;
    }
    if (!mcpx_dsp_dma_address(p->gp, p->next, 7, &a)) goto fail;
    for (unsigned i = 5; i < 7; ++i)
        if (!dsp_exec_read(p->vm, a.space, a.word + i, &words[i])) goto fail;
    if (!mcpx_dsp_dma_descriptor_experiments(p->gp, words, &d,
            p->effects_msb, p->experimental_bit9,p->experimental_gp_59d2)) goto fail;
    uint64_t offset = (uint64_t)d.scratch_base + d.scratch_offset;
    size_t bytes = (size_t)d.count * 4;
    if (offset + bytes > UINT64_C(0x100000000)) goto fail;
    stage = malloc(bytes);
    if (!stage) goto fail;
    if (d.to_scratch) {
        for (uint32_t i = 0; i < d.count; ++i) {
            uint32_t v;
            if (!dsp_exec_read(p->vm, d.data.space, d.data.word + i, &v) || v > 0xffffff) goto fail;
            if (!mcpx_dsp_padded24_encode(d.sample_format, v, stage + i * 4)) goto fail;
        }
    }
    uint32_t next_offset = d.scratch_offset;
    if (d.circular) {
        if (!mcpx_dsp_sg_ring_transfer(p->resolve, p->opaque, p->table, p->max_sge,
                d.scratch_base, d.scratch_limit + 1, d.scratch_offset,
                stage, bytes, d.to_scratch, &next_offset)) goto fail;
    } else if (!mcpx_dsp_sg_transfer(p->resolve, p->opaque, p->table, p->max_sge,
                              (uint32_t)offset, stage, bytes, d.to_scratch)) goto fail;
    if (!d.to_scratch) {
        for (uint32_t i = 0; i < d.count; ++i) {
            uint32_t v;
            if (!mcpx_dsp_padded24_decode(d.sample_format, stage + i * 4, &v)) goto fail;
            if (!dsp_exec_write(p->vm, d.data.space, d.data.word + i, v)) goto fail;
        }
    }
    /* Descriptor aperture was validated/read before copying. Under the
     * diagnostic serialization contract this internal write cannot fault.
     * Publish offset only after data commit, then publish EOL below. */
    if (d.offset_writeback &&
        !dsp_exec_write(p->vm, a.space, a.word + 4, next_offset)) goto fail;
complete:
    free(stage);
    ++p->serviced;
    p->next = words[0];
    if (words[0] & 0x4000) { p->running = false; p->status |= 0x80; }
    return true;
fail:
    free(stage);
    p->running = false; p->failed = true; p->status |= 0x400;
    return false;
}
