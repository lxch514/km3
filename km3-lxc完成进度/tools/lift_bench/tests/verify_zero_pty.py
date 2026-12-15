#!/usr/bin/env python3
"""M22 PTY mechanical zero, native mock only; no motion keys or hardware IO."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import pty
import select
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
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    initial = termios.tcgetattr(slave)
    env = dict(os.environ, TERM="xterm-256color", NO_COLOR="1",
               PYTHONPATH=str(Path(__file__).resolve().parents[2]))
    proc = subprocess.Popen([sys.executable, "-m", "lift_bench", "--legacy-dual", "--mock", "--library",
        str(Path(args.library).resolve()), "--log-root", str(args.output/"logs")],
        stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
    capture = bytearray()
    def pump(seconds=.04):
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
        paths = sorted((args.output/"logs").glob("*")) if (args.output/"logs").exists() else []
        return paths[-1] if paths else None
    def rows(name):
        root = session()
        path = root/"B"/name if root else None
        parsed = []
        if path and path.exists():
            for line in path.read_text().splitlines():
                try:
                    parsed.append(json.loads(line))
                except ValueError:
                    pass
        return parsed
    def tx():
        return [r for r in rows("frames.jsonl") if r.get("direction") == "TX"]
    def special_counts(frames):
        counts = dict(FD=0, EF=0, FC=0)
        for row in frames:
            raw = bytes.fromhex(row["bytes"])
            slot = raw[2:12]  # Discovery mock binds B ID1; asserted below.
            if len(slot) == 10 and slot[:9] == b"\xff"*9 and slot[9] in (0xFC, 0xFD, 0xEF):
                counts[{0xFC: "FC", 0xFD: "FD", 0xEF: "EF"}[slot[9]]] += 1
        return counts
    def wait(predicate, label):
        deadline = time.monotonic()+12
        while time.monotonic() < deadline:
            pump()
            if predicate():
                return
            if proc.poll() is not None:
                raise AssertionError("child ended before " + label)
        raise AssertionError(label)
    report = {}
    try:
        deadline = time.monotonic()+12
        while not rows("data.jsonl") and time.monotonic() < deadline:
            send(b"\r")
        wait(lambda: rows("data.jsonl") and rows("data.jsonl")[-1]["fresh"], "initial native mock feedback")
        settings = json.loads((session()/"session.json").read_text())["settings"]
        assert settings["joint_b"] == 1
        send(b"2e")
        wait(lambda: rows("data.jsonl")[-1]["enabled"], "B enable before zero flow")
        # One m directly performs the zero operation; track its native frames.
        before = len(tx())
        send(b"m")
        # Differential rendering can reuse the existing prefix "机械设零";
        # the newly written receipt suffix plus independent native terminal
        # fields establish the completed screen without assuming full redraw.
        wait(lambda: rows("data.jsonl")[-1].get("zero_readback_confirmed") == 1 and
             "反馈已读回，保持失能".encode() in capture, "strict zero readback receipt")
        pump(.25)
        interval = tx()[before:]
        counts = special_counts(interval)
        assert counts["FD"] == counts["EF"] == 1, counts
        assert counts["FC"] == 0, counts
        # One in-flight HOLD can be admitted before action15 executes. No UI
        # move/review/execute is requested; native receipt proves trajectory idle.
        operations = rows("operations.jsonl")
        assert sum(r.get("action") == 15 for r in operations) == 1
        assert not any(r.get("action") in (4, 6, 7, 8, 10, 11) for r in operations)
        latest = rows("data.jsonl")[-1]
        assert not latest["enabled"] and not latest["moving"]
        # Resize the result to the floor and preserve exit/terminal lifecycle.
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 20, 60, 0, 0))
        pump(.2)
        send(b"q")
        wait(lambda: proc.poll() is not None, "normal close after zero remains disabled")
        assert proc.wait(timeout=1) == 0
        pump(.1)
        assert termios.tcgetattr(slave) == initial
        report = dict(status="passed", native_mock=True, hardware=False, counts=counts,
                      action15=1, move_review_execute=0, disabled=True,
                      persistence_verified=False, termios_restored=True, exit_code=proc.returncode)
    finally:
        if proc.poll() is None:
            proc.kill()  # Failed mock-only PTY cleanup, never a physical tool.
            proc.wait(timeout=3)
        (args.output/"capture.ansi").write_bytes(capture)
        (args.output/"result.json").write_text(json.dumps(report or dict(status="failed"), indent=2)+"\n")
        os.close(master)
        os.close(slave)
    print(json.dumps(report))


if __name__ == "__main__":
    main()
