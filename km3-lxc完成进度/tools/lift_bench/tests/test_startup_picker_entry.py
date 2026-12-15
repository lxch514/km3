import os
import pty
import subprocess
import tempfile
import unittest
from pathlib import Path


class StartupEntryTest(unittest.TestCase):
    def run_entry(self, choice, status=0, preflight=0, args=()):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / 'tools/lift_bench/run.sh'
            script.parent.mkdir(parents=True)
            script.write_bytes((Path(__file__).resolve().parents[1] / 'run.sh').read_bytes())
            (script.parent / 'fixed-fd2-port.conf').write_text('auto\n')
            stub = root / 'python3'
            stub.write_text('''#!/bin/sh
printf '%s\\n' "$*" >> "$CALL_LOG"
case "$2" in
 lift_bench.startup_picker) printf '%s\\n' "$CHOICE"; exit "$PICK_STATUS" ;;
 lift_bench.usb_preflight) [ "$PREFLIGHT_STATUS" = 0 ] || exit "$PREFLIGHT_STATUS"; echo 1-2 ;;
esac
''')
            stub.chmod(0o755)
            env = dict(os.environ, PATH=f'{root}:{os.environ["PATH"]}', CALL_LOG=str(root / 'calls'),
                       CHOICE=choice, PICK_STATUS=str(status), PREFLIGHT_STATUS=str(preflight))
            master, slave = pty.openpty()
            try:
                result = subprocess.run(['/bin/sh', str(script), *args], stdin=slave, stdout=slave,
                                        stderr=slave, env=env, timeout=5)
            finally:
                os.close(master)
                os.close(slave)
            return result.returncode, (root / 'calls').read_text().splitlines()

    def test_cancel_does_not_probe(self):
        code, calls = self.run_entry('', status=1)
        self.assertEqual(code, 0)
        self.assertEqual(calls, ['-m lift_bench.startup_picker'])

    def test_ts_only_skips_usb(self):
        code, calls = self.run_entry('ts5009')
        self.assertEqual(code, 0)
        self.assertEqual(calls, ['-m lift_bench.startup_picker', '-m lift_bench --models ts5009'])

    def test_all_combinations_and_strict_failure(self):
        for choice in ('a', 'b', 'a,b', 'a,ts5009', 'b,ts5009', 'a,b,ts5009'):
            with self.subTest(choice=choice):
                code, calls = self.run_entry(choice)
                self.assertEqual(code, 0)
                self.assertEqual(calls, ['-m lift_bench.startup_picker', '-m lift_bench.usb_preflight --resolve',
                                         f'-m lift_bench --models {choice}'])
        code, calls = self.run_entry('a', preflight=3)
        self.assertEqual(code, 3)
        self.assertEqual(calls, ['-m lift_bench.startup_picker', '-m lift_bench.usb_preflight --resolve'])

    def test_explicit_help_bypasses_picker_and_usb(self):
        code, calls = self.run_entry('', args=('--help',))
        self.assertEqual(code, 0)
        self.assertEqual(calls, ['-m lift_bench --help'])


if __name__ == '__main__':
    unittest.main()
