/* SPDX-License-Identifier: GPL-2.0-or-later
 * Synthetic transport only. No captured firmware or live DSP execution.
 */
#include "offline_backing.h"
#include "../../src/apu/apu_dsp_dma_probe.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x); exit(1); } } while (0)
static void fixture(bool gp, unsigned format, bool output, bool enabled, bool deny, unsigned count)
{
    uint8_t table[16]={0}, first[4096], second[4096], expected[8];
    memset(first,0xa5,sizeof(first)); memset(second,0x5a,sizeof(second));
    table[1]=0x20; table[9]=0x90;
    DspOfflineSpan spans[]={{0x1000,16,table,false},{0x2000,4096,first,true},
        {0x9000,4096,second,!deny}};
    DspOfflineBacking backing={spans,3};
    for(unsigned i=0;i<8;++i) expected[i]=(uint8_t)(0x10+i*13);
    memcpy(first+4092,expected,4); memcpy(second,expected+4,4);
    DspExec *vm=dsp_exec_create(gp); CHECK(vm!=NULL);
    uint32_t control=(format==2?0x4bd0:0x5bd0)|(output?2:0);
    uint32_t descriptor[]={0x4020,control,count,0x40,6,4092,7};
    for(unsigned i=0;i<7;++i) CHECK(dsp_exec_write(vm,0,0x20+i,descriptor[i]));
    for(unsigned i=0;i<4;++i) CHECK(dsp_exec_write(vm,0,0x40+i,0x123456+i));
    McpxDspDmaProbe p={0}; p.vm=vm; p.gp=gp; p.effects_msb=enabled;
    p.next=0x20; p.running=true; p.resolve=dsp_offline_backing_resolve;
    p.opaque=&backing; p.table=0x1000; p.max_sge=1; p.status=2;
    bool success=(format!=2||enabled)&&!(output&&deny);
    CHECK(mcpx_dsp_dma_probe_service(&p)==success);
    uint32_t offset=0; CHECK(dsp_exec_read(vm,0,0x24,&offset));
    if(!success) {
        CHECK(!memcmp(first+4092,expected,4)&&!memcmp(second,expected+4,4));
        CHECK(offset==6&&p.next==0x20&&p.serviced==0&&p.failed&&!p.running);
        CHECK(p.status==0x402); /* failure, not EOL; unrelated frame bit retained */
        for(unsigned i=0;i<4;++i) { uint32_t v=0; CHECK(dsp_exec_read(vm,0,0x40+i,&v)); CHECK(v==0x123456+i); }
    } else {
        CHECK(offset==(6+count*4)%8&&p.next==0x4020&&p.serviced==1&&!p.running&&!p.failed);
        CHECK(p.status==0x82);
        if(output) {
            for(unsigned i=0;i<count;++i) {
                uint8_t bytes[4]; CHECK(mcpx_dsp_padded24_encode(format,0x123456+i,bytes));
                for(unsigned j=0;j<4;++j) expected[(6+i*4+j)%8]=bytes[j];
            }
            CHECK(!memcmp(first+4092,expected,4)&&!memcmp(second,expected+4,4));
        } else {
            for(unsigned i=0;i<count;++i) {
                uint8_t bytes[4]; for(unsigned j=0;j<4;++j) bytes[j]=expected[(6+i*4+j)%8];
                uint32_t v=0,want=0; CHECK(mcpx_dsp_padded24_decode(format,bytes,&want));
                CHECK(dsp_exec_read(vm,0,0x40+i,&v)); CHECK(v==want);
            }
        }
        CHECK(mcpx_dsp_dma_probe_write(&p,0xffffc5,0x80)); CHECK(p.status==2);
        CHECK(!mcpx_dsp_dma_probe_service(&p)); CHECK(p.serviced==1);
    }
    dsp_exec_destroy(vm);
}
int main(void)
{
    CHECK(!dsp_exec_matches_processor(NULL,false));
    CHECK(!dsp_exec_matches_processor(NULL,true));
    for(unsigned gp=0;gp<2;++gp) {
        DspExec *vm=dsp_exec_create(gp!=0); CHECK(vm!=NULL);
        CHECK(dsp_exec_matches_processor(vm,gp!=0));
        CHECK(!dsp_exec_matches_processor(vm,gp==0));
        uint32_t words[]={0x4020,0x4bd0,2,0xbff,0,0,7};
        for(unsigned i=0;i<7;++i) CHECK(dsp_exec_write(vm,0,0x20+i,words[i]));
        CHECK(dsp_exec_write(vm,0,0xbff,0x654321));
        McpxDspDmaProbe p={0}; p.vm=vm; p.gp=gp==0; p.effects_msb=true;
        p.next=0x20; p.running=true;
        CHECK(!mcpx_dsp_dma_probe_service(&p));
        CHECK(p.failed&&!p.running&&p.serviced==0&&p.next==0x20&&p.status==0x400);
        uint32_t v=0; CHECK(dsp_exec_read(vm,0,0xbff,&v)); CHECK(v==0x654321);
        DspExecSnapshot s={0}; dsp_exec_snapshot(vm,&s); CHECK(!s.faulted&&s.instructions==0);
        dsp_exec_destroy(vm);
    }
    for(unsigned gp=0;gp<2;++gp) for(unsigned format=2;format<=6;format+=4)
        for(unsigned out=0;out<2;++out) for(unsigned enabled=0;enabled<2;++enabled)
            for(unsigned deny=0;deny<2;++deny) for(unsigned count=3;count<=4;++count)
                fixture(gp!=0,format,out!=0,enabled!=0,deny!=0,count);
    uint32_t descriptor[]={0x4020,0x59e0,4,0x40,0,0,7}; McpxDspDmaDescriptor d;
    const uint32_t unknown[]={0x59e0,0x59e2,0x59d2,0x49d0,0x4bd4};
    for(unsigned i=0;i<5;++i) { descriptor[1]=unknown[i]; CHECK(!mcpx_dsp_dma_descriptor_profile(true,descriptor,&d,true)); }
    printf("Effects transport: %u checks passed (synthetic RE profile; no live binding)\n",checks);
    return 0;
}
