#!/usr/bin/env python3
"""少量真实 PTY 生命周期证据；仅使用显式 --mock，不访问 SDK。"""
import argparse
import fcntl
import json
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


def main():
    parser = argparse.ArgumentParser(description="中文台架 mock 终端生命周期验证")
    parser.add_argument("--library", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    master, slave = pty.openpty()
    initial = termios.tcgetattr(slave)
    env = dict(os.environ, TERM="xterm-256color", NO_COLOR="1", PYTHONPATH=str(Path(__file__).resolve().parents[2]))
    capture = bytearray()
    proc = None

    def resize(cols, rows):
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        if proc and proc.poll() is None:
            proc.send_signal(signal.SIGWINCH)

    def pump(seconds=.05):
        deadline = time.monotonic()+seconds
        while time.monotonic() < deadline:
            if select.select([master], [], [], max(0, deadline-time.monotonic()))[0]:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    break
                if not data:
                    break
                capture.extend(data)

    def send(raw):
        os.write(master, raw)
        pump(.12)

    def session():
        dirs = sorted((args.output / "logs").glob("*")) if (args.output / "logs").exists() else []
        return dirs[-1] if dirs else None

    def latest(axis):
        root = session()
        if not root:
            return None
        path = root / axis / "data.jsonl"
        if not path.is_file():
            return None
        for row in reversed(path.read_text().splitlines()):
            try:
                return json.loads(row)
            except ValueError:
                pass

    def disables():
        root = session()
        path = root / "B" / "operations.jsonl" if root else None
        return [json.loads(row) for row in path.read_text().splitlines() if json.loads(row).get("action") == 3] if path and path.is_file() else []

    def wait(predicate, label, timeout=12):
        deadline = time.monotonic()+timeout
        while time.monotonic() < deadline:
            pump()
            if predicate():
                return
        raise AssertionError(label)

    try:
        resize(80, 24)
        proc = subprocess.Popen([sys.executable, "-m", "lift_bench", "--legacy-dual", "--mock", "--library", str(Path(args.library).resolve()), "--log-root", str(args.output / "logs")], stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
        deadline = time.monotonic()+12
        while not latest("B") and time.monotonic() < deadline:
            send(b"\r")
            pump(.1)
        wait(lambda: latest("B") and latest("B")["fresh"], "发现与正式会话反馈")
        send(b"2e")
        wait(lambda: latest("B")["enabled"], "B使能")
        resize(60, 24)
        pump(.25)
        assert proc.poll() is None
        resize(42, 12)
        pump(.25)
        assert "终端过小".encode() in capture
        send(b" ")
        assert proc.poll() is None
        # Signal follows the same pending-close state; never a forced exit.
        proc.send_signal(signal.SIGINT)
        pump(.2)
        assert proc.poll() is None, "Ctrl-C 不得结束B保持"
        resize(60, 24)
        pump(.2)
        assert not disables(), "退出前及Ctrl-C不得自动失能"
        # One d must submit exactly one disable after interrupted close.
        send(b"2")
        send(b"d")
        proc.wait(timeout=4)
        pump()
        assert proc.returncode == 0
        assert len(disables()) == 1, "一次d只能有一次native DISABLE"
        assert termios.tcgetattr(slave) == initial, "Ctrl-C/resize流程未还原termios"
        normal_bytes = len(capture)
        (args.output / "resize-interrupt.raw").write_bytes(capture)
        capture.clear()
        # Startup-only injected UI exception: no native library or backend is
        # created. Verify curses.wrapper's failure cleanup, not hardware stop.
        code = "from lift_bench.app import BenchApp; from lift_bench.abi import DEFAULTS\nclass Broken(BenchApp):\n def build(self): raise RuntimeError('injected-ui-error')\nBroken(dict(DEFAULTS),lambda:None,rows=24,cols=80).run()\n"
        resize(80, 24)
        proc = subprocess.Popen([sys.executable, "-c", code], stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
        wait(lambda: proc.poll() is not None, "异常退出")
        pump(.2)
        assert proc.returncode != 0
        assert termios.tcgetattr(slave) == initial, "异常未还原termios"
        assert b"injected-ui-error" in capture
        (args.output / "exception.raw").write_bytes(capture)
        (args.output / "result.json").write_text(json.dumps(dict(mock_only=True, resize_sizes=[[80,24],[60,24],[42,12],[60,24]], too_small_stop=True, ctrl_c_preserves_hold=True, direct_disable=True, native_disable_exactly_once=True, normal_exit=0, normal_termios_restored=True, injected_startup_exception_exit=proc.returncode, exception_termios_restored=True, capture_bytes=normal_bytes+len(capture)), indent=2))
        print("PTY生命周期：80/60/过小resize、Ctrl-C保持守卫、直接失能退出及启动异常termios恢复通过")
    finally:
        if proc and proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


if __name__ == "__main__":
    main()
