"""Guarded local dispatch for a compressed one-pointer switch (synthetic)."""
import struct
import unittest
from unittest.mock import patch
from . import config
from .translator import FunctionTranslator


class SingleTargetSwitchTest(unittest.TestCase):
    def fixture(self, target=0x1016, scale=4):
        raw = bytearray(b'\xcc' * 0x50)
        # cmp eax, 2; ja default; movzx ecx, byte [eax+map]; jmp [ecx*4+table]
        raw[:22] = (bytes.fromhex('83f802771a0fb688') + struct.pack('<I', 0x1044)
                    + bytes.fromhex('ff24') + bytes([0x8d if scale == 4 else 0x4d])
                    + struct.pack('<I', 0x1040) + b'\x90'*3)
        raw[22:28] = bytes.fromhex('b82a000000c3')
        raw[31:34] = bytes.fromhex('31c0c3')
        struct.pack_into('<I', raw, 0x40, target)
        raw[0x44:0x47] = b'\0\0\0'
        db = {0x1000: {'_addr':0x1000, 'end':0x1022, 'section':'.text'}}
        sections = [config.Section('.text', 0x1000, len(raw), 0, len(raw), True)]
        return bytes(raw), db, sections

    def translate(self, **kwargs):
        raw, db, sections = self.fixture(**kwargs)
        with patch.object(config, '_SECTIONS', sections):
            t = FunctionTranslator(raw, db)
            return t.translate_function(0x1000, db[0x1000])

    def test_single_local_instruction_is_guarded_goto(self):
        c = self.translate()
        self.assertIn('if (_jt == 0x00001016u) goto loc_00001016;', c)
        self.assertIn('loc_00001016: ;', c)
        self.assertIn('RECOMP_ITAIL(_jt)', c)

    def test_pointer_into_instruction_is_not_promoted(self):
        self.assertNotIn('goto loc_00001017;', self.translate(target=0x1017))

    def test_outside_function_is_not_promoted(self):
        self.assertNotIn('goto loc_00001030;', self.translate(target=0x1030))

    def test_non_pointer_stride_is_not_promoted(self):
        self.assertNotIn('goto loc_00001016;', self.translate(scale=2))

    def test_instruction_set_resets_between_functions(self):
        raw, db, sections = self.fixture()
        with patch.object(config, '_SECTIONS', sections):
            t = FunctionTranslator(raw, db)
            t.translate_function(0x1000, db[0x1000])
            t.decode_function(0x101f, 0x1022)
            self.assertNotIn(0x1016, t.lifter.local_instruction_starts)


if __name__ == '__main__':
    unittest.main()
