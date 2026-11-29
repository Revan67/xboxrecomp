/* SPDX-License-Identifier: GPL-2.0-or-later
 * Synthetic GP shared-command transport, NOT original firmware execution.
 */
#include "offline_backing.h"
#include "../../src/apu/apu_dsp_dma_probe.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x); exit(1); } } while (0)
static void fixture(bool gp, bool enabled, bool output, bool backing_ok)
{
    uint8_t table[8]={0}, page[4096]={0}, before[24]; table[1]=0x20;
    for(unsigned i=0;i<24;++i) page[0x800+i]=(uint8_t)(i*7+1);
    memcpy(before,page+0x800,24);
    DspOfflineSpan spans[]={{0x1000,8,table,false},{0x2000,4096,page,true}};
    DspOfflineBacking b={spans,backing_ok?2:1};
    DspExec *vm=dsp_exec_create(gp); CHECK(vm!=NULL);
    const uint32_t words[]={0x4006,output?0x59e2:0x59e0,6,0,0x800,0,0};
    for(unsigned i=0;i<7;++i) CHECK(dsp_exec_write(vm,0,6+i,words[i]));
    for(unsigned i=0;i<6;++i) CHECK(dsp_exec_write(vm,0,i,0x123400+i));
    McpxDspDmaProbe p={0}; p.vm=vm;p.gp=gp;p.experimental_bit9=enabled;
    p.next=6;p.running=true;p.table=0x1000;p.resolve=dsp_offline_backing_resolve;p.opaque=&b;
    uint32_t status=0;
    for(unsigned i=0;i<100;++i) { CHECK(mcpx_dsp_dma_probe_read(&p,0xffffc5,&status)); CHECK(status==0); }
    CHECK(!memcmp(before,page+0x800,24)&&p.serviced==0&&p.next==6);
    bool success=gp&&enabled&&backing_ok;
    CHECK(mcpx_dsp_dma_probe_service(&p)==success);
    CHECK(p.serviced==(success?1:0)&&!p.running&&p.failed==!success);
    CHECK(p.status==(success?0x80:0x400)&&p.next==(success?0x4006:6));
    for(unsigned i=0;i<6;++i) {
        uint32_t value=0; CHECK(dsp_exec_read(vm,0,i,&value));
        if(success&&!output) {
            uint32_t want=(uint32_t)before[i*4]|((uint32_t)before[i*4+1]<<8)|((uint32_t)before[i*4+2]<<16);
            CHECK(value==want);
        } else CHECK(value==0x123400+i);
    }
    if(success&&output) {
        for(unsigned i=0;i<6;++i) { uint8_t bytes[4]; CHECK(mcpx_dsp_padded24_encode(6,0x123400+i,bytes)); CHECK(!memcmp(bytes,page+0x800+i*4,4)); }
    } else CHECK(!memcmp(before,page+0x800,24));
    CHECK(!mcpx_dsp_dma_probe_service(&p)); CHECK(p.serviced==(success?1:0));
    dsp_exec_destroy(vm);
}
static void session_lifetime_fixture(void)
{
    /* Host-side shadow-session teardown contract, NOT MCPX reset semantics.
     * Revoking a lease must prevent pending DMA from touching either owner.
     * Resetting the interpreter alone does not reset the separate controller. */
    uint8_t table_a[8]={0},table_b[8]={0},page_a[4096]={0},page_b[4096]={0};
    table_a[1]=0x20;table_b[1]=0x90;
    page_a[0x810]=3;page_b[0x810]=3;
    DspOfflineSpan spans_a[]={{0x1000,8,table_a,false},{0x2000,4096,page_a,true}};
    DspOfflineSpan spans_b[]={{0x8000,8,table_b,false},{0x9000,4096,page_b,true}};
    DspOfflineBacking a={spans_a,2},b={spans_b,2};
    DspExec *vm=dsp_exec_create(true);CHECK(vm!=NULL);
    const uint32_t descriptor[]={0x4006,0x59e2,6,0,0x800,0,0};
    for(unsigned i=0;i<7;++i)CHECK(dsp_exec_write(vm,0,6+i,descriptor[i]));
    McpxDspDmaProbe old={0};old.vm=vm;old.gp=true;old.experimental_bit9=true;
    old.next=6;old.running=true;old.table=0x1000;
    old.resolve=dsp_offline_backing_resolve;old.opaque=&a;
    CHECK(dsp_exec_reset(vm));
    CHECK(old.running&&old.next==6&&old.opaque==&a); /* external state is untouched */
    a.count=0; /* explicit host lease revocation before releasing old memory */
    CHECK(!mcpx_dsp_dma_probe_service(&old));
    CHECK(old.failed&&old.serviced==0&&!(old.status&0x80));
    CHECK(page_a[0x810]==3&&page_b[0x810]==3);
    dsp_exec_destroy(vm);old.vm=NULL;

    /* New private session, new controller, independently owned mapping.
     * Synthetic local-zero data tests transport only, never authentic ACK. */
    vm=dsp_exec_create(true);CHECK(vm!=NULL);
    for(unsigned i=0;i<7;++i)CHECK(dsp_exec_write(vm,0,6+i,descriptor[i]));
    for(unsigned i=0;i<6;++i)CHECK(dsp_exec_write(vm,0,i,0));
    McpxDspDmaProbe fresh={0};fresh.vm=vm;fresh.gp=true;fresh.experimental_bit9=true;
    fresh.next=6;fresh.running=true;fresh.table=0x8000;
    fresh.resolve=dsp_offline_backing_resolve;fresh.opaque=&b;
    CHECK(fresh.status==0&&fresh.serviced==0&&!fresh.failed);
    CHECK(mcpx_dsp_dma_probe_service(&fresh));
    CHECK(fresh.serviced==1&&fresh.status==0x80&&!fresh.running);
    CHECK(page_b[0x810]==0&&page_a[0x810]==3);
    CHECK(!mcpx_dsp_dma_probe_service(&old));
    CHECK(page_b[0x810]==0&&page_a[0x810]==3);
    dsp_exec_destroy(vm);
}
int main(void)
{
    for(unsigned gp=0;gp<2;++gp) for(unsigned enabled=0;enabled<2;++enabled)
        for(unsigned out=0;out<2;++out) for(unsigned backing=0;backing<2;++backing)
            fixture(gp!=0,enabled!=0,out!=0,backing!=0);
    uint32_t words[]={0x4006,0x59d2,6,0,0,0,7}; McpxDspDmaDescriptor d;
    CHECK(!mcpx_dsp_dma_descriptor_experiment(true,words,&d,true,true));
    words[1]=0x59e4; CHECK(!mcpx_dsp_dma_descriptor_experiment(true,words,&d,true,true));
    words[1]=0x59e0; CHECK(mcpx_dsp_dma_descriptor_experiment(true,words,&d,false,true));
    CHECK(d.control==0x59e0&&d.sample_format==6&&!d.circular);
    session_lifetime_fixture();
    printf("EXPERIMENTAL GP bit9: %u checks passed (no hardware validation)\n",checks);
    return 0;
}
