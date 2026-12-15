"""机械设零与速度状态机；Fake/真实Grid证据均不代表实机验收。"""
import json
import math
import os
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import DEFAULTS, MECHANICAL_ZERO, MECHANICAL_ZERO_WITH_CAPTURE, REVIEW_ABS, EXECUTE, STOP, ZERO
from lift_bench.app import BenchApp
from lift_bench.render_views import action_rows, detail, settings_rows, help_rows
from test_app import FakeBackend
import test_layout
from test_layout import SIZES, fixture


class SettingsTests(unittest.TestCase):
    def setUp(self):
        self.backend = FakeBackend()
        self.app = BenchApp(dict(DEFAULTS), lambda: self.backend, mock=True, cols=60, rows=20)
        self.key("enter")
        self.app.poll()

    def key(self, name):
        return self.app.dispatch_key(name, 10 if name == "enter" else 9 if name == "tab" else 27 if name == "esc" else ord(name))

    def speed(self, value):
        self.key("s")
        self.app.editor = str(value)
        self.key("enter")

    def mechanical(self):
        self.key("m")
        self.key("enter")
        self.key("y")

    def test_trajectory_limit_and_measured_speed_policy_are_explicit(self):
        self.app.axis = 1
        for text in ("\n".join(settings_rows(self.app)), "\n".join(help_rows(self.app))):
            self.assertIn("无原生限速或内部profile证明", text)
            self.assertIn("无原生限速", text)
        self.assertNotIn("轨迹速度上限", "\n".join(settings_rows(self.app)))
        self.speed(math.degrees(DEFAULTS["max_speed_rad_s"])+0.01)
        self.assertIn("不提供限速", self.app.message)
        self.assertEqual(self.backend.requests, [])

    def test_speed_invalid_finite_positive_and_b_limit(self):
        for axis, values in ((0, ("", "abc", "nan", "inf", "-inf", 0, -1)),
                             (1, ("nan", 0, -2, math.degrees(DEFAULTS["max_speed_rad_s"])+0.01))):
            for value in values:
                with self.subTest(axis=axis, value=value):
                    self.app.axis = axis
                    before = self.app.speed[:]
                    self.speed(value)
                    self.assertEqual(self.app.view, "edit")
                    self.assertEqual(self.app.speed, before)
                    self.assertEqual(self.backend.invalidations, [])
                    self.assertEqual(self.backend.requests, [])

    def test_speed_success_is_native_barrier_before_local_change_and_preserves_motion(self):
        self.app.dual_mode = self.app.pending_review = True
        self.app.view = "review_wait"
        for snap in self.backend.snapshots:
            snap.review_ready = snap.moving = 1
        original = self.backend.invalidate_review
        def invalidate(axis):
            self.assertEqual(self.app.speed[0], 1)
            self.assertTrue(self.app.pending_review)
            return original(axis)
        self.backend.invalidate_review = invalidate
        self.speed(24)
        self.assertEqual(self.backend.invalidations, [2])
        self.assertEqual(self.app.speed[0], 24)
        self.assertFalse(self.app.dual_mode)
        self.assertFalse(self.app.pending_review)
        self.assertEqual(self.app.view, "main")
        self.assertEqual([s.review_ready for s in self.app.snaps], [0, 0])
        self.assertTrue(all(s.moving for s in self.app.snaps))
        self.assertEqual(self.backend.stops, 0)
        self.assertEqual(self.backend.requests, [])
        self.key("enter")
        self.app.poll()
        self.assertEqual(self.backend.boths, 0)
        self.assertEqual(self.backend.requests, [])

    def test_speed_failure_keeps_value_and_reports_real_code(self):
        self.backend.invalidate_code = 2001
        self.app.dual_mode = True
        self.speed(20)
        self.assertEqual(self.app.speed[0], 1)
        self.assertTrue(self.app.dual_mode)
        self.assertEqual(self.app.view, "edit")
        self.assertIn("错误码 2001", self.app.message)

    def test_background_review_cannot_steal_speed_editor_or_reopen_after_commit(self):
        self.app.pending_review = True
        self.app.view = "review_wait"
        self.key("s")
        self.backend.snapshots[0].review_ready = 1
        self.app.poll()
        self.assertEqual(self.app.view, "edit")
        self.app.editor = "20"
        self.key("enter")
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertFalse(self.app.pending_review)

    def test_speed_cancel_stop_and_exit_do_not_apply(self):
        self.key("s")
        self.app.editor = "20"
        self.key("esc")
        self.assertEqual(self.app.speed[0], 1)
        self.assertEqual(self.backend.invalidations, [])
        self.key("s")
        self.app.editor = "20"
        self.key(" ")
        self.assertEqual(self.backend.stops, 1)
        self.assertEqual(self.app.speed[0], 1)
        self.key("q")
        self.speed(21)
        self.assertEqual(self.app.speed[0], 1)
        self.assertEqual(self.backend.invalidations, [])

    def test_review_displays_frozen_native_speed_beside_current_setting(self):
        for axis in (0, 1):
            self.app.axis, self.app.view = axis, "review"
            self.app.speed[axis] = 4
            snap = self.app.snaps[axis]
            snap.review_ready, snap.review_input_speed, snap.review_speed = 1, 0.8, 0.8
            rows = "\n".join(action_rows(self.app))
            if axis:
                self.assertIn('原生位置 / 不提供限速', rows)
                self.assertNotIn('冻结速度', rows)
                self.assertNotIn('预计', rows)
            else:
                self.assertIn('设速 4', rows)
                self.assertIn('冻结速度 0.8 mm/s', rows)
            if axis:
                self.assertIn("角度目标", rows)
                self.assertNotIn("位移", rows)
                self.assertNotIn("mm", rows)

    def test_a_mechanical_uses_two_independent_enters_and_waits_for_completion(self):
        self.key("m")
        self.assertEqual(self.app.view, "main")
        self.assertEqual(self.backend.requests[-1], (0, MECHANICAL_ZERO, 0, 1, 2))
        self.assertEqual(self.backend.invalidations, [2])
        self.assertIn("已入队", self.app.mechanical_result[0])
        self.app.poll()
        self.assertNotIn("已读回", self.app.message)
        snap = self.backend.snapshots[0]
        snap.commands_completed += 1
        self.backend.action_results[0][MECHANICAL_ZERO] = (1, 0)
        snap.fresh = 0
        self.app.poll()
        self.assertIn("机械原点已确认", self.app.message)
        self.assertIn("当前反馈过期/未知", self.app.message)
        self.assertIsNone(self.app.mechanical_pending[0])
        snap.fresh = 1
        self.app.poll()
        self.assertNotIn("已读回", self.app.message)
        snap.enabled = 0
        self.app.poll()
        self.assertEqual(self.app.message, "机械原点已确认；当前位移0 mm；掉电保持待验证；当前反馈新鲜，当前失能")

    def test_mechanical_failure_code_busy_and_stop_never_claim_success(self):
        for code in (1001, 2004, 2005):
            with self.subTest(code=code):
                self.setUp()
                self.mechanical()
                snap = self.backend.snapshots[0]
                snap.commands_completed += 1
                snap.error, snap.busy = code, 1
                self.backend.action_results[0][MECHANICAL_ZERO] = (1, code)
                self.app.poll()
                self.assertIn("已入队", self.app.mechanical_result[0])
                snap.busy = 0
                self.app.poll()
                self.assertIn("失败，错误码 %d" % code, self.app.message)
                self.assertNotIn("已读回", self.app.message)
        for key in (" ", "x", "q"):
            self.setUp()
            self.mechanical()
            self.key(key)
            snap = self.backend.snapshots[0]
            snap.commands_completed += 1
            snap.enabled, snap.error = 0, 0
            self.app.poll()
            self.assertIsNone(self.app.mechanical_pending[0])
            self.assertNotIn("已读回", self.app.message)
            self.assertIn("结果未知", self.app.mechanical_result[0])

    def test_mechanical_pending_rejects_other_requests_and_admission_failure_is_not_success(self):
        self.mechanical()
        before = len(self.backend.requests)
        for key in ("s", "e", "f", "r", "p", "z", "d", "m", "!", "v", "u", "c"):
            self.key(key)
        self.assertEqual(len(self.backend.requests), before)
        self.assertEqual(self.backend.invalidations, [2])
        self.setUp()
        self.backend.request = lambda *args: 2002
        self.mechanical()
        self.assertIsNone(self.app.mechanical_pending[0])
        self.assertIn("错误码 2002", self.app.message)

    def test_unrelated_completion_and_stop_error_overwrite_do_not_attribute_success(self):
        self.backend.action_results[0][MECHANICAL_ZERO] = (9, 0)
        self.mechanical()
        self.assertEqual(self.app.mechanical_pending[0], 9)
        snap = self.backend.snapshots[0]
        snap.enabled, snap.position, snap.error = 0, 0, 0
        snap.commands_completed += 4  # An automatic stop, not this action.
        self.app.poll()
        self.assertIsNotNone(self.app.mechanical_pending[0])
        self.assertNotIn("已读回", self.app.message)
        self.backend.action_results[0][MECHANICAL_ZERO] = (10, 2005)
        self.app.poll()
        self.assertIn("失败，错误码 2005", self.app.message)
        self.assertNotIn("已读回", self.app.message)

    def test_session_zero_remains_distinct_and_p65_107_does_not_generate_zero_target(self):
        self.key("z")
        self.assertEqual(self.backend.requests[-1][1], ZERO)
        self.app.axis = 1
        self.app.snaps[1].position = 107
        self.mechanical()
        self.assertEqual(self.backend.requests[-1][1], MECHANICAL_ZERO_WITH_CAPTURE)
        self.assertFalse(any(row[1] in (REVIEW_ABS, EXECUTE) for row in self.backend.requests))


class SettingsLayoutTests(unittest.TestCase):
    frame = test_layout.LayoutTests.frame
    def test_main_speed_and_zero_actions_visible_for_both_axes_at_all_sizes(self):
        for size in SIZES:
            for axis in (0, 1):
                with self.subTest(size=size, axis=axis):
                    app = fixture(size, "control", axis=axis)
                    _, frame = self.frame(app)
                    for text in (("原生位置", "m 机械零", "步长", "Kp/Kd 缓存未知") if axis else ("s 速度", "m 机械零", "步长", "设速")):
                        self.assertIn(text, frame)
                    self.assertIn("r/p 目标", frame)
                    self.assertIn("z 会话软件零点", "\n".join(help_rows(app)))
                    if axis:
                        self.assertIn("度", frame)
                        self.assertIn("度/s", frame)
                        self.assertNotIn("位移", frame)
                        self.assertNotIn("mm/s", "\n".join(line for line in frame.splitlines() if "设速" in line))
                    else:
                        self.assertIn("mm/s", frame)
                        self.assertIn("设速 1 mm/s", frame)
                        self.assertNotIn("rpm", frame)

    def test_mechanical_full_danger_body_at_floor_even_with_shared_failure(self):
        for size in SIZES:
            for axis in (0, 1):
                for failure in (False, True):
                    for stage in (1, 2):
                        app = fixture(size, "control", axis=axis)
                        app.view, app.confirm_action, app.confirm_stage = "mechanical", MECHANICAL_ZERO, stage
                        app.message = "第一次确认：Enter 查看最终确认，Esc 取消"
                        if failure:
                            app.fault_statuses = app.backend.fault_statuses
                            for f in app.fault_statuses: f.transport_quarantined=1
                            for snap in app.snaps:
                                snap.online = snap.fresh = 0
                                snap.alarm, snap.error = 1, 2004
                        _, frame = self.frame(app)
                        linear = "".join(line.strip() for line in frame.splitlines())
                        for text in ("旧审阅失效", "断电复验", "热键直接提交"):
                            self.assertIn(text, linear)
                        self.assertNotIn("请确认负载", linear)
                        for text in (("将当前位置设为机械原点", "切换模式并短暂使能", "完成后失能") if not axis else
                                     ("机械角度零位 EF", "不执行目标角度0", "不表示已保存")):
                            self.assertIn(text, linear)

    def test_mechanical_pending_success_failure_and_ef_receipts_survive_floor(self):
        messages = ("机械设零已入队；等待轴线程与零点读回",
                    "当前机械零点已读回；掉电保持待验证",
                    "机械设零失败，错误码 2005；结果未知，不自动重试",
                    "EF 命令已提交；等待新鲜零位反馈，掉电保持待验证")
        for axis in (0, 1):
            for message in messages:
                app = fixture((60, 20), "control", axis=axis)
                app.message = message
                _, frame = self.frame(app)
                self.assertIn(message, "".join(row.strip() for row in frame.splitlines()))

    def test_write_settings_grid_evidence_when_requested(self):
        directory = os.environ.get("KM3_LIFT_LAYOUT_EVIDENCE")
        if not directory:
            return
        target = Path(directory)
        target.mkdir(parents=True, exist_ok=True)
        manifest = []
        for size in SIZES:
            for axis in (0, 1):
                for state in ("main", "speed", "review", "mechanical1", "mechanical2", "mechanical-failure", "mechanical-result", "mechanical-pending", "mechanical-error"):
                    app = fixture(size, "control", axis=axis)
                    if axis:
                        app.snaps[axis].position = 107
                    if state == "speed":
                        app.view, app.edit_action, app.editor = "edit", "speed", "2"
                        app.message = "输入新速度；Enter 提交，Esc 取消"
                    elif state == "review":
                        app.view = "review"
                        app.snaps[axis].review_ready = 1
                    elif state in ("mechanical1", "mechanical2", "mechanical-failure"):
                        app.view, app.confirm_action = "mechanical", MECHANICAL_ZERO
                        app.confirm_stage = 1 if state == "mechanical1" else 2
                        app.message = "第二次确认：热键直接提交，Esc 取消"
                        if state.endswith("failure"):
                            for snap in app.snaps:
                                snap.online = snap.fresh = 0
                                snap.alarm, snap.error = 1, 2004
                    elif state == "mechanical-result":
                        app.snaps[axis].enabled = 0
                        if not axis:
                            app.snaps[axis].position = 0
                        app.message = "当前机械零点已读回；掉电保持待验证" if not axis else "EF 命令已提交；等待新鲜零位反馈，掉电保持待验证"
                    elif state == "mechanical-pending":
                        app.snaps[axis].busy = 1
                        app.message = "机械设零已入队；等待轴线程与零点读回"
                    elif state == "mechanical-error":
                        app.message = "机械设零失败，错误码 2005；结果未知，不自动重试"
                    lines, _ = self.frame(app)
                    name = "%s-%s-%dx%d.txt" % ("AB"[axis], state, *size)
                    (target/name).write_text("\n".join(lines)+"\n")
                    manifest.append(dict(file=name, cols=app.cols, rows=app.rows, mode="NO_COLOR / actual Grid text / synthetic state"))
        (target/"settings-frames.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2)+"\n")
