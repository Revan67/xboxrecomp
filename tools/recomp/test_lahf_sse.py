"""Execute lifted SSE/LAHF flag transfers and the MSVC parity idiom.

The expected AH bytes come from the x86 ZF/PF/CF truth table, including
unordered operands. Varying the incoming AH exposes the old no-op lowering.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from .disasm import BasicBlock, Instruction, Operand
from .lifter import Lifter, lift_basic_block


def instruction(address, mnemonic, operands=(), op_str=""):
    item = Instruction(address, 1, mnemonic, op_str, "")
    item.operands = list(operands)
    return item


class LahfSseTest(unittest.TestCase):
    def emit(self, mnemonic="ucomiss", split=False, intervening=()):
        compare = instruction(0, mnemonic, [Operand(type="reg", reg="xmm0"),
                                            Operand(type="reg", reg="xmm1")])
        consumer = list(intervening) + [instruction(1, "lahf"),
                    instruction(2, "test", [Operand(type="reg", reg="ah"),
                                              Operand(type="imm", imm=0x44)]),
                    instruction(3, "jp", op_str="0x40")]
        consumer[-1].jump_target = 0x40
        lifter = Lifter()
        lifter.func_start, lifter.func_end = 0, 0x80
        if split:
            first, flags = lift_basic_block(lifter, BasicBlock(start=0, instructions=[compare]))
            rest, _ = lift_basic_block(lifter, BasicBlock(start=1, instructions=consumer), flags)
            return "\n".join(first + rest)
        out, _ = lift_basic_block(lifter, BasicBlock(start=0, instructions=[compare] + consumer))
        return "\n".join(out)

    def test_all_sse_compare_variants_transfer_flags(self):
        for mnemonic in ("comiss", "ucomiss", "comisd", "ucomisd"):
            for split in (False, True):
                with self.subTest(mnemonic=mnemonic, split=split):
                    code = self.emit(mnemonic, split)
                    self.assertIn("eax & 0xFFFF00FFu", code)
                    self.assertIn("0x47u", code)
                    self.assertIn("RECOMP_PARITY8", code)

    def test_flag_preserving_xmm_write_uses_compare_snapshot(self):
        move = instruction(1, "movss", [Operand(type="reg", reg="xmm0"),
                                        Operand(type="reg", reg="xmm1")])
        code = self.emit(intervening=[move])
        self.assertLess(code.index("_fca ="), code.index("/* movss */"))
        transfer = next(line for line in code.splitlines() if "lahf: SSE" in line)
        self.assertIn("_fca < _fcb", transfer)
        self.assertNotIn("xmm", transfer)

    def test_integer_flag_write_invalidates_sse_transfer(self):
        compare = instruction(1, "cmp", [Operand(type="reg", reg="ecx"),
                                          Operand(type="imm", imm=0)])
        self.assertNotIn("lahf: SSE", self.emit(intervening=[compare]))

    def test_emitted_float_gate_runs_correctly_at_O2(self):
        cc = (os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc"))
        if not cc and Path(r"C:\Program Files\LLVM\bin\clang.exe").exists():
            cc = r"C:\Program Files\LLVM\bin\clang.exe"
        if not cc:
            self.skipTest("no C compiler available")
        emitted = self.emit()
        source = r'''
#include <stdint.h>
#include <stdio.h>
#include <math.h>
static int parity(uint32_t x) { x &= 255; x ^= x >> 4; x ^= x >> 2; x ^= x >> 1; return (~x)&1; }
#define RECOMP_PARITY8(x) parity(x)
#define HI8(x) (((x) >> 8) & 255u)
static uint32_t gate(float a, float b, uint32_t seed, int *taken) {
    struct { float f[4]; } xmm0={{a}}, xmm1={{b}};
    uint32_t eax=seed, _fa=0, _fb=0;
    int32_t _fas=0, _fbs=0;
    double _fca=0, _fcb=0;
''' + emitted + r'''
    *taken=0; return eax;
loc_00000040: ;
    *taken=1; return eax;
}
int main(void) {
    struct { float a,b; unsigned ah; int taken; } cases[] = {
        {1,2,0x03,1}, {2,1,0x02,1}, {0,0,0x42,0}, {-0.0f,0,0x42,0},
        {-2,-1,0x03,1}, {INFINITY,INFINITY,0x42,0},
        {-INFINITY,INFINITY,0x03,1}, {NAN,0,0x47,1},
        {0,NAN,0x47,1}, {NAN,NAN,0x47,1}
    };
    for (unsigned i=0; i<sizeof(cases)/sizeof(cases[0]); ++i)
        for (unsigned ah=0; ah<256; ++ah) {
            uint32_t seed=0xA57B00CDu | (ah<<8);
            int taken=-1;
            uint32_t result=gate(cases[i].a,cases[i].b,seed,&taken);
            uint32_t want=0xA57B00CDu | (cases[i].ah<<8);
            if (result!=want || taken!=cases[i].taken) {
                printf("case=%u seed=%08X result=%08X want=%08X branch=%d\n", i,seed,result,want,taken);
                return 1;
            }
        }
    puts("OK: 2560 lifted LAHF/parity cases");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            src = Path(directory) / "lahf.c"
            exe = Path(directory) / "lahf.exe"
            src.write_text(source)
            built = subprocess.run([cc, "-O2", str(src), "-o", str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
