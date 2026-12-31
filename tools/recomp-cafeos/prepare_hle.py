"""Add optional direct-entry guards only to requested cached-context functions."""
import argparse
from pathlib import Path
import re

HEADER = '#include "xr_game_hle.h"\n'
PROLOGUE = re.compile(
    r'^void sub_([0-9a-fA-F]{8})\(void\)\n\{\n    XR_RECOMP_CONTEXT\(\);\n',
    re.MULTILINE)


def prepare(directory, addresses):
    requested = set(addresses)
    if not requested or any(not 0 < va < 0xfe000000 for va in requested):
        raise ValueError("expected guest code addresses")
    found = set()
    edits = []

    def guard(match):
        va = int(match[1], 16)
        if va not in requested:
            return match[0]
        if va in found:
            raise ValueError(f"duplicate definition for {va:08X}")
        found.add(va)
        lines = (f'    XrManualGuestFn _xr_hle = xr_lookup_hle_hook(_xr_cpu->calls, 0x{va:08X}u);\n'
                 '    if (_xr_hle) { _xr_hle(); return; }\n')
        if match.string.startswith(lines, match.end()):
            return match[0]
        return match[0] + lines

    for path in sorted(directory.glob("recomp_[0-9]*.c")):
        raw = path.read_bytes()
        if b'#define XR_RECOMP_CACHED_CONTEXT 1' not in raw:
            continue
        code = raw.decode().replace('\r\n', '\n')
        updated = PROLOGUE.sub(guard, code)
        if updated != code:
            if HEADER not in updated:
                updated = HEADER + updated
            if b'\r\n' in raw:
                updated = updated.replace('\n', '\r\n')
            edits.append((path, updated.encode()))
    if requested != found:
        missing = ', '.join(f'{va:08X}' for va in sorted(requested - found))
        raise ValueError(f"missing cached-context functions: {missing}")
    for path, data in edits:
        path.write_bytes(data)
    return len(edits)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("addresses", nargs="+", type=lambda value: int(value, 16))
    args = parser.parse_args()
    print(f"Updated {prepare(args.directory, args.addresses)} chunks")
