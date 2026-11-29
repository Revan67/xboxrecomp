/* SPDX-License-Identifier: GPL-2.0-or-later
 * EXPERIMENTAL offline counter profile v1, NOT an MCPX register specification.
 * Assumptions: B2 is an inclusive up-counter limit and reloads zero; B0 is
 * an enable gate; B1 arms/disarms and writing one reloads zero. B3 reads the
 * count without advancing it. One tick per completed modeled DSP cycle.
 * No ticks while the caller does not execute, no wrap IRQ, no frame events.
 * Only B3 reads and B0/B1 (0 or 1)/B2 (24-bit) writes are accepted.
 * Must never be enabled implicitly by the live APU or strict diagnostic mode.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct McpxDspCounterExperiment {
    uint32_t limit, count;
    bool configured, enabled, armed;
} McpxDspCounterExperiment;

static inline bool mcpx_dsp_counter_experiment_read(
    const McpxDspCounterExperiment *c, uint32_t address, uint32_t *value)
{
    if (!c || !value || !c->configured || address != 0xffffb3) return false;
    *value = c->count;
    return true;
}

static inline bool mcpx_dsp_counter_experiment_write(
    McpxDspCounterExperiment *c, uint32_t address, uint32_t value)
{
    if (!c || value > 0xffffff) return false;
    if (address == 0xffffb2) {
        c->configured = true; c->limit = value; c->count = 0;
        return true;
    }
    if (!c->configured || value > 1) return false;
    if (address == 0xffffb0) { c->enabled = value != 0; return true; }
    if (address == 0xffffb1) {
        c->armed = value != 0;
        if (value) c->count = 0;
        return true;
    }
    return false;
}

static inline void mcpx_dsp_counter_experiment_advance(
    McpxDspCounterExperiment *c, uint32_t completed_cycles)
{
    if (c && c->configured && c->enabled && c->armed)
        c->count = (uint32_t)(((uint64_t)c->count + completed_cycles) %
            ((uint64_t)c->limit + 1));
}
