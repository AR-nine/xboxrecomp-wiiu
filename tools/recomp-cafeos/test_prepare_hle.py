from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

from prepare_hle import prepare


class HookTests(unittest.TestCase):
    def test_selected_entries(self):
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "recomp_0001.c"
            block = 'void sub_%08X(void)\n{\n    XR_RECOMP_CONTEXT();\n}\n'
            code = '#define XR_RECOMP_CACHED_CONTEXT 1\n' + block % 17 + block % 18
            path.write_bytes(code.replace('\n', '\r\n').encode())
            before = path.read_bytes()
            with self.assertRaises(ValueError):
                prepare(path.parent, [17, 20])
            self.assertEqual(before, path.read_bytes())
            self.assertEqual(prepare(path.parent, [17]), 1)
            self.assertEqual(prepare(path.parent, [17]), 0)
            self.assertIn(block % 18, path.read_text())
            self.assertIn('0x00000011u', path.read_text())
            self.assertEqual(path.read_text().count('xr_lookup_hle_hook'), 1)
            self.assertIn(b'\r\n', path.read_bytes())


if __name__ == '__main__':
    unittest.main()
