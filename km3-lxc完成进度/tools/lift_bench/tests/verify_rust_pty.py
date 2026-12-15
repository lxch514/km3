#!/usr/bin/env python3
"""Exercise the Rust TUI through a real PTY and the host native mock only."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import pty
import select
import struct
import subprocess
import termios
import time


class Session:
    def __init__(self, args, name, extra, initial_state=None):
        self.path = args.output / name
        self.path.mkdir()
        self.state = self.path / 'state.json'
        if initial_state is not None:
            self.state.write_text(initial_state)
        self.master, self.slave = pty.openpty()
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack('HHHH', 32, 120, 0, 0))
        self.initial = termios.tcgetattr(self.slave)
        self.raw = bytearray()
        self.checks = []
        self.command = [str(args.binary), *(['--rust'] if args.launcher else []), '--mock', '--library', str(args.library),
                        '--log-root', str(self.path / 'logs'), *extra]
        self.proc = subprocess.Popen(self.command, stdin=self.slave, stdout=self.slave,
                                     stderr=self.slave, env=dict(os.environ, TERM='xterm-256color',
                                                                 NO_COLOR='1'))

    def pump(self, seconds=0.1):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if select.select([self.master], [], [], max(0, end - time.monotonic()))[0]:
                try:
                    self.raw.extend(os.read(self.master, 65536))
                except OSError:
                    break

    def send(self, data):
        os.write(self.master, data)
        self.pump(.25)

    def events(self):
        paths = list((self.path / 'logs').glob('*/ui-events.jsonl'))
        if not paths:
            return []
        rows = []
        for line in paths[0].read_text().splitlines():
            try:
                rows.append(json.loads(line))
            except json.JSONDecodeError:
                pass  # Concurrent append can expose an incomplete final line.
        return rows

    def wait(self, predicate, label, timeout=30):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            self.pump()
            if predicate():
                self.checks.append(label)
                return
            if self.proc.poll() is not None:
                raise AssertionError(f'{label}: child exited {self.proc.returncode}')
        raise AssertionError(f'{label}: timeout, last events {self.events()[-12:]}')

    def discovery_closed(self):
        for path in (self.path / 'logs').glob('*/discovery/lifecycle.jsonl'):
            for line in path.read_text().splitlines():
                try:
                    row = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if (row.get('operation') == 'ResourcesClosed' and row.get('phase') == 'Returned'
                        and row.get('error') == 0):
                    return True
        return False

    def find(self, start, event, **fields):
        return [e for e in self.events()[start:] if e.get('event') == event and
                all(e.get(k) == v for k, v in fields.items())]

    def operation(self, key, model, ident, actions):
        before = len(self.events())
        self.send(key)
        self.wait(lambda: any(self.find(before, 'member_terminal', model=model, id=ident,
                                        action=a, rc=0) for a in actions),
                  f'action {actions} model {model} id {ident}')
        found = [e for a in actions for e in self.find(before, 'member_terminal', model=model,
                                                       id=ident, action=a)]
        assert len(found) == 1 and found[0]['rc'] == 0, found

    def finish(self, error=None):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(timeout=3)
        self.pump()
        (self.path / 'terminal.ansi').write_bytes(self.raw)
        (self.path / 'result.json').write_text(json.dumps({'status': 'failed' if error else 'passed',
            'error': str(error) if error else None, 'checks': self.checks,
            'child_exit_code': self.proc.returncode, 'command': self.command,
            'hardware': False}, ensure_ascii=False, indent=2) + '\n')
        os.close(self.master)
        os.close(self.slave)

    def closed(self):
        self.wait(lambda: self.proc.poll() is not None, 'guarded close', 30)
        assert self.proc.returncode == 0, self.proc.returncode
        self.pump()
        assert termios.tcgetattr(self.slave) == self.initial, 'terminal attributes changed'
        self.checks.append('terminal attributes restored')
        statuses = list((self.path / 'logs').glob('*/ui-close-status.json'))
        assert len(statuses) == 1, f'expected one close status, got {statuses}'
        status = json.loads(statuses[0].read_text())
        assert status.get('closed') is True and status.get('worker_alive') is False, status
        assert all(status.get(k) == 0 for k in ('pending', 'errors', 'dropped', 'failed')), status
        self.checks.append('log closed without dropped or failed records')


def single(args):
    s = Session(args, 'single-b-exit', [])
    error = None
    try:
        s.wait(s.discovery_closed, 'native discovery resources closed', 45)
        s.pump(.3)  # Allow the native-ready state to reach the UI event loop.
        s.send(b'\r')
        s.wait(lambda: (s.find(0, 'member_terminal', model=1, id=1, action=3, rc=0) or
                        s.find(0, 'startup_acquisition_satisfied', source='fresh_native_cache')),
               'startup B acquisition')
        s.send(b'\t')
        s.operation(b'e', 1, 1, (1, 14))
        before = len(s.events())
        s.send(b'q')
        s.pump(1)
        assert s.proc.poll() is None, 'q closed enabled B'
        assert not any(e.get('event') in ('review_submitted', 'execute_admission')
                       for e in s.events()[before:]), 'q submitted motion'
        s.checks.append('q refuses enabled B without motion')
        s.operation(b'd', 1, 1, (3,))
        s.closed()
    except Exception as exc:
        error = exc
        raise
    finally:
        s.finish(error)


def multi(args):
    path = args.output / 'multi-debug'
    # Preseed different per-member torque so preservation is observable.
    # Session directory must exist before launching the child.
    path.mkdir()
    state = path / 'state.json'
    state.write_text(json.dumps({'schema': 1, 'members': {'B': {
        '1': {'kp': 30, 'kd': 1, 'torque_limit_nm': 11},
        '4': {'kp': 40, 'kd': 2, 'torque_limit_nm': 22}}}}))
    # Session creates its own output directory.
    state_raw = state.read_text()
    state.unlink()
    path.rmdir()
    s = Session(args, 'multi-debug', ['--debug', '--mock-discovery', 'multiple',
                                      '--state-file', str(state)], initial_state=state_raw)
    error = None
    try:
        s.wait(lambda: s.find(0, 'member_settings_loaded'), 'member settings loaded')
        loaded = s.find(0, 'member_settings_loaded')
        assert len(loaded) == 1 and loaded[0].get('settings_schema') == 1, loaded
        assert loaded[0].get('path') == str(state), loaded
        assert loaded[0].get('sha256') == hashlib.sha256(state_raw.encode()).hexdigest(), loaded
        s.wait(lambda: all(s.find(0, 'acquisition_terminal', id=i, rc=0) for i in (1, 4)),
               'multiple B native acquisition')
        s.send(b'\t')  # A1 -> B1
        # Toggle group to empty, then recover with j, apply only B1.
        s.send(b'g'); s.send(b'J')
        before = len(s.events())
        s.send(b'k'); s.send(b'50,1.5\r')
        assert not s.find(before, 'member_submitted'), 'empty group submitted an operation'
        assert json.loads(state.read_text()) == json.loads(state_raw), 'empty group changed state'
        s.checks.append('empty B group rejects tuning')
        s.send(b'j')
        s.send(b'k'); s.send(b'\x15'); s.send(b'50,1.5\r')
        def read_state():
            try:
                return json.loads(state.read_text())['members']['B']
            except (OSError, ValueError, KeyError):
                return {}
        s.wait(lambda: read_state().get('1', {}).get('kp') == 50,
               'selected B1 native tuning persisted')
        assert read_state()['4'] == {'kp': 40, 'kd': 2, 'torque_limit_nm': 22}, read_state()
        assert read_state()['1']['torque_limit_nm'] == 11, read_state()
        assert [(e['model'], e['id']) for e in s.find(before, 'member_terminal', action=20, rc=0)] == [(1, 1)]
        s.send(b'J')  # restore all B members
        before = len(s.events())
        s.send(b'k'); s.send(b'\x15'); s.send(b'60,2.5\r')
        s.wait(lambda: all(read_state().get(str(i), {}).get('kp') == 60 for i in (1, 4)),
               'group tuning persisted')
        assert [read_state()[str(i)]['torque_limit_nm'] for i in (1, 4)] == [11, 22], read_state()
        assert [(e['model'], e['id']) for e in s.find(before, 'member_terminal', action=20, rc=0)] == [(1, 1), (1, 4)]
        before = len(s.events()); s.send(b'e')
        s.wait(lambda: all(any(s.find(before, 'member_terminal', model=1, id=i, action=a, rc=0)
                               for a in (1, 14)) for i in (1, 4)), 'B group enables')
        s.pump(1.5)  # Native mode transition requires stationary feedback.
        s.send(b'h')
        s.wait(lambda: any('B模式共同终态 rc=0' in e.get('message', '') for e in s.events()),
               'native step mode completion')
        for key, value in ((b's', b'2'), (b'w', b'0.1')):
            before = len(s.events())
            s.send(key); s.send(b'\x15'); s.send(value + b'\r')
            s.wait(lambda: any('B模式共同终态 rc=0' in e.get('message', '')
                               for e in s.events()[before:]), 'native mode setting completion')
        before = len(s.events())
        s.send(b's'); s.send(b'\x15'); s.send(b'9'); s.send(b'X'); s.send(b'\r')
        s.pump(1)
        assert not any('B模式/步进设置 rc=' in e.get('message', '')
                       for e in s.events()[before:]), 'stop did not cancel pending edit'
        assert any('范围停止请求' in e.get('message', '') for e in s.events()[before:]), 'X stop missing'
        s.checks.append('stop cancels unsubmitted edit')
        s.send(b'\t')  # A1, same-model group remains selected
        before = len(s.events()); s.send(b'e')
        s.wait(lambda: all(s.find(before, 'member_terminal', model=0, id=i, action=1, rc=0)
                           for i in (1, 7)), 'A group enables')
        before = len(s.events()); s.send(b'r0.1\r')
        s.wait(lambda: s.find(before, 'execute_admission', rc=0), 'A group execution admitted')
        admission = s.find(before, 'execute_admission', rc=0)[0]
        s.send(b'\r\ry')
        s.wait(lambda: s.find(before, 'execution_terminal', ticket=admission['ticket']),
               'A group execution terminal', 40)
        reviews = s.find(before, 'review_submitted')
        admitted = s.find(before, 'execute_admission', ticket=admission['ticket'])
        assert len(reviews) == len(admitted) == 1 and reviews[0]['ids'] == [[0, 1], [0, 7]], (reviews, admitted)
        s.checks.append('A group executes exactly once')
        s.send(b'\t')  # B group must be explicitly disabled before close.
        before = len(s.events()); s.send(b'd')
        s.wait(lambda: all(s.find(before, 'member_terminal', model=1, id=i, action=3, rc=0)
                           for i in (1, 4)), 'B group disables')
        s.send(b'q'); s.closed()
    except Exception as exc:
        error = exc
        raise
    finally:
        s.finish(error)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--binary', type=Path, help='direct Rust executable (default: repository run.sh --rust)')
    args = parser.parse_args()
    args.launcher = args.binary is None
    if args.launcher:
        args.binary = Path(__file__).resolve().parents[1] / 'run.sh'
    if not args.library.is_absolute() or not args.library.is_file():
        parser.error('--library must be an absolute host mock DSO path')
    header = args.library.read_bytes()[:20]
    if len(header) < 20 or header[:6] != b'\x7fELF\x02\x01' or header[18:20] != b'\x3e\x00':
        parser.error('--library must be a Linux x86-64 little-endian ELF')
    args.output = args.output.resolve()
    try:
        args.output.mkdir(parents=True, exist_ok=False)
    except FileExistsError:
        parser.error('--output must be a fresh path')
    single(args)
    multi(args)
    print('PASS: single-B exit and multi-debug native PTY scenarios')


if __name__ == '__main__':
    main()
