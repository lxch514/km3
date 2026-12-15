#!/usr/bin/env python3
"""真实前台 PTY + 注入 SDK helper 的本机信号/回收回归；不访问硬件。"""
import argparse
import ctypes
import errno
import fcntl
import json
import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import tempfile
import termios
import time


def read_until(fd, data, marker, timeout=5):
    deadline = time.monotonic() + timeout
    while marker not in data and time.monotonic() < deadline:
        if select.select([fd], [], [], .05)[0]:
            try:
                part = os.read(fd, 65536)
            except OSError as exc:
                if exc.errno == errno.EIO:
                    break
                raise
            if not part:
                break
            data.extend(part)
    assert marker in data, data.decode(errors="replace")


def terminal_case(test, helper, root, mode):
    master, slave = pty.openpty()
    attrs = termios.tcgetattr(slave)
    attrs[3] |= termios.ISIG
    attrs[6][termios.VINTR] = b"\x03"
    attrs[6][termios.VSUSP] = b"\x1a"
    termios.tcsetattr(slave, termios.TCSANOW, attrs)

    def foreground():
        os.setsid()
        fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
        os.tcsetpgrp(slave, os.getpgrp())

    proc = subprocess.Popen([test, "--signal-fixture", helper, str(root / mode), mode],
                            stdin=slave, stdout=slave, stderr=slave, preexec_fn=foreground)
    os.close(slave)
    data = bytearray()
    finished = False
    try:
        read_until(master, data, b"READY ")
        os.write(master, b"\x03")
        read_until(master, data, b"ALIVE signal=2 ")
        os.write(master, b"\x1a")
        read_until(master, data, b"ALIVE signal=20 ")
        read_until(master, data, b"CLOSED helper_reaped=1")
        assert proc.wait(timeout=3) == 0
        finished = True
    finally:
        if not finished:
            kill_group(proc.pid)
        proc.wait()
        os.close(master)
        (root / (mode + ".log")).write_bytes(data)
        reap_adopted()
    return dict(scenario=mode, exit_code=0, parent_caught_both=True,
                helper_responsive_both_channels=True, helper_reaped=True)


def reap_adopted():
    # On an assertion failure, group cleanup may orphan a helper. This process
    # is a subreaper; consume every adopted child before returning or raising.
    deadline = time.monotonic() + 3
    while True:
        try:
            pid, _ = os.waitpid(-1, os.WNOHANG)
        except ChildProcessError:
            return
        if pid:
            continue
        assert time.monotonic() < deadline, "辅助进程未按期回收"
        time.sleep(.01)


def kill_group(pgid):
    try:
        os.killpg(pgid, signal.SIGKILL)
    except ProcessLookupError:
        pass


def death_case(test, helper, root, mode):
    proc = subprocess.Popen([test, "--signal-fixture", helper, str(root / mode), "wait"],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
    data = bytearray()
    child = None
    try:
        read_until(proc.stdout.fileno(), data, b"READY ")
        ready = next(line for line in data.decode().splitlines() if line.startswith("READY "))
        child = int(ready.split("helper=")[1].split()[0])
        assert os.getpgid(child) == proc.pid
        if mode == "group-kill":
            os.killpg(proc.pid, signal.SIGKILL)
        else:
            os.kill(proc.pid, signal.SIGKILL if mode == "parent-kill" else signal.SIGTERM)
        parent_status = proc.wait(timeout=3)
        deadline = time.monotonic() + 3
        while True:
            pid, status = os.waitpid(child, os.WNOHANG)
            if pid:
                child = None
                break
            assert time.monotonic() < deadline, "父进程退出后 helper 未回收"
            time.sleep(.01)
        expected = -signal.SIGKILL if mode == "group-kill" else 0
        assert os.waitstatus_to_exitcode(status) == expected
        return dict(scenario=mode, parent_returncode=parent_status,
                    helper_exit_code=expected, helper_reaped=True)
    finally:
        if proc.poll() is None:
            kill_group(proc.pid)
            proc.wait()
        if child:
            # Child has not been reaped, so its PID cannot have been reused.
            try:
                os.kill(child, signal.SIGKILL)
            except ProcessLookupError:
                pass
        if child is None:
            # Covers failures before READY supplied the helper PID as well.
            kill_group(proc.pid)
        if proc.stdout:
            proc.stdout.close()
        (root / (mode + ".log")).write_bytes(data)
        reap_adopted()


def run(test, helper, root):
    # Linux host-only CTest. Adopt helpers after deliberate parent death so a
    # missing EOF cleanup fails here instead of leaving unobserved zombies.
    assert ctypes.CDLL(None).prctl(36, 1, 0, 0, 0) == 0  # PR_SET_CHILD_SUBREAPER
    results = [terminal_case(test, helper, root, mode)
               for mode in ("signals", "signals-pending")]
    for mode in ("helper-term", "helper-term-no-log"):
        directory = root / mode
        proc = subprocess.Popen([test, "--signal-fixture", helper, str(directory), mode],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                start_new_session=True)
        output = b""
        finished = False
        try:
            output, _ = proc.communicate(timeout=5)
            assert proc.returncode == 0, output.decode(errors="replace")
            finished = True
        finally:
            if not finished:
                kill_group(proc.pid)
                proc.wait()
            if proc.stdout:
                proc.stdout.close()
            (root / (mode + ".log")).write_bytes(output)
            reap_adopted()
        if mode == "helper-term":
            records = [json.loads(line) for line in
                       (directory / "transport-events.jsonl").read_text().splitlines()]
            first = [r for r in records if r["kind"] == "first_transport_failure"]
            assert len(first) == 1 and first[0]["error"] == 2001
            cleanup = next(r for r in records if r["kind"] == "helper_cleanup")
            reaped = next(r for r in records if r["kind"] == "helper_reaped")
            assert cleanup["preexisting_exit"] == 1 and cleanup["preexisting_status"] == 15
            assert reaped["signal"] == 15
        results.append(dict(scenario=mode, exit_code=0, shared_first_error=2001, helper_reaped=True))
    results += [death_case(test, helper, root, mode)
                for mode in ("parent-kill", "parent-term", "group-kill")]
    (root / "signal-lifecycle.json").write_text(
        json.dumps(dict(fake_sdk_only=True, real_pty_foreground=True, results=results), indent=2) + "\n")
    print("辅助进程信号回归：7 场景通过；全部仅使用注入 SDK")
    print("证据目录：" + str(root))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--test", required=True)
    parser.add_argument("--helper", required=True)
    args = parser.parse_args()
    test, helper = str(Path(args.test).resolve()), str(Path(args.helper).resolve())
    evidence = os.environ.get("KM3_BENCH_SIGNAL_EVIDENCE")
    if evidence:
        Path(evidence).mkdir(parents=True, exist_ok=True)
        run(test, helper, Path(tempfile.mkdtemp(prefix="helper-signals-", dir=evidence)))
    else:
        with tempfile.TemporaryDirectory(prefix="km3-helper-signals-") as directory:
            run(test, helper, Path(directory))


if __name__ == "__main__":
    main()
