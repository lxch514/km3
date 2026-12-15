"""M13 exception compiles partial pmp OD without promoting any provenance."""
import copy
import importlib.util
import json
import shutil
import subprocess
import tempfile
from pathlib import Path
import unittest
ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('gen_od_policy', ROOT / 'tools/hwdriver/gen-od.py')
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)
class PolicyTest(unittest.TestCase):
    def setUp(self):
        self.doc = json.loads((ROOT / 'device/drivers/pmp4010/driver/od.json').read_text())
    def test_pmp_metadata_remains_false_and_no_macro_can_promote_it(self):
        before = copy.deepcopy(self.doc)
        text = gen.render_hpp(self.doc, 'pmp4010', 'pmp4010', 'test', 'PMP4010')
        self.assertNotIn('#error', '\n'.join(line for line in text.splitlines() if not line.startswith('//')))
        self.assertIn('inline constexpr bool kOdVerified = false;', text)
        self.assertEqual(before, self.doc)
        for entry in self.doc['entries']:
            if entry['status'] != 'verified':
                self.assertIsNone(entry['cite'])
    def test_template_and_other_models_keep_compile_poison(self):
        for model, code in [('_template','_model_'), ('future_motor','future_motor')]:
            text = gen.render_hpp(self.doc, model, code, 'test', 'PMP4010')
            self.assertIn('#error', text)
            self.assertIn('#if !defined(KM3_ALLOW_UNVERIFIED_OD) || !KM3_ALLOW_UNVERIFIED_OD', text)
    def test_default_unverified_od_fails_compilation_at_guard(self):
        compiler = shutil.which('c++')
        self.assertIsNotNone(compiler, 'host C++ compiler is required for OD guard regression')
        # Identical OD facts exercise the generic model policy and the PMP exception.
        # The latter is a positive control for the generated C++ and compiler setup.
        with tempfile.TemporaryDirectory(prefix='km3-od-policy-') as tmp:
            root = Path(tmp)
            for model in ('future_motor', 'pmp4010'):
                with self.subTest(model=model):
                    header = root / 'od_generated.hpp'
                    header.write_text(gen.render_hpp(self.doc, model, model, 'test', 'PMP4010'))
                    source = root / 'check.cpp'
                    source.write_text('#include "od_generated.hpp"\nint main() { return 0; }\n')
                    result = subprocess.run(
                        [compiler, '-std=c++17', '-fsyntax-only', str(source)],
                        capture_output=True, text=True, timeout=20, check=False)
                    if model == 'future_motor':
                        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                        self.assertIn('future_motor 对象字典未验证', result.stderr)
                        self.assertIn('#error', result.stderr)
                    else:
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_verified_without_citation_is_rejected_even_for_pmp(self):
        entry=next(e for e in self.doc['entries'] if e['status']=='verified')
        entry['cite']=None
        self.assertFalse(gen.validate(self.doc,'pmp4010')[0])
