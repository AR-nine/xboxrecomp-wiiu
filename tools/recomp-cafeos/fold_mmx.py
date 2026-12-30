"""Fuse an exact register-only CafeOS MMX pack/unpack sequence after generation."""

import argparse
from pathlib import Path
import re


_HEADER = '#include "recomp_funcs.h"\n'
_HELPER = '#include <xr_mmx_pack.h>\n'
_PACK = re.compile(
    r'^(?P<indent>[ \t]*)(?P<dst>mm[0-7]) = MMX_FROM_PS\((?P<src>xmm[0-7])\.f\[0\], (?P=src)\.f\[1\], 0\); /\* cvtps2pi \*/\n'
    r'(?P=indent)(?P=dst) = MMX_PSRAD\((?P=dst), (?P<shift>0|[1-9][0-9]{0,2})u\); /\* psrad \*/\n'
    r'(?P=indent)(?P=dst) = MMX_PACKSSDW\((?P=dst), (?P<fill>mm[0-7])\); /\* packssdw \*/\n'
    r'(?P=indent)(?P=dst) = MMX_PACKUSWB\((?P=dst), (?P=fill)\); /\* packuswb \*/\n'
    r'(?P=indent)(?P=dst) = MMX_PUNPCKLBW\((?P=dst), (?P=fill)\); /\* punpcklbw \*/\n'
    r'(?P=indent)(?P=dst) = MMX_PUNPCKLWD\((?P=dst), (?P=fill)\); /\* punpcklwd \*/$',
    re.MULTILINE,
)


def _replace(m):
    if m['dst'] == m['fill']:
        return m[0]
    src = m['src']
    return (f"{m['indent']}{m['dst']} = xr_mmx_expand_u8("
            f"{src}.f[0], {src}.f[1], {m['shift']}u, {m['fill']});")


def fold(code):
    if ('#define XR_RECOMP_CACHED_CONTEXT 1\n' not in code or
            _HEADER not in code or 'MMX_PACKSSDW(' not in code):
        return code
    result = _PACK.sub(_replace, code)
    if result != code and _HELPER not in result:
        result = result.replace(_HEADER, _HEADER + _HELPER, 1)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path, help='CafeOS split C output')
    directory = parser.parse_args().directory
    if not directory.is_dir():
        parser.error('expected a generated source directory')
    for path in sorted(directory.glob('recomp_[0-9]*.c')):
        raw = path.read_bytes()
        if b'MMX_PACKSSDW(' not in raw:
            continue
        newline = '\r\n' if b'\r\n' in raw else '\n'
        code = raw.decode('utf-8').replace('\r\n', '\n')
        result = fold(code)
        if result != code:
            path.write_bytes(result.replace('\n', newline).encode('utf-8'))
            print(path, result.count('xr_mmx_expand_u8('), 'fused pairs')


if __name__ == '__main__':
    main()
