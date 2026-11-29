/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "frozen_scratch.h"
#include <stdio.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if(!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x); return 1; } } while(0)
int main(void)
{
    DspFrozenScratch f; uint8_t low[0x4000],rings[0x3000],buffer[16];
    memset(low,0x31,sizeof(low));memset(rings,0x72,sizeof(rings));
    CHECK(!dsp_frozen_scratch_init(&f,low,sizeof(low)-1,rings,sizeof(rings)));
    CHECK(!dsp_frozen_scratch_init(&f,low,sizeof(low),rings,sizeof(rings)+1));
    CHECK(!dsp_frozen_scratch_init(&f,low,sizeof(low),NULL,sizeof(rings)));
    CHECK(dsp_frozen_scratch_init(&f,low,sizeof(low),rings,sizeof(rings)));
    for(unsigned offset=0;offset<0xb000;++offset) {
        bool present=offset<0x4000||offset>=0x8000;
        CHECK(mcpx_dsp_sg_transfer(dsp_offline_backing_resolve,&f.backing,0x1000,10,offset,buffer,1,false)==present);
        if(present) CHECK(buffer[0]==(offset<0x4000?0x31:0x72));
    }
    CHECK(!mcpx_dsp_sg_transfer(dsp_offline_backing_resolve,&f.backing,0x1000,10,0xb000,buffer,1,false));
    memset(buffer,0x99,sizeof(buffer));
    CHECK(!mcpx_dsp_sg_transfer(dsp_offline_backing_resolve,&f.backing,0x1000,10,0x3ff8,buffer,16,true));
    CHECK(f.low[0x3ff8]==0x31);
    CHECK(mcpx_dsp_sg_transfer(dsp_offline_backing_resolve,&f.backing,0x1000,10,0x8ff8,buffer,16,true));
    CHECK(f.rings[0xff8]==0x99&&f.rings[0x1000]==0x99);
    CHECK(rings[0xff8]==0x72&&rings[0x1000]==0x72);
    CHECK(!dsp_offline_backing_resolve(&f.backing,0x1000,1,true));
    printf("Frozen sparse scratch: %u checks passed; synthetic remapping only\n",checks);
    return 0;
}
