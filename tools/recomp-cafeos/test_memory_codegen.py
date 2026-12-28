"""Tests for the independent CafeOS memory lowering patch."""
import sys
import unittest
from pathlib import Path
if len(sys.argv) != 2:
    raise SystemExit("usage: test_memory_codegen.py PATCHED_XBOXRECOMP_ROOT")
sys.path.insert(0,str(Path(sys.argv.pop(1)).resolve()))
from tools.recomp.cafeos_memory import lower_cafeos_memory as lower

class LowerTests(unittest.TestCase):
    def test_register_address(self):
        self.assertEqual(lower("eax = MEM32(ebx + (ecx*4));"),
                         "eax = MEM_READ32(ebx + (ecx*4));")
    def test_nested(self):
        self.assertEqual(lower("MEM64(MEM32(esp)) = MEM64(esi);"),
                         "MEM_WRITE64(MEM_READ32(esp), MEM_READ64(esi));")
    def test_compound(self):
        self.assertEqual(lower("MEM16(eax) |= MEM16(ebx);"),
                         "XR_MEM_UPDATE(MEM_READ16, MEM_WRITE16, eax, |, MEM_READ16(ebx));")
    def test_signed_floats(self):
        self.assertEqual(lower("MEMF(eax) = SMEM16(ebx); x = MEMD(ecx);"),
                         "MEM_WRITEF(eax, MEM_READS16(ebx)); x = MEM_READD(ecx);")
    def test_comments(self):
        code='/* MEM32(0) = 5; */ printf("MEM8(0)"); // MEM16(a)'
        self.assertEqual(lower(code),code)
    def test_loop_body(self):
        self.assertEqual(lower("for(i=0;i<n;i++) MEM8(d+i)=MEM8(s+i);"),
                         "for(i=0;i<n;i++) MEM_WRITE8(d+i, MEM_READ8(s+i));")
    def test_reject_expression(self):
        with self.assertRaises(ValueError):
            lower("x = (MEM32(a) = 5);")

if __name__ == '__main__':
    unittest.main()
