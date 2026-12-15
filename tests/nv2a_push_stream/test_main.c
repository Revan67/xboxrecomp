#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_push_stream.h"
#include "nv2a_dma_decode.h"

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct Fixture {
    Nv2aPushStream s;
    uint32_t ram[256], methods[32], values[32], calls, completion;
} Fixture;
static int read_word(void *p, uint32_t at, uint32_t *word)
{
    Fixture *f = p;
    CHECK(at < sizeof(f->ram) && !(at & 3));
    *word = f->ram[at / 4];
    return 1;
}
static void method(void *p, uint32_t sub, uint32_t m, uint32_t value)
{
    Fixture *f = p;
    CHECK(sub == 0 && f->calls < 32);
    /* The parameter is not yet acknowledged when its callback runs. */
    CHECK(f->ram[f->s.get / 4] == value);
    f->methods[f->calls] = m;
    f->values[f->calls++] = value;
    if (m == 0x1d70) f->completion = value;
}
static uint32_t run(Fixture *f, uint32_t get, uint32_t put, uint32_t budget)
{
    return nv2a_push_run(&f->s, get, put, sizeof(f->ram), budget, f, read_word, method);
}
int main(void)
{
    Fixture f = {0};
    uint32_t get;
    /* First submission is consumed, including partial packets across PUTs. */
    f.ram[4] = (2u << 18) | 0x1d6c;
    f.ram[5] = 0; f.ram[6] = 37;
    CHECK(run(&f, 16, 20, 100) == 20 && f.calls == 0 && f.s.remaining == 2);
    CHECK(run(&f, 20, 24, 100) == 24 && f.calls == 1 && f.completion == 0);
    CHECK(run(&f, 24, 28, 100) == 28 && f.calls == 2 && f.completion == 37);
    CHECK(f.methods[0] == 0x1d6c && f.methods[1] == 0x1d70);
    CHECK(run(&f, 28, 28, 100) == 28 && f.calls == 2);
    /* Full values survive arbitrarily many five-bit wraps. */
    memset(&f, 0, sizeof(f));
    f.ram[0] = 0x400c1d70; f.ram[1] = 5; f.ram[2] = 69; f.ram[3] = 0xfffffffdu;
    get = run(&f, 0, 16, 2);
    CHECK(get == 8 && f.completion == 5);
    CHECK(run(&f, get, 16, 100) == 16 && f.completion == 0xfffffffdu && f.calls == 3);
    /* Jump backwards when PUT wraps, and old-style forward jump. */
    memset(&f, 0, sizeof(f));
    f.ram[60] = 0x11; f.ram[4] = 0x41d70; f.ram[5] = 71;
    CHECK(run(&f, 240, 24, 100) == 24 && f.completion == 71 && !f.s.fault);
    memset(&f, 0, sizeof(f));
    f.ram[0] = 0x20000010; f.ram[4] = 0x41d70; f.ram[5] = 73;
    CHECK(run(&f, 0, 24, 100) == 24 && f.completion == 73);
    /* CALL/RETURN persists across a bounded poll. */
    memset(&f, 0, sizeof(f));
    f.ram[0] = 0x42; f.ram[1] = 0x41d70; f.ram[2] = 79;
    f.ram[16] = 0x41d70; f.ram[17] = 77; f.ram[18] = 0x20000;
    CHECK(run(&f, 0, 12, 3) == 72 && f.completion == 77 && f.s.in_call);
    CHECK(run(&f, 72, 12, 100) == 12 && f.completion == 79 && !f.s.in_call);
    /* Invalid words/targets are not acknowledged; cycles are bounded. */
    memset(&f, 0, sizeof(f)); f.ram[0] = 3;
    CHECK(run(&f, 0, 4, 10) == 0 && f.s.fault);
    memset(&f, 0, sizeof(f)); f.ram[0] = 0x20000;
    CHECK(run(&f, 0, 4, 10) == 0 && f.s.fault);
    memset(&f, 0, sizeof(f)); f.ram[0] = 0x1001;
    CHECK(run(&f, 0, 4, 10) == 0 && f.s.fault);
    memset(&f, 0, sizeof(f)); f.ram[0] = 1;
    CHECK(run(&f, 0, 4, 10) == 0 && !f.s.fault);
    CHECK(run(&f, 1, 4, 10) == 1 && f.s.fault);
    /* Every possible split of a packet, then one word per service poll. */
    for (unsigned split = 0; split <= 17; ++split) {
        memset(&f, 0, sizeof(f));
        f.ram[0] = 0x40401d70;
        for (unsigned i = 0; i < 16; ++i) f.ram[i + 1] = 0x80000001u + 34 * i;
        get = run(&f, 0, split * 4, 100);
        CHECK(get == split * 4);
        while (get < 68) get = run(&f, get, 68, 1);
        CHECK(f.calls == 16 && !f.s.fault);
        for (unsigned i = 0; i < 16; ++i) {
            CHECK(f.methods[i] == 0x1d70);
            CHECK(f.values[i] == 0x80000001u + 34 * i);
        }
    }
    /* Nested calls fault at the unconsumed CALL; guest GET reset recovers. */
    memset(&f, 0, sizeof(f)); f.ram[0] = 0x42; f.ram[16] = 0x82;
    CHECK(run(&f, 0, 12, 100) == 64 && f.s.fault);
    f.ram[1] = 0x41d70; f.ram[2] = 81;
    CHECK(run(&f, 4, 12, 100) == 12 && !f.s.fault && f.completion == 81);
    /* Descriptor address validation, not a title-specific completion pointer. */
    uint32_t ramin[4096] = {0}, instance = 0, address = 0;
    ramin[16] = 8; ramin[17] = 0x8000011b;
    CHECK(nv2a_dma_instance(ramin, sizeof(ramin), 0, 8, 0, &instance) && instance == 0x11b0);
    CHECK(!nv2a_dma_instance(ramin, 4095, 0, 8, 0, &instance));
    CHECK(!nv2a_dma_instance(ramin, sizeof(ramin), 0, 8, 1, &instance));
    CHECK(!nv2a_dma_instance(ramin, sizeof(ramin), 0, 9, 0, &instance));
    ramin[17] = 0x8000ffff;
    CHECK(!nv2a_dma_instance(ramin, sizeof(ramin), 0, 8, 0, &instance));
    ramin[17] = 0x8001011b;
    CHECK(!nv2a_dma_instance(ramin, sizeof(ramin), 0, 8, 0, &instance));
    uint32_t descriptor[3] = {0x2b03d, 0x20, 0x01680003};
    CHECK(nv2a_dma_release_address(descriptor, 0, 0x4000000, &address) && address == 0x1680000);
    CHECK(nv2a_dma_release_address(descriptor, 28, 0x4000000, &address));
    CHECK(!nv2a_dma_release_address(descriptor, 32, 0x4000000, &address));
    CHECK(!nv2a_dma_release_address(descriptor, 1, 0x4000000, &address));
    CHECK(!nv2a_dma_release_address(descriptor, 0, 0x1680003, &address));
    CHECK(nv2a_dma_direct_span(descriptor, 4, 29, 0x1680021, &address)
          && address == 0x1680004);
    CHECK(!nv2a_dma_direct_span(descriptor, 4, 30, 0x4000000, &address));
    CHECK(!nv2a_dma_direct_span(descriptor, 4, 29, 0x1680020, &address));
    CHECK(!nv2a_dma_direct_span(descriptor, 4, UINT64_MAX, 0x4000000, &address));
    CHECK(!nv2a_dma_direct_span(descriptor, 4, 0, 0x4000000, &address));
    descriptor[0] = 0x2b002;
    CHECK(!nv2a_dma_release_address(descriptor, 0, 0x4000000, &address));
    descriptor[0] = 0x1b03d;
    CHECK(!nv2a_dma_release_address(descriptor, 0, 0x4000000, &address));
    descriptor[0] = 0x2903d;
    CHECK(!nv2a_dma_release_address(descriptor, 0, 0x4000000, &address));
    descriptor[0] = 0x2b03d; descriptor[1] = 3; descriptor[2] = 3;
    CHECK(nv2a_dma_release_address(descriptor, 0, 4, &address) && address == 0);
    CHECK(!nv2a_dma_release_address(descriptor, 0, 3, &address));
    descriptor[1] = 0xffffffffu;
    CHECK(!nv2a_dma_release_address(descriptor, 0xfffffffc, 0x4000000, &address));
    printf("%u checks passed\n", checks);
    return 0;
}
