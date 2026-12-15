"""Select lift models on the terminal before any hardware discovery."""
from __future__ import annotations

from contextlib import contextmanager
import os
import sys

from hwtui.tui import Grid, TuiApp, curses
from .models import MODELS

_TRANSPORT = {'a': 'LYS FD2 USB', 'b': 'LYS FD2 USB', 'ts5009': 'SocketCAN can1'}
_MIN_ROWS = 8
_MIN_COLS = 34


class StartupPicker(TuiApp):
    def __init__(self):
        super().__init__()
        self.cursor = 0
        self.selected = set()
        self.result = None
        self.notice = ''

    def _fits(self):
        return self.rows >= _MIN_ROWS and self.cols >= _MIN_COLS

    def build(self):
        grid = Grid(self.rows, self.cols)
        grid.put(0, 0, '机身抬降台架 / 选择型号')
        if not self._fits():
            grid.put(1, 0, '请放大终端（Esc/q 退出）')
            return grid
        grid.put(1, 0, self.notice or '可多选；确认后才查找设备。')
        for i, model in enumerate(MODELS):
            focus = '>' if i == self.cursor else ' '
            check = 'x' if model.token in self.selected else ' '
            grid.put(3 + i, 0, f'{focus} [{check}] {model.label:<9} {_TRANSPORT[model.token]}')
        grid.put(6, 0, '上下移动  空格勾选')
        grid.put(7, 0, 'Enter 确认  Esc/q 退出')
        return grid

    def on_key(self, name, key):
        if key == 3 or name in ('esc', 'q'):
            return True
        if not self._fits():
            return False
        if name in ('up', 'down'):
            self.cursor = (self.cursor + (-1 if name == 'up' else 1)) % len(MODELS)
        elif name == ' ':
            token = MODELS[self.cursor].token
            self.selected.symmetric_difference_update((token,))
            self.notice = ''
        elif name == 'enter':
            if self.selected:
                self.result = ','.join(m.token for m in MODELS if m.token in self.selected)
                return True
            self.notice = '请先勾选至少一个型号'
        return False


@contextmanager
def _screen_io():
    # ncurses and hwtui both draw to fd 1. Keep a duplicate of the CSV pipe
    # separately so no terminal output can enter the shell's command capture.
    tty_fd = None if os.isatty(3) else os.open('/dev/tty', os.O_RDWR)
    screen_fd = 3 if tty_fd is None else tty_fd
    try:
        with os.fdopen(os.dup(0), 'rb') as input_fd, os.fdopen(os.dup(1), 'wb') as output_fd:
            try:
                if not os.isatty(0):
                    os.dup2(screen_fd, 0)
                os.dup2(screen_fd, 1)
                yield
            finally:
                os.dup2(input_fd.fileno(), 0)
                os.dup2(output_fd.fileno(), 1)
    finally:
        if tty_fd is not None:
            os.close(tty_fd)


def main():
    if curses is None or os.environ.get('TERM', '') in ('', 'dumb'):
        print('无法打开型号选择：需要支持终端界面的交互终端。', file=sys.stderr)
        return 2
    try:
        with _screen_io():
            curses.set_escdelay(150)
            picker = StartupPicker()
            picker.run()
    except KeyboardInterrupt:
        return 1
    except (OSError, curses.error) as error:
        print(f'无法打开型号选择：{error}', file=sys.stderr)
        return 2
    if picker.result is None:
        return 1
    print(picker.result, flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
