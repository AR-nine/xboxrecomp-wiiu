"""CafeOS IF lowering contract; desktop lowering is unchanged."""
import sys
import unittest
from pathlib import Path
if len(sys.argv) != 2:
    raise SystemExit("usage: test_cli_sti_codegen.py PATCHED_XBOXRECOMP_ROOT")
sys.path.insert(0, str(Path(sys.argv.pop(1)).resolve()))
from tools.recomp.disasm import Instruction
from tools.recomp.lifter import Lifter, _EFLAGS_PRESERVE

class CliStiTest(unittest.TestCase):
    def test_cafeos_if(self):
        lifter = Lifter()
        lifter.cafeos_tls = True
        for mnemonic, op, value in (("cli","&= ~",0),("sti","|= ",1)):
            with self.subTest(mnemonic=mnemonic):
                self.assertEqual(lifter.lift_instruction(Instruction(0x11000,1,mnemonic,"","")),
                    [f"g_eflags {op}0x200u; __atomic_signal_fence(__ATOMIC_SEQ_CST); xr_set_interrupts_enabled({value}); /* {mnemonic} */"])
    def test_arithmetic_flags_preserved(self):
        self.assertIn("cli", _EFLAGS_PRESERVE)
        self.assertIn("sti", _EFLAGS_PRESERVE)
    def test_desktop_unchanged(self):
        for mnemonic in ("cli","sti"):
            code = Lifter().lift_instruction(Instruction(0x11000,1,mnemonic,"",""))
            self.assertNotIn("xr_set_interrupts_enabled", "\n".join(code))
if __name__ == "__main__":
    unittest.main()
