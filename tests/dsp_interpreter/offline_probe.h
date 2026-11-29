/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline-only peripheral composition and bounded access tracing.
 * No physical backing, automatic frame events, implicit DMA service or live binding.
 */
#pragma once
#include "dsp_exec.h"
#include "../../src/apu/apu_dsp_dma_probe.h"
#include "../../src/apu/apu_dsp_counter_experiment.h"
#include <stdio.h>

typedef struct DspOfflineProbe {
    McpxDspDmaProbe dma;
    McpxDspCounterExperiment counter;
    bool experimental_counter;
    bool experimental_halt, halt_requested;
    bool experimental_single_frame;
    unsigned frame_events;
    FILE *trace;
    uint64_t accesses, rejected, counter_reads, counter_writes, completed_cycles;
} DspOfflineProbe;

/* Explicit experimental stimulus, not a scheduler or hardware timing claim.
 * One event per probe, only while parked and not faulted. No ticks elapse.
 * Frame indication and halt release are logged separately from DMA status. */
static inline bool dsp_offline_probe_single_frame(DspOfflineProbe *p)
{
    if (!p || !p->dma.vm || !p->experimental_single_frame ||
        !p->experimental_halt || !p->halt_requested || p->frame_events) return false;
    DspExecSnapshot s = {0}; dsp_exec_snapshot(p->dma.vm, &s);
    if (s.faulted) return false;
    p->dma.status |= 2;
    if (p->trace) fprintf(p->trace, "EXPERIMENTAL frame-indication pc=%06X completed_cycles=%llu C5=%06X\n",
        s.pc, (unsigned long long)p->completed_cycles, p->dma.status);
    p->halt_requested = false;
    ++p->frame_events;
    if (p->trace) fprintf(p->trace, "EXPERIMENTAL halt-release pc=%06X event=1 no_elapsed_ticks no_DMA_service NOT_completion\n", s.pc);
    return true;
}

static inline void dsp_offline_probe_trace(DspOfflineProbe *p, bool write,
    uint32_t address, uint32_t value, bool accepted)
{
    ++p->accesses;
    if (!accepted) ++p->rejected;
    if (p->trace && (p->accesses <= 256 || !accepted)) {
        DspExecSnapshot s = {0}; dsp_exec_snapshot(p->dma.vm, &s);
        fprintf(p->trace, "peripheral %s pc=%06X completed_cycles=%llu address=%06X value=%06X accepted=%d\n",
            write ? "write" : "read", s.pc,
            (unsigned long long)p->completed_cycles, address, value, accepted);
    }
}

static inline bool dsp_offline_probe_read(void *opaque, uint32_t address, uint32_t *value)
{
    DspOfflineProbe *p = opaque;
    if (!p || !value) return false;
    uint32_t v = 0;
    bool counter = p->experimental_counter &&
        mcpx_dsp_counter_experiment_read(&p->counter, address, &v);
    bool accepted = counter || mcpx_dsp_dma_probe_read(&p->dma, address, &v);
    if (counter) ++p->counter_reads;
    if (accepted) *value = v;
    dsp_offline_probe_trace(p, false, address, v, accepted);
    return accepted;
}

static inline bool dsp_offline_probe_write(void *opaque, uint32_t address, uint32_t value)
{
    DspOfflineProbe *p = opaque;
    if (!p) return false;
    bool counter = p->experimental_counter &&
        mcpx_dsp_counter_experiment_write(&p->counter, address, value);
    /* Experimental offline park only: no wake, frame, status or IRQ event. */
    bool halt = p->experimental_halt && address == 0xffffc4 && value == 1;
    bool accepted = counter || halt || mcpx_dsp_dma_probe_write(&p->dma, address, value);
    if (halt) p->halt_requested = true;
    if (counter) ++p->counter_writes;
    dsp_offline_probe_trace(p, true, address, value, accepted);
    return accepted;
}

static inline bool dsp_offline_probe_step(DspOfflineProbe *p)
{
    if (!p || !p->dma.vm || p->halt_requested) return false;
    DspExecSnapshot before = {0}, after = {0};
    dsp_exec_snapshot(p->dma.vm, &before);
    if (!dsp_exec_step(p->dma.vm)) return false;
    dsp_exec_snapshot(p->dma.vm, &after);
    uint32_t delta = after.cycles - before.cycles; /* handles 32-bit counter wrap */
    p->completed_cycles += delta;
    if (p->experimental_counter)
        mcpx_dsp_counter_experiment_advance(&p->counter, delta);
    return true;
}
