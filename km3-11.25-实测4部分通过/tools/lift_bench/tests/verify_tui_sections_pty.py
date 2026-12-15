#!/usr/bin/env python3
"""Exercise real curses layout in a PTY using only the TS5009 mock library."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import struct
import subprocess
import sys
import termios
import time

WRAPPER = r'''
import json, os
from pathlib import Path
from lift_bench import unified_app
from lift_bench.__main__ import main
Original = unified_app.UnifiedBenchApp
class Observed(Original):
    def build(self):
        grid = super().build()
        path = Path(os.environ['SECTIONS_STATE'])
        tmp = path.with_suffix('.tmp')
        tmp.write_text(json.dumps(dict(view=self.view, group=self.group_mode,
            message=self.message, lines=grid.to_lines(), ts=self.ts_snapshot,
            ts_log=self.ts_owner.config['log_dir'] if self.ts_owner else None), ensure_ascii=False))
        tmp.replace(path)
        return grid
unified_app.UnifiedBenchApp = Observed
raise SystemExit(main())
'''


def run(root, library, cols, rows):
    folder = root / f'{cols}x{rows}'
    folder.mkdir()
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack('HHHH', rows, cols, 0, 0))
    original = termios.tcgetattr(slave)
    env = dict(os.environ, TERM='xterm-256color', NO_COLOR='1', PYTHONDONTWRITEBYTECODE='1',
               PYTHONPATH=str(Path(__file__).resolve().parents[2]), SECTIONS_STATE=str(folder / 'state.json'))
    child = subprocess.Popen([sys.executable, '-c', WRAPPER, '--mock', '--models', 'ts5009',
                              '--ts5009-library', str(library), '--log-root', str(folder / 'logs')],
                             stdin=slave, stdout=slave, stderr=slave, env=env)
    raw = bytearray()
    def pump():
        if select.select([master], [], [], .05)[0]:
            try:
                raw.extend(os.read(master, 65536))
            except OSError:
                pass
    def state():
        try:
            return json.loads((folder / 'state.json').read_text())
        except (OSError, ValueError):
            return {}
    def wait(predicate, label):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            pump()
            s = state()
            if predicate(s):
                return s
            if child.poll() is not None:
                raise AssertionError((label, 'child exited', child.returncode))
        raise AssertionError((label, state()))
    def send(data):
        os.write(master, data)
    def snapshot(name, s):
        (folder / (name + '.txt')).write_text('\n'.join(s['lines']) + '\n')
    try:
        s = wait(lambda s: s.get('view') == 'main' and len(s.get('ts', {}).get('nodes', [])) == 2 and all(n.get('origin_mm') is not None for n in s['ts']['nodes']) and '操作按键' in '\n'.join(s.get('lines', [])), 'main')
        def check_dashboard(s):
            lines = s['lines']
            headings = ('所选反馈', '操作按键', '最近结果', '会话日志')
            locations = [next(i for i, line in enumerate(lines) if line.startswith(f'  [ {h}')) for h in headings]
            assert locations == sorted(set(locations)), locations
            footer = next(i for i, line in enumerate(lines) if line.startswith('选择  上下'))
            assert footer > locations[-1] and lines[footer+1].startswith('安全  空格'), lines
            assert all('|' not in line and not line.lstrip().startswith(('+', '--'))
                       for line in lines[locations[0]:footer+2]), lines
            if cols >= 120 and rows >= 32:
                assert all(not lines[i-1].strip() for i in (*locations, footer)), lines
        check_dashboard(s)
        snapshot('main', s)
        send(b'g')
        wait(lambda s: s.get('group') is True, 'group toggle')
        s = state()
        check_dashboard(s)
        snapshot('events', s)
        # Populate history with genuine group-selection events, without motion.
        for index in range(44):
            expected = index % 2 == 1
            send(b'g')
            wait(lambda s: s.get('group') is expected, 'history group toggle')
        send(b'L')
        s = wait(lambda s: '会话日志 / 历史' in '\n'.join(s.get('lines', [])), 'history')
        snapshot('history', s)
        send(b'\x1b[5~')
        s2 = wait(lambda x: x.get('lines') != s['lines'], 'history page up changes screen')
        snapshot('history_page', s2)
        send(b' ')
        def stopped(x):
            path = x.get('ts_log')
            if not path:
                return False
            try:
                records = [json.loads(line) for line in (Path(path) / 'bench.jsonl').read_text().splitlines()]
            except (OSError, ValueError):
                return False
            return {e.get('result', {}).get('node_id') for e in records
                    if e.get('event') == 'linear_stop'
                    and e.get('result', {}).get('error') == 0} >= {1, 3}
        wait(stopped, 'history STOP reaches both mock nodes')
        send(b'\x1b')
        wait(lambda s: '操作按键' in '\n'.join(s.get('lines', [])), 'history escape')
        send(b'?')
        s = wait(lambda s: '按键帮助' in '\n'.join(s.get('lines', [])), 'help')
        snapshot('help', s)
        send(b'\x1b[6~')
        help_range = re.search(r'行 \d+–(\d+) / (\d+)', s['lines'][-2])
        assert help_range, s['lines'][-2]
        if help_range[1] != help_range[2]:
            s2 = wait(lambda x: x.get('lines') != s['lines'], 'help page down changes screen')
        else:
            time.sleep(.2)
            s2 = state()
            assert all(h in '\n'.join(s2['lines']) for h in ('全局按键', '基础操作', '型号差异', '维护与安全'))
        snapshot('help_page', s2)
        send(b'\x1b')
        wait(lambda s: '操作按键' in '\n'.join(s.get('lines', [])), 'help escape')
        send(b'q')
        deadline = time.monotonic() + 12
        while child.poll() is None and time.monotonic() < deadline:
            pump()
        assert child.wait(timeout=1) == 0
        assert termios.tcgetattr(slave) == original, 'terminal attributes not restored'
    finally:
        (folder / 'terminal.raw').write_bytes(raw)
        if child.poll() is None:
            child.kill(); child.wait()
        os.close(master); os.close(slave)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=False)
    for cols, rows in ((60, 20), (80, 24), (120, 40), (140, 32), (140, 40)):
        run(args.output.resolve(), args.library.resolve(), cols, rows)


if __name__ == '__main__':
    main()
