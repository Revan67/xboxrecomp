/* DMA unified word-address decoding. Original EP transfer helpers add 1800
 * for Y and 2800 for P. Backing limits match the implemented host apertures.
 * This is not descriptor execution or DMA completion. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef struct McpxDspDmaAddress { unsigned space; uint32_t word; } McpxDspDmaAddress;
static inline bool mcpx_dsp_dma_address(bool gp, uint32_t address,
                                         uint32_t words, McpxDspDmaAddress *out)
{
    if (!out || !words) return false;
    uint32_t base, limit;
    unsigned space;
    if (address < (gp ? 0x1000u : 0xc00u)) {
        base = 0; limit = gp ? 0x1000 : 0xc00; space = 0;
    } else if (gp && address >= 0x1400 && address < 0x1800) {
        base = 0; limit = 0x1800; space = 0; /* GP mixbuffer alias */
    } else if (address >= 0x1800 && address < (gp ? 0x2000u : 0x1900u)) {
        base = 0x1800; limit = gp ? 0x2000 : 0x1900; space = 1;
    } else if (address >= 0x2800 && address < 0x3800) {
        base = 0x2800; limit = 0x3800; space = 2;
    } else return false;
    if (words > limit - address) return false;
    out->space = space; out->word = address - base;
    return true;
}
