import contextlib
import importlib.util
import io
import json
import stat
import tempfile
import unittest
from pathlib import Path
from unittest import mock

spec = importlib.util.spec_from_file_location('probe', Path(__file__).resolve().parents[1] / 'hwdriver/m10_readonly_probe.py')
probe = importlib.util.module_from_spec(spec)
spec.loader.exec_module(probe)


class ProbeTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.sys = root / 'sys'
        self.dev = root / 'dev'
        self.dev.mkdir()
        self.link = self.sys / 'class/net/can0'
        self.link.mkdir(parents=True)
        (self.link / 'type').write_text('280\n')
        (self.link / 'flags').write_text('0x0\n')
        self.config = root / 'config.json'
        self.config.write_text(json.dumps({'network': {'sync_enabled': False}}))
        self.patches = [mock.patch.object(probe, 'SYS_ROOT', self.sys), mock.patch.object(probe, 'DEV_ROOT', self.dev)]
        for patch in self.patches:
            patch.start()
            self.addCleanup(patch.stop)

    def run_probe(self, *args):
        with contextlib.redirect_stdout(io.StringIO()):
            return probe.main(['--config', str(self.config), *args])

    def test_dry_run_does_not_read_anything(self):
        with mock.patch.object(probe, 'inspect', side_effect=AssertionError('unexpected read')):
            self.assertEqual(self.run_probe('--can', 'can0'), 0)

    def test_execute_only_reads_metadata_no_socket_or_device_open(self):
        serial = self.dev / 'fake_serial'
        serial.touch()
        real_stat, real_open = Path.stat, Path.open
        def checked_stat(path, *args, **kwargs):
            if path == serial:
                result = list(real_stat(path, *args, **kwargs))
                result[0] = stat.S_IFCHR | 0o600
                return type(real_stat(path))(result)
            return real_stat(path, *args, **kwargs)
        def checked_open(path, *args, **kwargs):
            if path == serial:
                raise AssertionError('serial open forbidden')
            return real_open(path, *args, **kwargs)
        with mock.patch('socket.socket', side_effect=AssertionError('socket forbidden')), \
             mock.patch.object(Path, 'stat', checked_stat), mock.patch.object(Path, 'open', checked_open):
            self.assertEqual(self.run_probe('--execute', '--can', 'can0', '--serial', '/dev/fake_serial'), 0)
        self.assertIn('DOWN', probe.inspect(str(self.config), ['can0'], [])[1])

    def test_active_and_non_can_refused(self):
        (self.link / 'flags').write_text('0x1')
        self.assertEqual(self.run_probe('--execute', '--can', 'can0'), 1)
        (self.link / 'flags').write_text('0')
        (self.link / 'type').write_text('1')
        self.assertEqual(self.run_probe('--execute', '--can', 'can0'), 1)

    def test_sync_requires_explicit_false_and_missing_config_refused(self):
        for value in [True, None, 0]:
            self.config.write_text(json.dumps({'network': {'sync_enabled': value}}))
            self.assertEqual(self.run_probe('--execute'), 1)
        self.config.unlink()
        self.assertEqual(self.run_probe('--execute'), 1)

    def test_traversal_and_symlink_escape_refused(self):
        self.assertEqual(self.run_probe('--execute', '--can', '../can0'), 1)
        self.assertEqual(self.run_probe('--execute', '--serial', '/dev/../etc/passwd'), 1)
        (self.dev / 'escape').symlink_to(self.config)
        self.assertEqual(self.run_probe('--execute', '--serial', '/dev/escape'), 1)
        (self.sys / 'class/net/escape').symlink_to(self.config.parent)
        self.assertEqual(self.run_probe('--execute', '--can', 'escape'), 1)
        (self.link / 'flags').unlink()
        (self.link / 'flags').symlink_to(self.config)
        self.assertEqual(self.run_probe('--execute', '--can', 'can0'), 1)

    def test_missing_and_non_character_serial_refused(self):
        self.assertEqual(self.run_probe('--execute', '--serial', '/dev/missing'), 1)
        (self.dev / 'regular').touch()
        self.assertEqual(self.run_probe('--execute', '--serial', '/dev/regular'), 1)


if __name__ == '__main__':
    unittest.main()
