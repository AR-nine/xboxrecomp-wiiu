"""Block-local flag elimination must preserve register writes and branch decisions."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

if __name__ == "__main__" and not __package__:
    if len(sys.argv) < 2:
        raise SystemExit("usage: test_dead_flags_codegen.py PATCHED_XBOXRECOMP_ROOT")
    sys.path.insert(0, str(Path(sys.argv.pop(1)).resolve()))

from tools.recomp.cafeos_memory import lower_cafeos_memory
from tools.recomp.disasm import BasicBlock, Disassembler
from tools.recomp.lifter import Lifter, lift_basic_block
from tools.recomp.translator import _merge_flag_states


BASE = 0x10000


def _lift(hex_code, optimize=None, incoming=None, *, cafeos=True, frame=False):
    data = bytes.fromhex(hex_code)
    insns = Disassembler().disassemble_function(data, BASE, BASE + len(data))
    assert insns[-1].end_address == BASE + len(data)
    lifter = Lifter()
    lifter.func_start, lifter.func_end = BASE, BASE + 0x100
    lifter.needs_cf = True
    lifter.cafeos_tls = cafeos
    lifter.publishes_ebp = frame
    if optimize is not None:
        lifter.eliminate_dead_flags = optimize
    lines, state = lift_basic_block(lifter, BasicBlock(BASE, insns), incoming)
    return "\n".join(lines), state


# ADD's result is copied, SUB overwrites its flags, ADC consumes SUB's
# borrow, and the final fused CMP + Jcc must see the updated EBX.
PREFIX = "01d0 89c6 29d0 11cb 39d8"
JCC = ("jo", "jno", "jb", "jae", "je", "jne", "jbe", "ja",
       "js", "jns", "jp", "jnp", "jl", "jge", "jle", "jg")


class DeadFlagsTests(unittest.TestCase):
    def test_desktop_keeps_original_lowering(self):
        sample = "01d0 89c6 29d0 7502"
        self.assertEqual(_lift(sample, cafeos=False), _lift(sample, False))

    def test_memory_alu_reads_once(self):
        for opcode, width in (("0308", 32), ("660308", 16), ("0208", 8),
                              ("0108", 32), ("662908", 16), ("3008", 8)):
            with self.subTest(opcode=opcode):
                code = lower_cafeos_memory(_lift(opcode + " 7502")[0])
                self.assertEqual(code.count(f"MEM_READ{width}(eax)"), 1, code)
                if opcode in ("0108", "662908", "3008"):
                    self.assertIn(f"MEM_WRITE{width}(eax, _fa);", code)

    def test_frame_publication_barriers(self):
        call = "e800000000"
        for middle, count in (("89c0", 1), ("83ec10", 1), ("8b06", 2),
                              ("89cd", 2), ("6689cd", 2), (call, 2)):
            with self.subTest(middle=middle):
                code, _ = _lift(f"89e5 {middle} {call}", frame=True)
                self.assertEqual(code.count("g_ebp = ebp;"), count, code)
                self.assertEqual(code.count("g_seh_ebp = ebp;"), count, code)
                self.assertNotIn("eax = eax;", code)
                self.assertIn("RECOMP_ABI_CALL", code)

    def test_default_removes_only_overwritten_work(self):
        sample = "01d0 89c6 29d0 7502"  # add; mov; sub; jne
        before, state = _lift(sample, False)
        after, new_state = _lift(sample)
        self.assertEqual((after, new_state), _lift(sample, True))
        self.assertEqual(new_state, state)
        self.assertEqual(before.count("_fa = "), 2)
        self.assertEqual(after.count("_fa = "), 1)
        self.assertEqual(after.count("_fb = "), 1)
        self.assertIn("eax = eax + edx;", after)
        self.assertIn("esi = eax;", after)
        self.assertIn("eax = eax - edx;", after)
        self.assertEqual(after.splitlines()[-1], before.splitlines()[-1])

    def test_overwritten_register_setters_preserve_their_destinations(self):
        tail, _ = _lift("39ca", False)
        for first, write in (("39d8", ""), ("85d2", ""), ("31c0", "eax = 0;"),
                             ("40", "eax++;"), ("48", "eax--;"),
                             ("f7d9", "ecx = "), ("d1e2", "edx = edx << 1;"),
                             ("00d8", "SET_LO8("), ("6601d8", "SET_LO16(")):
            with self.subTest(opcode=first):
                out, _ = _lift(first + " 39ca", True)
                self.assertTrue(out.endswith(tail))
                prefix = out[:-len(tail)]
                if write:
                    self.assertIn(write, prefix)
                self.assertNotRegex(prefix, r"_(?:fa|fb|fas|fbs|cf)\s*=")

    def test_readers_and_boundaries_keep_the_compare(self):
        # Deliberately include a subsequent overwrite even for branch
        # boundaries. No analysis may look past an earlier exit.
        for name, middle in (
            ("setp", "0f9ac0"), ("cmovb", "0f42c1"), ("lahf", "9f"),
            ("pushfd", "9c"), ("loope", "e102"), ("loopne", "e002"),
            ("jpe", "7a02"), ("jmp", "eb02"), ("call", "e800000000"),
            ("unhandled", "0f0b"), ("repe cmpsb", "f3a6"),
            ("repne scasb", "f2ae"),
        ):
            with self.subTest(reader=name):
                sample = f"39d8 {middle} 85d2"
                self.assertEqual(_lift(sample, True), _lift(sample, False))

    def test_preserved_or_consumed_carry(self):
        # INC/DEC preserve CF, and shifts with a masked count of zero
        # preserve it too. Carry-fed arithmetic needs it before the write.
        for middle in ("40", "48", "d3e0", "c1e800", "c1f820", "d3c0",
                       "11cb", "19db", "d1d0", "d1d8", "f5"):
            with self.subTest(opcode=middle):
                sample = f"01d0 {middle} 7202"  # add eax, edx; ...; jb
                base, state = _lift(sample, False)
                out, new_state = _lift(sample, True)
                carry = next(s for s in base.splitlines() if s.startswith("_cf ="))
                self.assertIn(carry, out)
                self.assertLess(out.index(carry), out.index("eax = eax + edx;"))
                self.assertEqual(new_state, state)
                self.assertEqual(out.splitlines()[-1], base.splitlines()[-1])

    def test_reads_and_atomic_operations_are_still_emitted(self):
        for first, effect in (("3908", "MEM32(eax)"), ("8500", "MEM32(eax)"),
                              ("f00108", "RECOMP_ATOMIC_ADD32(")):
            with self.subTest(opcode=first):
                out, _ = _lift(first + " 39d8", True)
                code = "\n".join(s.partition("/*")[0] for s in out.splitlines())
                self.assertEqual(code.count(effect), 1)

    def test_fused_compare_and_fallthrough_survive_a_join(self):
        states = []
        for sample in ("01d0 39d8 7402", "01d0 39ca"):
            base, state = _lift(sample, False)
            out, new_state = _lift(sample, True)
            self.assertEqual(new_state, state)
            # Everything from the final compare through the exit survives.
            self.assertTrue(out.endswith(base[base.rindex("_fa = "):]), out)
            states.append(new_state)
        joined = _merge_flag_states(states)
        self.assertIsNotNone(joined)
        branch, _ = _lift("7a02", True, joined)
        self.assertIn("RECOMP_PARITY8", branch)
        self.assertNotIn("_flags", branch)

    def test_all_integer_branch_opcodes(self):
        for cc, mnemonic in enumerate(JCC):
            with self.subTest(branch=mnemonic):
                sample = f"{PREFIX} {0x70 + cc:02x}02"
                base, state = _lift(sample, False)
                out, new_state = _lift(sample, True)
                self.assertLess(out.count("_fa = "), base.count("_fa = "))
                self.assertEqual(state, new_state)
                branch = out.splitlines()[-1]
                self.assertEqual(branch, base.splitlines()[-1])
                self.assertIn(f"/* {mnemonic}:", branch)
                self.assertNotIn("_flags", branch)

    def test_all_integer_branches_against_x86(self):
        cc = shutil.which("gcc") or shutil.which("clang")
        if not cc:
            # A devkitPPC build host may have no native C compiler. In that
            # case let the cross-compiler evaluate the sweep at compile time.
            dkp = Path(os.environ.get("DEVKITPPC", "/opt/devkitpro/devkitPPC"))
            cross = (shutil.which("powerpc-eabi-g++")
                     or shutil.which("powerpc-eabi-g++", path=str(dkp / "bin"))
                     or shutil.which("powerpc-eabi-g++", path=r"C:\devkitPro\devkitPPC\bin"))
            if not cross:
                self.skipTest("requires native GCC/Clang or devkitPPC")
            subprocess.run([cross, "-std=c++17", "-ffreestanding", "-x", "c++",
                            "-fsyntax-only", "-"], input=_c_source(constexpr=True),
                           text=True, check=True)
            return
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / "flags.c", Path(tmp) / "flags.exe"
            src.write_text(_c_source(), encoding="utf-8")
            subprocess.run([cc, "-O2", str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


def _c_source(constexpr=False):
    # For every edge pair, verify both versions against a separate x86
    # reference. After the ADD and SUB, EAX = x and borrow = carry(x+y).
    source = ["""
#include <stdint.h>
#define CMP_EQ(a,b) ((a)==(b))
#define CMP_NE(a,b) ((a)!=(b))
#define CMP_B(a,b)  ((a)<(b))
#define CMP_AE(a,b) ((a)>=(b))
#define CMP_BE(a,b) ((a)<=(b))
#define CMP_A(a,b)  ((a)>(b))
#define CMP_L(a,b)  ((int32_t)(a)<(int32_t)(b))
#define CMP_GE(a,b) ((int32_t)(a)>=(int32_t)(b))
#define CMP_LE(a,b) ((int32_t)(a)<=(int32_t)(b))
#define CMP_G(a,b)  ((int32_t)(a)>(int32_t)(b))
#define RECOMP_PARITY8(a) (!__builtin_parity((uint8_t)(a)))
"""]
    checks = []
    qualifier = "constexpr " if constexpr else ""
    for cc, name in enumerate(JCC):
        code = f"{PREFIX} {0x70 + cc:02x}02"
        target = BASE + len(bytes.fromhex(code)) + 2
        for mode in (False, True):
            body, _ = _lift(code, mode)
            fn = f"{name}_{int(mode)}"
            # constexpr cannot evaluate a goto. Preserve the original
            # predicate and replace only the jump with its taken value.
            label = f"loc_{target:08X}"
            if constexpr:
                body = body.replace(f"goto {label};", "taken=1;")
            else:
                body = f"taken=1;\n{body}\n    taken=0;\n{label}:"
            source.append(f"""
static {qualifier}int {fn}(uint32_t x, uint32_t y) {{
    uint32_t eax=x, edx=y, ebx=y, ecx=0, esi=0, _fa=0, _fb=0;
    int32_t _fas=0, _fbs=0;
    int _cf=0, taken=0;
    {body}
    if (eax!=x || esi!=x+y || ebx!=y+(x+y<x)) return -1;
    return taken;
}}""")
            checks.append(f"if ({fn}(x,y)!=expected[{cc}]) return {1+2*cc+mode};")
    source.append(qualifier + """int verify(void) {
    const uint32_t v[] = {0,1,2,0x7f,0x80,0xff,0x100,0x7fffffff,0x80000000,0xffffffff};
    for (unsigned i=0; i<sizeof v/sizeof *v; ++i)
    for (unsigned j=0; j<sizeof v/sizeof *v; ++j) {
        uint32_t x=v[i], y=v[j], b=y+(x+y<x), r=x-b;
        int cf=x<b, zf=!r, sf=r>>31, of=((x^b)&(x^r))>>31, pf=1;
        for (unsigned bit=0; bit<8; ++bit) pf ^= (r>>bit)&1;
        int expected[] = {of,!of,cf,!cf,zf,!zf,cf||zf,!cf&&!zf,
                          sf,!sf,pf,!pf,sf!=of,sf==of,zf||sf!=of,!zf&&sf==of};
""")
    epilogue = ('static_assert(verify()==0, "branch or register mismatch");'
                if constexpr else "int main(void) { return verify(); }")
    return "\n".join(source + checks + ["    } return 0;\n}", epilogue])


if __name__ == "__main__":
    unittest.main()
