/* Synthetic words only. Exercise the real public MMIO dispatch, without a
 * game image, DSP firmware, audio output, or background thread. */
#include "apu_state.h"
#include "apu.h"
#include "apu_dsp_sg.h"
#include "apu_dsp_dma_address.h"
#include "apu_dsp_dma_descriptor.h"
#include "apu_dsp_dma_transfer.h"
#include "apu_dsp_probe.h"
#include "apu_dsp_dma_probe.h"
#include "apu_dsp_physical_map.h"
#include "apu_dsp_fifo_transfer.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
/* Diagnostic contract only: fixture status is NOT a hardware event source. */
static void frame_status_isolation_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) {
        McpxDspDmaProbe p = {0};
        p.gp = gp != 0;
        uint32_t value = 99;
        for (unsigned i = 0; i < 1024; ++i) {
            CHECK(mcpx_dsp_dma_probe_read(&p, 0xffffc5, &value));
            CHECK(value == 0 && p.status == 0 && p.serviced == 0);
        }
        CHECK(!mcpx_dsp_dma_probe_write(&p, 0xffffc4, 1));
        CHECK(p.status == 0); /* Unsupported halt must not fabricate readiness. */
        p.status = 0x482; /* Explicit fixture: frame, EOL and error coexist. */
        for (unsigned i = 0; i < 1024; ++i) {
            CHECK(mcpx_dsp_dma_probe_read(&p, 0xffffc5, &value));
            CHECK(value == 0x482 && p.status == 0x482);
        }
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 2));
        CHECK(p.status == 0x480);
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 2));
        CHECK(p.status == 0x480); /* Repeated ACK cannot rearm an event. */
        p.status = 0x482;
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 0x80));
        CHECK(p.status == 0x402);
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 0x400));
        CHECK(p.status == 2);
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 2));
        CHECK(p.status == 2 && !p.running && p.serviced == 0);
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 2));
        CHECK(p.status == 0);
    }
}
static void physical_binding_tests(void)
{
    uint8_t low[64] = {1}, contiguous[64] = {2};
    McpxDspPhysicalBinding map[] = {{0x1000, low, sizeof(low), true},
                                   {0x2000, contiguous, sizeof(contiguous), false}};
    for (unsigned offset = 0; offset < 64; ++offset) {
        CHECK(mcpx_dsp_physical_lookup(map, 2, 0x1000 + offset, 64 - offset, true) == low + offset);
        CHECK(mcpx_dsp_physical_lookup(map, 2, 0x2000 + offset, 64 - offset, false) == contiguous + offset);
        CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x2000 + offset, 1, true));
        CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x1000 + offset, 65 - offset, false));
    }
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x1040, 1, false));
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x1000, 0, false));
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0xffffffff, 2, false));
    map[1].physical = 0x1000; /* Same numeric range, distinct bank bytes. */
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x1000, 1, false));
    McpxDspPhysicalBinding reversed[] = {map[1], map[0]};
    CHECK(!mcpx_dsp_physical_lookup(reversed, 2, 0x1000, 1, false));
    CHECK(mcpx_dsp_physical_lookup(map, 1, 0x1000, 1, false) == low);
    CHECK(mcpx_dsp_physical_lookup(map + 1, 1, 0x1000, 1, false) == contiguous);
    map[1].physical = 0x1020;
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x1000, 64, false));
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x101f, 2, false));
    map[1].physical = 0x1040;
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x103f, 2, false));
    map[1].physical = 0xffffffff;
    CHECK(!mcpx_dsp_physical_lookup(map, 2, 0x1000, 1, false));
    CHECK(!mcpx_dsp_physical_lookup(NULL, 0, 0x1000, 1, false));
    CHECK(low[0] == 1 && contiguous[0] == 2);
}
static void dma_address_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) {
        for (uint32_t a = 0; a < 0x4000; ++a) {
            bool x = a < (gp ? 0x1000u : 0xc00u) || (gp && a >= 0x1400 && a < 0x1800);
            bool y = a >= 0x1800 && a < (gp ? 0x2000u : 0x1900u);
            bool p = a >= 0x2800 && a < 0x3800;
            McpxDspDmaAddress out = {99, 99};
            CHECK(mcpx_dsp_dma_address(gp != 0, a, 1, &out) == (x || y || p));
            if (x || y || p) {
                CHECK(out.space == (p ? 2u : y ? 1u : 0u));
                CHECK(out.word == a - (p ? 0x2800u : y ? 0x1800u : 0u));
            } else CHECK(out.space == 99 && out.word == 99);
        }
    }
    McpxDspDmaAddress out = {99, 99};
    CHECK(mcpx_dsp_dma_address(true, 0x37f9, 7, &out));
    CHECK(!mcpx_dsp_dma_address(true, 0x37fa, 7, &out));
    CHECK(!mcpx_dsp_dma_address(false, 0xbff, 2, &out));
    CHECK(!mcpx_dsp_dma_address(true, 0xfff, 2, &out));
    CHECK(!mcpx_dsp_dma_address(true, 0x17ff, 2, &out));
    CHECK(!mcpx_dsp_dma_address(true, UINT32_MAX, 7, &out));
    CHECK(!mcpx_dsp_dma_address(true, 0, UINT32_MAX, &out));
    CHECK(!mcpx_dsp_dma_address(true, 0, 0, &out));
    CHECK(!mcpx_dsp_dma_address(true, 0, 1, NULL));
}
static void dma_descriptor_tests(void)
{
    uint32_t w[7] = {0x4000, 0x5be0, 8, 0x2800, 0x100, 0, 0};
    McpxDspDmaDescriptor d;
    CHECK(mcpx_dsp_dma_descriptor(false, w, &d));
    CHECK(d.end_of_list && !d.to_scratch && d.data.space == 2 && d.data.word == 0);
    CHECK(d.count == 8 && d.scratch_offset == 0x100);
    w[1] = 0x5be2;
    CHECK(mcpx_dsp_dma_descriptor(false, w, &d)); CHECK(d.to_scratch);
    w[0] = 0x29a2;
    CHECK(mcpx_dsp_dma_descriptor(false, w, &d)); CHECK(!d.end_of_list);
    McpxDspDmaDescriptor saved = d;
    for (unsigned bit = 0; bit < 24; ++bit) {
        if (bit == 1) continue; /* observed direction bit */
        w[1] = 0x5be2 ^ (1u << bit);
        CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
        CHECK(!memcmp(&saved, &d, sizeof(d))); /* no partial decoded output */
    }
    w[1] = 0x5be2; w[0] = 0x37fa;
    CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
    w[0] = 0x8000; CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
    w[0] = 0x4000; w[2] = 0; CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
    w[2] = 8; w[3] = 0x37f9; CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
    w[3] = 0x2800;
    for (unsigned i = 0; i < 7; ++i) {
        uint32_t old = w[i]; w[i] |= 0x1000000;
        CHECK(!mcpx_dsp_dma_descriptor(false, w, &d)); w[i] = old;
    }
    CHECK(!mcpx_dsp_dma_descriptor(false, NULL, &d));
    CHECK(!mcpx_dsp_dma_descriptor(false, w, NULL));
    /* Profile limits are explicit, not claims of hardware-invalid controls. */
    w[5] = 1;
    CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
    w[5] = 0; w[1] = 0x5bd2; w[4] = 17; w[6] = 18;
    CHECK(mcpx_dsp_dma_descriptor(false, w, &d));
    CHECK(d.circular && d.offset_writeback && d.to_scratch);
    w[1] = 0x5bd0;
    CHECK(mcpx_dsp_dma_descriptor(false, w, &d)); CHECK(!d.to_scratch);
    saved = d; w[4] = 19;
    CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
    CHECK(!memcmp(&saved, &d, sizeof(d)));
    w[4] = 17; w[1] = 0x59d2;
    CHECK(!mcpx_dsp_dma_descriptor(false, w, &d));
}
static uint8_t table[24], payload[8192], low_shadow[8192];
static uint8_t *resolve(void *opaque, uint32_t physical, size_t length, bool write)
{
    (void)opaque; (void)write;
    if (physical >= 0x10000 && physical - 0x10000 <= sizeof(table) &&
        length <= sizeof(table) - (physical - 0x10000)) return table + physical - 0x10000;
    if (physical >= 0x20000 && physical - 0x20000 <= sizeof(payload) &&
        length <= sizeof(payload) - (physical - 0x20000)) return payload + physical - 0x20000;
    return NULL; /* never fall back to the identically indexed low shadow */
}
static void entry(unsigned i, uint32_t physical)
{
    for (unsigned b = 0; b < 4; ++b) table[i * 8 + b] = (uint8_t)(physical >> (b * 8));
}
static void dma_peripheral_tests(void)
{
    DspExec *vm = dsp_exec_create(false); CHECK(vm != NULL);
    McpxDspDmaProbe p = {0};
    p.vm = vm; p.resolve = resolve; p.table = 0x10000; p.max_sge = 1;
    CHECK(dsp_exec_set_peripherals(vm, mcpx_dsp_dma_probe_read, mcpx_dsp_dma_probe_write, &p));
    uint32_t descriptor[7] = {0x4000, 0x5be2, 2, 0x20, 4092, 0, 0};
    for (unsigned i = 0; i < 7; ++i) CHECK(dsp_exec_write(vm, 2, 0x100 + i, descriptor[i]));
    CHECK(dsp_exec_write(vm, 0, 0x20, 0x123456));
    CHECK(dsp_exec_write(vm, 0, 0x21, 0xabcdef));
    /* Synthetic instructions submit P:100 descriptor, then start DMA. */
    CHECK(dsp_exec_write(vm, 2, 0, 0x08f494));
    CHECK(dsp_exec_write(vm, 2, 1, 0x2900));
    CHECK(dsp_exec_write(vm, 2, 2, 0x08f496));
    CHECK(dsp_exec_write(vm, 2, 3, 1));
    entry(0, 0x21000); entry(1, 0x20000);
    uint8_t before[8192]; memcpy(before, payload, sizeof(before));
    CHECK(dsp_exec_step(vm)); CHECK(p.next == 0x2900 && !p.running);
    CHECK(dsp_exec_step(vm)); CHECK(p.running && p.serviced == 0);
    uint32_t value = 0;
    for (unsigned i = 0; i < 20; ++i) {
        CHECK(dsp_exec_read(vm, 0, 0xffffd6, &value)); CHECK(value == 0x10);
    }
    CHECK(p.serviced == 0 && p.status == 0 && !memcmp(before, payload, sizeof(before)));
    CHECK(dsp_exec_write(vm, 0, 0xffffd6, 2));
    CHECK(!p.running && p.next == 0x2900 && p.status == 0 && p.serviced == 0);
    CHECK(!mcpx_dsp_dma_probe_service(&p));
    CHECK(!memcmp(before, payload, sizeof(before)));
    CHECK(dsp_exec_write(vm, 0, 0xffffd6, 1));
    CHECK(dsp_exec_write(vm, 0, 0xffffd6, 3));
    CHECK(dsp_exec_read(vm, 0, 0xffffd6, &value)); CHECK(value == 0x18);
    CHECK(!mcpx_dsp_dma_probe_service(&p));
    CHECK(p.running && p.frozen && p.status == 0 && p.serviced == 0);
    CHECK(dsp_exec_write(vm, 0, 0xffffd6, 4));
    CHECK(!p.frozen && p.running);
    CHECK(mcpx_dsp_dma_probe_service(&p));
    CHECK(!p.running && !p.failed && p.serviced == 1 && p.status == 0x80);
    CHECK(payload[8188] == 0x56 && payload[0] == 0xef && payload[2] == 0xab);
    CHECK(dsp_exec_read(vm, 0, 0xffffd6, &value)); CHECK(value == 0);
    CHECK(dsp_exec_write(vm, 0, 0xffffc5, 0x80)); CHECK(p.status == 0);
    CHECK(!mcpx_dsp_dma_probe_service(&p));
    /* Invalid later SG mapping must not publish next/EOL or partial payload. */
    CHECK(dsp_exec_write(vm, 0, 0xffffd4, 0x2900));
    CHECK(dsp_exec_write(vm, 0, 0xffffd6, 1));
    entry(1, 0x90000); memcpy(before, payload, sizeof(before));
    CHECK(!mcpx_dsp_dma_probe_service(&p));
    CHECK(p.failed && !p.running && p.status == 0x400 && p.next == 0x2900 && p.serviced == 1);
    CHECK(!memcmp(before, payload, sizeof(before)));
    CHECK(!mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
    CHECK(!mcpx_dsp_dma_probe_write(&p, 0xffffb2, 0xffffff));
    CHECK(!mcpx_dsp_dma_probe_write(&p, 0xffffd7, 1));
    dsp_exec_destroy(vm);
    entry(1, 0x20000);
}
static void command_writeback_tests(void)
{
    /* Synthetic transport contract, NOT original firmware execution. Use only
     * supported controls; original 59E0/59E2 semantics remain unimplemented. */
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        McpxDspDmaProbe p = {0};
        p.vm = vm; p.gp = gp != 0; p.resolve = resolve;
        p.table = 0x10000; p.max_sge = 1;
        entry(0, 0x20000); entry(1, 0x21000);
        uint32_t read[7] = {0x4000, 0x5be0, 6, 0, 0x800, 0, 0};
        uint32_t write[7] = {0x4000, 0x5be2, 6, 0, 0x800, 0, 0};
        for (unsigned i = 0; i < 6; ++i) {
            uint32_t v = i == 4 ? 3 : 0x123400 + i;
            for (unsigned b = 0; b < 4; ++b) payload[0x800 + i * 4 + b] = (uint8_t)(v >> (b * 8));
        }
        uint8_t before[24]; memcpy(before, payload + 0x800, sizeof(before));
        for (unsigned i = 0; i < 7; ++i) {
            CHECK(dsp_exec_write(vm, 2, 0x100 + i, read[i]));
            CHECK(dsp_exec_write(vm, 2, 0x110 + i, write[i]));
        }
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2900));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
        CHECK(mcpx_dsp_dma_probe_service(&p));
        uint32_t value;
        CHECK(dsp_exec_read(vm, 0, 4, &value)); CHECK(value == 3);
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 0x80));
        CHECK(dsp_exec_write(vm, 0, 4, 0)); /* Local clear is not writeback. */
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2910));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
        for (unsigned i = 0; i < 1024; ++i) {
            CHECK(mcpx_dsp_dma_probe_read(&p, 0xffffc5, &value));
            CHECK(value == 0 && p.serviced == 1);
            CHECK(!memcmp(before, payload + 0x800, sizeof(before)));
        }
        CHECK(mcpx_dsp_dma_probe_service(&p));
        CHECK(p.status == 0x80 && !p.running && p.serviced == 2);
        before[16] = before[17] = before[18] = before[19] = 0;
        CHECK(!memcmp(before, payload + 0x800, sizeof(before)));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 0x80));
        CHECK(p.status == 0 && p.serviced == 2);
        CHECK(!mcpx_dsp_dma_probe_service(&p));
        CHECK(!memcmp(before, payload + 0x800, sizeof(before)));
        dsp_exec_destroy(vm);
    }
}
static void dma_chain_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        McpxDspDmaProbe p = {0};
        p.vm = vm; p.gp = gp != 0; p.resolve = resolve;
        p.table = 0x10000; p.max_sge = 1;
        CHECK(dsp_exec_set_peripherals(vm, mcpx_dsp_dma_probe_read, mcpx_dsp_dma_probe_write, &p));
        uint32_t first[7] = {0x2910, 0x5be0, 2, 0x20, 0, 0, 0};
        uint32_t second[7] = {0x4000, 0x5be0, 2, 0x2a00, 8, 0, 0};
        for (unsigned i = 0; i < 7; ++i) {
            CHECK(dsp_exec_write(vm, 2, 0x100 + i, first[i]));
            CHECK(dsp_exec_write(vm, 2, 0x110 + i, second[i]));
        }
        entry(0, 0x21000); entry(1, 0x20000);
        memset(payload + 4096, 0, 16);
        payload[4096] = 0x56; payload[4097] = 0x34; payload[4098] = 0x12;
        payload[4099] = 0xfe; /* padding ignored */
        CHECK(dsp_exec_write(vm, 0, 0xffffd4, 0x2900));
        CHECK(dsp_exec_write(vm, 0, 0xffffd6, 1));
        CHECK(mcpx_dsp_dma_probe_service(&p));
        CHECK(p.running && p.next == 0x2910 && p.status == 0 && p.serviced == 1);
        uint32_t value;
        CHECK(dsp_exec_read(vm, 0, 0x20, &value)); CHECK(value == 0x123456);
        CHECK(mcpx_dsp_dma_probe_service(&p));
        CHECK(!p.running && p.next == 0x4000 && p.status == 0x80 && p.serviced == 2);
        /* Previously unloaded P:200 now contains executable NOPs. */
        CHECK(dsp_exec_write(vm, 2, 0, 0x0c0200));
        CHECK(dsp_exec_step(vm)); CHECK(dsp_exec_step(vm));
        DspExecSnapshot s = {0}; dsp_exec_snapshot(vm, &s);
        CHECK(s.pc == 0x201 && s.instructions == 2 && !s.faulted);
        dsp_exec_destroy(vm);
    }
}
static void dma_transfer_tests(DSPState *dsp)
{
    uint32_t words[7] = {0x4000, 0x5be2, 8, 0x2800, 4090, 0, 0};
    entry(0, 0x21000); entry(1, 0x20000);
    for (unsigned i = 0; i < 8; ++i) dsp->core.pram[i] = 0x112200 + i;
    uint32_t irq = dsp->interrupts;
    DSPDMAState dma_before = dsp->dma;
    /* Original GP command/output controls remain unsupported. Rejection must
     * not clear a shared command, change DSP data, or fabricate completion. */
    const uint32_t unsupported[] = {0x59e0, 0x59e2, 0x59d2};
    uint8_t command_before[8192]; memcpy(command_before, payload, sizeof(payload));
    for (unsigned c = 0; c < sizeof(unsupported) / sizeof(unsupported[0]); ++c) {
        words[1] = unsupported[c];
        CHECK(!mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
        CHECK(!memcmp(command_before, payload, sizeof(payload)));
        for (unsigned i = 0; i < 8; ++i) CHECK(dsp->core.pram[i] == 0x112200 + i);
        CHECK(dsp->interrupts == irq);
        CHECK(!memcmp(&dma_before, &dsp->dma, sizeof(dma_before)));
    }
    words[1] = 0x5be2;
    CHECK(mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
    CHECK(payload[8186] == 0 && payload[8187] == 0x22 && payload[8188] == 0x11);
    CHECK(payload[0] == 0x11 && payload[1] == 0); /* second word crosses page */
    words[1] = 0x5be0;
    for (unsigned i = 0; i < 8; ++i) {
        dsp->core.pram[i] = 0;
        dsp->core.pram_opcache[i] = (void *)(uintptr_t)1;
    }
    CHECK(mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
    for (unsigned i = 0; i < 8; ++i) {
        CHECK(dsp->core.pram[i] == 0x112200 + i);
        CHECK(dsp->core.pram_opcache[i] == NULL);
    }
    entry(1, 0x90000); /* later failure must leave all DSP words/cache intact */
    dsp->core.pram_opcache[0] = (void *)(uintptr_t)1;
    CHECK(!mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
    CHECK(dsp->core.pram[0] == 0x112200 && dsp->core.pram_opcache[0] != NULL);
    uint8_t snapshot[8192]; memcpy(snapshot, payload, sizeof(snapshot));
    words[1] = 0x5be2;
    CHECK(!mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
    CHECK(!memcmp(snapshot, payload, sizeof(snapshot)));
    CHECK(dsp->interrupts == irq);
    CHECK(!memcmp(&dma_before, &dsp->dma, sizeof(dma_before)));
    entry(1, 0x20000);
    /* All implemented memory spaces; incoming padding is not DSP data. */
    const uint32_t addresses[] = {0x20, 0x1820, 0x2820};
    for (unsigned space = 0; space < 3; ++space) {
        words[1] = 0x5be0; words[2] = 1; words[3] = addresses[space];
        words[4] = 4; words[5] = 0;
        payload[4100] = 0x56; payload[4101] = 0x34;
        payload[4102] = 0x12; payload[4103] = 0xfe;
        CHECK(mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
        McpxDspDmaAddress a;
        CHECK(mcpx_dsp_dma_address(dsp->is_gp, addresses[space], 1, &a));
        uint32_t *v = mcpx_dsp_host_word(dsp, mcpx_dsp_dma_host_offset(a), 4, NULL);
        CHECK(v && *v == 0x123456);
        words[1] = 0x5be2;
        CHECK(mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
        CHECK(payload[4103] == 0 && payload[4100] == 0x56);
        *v = 0xff123456;
        memcpy(snapshot, payload, sizeof(snapshot));
        CHECK(!mcpx_dsp_dma_transfer(dsp, words, resolve, NULL, 0x10000, 1));
        CHECK(!memcmp(snapshot, payload, sizeof(snapshot)));
        *v = 0x123456;
    }
}
static void circular_transport_tests(void)
{
    const uint32_t sizes[] = {1, 3, 4, 7, 16, 2048, 4096, 4097};
    uint8_t stage[16384], expected[8192], before[8192];
    entry(0, 0x20000); entry(1, 0x21000);
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); ++s) {
        uint32_t size = sizes[s], base = s & 1 ? 4090 : 17;
        const uint32_t offsets[] = {0, size / 2, size - 1};
        const size_t lengths[] = {1, 4, size, size * 2 + 3};
        for (unsigned o = 0; o < 3; ++o) for (unsigned l = 0; l < 4; ++l) {
            size_t length = lengths[l]; uint32_t next = 0xdeadbe;
            for (unsigned i = 0; i < sizeof(payload); ++i) payload[i] = (uint8_t)(i * 13 + s);
            memcpy(expected, payload, sizeof(expected));
            for (size_t i = 0; i < length; ++i) stage[i] = (uint8_t)(i * 7 + 31);
            for (size_t i = 0; i < length; ++i) expected[base + (offsets[o] + i) % size] = stage[i];
            CHECK(mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1,
                base, size, offsets[o], stage, length, true, &next));
            CHECK(next == (offsets[o] + length) % size);
            CHECK(!memcmp(expected, payload, sizeof(expected)));
            memset(stage, 0xa5, sizeof(stage));
            CHECK(mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1,
                base, size, offsets[o], stage, length, false, &next));
            for (size_t i = 0; i < length; ++i)
                CHECK(stage[i] == expected[base + (offsets[o] + i) % size]);
            CHECK(next == (offsets[o] + length) % size);
        }
    }
    /* First segment resolves on page 1; after wrapping page 0 is invalid.
     * Neither direction may partially commit the otherwise valid segment. */
    entry(0, 0x90000);
    memcpy(before, payload, sizeof(before)); memset(stage, 0xa5, sizeof(stage));
    uint32_t next = 0xdeadbe;
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1,
        4090, 20, 18, stage, 24, true, &next));
    CHECK(!memcmp(before, payload, sizeof(before)) && next == 0xdeadbe);
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1,
        4090, 20, 18, stage, 24, false, &next));
    for (unsigned i = 0; i < sizeof(stage); ++i) CHECK(stage[i] == 0xa5);
    CHECK(next == 0xdeadbe);
    entry(0, 0x20000);
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1, 0, 0, 0, stage, 4, true, &next));
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1, 0, 4, 4, stage, 4, true, &next));
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1, 0xffffffff, 2, 0, stage, 4, true, &next));
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0xffffffff, 1, 0, 4, 0, stage, 4, true, &next));
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1, 0, 4, 0, stage, 0x10001, true, &next));
    CHECK(!mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1, 0, 4, 0, stage, 4, true, NULL));
    CHECK(next == 0xdeadbe);
    /* Distinct logical pages can alias one backing page. Commit in transfer
     * order: later wrapped writes win, without rereading modified SG entries. */
    entry(1, 0x20000);
    memset(payload, 0x5a, sizeof(payload)); memcpy(expected, payload, sizeof(expected));
    for (unsigned i = 0; i < 48; ++i) {
        stage[i] = (uint8_t)i;
        expected[(4090 + (17 + i) % 20) % 4096] = stage[i];
    }
    CHECK(mcpx_dsp_sg_ring_transfer(resolve, NULL, 0x10000, 1,
        4090, 20, 17, stage, 48, true, &next));
    CHECK(!memcmp(expected, payload, sizeof(expected)) && next == 5);
    entry(1, 0x21000);
}
static void circular_controller_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        McpxDspDmaProbe p = {0}; p.vm = vm; p.gp = gp != 0;
        p.resolve = resolve; p.table = 0x10000; p.max_sge = 1;
        uint32_t d[7] = {0x4000, 0x5bd2, 32, 0x80, 17, 4090, 18};
        uint8_t expected[8192]; memset(payload, 0xa5, sizeof(payload));
        memcpy(expected, payload, sizeof(expected));
        for (unsigned i = 0; i < 32; ++i) {
            uint32_t v = 0x123400 + i;
            CHECK(dsp_exec_write(vm, 0, 0x80 + i, v));
            for (unsigned b = 0; b < 4; ++b)
                expected[4090 + (17 + 4 * i + b) % 19] = (uint8_t)(v >> (8 * b));
        }
        for (unsigned i = 0; i < 7; ++i) CHECK(dsp_exec_write(vm, 2, 0x100 + i, d[i]));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2900));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
        CHECK(mcpx_dsp_dma_probe_service(&p));
        CHECK(!memcmp(expected, payload, sizeof(expected)));
        uint32_t value;
        CHECK(dsp_exec_read(vm, 2, 0x104, &value)); CHECK(value == (17 + 128) % 19);
        CHECK(p.status == 0x80 && p.serviced == 1 && !p.running);
        /* Reverse direction reads the wrapped bytes into fresh DSP words. */
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 0x80));
        CHECK(dsp_exec_write(vm, 2, 0x101, 0x5bd0));
        CHECK(dsp_exec_write(vm, 2, 0x103, 0x100));
        CHECK(dsp_exec_write(vm, 2, 0x104, 17));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2900));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
        CHECK(mcpx_dsp_dma_probe_service(&p));
        for (unsigned i = 0; i < 32; ++i) {
            uint32_t wanted = 0;
            for (unsigned b = 0; b < 3; ++b)
                wanted |= (uint32_t)expected[4090 + (17 + 4 * i + b) % 19] << (8 * b);
            CHECK(dsp_exec_read(vm, 0, 0x100 + i, &value)); CHECK(value == wanted);
        }
        CHECK(dsp_exec_read(vm, 2, 0x104, &value)); CHECK(value == (17 + 128) % 19);
        CHECK(!memcmp(expected, payload, sizeof(expected)));
        /* Failed next request must not write offset or publish EOL. */
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 0x80));
        CHECK(dsp_exec_write(vm, 2, 0x104, 17));
        entry(0, 0x90000);
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2900));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
        CHECK(!mcpx_dsp_dma_probe_service(&p));
        CHECK(p.failed && p.status == 0x400 && p.serviced == 2 && p.next == 0x2900);
        CHECK(dsp_exec_read(vm, 2, 0x104, &value)); CHECK(value == 17);
        CHECK(!memcmp(expected, payload, sizeof(expected)));
        entry(0, 0x20000); dsp_exec_destroy(vm);
    }
}
static void fifo16_output_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        entry(0, 0x20000); entry(1, 0x21000);
        McpxDspFifoRing rings[4] = {{0x10000, 1, 4073, 4107, 4090}};
        /* Original EP's statically recovered stereo descriptor fields, with
         * synthetic samples and caller-owned FIFO backing, not a boot test. */
        uint32_t d[5] = {0x4000, 0x400603, 0x1001, 0x400, 0};
        uint8_t expected[8192], before[8192];
        memset(payload, 0xa5, sizeof(payload)); memcpy(expected, payload, sizeof(expected));
        for (unsigned i = 0; i < 256; ++i) for (unsigned c = 0; c < 2; ++c) {
            uint32_t v = c ? 0x800000 + i * 257 : 0x7fffff - i * 257;
            CHECK(dsp_exec_write(vm, 0, 0x400 + c * 256 + i, v));
            for (unsigned byte = 0; byte < 2; ++byte)
                expected[4073 + (17 + i * 4 + c * 2 + byte) % 34] = (uint8_t)(v >> (8 + byte * 8));
        }
        CHECK(mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings));
        CHECK(!memcmp(expected, payload, sizeof(expected)));
        CHECK(rings[0].current == 4073 + (17 + 1024) % 34);
        /* Unknown address flag, unknown bit9 and late wrapped resolution
         * failures must leave FIFO bytes/pointer and VM execution unchanged. */
        McpxDspFifoRing saved = rings[0]; memcpy(before, payload, sizeof(before));
        DspExecSnapshot state; dsp_exec_snapshot(vm, &state);
        d[3] |= 0x4000;
        CHECK(!mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings)); d[3] = 0x400;
        d[1] ^= 0x200;
        CHECK(!mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings)); d[1] ^= 0x200;
        d[2] = 1;
        CHECK(!mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings)); d[2] = 0x1001;
        d[2] = 0x30; /* three mono blocks: odd total sample count */
        CHECK(!mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings)); d[2] = 0x1001;
        entry(1, 0x90000); /* page 0 resolves first; page 1 fails before copying */
        CHECK(!mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings)); entry(1, 0x21000);
        CHECK(!memcmp(before, payload, sizeof(before)) && !memcmp(&saved, &rings[0], sizeof(saved)));
        DspExecSnapshot after; dsp_exec_snapshot(vm, &after);
        CHECK(!after.faulted && after.instructions == state.instructions && after.pc == state.pc);
        /* Known noninterleaved 16-bit output, FIFO1, including truncation. */
        rings[1] = (McpxDspFifoRing){0x10000, 1, 0, 32, 30};
        d[1] = 0x4622; d[3] = 0x400;
        saved = rings[1];
        for (unsigned n = 1; n <= 3; n += 2) {
            d[2] = n;
            CHECK(!mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings));
            CHECK(!memcmp(before, payload, sizeof(before)) && !memcmp(&saved, &rings[1], sizeof(saved)));
        }
        d[2] = 4;
        CHECK(dsp_exec_write(vm, 0, 0x400, 0xffffff));
        CHECK(dsp_exec_write(vm, 0, 0x401, 0x800000));
        CHECK(dsp_exec_write(vm, 0, 0x402, 0x1234ff));
        CHECK(dsp_exec_write(vm, 0, 0x403, 0));
        CHECK(mcpx_dsp_fifo16_output(vm, gp != 0, d, resolve, NULL, rings));
        CHECK(payload[30] == 0xff && payload[31] == 0xff && payload[0] == 0 &&
              payload[1] == 0x80 && payload[2] == 0x34 && payload[3] == 0x12 &&
              payload[4] == 0 && payload[5] == 0);
        CHECK(rings[1].current == 6);
        dsp_exec_destroy(vm);
    }
}
static void fifo_controller_tests(void)
{
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        McpxDspDmaProbe p = {0}; p.vm = vm; p.gp = gp != 0;
        p.resolve = resolve; p.table = 0x90000; /* not the FIFO's backing */
        p.output[0] = (McpxDspFifoRing){0x10000, 1, 4073, 6124, 4090};
        p.status = 2; /* Explicit fixture frame bit: DMA must preserve it. */
        entry(0, 0x20000); entry(1, 0x21000);
        uint32_t d[5] = {0x37fb, 0x400603, 0x1001, 0x400, 0};
        for (unsigned i = 0; i < 5; ++i) {
            CHECK(dsp_exec_write(vm, 2, 0x100 + i, d[i]));
            CHECK(dsp_exec_write(vm, 2, 0xffb + i, i == 0 ? 0x4000 : d[i]));
        }
        uint8_t before[8192], expected[8192];
        memset(payload, 0xa5, sizeof(payload)); memcpy(before, payload, sizeof(before));
        memcpy(expected, payload, sizeof(expected));
        for (unsigned i = 0; i < 256; ++i) for (unsigned c = 0; c < 2; ++c) {
            uint32_t v = (c ? 0x800000 : 0x120000) + i * 257;
            CHECK(dsp_exec_write(vm, 0, 0x400 + c * 256 + i, v));
        }
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2900));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
        for (unsigned i = 0; i < 32; ++i) {
            uint32_t status;
            CHECK(mcpx_dsp_dma_probe_read(&p, 0xffffc5, &status));
            CHECK(status == 2 && p.serviced == 0 && p.output[0].current == 4090);
        }
        CHECK(!memcmp(before, payload, sizeof(before)));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 3));
        CHECK(!mcpx_dsp_dma_probe_service(&p));
        CHECK(p.status == 2 && p.serviced == 0 && p.output[0].current == 4090);
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 4));
        for (unsigned pass = 0; pass < 2; ++pass) {
            for (unsigned i = 0; i < 256; ++i) for (unsigned c = 0; c < 2; ++c) {
                uint32_t v = (c ? 0x800000 : 0x120000) + i * 257;
                for (unsigned b = 0; b < 2; ++b)
                    expected[4073 + (17 + pass * 1024 + i * 4 + c * 2 + b) % 2051] = (uint8_t)(v >> (8 + b * 8));
            }
            CHECK(mcpx_dsp_dma_probe_service(&p));
            CHECK(!memcmp(expected, payload, sizeof(expected)));
            CHECK(p.serviced == pass + 1 && p.output[0].current == 4073 + (17 + (pass + 1) * 1024) % 2051);
            CHECK(p.running == (pass == 0) && p.status == (pass ? 0x82u : 2u));
            CHECK(p.next == (pass ? 0x4000u : 0x37fbu));
        }
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffc5, 0x80)); CHECK(p.status == 2);
        /* Explicit fresh controller fixtures: not a modeled hardware reset. */
        for (unsigned failure = 0; failure < 5; ++failure) {
            p.running = p.failed = false; p.serviced = 0; p.status = 2;
            McpxDspFifoRing saved = p.output[0]; memcpy(before, payload, sizeof(before));
            d[0] = failure == 0 ? 0x37fc : 0x4000; /* next spans past P end */
            d[1] = failure == 1 ? 0x400601 : 0x400603; /* unsupported input */
            d[2] = failure == 2 ? 0x30 : 0x1001; /* odd sample count */
            for (unsigned i = 0; i < 5; ++i) CHECK(dsp_exec_write(vm, 2, 0x100 + i, d[i]));
            if (failure == 3) p.output[0].end = p.output[0].base; /* unbound */
            if (failure == 4) entry(1, 0x90000); /* later page fails */
            McpxDspFifoRing configured = p.output[0];
            CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2900));
            CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
            CHECK(!mcpx_dsp_dma_probe_service(&p));
            CHECK(p.failed && !p.running && p.status == 0x402 && p.serviced == 0 && p.next == 0x2900);
            CHECK(!memcmp(before, payload, sizeof(before)) && !memcmp(&configured, &p.output[0], sizeof(configured)));
            DspExecSnapshot s; dsp_exec_snapshot(vm, &s); CHECK(!s.faulted && s.instructions == 0);
            p.output[0] = saved; entry(1, 0x21000);
        }
        /* FIFO->scratch uses independent SG table addresses in one chain. */
        p.running = p.failed = false; p.serviced = 0; p.status = 0;
        p.table = 0x10000; p.max_sge = 0;
        p.output[0] = (McpxDspFifoRing){0x10008, 0, 0, 8, 0};
        uint32_t first[5] = {0x2910, 0x8603, 0x21, 0x400, 0};
        uint32_t second[7] = {0x4000, 0x5be0, 2, 0x20, 0, 0, 0};
        for (unsigned i = 0; i < 7; ++i) {
            if (i < 5) CHECK(dsp_exec_write(vm, 2, 0x100 + i, first[i]));
            CHECK(dsp_exec_write(vm, 2, 0x110 + i, second[i]));
        }
        payload[0] = 0x56; payload[1] = 0x34; payload[2] = 0x12; payload[3] = 0xff;
        payload[4] = 0xef; payload[5] = 0xcd; payload[6] = 0xab; payload[7] = 0xff;
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd4, 0x2900));
        CHECK(mcpx_dsp_dma_probe_write(&p, 0xffffd6, 1));
        CHECK(mcpx_dsp_dma_probe_service(&p));
        CHECK(p.running && p.status == 0 && p.serviced == 1 && p.next == 0x2910);
        CHECK(payload[4096] == 0 && payload[4097] == 0x12 && payload[4098] == 2 && payload[4099] == 0x12);
        CHECK(mcpx_dsp_dma_probe_service(&p));
        uint32_t value;
        CHECK(dsp_exec_read(vm, 0, 0x20, &value)); CHECK(value == 0x123456);
        CHECK(dsp_exec_read(vm, 0, 0x21, &value)); CHECK(value == 0xabcdef);
        CHECK(!p.running && p.status == 0x80 && p.serviced == 2);
        dsp_exec_destroy(vm);
    }
}
static void sg_tests(void)
{
    uint8_t buffer[5000];
    memset(low_shadow, 0x5a, sizeof(low_shadow));
    for (unsigned i = 0; i < sizeof(payload); ++i) payload[i] = (uint8_t)(i * 13);
    entry(0, 0x21000); entry(1, 0x20000); /* physically noncontiguous/reordered */
    CHECK(mcpx_dsp_sg_transfer(resolve, NULL, 0x10000, 1, 4000, buffer, 5000 - 1000, false));
    for (unsigned i = 0; i < 96; ++i) CHECK(buffer[i] == payload[4096 + 4000 + i]);
    for (unsigned i = 96; i < 4000; ++i) CHECK(buffer[i] == payload[i - 96]);
    memset(buffer, 0x37, sizeof(buffer));
    CHECK(mcpx_dsp_sg_transfer(resolve, NULL, 0x10000, 1, 4090, buffer, 12, true));
    for (unsigned i = 0; i < 6; ++i) {
        CHECK(payload[4096 + 4090 + i] == 0x37); CHECK(payload[i] == 0x37);
    }
    memset(payload, 0x49, sizeof(payload));
    CHECK(!mcpx_dsp_sg_transfer(resolve, NULL, 0x10000, 0, 4090, buffer, 12, true));
    entry(1, 0x80000000); /* invalid CPU alias, no physical masking */
    CHECK(!mcpx_dsp_sg_transfer(resolve, NULL, 0x10000, 1, 4090, buffer, 12, true));
    for (unsigned i = 0; i < sizeof(payload); ++i) CHECK(payload[i] == 0x49);
    for (unsigned i = 0; i < sizeof(low_shadow); ++i) CHECK(low_shadow[i] == 0x5a);
    memset(buffer, 0xa7, sizeof(buffer));
    CHECK(!mcpx_dsp_sg_transfer(resolve, NULL, 0x10000, 1, 4090, buffer, 12, false));
    for (unsigned i = 0; i < sizeof(buffer); ++i) CHECK(buffer[i] == 0xa7);
    CHECK(!mcpx_dsp_sg_transfer(resolve, NULL, UINT32_MAX - 3, 1, 0, buffer, 4, false));
    CHECK(!mcpx_dsp_sg_transfer(resolve, NULL, 0x10000, UINT32_MAX, UINT32_MAX - 1, buffer, 4, false));
    CHECK(mcpx_dsp_sg_transfer(NULL, NULL, 0, 0, 0, NULL, 0, false));
}
static void put(uint8_t *bank, unsigned offset, uint32_t value)
{
    for (unsigned b = 0; b < 4; ++b) bank[offset + b] = (uint8_t)(value >> (b * 8));
}
static void bootstrap_tests(MCPXAPUState *d)
{
    uint8_t *bank = calloc(1, 0x5000); CHECK(bank != NULL);
    CHECK(!mcpx_apu_dsp_bootstrap(NULL, true));
    uint64_t epoch = d->gp_mapping_epoch;
    mcpx_apu_set_dsp_memory(d, bank, 0x5000);
    CHECK(d->gp_mapping_epoch == ++epoch);
    mcpx_apu_mmio_write(d, NV_PAPU_GPSADDR, 0x100, 4);
    CHECK(d->gp_mapping_epoch == ++epoch);
    mcpx_apu_mmio_write(d, NV_PAPU_GPSMAXSGE, 1, 4);
    CHECK(d->gp_mapping_epoch == ++epoch);
    put(bank, 0x100, 0x2000); put(bank, 0x108, 0x1000);
    put(bank, 0x200, 0x3000); put(bank, 0x208, 0x4000);
    for (unsigned i = 0; i < 1024; ++i) {
        put(bank, 0x2000 + i * 4, 0xa5000000 | (0x123000 + i));
        put(bank, 0x1000 + i * 4, 0xb6000000 | (0x456000 + i));
        put(bank, 0x3000 + i * 4, 0xc7000000 | (0x789000 + i));
        put(bank, 0x4000 + i * 4, 0xd8000000 | (0xabc000 + i));
    }

    d->regs[NV_PAPU_EPSADDR] = 0x200; d->regs[NV_PAPU_EPSMAXSGE] = 1;
    for (unsigned gp = 0; gp < 2; ++gp) {
        DSPState *dsp = gp ? d->gp.dsp : d->ep.dsp;
        unsigned base = gp ? 0x30000 : 0x50000;
        for (unsigned i = 0; i < DSP_PRAM_SIZE; ++i) dsp->core.pram_opcache[i] = dsp;
        dsp->core.pram[0x800] = 0xfedcba;
        mcpx_apu_mmio_write(d, base + 0xfffc, 1, 4);
        CHECK(!dsp->bootstrap_loaded);
        if (gp) ++epoch;
        CHECK(d->gp_mapping_epoch == epoch);
        mcpx_apu_mmio_write(d, base + 0xfffc, 3, 4);
        CHECK(dsp->bootstrap_loaded);
        if (gp) ++epoch;
        CHECK(d->gp_mapping_epoch == epoch);
        for (unsigned i = 0; i < 0x800; ++i) {
            unsigned first = gp ? 0x123000 : 0x789000;
            unsigned second = gp ? 0x456000 : 0xabc000;
            CHECK(dsp->core.pram[i] == (i < 1024 ? first + i : second + i - 1024));
        }
        for (unsigned i = 0; i < DSP_PRAM_SIZE; ++i) CHECK(dsp->core.pram_opcache[i] == NULL);
        CHECK(dsp->core.pram[0x800] == 0xfedcba);
        dsp->core.pram[0] = 0x112233;
        mcpx_apu_mmio_write(d, base + 0xfffc, 3, 4);
        CHECK(dsp->core.pram[0] == 0x112233); /* no repeated release edge */
        CHECK(d->gp_mapping_epoch == epoch);
        CHECK(dsp->core.cycle_count == 0);
    }
    d->gp.dsp->core.pram[0] = 0x112233;
    d->gp.dsp->core.pram_opcache[0] = d;
    put(bank, 0x108, 0x80000000); /* bad second page cannot partly update PRAM */
    mcpx_apu_mmio_write(d, 0x3fffc, 1, 4);
    mcpx_apu_mmio_write(d, 0x3fffc, 3, 4);
    CHECK(!d->gp.dsp->bootstrap_loaded);
    CHECK(d->gp.dsp->core.pram[0] == 0x112233);
    CHECK(d->gp.dsp->core.pram_opcache[0] == d);
    mcpx_apu_set_dsp_memory(d, NULL, 0);
    CHECK(!mcpx_apu_dsp_bootstrap(d, false));
    CHECK(d->dsp_memory_size == 0);
    free(bank);
}
int main(void)
{
    frame_status_isolation_tests();
    physical_binding_tests();
    sg_tests();
    MCPXAPUState *d = calloc(1, sizeof(*d)); CHECK(d != NULL);
    qemu_mutex_init(&d->lock);
    mcpx_apu_dsp_init(d);
    CHECK(d->gp.dsp != NULL && d->ep.dsp != NULL);
    for (unsigned gp = 0; gp < 2; ++gp) {
        unsigned base = gp ? 0x30000 : 0x50000;
        DSPState *dsp = gp ? d->gp.dsp : d->ep.dsp;
        unsigned xend = gp ? 0x4000 : 0x3000;
        unsigned yend = gp ? 0x8000 : 0x6400;
        for (unsigned off = 0; off < xend; off += 4) {
            mcpx_apu_mmio_write(d, base + off, 0x123400 + off, 4);
            CHECK(mcpx_apu_mmio_read(d, base + off, 4) == 0x123400 + off);
        }
        for (unsigned off = 0x6000; off < yend; off += 4) {
            mcpx_apu_mmio_write(d, base + off, off, 4);
            CHECK(mcpx_apu_mmio_read(d, base + off, 4) == off);
        }
        for (unsigned off = 0xa000; off < 0xe000; off += 4) {
            unsigned index = (off - 0xa000) / 4;
            dsp->core.pram_opcache[index] = dsp;
            mcpx_apu_mmio_write(d, base + off, off, 4);
            CHECK(mcpx_apu_mmio_read(d, base + off, 4) == off);
            CHECK(dsp->core.pram_opcache[index] == NULL);
        }
        uint64_t failures = d->dsp_unsupported_mmio;
        mcpx_apu_mmio_write(d, base + 1, 5, 4);
        mcpx_apu_mmio_write(d, base, 5, 2);
        mcpx_apu_mmio_write(d, base, 0xff123456, 4);
        mcpx_apu_mmio_write(d, base + 0xe000, 5, 4);
        mcpx_apu_mmio_write(d, base + 0xfffc, 3, 4);
        CHECK(d->dsp_unsupported_mmio == failures + 5);
        CHECK(mcpx_apu_mmio_read(d, base, 4) == 0x123400);
        CHECK(dsp->core.cycle_count == 0); /* no claimed instruction execution */
    }
    for (unsigned i = 0; i < 1024; ++i) {
        mcpx_apu_mmio_write(d, 0x35000 + i * 4, i, 4);
        CHECK(mcpx_apu_mmio_read(d, 0x33000 + i * 4, 4) == i);
        mcpx_apu_mmio_write(d, 0x33000 + i * 4, i + 17, 4);
        CHECK(mcpx_apu_mmio_read(d, 0x35000 + i * 4, 4) == i + 17);
    }
    CHECK(d->ep.dsp->core.xram[0] == 0x123400); /* banks independent */
    CHECK(d->monitor.pending_samples == 0);
    dma_address_tests();
    dma_descriptor_tests();
    dma_peripheral_tests();
    dma_chain_tests();
    command_writeback_tests();
    circular_transport_tests();
    circular_controller_tests();
    fifo16_output_tests();
    fifo_controller_tests();
    dma_transfer_tests(d->gp.dsp);
    dma_transfer_tests(d->ep.dsp);
    bootstrap_tests(d);
    d->gp.dsp->bootstrap_loaded = true;
    d->gp.dsp->core.pram[0] = 0;
    d->gp.dsp->core.pram[1] = 0x07f432; /* synthetic MOVEP #data,X:FFFFB2 */
    d->gp.dsp->core.pram[2] = 0x123456;
    DspExecSnapshot probe = {0};
    uint32_t before_irq = d->gp.dsp->interrupts;
    CHECK(mcpx_apu_dsp_probe_bootstrap(d->gp.dsp, &probe));
    CHECK(probe.faulted && probe.instructions == 1 && probe.pc == 1);
    CHECK(d->gp.dsp->core.pram[0] == 0 && d->gp.dsp->core.pram[2] == 0x123456);
    CHECK(d->gp.dsp->interrupts == before_irq);
    d->gp.dsp->bootstrap_loaded = false;
    CHECK(!mcpx_apu_dsp_probe_bootstrap(d->gp.dsp, &probe));
    free(d->gp.dsp); free(d->ep.dsp);
    qemu_mutex_destroy(&d->lock); free(d);
    printf("DSP host memory: %u checks passed\n", checks);
    return 0;
}
