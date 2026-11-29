/* SPDX-License-Identifier: GPL-2.0-or-later
 * Synthetic experimental circular output, NOT hardware semantics. */
#include "offline_backing.h"
#include "../../src/apu/apu_dsp_dma_probe.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if(!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x); exit(1); } } while(0)
static void fixture(bool gp,bool enabled,bool deny,unsigned count)
{
    uint8_t table[16]={0},first[4096],second[4096],expected[8];
    memset(first,0xa5,sizeof(first));memset(second,0x5a,sizeof(second));
    table[1]=0x20;table[9]=0x90;
    memcpy(expected,first+4092,4);memcpy(expected+4,second,4);
    DspOfflineSpan spans[]={{0x1000,16,table,false},{0x2000,4096,first,true},{0x9000,4096,second,!deny}};
    DspOfflineBacking backing={spans,3};
    DspExec *vm=dsp_exec_create(gp);CHECK(vm);
    uint32_t descriptor[]={0x4020,0x59d2,count,0x40,6,4092,7};
    for(unsigned i=0;i<7;++i) CHECK(dsp_exec_write(vm,0,0x20+i,descriptor[i]));
    for(unsigned i=0;i<count;++i) CHECK(dsp_exec_write(vm,0,0x40+i,0x123456+i));
    McpxDspDmaProbe p={0};p.vm=vm;p.gp=gp;p.experimental_gp_59d2=enabled;
    p.next=0x20;p.running=true;p.status=2;p.resolve=dsp_offline_backing_resolve;
    p.opaque=&backing;p.table=0x1000;p.max_sge=1;
    for(unsigned i=0;i<100;++i) { uint32_t s;CHECK(mcpx_dsp_dma_probe_read(&p,0xffffc5,&s));CHECK(s==2); }
    CHECK(p.serviced==0&&p.next==0x20);
    bool success=gp&&enabled&&!deny;
    CHECK(mcpx_dsp_dma_probe_service(&p)==success);
    uint32_t offset;CHECK(dsp_exec_read(vm,0,0x24,&offset));
    CHECK(offset==(success?(6+count*4)%8:6));
    CHECK(p.serviced==(success?1:0)&&p.status==(success?0x82:0x402));
    CHECK(p.next==(success?0x4020:0x20)&&!p.running&&p.failed==!success);
    if(success) for(unsigned i=0;i<count;++i) {
        uint8_t bytes[4];CHECK(mcpx_dsp_padded24_encode(6,0x123456+i,bytes));
        for(unsigned j=0;j<4;++j) expected[(6+i*4+j)%8]=bytes[j];
    }
    CHECK(!memcmp(first+4092,expected,4)&&!memcmp(second,expected+4,4));
    CHECK(!mcpx_dsp_dma_probe_service(&p));
    dsp_exec_destroy(vm);
}
int main(void)
{
    for(unsigned gp=0;gp<2;++gp) for(unsigned enable=0;enable<2;++enable)
        for(unsigned deny=0;deny<2;++deny) { fixture(gp!=0,enable!=0,deny!=0,3);fixture(gp!=0,enable!=0,deny!=0,32); }
    uint32_t words[]={0x4020,0x59d0,32,0x40,0,0,2047};McpxDspDmaDescriptor d;
    CHECK(!mcpx_dsp_dma_descriptor_experiments(true,words,&d,true,true,true));
    words[1]=0x59d2;CHECK(!mcpx_dsp_dma_descriptor_experiment(true,words,&d,true,true));
    CHECK(mcpx_dsp_dma_descriptor_experiments(true,words,&d,false,false,true));
    CHECK(d.control==0x59d2&&d.circular&&d.offset_writeback&&d.to_scratch&&d.sample_format==6);
    const uint32_t rejected[]={0x59d0,0x59d3,0x59d6,0x49e2};
    for(unsigned i=0;i<4;++i) { words[1]=rejected[i];CHECK(!mcpx_dsp_dma_descriptor_experiments(true,words,&d,true,true,true)); }
    printf("EXPERIMENTAL GP 59D2: %u checks passed; NOT hardware validation\n",checks);return 0;
}
