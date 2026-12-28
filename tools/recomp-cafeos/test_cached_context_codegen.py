import unittest,sys
from pathlib import Path
sys.path.insert(0,str(Path(sys.argv.pop(1)).resolve()))
from tools.recomp.cafeos_memory import cache_cafeos_context
class ContextTests(unittest.TestCase):
    def test_normal(self):
        self.assertEqual(cache_cafeos_context('void fn(void)\n{\n    return;\n}'),'void fn(void)\n{\n    XR_RECOMP_CONTEXT();\n    return;\n}')
    def test_inline_stub(self):
        self.assertIn('XR_RECOMP_CONTEXT();',cache_cafeos_context('void fn(void) { /* stub */ }'))
    def test_missing_body(self):
        with self.assertRaises(ValueError): cache_cafeos_context('void fn(void);')
if __name__=='__main__': unittest.main()
