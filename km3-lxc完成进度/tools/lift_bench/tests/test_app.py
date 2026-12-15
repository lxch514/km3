import copy
import hashlib
import sys
import unittest
from unittest.mock import patch
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import DEFAULTS, STOP, DISABLE, MECHANICAL_ZERO, MECHANICAL_ZERO_WITH_CAPTURE, REVIEW_REL, REVIEW_ABS, EXECUTE, ACK, ZeroOperation, FaultStatus
from lift_bench.app import BenchApp
from tui import render, _display_width


class FakeBackend:
    def __init__(self):
        self.requests = []
        self.request_code = self.both_code = 0
        self.stops = self.boths = 0
        self.close_calls = self.destroy_calls = 0
        self.invalidations = []
        self.invalidate_code = 0
        self.action_results = [{}, {}]
        self.zero_operations = [ZeroOperation(axis=i, applicable=i) for i in (0, 1)]
        self.motion_overrides = [None, None]
        self.fault_statuses = [FaultStatus(valid=1, fresh=1) for _ in (0,1)]
        self.release_calls = []
        self.release_code = 2002
        self.snapshots = [SimpleNamespace(size=0, online=1, enabled=1, moving=0, fresh=1,
                                          fault=0, alarm=0, busy=0, review_ready=0, error=0,
                                          feedback_us=1, commands_completed=0, tx_count=0,
                                          rx_count=0, max_tx_gap_us=0, position=0, velocity=0,
                                          review_target=0, review_motor_units=0, review_speed=1, review_input_speed=1,
                                          review_seconds=1, serial=b"") for i in (0, 1)]

    def request(self, *args):
        self.requests.append(args)
        return self.request_code

    def stop_all(self):
        self.stops += 1
        return 0

    def both(self):
        self.boths += 1
        return self.both_code

    def invalidate_review(self, axis):
        self.invalidations.append(axis)
        if not self.invalidate_code:
            for i in ((0, 1) if axis == 2 else (axis,)):
                self.snapshots[i].review_ready = 0
        return self.invalidate_code

    def action_result(self, axis, action=MECHANICAL_ZERO):
        return self.action_results[axis].get(action, (0, 0))

    def zero_operation(self, axis):
        return self.zero_operations[axis]

    def snapshot(self, i):
        return self.snapshots[i]

    def fault_status(self, i):
        return self.fault_statuses[i]

    def diagnostics(self, i):
        return SimpleNamespace(applicable=i, special_reply_policy=1, phase=2,
                               special_command=0, special_phase=0, capture_disable_phase=0,
                               special_observation_source=0, special_observation_msgid=0,
                               special_observation_count=0)

    def motion_state(self, i):
        return self.motion_overrides[i] or SimpleNamespace(
            applicable=i, trajectory_active=self.snapshots[i].moving,
            feedback_motion=self.snapshots[i].moving, stationary_observed=0,
            resource_release_eligible=0, resources_closed=0,
            resource_release_unknown=0, host_action_active=self.snapshots[i].busy)

    def release_unknown(self, confirmations):
        self.release_calls.append(confirmations)
        return self.release_code

    def close(self):
        self.close_calls += 1
        if not all(s.fresh for s in self.snapshots):
            return 2004
        if any(s.moving or s.velocity or s.busy for s in self.snapshots) or self.snapshots[1].enabled:
            return 2002
        return 0

    def destroy(self):
        self.destroy_calls += 1


class AppTests(unittest.TestCase):
    def setUp(self):
        self.fake = FakeBackend()
        self.app = BenchApp(copy.deepcopy(DEFAULTS), lambda: self.fake, mock=True, rows=32, cols=110)

    def key(self, name, value=None):
        return self.app.dispatch_key(name, ord(name) if value is None and len(name) == 1 else (value or 10))

    def start(self):
        self.key("enter", 10)
        self.app.poll()

    def test_startup_has_no_backend_access(self):
        self.assertIsNone(self.app.backend)
        self.assertEqual(self.fake.requests, [])
        self.assertIn("未校准", "\n".join(self.app.build().to_lines()))

    def test_single_card_binding_and_editable_bounds(self):
        lines = "\n".join(self.app.build().to_lines())
        self.assertIn("未登记序列号，按唯一设备绑定", lines)
        self.assertIn("SDK channel 1", lines)
        self.assertIn("SDK channel 0", lines)
        self.assertIn("未经核实", lines)
        for key, field in (("4", "min_mm"), ("5", "max_mm"), ("6", "min_deg"), ("7", "max_deg")):
            self.key(key)
            for char in "-12.5":
                self.key(char)
            self.key("enter", 10)
            self.assertEqual(self.app.settings[field], -12.5)
        self.app.settings["serial"] = "SN123"
        self.assertIn("真实序列号：SN123", "\n".join(self.app.build().to_lines()))

    def test_shared_transport_failure_warning_only_for_both_axes(self):
        self.start()
        warning = "同一 USB 设备通信失效，两轴结果未知；软件停止未确认，请使用硬件急停或断电"
        a, b = self.fake.snapshots
        a.online = a.fresh = 0
        a.alarm, a.error = 1, 2004
        self.assertNotIn(warning, "\n".join(self.app.build().to_lines()))
        b.online = b.fresh = 0
        b.alarm, b.error = 1, 2004
        self.assertNotIn("双轴通信失败", "\n".join(self.app.build().to_lines()))
        for f in self.app.fault_statuses: f.transport_quarantined=1
        self.assertIn("双轴通信失败", "\n".join(self.app.build().to_lines()))
        self.app.view="diagnostics"
        self.assertIn("同一 USB 设备通信失效", "\n".join(self.app.build().to_lines()))
        self.key(" ")
        self.assertNotIn("B 原地持续保持", self.app.message)

    def test_numeric_edit_preserves_1_2_and_requires_review(self):
        self.start()
        self.key("r")
        for digit in "12.2":
            self.key(digit)
        self.assertEqual(self.app.editor, "12.2")
        self.key("enter", 10)
        self.assertEqual(self.fake.requests[-1][:3], (0, REVIEW_REL, 12.2))
        self.assertEqual(self.app.view, "review_wait")
        self.assertNotIn(8, [r[1] for r in self.fake.requests])

    def test_space_all_stop_in_every_view(self):
        self.start()
        for view in ("main", "edit", "review", "review_wait", "confirm", "mechanical", "help", "exit"):
            self.app.view = view
            count = self.fake.stops
            self.key(" ")
            self.assertEqual(self.fake.stops, count + 1)

    def test_x_current_stop_during_edit(self):
        self.start()
        self.app.axis, self.app.view = 1, "edit"
        self.key("x")
        self.assertEqual(self.fake.requests[-1][:2], (1, STOP))

    def test_tab_switch_during_edit_and_1_2_outside(self):
        self.start()
        self.key("r")
        self.key("tab", 9)
        self.assertEqual(self.app.axis, 1)
        self.assertEqual(self.app.view, "main")
        self.key("1")
        self.assertEqual(self.app.axis, 0)

    def test_disable_and_mechanical_zero_direct_hotkeys(self):
        self.start(); self.app.axis = 1
        for name, action in (("d", DISABLE), ("m", MECHANICAL_ZERO_WITH_CAPTURE)):
            before = len(self.fake.requests)
            self.key(name)
            self.assertEqual(self.app.view, "main")
            self.assertEqual(self.fake.requests[-1], (1, action, 0, 1.0, 2))
            for _ in range(3): self.key("enter", 10); self.key("y"); self.app.poll()
            self.assertEqual(len(self.fake.requests), before+1)

    def test_dual_requires_two_reviews_then_single_enter(self):
        # The old cross-model u/y UI is retired; native both remains callable.
        self.start()
        self.key("u")
        self.assertFalse(self.app.dual_mode)
        self.assertIn("--multi", self.app.message)
        for axis in (0, 1):
            self.app.axis = axis
            self.app._review(REVIEW_REL, .2)
            self.fake.snapshots[axis].review_ready = 1
            self.fake.action_results[axis][REVIEW_REL] = (1, 0)
            self.app.poll()
        self.assertEqual(sum(r[1] == EXECUTE for r in self.fake.requests), 2)
        self.assertEqual(self.fake.boths, 0)

    def test_expired_review_returns_to_main_and_new_review_works(self):
        self.start()
        self.app.axis = 1
        self.app._review(REVIEW_REL, .2)
        self.fake.action_results[1][REVIEW_REL] = (1, 0)
        self.fake.snapshots[1].review_ready = 0
        before = list(self.fake.requests)
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertIn("失效", self.app.message)
        self.assertNotIn("y 确认执行目标", "\n".join(self.app.build().to_lines()))
        self.assertEqual(self.fake.requests, before)
        self.app._review(REVIEW_REL, .2)
        self.fake.snapshots[1].review_ready = 1
        self.fake.action_results[1][REVIEW_REL] = (2, 0)
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertEqual(self.fake.requests[-1][:2], (1, EXECUTE))

    def test_review_retained_failure_survives_snapshot_refresh_and_busy(self):
        self.start()
        self.app.axis = 1
        self.app._review(REVIEW_REL, -5)
        self.fake.action_results[1][REVIEW_REL] = (1, 1001)
        self.fake.snapshots[1].error, self.fake.snapshots[1].busy = 0, 1
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertIn("1001", self.app.message)
        self.assertFalse(self.app.pending_review)

    def test_review_success_without_ready_is_invalidated(self):
        self.start()
        self.app._review(REVIEW_REL, 1)
        self.fake.action_results[0][REVIEW_REL] = (1, 0)
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertIn("失效", self.app.message)

    def test_review_only_new_completion_for_matching_axis_and_action(self):
        self.start()
        self.fake.action_results[0][REVIEW_REL] = (4, 1001)
        self.app._review(REVIEW_REL, 1)
        self.fake.snapshots[0].review_ready = 1
        self.fake.action_results[1][REVIEW_REL] = (5, 0)
        self.fake.action_results[0][REVIEW_ABS] = (5, 0)
        self.app.poll()
        self.assertEqual(self.app.view, "review_wait")
        self.fake.action_results[0][REVIEW_REL] = (5, 0)
        self.app.poll()
        self.assertEqual(self.app.view, "main")

    def test_cancel_or_switch_ignores_late_review_and_guards_same_slot(self):
        for key in ("esc", "tab"):
            with self.subTest(key=key):
                self.setUp()
                self.start()
                self.app._review(REVIEW_REL, 1)
                self.key(key, 9 if key == "tab" else 27)
                self.assertEqual(self.fake.invalidations[-1], 0)
                self.app.axis = 0
                self.fake.snapshots[0].busy = 1
                self.app._review(REVIEW_REL, 2)
                self.assertEqual(len(self.fake.requests), 1)
                self.fake.action_results[0][REVIEW_REL] = (1, 0)
                self.fake.snapshots[0].review_ready = 1
                self.app.poll()
                self.assertEqual(self.app.view, "main")
                self.fake.snapshots[0].busy = 0
                self.app._review(REVIEW_REL, 2)
                self.app.poll()
                self.assertEqual(self.app.view, "review_wait")
                self.fake.action_results[0][REVIEW_REL] = (2, 0)
                self.app.poll()
                self.assertEqual(self.app.view, "main")

    def test_cancelled_queued_review_can_retry_without_completion(self):
        self.start()
        self.app._review(REVIEW_REL, 1)
        self.key("esc", 27)
        self.assertEqual(self.fake.action_result(0, REVIEW_REL), (0, 0))
        self.app._review(REVIEW_REL, 2)
        self.assertEqual(len(self.fake.requests), 2)
        self.app.poll()
        self.assertEqual(self.app.view, "review_wait")
        self.fake.action_results[0][REVIEW_REL] = (1, 0)
        self.fake.snapshots[0].review_ready = 1
        self.app.poll()
        self.assertEqual(self.app.view, "main")

    def test_review_timeout_revokes_and_never_executes(self):
        self.start()
        with patch("lift_bench.app.time.monotonic", side_effect=[100, 106]):
            self.app._review(REVIEW_REL, 1)
            self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertIn("结果未知", self.app.message)
        self.assertEqual(self.fake.invalidations, [0])
        self.assertFalse(any(request[1] == EXECUTE for request in self.fake.requests))

    def test_speed_editor_abandons_real_pending_review(self):
        self.start()
        self.app._review(REVIEW_REL, 1)
        self.key("s")
        self.assertEqual(self.app.view, "edit")
        self.assertEqual(self.fake.invalidations, [0])
        self.fake.action_results[0][REVIEW_REL] = (1, 0)
        self.fake.snapshots[0].review_ready = 1
        self.app.poll()
        self.assertEqual(self.app.view, "edit")

    def test_review_admission_failure_does_not_wait(self):
        self.start()
        self.fake.request_code = 2002
        self.app._review(REVIEW_REL, 1)
        self.assertFalse(self.app.pending_review)
        self.assertIsNone(self.app.review_request)
        self.assertIn("2002", self.app.message)

    def test_alarm_blocks_completed_review_until_manual_ack_and_new_review(self):
        self.start()
        self.app.axis = 1
        snap = self.fake.snapshots[1]
        snap.alarm = 1
        self.app._review(REVIEW_REL, -20)
        self.fake.action_results[1][REVIEW_REL] = (1, 0)
        snap.review_ready = 1
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertIn("主机提示待确认", self.app.message)
        self.assertEqual(self.fake.invalidations, [1])
        self.assertEqual([r[1] for r in self.fake.requests], [REVIEW_REL])
        self.key("!")
        self.assertEqual(self.fake.requests[-1][1], ACK)
        snap.alarm = 0
        self.app._review(REVIEW_REL, -20)
        self.fake.action_results[1][REVIEW_REL] = (2, 0)
        snap.review_ready = 1
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertEqual(sum(r[1] == EXECUTE for r in self.fake.requests), 1)

    def test_execute_2005_explains_current_snapshot_without_retry(self):
        cases = (({"fault": 1, "alarm": 1}, "故障或安全锁存"),
                 ({"alarm": 1}, "主机提示待确认"),
                 ({"alarm": 1, "fresh": 0}, "反馈过期或未知"),
                 ({"fresh": 0}, "反馈过期或未知"),
                 ({"online": 0}, "反馈过期或未知"),
                 ({"enabled": 0}, "未使能"),
                 ({"busy": 1}, "轴线程正处理请求"),
                 ({"review_ready": 0}, "审阅已失效"),
                 ({}, "状态变化"))
        for changes, expected in cases:
            with self.subTest(changes=changes):
                self.setUp()
                self.start()
                snap = self.fake.snapshots[0]
                snap.review_ready = 1
                for field, value in changes.items():
                    setattr(snap, field, value)
                self.fake.request_code = 2005
                self.app._request(EXECUTE)
                self.assertIn(expected, self.app.message)
                self.assertIn("2005", self.app.message)
                self.assertEqual([r[1] for r in self.fake.requests], [EXECUTE])
                self.assertEqual(self.fake.invalidations, [])

    def test_review_ready_with_blocker_never_promises_execution(self):
        for field, value, expected in (("fault",1,"故障"),("fresh",0,"反馈"),("enabled",0,"未使能"),("busy",1,"事务")):
            with self.subTest(field=field):
                self.setUp(); self.start(); self.app._review(REVIEW_REL, 1)
                snap = self.fake.snapshots[0]
                setattr(snap, field, value); snap.review_ready = 1
                self.fake.action_results[0][REVIEW_REL] = (1,0)
                self.app.poll()
                self.assertEqual([r[1] for r in self.fake.requests], [REVIEW_REL])
                if field == "busy":
                    self.assertEqual(self.app.view,"review_wait")
                    snap.busy = 0; self.app.poll()
                    self.assertEqual([r[1] for r in self.fake.requests],[REVIEW_REL,EXECUTE])
                else:
                    self.assertEqual(self.app.view,"main")
                    self.assertIn(expected,self.app.message)
                    self.assertEqual(self.fake.invalidations,[0])

    def test_hold_activity_does_not_block_completed_review(self):
        self.start()
        self.app.axis = 1
        self.fake.motion_overrides[1] = self.fake.motion_state(1)
        self.fake.motion_overrides[1].host_action_active = 1
        self.app._review(REVIEW_REL, 1)
        self.fake.snapshots[1].review_ready = 1
        self.fake.action_results[1][REVIEW_REL] = (1, 0)
        self.app.poll()
        self.assertEqual(self.app.view, "main")
        self.assertEqual(self.fake.invalidations, [])

    def test_review_execute_2005_race_never_retries(self):
        for axis in (0, 1):
            with self.subTest(axis=axis):
                self.setUp(); self.start(); self.app.axis=axis
                self.app._review(REVIEW_REL,.2)
                self.fake.snapshots[axis].review_ready=1
                self.fake.action_results[axis][REVIEW_REL]=(1,0)
                self.fake.request_code=2005
                self.app.poll()
                self.assertEqual(self.app.view,"main")
                self.assertIn("2005",self.app.message)
                self.assertIn("未入队",self.app.message)
                self.assertEqual([r[1] for r in self.fake.requests],[REVIEW_REL,EXECUTE])
                self.assertEqual(self.fake.boths,0)
                self.app.poll();self.key("y");self.key("enter",10)
                self.assertEqual([r[1] for r in self.fake.requests],[REVIEW_REL,EXECUTE])

    def test_quit_retains_active_p65_hold(self):
        self.start()
        self.assertFalse(self.key("q"))
        self.assertTrue(self.app.exiting)
        self.assertEqual(self.app.view, "exit")
        self.assertGreater(self.fake.stops, 0)

    def test_startup_parameter_edit(self):
        self.key("c")
        self.key("1")
        self.key("2")
        self.key("enter", 10)
        self.assertEqual(self.app.settings["mm_per_rev"], 12)
        self.assertIsNone(self.app.backend)

    def test_stale_motion_is_unknown_with_speed_visible(self):
        self.start()
        self.fake.snapshots[1].fresh = 0
        self.fake.snapshots[1].velocity = 2.5
        self.app.axis = 1  # Details follow the selected stable motor row.
        lines = "\n".join(self.app.build().to_lines())
        self.assertIn("运动状态未知", lines)
        self.assertIn("2.5000", lines)
        self.assertIn("反馈过期/未知", lines)

    def test_pending_quit_disable_fresh_zero_exits_on_poll(self):
        self.start()
        self.app._running = True
        self.assertFalse(self.key("q"))
        self.key("2")
        self.key("d")
        self.key("enter", 10)
        self.key("y", ord("y"))
        self.assertEqual(self.fake.requests[-1], (1, DISABLE, 0, 1.0, 2))
        self.fake.snapshots[1].enabled = 0
        self.app.poll()
        self.assertFalse(self.app._running)
        self.assertEqual(self.fake.destroy_calls, 1)
        # The shell may process one already-read key after poll. Never use a
        # destroyed handle, even if the user hit a command at the same instant.
        count = len(self.fake.requests)
        self.assertTrue(self.key("e"))
        self.app.poll()
        self.assertEqual(len(self.fake.requests), count)
        self.assertEqual(self.fake.destroy_calls, 1)

    def test_pending_quit_unknown_or_coasting_keeps_stop_keys(self):
        for fresh, moving, velocity in ((0, 0, 0), (1, 1, 2.0), (1, 0, 2.0)):
            with self.subTest(fresh=fresh, moving=moving):
                self.setUp()
                self.start()
                self.app._running = True
                self.assertFalse(self.key("q"))
                b = self.fake.snapshots[1]
                b.enabled, b.fresh, b.moving, b.velocity = 0, fresh, moving, velocity
                self.app.poll()
                self.assertTrue(self.app._running)
                self.assertEqual(self.fake.destroy_calls, 0)
                stops = self.fake.stops
                self.key(" ")
                self.assertEqual(self.fake.stops, stops + 1)
                self.key("2")
                self.key("x")
                self.assertEqual(self.fake.requests[-1][:2], (1, STOP))

    def test_ctrl_c_uses_pending_exit(self):
        self.start()
        self.app._running = True
        self.assertFalse(self.key("", 3))
        self.assertTrue(self.app.exiting)
        self.fake.snapshots[1].enabled = 0
        self.app.poll()
        self.assertFalse(self.app._running)
        self.assertEqual(self.fake.destroy_calls, 1)

    def test_pending_exit_blocks_new_motion_and_old_review_enter(self):
        self.start()
        self.app.pending_review, self.app.dual_mode = True, True
        self.app.editor = "2"
        self.assertFalse(self.key("q"))
        for field, expected in (("pending_review", False), ("dual_mode", False), ("editor", "")):
            with self.subTest(cancelled=field):
                self.assertEqual(getattr(self.app, field), expected)
        for view in ("main", "edit", "review", "review_wait", "confirm", "mechanical", "help", "exit"):
            for key in ("r", "p", "f", "b", "e", "u", "z", "v", "m", "c", "a", "s", "enter"):
                with self.subTest(view=view, key=key):
                    self.app.view = view
                    self.app.confirm_action = MECHANICAL_ZERO
                    self.app.confirm_stage = 2
                    self.app.dual_mode = True
                    for snap in self.fake.snapshots:
                        snap.review_ready = 1
                    requests, boths = len(self.fake.requests), self.fake.boths
                    self.assertFalse(self.key(key, 10 if key == "enter" else None))
                    self.assertEqual(len(self.fake.requests), requests)
                    self.assertEqual(self.fake.boths, boths)
                    self.assertEqual(self.app.view, view)

    def test_pending_exit_safe_actions_work_from_every_view(self):
        self.start()
        self.assertFalse(self.key("q"))
        for view in ("main", "edit", "review", "review_wait", "confirm", "mechanical", "help", "exit"):
            with self.subTest(view=view):
                self.app.view = view
                self.key("2")
                self.assertEqual(self.app.axis, 1)
                self.app.view = view
                self.key("!")
                self.assertEqual(self.fake.requests[-1][:2], (1, ACK))
                self.app.view = view
                self.key("x")
                self.assertEqual(self.fake.requests[-1][:2], (1, STOP))
                self.app.view = view
                stops = self.fake.stops
                self.key(" ")
                self.assertEqual(self.fake.stops, stops + 1)
                self.app.view = view
                self.key("d")
                self.assertEqual(self.app.view, "exit")
                before = len(self.fake.requests)
                self.key("enter", 10)
                self.assertEqual(len(self.fake.requests), before)
                self.key("y", ord("y"))
                self.assertEqual(self.fake.requests[-1], (1, DISABLE, 0, 1.0, 2))

    def test_grid_chinese_byte_contract(self):
        lines = self.app.build().to_lines()
        self.assertEqual([_display_width(line) for line in lines], [110] * 32)
        self.assertIn("原生位置无原生限速", "\n".join(lines))
        self.assertIn("实测超速不触发停机", "\n".join(lines))
        payload = "".join(render(None, lines)).encode("utf-8")
        self.assertEqual(hashlib.sha256(payload).hexdigest(), "78f69f7690ae3ef388f22d6a7687b9eda12e5250b6b27ab1ba34b1b82735a4bc")
        self.assertEqual(render(lines, lines), [])


if __name__ == "__main__":
    unittest.main()
