/* SPDX-License-Identifier: GPL-2.0-or-later. Passive shadow evidence only. */
#pragma once
#include "vp_shadow_conversion.h"
typedef struct VpShadow {
    uint32_t header[12],converted[1024];float samples[1024],peaks[32];
    unsigned instruction_reads,dma_reads,nonzero_reads,shown;
    bool published;
} VpShadow;
static void vp_shadow_read(void *opaque,uint32_t pc,uint32_t address,uint32_t value,bool instruction)
{
    VpShadow *s=opaque;unsigned index=address>0x1000?address-0x1400:address-0xc00;
    if(instruction) ++s->instruction_reads;else ++s->dma_reads;
    if(value) ++s->nonzero_reads;
    if(value && s->shown++<16)
        printf("VP-READ kind=%s pc=%06X address=%06X bin=%u sample=%u float=%.9g converted=%06X read=%06X match=%d\n",
            instruction?"instruction":"DMA",pc,address,index/32,index%32,
            s->samples[index],s->converted[index],value,value==s->converted[index]);
}
