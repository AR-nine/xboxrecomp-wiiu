"""Independent WBINVD lowering contract for a patched xboxrecomp checkout."""
import sys
import unittest
from pathlib import Path

if len(sys.argv) != 2:
    raise SystemExit("usage: test_wbinvd_codegen.py PATCHED_XBOXRECOMP_ROOT")
sys.path.insert(0, str(Path(sys.argv.pop(1)).resolve()))
from tools.recomp.disasm import Instruction
from tools.recomp.lifter import Lifter, _EFLAGS_PRESERVE


class WbinvdTest(unittest.TestCase):
    def test_cafeos_barrier(self):
        lifter = Lifter()
        lifter.cafeos_tls = True
        self.assertEqual(lifter.lift_instruction(Instruction(0x11000, 2, "wbinvd", "", "")),
                         ["__atomic_thread_fence(__ATOMIC_SEQ_CST); /* wbinvd */"])

    def test_flags_preserved(self):
        self.assertIn("wbinvd", _EFLAGS_PRESERVE)

    def test_desktop_unchanged(self):
        self.assertIn("RECOMP_UNIMPL",
                      Lifter().lift_instruction(Instruction(0x11000, 2, "wbinvd", "", ""))[0])


if __name__ == "__main__":
    unittest.main()
