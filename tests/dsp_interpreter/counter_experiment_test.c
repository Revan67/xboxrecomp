/* SPDX-License-Identifier: GPL-2.0-or-later
 * Asset-free tests of an explicitly hypothetical counter, NOT silicon tests.
 */
#include "offline_probe.h"
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "line %u: %s\n", __LINE__, #x); exit(1); } } while (0)

static void model_tests(void)
{
    const uint32_t limits[] = {0, 1, 2, 7, 255, 0xffffff};
    const uint32_t ticks[] = {0, 1, 2, 3, 31, 0xffffff, UINT32_MAX};
    for (unsigned l = 0; l < sizeof(limits) / sizeof(limits[0]); ++l) {
        McpxDspCounterExperiment c = {0}; uint32_t v = 0x123456;
        CHECK(!mcpx_dsp_counter_experiment_read(&c, 0xffffb3, &v)); CHECK(v == 0x123456);
        CHECK(!mcpx_dsp_counter_experiment_write(&c, 0xffffb0, 1));
        mcpx_dsp_counter_experiment_advance(&c, 19); CHECK(c.count == 0);
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb2, limits[l]));
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb0, 1));
        mcpx_dsp_counter_experiment_advance(&c, 19); CHECK(c.count == 0);
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb1, 1));
        uint64_t elapsed = 0;
        for (unsigned t = 0; t < sizeof(ticks) / sizeof(ticks[0]); ++t) {
            elapsed += ticks[t];
            mcpx_dsp_counter_experiment_advance(&c, ticks[t]);
            uint32_t expected = (uint32_t)(elapsed % ((uint64_t)limits[l] + 1));
            CHECK(c.count == expected);
            McpxDspCounterExperiment saved = c;
            for (unsigned poll = 0; poll < 100; ++poll) {
                CHECK(mcpx_dsp_counter_experiment_read(&c, 0xffffb3, &v)); CHECK(v == expected);
            }
            CHECK(!memcmp(&saved, &c, sizeof(c))); /* reads do not tick */
        }
        uint32_t saved_count = c.count;
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb0, 0));
        mcpx_dsp_counter_experiment_advance(&c, 99); CHECK(c.count == saved_count);
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb0, 1));
        CHECK(c.count == saved_count); /* gate reopening does not reload */
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb1, 0));
        mcpx_dsp_counter_experiment_advance(&c, 99); CHECK(c.count == saved_count);
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb1, 1)); CHECK(c.count == 0);
        mcpx_dsp_counter_experiment_advance(&c, 17);
        CHECK(mcpx_dsp_counter_experiment_write(&c, 0xffffb2, limits[l])); CHECK(c.count == 0);
        McpxDspCounterExperiment saved = c;
        const uint32_t bad_address[] = {0xffffaf, 0xffffb3, 0xffffb4, 0xffffc4, 0xffffc5};
        for (unsigned i = 0; i < sizeof(bad_address) / sizeof(bad_address[0]); ++i)
            CHECK(!mcpx_dsp_counter_experiment_write(&c, bad_address[i], 1));
        CHECK(!mcpx_dsp_counter_experiment_write(&c, 0xffffb0, 2));
        CHECK(!mcpx_dsp_counter_experiment_write(&c, 0xffffb1, 0xffffff));
        CHECK(!mcpx_dsp_counter_experiment_write(&c, 0xffffb2, 0x1000000));
        for (uint32_t address = 0xffffb0; address <= 0xffffb2; ++address) {
            v = 0x123456;
            CHECK(!mcpx_dsp_counter_experiment_read(&c, address, &v)); CHECK(v == 0x123456);
        }
        CHECK(!memcmp(&saved, &c, sizeof(c)));
    }
    CHECK(!mcpx_dsp_counter_experiment_read(NULL, 0xffffb3, NULL));
    CHECK(!mcpx_dsp_counter_experiment_write(NULL, 0xffffb2, 1));
    mcpx_dsp_counter_experiment_advance(NULL, 1);
}

static void instruction_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) for (unsigned experimental = 0; experimental < 2; ++experimental) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        DspOfflineProbe p = {0}; p.dma.vm = vm; p.dma.gp = gp != 0;
        p.experimental_counter = experimental != 0;
        CHECK(dsp_exec_set_peripherals(vm, dsp_offline_probe_read, dsp_offline_probe_write, &p));
        const uint32_t program[] = {0x07f432, 0xffffff, 0x07f430, 1, 0x07f431, 1,
                                    0, 0, 0x07f430, 2};
        for (unsigned i = 0; i < sizeof(program) / sizeof(program[0]); ++i)
            CHECK(dsp_exec_write(vm, 2, i, program[i]));
        DspExecSnapshot s = {0};
        if (!experimental) {
            CHECK(!dsp_offline_probe_step(&p)); dsp_exec_snapshot(vm, &s);
            CHECK(s.faulted && s.pc == 0 && s.instructions == 0 && p.completed_cycles == 0);
            CHECK(!p.counter.configured && p.counter_writes == 0 && p.rejected == 1);
        } else {
            CHECK(dsp_offline_probe_step(&p)); CHECK(p.counter.configured && p.counter.count == 0);
            CHECK(dsp_offline_probe_step(&p)); CHECK(p.counter.enabled && p.counter.count == 0);
            uint64_t prior = p.completed_cycles;
            CHECK(dsp_offline_probe_step(&p));
            CHECK(p.counter.armed && p.counter.count == p.completed_cycles - prior && p.counter.count != 0);
            for (unsigned i = 0; i < 2; ++i) {
                uint32_t old = p.counter.count; uint64_t cycle = p.completed_cycles;
                CHECK(dsp_offline_probe_step(&p));
                CHECK(p.completed_cycles > cycle && p.counter.count == old + p.completed_cycles - cycle);
            }
            uint32_t value = 0, old = p.counter.count;
            for (unsigned i = 0; i < 100; ++i) {
                CHECK(dsp_exec_read(vm, 0, 0xffffb3, &value)); CHECK(value == old);
            }
            CHECK(p.counter_reads == 100 && p.counter_writes == 3);
            CHECK(!dsp_offline_probe_write(&p, 0xffffc4, 1)); /* no halt/frame invention */
            CHECK(p.dma.status == 0 && p.dma.serviced == 0 && !p.dma.running);
            prior = p.completed_cycles;
            CHECK(!dsp_offline_probe_step(&p)); dsp_exec_snapshot(vm, &s);
            CHECK(s.faulted && s.pc == 8 && s.instructions == 5);
            CHECK(p.counter.count == old && p.completed_cycles == prior && p.counter_writes == 3);
            CHECK(strstr(s.reason, "FFFFB0 = 000002 not implemented") != NULL);
        }
        CHECK(p.dma.status == 0 && p.dma.serviced == 0 && p.dma.next == 0);
        dsp_exec_destroy(vm);
    }
}
static void halt_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        DspOfflineProbe p = {0}; p.dma.vm = vm; p.dma.gp = gp != 0;
        p.experimental_counter = p.experimental_halt = true;
        CHECK(dsp_exec_set_peripherals(vm, dsp_offline_probe_read, dsp_offline_probe_write, &p));
        CHECK(dsp_exec_write(vm, 2, 0, 0x08f484));
        CHECK(dsp_exec_write(vm, 2, 1, 1));
        CHECK(dsp_exec_write(vm, 2, 2, 0));
        const uint32_t invalid[] = {0, 2, 0xffffff};
        for (unsigned i = 0; i < 3; ++i) {
            CHECK(!dsp_offline_probe_write(&p, 0xffffc4, invalid[i]));
            CHECK(!p.halt_requested);
        }
        uint32_t value = 0x123456;
        CHECK(!dsp_offline_probe_read(&p, 0xffffc4, &value)); CHECK(value == 0x123456);
        CHECK(dsp_offline_probe_write(&p, 0xffffb2, 0xffffff));
        CHECK(dsp_offline_probe_write(&p, 0xffffb0, 1));
        CHECK(dsp_offline_probe_write(&p, 0xffffb1, 1));
        CHECK(dsp_offline_probe_step(&p));
        DspExecSnapshot s = {0}; dsp_exec_snapshot(vm, &s);
        CHECK(p.halt_requested && !s.faulted && s.pc == 2 && s.instructions == 1);
        CHECK(p.completed_cycles > 0 && p.counter.count == p.completed_cycles);
        uint64_t cycles = p.completed_cycles, accesses = p.accesses;
        for (unsigned i = 0; i < 100; ++i) CHECK(!dsp_offline_probe_step(&p));
        dsp_exec_snapshot(vm, &s);
        CHECK(!s.faulted && s.pc == 2 && s.instructions == 1);
        CHECK(p.completed_cycles == cycles && p.counter.count == cycles && p.accesses == accesses);
        CHECK(!p.dma.running && p.dma.status == 0 && p.dma.serviced == 0 && p.dma.next == 0);
        dsp_exec_destroy(vm);
    }
}
static void frame_tests(void)
{
    CHECK(!dsp_offline_probe_single_frame(NULL));
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        DspOfflineProbe p = {0}; p.dma.vm = vm; p.dma.gp = gp != 0;
        p.experimental_counter = p.experimental_halt = true;
        CHECK(dsp_exec_set_peripherals(vm, dsp_offline_probe_read, dsp_offline_probe_write, &p));
        /* Asset-free two-halt fixture: the second halt must never auto-wake. */
        const uint32_t code[] = {0x08f484, 1, 0x08f484, 1, 0};
        for (unsigned i = 0; i < 5; ++i) CHECK(dsp_exec_write(vm, 2, i, code[i]));
        CHECK(!dsp_offline_probe_single_frame(&p));
        CHECK(dsp_offline_probe_step(&p)); CHECK(p.halt_requested);
        CHECK(!dsp_offline_probe_single_frame(&p)); /* halt-only mode unchanged */
        p.experimental_single_frame = true;
        /* Synthetic preexisting DMA bits are not frame production or service. */
        p.dma.status = 0x480;
        uint64_t cycles = p.completed_cycles, accesses = p.accesses;
        CHECK(dsp_offline_probe_single_frame(&p));
        CHECK(!p.halt_requested && p.frame_events == 1 && p.dma.status == 0x482);
        CHECK(p.completed_cycles == cycles && p.accesses == accesses && p.dma.serviced == 0);
        uint32_t value = 0;
        CHECK(dsp_offline_probe_read(&p, 0xffffc5, &value)); CHECK(value == 0x482);
        CHECK(dsp_offline_probe_write(&p, 0xffffc5, 2)); CHECK(p.dma.status == 0x480);
        CHECK(!dsp_offline_probe_write(&p, 0xffffca, 0)); /* not silently ignored */
        CHECK(dsp_offline_probe_step(&p)); CHECK(p.halt_requested);
        cycles = p.completed_cycles;
        for (unsigned i = 0; i < 100; ++i) {
            CHECK(!dsp_offline_probe_single_frame(&p));
            CHECK(!dsp_offline_probe_step(&p));
        }
        DspExecSnapshot s = {0}; dsp_exec_snapshot(vm, &s);
        CHECK(s.pc == 4 && s.instructions == 2 && !s.faulted);
        CHECK(p.completed_cycles == cycles && p.frame_events == 1 && p.dma.status == 0x480);
        CHECK(p.dma.serviced == 0 && !p.dma.running && p.dma.next == 0);
        dsp_exec_destroy(vm);
    }
}
int main(void)
{
    model_tests(); instruction_tests(); halt_tests(); frame_tests();
    printf("EXPERIMENTAL counter-v1: %u checks passed (not hardware validation)\n", checks);
    return 0;
}
