#!/usr/bin/env python3
"""Actual curses + explicitly supplied host TS5009 DSO, mock only; no hardware IO."""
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

# Reuse the existing observation wrapper: it publishes cached state without
# injecting native actions. The command below always selects TS and mock mode.
from verify_unified_pty import WRAPPER


def scenario(library, output, rows, cols):
    folder = output / ('%dx%d' % (cols, rows))
    folder.mkdir()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))
    original = termios.tcgetattr(slave)
    env = dict(os.environ, TERM='xterm-256color', NO_COLOR='1', PYTHONDONTWRITEBYTECODE='1',
               PYTHONPATH=str(Path(__file__).resolve().parents[2]), UNIFIED_PTY_STATE=str(folder / 'state.json'))
    command = [sys.executable, '-c', WRAPPER, '--mock', '--models', 'ts5009',
               '--ts5009-library', str(library), '--log-root', str(folder / 'logs')]
    (folder / 'command.json').write_text(json.dumps(command, ensure_ascii=False, indent=2) + '\n')
    child = subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
    raw, steps, result = bytearray(), [], {}

    def pump(seconds=.05):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            if select.select([master], [], [], max(0, end - time.monotonic()))[0]:
                try: data = os.read(master, 65536)
                except OSError: break
                if not data: break
                raw.extend(data)

    def state():
        try: return json.loads((folder / 'state.json').read_text())
        except (OSError, ValueError): return {}

    def events():
        path = state().get('ts_log')
        if not path: return []
        try: lines = (Path(path) / 'bench.jsonl').read_text().splitlines()
        except OSError: return []
        try: return [json.loads(line) for line in lines]
        except ValueError: return []  # writer may be in the middle of a line

    def actions(number):
        return [e for e in events() if e.get('event') == 'action' and e.get('result', {}).get('action') == number]

    def wait(predicate, label, timeout=12):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            pump()
            if predicate():
                steps.append(label)
                return
            if child.poll() is not None: raise AssertionError(('child exited', label, child.returncode, state()))
        raise AssertionError((label, state(), events()[-3:]))

    def send(keys):
        os.write(master, keys)
        pump(.15)

    def node(snapshot):
        return next(n for n in snapshot['nodes'] if n['node_id'] == 1)

    def opcodes(event):
        audit = event['snapshot']['tx_audit']
        assert not audit['overflow'], audit
        return [item['hex'].split()[0] for item in audit['records'] if item['send_attempted']]

    try:
        wait(lambda: len(state().get('ts', {}).get('nodes', [])) == 2 and
             node(state()['ts']).get('origin_raw') is not None, 'initial TS mock feedback')
        initial = node(state()['ts'])
        assert state()['ts']['mock'] is True and state()['ab'] == [] and initial['brake'] == '释放', initial
        assert state()['selected'] == [2, 1], state()
        assert b'\xe6\x89\x8b\xe5\x8a\xa8\xe6\xb8\x85\xe9\x94\x99' in raw, 'maintenance controls absent from terminal stream'

        send(b'v')
        wait(lambda: len(actions(7)) == 1, 'one manual clear')
        clear = actions(7)[0]
        assert clear['result']['node_id'] == 1 and clear['result']['error'] == 0, clear
        assert clear['result']['sent'] is False, clear
        assert '9A' in opcodes(clear) and not {'9B', '88'} & set(opcodes(clear)), clear

        before = node(state()['ts'])
        send(b'z')
        wait(lambda: len(actions(9)) == 1, 'one session zero')
        zero = actions(9)[0]
        assert zero['result']['node_id'] == 1 and zero['result']['error'] == 0, zero
        assert all(c in ('9A', '9C', '92', '94', '8C') for c in opcodes(zero)), zero
        after = node(zero['snapshot'])
        assert after['multi_angle_raw'] == before['multi_angle_raw'], (before, after)
        assert after['session_zero_raw'] == after['multi_angle_raw'], after

        send(b'b')
        wait(lambda: len(actions(10)) == 1 and node(state()['ts']).get('brake') == '刹住', 'mock brake applied')
        assert actions(10)[0]['result']['error'] == 0, actions(10)

        send(b'm')
        wait(lambda: state().get('ts_edit') and state()['ts_edit'][0] == 'm', 'mechanical confirmation opens')
        send(b'\x1b')
        wait(lambda: state().get('ts_edit') is None, 'escape cancels')
        assert len(actions(8)) == 0, actions(8)
        send(b'm')
        wait(lambda: state().get('ts_edit') and state()['ts_edit'][0] == 'm', 'mechanical confirmation reopens')
        send(b'\r\r\r')
        wait(lambda: len(actions(8)) == 1, 'one mechanical zero')
        mechanical = actions(8)[0]
        assert mechanical['result']['node_id'] == 1 and mechanical['result']['error'] == 0, mechanical
        assert opcodes(mechanical).count('19') == 1, mechanical
        wait(lambda: node(state()['ts']).get('mechanical_zero_pending') is True, 'pending power cycle visible')
        pump(.5)
        assert len(actions(8)) == 1 and not actions(2), events()
        assert '待重新上电'.encode() in raw, 'pending power cycle missing from display'

        send(b'q')
        deadline = time.monotonic() + 12
        while child.poll() is None and time.monotonic() < deadline: pump()
        code = child.wait(timeout=1)
        pump(.1)
        close = [e for e in events() if e.get('event') == 'closed']
        assert code != 0 and termios.tcgetattr(slave) == original and close, (code, close, state())
        report = next(n for n in close[-1]['exit']['nodes'] if n['node_id'] == 1)
        assert close[-1]['exit']['result'] != 0, close[-1]
        assert report['initial_brake'] == '释放' and not report['brake_restored'] and not report['brake_write_needed'], report
        assert '不自动恢复释放' in report['brake_restore_notice'], report
        audit = close[-1]['tx_audit']
        assert not audit['overflow'], audit
        assert not any(r['send_attempted'] and r['hex'].startswith('8C 01') for r in audit['records']), audit
        result = dict(status='passed', mock_only=True, hardware=False, rows=rows, cols=cols,
                      steps=steps, close=report, terminal_restored=True, raw_bytes=len(raw))
        return result
    except BaseException as exc:
        result = dict(status='failed', error=str(exc), steps=steps, state=state(), child_exit=child.poll())
        raise
    finally:
        (folder / 'terminal.raw').write_bytes(raw)
        (folder / 'result.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
        if child.poll() is None: child.kill(); child.wait()
        os.close(master)
        os.close(slave)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ts5009-library', required=True, type=Path, help='explicit host mock DSO')
    parser.add_argument('--output', required=True, type=Path, help='new output directory')
    args = parser.parse_args()
    library = args.ts5009_library.resolve(strict=True)
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    results = [scenario(library, args.output, rows, cols) for rows, cols in ((24, 80), (20, 60))]
    (args.output / 'summary.json').write_text(json.dumps(results, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(results, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
