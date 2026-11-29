/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "offline_backing.h"
#include <stdio.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x); return 1; } } while (0)
int main(void)
{
    uint8_t table[16] = {0}, contiguous[4096], pool[4096], data[8], saved[8];
    memset(contiguous, 0x31, sizeof(contiguous)); memset(pool, 0x72, sizeof(pool));
    /* Two independent page owners; table itself lives in a third allocation. */
    table[1] = 0x20; table[9] = 0x90;
    DspOfflineSpan spans[] = {{0x1000,16,table,false},
        {0x2000,4096,contiguous,true}, {0x9000,4096,pool,true}};
    DspOfflineBacking b = {spans,3};
    CHECK(dsp_offline_backing_valid(&b));
    CHECK(dsp_offline_backing_resolve(&b,0x1000,16,false) == table);
    CHECK(!dsp_offline_backing_resolve(&b,0x1000,16,true));
    CHECK(!dsp_offline_backing_resolve(&b,0x1000,17,false));
    CHECK(!dsp_offline_backing_resolve(&b,0x80002000,1,false));
    CHECK(!dsp_offline_backing_resolve(&b,0xffffffff,2,false));
    CHECK(!dsp_offline_backing_resolve(&b,0x2000,0,false));
    CHECK(mcpx_dsp_sg_transfer(dsp_offline_backing_resolve,&b,0x1000,1,4092,data,8,false));
    for (unsigned i=0;i<8;++i) CHECK(data[i] == (i<4 ? 0x31 : 0x72));
    memset(data,0x55,8);
    CHECK(mcpx_dsp_sg_transfer(dsp_offline_backing_resolve,&b,0x1000,1,4092,data,8,true));
    for (unsigned i=0;i<4;++i) { CHECK(contiguous[4092+i] == 0x55); CHECK(pool[i] == 0x55); }
    memcpy(saved,contiguous+4088,8); spans[2].writable=false; memset(data,0x99,8);
    CHECK(!mcpx_dsp_sg_transfer(dsp_offline_backing_resolve,&b,0x1000,1,4092,data,8,true));
    CHECK(!memcmp(saved,contiguous+4088,8)); CHECK(pool[0] == 0x55);
    spans[2].physical=0x2000; CHECK(!dsp_offline_backing_valid(&b));
    CHECK(!dsp_offline_backing_resolve(&b,0x2000,1,false));
    spans[2].physical=0xfffffff0; CHECK(!dsp_offline_backing_valid(&b));
    spans[2].physical=0x9000; spans[2].host=NULL; CHECK(!dsp_offline_backing_valid(&b));
    CHECK(!dsp_offline_backing_valid(NULL));
    printf("Offline ownership backing: %u checks passed (synthetic; no live binding)\n",checks);
    return 0;
}
