/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../../src/apu/apu_dsp_padded24.h"
#include <stdio.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    for (unsigned f=2;f<=6;f+=4) {
        for (uint32_t i=0;i<65536;++i) {
            uint32_t sample=(i<<8)|(i&255), decoded=0;
            uint8_t bytes[4]={0xff,0xff,0xff,0xff};
            CHECK(mcpx_dsp_padded24_encode(f,sample,bytes));
            unsigned base=f==2?1:0, pad=f==2?0:3;
            CHECK(bytes[pad]==0 && bytes[base]==(uint8_t)sample &&
                  bytes[base+1]==(uint8_t)(sample>>8) && bytes[base+2]==(uint8_t)(sample>>16));
            for (unsigned p=0;p<2;++p) {
                bytes[pad]=p?0xff:0;
                CHECK(mcpx_dsp_padded24_decode(f,bytes,&decoded)); CHECK(decoded==sample);
            }
        }
        uint8_t bytes[4]; uint32_t decoded=0;
        CHECK(mcpx_dsp_padded24_encode(f,0x123456,bytes));
        const uint8_t msb[]={0,0x56,0x34,0x12}, lsb[]={0x56,0x34,0x12,0};
        CHECK(!memcmp(bytes,f==2?msb:lsb,4));
        CHECK(mcpx_dsp_padded24_decode(f,bytes,&decoded)); CHECK(decoded==0x123456);
    }
    for(unsigned f=0;f<9;++f) {
        if(f==2||f==6) continue;
        uint8_t bytes[]={1,2,3,4}, saved[4]; memcpy(saved,bytes,4); uint32_t word=0xabcdef;
        CHECK(!mcpx_dsp_padded24_encode(f,1,bytes)); CHECK(!memcmp(bytes,saved,4));
        CHECK(!mcpx_dsp_padded24_decode(f,bytes,&word)); CHECK(word==0xabcdef);
    }
    uint8_t bytes[]={1,2,3,4};
    CHECK(!mcpx_dsp_padded24_encode(2,0x1000000,bytes)); CHECK(bytes[0]==1&&bytes[3]==4);
    CHECK(!mcpx_dsp_padded24_encode(6,1,NULL));
    CHECK(!mcpx_dsp_padded24_decode(2,NULL,NULL));
    printf("Padded24 conversion: %u checks passed (RE-profile tests, not silicon validation)\n",checks);
    return 0;
}
