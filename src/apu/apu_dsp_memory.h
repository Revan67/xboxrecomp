/* DSP host apertures, not an instruction interpreter.
 * Word/address geometry: MCPX GP/EP windows; 24-bit words: DSP56300FM.
 * X:c00 aliases the GP mixbuffer also exposed at host offset 0x5000.
 */
#pragma once
#include "apu_state.h"

static inline uint32_t *mcpx_dsp_host_word(DSPState *dsp, uint32_t offset,
                                          unsigned size, bool *program)
{
    if (program) *program = false;
    if (!dsp || size != 4 || (offset & 3)) return NULL;
    dsp_core_t *c = &dsp->core;
    unsigned xwords = dsp->is_gp ? 0x1000 : 0xc00;
    unsigned ywords = dsp->is_gp ? 0x800 : 0x100;
    if (offset < xwords * 4) {
        unsigned word = offset / 4;
        return word >= 0xc00 ? &c->mixbuffer[word - 0xc00] : &c->xram[word];
    }
    if (dsp->is_gp && offset >= 0x5000 && offset < 0x6000)
        return &c->mixbuffer[(offset - 0x5000) / 4];
    if (offset >= 0x6000 && offset < 0x6000 + ywords * 4)
        return &c->yram[(offset - 0x6000) / 4];
    if (offset >= 0xa000 && offset < 0xe000) {
        if (program) *program = true;
        return &c->pram[(offset - 0xa000) / 4];
    }
    return NULL;
}

static inline bool mcpx_dsp_host_write(DSPState *dsp, uint32_t offset,
                                       unsigned size, uint32_t value)
{
    bool program;
    uint32_t *word = mcpx_dsp_host_word(dsp, offset, size, &program);
    /* Do not silently accept malformed words or unsupported apertures. */
    if (!word || (value & 0xff000000u)) return false;
    *word = value;
    if (program) dsp->core.pram_opcache[(offset - 0xa000) / 4] = NULL;
    return true;
}
