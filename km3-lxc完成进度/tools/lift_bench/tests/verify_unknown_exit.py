#!/usr/bin/env python3
"""Actual host DSO mock + PTY: expire a frozen UI sample, then explicit release.

The mock keeps supplying passive samples after FD. This child fixture therefore
freezes one actual FD snapshot and ages it using the real monotonic clock, while
deferring ordinary Close. Only UI freshness/Close are injected: FD admission,
action results, release eligibility, ReleaseUnknown and Destroy use the actual
DSO. This does not establish native transport-stale handling (native tests do).
No SDK, CAN socket, helper or physical frame is used.
"""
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
    parser = argparse.ArgumentParser()
    parser.add_argument("--library", required=True)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    master, slave = pty.openpty()
    initial = termios.tcgetattr(slave)
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 20, 60, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", NO_COLOR="1", PYTHONPATH=str(Path(__file__).resolve().parents[2]),
               EXIT_MOCK_LIBRARY=str(Path(args.library).resolve()), EXIT_MOCK_LOGS=str(args.output / "logs"))
    child = '''import os,time
from lift_bench.abi import Backend,DEFAULTS,DISABLE
from lift_bench.app import BenchApp
class ExpiringSnapshot(Backend):
 frozen=None
 def snapshot(self,axis):
  if axis==1 and self.frozen is not None:
   sample=type(self.frozen).from_buffer_copy(self.frozen)
   sample.fresh=int(0 <= time.monotonic_ns()//1000-sample.feedback_us <= 100000)
   return sample
  return super().snapshot(axis)
 def close(self):
  if self.frozen is not None:
   return 2004 # model the ordinary Close gate waiting for unavailable feedback
  return super().close()
class Delayed(BenchApp):
 def _request(self, action, *args, **kwargs):
  result=super()._request(action,*args,**kwargs)
  if action==DISABLE and result==0:
   deadline=time.monotonic()+2
   while self.backend.action_result(1,DISABLE)[0]==0 and time.monotonic()<deadline:
    time.sleep(.005)
   self.backend.frozen=self.backend.snapshot(1)
   time.sleep(.8) # age the captured sample beyond both freshness and the seal
  return result
settings=dict(DEFAULTS,node_a=1,joint_b=1)
app=Delayed(settings,lambda:ExpiringSnapshot(os.environ['EXIT_MOCK_LIBRARY'],settings,os.environ['EXIT_MOCK_LOGS'],mock=True),mock=True,async_backend=True)
raise SystemExit(app.run())
'''
    (args.output / "mock-child.py").write_text(child)
    capture = bytearray()
    proc = subprocess.Popen([sys.executable, "-c", child], stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)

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
        pump(.15)

    def rows(name):
        path = args.output / "logs" / "B" / name
        parsed = []
        if path.is_file():
            for row in path.read_text().splitlines():
                try:
                    parsed.append(json.loads(row))
                except ValueError:
                    pass
        return parsed

    def disables():
        return [row for row in rows("operations.jsonl") if row.get("action") == 3]

    def latest():
        data = rows("data.jsonl")
        return data[-1] if data else {}

    def wait(predicate, label, timeout=6):
        deadline = time.monotonic()+timeout
        while time.monotonic() < deadline:
            pump()
            if predicate():
                return
            if proc.poll() is not None:
                raise AssertionError("child ended before " + label)
        raise AssertionError(label)

    try:
        pump(.2)
        send(b"\r")
        wait(lambda: latest().get("fresh"), "mock backend feedback")
        send(b"2e")
        wait(lambda: latest().get("enabled"), "B enabled")
        send(b"q")
        pump(.25)
        assert proc.poll() is None
        assert not disables(), "q must not generate FD"
        send(b"d")
        pump(.2)
        assert not disables()
        send(b"\r")
        pump(.2)
        assert not disables(), "first Enter must not generate FD"
        send(b"y")
        wait(lambda: len(disables()) == 1, "exactly one native disable")
        wait(lambda: "运动状态未知".encode() in capture, "frozen UI sample expires by monotonic age")
        # Capture a complete frame before checking a literal hint. Incremental
        # rendering may reuse the space following u from the previous footer.
        # All native/FD/Unknown assertions below remain unchanged.
        for width in (61, 60):
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 20, width, 0, 0))
            proc.send_signal(signal.SIGWINCH)
            pump(.15)
        wait(lambda: "u 释放通信/结果未知".encode() in capture, "native release eligibility exposed")
        assert proc.poll() is None, "stale feedback must not report normal Close success"
        send(b"u")
        pump(.2)
        # Incremental terminal rendering may reuse existing spaces/cells.
        assert "释放通信并退出".encode() in capture
        assert not any(row.get("event") == "resource_release_unknown" for row in rows("operations.jsonl"))
        send(b"\r")
        pump(.2)
        assert proc.poll() is None, "first release Enter must not exit"
        assert not any(row.get("event") == "resource_release_unknown" for row in rows("operations.jsonl"))
        send(b"y")
        deadline = time.monotonic()+5
        while proc.poll() is None and time.monotonic() < deadline:
            pump()
        assert proc.wait(timeout=.5) == 0
        pump(.1)
        assert termios.tcgetattr(slave) == initial, "unknown release must restore termios"
        assert "通信资源已释放并退出；停止状态未知".encode() in capture, "post-terminal receipt must retain Unknown"
        operations = rows("operations.jsonl")
        assert len(disables()) == 1, "release must not retry FD"
        assert any(row.get("event") == "resource_release_unknown" and row.get("resources_closed") for row in operations)
        (args.output / "result.json").write_text(json.dumps(dict(mock_only=True, actual_host_dso=True,
            size=[60,20], ui_delay_after_explicit_disable_seconds=.8, q_without_auto_fd=True,
            d_enter_y_separated_by_ticks=True, native_disable_exactly_once=True,
            fixture_frozen_fd_snapshot_expires_by_monotonic_clock=True, fixture_ordinary_close_deferred=True,
            native_transport_staleness_not_tested_here=True, explicit_release_double_confirmed=True, native_resources_closed=True,
            unknown_receipt_after_terminal=True, termios_restored=True, exit_code=proc.returncode), indent=2)+"\n")
        print("PTY未知退出：真实DSO mock + UI快照过期注入，u双确认、资源回收与终端恢复通过")
    finally:
        (args.output / "terminal.raw").write_bytes(capture)
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


if __name__ == "__main__":
    main()
