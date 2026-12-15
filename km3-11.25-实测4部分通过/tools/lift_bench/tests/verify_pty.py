#!/usr/bin/env python3
"""真实 PTY + 同一 ctypes/C++ 模拟总线的双轴交互证据（标准库）。"""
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
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--tools", type=Path, help="可选：打包后 tools 目录")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    master, slave = pty.openpty()
    # Board-equivalent zero ioctl size; shared hwtui must resolve a usable fallback.
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 0, 0, 0, 0))
    initial_termios = termios.tcgetattr(slave)
    env = dict(os.environ, TERM="xterm-256color", PYTHONPATH=str(args.tools or Path(__file__).resolve().parents[2]))
    proc = subprocess.Popen([sys.executable, "-m", "lift_bench", "--legacy-dual", "--mock", "--library", str(Path(args.library).resolve()),
                             "--log-root", str(args.output / "logs")], stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
    capture = bytearray()
    def pump(seconds=.04):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if select.select([master], [], [], max(0, end-time.monotonic()))[0]:
                try:
                    data = os.read(master, 65536)
                except OSError:
                    break
                if not data:
                    break
                capture.extend(data)
    def send(raw):
        os.write(master, raw)
        pump(.08)
    def session():
        paths = sorted((args.output / "logs").glob("*")) if (args.output / "logs").exists() else []
        return paths[-1] if paths else None
    def rows(axis):
        p = session()
        if p is None or not (p / axis / "data.jsonl").exists():
            return []
        result = []
        for line in (p / axis / "data.jsonl").read_text().splitlines():
            try:
                result.append(json.loads(line))
            except json.JSONDecodeError:
                pass
        return result
    def operations(axis):
        p = session()
        if p is None or not (p / axis / "operations.jsonl").exists():
            return []
        return [json.loads(line) for line in (p / axis / "operations.jsonl").read_text().splitlines()]
    def disable_frames():
        p = session() / "B" / "frames.jsonl"
        if not p.exists():
            return []
        result = []
        for line in p.read_text().splitlines():
            row = json.loads(line)
            raw = bytes.fromhex(row.get("bytes", ""))
            if row.get("direction") == "TX" and len(raw) >= 12 and raw[2:12] == b"\xff" * 9 + b"\xfd":
                result.append(row)
        return result
    def wait(predicate, label):
        end = time.monotonic() + 12
        while time.monotonic() < end:
            pump()
            if predicate():
                return
        raise AssertionError(label)
    def overlap(a, b):
        # A sample represents the observed state until the next snapshot.
        # Open intervals end at the latest timestamp available on either axis.
        end = max(a[-1]["mono_us"], b[-1]["mono_us"])
        def intervals(samples):
            return [(row["mono_us"], samples[i + 1]["mono_us"] if i + 1 < len(samples) else end)
                    for i, row in enumerate(samples) if row.get("moving")]
        return any(max(x[0], y[0]) < min(x[1], y[1]) for x in intervals(a) for y in intervals(b))
    def motion_proven(starts, op_starts, target_b):
        a, b = (rows(axis)[starts[axis]:] for axis in ("A", "B"))
        if not a or not b or not overlap(a, b):
            return False
        for axis in ("A", "B"):
            ops = operations(axis)[op_starts[axis]:]
            if not all(sum(r.get("action") == n and r.get("result") == 0 for r in ops) == 1 for n in (7, 8)):
                return False
        return any(r.get("native_target_sent") and r.get("native_arrival_observed") and
                   abs(r.get("requested_target_deg", 0) - target_b) < 0.01 and
                   abs(r.get("position", 0) - r.get("quantized_final_deg", 999)) < 0.02 for r in b)
    try:
        pump(.3)
        assert "机身抬降".encode() in capture
        # Startup now discovers IDs through the separate native API before
        # opening the formal session. Enter while still scanning is harmless.
        deadline = time.monotonic()+12
        while not (rows("A") and rows("B")) and time.monotonic() < deadline:
            send(b"\r")
            pump(.1)
        wait(lambda: rows("A") and rows("B") and rows("A")[-1]["fresh"] and rows("B")[-1]["fresh"], "自动发现后的首次反馈")
        bound = json.loads((session() / "session.json").read_text())["settings"]
        assert (bound["node_a"], bound["joint_b"]) == (1, 1), "必须使用发现ID，不能旧joint3"
        send(b"e")
        wait(lambda: rows("A")[-1]["enabled"], "A使能")
        send(b"\te")
        wait(lambda: rows("B")[-1]["enabled"], "B使能")
        # Each input Enter internally reviews and executes once, without y.
        starts = {axis: len(rows(axis)) for axis in ("A", "B")}
        op_starts = {axis: len(operations(axis)) for axis in ("A", "B")}
        send(b"1r2\r")
        pump(.1)
        wait(lambda: rows("A")[-1]["moving"], "A独立运动")
        send(b"2r10\r")
        pump(.1)
        wait(lambda: motion_proven(starts, op_starts, 10), "两轴运动时间重叠与B目标到位")
        assert rows("A")[-1]["moving"], "编辑页停止前A须仍在运动"
        send(b"r12 ")  # global stop while inside numeric editor
        wait(lambda: not rows("A")[-1]["moving"] and not rows("B")[-1]["moving"], "编辑页空格全部停止")
        # Quick-stop A must explicitly reenable before its next PP movement.
        send(b"1e")
        wait(lambda: rows("A")[-1]["enabled"], "A重新使能")
        starts = {axis: len(rows(axis)) for axis in ("A", "B")}
        op_starts = {axis: len(operations(axis)) for axis in ("A", "B")}
        target_b = rows("B")[-1]["position"] + 5
        send(b"r1\r")
        pump(.1)
        send(b"2r5\r")
        pump(.1)
        wait(lambda: motion_proven(starts, op_starts, target_b), "两轴再次运动时间重叠与B目标到位")
        assert rows("A")[-1]["moving"], "全停前A须仍在运动"
        send(b" ")
        wait(lambda: not rows("A")[-1]["moving"] and not rows("B")[-1]["moving"], "双轴运动中空格全部停止")
        # The interrupted A moves above cannot prove arrival; verify an
        # independent short A move completes without weakening the stop checks.
        send(b"1e")
        wait(lambda: rows("A")[-1]["enabled"], "A停止后重新使能")
        start_a = rows("A")[-1]["position"]
        offset_a = len(operations("A"))
        send(b"r0.2\r")
        wait(lambda: any(r.get("action") == 8 and r.get("result") == 0
                         for r in operations("A")[offset_a:]), "A短程执行受理")
        wait(lambda: not rows("A")[-1]["moving"] and
                     abs(rows("A")[-1]["position"] - (start_a + 0.2)) < 0.02, "A短程目标到位")
        send(b"q")
        assert proc.poll() is None, "B保持启用时不能退出"
        pump(.1)
        before_exit_actions = [len(operations(axis)) for axis in ("A", "B")]
        blocked_keys = b"2efbup12\r\rr12\r\rzvcm"
        send(blocked_keys)
        pump(.1)
        for axis, before in zip(("A", "B"), before_exit_actions):
            assert len(operations(axis)) == before, "退出等待中运动/设零/复位输入不得下发"
            assert not rows(axis)[-1]["moving"], "退出等待中不得重新运动"
        assert proc.poll() is None, "退出等待中仍须保持B"
        # Both stop keys and manual direct disable remain usable after the
        # rejected commands; no automatic FD is sent just to finish close.
        send(b"1x2 ")
        pump(.1)
        assert rows("B")[-1]["enabled"], "退出不得自动失能B"
        before_disable_ops = len(operations("B"))
        before_fd = len(disable_frames())
        before_disable_screen = len(capture)
        send(b"2d")
        wait(lambda: not rows("B")[-1]["enabled"], "直接失能B")
        pump(.2)
        proc.wait(timeout=3)
        assert proc.returncode == 0
        tty_restored = termios.tcgetattr(slave) == initial_termios
        assert tty_restored, "终端 termios 未还原"
        disable_ops = [r for r in operations("B")[before_disable_ops:] if r.get("action") == 3]
        assert len(disable_ops) == 1 and disable_ops[0]["result"] == 0, disable_ops
        assert len(disable_frames()) - before_fd == 1, "一次d须恰好发送一次FD"
        assert all(text.encode() not in capture[before_disable_screen:] for text in
                   ("y 确认执行一次", "阶段 1/2", "阶段 2/2")), "直接失能不得打开确认页"
        (args.output / "result.json").write_text(json.dumps(dict(exit_code=proc.returncode, zero_tty=True, native_discovery=True, discovered_ids=[1, 1],
            independent_dual_motion=True, independent_enter_direct_motion=True, edit_global_stop=True,
            safe_exit=True, pending_exit_without_second_q=True,
            pending_exit_motion_blocked=True, pending_exit_stops_available=True,
            tty_restored=tty_restored, capture_bytes=len(capture)), indent=2))
        print("PTY：0x0尺寸、切轴、各自运动、两轴Enter直接执行、编辑页全停、安全退出通过")
    finally:
        (args.output / "terminal.raw").write_bytes(capture)
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master)
        os.close(slave)


if __name__ == "__main__":
    main()
