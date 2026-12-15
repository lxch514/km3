"""Exercise the startup picker on a PTY with stdout captured by the shell."""
import fcntl
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import sys
import termios
import time
import unittest
from contextlib import contextmanager


_TOOLS = Path(__file__).resolve().parents[2]
_DOWN = b'\x1bOB'  # xterm application cursor mode (curses keypad)
_UP = b'\x1bOA'


class StartupPickerTests(unittest.TestCase):
    @contextmanager
    def picker(self):
        master, slave = pty.openpty()
        try:
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 20, 60, 0, 0))
            original_attrs = termios.tcgetattr(slave)
            env = {**os.environ, 'TERM': 'xterm-256color', 'PYTHONPATH': str(_TOOLS)}
            argv = ['sh', '-c', 'exec "$0" -m lift_bench.startup_picker 3>&2', sys.executable]
            with subprocess.Popen(argv, stdin=slave, stdout=subprocess.PIPE, stderr=slave,
                                  env=env, start_new_session=True) as proc:
                try:
                    yield proc, master
                    self.assertEqual(termios.tcgetattr(slave), original_attrs)
                finally:
                    if proc.poll() is None:
                        proc.kill()
        finally:
            os.close(slave)
            os.close(master)

    def read_until(self, master, text):
        expected = text.encode('utf-8')
        received = bytearray()
        deadline = time.monotonic() + 5
        while expected not in received:
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([master], [], [], remaining)[0]:
                self.fail(f'界面未显示 {text!r}；收到 {bytes(received)!r}')
            received.extend(os.read(master, 8192))
        return received.decode('utf-8', errors='replace')

    def test_ts_only_and_refuse_empty_confirmation(self):
        with self.picker() as (proc, master):
            screen = self.read_until(master, 'Enter 确认  Esc/q 退出')
            for label in ('选择型号', 'PMMP', 'P65MAX-S', 'TS5009', 'LYS FD2 USB', 'SocketCAN can1'):
                self.assertIn(label, screen)
            os.write(master, b'\r')
            self.read_until(master, '请先勾选至少一个型号')
            self.assertIsNone(proc.poll())
            os.write(master, _DOWN + _DOWN + b' \r')
            self.assertEqual(proc.communicate(timeout=5)[0], b'ts5009\n')
            self.assertEqual(proc.returncode, 0)

    def test_multiple_and_toggle_in_canonical_order(self):
        with self.picker() as (proc, master):
            self.read_until(master, 'Enter 确认  Esc/q 退出')
            os.write(master, _UP + b' ' + _UP + b'  ' + _UP + b' \r')
            self.assertEqual(proc.communicate(timeout=5)[0], b'a,ts5009\n')
            self.assertEqual(proc.returncode, 0)

    def test_cancel_has_no_selection_output(self):
        for key in (b'\x1b', b'q', None):
            with self.subTest(key=key), self.picker() as (proc, master):
                self.read_until(master, 'Enter 确认  Esc/q 退出')
                os.write(master, b' ')
                if key is None:
                    # This PTY intentionally has no controlling terminal. Send
                    # the same signal a terminal sends on Ctrl-C directly.
                    proc.send_signal(signal.SIGINT)
                else:
                    os.write(master, key)
                self.assertEqual(proc.communicate(timeout=5)[0], b'')
                self.assertEqual(proc.returncode, 1)


if __name__ == '__main__':
    unittest.main()
