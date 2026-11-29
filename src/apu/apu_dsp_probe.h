/* GPL-2.0-or-later: diagnostic integration with the GPL DSP interpreter.
 * No guest DMA, register completion, output or IRQ side effects. */
#pragma once
#include "apu_state.h"
#include "dsp/dsp_exec.h"
bool mcpx_apu_dsp_probe_bootstrap(const DSPState *dsp, DspExecSnapshot *result);
