/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline synthetic remapping of two captured extents, NOT live ownership.
 * Never map the uncaptured logical gap 4000..7FFF or bytes beyond AFFF.
 */
#pragma once
#include "offline_backing.h"
typedef struct DspFrozenScratch {
    uint8_t low[0x4000], rings[0x3000], table[11*8];
    DspOfflineSpan spans[8];
    DspOfflineBacking backing;
} DspFrozenScratch;
static inline bool dsp_frozen_scratch_init(DspFrozenScratch *f,
    const uint8_t *low, size_t low_size, const uint8_t *rings, size_t ring_size)
{
    if (!f || !low || !rings || low_size != sizeof(f->low) || ring_size != sizeof(f->rings))
        return false;
    memset(f,0,sizeof(*f));
    memcpy(f->low,low,low_size); memcpy(f->rings,rings,ring_size);
    f->spans[0]=(DspOfflineSpan){0x1000,sizeof(f->table),f->table,false};
    for (unsigned i=0;i<7;++i) {
        unsigned logical=i<4?i:i+4;
        uint32_t physical=0x2000+i*0x1000;
        for(unsigned j=0;j<4;++j) f->table[logical*8+j]=(uint8_t)(physical>>(j*8));
        f->spans[i+1]=(DspOfflineSpan){physical,0x1000,
            i<4?f->low+i*0x1000:f->rings+(i-4)*0x1000,true};
    }
    f->backing=(DspOfflineBacking){f->spans,8};
    return dsp_offline_backing_valid(&f->backing);
}
