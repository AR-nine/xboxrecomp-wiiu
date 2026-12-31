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



def color_ops(mask):
    """Exact register dataflow, with no labels, memory accesses or calls."""
    ops = [
        'mm0 = MMX_PUNPCKLBW(mm0, mm4)', 'mm0 = MMX_PADDW(mm0, mm7)',
        'mm1 = MMX_PSHUFW(mm0, 250u)', 'mm0 = MMX_PSHUFW(mm0, 80u)',
        'mm0 = MMX_PMADDWD(mm0, mm5)', 'mm1 = MMX_PMADDWD(mm1, mm5)',
        'xmm0 = XMM_FROM_PI(xmm0, mm0)', 'xmm3 = XMM_FROM_PI(xmm3, mm1)',
        'xmm0 = XMM_SHUFFLE(xmm0, xmm3, 0x44)',
    ]
    for shift, src, coeff in [(0, 1, 4), (16, 2, 7), (8, 2, 5)]:
        ops += [f'xmm3 = xmm{src}', f'xmm3 = XMM_MUL(xmm3, xmm{coeff})']
        channel = 'xmm3'
        if shift == 8:
            ops += ['xmm0 = XMM_ADD(xmm0, xmm3)', 'xmm3 = xmm1',
                    'xmm3 = XMM_MUL(xmm3, xmm6)', 'xmm0 = XMM_ADD(xmm0, xmm3)']
            channel = 'xmm0'
        else:
            ops.append('xmm3 = XMM_ADD(xmm3, xmm0)')
        for dst in ['mm0', 'mm1']:
            if not shift and mask:
                ops += [f'{dst} = mm7', f'{dst} = MMX_PSLLD({dst}, 20u)']
            if dst == 'mm1':
                ops.append(f'{channel} = XMM_SHUFFLE({channel}, {channel}, 0x2E)')
            tmp = 'mm2' if shift or mask else dst
            ops.append(f'{tmp} = xr_mmx_expand_u8({channel}.f[0], {channel}.f[1], 15u, mm4)')
            if shift:
                ops.append(f'mm2 = MMX_PSLLQ(mm2, {shift}u)')
            if tmp != dst:
                ops.append(f'{dst} = MMX_POR({dst}, mm2)')
    return ops


def _fold_color(code):
    if code.count('xr_mmx_expand_u8(') < 6:
        return code
    for mask in (0, 1):
        pattern = '\n'.join('    ' + re.escape(op) + r';(?: /\* [a-z0-9]+ \*/)?'
                            for op in color_ops(mask))
        code = re.sub('^' + pattern + '$',
                      f'    xr_mmx_color4(_xr_cpu->mm, _xr_cpu->xmm, {mask});',
                      code, flags=re.MULTILINE)
    return code



# Register-only butterfly used before two PMADDWD operations. Preserve
# the mask, both operands and the temporary, including dword overflow.
_BUTTERFLY = re.compile(
    r'^    (?P<t>mm[0-7]) = MMX_PADDD\((?P=t), (?P<b>mm[0-7])\); /\* paddd \*/\n'
    r'    (?P=t) = MMX_PSLLD\((?P=t), 16u\); /\* pslld \*/\n'
    r'    (?P<a>mm[0-7]) = MMX_PAND\((?P=a), (?P<mask>mm[0-7])\); /\* pand \*/\n'
    r'    (?P=b) = MMX_PAND\((?P=b), (?P=mask)\); /\* pand \*/\n'
    r'    (?P<x>mm[0-7]) = MMX_POR\((?P=x), (?P=t)\); /\* por \*/\n'
    r'    (?P<y>mm[0-7]) = MMX_POR\((?P=y), (?P=t)\); /\* por \*/$', re.MULTILINE)


def _butterfly(m):
    t, a, b, mask = (m[k] for k in ('t', 'a', 'b', 'mask'))
    if len({t, a, b, mask}) != 4 or {a, b} != {m['x'], m['y']}:
        return m[0]
    return f'    xr_mmx_butterfly(&{t}, &{a}, &{b}, {mask});'



# Match only in a recognized color conversion unit. Do not cross labels
# or combine addresses that contain calls, memory reads or side effects.
_STORE_PAIR = re.compile(
    r'^    MMX_STORE\((?P<base>e(?:ax|bx|cx|dx|si|di|bp|sp)(?: \+ e(?:ax|bx|cx|dx|si|di|bp|sp))?)'
    r'(?P<off> \+ 0x10)?, (?P<lo>mm[0-7])\); /\* movq \*/\n'
    r'    MMX_STORE\((?P=base) \+ (?(off)0x18|8), (?P<hi>mm[0-7])\); /\* movq \*/$', re.MULTILINE)


def _fold_rows(code):
    if 'xr_mmx_color4(' not in code:
        return code

    def pair(match):
        address = match['base'] + (match['off'] or '')
        return f"    xr_mmx_store_pair(_xr_cpu, {address}, {match['lo']}, {match['hi']});"

    code = _STORE_PAIR.sub(pair, code)
    for saved, out in [('mm3', 'xmm1'), ('mm1', 'xmm2')]:
        old = f"""    mm0 = MMX_PUNPCKLBW(mm0, mm4); /* punpcklbw */
    {saved} = mm0; /* movq */
    mm0 = MMX_PUNPCKLWD(mm0, mm4); /* punpcklwd */
    mm0 = MMX_PADDD(mm0, mm6); /* paddd */
    {out} = XMM_FROM_PI({out}, mm0); /* cvtpi2ps */
    {out} = XMM_SHUFFLE({out}, {out}, 0x50); /* shufps */
"""
        code = code.replace(old, f'    xr_mmx_chroma(&mm0, &{saved}, &{out}, mm4, mm6);\n')
    return code


_PLANES = """    xmm1 = xmm0; /* movaps */
    xmm1 = XMM_SHUFFLE(xmm1, xmm1, 0); /* shufps */
    xmm1 = XMM_MUL(xmm1, xmm4); /* mulps */
    xmm2 = xmm0; /* movaps */
    xmm2 = XMM_SHUFFLE(xmm2, xmm2, 0x55); /* shufps */
    xmm2 = XMM_MUL(xmm2, xmm5); /* mulps */
    xmm3 = xmm0; /* movaps */
    xmm3 = XMM_SHUFFLE(xmm3, xmm3, 0xAA); /* shufps */
    xmm3 = XMM_MUL(xmm3, xmm6); /* mulps */
    xmm1 = XMM_ADD(xmm1, xmm2); /* addps */
    xmm1 = XMM_ADD(xmm1, xmm3); /* addps */
    xmm1 = XMM_SUB(xmm1, xmm7); /* subps */
    eax = XMM_MOVEMASK(xmm1); /* movmskps */
"""

_STREAM = """    mm0 = MMX_MEM(esi); /* movq */
    mm1 = MMX_MEM(esi + 8); /* movq */
    mm2 = MMX_MEM(esi + 0x10); /* movq */
    mm3 = MMX_MEM(esi + 0x18); /* movq */
    mm4 = MMX_MEM(esi + 0x20); /* movq */
    mm5 = MMX_MEM(esi + 0x28); /* movq */
    mm6 = MMX_MEM(esi + 0x30); /* movq */
    mm7 = MMX_MEM(esi + 0x38); /* movq */
    /* nop */
    /* nop */
    MMX_STORE(edi, mm0); /* movntq */
    MMX_STORE(edi + 8, mm1); /* movntq */
    MMX_STORE(edi + 0x10, mm2); /* movntq */
    MMX_STORE(edi + 0x18, mm3); /* movntq */
    MMX_STORE(edi + 0x20, mm4); /* movntq */
    MMX_STORE(edi + 0x28, mm5); /* movntq */
    MMX_STORE(edi + 0x30, mm6); /* movntq */
    MMX_STORE(edi + 0x38, mm7); /* movntq */
"""


def fold(code):
    if ('#define XR_RECOMP_CACHED_CONTEXT 1\n' not in code or
            _HEADER not in code or ('MMX_PACKSSDW(' not in code and 'xr_mmx_expand_u8(' not in code and 'MMX_PADDD(' not in code and 'xr_mmx_color4(' not in code
            and _PLANES not in code and _STREAM not in code)):
        return code
    result = _BUTTERFLY.sub(_butterfly, _fold_color(_PACK.sub(_replace, code)))
    result = _fold_rows(result)
    result = result.replace(_PLANES, '    eax = xr_xmm_plane_mask(_xr_cpu->xmm);\n')
    result = result.replace(_STREAM, '    xr_mmx_copy64(_xr_cpu, edi, esi);\n')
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
        if b'MMX_PACKSSDW(' not in raw and b'xr_mmx_expand_u8(' not in raw and b'MMX_PADDD(' not in raw and b'xr_mmx_color4(' not in raw and b'movntq' not in raw and b'movmskps' not in raw:
            continue
        newline = '\r\n' if b'\r\n' in raw else '\n'
        code = raw.decode('utf-8').replace('\r\n', '\n')
        result = fold(code)
        if result != code:
            path.write_bytes(result.replace('\n', newline).encode('utf-8'))
            print(path, result.count('xr_mmx_expand_u8('), 'pairs,', result.count('xr_mmx_color4('), 'color blocks,', result.count('xr_mmx_butterfly('), 'butterflies')


if __name__ == '__main__':
    main()
