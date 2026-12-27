"""Create a tiny original XBE data fixture for the default-main contract."""
from pathlib import Path
import struct
import sys

if len(sys.argv) != 2:
    raise SystemExit("Usage: make_fixture.py <mounted-SD-root>")
app = Path(sys.argv[1]) / "wiiu" / "apps" / "xr-default-smoke"
for subdir in ("game", "T", "U", "Z"):
    (app / subdir).mkdir(parents=True, exist_ok=True)

data = bytearray(0x600)
data[:4] = b"XBEH"
def u32(off, value):
    struct.pack_into("<I", data, off, value)
for off, value in {
    0x104: 0x10000, 0x108: 0x400, 0x10c: 0x3000,
    0x110: 0x178, 0x11c: 2, 0x120: 0x10200,
    0x128: 0x11000 ^ 0xa8fc57ab, 0x12c: 0x120a0,
    0x130: 65536, 0x158: 0x12000 ^ 0x5b6d40b6,
    0x500: 0x8000007f, 0x5a0: 0x120c0,
    0x5a4: 0x120c8, 0x5a8: 0x120d0, 0x5b0: 16,
    0x5c4: 0xabcdef01,
}.items():
    u32(off, value)
for i, section in enumerate(((4,0x11000,0x100,0x400,0x100),
                             (1,0x12000,0x1000,0x500,0x100))):
    for j, value in enumerate(section):
        u32(0x200+56*i+4*j, value)
data[0x400] = 0x90  # Never executed as x86 code.
target = app / "game" / "default.xbe"
if target.exists() and target.read_bytes() != data:
    raise SystemExit(f"Refusing to overwrite unrelated image: {target}")
target.write_bytes(data)
print(target)
