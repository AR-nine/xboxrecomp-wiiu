"""Build a completely original three-function XBE for the portable ABI test."""
import json
import struct
import sys
from pathlib import Path

if len(sys.argv) != 2:
    raise SystemExit("usage: make_fixture.py OUTPUT_DIR")
root = Path(sys.argv[1])
root.mkdir(parents=True, exist_ok=True)
data = bytearray(0x700)
data[:4] = b"XBEH"

def u32(offset, value):
    struct.pack_into("<I", data, offset, value)

for offset, value in {
    0x104: 0x10000, 0x108: 0x600, 0x10c: 0x2000,
    0x110: 0x178, 0x118: 0x10300, 0x11c: 1, 0x120: 0x10200,
    0x128: 0x11000 ^ 0xa8fc57ab, 0x130: 65536, 0x158: 0x5b6d40b6,
    0x300: 0x1d0,
}.items():
    u32(offset, value)
title = "Portable ABI fixture".encode("utf-16-le")
data[0x30c:0x30c+len(title)] = title
for i, value in enumerate((4, 0x11000, 0x100, 0x600, 0x100, 0x10500)):
    u32(0x200+4*i, value)
data[0x500:0x506] = b".text\0"
# ADD writes dead flags. SUB borrows and ADC must still add the seventh unit.
# mov eax,[esp+4]; add eax,6; xor ecx,ecx; sub ecx,1; adc eax,0; call 0x11040; ret 4
first = bytes.fromhex("8b442404 83c006 31c9 83e901 83d000 e82c000000 c20400")
# mov ecx,eax; mov edx,fs:[0x18]; movd xmm0,eax; movd mm0,eax; fld1;
# sub esp,8; stmxcsr [esp]; mov [esp+4],0x3f80; ldmxcsr [esp+4];
# stmxcsr [esp+4]; add esp,8; wbinvd; ret
second = bytes.fromhex("89c1 648b1518000000 660f6ec0 0f6ec0 d9e8 83ec08 0fae1c24 c7442404803f0000 0fae542404 0fae5c2404 83c408 0f09 c3")
# mov eax,[esp+4]; xor ecx,ecx; add ecx,[eax]; mov [eax+4],ecx;
# The MMIO probe must see exactly one read, including the ADD source snapshot.
# mov esi,[esp+8]; mov edi,[esp+12]; mov ecx,2; cld; rep movsd; ret 12
third = bytes.fromhex("8b442404 31c9 0308 894804 8b742408 8b7c240c b902000000 fc f3a5 c20c00")
data[0x680:0x680+len(third)] = third
data[0x600:0x600+len(first)] = first
data[0x640:0x640+len(second)] = second
(root / "fixture.xbe").write_bytes(data)
functions = [
    {"start": f"0x{addr:08x}", "end": f"0x{addr+len(code):08x}",
     "name": f"sub_{addr:08X}", "size": len(code), "num_instructions": n}
    for addr, code, n in ((0x11000, first, 7), (0x11040, second, 13), (0x11080, third, 10))
]
for name, contents in (("functions.json", functions), ("labels.json", {}),
                       ("identified_functions.json", []), ("abi_functions.json", []),
                       ("summary.json", {"binary": "fixture.xbe"})):
    (root / name).write_text(json.dumps(contents), encoding="utf-8")
