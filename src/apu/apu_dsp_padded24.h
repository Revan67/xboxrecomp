/* SPDX-License-Identifier: GPL-2.0-or-later
 * Isolated padded-24 conversion, no DMA acceptance, status or live binding.
 * Format 2/6 follows xboxdevwiki.net/DSP reverse-engineering examples;
 * synthetic tests establish implementation, not independent silicon fidelity.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline bool mcpx_dsp_padded24_decode(unsigned format,
    const uint8_t bytes[4], uint32_t *word)
{
    if (!bytes || !word || (format != 2 && format != 6)) return false;
    unsigned base = format == 2 ? 1 : 0;
    *word = (uint32_t)bytes[base] | ((uint32_t)bytes[base+1] << 8) |
            ((uint32_t)bytes[base+2] << 16);
    return true; /* pad ignored, never interpreted as a sample byte */
}
static inline bool mcpx_dsp_padded24_encode(unsigned format,
    uint32_t word, uint8_t bytes[4])
{
    if (!bytes || word > 0xffffff || (format != 2 && format != 6)) return false;
    unsigned base = format == 2 ? 1 : 0;
    bytes[0] = bytes[3] = 0;
    bytes[base] = (uint8_t)word;
    bytes[base+1] = (uint8_t)(word >> 8);
    bytes[base+2] = (uint8_t)(word >> 16);
    return true;
}
