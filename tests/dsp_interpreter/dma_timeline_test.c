/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "offline_backing.h"
#include "dma_timeline.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x); exit(1); } } while(0)
static void fixture(unsigned fault)
{
    uint8_t table[8]={0},page[4096]={0}; table[1]=0x20; page[0x800]=0x42;
    DspOfflineSpan spans[]={{0x1000,8,table,false},{0x2000,4096,page,true}};
    DspOfflineBacking b={spans,fault==1?1:2};
    DspExec *vm=dsp_exec_create(true); CHECK(vm);
    uint32_t words[]={0x4006,fault==3?0x59d2:0x59e0,6,0,0x800,0,0};
    for(unsigned i=0;i<7;++i) CHECK(dsp_exec_write(vm,0,6+i,words[i]));
    McpxDspDmaProbe p={0}; p.vm=vm;p.gp=true;p.experimental_bit9=true;p.next=6;
    p.table=0x1000;p.resolve=dsp_offline_backing_resolve;p.opaque=&b;
    DspDmaTimeline t={0};
    CHECK(mcpx_dsp_dma_probe_write(&p,0xffffd6,1));
    CHECK(dsp_dma_timeline_tick(&t,&p,100)); CHECK(t.phase==1&&t.ticks==0);
    uint32_t value;
    for(unsigned i=0;i<100;++i) { CHECK(mcpx_dsp_dma_probe_read(&p,0xffffd6,&value)); CHECK(value==16); }
    CHECK(t.ticks==0&&p.serviced==0&&p.status==0);
    CHECK(dsp_dma_timeline_tick(&t,&p,0)); CHECK(t.ticks==0);
    CHECK(mcpx_dsp_dma_probe_write(&p,0xffffd6,2));
    CHECK(dsp_dma_timeline_tick(&t,&p,99)); CHECK(t.phase==0&&p.status==0&&p.serviced==0);
    CHECK(mcpx_dsp_dma_probe_write(&p,0xffffd6,1));
    CHECK(dsp_dma_timeline_tick(&t,&p,0)); CHECK(t.phase==1&&t.ticks==0);
    CHECK(mcpx_dsp_dma_probe_write(&p,0xffffd6,3));
    CHECK(dsp_dma_timeline_tick(&t,&p,999)); CHECK(t.ticks==0);
    CHECK(mcpx_dsp_dma_probe_write(&p,0xffffd6,4));
    CHECK(dsp_dma_timeline_tick(&t,&p,6)); CHECK(t.phase==1&&p.serviced==0);
    CHECK(dsp_dma_timeline_tick(&t,&p,1)==(fault!=3));
    if(fault==3) { CHECK(p.failed&&p.status==0x400&&!p.serviced); dsp_exec_destroy(vm);return; }
    CHECK(t.phase==2&&t.count==6&&p.running);
    if(fault==2) CHECK(dsp_exec_write(vm,0,8,7));
    CHECK(dsp_dma_timeline_tick(&t,&p,5)); CHECK(p.serviced==0&&p.status==0);
    CHECK(dsp_dma_timeline_tick(&t,&p,1)==(fault==0));
    CHECK(p.serviced==(fault==0?1:0)); CHECK(p.status==(fault==0?0x80:0x400));
    CHECK(!p.running); CHECK(dsp_exec_read(vm,0,0,&value)); CHECK(value==(fault==0?0x42:0));
    dsp_exec_destroy(vm);
}
int main(void) { for(unsigned i=0;i<4;++i) fixture(i); printf("timeline: %u checks passed; NOT hardware timing\n",checks);return 0; }
