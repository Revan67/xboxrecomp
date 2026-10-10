"""One-operand IMUL writes AX or DX:AX, not always EDX:EAX."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from .disasm import Instruction, Operand
from .lifter import Lifter


class NarrowImulTest(unittest.TestCase):
    def emit(self, operand):
        insn = Instruction(0, 1, "imul", "", "")
        insn.operands = [operand]
        return "\n".join(Lifter()._lift_imul(insn, insn.operands))

    def test_byte_result_does_not_write_edx(self):
        for reg in ("al", "ah", "bl", "dl"):
            code = self.emit(Operand(type="reg", reg=reg))
            self.assertNotIn("edx =", code)
            self.assertIn("SET_LO16(eax", code)

    def test_word_result_preserves_high_halves(self):
        code = self.emit(Operand(type="reg", reg="dx"))
        self.assertIn("SET_LO16(eax", code)
        self.assertIn("SET_LO16(edx", code)

    def test_native_exhaustive_bytes_and_word_boundaries(self):
        cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc")
        if not cc:
            self.skipTest("no native C compiler")
        variants = [(r, Operand(type="reg", reg=r)) for r in ("bl", "al", "ah", "dl", "bx", "dx", "ax")]
        variants += [("mem8", Operand(type="mem", mem_size=1, mem_base="esi")),
                     ("mem16", Operand(type="mem", mem_size=2, mem_base="esi"))]
        source = r'''
#include <stdint.h>
#include <stdio.h>
#define LO8(x) ((uint8_t)(x))
#define HI8(x) ((uint8_t)((x)>>8))
#define LO16(x) ((uint16_t)(x))
#define SET_LO16(x,v) ((x)=((x)&0xffff0000u)|(uint16_t)(v))
static uint16_t memory;
#define MEM8(x) ((uint8_t)memory)
#define MEM16(x) (memory)
static uint32_t eax,edx,ebx,esi;
'''
        for name, operand in variants:
            source += f"static void run_{name}(void) {{\n{self.emit(operand)}\n}}\n"
        source += r'''
int main(void) {
    unsigned cases=0;
    for(unsigned a=0;a<256;a++) for(unsigned b=0;b<256;b++) {
        for(unsigned variant=0;variant<5;variant++) {
            eax=0xA57B0000u|(b<<8)|a; edx=0x19C34D00u|b; ebx=0xFEDCBA00u|b; memory=b;
            unsigned operand=variant==1?a:b;
            uint32_t want=0xA57B0000u|(uint16_t)((int8_t)a*(int8_t)operand);
            uint32_t old_d=edx,old_b=ebx;
            switch(variant) { case 0:run_bl();break;case 1:run_al();break;
                case 2:run_ah();break;case 3:run_dl();break;default:run_mem8(); }
            if(eax!=want||edx!=old_d||ebx!=old_b) {
                printf("byte v=%u a=%u b=%u eax=%08X want=%08X edx=%08X\n",variant,a,b,eax,want,edx);return 1;
            }
            cases++;
        }
    }
    unsigned values[]={0,1,2,10,127,128,255,256,32767,32768,65534,65535};
    for(unsigned i=0;i<12;i++) for(unsigned j=0;j<12;j++) for(unsigned v=0;v<4;v++) {
        unsigned a=values[i],b=values[j];
        eax=0xA57B0000u|a;edx=0x19C30000u|b;ebx=0xFEDC0000u|b;memory=b;
        uint32_t product=(uint32_t)((int32_t)(int16_t)a*(int32_t)(int16_t)(v==2?a:b));
        uint32_t want_a=0xA57B0000u|(product&65535),want_d=0x19C30000u|(product>>16);
        switch(v) {case 0:run_bx();break;case 1:run_dx();break;case 2:run_ax();break;default:run_mem16();}
        if(eax!=want_a||edx!=want_d) {printf("word v=%u a=%u b=%u\n",v,a,b);return 1;}
        cases++;
    }
    printf("PASS: %u optimized narrow IMUL cases\n",cases);return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            src, exe = Path(directory)/"test.c", Path(directory)/"test.exe"
            src.write_text(source)
            built = subprocess.run([cc,"-O2",str(src),"-o",str(exe)],capture_output=True,text=True)
            self.assertEqual(built.returncode,0,built.stderr)
            run = subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)


if __name__ == "__main__":
    unittest.main()
