import importlib.util
from pathlib import Path
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('pty_accept', HERE/'native_readonly_pty_acceptance.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

class LogAccounting(unittest.TestCase):
    def test_session_copy_and_distinct_session(self):
        with tempfile.TemporaryDirectory(dir=HERE) as directory:
            base = Path(directory)
            old_base = module.BASE
            module.BASE = base
            try:
                evidence = base/'20261117T000000Z-native-readonly-pty'
                session = base/'20261117T000001Z-123'
                evidence.mkdir(); session.mkdir()
                (session/'bench.jsonl').write_bytes(b'original\n')
                prior = set()
                self.assertEqual(module.new_logs(prior, evidence), [session/'bench.jsonl'])
                (evidence/'bench.jsonl').write_bytes((session/'bench.jsonl').read_bytes())
                self.assertEqual(len(module.new_logs(prior)), 2)  # old accounting failure
                paths = module.new_logs(prior, evidence)
                self.assertEqual(paths, [session/'bench.jsonl'])
                module.require(len(paths) == 1, 'expected exactly one new session')
                other = base/'20261117T000002Z-456'
                other.mkdir(); (other/'bench.jsonl').write_bytes(b'other\n')
                paths = module.new_logs(prior, evidence)
                self.assertEqual(len(paths), 2)
                with self.assertRaises(RuntimeError):
                    module.require(len(paths) == 1, 'expected exactly one new session')
            finally:
                module.BASE = old_base

if __name__ == '__main__':
    unittest.main(verbosity=2)
