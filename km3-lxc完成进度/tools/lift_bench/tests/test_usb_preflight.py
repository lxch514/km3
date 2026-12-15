"""Exercise USB topology decisions using a synthetic sysfs tree only."""
from pathlib import Path
import contextlib
import io
import tempfile
import unittest
from unittest.mock import patch

from lift_bench import usb_preflight


class UsbPreflightTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def device(self, name, vendor='3068', product='0009'):
        path = self.root / name
        path.mkdir()
        (path / 'idVendor').write_text(vendor + '\n')
        (path / 'idProduct').write_text(product + '\n')

    def test_empty_and_unrelated(self):
        self.device('1-1', '1234')
        self.assertIn('未检测到', usb_preflight.check('3-1.2', self.root))

    def test_matching_and_wrong_port(self):
        self.device('3-1.2')
        self.assertIsNone(usb_preflight.check('3-1.2', self.root))
        error = usb_preflight.check('5-1.2', self.root)
        self.assertIn('当前端口为 3-1.2', error)
        self.assertIn('配置端口为 5-1.2', error)

    def test_multiple_including_match(self):
        self.device('3-1.2')
        self.device('5-1.2')
        error = usb_preflight.check('5-1.2', self.root)
        self.assertIn('多个', error)
        self.assertIn('3-1.2、5-1.2', error)

    def test_read_failure_and_interface_ignored(self):
        (self.root / '3-1.2:1.0').mkdir()
        self.device('3-1.2')
        with patch.object(Path, 'read_text', side_effect=PermissionError('denied')):
            error = usb_preflight.check('3-1.2', self.root)
            self.assertIn('无法读取 USB sysfs', error)
            self.assertNotIn('denied', error)
        with patch.object(Path, 'read_text', side_effect=UnicodeError('bad encoding')):
            error = usb_preflight.check('3-1.2', self.root)
            self.assertIn('编码错误', error)
            self.assertNotIn('bad encoding', error)
        self.assertIsNone(usb_preflight.check('3-1.2', self.root))
        (self.root / '3-1.2' / 'idProduct').unlink()
        self.assertIn('无法读取 USB sysfs', usb_preflight.check('3-1.2', self.root))

    def test_failure_is_printed_and_returns_nonzero(self):
        err = io.StringIO()
        with patch.object(usb_preflight, 'check', return_value='端口不一致'), contextlib.redirect_stderr(err):
            self.assertEqual(usb_preflight.main(['5-1.2']), 1)
        self.assertIn('USB 预检失败：端口不一致', err.getvalue())

    def test_auto_unique_and_fail_closed(self):
        with self.assertRaisesRegex(RuntimeError, '未检测到'):
            usb_preflight.resolve(self.root)
        self.device('5-1.2')
        self.assertEqual(usb_preflight.resolve(self.root), '5-1.2')
        self.device('3-1.2')
        with self.assertRaisesRegex(RuntimeError, '多个'):
            usb_preflight.resolve(self.root)
        for error in (PermissionError('denied'), UnicodeError('bad')):
            with patch.object(Path, 'read_text', side_effect=error):
                with self.assertRaises(RuntimeError):
                    usb_preflight.resolve(self.root)

    def test_optional_classifies_only_confirmed_absence(self):
        resolver = usb_preflight.resolve
        def run(port='auto'):
            with patch.object(usb_preflight, 'resolve', side_effect=lambda: resolver(self.root)), contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                return usb_preflight.main(['--optional', port])
        self.assertEqual(run(), 3)
        self.device('3-1')
        self.assertEqual(run('3-1'), 0)
        self.assertEqual(run('5-1'), 1)
        self.device('5-1')
        self.assertEqual(run(), 1)
        (self.root / '3-1' / 'idProduct').unlink()
        self.assertEqual(run(), 1)

    def test_ts_config_gate(self):
        path = self.root / 'config.json'
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(usb_preflight.main(['--require-ts-config', str(path)]), 1)
            path.write_text('{}')
            self.assertEqual(usb_preflight.main(['--require-ts-config', str(path)]), 1)
            path.write_text('{"ts5009":{"nodes":[{"node_id":1}]}}')
            self.assertEqual(usb_preflight.main(['--require-ts-config', str(path)]), 0)
            path.write_text('{"ts5009":{"nodes":[{"node_id":1},{"node_id":1}]}}')
            self.assertEqual(usb_preflight.main(['--require-ts-config', str(path)]), 1)

    def test_auto_cli_stdout_and_stderr(self):
        out, err = io.StringIO(), io.StringIO()
        with patch.object(usb_preflight, 'resolve', return_value='5-1.2'), contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            self.assertEqual(usb_preflight.main(['--resolve']), 0)
        self.assertEqual(out.getvalue(), '5-1.2\n')
        self.assertEqual(err.getvalue(), '')
        with patch.object(usb_preflight, 'resolve', return_value='5-1.2'), contextlib.redirect_stdout(out := io.StringIO()), contextlib.redirect_stderr(err := io.StringIO()):
            self.assertEqual(usb_preflight.main(['auto']), 0)
        self.assertEqual(out.getvalue(), '')
        self.assertEqual(err.getvalue(), '')
        with patch.object(usb_preflight, 'resolve', side_effect=RuntimeError('设备不可读')), contextlib.redirect_stdout(out := io.StringIO()), contextlib.redirect_stderr(err := io.StringIO()):
            self.assertEqual(usb_preflight.main(['--resolve']), 1)
        self.assertEqual(out.getvalue(), '')
        self.assertIn('设备不可读', err.getvalue())


if __name__ == '__main__':
    unittest.main()
