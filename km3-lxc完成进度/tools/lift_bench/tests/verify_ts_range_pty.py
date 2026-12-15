#!/usr/bin/env python3
"""TS-only real PTY range persistence and rejected-motion check; mock only."""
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

from verify_unified_pty import WRAPPER
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))


def run(args, folder, restart):
    folder.mkdir()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 100, 0, 0))
    original = termios.tcgetattr(slave)
    state_path = folder / 'observed.json'
    env = dict(os.environ, TERM='xterm-256color', NO_COLOR='1', PYTHONDONTWRITEBYTECODE='1',
               PYTHONPATH=str(Path(__file__).resolve().parents[2]), UNIFIED_PTY_STATE=str(state_path))
    command = [sys.executable, '-c', WRAPPER, '--multi', '--mock', '--models', 'ts5009',
               '--ts5009-library', str(args.ts5009_library.resolve()), '--state-file', str(args.output / 'base.json'),
               '--log-root', str(folder / 'logs')]
    child = subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
    raw = bytearray()
    def pump(seconds=.05):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if select.select([master], [], [], max(0, deadline-time.monotonic()))[0]:
                try: data = os.read(master, 65536)
                except OSError: break
                if not data: break
                raw.extend(data)
    def state():
        try: return json.loads(state_path.read_text())
        except (OSError, ValueError): return {}
    def wait(predicate, label, timeout=12):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            pump()
            if predicate(): return
            if child.poll() is not None: raise AssertionError((label, 'child exited', child.returncode, state()))
        raise AssertionError((label, state()))
    def send(data):
        os.write(master, data)
        pump(.15)
    def node():
        return next((n for n in state().get('ts', {}).get('nodes', []) if n.get('node_id') == 1), {})
    def events():
        path = state().get('ts_log')
        if not path: return []
        try: return [json.loads(line) for line in (Path(path) / 'bench.jsonl').read_text().splitlines()]
        except FileNotFoundError: return []
    def controls():
        return [e for e in events() if e.get('event') in ('action', 'linear_motion', 'linear_stop')]
    def limits():
        n = node()
        return (n.get('range_requested_min_mm'), n.get('range_requested_max_mm'))
    def edit(key, value):
        send(key)
        wait(lambda: state().get('view') == 'edit', 'open editor ' + repr(key))
        send(b'\x15' + value + b'\r')
        wait(lambda: state().get('view') == 'main', 'submit editor ' + repr(key))
    result = {}
    try:
        wait(lambda: node().get('origin_mm') is not None and state().get('selected') == [2, 1], 'TS1 ready')
        other_speed = state().get('ts_speeds', {}).get('3')
        if not restart:
            before = controls()
            edit(b'l', b'-100,100')
            wait(lambda: limits() == (-100, 100), 'range readback')
            wait(lambda: (args.output / 'base-ts5009.json').exists(), 'range saved')
            pump(.5)
            assert controls() == before, ('range edit issued control', controls()[len(before):])
            edit(b's', b'2')
            wait(lambda: state().get('ts_speeds', {}).get('1') == 2, 'speed accepted')
            def speed_saved():
                try:
                    from lift_bench.state import MemberState
                    return MemberState(args.output / 'base-ts5009.json').member((2, 1)).get('speed_mm_s') == 2
                except (OSError, ValueError): return False
            wait(speed_saved, 'speed saved')
            assert controls() == before, ('speed edit issued control', controls()[len(before):])
        else:
            assert limits() == (-100, 100), ('range not restored', limits())
        saved = json.loads((args.output / 'base-ts5009.json').read_text())
        from lift_bench.state import validate_document, MemberState
        validate_document(saved)
        persisted = MemberState(args.output / 'base-ts5009.json').member((2, 1))
        assert persisted == {'minimum': -100, 'maximum': 100, 'speed_mm_s': 2}, persisted
        assert MemberState(args.output / 'base-ts5009.json').member((2, 3)) == {}, saved
        wait(lambda: state().get('ts_speeds', {}).get('1') == 2, 'speed restored')
        assert state().get('ts_speeds', {}).get('3') == other_speed, state()
        # Every configured range must explicitly replace the legacy travel cap.
        ranged = [n for n in state()['ts']['nodes'] if n.get('range_requested_min_mm') is not None]
        assert ranged and all(n.get('range_controls_travel') is True for n in ranged), ranged
        motion_receipts = []
        if restart:
            origin = node()['origin_mm']
            wait(lambda: node().get('motor_enabled') is True, 'mock motor reports enabled')
            def moves():
                return [e for e in events() if e.get('event') == 'linear_motion']
            for key, value in ((b'r', b'5'), (b'p', format(origin, '.17g').encode())):
                before = len(moves())
                edit(key, value)
                # A terminal native receipt is required before checking idle; this
                # prevents an idle snapshot preceding worker admission passing.
                wait(lambda: len(moves()) >= before + 1, 'motion terminal receipt', timeout=40)
                wait(lambda: not state().get('ts_reserved', True) and not state().get('ts_active')
                     and node().get('automatic_brake_confirmed') is True
                     and node().get('automatic_brake_pending') is False
                     and node().get('brake') == '刹住', 'motion settled and rebraked', timeout=40)
                receipt = moves()[before:]
                assert len(receipt) == 1 and receipt[0]['result']['error'] == 0, receipt
                assert receipt[0]['result']['requested_speed_mm_s'] == 2, receipt
                motion_receipts.append(receipt[0]['result'])
            before = controls()
            edit(b'p', b'100.1')
            wait(lambda: any(word in state().get('message', '') for word in ('范围', '限位', '超限')), 'range rejection receipt')
            wait(lambda: not state().get('ts_reserved', True) and not state().get('ts_active'), 'rejected request settled')
            pump(.5)
            assert controls() == before, ('rejected motion issued control', controls()[len(before):])
        assert limits() == (-100, 100), limits()
        send(b'q')
        deadline = time.monotonic() + 12
        while child.poll() is None and time.monotonic() < deadline: pump()
        code = child.wait(timeout=1)
        assert code == 0 and termios.tcgetattr(slave) == original, (code, state())
        close = [e for e in events() if e.get('event') == 'closed']
        assert close, 'missing native close report'
        exit_report = close[-1]['exit']
        reports = {n['node_id']: n for n in exit_report['nodes']}
        assert set(reports) == {1, 3}, exit_report
        for identity, report in reports.items():
            assert report['physical_stop_observed'] and report['position_restored'], report
            if restart and identity == 1:
                assert report.get('brake_hold_confirmed') is True and report.get('final_brake') == '刹住', report
            else:
                assert report['brake_restored'] is True, report
        result = dict(exit_code=code, terminal_restored=True, native_exit=exit_report, range_mm=limits(), persisted=persisted,
                      range_controls_travel=True, speed_mm_s=2, other_member_persisted={},
                      speed_control_events=0 if not restart else None, linear_motion=motion_receipts,
                      rejected_control_events=0 if restart else None, range_control_events=0 if not restart else None)
        return result
    finally:
        (folder / 'terminal.raw').write_bytes(raw)
        (folder / 'command.json').write_text(json.dumps(command, indent=2) + '\n')
        (folder / 'result.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
        if child.poll() is None: child.kill(); child.wait()
        os.close(master); os.close(slave)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ts5009-library', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    args.output = args.output.resolve()
    args.output.mkdir(parents=True, exist_ok=False)
    results = [run(args, args.output / name, restart) for name, restart in [('initial', False), ('restart', True)]]
    (args.output / 'summary.json').write_text(json.dumps(results, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(results, ensure_ascii=False, indent=2))


if __name__ == '__main__': main()
