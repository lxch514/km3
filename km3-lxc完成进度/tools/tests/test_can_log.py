"""CAN log maintenance is filesystem-only; all paths and command runners are isolated."""
import contextlib
import importlib.util
import io
import json
import multiprocessing
import os
from pathlib import Path
import stat
import tempfile
import time
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location(
    'setup_can_log', Path(__file__).resolve().parents[2] / 'device/deploy/setup_can.py')
can = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(can)


class CanLogTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory(prefix='km3-can-log-test-')
        self.addCleanup(self.folder.cleanup)
        self.root = Path(self.folder.name)
        self.logs = self.root / 'logs'
        self.logs.mkdir(mode=0o700)
        self.path = self.logs / 'km3-can.log'
        self.config = {'storage': {'data_root': str(self.root), 'log_max_bytes': 32,
                                  'log_retention_days': 3, 'log_archive_max_bytes': 4096},
                       'bus': {'can': [{'iface': 'can0', 'bitrate': 500000}]}}
        self.config_path = self.root / 'config.json'
        self.config_path.write_text(json.dumps(self.config))
        # Root CI need not have the deployment km3 account; emulate its uid.
        self.account = patch.object(can.pwd, 'getpwnam', return_value=type('Account', (), {'pw_uid': os.geteuid()})())
        self.account.start()
        self.addCleanup(self.account.stop)

    def write(self, data=b'x' * 64):
        self.path.write_bytes(data)
        self.path.chmod(0o600)

    def maintain(self):
        with can.maintain_log(self.config):
            pass

    def test_maintenance_only_never_plans_checks_or_executes_can(self):
        self.write()
        # Even malformed/missing bus data cannot reach commands/check_interfaces.
        self.config.pop('bus')
        self.config_path.write_text(json.dumps(self.config))
        with patch.object(can, 'commands', side_effect=AssertionError('no CAN plan')), \
             patch.object(can, 'check_interfaces', side_effect=AssertionError('no interfaces')), \
             patch.object(can.subprocess, 'run', side_effect=AssertionError('no commands')):
            self.assertEqual(can.main(['--config', str(self.config_path), '--maintain-log-only']), 0)
        archives = list(self.logs.glob('*.archive.*'))
        self.assertEqual(len(archives), 1)
        self.assertEqual(archives[0].read_bytes(), b'x' * 64)
        self.assertEqual(self.path.read_bytes(), b'')
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode), 0o600)

    def test_dry_runs_have_no_filesystem_or_network_side_effects(self):
        self.write()
        before = {p.name: p.read_bytes() for p in self.logs.iterdir()}
        with patch.object(can, 'maintain_log', side_effect=AssertionError('no rotation')), \
             patch.object(can, 'check_interfaces', side_effect=AssertionError('no interfaces')), \
             patch.object(can.subprocess, 'run', side_effect=AssertionError('no commands')), \
             contextlib.redirect_stdout(io.StringIO()):
            for extra in [[], ['--stop'], ['--maintain-log-only']]:
                self.assertEqual(can.main(['--config', str(self.config_path), '--dry-run', *extra]), 0)
        self.assertEqual(before, {p.name: p.read_bytes() for p in self.logs.iterdir()})

    def test_days_retention_removes_only_expired_can_ordinary_archives(self):
        self.write(b'recent')
        old = self.logs / ('km3-can.log.archive.' + '0' * 19 + '1')
        old.write_bytes(b'old')
        old.chmod(0o600)
        os.utime(old, (time.time() - 4 * 86400,) * 2)
        safety = self.logs / 'core-safety-events.jsonl.archive.00000000000000000001'
        safety.write_bytes(b'safety')
        self.maintain()
        self.assertFalse(old.exists())
        self.assertEqual(safety.read_bytes(), b'safety')
        self.assertEqual(self.path.read_bytes(), b'recent')
        os.utime(self.path, (time.time() - 4 * 86400,) * 2)
        self.maintain()
        self.assertEqual(self.path.read_bytes(), b'')
        self.assertEqual(next(self.logs.glob('km3-can.log.archive.*')).read_bytes(), b'recent')

    def test_private_directory_symlink_hardlink_and_owner_guards(self):
        self.write()
        self.logs.chmod(0o755)
        with self.assertRaises(ValueError): self.maintain()
        self.logs.chmod(0o700)
        other = self.root / 'other'
        self.path.rename(other)
        self.path.symlink_to(other)
        with self.assertRaises(OSError): self.maintain()
        self.path.unlink()
        os.link(other, self.path)
        with self.assertRaises(ValueError): self.maintain()
        self.path.unlink()
        self.write()
        with patch.object(can, '_regular', side_effect=ValueError('wrong owner')):
            with self.assertRaises(ValueError): self.maintain()
        self.assertEqual(other.read_bytes(), b'x' * 64)
        self.logs.rename(self.root / 'actual-logs')
        self.logs.symlink_to(self.root / 'actual-logs')
        with self.assertRaises(OSError): self.maintain()

    def test_rotation_failure_restores_inode_and_subsequent_logging_rotates(self):
        for failure in ['create', 'file-fsync', 'install', 'directory-fsync']:
            with self.subTest(failure=failure):
                for p in self.logs.iterdir(): p.unlink()
                self.write()
                inode = self.path.stat().st_ino
                real_open, real_fsync, real_rename = os.open, os.fsync, os.rename
                def opened(name, flags, *args, **kwargs):
                    if failure == 'create' and str(name).startswith('.km3-can.pending.'):
                        raise OSError('injected create failure')
                    return real_open(name, flags, *args, **kwargs)
                def synced(fd):
                    directory = stat.S_ISDIR(os.fstat(fd).st_mode)
                    if failure == 'file-fsync' and not directory:
                        raise OSError('injected fsync failure')
                    if failure == 'directory-fsync' and directory:
                        raise OSError('injected directory fsync failure')
                    return real_fsync(fd)
                def renamed(source, destination, **kwargs):
                    if failure == 'install' and str(source).startswith('.km3-can.pending.'):
                        raise OSError('injected install failure')
                    return real_rename(source, destination, **kwargs)
                with patch.object(can.os, 'open', side_effect=opened), \
                     patch.object(can.os, 'fsync', side_effect=synced), \
                     patch.object(can.os, 'rename', side_effect=renamed):
                    with self.assertRaises(OSError): self.maintain()
                self.assertEqual(self.path.stat().st_ino, inode)
                with self.path.open('ab') as stream: stream.write(b'continued\n')
                self.maintain()
                self.assertEqual(self.path.read_bytes(), b'')
                self.assertEqual(next(self.logs.glob('*.archive.*')).read_bytes(), b'x' * 64 + b'continued\n')
                self.assertFalse(list(self.logs.glob('.km3-can.pending.*')))

    def test_both_streams_always_reopen_even_without_rotation(self):
        self.write(b'short')
        for force_size in [False, True]:
            if force_size: self.write()
            with patch.object(can.os, 'dup2') as duplicate:
                with can.maintain_log(self.config, reopen=True): pass
            self.assertEqual([call.args[1] for call in duplicate.call_args_list], [1, 2])
            self.assertEqual(duplicate.call_args_list[0].args[0], duplicate.call_args_list[1].args[0])

    def test_overlapping_oneshots_write_each_line_once_and_reopen_old_systemd_fd(self):
        self.write(b'initial\n' * 10)
        original = os.open(self.path, os.O_WRONLY | os.O_APPEND)
        def writer(identity):
            try:
                os.dup2(original, 1)
                os.dup2(original, 2)
                with can.maintain_log(self.config, reopen=True):
                    for n in range(100):
                        os.write(1 if n % 2 else 2, f'{identity}-{n}\n'.encode())
                        if n % 10 == 0: time.sleep(0.001)
                os._exit(0)
            except BaseException:
                os._exit(1)
        context = multiprocessing.get_context('fork')
        children = [context.Process(target=writer, args=(identity,)) for identity in ['a', 'b']]
        try:
            for child in children: child.start()
            for child in children:
                child.join(10)
                if child.is_alive(): child.terminate(); child.join()
                self.assertEqual(child.exitcode, 0)
        finally:
            os.close(original)
        self.maintain()
        lines = b''.join(p.read_bytes() for p in self.logs.iterdir()).splitlines()
        self.assertEqual(len(lines), 210)
        for identity in ['a', 'b']:
            for n in range(100): self.assertEqual(lines.count(f'{identity}-{n}'.encode()), 1)
        self.assertEqual(lines.count(b'initial'), 10)
        self.assertEqual(self.path.read_bytes(), b'')

    def test_bad_storage_is_rejected_before_filesystem_actions(self):
        for key, value in [('log_max_bytes', 0), ('log_retention_days', True),
                           ('log_archive_max_bytes', -1), ('data_root', 'relative')]:
            with self.subTest(key=key):
                config = {'storage': {**self.config['storage'], key: value}}
                with self.assertRaises(ValueError):
                    with can.maintain_log(config): pass
        self.assertEqual(list(self.logs.iterdir()), [])


if __name__ == '__main__':
    unittest.main()
