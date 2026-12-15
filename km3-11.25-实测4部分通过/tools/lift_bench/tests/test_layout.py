"""真实 Grid 分区与安全信息检查；不访问传输或设备。"""
import json
import os
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import DEFAULTS, DISABLE, ENABLE_WITH_CAPTURE
from lift_bench.app import BenchApp
from lift_bench.render_views import action_rows, help_rows
from test_app import FakeBackend
from tui import _display_width, render

SIZES = ((80, 24), (60, 20), (120, 36), (100, 30))


def fixture(size, state="complete", axis=0):
    cols, rows = size
    backend = FakeBackend()
    app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: backend,
                   discovery_factory=lambda: None, mock=True, cols=cols, rows=rows)
    app.axis, app.view = axis, "discovery"
    if state == "control":
        app.backend, app.snaps, app.view = backend, backend.snapshots, "main"
        app.motions = [backend.motion_state(i) for i in (0, 1)]
        app.message = "控制会话已打开；选电机查看实时反馈，e 使能"
        return app
    app.discovery_state = {"complete": "results", "error": "error", "loading": "loading"}.get(state, "scanning")
    if state == "loading":
        app.task_kind = "discovery"
        return app
    phase = {"scanning": 1, "needs_confirmation": 1, "complete": 3, "error": 5}[state]
    app.discovery_snap = SimpleNamespace(phase=phase, error=2004 if phase == 5 else 0,
        resources_closed=int(phase in (3, 5)), a_complete=int(phase != 1), b_complete=int(phase in (3, 5)),
        active_node_a=17 if phase == 1 else 0, elapsed_ms=820, probe_sent=int(state == "needs_confirmation"))
    if phase in (1, 2):
        app.discovery = object()
    app.candidates = [[(1, "SDO 1000:00 / Profile402")], [] if state == "needs_confirmation" else [(1, "状态观察 MSGID0 / 非失能确认")]]
    app.selected_ids = [1, None if state == "needs_confirmation" else 1]
    app.candidate_cursor = [1, None if state == "needs_confirmation" else 1]
    app.message = "发现失败，错误码 2004；资源已关闭，R 重新发现" if phase == 5 else "发现状态已更新"
    return app


class LayoutTests(unittest.TestCase):
    def test_special_unknown_remains_visible_with_ordinary_confirmed(self):
        from lift_bench.render_views import detail
        for size in SIZES:
            app = fixture(size, "control", axis=1)
            app.diagnostics[1] = SimpleNamespace(applicable=1, special_reply_policy=1,
                phase=2, special_command=1, special_phase=4, capture_disable_phase=4,
                special_observation_source=3, special_observation_msgid=0,
                special_observation_count=2)
            app.view = "diagnostics"
            _, frame = self.frame(app)
            app.page_scroll = 8
            _, rest = self.frame(app)
            frame += "\n"+rest
            self.assertIn("状态观测 | FC 命令结果未知", frame)
            self.assertIn("采集FD未知 | 最近特殊观测 特殊回包 MID0x0000", frame)
            self.assertNotIn("ACK", frame)
            self.assertIn("命令结果未知", "\n".join(detail(app)))
            app.axis = 0
            _, frame = self.frame(app)
            self.assertNotIn("状态观测", frame)
            self.assertNotIn("特殊回包", "\n".join(detail(app)))

    def frame(self, app):
        with patch.dict(os.environ, {"NO_COLOR": "1"}):
            lines = app.build().to_lines()
            self.assertEqual([_display_width(row) for row in lines], [app.cols]*app.rows)
            payload = "".join(app.render_frame(None, lines))
        self.assertNotRegex(payload, r"\x1b\[[0-9;]*m")
        self.assertEqual(render(lines, lines), [])
        text = "\n".join(lines)
        self.assertEqual(text.count("空格 全部停止"), 1)
        self.assertEqual(text.count("q 安全退出"), 1)
        self.assertNotIn("native", text)
        return lines, text

    def test_discovery_state_actions_and_partition_at_all_sizes(self):
        for size in SIZES:
            for state in ("loading", "scanning", "needs_confirmation", "complete", "error"):
                with self.subTest(size=size, state=state):
                    app = fixture(size, state)
                    lines, frame = self.frame(app)
                    # Titles, evidence, next step and footer occupy distinct regions.
                    a = next(y for y, line in enumerate(lines) if "A CANopen" in line)
                    b = next(y for y, line in enumerate(lines) if "B P65协议兼容关节" in line)
                    next_step = next(y for y, line in enumerate(lines) if "下一步" in line)
                    self.assertEqual(a, b) if size[0] >= 96 else self.assertLess(a, b)
                    self.assertGreater(next_step, max(a, b)+2)
                    self.assertLess(next_step, app.rows-4)
                    self.assertIn("? 帮助", lines[-2])
                    self.assertNotRegex(frame, r"扫描(?:到)? ID0\b")
                    if state in ("complete", "error", "scanning"):
                        self.assertIn("来源 SDO 1000:00 / Profile402", frame)
                        self.assertIn("状态观察 MSGID0 / 非失能确认", frame)
                    if state == "needs_confirmation":
                        self.assertIn("一次失能已请求", frame)
                        self.assertNotIn("d 承托确认", frame)
                    elif state == "error":
                        self.assertIn("错误码 2004", frame)
                        self.assertIn("R 重新发现", lines[-2])
                        self.assertNotIn("Enter", lines[-2])
                        self.assertIn("不能打开控制", frame)
                    elif state == "complete":
                        self.assertIn("扫描结束", frame)
                        self.assertIn("Enter 打开控制", lines[-2])
                    elif state == "scanning":
                        self.assertIn("正在扫描 ID17", frame)
                    else:
                        self.assertIn("正在打开发现通道", frame)

    def test_cursor_source_is_visible_among_multiple_candidates(self):
        for size in SIZES:
            app = fixture(size)
            app.candidates[0] = [(i, "SDO 1000:00 / Profile402") for i in range(1, 12)]
            app.candidate_cursor[0], app.selected_ids[0] = 9, None
            _, frame = self.frame(app)
            self.assertIn("> ID9  待选择", frame)
            self.assertIn("来源 SDO 1000:00 / Profile402", frame)
            self.assertIn("候选共 11 个", frame)

    def test_confirmation_danger_text_and_stages_survive_floor(self):
        for size in SIZES:
            for action in (ENABLE_WITH_CAPTURE, DISABLE):
                for stage in (1, 2):
                    with self.subTest(size=size, action=action, stage=stage):
                        app = fixture(size, "needs_confirmation", axis=1)
                        app.view, app.confirm_action, app.confirm_stage = "confirm", action, stage
                        lines, frame = self.frame(app)
                        self.assertIn("负载", frame)
                        self.assertIn("热键直接提交", frame)
                        self.assertNotIn("Enter 查看最终确认", frame)
                        self.assertIn("热键直接提交", lines[-2])
                        if action == ENABLE_WITH_CAPTURE:
                            self.assertIn("线圈会断开", frame)
                            self.assertIn("采集失败不使能、不自动重试", frame)

    def test_control_data_actions_and_error_remain_separate(self):
        for size in SIZES:
            app = fixture(size, "control")
            lines, frame = self.frame(app)
            data = next(y for y, line in enumerate(lines) if "数据" in line)
            actions = next(y for y, line in enumerate(lines) if "参数" in line)
            position = next(y for y, line in enumerate(lines) if "位置  " in line)
            self.assertLess(data, position)
            self.assertLess(position, actions)
            for key in ("f/b 点动", "r/p 目标", "e 使能", "? 帮助"):
                self.assertIn(key, frame)
            self.assertIn("0.0000 mm", frame)
            self.assertIn("g 参数", "\n".join(help_rows(app)))
            for snap in app.snaps:
                snap.online = snap.fresh = 0
                snap.alarm, snap.error = 1, 2004
            app.fault_statuses = app.backend.fault_statuses
            for f in app.fault_statuses: f.transport_quarantined=1
            _, frame = self.frame(app)
            self.assertIn("停止未确认", frame)
            self.assertIn("硬件急停或断电", "".join(row.strip() for row in frame.splitlines()))

    def test_periodic_hold_is_not_user_host_busy(self):
        from lift_bench.render_views import detail, _control_data
        app = fixture((120, 36), "control", axis=1)
        motion = app.motions[1]
        motion.host_action_active = 1
        motion.stationary_observed = 1
        for active in (1, 0, 1):
            motion.host_action_active = active
            body = "\n".join(detail(app) + _control_data(app))
            self.assertNotIn("主机忙", body)
            self.assertNotIn("轴线程处理请求", body)
            self.assertIn("位置稳定", body)
        app.snaps[1].busy = 1
        body = "\n".join(detail(app) + _control_data(app))
        self.assertIn("主机忙", body)
        self.assertIn("轴线程处理请求", body)
        app.snaps[1].busy = 0
        motion.trajectory_active = 1
        self.assertIn("轨迹在途", "\n".join(detail(app) + _control_data(app)))
        app.axis = 0
        app.motions[0].host_action_active = 1
        self.assertIn("轴线程处理请求", "\n".join(detail(app)))

    def test_invalid_input_feedback_is_visible(self):
        app = fixture((60, 20), "control")
        app.dispatch_key("r", ord("r"))
        app.editor = "无效"
        app.dispatch_key("enter", 10)
        self.assertEqual(app.view, "edit")
        _, frame = self.frame(app)
        self.assertIn("请输入有效有限数值", frame)
        self.assertIn("Enter 执行本台", frame)

    def test_shared_failure_visible_on_every_page_without_hiding_confirmation(self):
        for size in SIZES:
            for view in ("main", "edit", "confirm", "mechanical", "review", "review_wait", "help", "settings"):
                with self.subTest(size=size, view=view):
                    app = fixture(size, "control", axis=1)
                    app.view, app.edit_action = view, "speed"
                    app.confirm_action, app.confirm_stage = ENABLE_WITH_CAPTURE, 2
                    for snap in app.snaps:
                        snap.online = snap.fresh = 0
                        snap.alarm, snap.error = 1, 2004
                    app.fault_statuses = app.backend.fault_statuses
                    for f in app.fault_statuses: f.transport_quarantined=1
                    _, frame = self.frame(app)
                    linear = "".join(row.strip() for row in frame.splitlines())
                    for fact in ("停止未确认", "硬件急停或断电"):
                        self.assertIn(fact, linear)
                    if view in ("confirm", "mechanical"):
                        for fact in ("一次 FD", "无制动", "负载可能下落", "不自动重试", "热键直接提交"):
                            self.assertIn(fact, frame)

    def test_linear_confirmation_retains_context_keys(self):
        app = fixture((60, 20), "needs_confirmation", axis=1)
        for stage in (1, 2):
            app.view, app.confirm_action, app.confirm_stage = "confirm", ENABLE_WITH_CAPTURE, stage
            text = "\n".join(action_rows(app))
            self.assertIn("热键直接提交", text)
            for instruction in ("Esc 返回", "空格 全部停止", "q 安全退出"):
                self.assertIn(instruction, text)
            self.assertNotIn("Enter", "\n".join(action_rows(app, include_controls=False)))

    def test_moving_axis_execution_is_not_idle(self):
        app = fixture((60, 20), "control")
        app.snaps[0].moving = 1
        app.motions = [app.backend.motion_state(i) for i in (0, 1)]
        _, frame = self.frame(app)
        self.assertIn("有速度反馈", frame)
        app.snaps[0].busy = 1
        app.view = "diagnostics"
        _, frame = self.frame(app)
        self.assertIn("轴线程处理请求", frame)

    def test_a_motion_observation_ignores_inapplicable_p65_cache(self):
        from lift_bench.render_views import detail
        for size in SIZES:
            app = fixture(size, "control", axis=0)
            app.snaps[0].moving, app.snaps[0].velocity = 1, 12.3
            app.motions[0].applicable = 0
            app.motions[0].feedback_motion = 0
            _, frame = self.frame(app)
            for text in (frame, "\n".join(detail(app))):
                self.assertIn("有速度反馈", text)
                self.assertIn("12.3000", text)
                self.assertNotIn("观测状态未知", text)
            self.assertIn("运动/轨迹反馈", "\n".join(detail(app)))

    def test_cjk_untrusted_sources_and_ascii_structure(self):
        app = fixture((60, 20))
        app.candidates[1] = [(1, "状态观察 MSGID0 / 非失能确认\x1b中文e\u0301🙂")]
        lines, _ = self.frame(app)
        self.assertFalse(any(any(ch in "┌┐└┘─│" for ch in row) for row in lines))

    def test_write_real_grid_evidence_when_requested(self):
        directory = os.environ.get("KM3_LIFT_LAYOUT_EVIDENCE")
        if not directory:
            return
        target = Path(directory)
        target.mkdir(parents=True, exist_ok=True)
        manifest = []
        for size in SIZES:
            for state in ("loading", "scanning", "needs_confirmation", "complete", "error", "control"):
                app = fixture(size, state)
                lines, _ = self.frame(app)
                name = "%s-%dx%d.txt" % (state, *size)
                (target/name).write_text("\n".join(lines)+"\n")
                manifest.append(dict(file=name, cols=app.cols, rows=app.rows, mode="NO_COLOR / ASCII separators / actual Grid text"))
        for name, failure in (("confirmation-60x20", False), ("confirmation-failure-60x20", True), ("invalid-input-60x20", False)):
            app = fixture((60, 20), "control", axis=1)
            if name.startswith("confirmation"):
                app.view, app.confirm_action, app.confirm_stage = "confirm", ENABLE_WITH_CAPTURE, 2
                app.message = "第二次确认：热键直接提交，Esc 取消"
            else:
                app.view, app.edit_action, app.editor = "edit", "speed", "无效"
                app.message = "请输入有效有限数值"
            if failure:
                for snap in app.snaps:
                    snap.online = snap.fresh = 0
                    snap.alarm, snap.error = 1, 2004
            lines, _ = self.frame(app)
            (target/(name+".txt")).write_text("\n".join(lines)+"\n")
            manifest.append(dict(file=name+".txt", cols=60, rows=20, mode="NO_COLOR / ASCII separators / actual Grid text"))
        (target/"frames.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2)+"\n")


if __name__ == "__main__":
    unittest.main()
