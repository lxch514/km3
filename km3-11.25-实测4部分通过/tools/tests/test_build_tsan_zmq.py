"""Offline failure boundaries for the local-only dependency builder."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / 'build_tsan_zmq.sh'


class TSanZeroMQBuildTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='km3-zmq-script-test-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.calls = self.root / 'unexpected-command'
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        # These sentinels prohibit network/build/install commands in guard tests.
        # sha256sum and python3 remain real, so invalid archives cannot bypass hashing.
        for name in ('curl', 'cmake', 'make', 'nm'):
            command = self.bin / name
            command.write_text('#!/bin/sh\nprintf "%s\\n" "$0" >> "$BLOCKED_CALLS"\nexit 91\n')
            command.chmod(0o755)
        self.env = dict(os.environ, PATH=str(self.bin) + os.pathsep + os.environ['PATH'],
                        BLOCKED_CALLS=str(self.calls))
        self.prefix = self.root / 'new parent' / 'zmq prefix'

    def run_script(self, *args):
        result = subprocess.run(['bash', str(SCRIPT), *map(str, args)], cwd=self.root,
                                env=self.env, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=10)
        self.assertFalse(self.calls.exists(), result.stdout)
        return result

    def snapshot(self):
        return {str(p.relative_to(self.root)): (p.lstat().st_mode,
                p.readlink().as_posix() if p.is_symlink() else
                p.read_bytes() if p.is_file() else None)
                for p in self.root.rglob('*')}

    def test_default_preview_does_not_write_or_execute(self):
        before = self.snapshot()
        result = self.run_script()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('DRY RUN', result.stdout)
        self.assertIn('source_sha256=c593001a89f5a85dd2ddf564805deb860e02471171b3f204944857336295c3e5', result.stdout)
        self.assertEqual(before, self.snapshot())

    def test_explicit_preview_with_spaces_and_nonexistent_archive_does_not_write(self):
        before = self.snapshot()
        result = self.run_script('--dry-run', '--prefix', self.prefix, '--archive', self.root / 'not downloaded')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn(str(self.prefix), result.stdout)
        self.assertEqual(before, self.snapshot())

    def test_build_requires_explicit_prefix(self):
        result = self.run_script('--build')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('--build requires --prefix', result.stdout)

    def test_system_and_non_normalized_prefixes_fail_before_any_work(self):
        for prefix in ('/usr/local/km3-zmq', '/etc/km3-zmq', '/lib/km3-zmq',
                       '/', '//tmp/km3-zmq', 'relative/prefix',
                       str(self.root) + '/../bad', str(self.prefix) + '/',
                       str(self.root / 'cmake;list'), str(self.root / 'cmake\\escape')):
            with self.subTest(prefix=prefix):
                before = self.snapshot()
                result = self.run_script('--build', '--prefix', prefix)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertEqual(before, self.snapshot())

    def test_existing_prefix_with_unrelated_file_is_preserved(self):
        self.prefix.mkdir(parents=True)
        marker = self.prefix / 'unrelated.txt'
        marker.write_bytes(b'preserve this exactly\x00\xff')
        before = self.snapshot()
        result = self.run_script('--build', '--prefix', self.prefix)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('prefix already exists', result.stdout)
        self.assertEqual(before, self.snapshot())

    def test_partial_build_directory_is_not_treated_as_proven_install(self):
        self.prefix.mkdir(parents=True)
        (self.prefix / 'CMakeCache.txt').write_text('CMAKE_CXX_FLAGS=-fsanitize=thread\n')
        result = self.run_script('--build', '--prefix', self.prefix)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('unproven', result.stdout)

    def test_symlink_prefix_and_symlink_parent_are_refused(self):
        destination = self.root / 'real'
        destination.mkdir()
        link = self.root / 'link'
        link.symlink_to(destination, target_is_directory=True)
        for prefix in (link, link / 'prefix'):
            with self.subTest(prefix=prefix):
                before = self.snapshot()
                result = self.run_script('--build', '--prefix', prefix)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(before, self.snapshot())

    def test_corrupt_cached_archive_fails_without_creating_build_or_prefix(self):
        archive = self.root / 'zeromq-4.3.4.tar.gz'
        archive.write_bytes(b'not the pinned source archive')
        before = self.snapshot()
        result = self.run_script('--build', '--prefix', self.prefix, '--archive', archive)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('source SHA256 mismatch', result.stdout)
        self.assertEqual(before, self.snapshot())

    def test_missing_or_symlink_archive_fails_closed(self):
        archive = self.root / 'archive-link'
        archive.symlink_to(self.root / 'absent')
        for value in (self.root / 'missing', archive, self.bin):
            with self.subTest(value=value):
                before = self.snapshot()
                result = self.run_script('--build', '--prefix', self.prefix, '--archive', value)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(before, self.snapshot())

    def test_argument_errors_do_not_start_actions(self):
        for args in (('--prefix',), ('--prefix', '--build'), ('--archive', ''),
                     ('--jobs', '0'), ('--jobs', '-1'), ('--jobs', '1; touch nope'),
                     ('--jobs', '1000000'), ('--build', '--dry-run'), ('--unknown',)):
            with self.subTest(args=args):
                before = self.snapshot()
                result = self.run_script(*args)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(before, self.snapshot())


if __name__ == '__main__':
    unittest.main()
