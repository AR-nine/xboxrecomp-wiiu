import unittest

from fold_mmx import color_ops, fold

CODE = """#define XR_RECOMP_CACHED_CONTEXT 1
#include "recomp_funcs.h"
    mm1 = MMX_FROM_PS(xmm3.f[0], xmm3.f[1], 0); /* cvtps2pi */
    mm1 = MMX_PSRAD(mm1, 15u); /* psrad */
    mm1 = MMX_PACKSSDW(mm1, mm4); /* packssdw */
    mm1 = MMX_PACKUSWB(mm1, mm4); /* packuswb */
    mm1 = MMX_PUNPCKLBW(mm1, mm4); /* punpcklbw */
    mm1 = MMX_PUNPCKLWD(mm1, mm4); /* punpcklwd */
"""


class PackTests(unittest.TestCase):
    def test_full_sequences(self):
        from fold_mmx import _PLANES, _STREAM
        for ops, helper in [(_PLANES, 'xr_xmm_plane_mask'), (_STREAM, 'xr_mmx_copy64')]:
            code = CODE.split('    mm1 =')[0] + ops
            self.assertIn(helper, fold(code))
            self.assertEqual(fold(code), fold(fold(code)))
            changed = code.replace('0xAA', '0x55').replace('0x38', '0x34')
            self.assertEqual(changed, fold(changed))

    def test_butterfly(self):
        block = CODE.split('    mm1 =')[0] + """    mm1 = MMX_PADDD(mm1, mm5); /* paddd */
    mm1 = MMX_PSLLD(mm1, 16u); /* pslld */
    mm4 = MMX_PAND(mm4, mm0); /* pand */
    mm5 = MMX_PAND(mm5, mm0); /* pand */
    mm5 = MMX_POR(mm5, mm1); /* por */
    mm4 = MMX_POR(mm4, mm1); /* por */
"""
        self.assertIn('xr_mmx_butterfly(&mm1, &mm4, &mm5, mm0)', fold(block))
        for a, b in [('mm0', 'mm1'), ('mm5', 'mm4'), ('16u', '15u'),
                     ('/* pslld */', '/* pslld */\\nloc_2: ;')]:
            bad = block.replace(a, b)
            self.assertEqual(fold(bad), bad)

    def test_row_pair(self):
        block = CODE.split('    mm1 =')[0] + """    xr_mmx_color4(_xr_cpu->mm, _xr_cpu->xmm, 1);
    MMX_STORE(edi + ebx, mm0); /* movq */
    MMX_STORE(edi + ebx + 8, mm1); /* movq */
"""
        self.assertIn('xr_mmx_store_pair(_xr_cpu, edi + ebx, mm0, mm1)', fold(block))
        for old, new in [('ebx + 8', 'ecx + 8'), ('ebx + 8', 'ebx + 9'),
                         ('/* movq */', '/* movq */\\nloc_12: ;')]:
            bad = block.replace(old, new)
            self.assertEqual(fold(bad), bad)

    def test_pair(self):
        result = fold(CODE)
        self.assertIn('mm1 = xr_mmx_expand_u8(xmm3.f[0], xmm3.f[1], 15u, mm4);', result)
        self.assertNotIn('MMX_PSRAD', result)
        self.assertEqual(result.count('#include <xr_mmx_pack.h>'), 1)
        self.assertEqual(fold(result), result)

    def test_color_blocks(self):
        for mask in (0, 1):
            header = CODE.split('    mm1 =')[0]
            block = header + ''.join('    ' + op + ';\n' for op in color_ops(mask))
            result = fold(block)
            self.assertIn(f'xr_mmx_color4(_xr_cpu->mm, _xr_cpu->xmm, {mask});', result)
            self.assertEqual(fold(result), result)
            for src, dst in [('250u', '251u'), ('15u', '14u'), ('xmm6', 'xmm4'),
                             ('mm7', 'mm5'), ('    xmm3 = xmm2;', 'loc_17: ;\n    xmm3 = xmm2;')]:
                changed = block.replace(src, dst, 1)
                self.assertNotEqual(changed, block)
                self.assertEqual(fold(changed), changed)

    def test_unsafe_variants(self):
        for old, new in [('mm4', 'mm1'), ('xmm3.f[1]', 'xmm4.f[1]'),
                         ('15u', 'ecx'), ('/* psrad */', '/* psrad */\nloc_1: ;'),
                         ('MMX_PACKUSWB(mm1, mm4)', 'MMX_PACKUSWB(mm1, mm0)'),
                         ('XR_RECOMP_CACHED_CONTEXT 1', 'NORMAL_CODE 1')]:
            with self.subTest(change=new):
                changed = CODE.replace(old, new)
                self.assertEqual(fold(changed), changed)


if __name__ == '__main__':
    unittest.main()
