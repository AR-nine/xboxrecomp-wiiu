"""Original, title-independent CafeOS MXCSR lowering tests.
Run: python test_mxcsr_codegen.py <patched-xboxrecomp-root>
"""
import sys
import unittest
from pathlib import Path

if len(sys.argv) != 2:
    raise SystemExit(__doc__)
sys.path.insert(0, str(Path(sys.argv.pop(1)).resolve()))
from tools.recomp.disasm import Instruction, Operand
from tools.recomp.lifter import Lifter


class MxcsrTest(unittest.TestCase):
    def instruction(self, mnemonic):
        i = Instruction(0x11000, 4, mnemonic, "dword ptr [esp + 4]", "")
        i.operands = [Operand(type="mem", mem_base="esp", mem_disp=4, mem_size=4)]
        return i

    def test_store(self):
        l = Lifter()
        l.cafeos_tls = True
        self.assertEqual(l.lift_instruction(self.instruction("stmxcsr")),
                         ["MEM32(esp + 4) = g_mxcsr;"])

    def test_load(self):
        l = Lifter()
        l.cafeos_tls = True
        self.assertEqual(l.lift_instruction(self.instruction("ldmxcsr")),
                         ["xr_recomp_set_mxcsr(MEM32(esp + 4), 0x00011000u);"])

    def test_desktop_unchanged(self):
        self.assertIn("RECOMP_UNIMPL", Lifter().lift_instruction(self.instruction("ldmxcsr"))[0])


if __name__ == "__main__":
    unittest.main()
