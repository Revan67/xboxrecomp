/* SPDX-License-Identifier: GPL-2.0-or-later. Synthetic instruction/observer test. */
#include "dsp_exec.h"
#include <stdio.h>
static unsigned host_reads,instruction_reads,checks;static uint32_t seen;
static void observe(void *opaque,uint32_t pc,uint32_t address,uint32_t value,bool instruction)
{
    (void)opaque;(void)pc;(void)address;seen=value;
    if(instruction) ++instruction_reads;else ++host_reads;
}
#define CHECK(x) do { ++checks;if(!(x)) { fprintf(stderr,"line %u\n",__LINE__);return 1; } } while(0)
int main(void)
{
    DspExec *vm=dsp_exec_create(true);CHECK(vm);
    CHECK(dsp_exec_set_mix_observer(vm,observe,NULL));
    CHECK(dsp_exec_write(vm,0,0x1400,0x123456));
    uint32_t value;CHECK(dsp_exec_read(vm,0,0xc00,&value));
    CHECK(value==0x123456&&seen==value&&host_reads==1&&instruction_reads==0);
    CHECK(dsp_exec_write(vm,2,0,0x44f000)); /* absolute X-memory read into X0 */
    CHECK(dsp_exec_write(vm,2,1,0x1400));
    CHECK(dsp_exec_step(vm));
    DspExecSnapshot s;dsp_exec_snapshot(vm,&s);
    CHECK(s.registers[4]==0x123456&&s.instructions==1&&s.pc==2);
    CHECK(host_reads==1&&instruction_reads==1&&seen==0x123456);
    CHECK(dsp_exec_set_mix_observer(vm,NULL,NULL));
    CHECK(dsp_exec_read(vm,0,0x1400,&value));CHECK(host_reads==1&&instruction_reads==1);
    dsp_exec_destroy(vm);
    host_reads=instruction_reads=0;
    vm=dsp_exec_create(true);CHECK(vm);
    CHECK(dsp_exec_set_xram_observer(vm,observe,NULL));
    CHECK(dsp_exec_write(vm,0,4,3));
    CHECK(dsp_exec_read(vm,0,4,&value));CHECK(host_reads==1&&instruction_reads==0&&seen==3);
    CHECK(dsp_exec_write(vm,2,0,0x44f000));CHECK(dsp_exec_write(vm,2,1,4));
    CHECK(dsp_exec_step(vm));dsp_exec_snapshot(vm,&s);
    CHECK(s.registers[4]==3&&host_reads==1&&instruction_reads==1);
    CHECK(dsp_exec_set_xram_observer(vm,NULL,NULL));
    CHECK(dsp_exec_read(vm,0,4,&value));CHECK(host_reads==1&&instruction_reads==1);
    dsp_exec_destroy(vm);printf("Mix/X-RAM read observer: %u checks passed\n",checks);return 0;
}
