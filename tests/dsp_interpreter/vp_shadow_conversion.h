/* SPDX-License-Identifier: GPL-2.0-or-later.
 * M: signed Q1.23, saturation, nearest ties away from zero. Not hardware
 * validated. Explicit finite-only conversion for isolated capture inspection. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdbool.h>
static inline bool vp_shadow_word(float sample,uint32_t *out)
{
    if(!out || !isfinite(sample)) return false;
    double x=(double)sample*8388608.0; int32_t value;
    if(x>=8388607.0) value=8388607;
    else if(x<=-8388608.0) value=-8388608;
    else value=(int32_t)(x<0?-floor(-x+0.5):floor(x+0.5));
    *out=(uint32_t)value&0xffffff;return true;
}
