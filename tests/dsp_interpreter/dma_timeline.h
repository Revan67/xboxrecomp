/* SPDX-License-Identifier: GPL-2.0-or-later
 * Authorized offline experiment, NOT MCPX timing. One descriptor word and
 * one payload word per modeled DSP cycle; seven-word scratch descriptors only.
 * Copy commits atomically after modeled payload time. Reads never tick it.
 * Caller serializes memory and ticks once after each completed instruction.
 * Start instruction consumes no transfer time; halt/freeze pause this model.
 */
#pragma once
#include "../../src/apu/apu_dsp_dma_probe.h"
typedef struct DspDmaTimeline {
    unsigned phase; /* 0 idle, 1 descriptor fetch, 2 payload */
    uint64_t ticks;
    uint32_t node, words[7], count;
    bool (*extra_transfer)(McpxDspDmaProbe *, uint32_t, const uint32_t[7], bool);
    bool extra;
} DspDmaTimeline;

static inline bool dsp_dma_timeline_fail(McpxDspDmaProbe *p, DspDmaTimeline *t)
{
    p->running = false; p->failed = true; p->status |= 0x400;
    t->phase = 0; return false;
}
static inline bool dsp_dma_timeline_tick(DspDmaTimeline *t, McpxDspDmaProbe *p,
                                        uint32_t cycles)
{
    if (p->failed) return false;
    if (!p->running) { t->phase = 0; t->ticks = 0; return true; }
    if (p->frozen) return true;
    if (!t->phase) {
        t->phase = 1; t->ticks = 0; t->node = p->next;
        return true;
    }
    if (t->node != p->next) return dsp_dma_timeline_fail(p,t);
    t->ticks += cycles;
    if (t->phase == 1 && t->ticks >= 7) {
        McpxDspDmaAddress a; McpxDspDmaDescriptor d;
        if (!dsp_exec_matches_processor(p->vm,p->gp) ||
            !mcpx_dsp_dma_address(p->gp,p->next,7,&a))
            return dsp_dma_timeline_fail(p,t);
        for (unsigned i=0;i<7;++i)
            if (!dsp_exec_read(p->vm,a.space,a.word+i,&t->words[i]))
                return dsp_dma_timeline_fail(p,t);
        t->extra = !mcpx_dsp_dma_descriptor_experiments(p->gp,t->words,&d,
                p->effects_msb,p->experimental_bit9,p->experimental_gp_59d2);
        if (t->extra && (!t->extra_transfer ||
                         !t->extra_transfer(p, t->node, t->words, false)))
            return dsp_dma_timeline_fail(p,t);
        t->count = t->extra ? t->words[2] : d.count; t->ticks -= 7; t->phase = 2;
    }
    if (t->phase == 2 && t->ticks >= t->count) {
        McpxDspDmaAddress a;
        if (!mcpx_dsp_dma_address(p->gp,p->next,7,&a)) return dsp_dma_timeline_fail(p,t);
        for (unsigned i=0;i<7;++i) {
            uint32_t word;
            if (!dsp_exec_read(p->vm,a.space,a.word+i,&word) || word != t->words[i])
                return dsp_dma_timeline_fail(p,t);
        }
        t->phase = 0; t->ticks = 0;
        if (t->extra) {
            if (!t->extra_transfer(p, t->node, t->words, true))
                return dsp_dma_timeline_fail(p,t);
            ++p->serviced;
            p->next = t->words[0];
            p->running = false;
            p->status |= 0x80;
            return true;
        }
        return mcpx_dsp_dma_probe_service(p);
    }
    return true;
}
