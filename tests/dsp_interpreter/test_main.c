/* SPDX-License-Identifier: GPL-2.0-or-later
 * Synthetic DSP56300 instruction words. No game code or firmware. */
#include "dsp_exec.h"
#include "dsp_stack_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "line %u: %s\n", __LINE__, #x); exit(1); } } while (0)
static DspExecSnapshot state(DspExec *vm) { DspExecSnapshot s = {0}; dsp_exec_snapshot(vm, &s); return s; }
static void data_memory_tests(void)
{
    /* The instruction core must use the same supported GP/EP data banks as
     * the host-aperture and unified DMA layers. GP's two mixbuffer windows
     * alias each other; neither window exists in the EP's supported map. */
    for (unsigned gp = 0; gp < 2; ++gp) {
        DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        const uint32_t limits[] = {gp ? 0x1000u : 0xc00u,
                                   gp ? 0x800u : 0x100u};
        for (unsigned space = 0; space < 2; ++space) {
            uint32_t value = 0;
            CHECK(dsp_exec_write(vm, space, 0, 0x123456));
            CHECK(dsp_exec_write(vm, space, limits[space] - 1, 0xabcdef));
            CHECK(dsp_exec_read(vm, space, 0, &value)); CHECK(value == 0x123456);
            CHECK(dsp_exec_read(vm, space, limits[space] - 1, &value)); CHECK(value == 0xabcdef);
            value = 0x654321;
            CHECK(!dsp_exec_read(vm, space, limits[space], &value));
            CHECK(value == 0x654321 && state(vm).faulted);
            CHECK(dsp_exec_reset(vm));
            CHECK(!dsp_exec_write(vm, space, limits[space], 0x555555));
            CHECK(state(vm).faulted);
            CHECK(dsp_exec_reset(vm));
            CHECK(dsp_exec_read(vm, space, limits[space] - 1, &value)); CHECK(value == 0xabcdef);
        }
        if (gp) {
            for (unsigned i = 0; i < 0x400; ++i) {
                uint32_t value = 0;
                CHECK(dsp_exec_write(vm, 0, 0xc00 + i, 0x100000 + i));
                CHECK(dsp_exec_read(vm, 0, 0x1400 + i, &value)); CHECK(value == 0x100000 + i);
                CHECK(dsp_exec_write(vm, 0, 0x1400 + i, 0x200000 + i));
                CHECK(dsp_exec_read(vm, 0, 0xc00 + i, &value)); CHECK(value == 0x200000 + i);
            }
        }
        const uint32_t bad_x[] = {0x1000, 0x13ff, 0x1800, 0xffff7f};
        for (unsigned i = 0; i < sizeof(bad_x) / sizeof(bad_x[0]); ++i) {
            uint32_t value = 0x654321;
            CHECK(!dsp_exec_read(vm, 0, bad_x[i], &value));
            CHECK(value == 0x654321 && state(vm).faulted);
            CHECK(dsp_exec_reset(vm));
            CHECK(!dsp_exec_write(vm, 0, bad_x[i], 0x555555));
            CHECK(state(vm).faulted);
            CHECK(dsp_exec_reset(vm));
        }
        if (!gp) {
            const uint32_t gp_only[] = {0xc00, 0xfff, 0x1400, 0x17ff};
            for (unsigned i = 0; i < sizeof(gp_only) / sizeof(gp_only[0]); ++i) {
                uint32_t value = 0x654321;
                CHECK(!dsp_exec_read(vm, 0, gp_only[i], &value));
                CHECK(value == 0x654321 && state(vm).faulted);
                CHECK(dsp_exec_reset(vm));
                CHECK(!dsp_exec_write(vm, 0, gp_only[i], 0x555555));
                CHECK(state(vm).faulted);
                CHECK(dsp_exec_reset(vm));
            }
        }
        dsp_exec_destroy(vm);
    }
}
static void movec_immediate(DspExec *vm, unsigned reg, uint32_t value)
{
    uint32_t pc = state(vm).pc;
    CHECK(dsp_exec_write(vm, 2, pc, 0x05f400 | reg));
    CHECK(dsp_exec_write(vm, 2, pc + 1, value));
    CHECK(dsp_exec_step(vm));
}
static DspExec *resident_stack(bool gp, unsigned form, uint32_t limit)
{
    DspExec *vm = dsp_exec_create(gp); CHECK(vm != NULL);
    movec_immediate(vm, 0x2a, 0xbe0);
    movec_immediate(vm, 0x38, limit);
    if (form) movec_immediate(vm, 0x3a, 0x110002); /* SEN + Y selection */
    else {
        CHECK(dsp_exec_write(vm, 2, state(vm).pc, 0x0afa74)); /* BSET #20,OMR */
        CHECK(dsp_exec_step(vm));
    }
    CHECK((state(vm).registers[0x3a] & 0x100000) != 0);
    return vm;
}
static void stack_fault_unchanged(DspExec *vm, uint32_t op, uint32_t extension,
                                  const char *reason)
{
    uint32_t pc = state(vm).pc;
    CHECK(dsp_exec_write(vm, 2, pc, op));
    CHECK(dsp_exec_write(vm, 2, pc + 1, extension));
    DspExecSnapshot before = state(vm);
    CHECK(!dsp_exec_step(vm));
    DspExecSnapshot after = state(vm);
    CHECK(after.faulted && after.pc == before.pc);
    CHECK(after.instructions == before.instructions && after.cycles == before.cycles);
    CHECK(memcmp(after.registers, before.registers, sizeof(before.registers)) == 0);
    CHECK(strstr(after.reason, reason) != NULL);
}
static void resident_stack_tests(void)
{
    /* Manufacturer DSP56300FM Rev.3 5.4.3/A.2.5 and APR20 section 3.3:
     * 13->14 is resident, an additional push at SC=14 needs a spill.
     * These tests deliberately never assert an extension word order. */
    for (unsigned gp = 0; gp < 2; ++gp)
    for (unsigned form = 0; form < 2; ++form) {
        DspExec *vm = resident_stack(gp != 0, form, 0x20);
        for (unsigned depth = 1; depth <= 14; ++depth) {
            movec_immediate(vm, 0x3c, 0xaa0000 + depth);
            movec_immediate(vm, 0x3d, 0xbb0000 + depth);
            DspExecSnapshot s = state(vm);
            CHECK(s.registers[0x3b] == depth && s.registers[0x31] == depth);
            CHECK(s.registers[0x3c] == 0xaa0000 + depth && s.registers[0x3d] == 0xbb0000 + depth);
            CHECK(s.registers[0x2a] == 0xbe0 && !(s.registers[0x3a] & 0xe0000));
        }
        for (unsigned depth = 14; depth; --depth) {
            uint32_t pc = state(vm).pc;
            CHECK(dsp_exec_write(vm, 2, pc, 0x0445bd)); /* SSL->X1, no pop */
            CHECK(dsp_exec_write(vm, 2, pc + 1, 0x0444bc)); /* SSH->X0, pop */
            CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[5] == 0xbb0000 + depth);
            CHECK(state(vm).registers[0x31] == depth);
            CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[4] == 0xaa0000 + depth);
            CHECK(state(vm).registers[0x3b] == depth - 1 && state(vm).registers[0x31] == depth - 1);
        }
        stack_fault_unchanged(vm, 0x0444bc, 0, "underflow exception");
        CHECK(dsp_exec_reset(vm));
        CHECK(state(vm).registers[0x3a] == 2 && state(vm).registers[0x3b] == 0);
        CHECK(state(vm).registers[0x31] == 0 && state(vm).registers[0x2a] == 0xbe0);
        CHECK(state(vm).registers[0x38] == 0x20);
        dsp_exec_destroy(vm);

        const uint32_t pushes[] = {0x05f43c, 0x0d0100, 0x0bd880, 0x060180};
        for (unsigned i = 0; i < 4; ++i) {
            vm = resident_stack(gp != 0, form, 0x20);
            CHECK(dsp_exec_write(vm, 0, 0xbe0, 0x654321));
            for (unsigned depth = 0; depth < 14; ++depth) movec_immediate(vm, 0x3c, 0xaa0000 + depth);
            stack_fault_unchanged(vm, pushes[i], 0x123456, "stack spill");
            CHECK(dsp_exec_reset(vm));
            uint32_t value = 0;
            CHECK(dsp_exec_read(vm, 0, 0xbe0, &value)); CHECK(value == 0x654321);
            dsp_exec_destroy(vm);
        }
        /* A double push from depth 13 must fail before its FIRST push. */
        vm = resident_stack(gp != 0, form, 0x20);
        for (unsigned depth = 0; depth < 13; ++depth) movec_immediate(vm, 0x3c, depth + 1);
        stack_fault_unchanged(vm, 0x060180, 0x100, "stack spill");
        dsp_exec_destroy(vm);
        /* No extension exists at SP=SC=2, so a double pop is valid. */
        vm = resident_stack(gp != 0, form, 0x20);
        uint32_t pc = state(vm).pc;
        CHECK(dsp_exec_write(vm, 2, pc, 0x060180)); /* DO #1 */
        CHECK(dsp_exec_write(vm, 2, pc + 1, pc + 4));
        CHECK(dsp_exec_write(vm, 2, pc + 2, 0x00008c)); /* ENDDO */
        CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == 2);
        CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == 0);
        CHECK(state(vm).registers[0x3b] == 0 && !(state(vm).registers[0x39] & 0x8000));
        dsp_exec_destroy(vm);
        /* ENDDO from only one resident entry may not partially pop it. */
        vm = resident_stack(gp != 0, form, 0x20);
        movec_immediate(vm, 0x3c, 0x123456);
        stack_fault_unchanged(vm, 0x00008c, 0, "underflow exception");
        dsp_exec_destroy(vm);
        vm = resident_stack(gp != 0, form, 2);
        movec_immediate(vm, 0x3c, 1); movec_immediate(vm, 0x3c, 2);
        stack_fault_unchanged(vm, 0x05f43c, 3, "overflow exception");
        dsp_exec_destroy(vm);
        vm = resident_stack(gp != 0, form, 0xffffff);
        movec_immediate(vm, 0x3b, 0xabc123); /* All SP bits are depth in SEN. */
        CHECK(state(vm).registers[0x3b] == 0xabc123 && state(vm).registers[0x31] == 0);
        stack_fault_unchanged(vm, 0x0d0100, 0, "nonresident extended stack state");
        dsp_exec_destroy(vm);
        vm = resident_stack(gp != 0, form, 0x20);
        stack_fault_unchanged(vm, 0x0507b1, 0, "stack counter transition");
        dsp_exec_destroy(vm);
        /* Real call/return pairs keep all 14 resident return PCs intact. */
        vm = resident_stack(gp != 0, form, 0x20);
        pc = state(vm).pc;
        for (unsigned depth = 0; depth < 14; ++depth) {
            CHECK(dsp_exec_write(vm, 2, pc + depth * 2, 0x0d0000 | (pc + depth * 2 + 2)));
            CHECK(dsp_exec_write(vm, 2, pc + depth * 2 + 1, 0x00000c));
        }
        CHECK(dsp_exec_write(vm, 2, pc + 28, 0x00000c));
        for (unsigned depth = 1; depth <= 14; ++depth) {
            CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == depth);
        }
        for (unsigned depth = 14; depth; --depth) {
            CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == depth - 1);
            CHECK(state(vm).pc == pc + (depth - 1) * 2 + 1);
        }
        dsp_exec_destroy(vm);
        /* Natural end-of-DO double-pops are valid without any external fill. */
        vm = resident_stack(gp != 0, form, 0x20);
        pc = state(vm).pc;
        CHECK(dsp_exec_write(vm, 2, pc, 0x060280));
        CHECK(dsp_exec_write(vm, 2, pc + 1, pc + 2));
        CHECK(dsp_exec_write(vm, 2, pc + 2, 0));
        CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == 2);
        CHECK(dsp_exec_step(vm)); CHECK(state(vm).pc == pc + 2);
        CHECK(dsp_exec_step(vm)); CHECK(state(vm).pc == pc + 3);
        CHECK(state(vm).registers[0x3b] == 0 && state(vm).registers[0x31] == 0);
        dsp_exec_destroy(vm);
        vm = resident_stack(gp != 0, form, 0x20);
        stack_fault_unchanged(vm, 0x00000c, 0, "underflow exception");
        dsp_exec_destroy(vm);
        vm = resident_stack(gp != 0, form, 0x20);
        movec_immediate(vm, 0x3c, 0x123456);
        stack_fault_unchanged(vm, 0x0afc61, 0, "extended SSH bit access");
        dsp_exec_destroy(vm);
        vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
        movec_immediate(vm, 0x38, 0x20); movec_immediate(vm, 0x31, 7);
        stack_fault_unchanged(vm, 0x0afa74, 0, "stack mode transition");
        dsp_exec_destroy(vm);
        vm = resident_stack(gp != 0, form, 0x20);
        for (unsigned depth = 0; depth < 14; ++depth) movec_immediate(vm, 0x3c, depth + 1);
        pc = state(vm).pc;
        CHECK(dsp_exec_write(vm, 2, pc, 0x52f400)); /* MOVE #$7F,A2 */
        CHECK(dsp_exec_write(vm, 2, pc + 1, 0x7f));
        CHECK(dsp_exec_step(vm));
        stack_fault_unchanged(vm, 0x0bce00, 0x100, "conditional-call boundary");
        dsp_exec_destroy(vm);
        /* An SSH pop as the final body word cannot consume half a DO frame
         * before the implicit double pop discovers underflow. */
        vm = resident_stack(gp != 0, form, 0x20);
        pc = state(vm).pc;
        CHECK(dsp_exec_write(vm, 2, pc, 0x060180));
        CHECK(dsp_exec_write(vm, 2, pc + 1, pc + 2));
        CHECK(dsp_exec_step(vm));
        stack_fault_unchanged(vm, 0x0444bc, 0, "underflow exception");
        dsp_exec_destroy(vm);
    }
}
static void stack_plan_tests(void)
{
    /* Synthetic logical frame oracle; does NOT establish external SSH/SSL
     * word order. Exercise ring-slot wrapping and both operation widths. */
    for (unsigned depth = 1; depth <= 128; ++depth) {
        for (unsigned width = 1; width <= 2; ++width) {
            uint32_t slots[16] = {0}, spilled[256] = {0};
            uint32_t sp = 0, sc = 0, ep = 0;
            while (sp < depth) {
                unsigned n = depth - sp < width ? 1 : width;
                DspStackPlan p;
                CHECK(dsp_stack_plan(sp, sc, ep, 128, n, true, &p));
                for (unsigned i = 1; i <= n; ++i) slots[(sp + i) & 15] = sp + i;
                for (unsigned i = 0; i < p.transfers; ++i)
                    spilled[p.frame[i].word / 2] = slots[p.frame[i].slot];
                sp = p.sp; sc = p.sc; ep = p.ep;
                CHECK(sc <= 14 && sp >= sc && ep == 2 * (sp - sc));
            }
            while (sp) {
                unsigned n = sp < width ? 1 : width;
                DspStackPlan p;
                CHECK(dsp_stack_plan(sp, sc, ep, 128, n, false, &p));
                for (unsigned i = 0; i < n; ++i) CHECK(slots[(sp - i) & 15] == sp - i);
                for (unsigned i = 0; i < p.transfers; ++i)
                    slots[p.frame[i].slot] = spilled[p.frame[i].word / 2];
                sp = p.sp; sc = p.sc; ep = p.ep;
                CHECK(sc <= 14 && sp >= sc && ep == 2 * (sp - sc));
            }
            CHECK(sc == 0 && ep == 0);
        }
    }
    DspStackPlan p, sentinel;
    memset(&p, 0x5a, sizeof(p)); sentinel = p;
    CHECK(!dsp_stack_plan(0, 0, 0, 32, 1, false, &p));
    CHECK(!dsp_stack_plan(32, 14, 36, 32, 1, true, &p));
    CHECK(!dsp_stack_plan(14, 14, 0xfffffe, 32, 1, true, &p));
    CHECK(!dsp_stack_plan(16, 2, 0, 32, 1, false, &p));
    CHECK(!dsp_stack_plan(16, 1, 30, 32, 1, true, &p));
    CHECK(!dsp_stack_plan(0, 0, 0, 32, 3, true, &p));
    CHECK(!dsp_stack_plan(0x1000000, 14, 0, 0xffffff, 1, false, &p));
    CHECK(!dsp_stack_plan(0, 0, 0, 32, 1, true, NULL));
    CHECK(memcmp(&p, &sentinel, sizeof(p)) == 0);
}
/* Synthetic peripheral contract, not a claim about MCPX register semantics. */
typedef struct TestPeripheral { uint32_t value; unsigned writes; DspExec *vm; } TestPeripheral;
static bool test_read(void *opaque, uint32_t address, uint32_t *value)
{
    TestPeripheral *p = opaque;
    *value = p->value;
    return address == 0xffffc5;
}
static bool test_write(void *opaque, uint32_t address, uint32_t value)
{
    TestPeripheral *p = opaque;
    CHECK(!dsp_exec_step(p->vm)); /* callback reentry must be rejected */
    if (address != 0xffffc5) return false;
    p->value = value; ++p->writes;
    return true;
}
typedef struct WriteCapture { uint32_t address, value; unsigned count; } WriteCapture;
static bool capture_write(void *opaque, uint32_t address, uint32_t value)
{
    WriteCapture *p = opaque;
    p->address = address; p->value = value; ++p->count;
    return true; /* Synthetic device only; never attached to original firmware. */
}
static void cmpu_tests(void)
{
    const uint64_t values[] = {0, 1, 0xffffff, UINT64_C(0x1000000),
        UINT64_C(0x345678000000), UINT64_C(0x800000000000), UINT64_C(0xffffffffffff)};
    for (unsigned gp = 0; gp < 2; ++gp)
    for (unsigned d = 0; d < 2; ++d)
    for (unsigned g = 0; g <= 7; ++g) {
        if (g > 0 && g < 4) continue;
        for (unsigned a = 0; a < 7; ++a)
        for (unsigned b = 0; b < 7; ++b) {
            DspExec *vm = dsp_exec_create(gp != 0); CHECK(vm != NULL);
            uint64_t dst = values[a], src = values[b];
            unsigned srcreg = g == 4 ? 4 : g == 5 ? 6 : g == 6 ? 5 : 7;
            if (g) src &= UINT64_C(0xffffff000000);
            unsigned regs[] = {d ? 9u : 8u, d ? 13u : 12u, d ? 11u : 10u,
                               d ? 8u : 9u, d ? 12u : 13u, d ? 10u : 11u, srcreg, 0x39};
            uint32_t data[] = {(uint32_t)dst & 0xffffff, (uint32_t)(dst >> 24), 0xff,
                               (uint32_t)src & 0xffffff, (uint32_t)(src >> 24), 0x80,
                               (uint32_t)(src >> 24), 0xf3};
            for (unsigned i = 0; i < 8; ++i) {
                CHECK(dsp_exec_write(vm, 2, i * 2, i == 7 ?
                    (0x05f400 | regs[i]) : (0x40f400 | ((regs[i] & 7) << 16) | ((regs[i] & 0x18) << 17))));
                CHECK(dsp_exec_write(vm, 2, i * 2 + 1, data[i]));
                CHECK(dsp_exec_step(vm));
            }
            DspExecSnapshot before = state(vm);
            CHECK(dsp_exec_write(vm, 2, 16, 0x0c1ff0 | (g << 1) | d));
            CHECK(dsp_exec_step(vm));
            DspExecSnapshot after = state(vm);
            unsigned flags = dst < src ? 9 : dst == src ? 4 : 0;
            if ((after.registers[0x39] & 15) != flags)
                fprintf(stderr, "CMPU gp=%u d=%u g=%u a=%u b=%u sr=%x expected=%x A=%x:%x:%x B=%x:%x:%x pc=%x\n",
                    gp,d,g,a,b,after.registers[0x39],flags,before.registers[10],before.registers[12],before.registers[8],
                    before.registers[11],before.registers[13],before.registers[9],after.pc);
            CHECK((after.registers[0x39] & 15) == flags);
            CHECK((after.registers[0x39] & ~15u) == (before.registers[0x39] & ~15u));
            for (unsigned r = 8; r <= 13; ++r) CHECK(after.registers[r] == before.registers[r]);
            dsp_exec_destroy(vm);
        }
    }
}
int main(void)
{
    stack_plan_tests();
    printf("DSP extended-stack planner: %u checks passed\n", checks);
    checks = 0;
    data_memory_tests();
    resident_stack_tests();
    cmpu_tests();
    DspExec *vm = dsp_exec_create(true); CHECK(vm != NULL);
    CHECK(state(vm).pc == 0 && state(vm).cycles == 0);
    CHECK(dsp_exec_write(vm, 2, 0, 0)); /* NOP */
    char decoded[256]; unsigned decoded_length = 0;
    CHECK(dsp_exec_disassemble(vm, 0, decoded, sizeof(decoded), &decoded_length));
    CHECK(decoded_length == 1 && decoded[0] == 'n');
    CHECK(state(vm).pc == 0 && state(vm).instructions == 0 && state(vm).cycles == 0);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).pc == 1);
    CHECK(state(vm).instructions == 1 && state(vm).cycles > 0);
    CHECK(!dsp_exec_step(vm)); CHECK(state(vm).faulted); /* never run unloaded zeroes */
    CHECK(!dsp_exec_step(vm)); CHECK(state(vm).instructions == 1);
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_write(vm, 2, 0, 0x0d0003)); /* JSR P:3 */
    CHECK(dsp_exec_write(vm, 2, 1, 0));
    CHECK(dsp_exec_write(vm, 2, 3, 0x00000c)); /* RTS */
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).pc == 3);
    CHECK(state(vm).registers[0x31] == 1);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).pc == 1);
    CHECK(state(vm).registers[0x31] == 0);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).pc == 2);
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_write(vm, 2, 0, 0x0c0003)); /* JMP P:3 */
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).pc == 3);
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_write(vm, 2, 0, 0x014180)); /* ADD #1,A */
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x0c] == 1);
    CHECK(state(vm).registers[0x08] == 0 && state(vm).registers[0x0a] == 0);
    CHECK((state(vm).registers[0x39] & 0x0c) == 0); /* N/Z clear */
    const uint32_t rejected[] = {0x000001, 0x0c1e40, 0x000087, 0x000086, 0x000084};
    for (unsigned i = 0; i < sizeof(rejected)/sizeof(rejected[0]); ++i) {
        CHECK(dsp_exec_reset(vm)); CHECK(dsp_exec_write(vm, 2, 0, rejected[i]));
        CHECK(!dsp_exec_step(vm)); CHECK(state(vm).faulted);
        CHECK(state(vm).instructions == 0 && state(vm).pc == 0);
    }
    CHECK(dsp_exec_reset(vm));
    CHECK(!dsp_exec_write(vm, 2, 4096, 0)); CHECK(state(vm).faulted);
    CHECK(dsp_exec_reset(vm));
    CHECK(!dsp_exec_write(vm, 2, 0, 0x1000000)); CHECK(state(vm).faulted);
    CHECK(dsp_exec_reset(vm));
    uint32_t value = 0x123456;
    CHECK(!dsp_exec_read(vm, 0, 0xffffc5, &value));
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_write(vm, 2, 0, 0));
    CHECK(dsp_exec_step(vm));
    CHECK(!dsp_exec_disassemble(vm, 4096, decoded, sizeof(decoded), &decoded_length));
    CHECK(state(vm).pc == 1 && state(vm).instructions == 1 && state(vm).faulted);
    CHECK(value == 0x123456 && state(vm).faulted); /* no fake peripheral status */
    CHECK(dsp_exec_reset(vm));
    TestPeripheral peripheral = {0x654321, 0, vm};
    CHECK(dsp_exec_set_peripherals(vm, test_read, test_write, &peripheral));
    CHECK(dsp_exec_read(vm, 0, 0xffffc5, &value)); CHECK(value == 0x654321);
    CHECK(dsp_exec_write(vm, 0, 0xffffc5, 0x123456));
    CHECK(peripheral.value == 0x123456 && peripheral.writes == 1);
    /* Refused read must not leak the callback's temporary output. */
    value = 0xabcdef;
    CHECK(!dsp_exec_read(vm, 0, 0xffffc6, &value)); CHECK(value == 0xabcdef);
    CHECK(dsp_exec_reset(vm));
    CHECK(!dsp_exec_write(vm, 0, 0xffffc6, 0)); CHECK(peripheral.writes == 1);
    CHECK(dsp_exec_reset(vm));
    peripheral.value = 0x1000000;
    CHECK(!dsp_exec_read(vm, 0, 0xffffc5, &value)); CHECK(value == 0xabcdef);
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_set_peripherals(vm, NULL, NULL, NULL));
    CHECK(!dsp_exec_read(vm, 0, 0xffffc5, &value));
    WriteCapture capture = {0};
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_set_peripherals(vm, NULL, capture_write, &capture));
    /* MOVEP immediate,X:qq. NXP DSP56300FM 13-134: qq spans FFFF80..FFFFBF.
     * Validate instruction execution, not merely direct API memory writes. */
    for (unsigned qq = 0; qq < 64; ++qq) {
        CHECK(dsp_exec_reset(vm));
        CHECK(dsp_exec_write(vm, 2, 0, 0x07f400 | qq));
        CHECK(dsp_exec_write(vm, 2, 1, 0x123400 | qq));
        unsigned old_count = capture.count;
        CHECK(dsp_exec_step(vm));
        CHECK(capture.count == old_count + 1);
        CHECK(capture.address == 0xffff80 + qq && capture.value == (0x123400 | qq));
        CHECK(state(vm).pc == 2 && state(vm).instructions == 1);
    }
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_set_peripherals(vm, NULL, NULL, NULL));
    CHECK(dsp_exec_write(vm, 2, 0, 0x07f400));
    CHECK(dsp_exec_write(vm, 2, 1, 0x123456));
    CHECK(!dsp_exec_step(vm));
    CHECK(state(vm).instructions == 0 && state(vm).pc == 0 && state(vm).faulted);
    /* Unsupported 56300 registers must not become zero-width successful
     * writes in the inherited 56001 register table. All MOVEC forms reject
     * before reading memory, advancing an EA or touching a destination. */
    const unsigned unsupported_control[] = {0x30};
    const uint32_t control_forms[] = {
        0x0500a0, /* short immediate */
        0x05f420, /* long immediate */
        0x058020, /* X:aa -> control */
        0x050020, /* control -> X:aa */
        0x04c4a0, /* X0 -> control */
        0x0444a0  /* control -> X0 */
    };
    for (unsigned i = 0; i < sizeof(unsupported_control)/sizeof(unsupported_control[0]); ++i) {
        for (unsigned j = 0; j < 6; ++j) {
            CHECK(dsp_exec_reset(vm));
            CHECK(dsp_exec_write(vm, 2, 0,
                (control_forms[j] & ~0x3fu) | unsupported_control[i]));
            CHECK(dsp_exec_write(vm, 2, 1, 0x123456));
            CHECK(!dsp_exec_step(vm));
            DspExecSnapshot s = state(vm);
            CHECK(s.faulted && s.pc == 0 && s.instructions == 0);
            CHECK(strstr(s.reason, "unsupported DSP control register") != NULL);
            CHECK(s.registers[unsupported_control[i]] == 0);
        }
    }
    /* MCPX hardware-golden b2/b4 zero REP cases: arithmetic body is skipped,
     * preceding flags survive. Check immediate/register/short-memory/EA forms
     * using synthetic operands; this does not validate EP or timing. */
    const uint32_t zero_rep[] = {0x0600a0, 0x06c520, 0x062520, 0x065420};
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(dsp_exec_reset(vm));
        CHECK(dsp_exec_write(vm, 2, 0, zero_rep[i]));
        CHECK(dsp_exec_write(vm, 2, 1, 0x014180)); /* ADD #1,A, must skip */
        CHECK(dsp_exec_write(vm, 2, 2, 0x014180)); /* ADD #1,A, must execute */
        uint32_t before_sr = state(vm).registers[0x39];
        CHECK(dsp_exec_step(vm));
        DspExecSnapshot s = state(vm);
        CHECK(s.pc == 2 && s.instructions == 1);
        CHECK(s.registers[0x0c] == 0 && s.registers[0x39] == before_sr);
        CHECK(s.registers[0x3f] == 0);
        CHECK(dsp_exec_step(vm));
        CHECK(state(vm).pc == 3 && state(vm).registers[0x0c] == 1);
    }
    /* Nonzero count still executes the target the exact requested number. */
    for (unsigned count = 1; count <= 4; ++count) {
        CHECK(dsp_exec_reset(vm));
        CHECK(dsp_exec_write(vm, 2, 0, 0x0600a0 | (count << 8)));
        CHECK(dsp_exec_write(vm, 2, 1, 0x014180));
        CHECK(dsp_exec_write(vm, 2, 2, 0));
        CHECK(dsp_exec_step(vm));
        for (unsigned n = 0; n < count; ++n) CHECK(dsp_exec_step(vm));
        CHECK(state(vm).pc == 2 && state(vm).registers[0x0c] == count);
        CHECK(state(vm).registers[0x3f] == 0);
    }
    const uint32_t unsupported_omr[] = {
        0x0afa75, /* BSET #21,OMR: memory-switch configuration unsupported */
        0x05f43a  /* MOVEC #long,OMR: retain high bits until validation */
    };
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(dsp_exec_reset(vm));
        CHECK(dsp_exec_write(vm, 2, 0, unsupported_omr[i]));
        CHECK(dsp_exec_write(vm, 2, 1, 0x200002));
        DspExecSnapshot before = state(vm);
        CHECK(!dsp_exec_step(vm));
        DspExecSnapshot after = state(vm);
        CHECK(after.faulted && after.pc == 0 && after.instructions == 0);
        CHECK(strstr(after.reason, "unsupported DSP OMR mode bits") != NULL);
        CHECK(after.registers[0x3a] == before.registers[0x3a]);
        CHECK(after.registers[0x39] == before.registers[0x39]);
    }
    CHECK(dsp_exec_reset(vm));
    /* MOVEC #7,SC; MOVEC #0,SP. SP writes must not recompute SC. */
    CHECK(dsp_exec_write(vm, 2, 0, 0x0507b1));
    CHECK(dsp_exec_write(vm, 2, 1, 0x0500bb));
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == 7);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == 7);
    CHECK(state(vm).registers[0x3b] == 0);
    CHECK(dsp_exec_reset(vm));
    /* Explicit SSH push and read/pop exercise the same SC updates as calls. */
    CHECK(dsp_exec_write(vm, 2, 0, 0x0505bc)); /* MOVEC #5,SSH */
    CHECK(dsp_exec_write(vm, 2, 1, 0x0444bc)); /* MOVEC SSH,X0 */
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == 1);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x31] == 0);
    CHECK(state(vm).registers[4] == 5);
    CHECK(dsp_exec_reset(vm));
    /* Hardware-golden stack_two_deep/stack_ssl_rewrite and manual 5.4.3:
     * each half of a stack frame is 24 bits, not the inherited 16 bits. */
    CHECK(dsp_exec_write(vm, 2, 0, 0x05f43c)); /* MOVEC #long,SSH */
    CHECK(dsp_exec_write(vm, 2, 1, 0xabc123));
    CHECK(dsp_exec_write(vm, 2, 2, 0x05f43d)); /* MOVEC #long,SSL */
    CHECK(dsp_exec_write(vm, 2, 3, 0xdef456));
    CHECK(dsp_exec_write(vm, 2, 4, 0x0444bd)); /* MOVEC SSL,X0, no pop */
    CHECK(dsp_exec_write(vm, 2, 5, 0x0445bc)); /* MOVEC SSH,X1, pop */
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x3c] == 0xabc123);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[0x3d] == 0xdef456);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[4] == 0xdef456);
    CHECK(state(vm).registers[0x31] == 1);
    CHECK(dsp_exec_step(vm)); CHECK(state(vm).registers[5] == 0xabc123);
    CHECK(state(vm).registers[0x31] == 0);
    CHECK(dsp_exec_reset(vm));
    for (unsigned i = 0; i < 15; ++i) {
        CHECK(dsp_exec_write(vm, 2, i * 2, 0x05f43c));
        CHECK(dsp_exec_write(vm, 2, i * 2 + 1, 0xaa0001 + i));
        CHECK(dsp_exec_write(vm, 2, 30 + i, 0x0444bc));
    }
    for (unsigned i = 0; i < 15; ++i) {
        CHECK(dsp_exec_step(vm));
        CHECK(state(vm).registers[0x31] == i + 1);
        CHECK(state(vm).registers[0x3b] == i + 1);
    }
    for (unsigned i = 0; i < 15; ++i) {
        CHECK(dsp_exec_step(vm));
        CHECK(state(vm).registers[4] == 0xaa000f - i);
        CHECK(state(vm).registers[0x31] == 14 - i);
        CHECK(state(vm).registers[0x3b] == 14 - i);
    }
    CHECK(dsp_exec_reset(vm));
    CHECK(dsp_exec_write(vm, 2, 0, 0x051fb1)); /* SC >16 is undefined */
    CHECK(!dsp_exec_step(vm));
    CHECK(strstr(state(vm).reason, "undefined DSP stack counter value") != NULL);
    CHECK(state(vm).registers[0x31] == 0);
    CHECK(dsp_exec_reset(vm));
    const unsigned storage_reg[] = {0x2a, 0x38};
    for (unsigned i = 0; i < 2; ++i) {
        unsigned reg = storage_reg[i];
        CHECK(dsp_exec_write(vm, 2, 0, 0x05f400 | reg));
        CHECK(dsp_exec_write(vm, 2, 1, 0xabc123 + i));
        CHECK(dsp_exec_write(vm, 2, 2, 0x044480 | reg)); /* control -> X0 */
        CHECK(dsp_exec_step(vm));
        CHECK(state(vm).registers[reg] == 0xabc123 + i);
        CHECK(dsp_exec_step(vm));
        CHECK(state(vm).registers[4] == 0xabc123 + i);
        CHECK(dsp_exec_reset(vm));
        CHECK(state(vm).registers[reg] == 0xabc123 + i);
        CHECK(state(vm).registers[0x31] == 0 && state(vm).registers[0x3b] == 0);
    }
    CHECK(state(vm).registers[0x2a] == 0xabc123);
    CHECK(state(vm).registers[0x38] == 0xabc124);
    dsp_exec_destroy(vm);
    printf("DSP interpreter: %u checks passed\n", checks);
    return 0;
}
