"""Compact Grid frames: simulated state only, no hardware or terminal IO."""
import os
from pathlib import Path
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from test_layout import fixture as single_fixture
from test_multi_ui import fixture as multi_fixture
from tui import _display_width


class CompactLayoutTests(unittest.TestCase):
    def test_connection_summary_never_overwrites_four_member_rows_at_80_columns(self):
        for state, message in (('connecting','连接中，等待实际反馈'),('ready','设备反馈已连接'),
                               ('failed','USB/CAN通信不可用，设备状态未知')):
            with self.subTest(state=state):
                app,_=multi_fixture(ids={0:[1,2,3,4],1:[1]},size=(80,24))
                app.connection_state,app.connection_message,app.message=state,message,message
                lines=self.frame(app)
                for row,ident in enumerate((1,2,3,4),2):
                    self.assertIn('A / ID%d' % ident,lines[row])
                    self.assertIn('%.2f mm' % ident,lines[row])
                self.assertIn('B / ID1',lines[6])
                self.assertIn(message,lines[-2])

    def frame(self, app):
        with patch.dict(os.environ, {"NO_COLOR": "1"}):
            lines = app.build().to_lines()
            self.assertEqual([_display_width(line) for line in lines], [app.cols] * app.rows)
            self.assertNotRegex(''.join(app.render_frame(None, lines)), r'\x1b\[[0-9;]*m')
        return lines

    def test_main_sizes_and_fixed_sections(self):
        for size in ((120, 36), (80, 24), (60, 20)):
            for kind in ('single', 'multi'):
                with self.subTest(size=size, kind=kind):
                    app = single_fixture(size, 'control') if kind == 'single' else multi_fixture(size=size)[0]
                    app.message = '中文结果测试'
                    app.motion_targets = {(0, 1): dict(relative=True, value=2, speed=1, absolute=3, state='执行已提交')}
                    lines = self.frame(app)
                    if kind == 'single':
                        for row, text in ((5, '数据'), (7, '位置'), (8, '速度'), (10, '参数'), (11, '设速'), (12, '范围'), (13, '目标'), (14, '最近结果'), (15, '中文结果测试')):
                            self.assertIn(text, lines[row])
                        self.assertIn('执行已提交',lines[13])
                    else:
                        text = '\n'.join(lines)
                        self.assertIn('型号 / ID',text)
                        self.assertIn('目标',text)
                        self.assertIn('中文结果测试',lines[-2])
                    self.assertIn('q',lines[-1])
                    self.assertIn('空格',lines[-1])
                    app.view = 'review_wait'
                    waiting = self.frame(app)
                    self.assertNotIn('热键直接提交',waiting[-1])
                    self.assertIn('中文结果测试', '\n'.join(waiting))

    def test_scope_and_lists(self):
        for size in ((120, 36), (80, 24)):
            app, _ = multi_fixture(ids={0: [1, 2, 3, 4], 1: [1]}, size=size)
            text = "\n".join(self.frame(app))
            self.assertIn('单台',text)
            for ident in range(1,5):
                self.assertIn('A / ID%d' % ident,text)
            self.assertIn('B / ID1',text)
            app.group_mode=True
            text='\n'.join(self.frame(app))
            self.assertIn('组选A ID1,2,3,4',text)
            self.assertIn('手动清错',text)
            self.assertIn('使能',text)
            self.assertEqual(sum('*' in line for line in self.frame(app)),4)
            single=single_fixture(size,'control')
            self.assertIn('A ID1 新 使能 0.00','\n'.join(self.frame(single)))

    def test_motion_edit_preview_and_action_text(self):
        from lift_bench.abi import REVIEW_REL, REVIEW_ABS
        for kind in ('single', 'multi'):
            app = single_fixture((60, 20), 'control') if kind == 'single' else multi_fixture(size=(60, 20))[0]
            if kind == 'single':
                app.view, app.edit_action, app.editor = 'edit', REVIEW_REL, '2'
                state = app.snaps[0]
            else:
                app.view, app.edit_kind, app.edit_key, app.editor = 'edit', 'r', app.selected_key, '2'
                state = app.members[app.selected_key].state
            state.position = 5
            text = "\n".join(self.frame(app))
            self.assertIn('Enter 执行本台' if kind == 'single' else 'Enter执行本台', text)
            self.assertIn('相对输入 2 mm / 预计绝对目标 7 mm', text)
            if kind == 'multi':
                app.group_mode = True
                text = "\n".join(self.frame(app))
                self.assertIn('Enter执行整组同一目标', text)
                app.edit_kind = 'p'
                app.group_mode = False
            else:
                app.edit_action = REVIEW_ABS
            text = "\n".join(self.frame(app))
            self.assertIn('绝对目标 2 mm', text)
            for raw, fresh in (('nan', 1), ('2', 0)):
                app.editor, state.fresh = raw, fresh
                text = "\n".join(self.frame(app))
                self.assertNotIn('预计绝对目标', text)
                self.assertNotIn('绝对目标 2 mm', text)
            state.fresh = 1
            if kind == 'single':
                app.edit_action = 'speed'
            else:
                app.edit_kind = 's'
            self.assertIn('Enter 保存' if kind == 'single' else 'Enter提交', "\n".join(self.frame(app)))

    def test_unknown_and_diagnostics(self):
        for kind in ('single', 'multi'):
            app = single_fixture((80, 24), 'control', axis=1) if kind == 'single' else multi_fixture(size=(80, 24))[0]
            if kind == 'multi':
                app.model = 1
                state = app.members[app.selected_key].state
                d = app.members[app.selected_key].diagnostics
                d.special_command, d.special_phase = 1, 4
            else:
                state = app.snaps[1]
                d = app.diagnostics[1] = SimpleNamespace(applicable=1, special_reply_policy=1, special_command=1, special_phase=4, capture_disable_phase=4, special_observation_source=0, special_observation_count=0, special_observation_msgid=0)
            state.online = state.fresh = 0
            state.error = 2004
            lines = self.frame(app)
            self.assertIn('未知', '\n'.join(lines))
            self.assertNotIn('已停止', '\n'.join(lines))
            if kind == 'single':
                self.assertIn('2004', lines[9])
            else:
                self.assertIn('尚无设备反馈 / 状态未知（2004）','\n'.join(lines))
                self.assertNotIn('USB/CAN通信不可用','\n'.join(lines))
            app.view = 'diagnostics'
            lines = self.frame(app)
            self.assertIn('2004', '\n'.join(lines))
            self.assertIn('未知', '\n'.join(lines))

    def test_edit_and_confirmation_context(self):
        for kind in ('single', 'multi'):
            app = single_fixture((60, 20), 'control') if kind == 'single' else multi_fixture(size=(60, 20))[0]
            if kind == 'single':
                app.view, app.edit_action, app.editor = 'edit', 'speed', '1'
            else:
                app.view, app.edit_kind, app.edit_key, app.editor = 'edit', 's', app.selected_key, '1'
            text = '\n'.join(self.frame(app))
            for word in ('ID1', 'mm/s', '范围', '设速'):
                self.assertIn(word, text)
            if kind == 'single':
                app.view, app.confirm_action, app.confirm_axis, app.confirm_stage = 'confirm', 3, 0, 2
            else:
                app.view, app.confirm_action, app.confirm_key, app.confirm_stage = 'confirm', 3, app.selected_key, 2
            text = '\n'.join(self.frame(app))
            self.assertIn('ID1', text)
            self.assertIn('热键直接提交', text)
            for word in ('mm/s', '范围', '设速'):
                self.assertIn(word, text)
            self.assertNotIn('阶段', text)
            self.assertNotIn('Enter查看最终', text)

    def test_log_failure_visible_on_main_and_confirmation(self):
        for kind in ('single', 'multi'):
            app = single_fixture((60, 20), 'control') if kind == 'single' else multi_fixture(size=(60, 20))[0]
            app.log_error = '日志写入失败 测试'
            for view in ('main', 'confirm'):
                app.view = view
                if kind == 'single':
                    app.confirm_action, app.confirm_axis, app.confirm_stage = 3, 0, 2
                else:
                    app.confirm_action, app.confirm_key, app.confirm_stage = 3, app.selected_key, 2
                lines = self.frame(app)
                self.assertIn('日志写入失败', lines[-2] if kind == 'multi' and view == 'main' else lines[-3])
                self.assertIn('空格', lines[-1])
                if view == 'confirm':
                    self.assertIn('热键直接提交', lines[-2])

    def test_shared_failure_short_and_full_diagnostics(self):
        app = single_fixture((60, 20), 'control')
        for state in app.snaps:
            state.online = state.fresh = 0
            state.alarm = 1
            state.review_ready = 0
            state.error = 2004
        app.fault_statuses = app.backend.fault_statuses
        for f in app.fault_statuses: f.transport_quarantined=1
        text = "\n".join(self.frame(app))
        for fragment in ('双轴通信失败', '停止未确认', '硬件急停或断电'):
            self.assertIn(fragment, text)
        app.view = 'diagnostics'
        text = "\n".join(self.frame(app))
        self.assertIn('同一 USB 设备通信失效', text)
        self.assertIn('两轴结果未知', text)

    def test_floor_keeps_stop_and_quit(self):
        for size in ((59, 20), (60, 19), (39, 10)):
            for kind in ('single', 'multi'):
                app = single_fixture(size, 'control') if kind == 'single' else multi_fixture(size=size)[0]
                text = '\n'.join(self.frame(app))
                self.assertIn('空格', text)
                self.assertIn('q', text)


if __name__ == '__main__':
    unittest.main()
