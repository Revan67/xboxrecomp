"""Synthetic biased tables: no game code or game addresses are required."""
import struct
import unittest
from unittest.mock import patch

from . import config
from .translator import FunctionTranslator


class BiasedJumpTableTest(unittest.TestCase):
    BASE = 0x1000

    def fixture(self, negative=False, outside=False, single=False):
        raw = bytearray(b'\xcc' * 0x50)
        table = 0x20 if negative else 0x10
        raw[:7] = b'\xff\x24\x8d' + struct.pack('<I', self.BASE + table)
        slots = (table - 8, table - 4) if negative else (table + 4, table + 8)
        for slot, target in zip(slots, (0x28, 0x30)):
            value = self.BASE + target
            if outside and target == 0x30:
                value = self.BASE + 0x44
            if single and target == 0x30:
                value = 0
            struct.pack_into('<I', raw, slot, value)
        raw[0x28:0x2e] = bytes.fromhex('b80b000000c3')
        raw[0x30:0x36] = bytes.fromhex('b816000000c3')
        raw[0x40] = 0xc3
        db = {
            self.BASE: {'_addr': self.BASE, 'end': self.BASE + 0x24,
                        'section': '.text', 'has_prologue': True},
            self.BASE + 0x40: {'_addr': self.BASE + 0x40,
                              'end': self.BASE + 0x41, 'section': '.text'},
        }
        sections = [config.Section('.text', self.BASE, len(raw), 0, len(raw), True)]
        return bytes(raw), db, sections

    def test_positive_and_negative_bias_recover_local_arms(self):
        for negative in (False, True):
            with self.subTest(negative=negative):
                raw, db, sections = self.fixture(negative=negative)
                with patch.object(config, '_SECTIONS', sections):
                    translator = FunctionTranslator(raw, db)
                    translator.discover_cfg_ownership()
                    c = translator.translate_function(self.BASE, db[self.BASE])
                self.assertIn('loc_00001028: ;', c)
                self.assertIn('loc_00001030: ;', c)
                self.assertIn('goto loc_00001028;', c)
                self.assertIn('goto loc_00001030;', c)
                self.assertEqual(translator._recovered_cfg[self.BASE]['end'], 0x1036)
                self.assertNotIn(0x1040, translator.owned_function_starts)
                self.assertNotIn('loc_00001010:', c)  # table is not executable

    def test_does_not_cross_next_known_function_even_when_weak(self):
        raw, db, sections = self.fixture(outside=True)
        with patch.object(config, '_SECTIONS', sections):
            translator = FunctionTranslator(raw, db)
            translator.discover_cfg_ownership()
        self.assertNotIn(self.BASE, translator._recovered_cfg)

    def test_single_neighboring_pointer_is_not_enough(self):
        raw, db, sections = self.fixture(single=True)
        with patch.object(config, '_SECTIONS', sections):
            translator = FunctionTranslator(raw, db)
            translator.discover_cfg_ownership()
        self.assertNotIn(self.BASE, translator._recovered_cfg)

    def test_table_edges_reclaim_weak_seeds_without_direct_bridge(self):
        raw, db, sections = self.fixture()
        db[0x1040]['has_prologue'] = True
        for start, end in ((0x1028, 0x102e), (0x1030, 0x1036)):
            db[start] = {'_addr': start, 'end': end, 'section': '.text'}
        with patch.object(config, '_SECTIONS', sections):
            translator = FunctionTranslator(raw, db)
            translator.discover_cfg_ownership()
            c = translator.translate_function(self.BASE, db[self.BASE])
        self.assertEqual(translator.owned_function_starts, {0x1028, 0x1030})
        self.assertIn('goto loc_00001028;', c)
        self.assertIn('loc_00001030: ;', c)

    def test_non_pointer_stride_is_not_a_table(self):
        raw, db, sections = self.fixture()
        raw = raw[:2] + b'\x4d' + raw[3:]  # ecx*2 instead of ecx*4
        with patch.object(config, '_SECTIONS', sections):
            translator = FunctionTranslator(raw, db)
            translator.discover_cfg_ownership()
        self.assertNotIn(self.BASE, translator._recovered_cfg)


if __name__ == '__main__':
    unittest.main()
