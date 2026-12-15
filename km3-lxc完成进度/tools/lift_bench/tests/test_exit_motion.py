"""Exit events with real ticks, independent motion observations and ABI mock IO."""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from types import SimpleNamespace
from unittest.mock import MagicMock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import Backend, DEFAULTS, DISABLE, ENABLE, MotionState, Config, Snapshot, Diagnostics
from lift_bench.app import BenchApp
from lift_bench.render_views import detail
from test_app import FakeBackend
from tui import _display_width


def key(app, name):
    return app.dispatch_key(name, {"enter": 10, "tab": 9, "esc": 27}.get(name, ord(name) if len(name) == 1 else 0))


class ExitMotionTests(unittest.TestCase):
    def setUp(self):
        self.backend = FakeBackend()
        self.app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: self.backend,
                            mock=True, rows=20, cols=60)
        key(self.app, "enter")
        self.app.poll()
        key(self.app, "2")

    def ticks(self, count=5):
        for _ in range(count):
            self.app.poll()

    def eligible(self, value=1):
        self.backend.motion_overrides[1] = SimpleNamespace(
            applicable=1, trajectory_active=0, feedback_motion=0, stationary_observed=0,
            resource_release_eligible=value, resources_closed=0, resource_release_unknown=0,
            host_action_active=0)
        self.backend.snapshots[1].fresh = 0
        self.app.poll()

    def test_disable_direct_key_survives_ticks_and_never_repeats(self):
        key(self.app, "q"); self.ticks()
        self.assertFalse(any(r[1] == DISABLE for r in self.backend.requests))
        key(self.app, "d")
        self.assertEqual(self.backend.requests, [(1, DISABLE, 0, 1., 2)])
        self.assertEqual(self.app.view, "exit")
        self.ticks(20)
        self.assertIn("失能已入队", self.app.message)
        self.assertIn("尚非失能确认", self.app.message)
        for _ in range(3): key(self.app, "enter"); key(self.app, "y"); self.ticks()
        self.assertEqual(len(self.backend.requests),1)
        self.backend.action_results[1][DISABLE] = (1, 2004); self.ticks()
        self.assertIn("失能处理失败，错误码 2004", self.app.message)
        self.assertIn("不自动重试", self.app.message)

    def test_direct_disable_captures_axis_then_selection_can_change(self):
        key(self.app, "q"); key(self.app, "d"); key(self.app, "tab")
        self.assertEqual(self.app.axis, 0)
        self.assertEqual(self.backend.requests, [(1, DISABLE, 0, 1., 2)])
        key(self.app, "enter"); key(self.app, "y")
        self.assertEqual(len(self.backend.requests), 1)
        key(self.app, "d")
        self.assertEqual(self.backend.requests[-1][:2], (0, DISABLE))

    def test_disable_admission_failure_stays_visible_and_never_retries(self):
        for code in (2002, 2005):
            with self.subTest(code=code):
                self.setUp()
                self.backend.request_code = code
                for name in ("q", "d", "enter"):
                    key(self.app, name)
                    self.app.poll()
                key(self.app, "y")
                self.ticks(30)
                linear = "".join(row.strip() for row in self.app.build().to_lines())
                self.assertIn("失能未提交，错误码 %d" % code, linear)
                self.assertIn("本次未发帧，不自动重试", linear)
                self.assertEqual(len(self.backend.requests), 1)
                self.assertEqual(self.backend.destroy_calls, 0)

    def test_release_key_rechecks_actual_eligibility_before_admission(self):
        key(self.app, "q"); key(self.app, "u")
        self.assertEqual(self.backend.release_calls, [])
        self.eligible(); self.assertTrue(self.app.release_eligible())
        self.eligible(0); key(self.app, "u")
        self.assertEqual(self.backend.release_calls, [])
        self.eligible(); key(self.app, "u")
        self.assertEqual(self.backend.release_calls, [2])
        self.assertTrue(self.app.release_started)

    def test_stale_after_fd_release_polls_release_only_until_zero_then_destroy(self):
        key(self.app, "q")
        self.eligible()
        key(self.app, "u")
        self.app.poll()
        key(self.app, "enter")
        self.app.poll()
        before = self.backend.close_calls
        key(self.app, "y")
        self.ticks(4)
        self.assertEqual(self.backend.close_calls, before)
        self.assertEqual(self.backend.destroy_calls, 0)
        self.assertFalse(self.app.exit_ready)
        self.assertEqual(self.backend.release_calls, [2]*7)
        self.backend.release_code = 0
        self.app.poll()
        self.assertTrue(self.app.exit_ready)
        self.assertEqual(self.backend.destroy_calls, 1)
        self.assertIn("停止状态未知，未确认命令结果仍未知", self.app.exit_receipt)
        self.assertNotIn("安全退出", self.app.exit_receipt)
        self.app.poll()
        self.assertEqual(self.backend.destroy_calls, 1)

    def test_async_release_and_destroy_do_not_block_keys_or_ticks(self):
        key(self.app, "q")
        self.eligible()
        self.app.async_backend = True
        entered, leave = threading.Event(), threading.Event()
        def release(confirmations):
            entered.set()
            if not leave.wait(3):
                raise RuntimeError("test worker timeout")
            return 0
        self.backend.release_unknown = release
        try:
            for name in ("u", "enter", "y"):
                key(self.app, name)
            self.assertTrue(entered.wait(1))
            self.assertEqual(self.app.task_kind, "backend_release")
            self.app.disable_pending = [3, 3]
            self.backend.action_result = MagicMock(side_effect=AssertionError("only cache queries allowed during release"))
            before = (self.backend.stops, self.backend.close_calls,
                      len(self.backend.requests), len(self.backend.invalidations))
            started = time.monotonic()
            self.ticks(10)
            for name in (" ", "x", "q", "!", "d", "u", "enter", "tab"):
                key(self.app, name)
                self.app.poll()
            self.assertLess(time.monotonic()-started, .5)
            self.assertEqual((self.backend.stops, self.backend.close_calls,
                              len(self.backend.requests), len(self.backend.invalidations)), before)
            self.assertEqual(self.backend.destroy_calls, 0)
            self.backend.action_result.assert_not_called()
            self.assertIn("已停止接纳新命令", self.app.message)
            self.assertFalse(self.app.exit_ready)
            leave.set()
            deadline = time.monotonic()+2
            while not self.app.exit_ready and time.monotonic() < deadline:
                self.app.poll()
                time.sleep(.005)
            self.assertTrue(self.app.exit_ready)
            self.assertEqual(self.backend.destroy_calls, 1)
        finally:
            leave.set()
            if self.app.pool:
                self.app.pool.shutdown(wait=True)

    def test_stable_quantized_speed_keeps_original_value_without_claiming_motion(self):
        b = self.backend.snapshots[1]
        b.position, b.velocity, b.moving = 117.8763, -0.1137, 0
        self.backend.motion_overrides[1] = SimpleNamespace(
            applicable=1, trajectory_active=0, feedback_motion=1, stationary_observed=1,
            resource_release_eligible=0, resources_closed=0, resource_release_unknown=0,
            host_action_active=0)
        for cols, rows in ((60, 20), (80, 24), (120, 36)):
            self.app.cols, self.app.rows = cols, rows
            self.app.poll()
            lines = self.app.build().to_lines()
            self.assertEqual([_display_width(row) for row in lines], [cols]*rows)
            text = "\n".join(lines)
            for fact in ("117.8763", "-0.1137", "位置稳定/保持"):
                self.assertIn(fact, text)
            self.assertNotIn("运动中", text)
            self.assertIn("不代表物理制动", "\n".join(detail(self.app)))
            self.assertIn("无轨迹在途", "\n".join(detail(self.app)))
        # The stored observation cannot turn stale feedback into standstill.
        b.fresh = 0
        self.app.poll()
        text = "\n".join(self.app.build().to_lines())
        self.assertIn("运动状态未知", text)
        self.assertNotIn("位置稳定/保持", text)
        self.assertIn("-0.1137", text)
        # Native revokes the window upon a changed raw position. UI must follow.
        b.fresh, b.position = 1, 117.9
        self.backend.motion_overrides[1].stationary_observed = 0
        self.app.poll()
        text = "\n".join(self.app.build().to_lines())
        self.assertIn("有速度反馈", text)
        self.assertNotIn("位置稳定/保持", text)

    def test_release_waiting_result_fits_all_sizes_without_confirmation_chrome(self):
        key(self.app, "q"); self.eligible(); key(self.app, "u")
        for cols, rows in ((60,20),(80,24),(120,36),(39,10)):
            self.app.cols, self.app.rows = cols, rows; self.app.poll()
            text = "\n".join(self.app.build().to_lines())
            self.assertIn("结果未知", text)
            self.assertNotIn("y 确认执行", text)
            self.assertIn("已停止接纳新命令",text) if cols >= 60 else self.assertIn("空格 全部停止",text)
        self.assertEqual(self.backend.destroy_calls,0)

    def test_write_exit_frames_when_requested(self):
        directory = os.environ.get("KM3_LIFT_UI_EVIDENCE")
        if not directory:
            return
        target = Path(directory) / "exit-frames"
        target.mkdir(parents=True, exist_ok=True)
        manifest = []
        for cols, rows in ((60, 20), (80, 24), (120, 36)):
            for state in ("stable", "stale", "changed", "disable1", "disable2", "disable-rejected", "release1", "release2", "releasing"):
                self.setUp()
                self.app.cols, self.app.rows = cols, rows
                b = self.backend.snapshots[1]
                b.position, b.velocity = 117.8763, -0.1137
                m = self.backend.motion_state(1)
                m.feedback_motion, m.stationary_observed = 1, 1
                self.backend.motion_overrides[1] = m
                if state == "stale":
                    b.fresh = 0
                if state == "changed":
                    b.position, m.stationary_observed = 117.9, 0
                self.app.poll()
                if state.startswith(("disable", "release")) or state == "releasing":
                    key(self.app, "q")
                    if state.startswith("disable"):
                        key(self.app, "d")
                        if state != "disable1":
                            key(self.app, "enter")
                        if state == "disable-rejected":
                            self.backend.request_code = 2002
                            key(self.app, "y")
                    else:
                        self.eligible()
                        key(self.app, "u")
                        if state != "release1":
                            key(self.app, "enter")
                        if state == "releasing":
                            key(self.app, "y")
                    self.app.poll()
                lines = self.app.build().to_lines()
                self.assertEqual([_display_width(row) for row in lines], [cols]*rows)
                name = "%s-%dx%d.txt" % (state, cols, rows)
                (target/name).write_text("\n".join(lines)+"\n")
                manifest.append(dict(file=name, cols=cols, rows=rows, source="actual Grid / synthetic state / NO_COLOR"))
        (target/"frames.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2)+"\n")


class MotionAbiTests(unittest.TestCase):
    def test_independent_abi_layout_and_initialized_query(self):
        self.assertEqual([C.sizeof(t) for t in (Config, Snapshot, Diagnostics, MotionState)], [1704, 200, 120, 96])
        self.assertEqual(MotionState.stable_since_us.offset, 56)
        self.assertEqual(MotionState.disabled_exit_expires_us.offset, 88)
        backend = Backend.__new__(Backend)
        backend.library, backend.handle = MagicMock(), 123
        def query(handle, axis, pointer):
            self.assertEqual((handle, axis), (123, 1))
            m = C.cast(pointer, C.POINTER(MotionState)).contents
            self.assertEqual((m.size, m.abi_version), (96, 1))
            m.stationary_observed, m.feedback_motion = 1, 1
            return 0
        backend.library.km3_lift_bench_motion_state.side_effect = query
        self.assertEqual(backend.motion_state(1).stationary_observed, 1)
        for invalid in (-1, 2**32, True, 1.0, None):
            with self.assertRaises(ValueError):
                backend.motion_state(invalid)
            with self.assertRaises(ValueError):
                backend.release_unknown(invalid)
        backend.library.km3_lift_bench_motion_state.side_effect = None
        backend.library.km3_lift_bench_motion_state.return_value = 1001
        with self.assertRaisesRegex(RuntimeError, "1001"):
            backend.motion_state(1)
        backend.library.km3_lift_bench_release_unknown.return_value = 2002
        self.assertEqual(backend.release_unknown(2), 2002)
        backend.library.km3_lift_bench_release_unknown.assert_called_once_with(123, 2)


@unittest.skipUnless(os.environ.get("KM3_LIFT_TEST_LIBRARY"), "set KM3_LIFT_TEST_LIBRARY for actual host DSO mock")
class NativeExitTests(unittest.TestCase):
    def test_native_startup_capture_and_explicit_exit_disable_each_have_one_result(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            backend = Backend(os.environ["KM3_LIFT_TEST_LIBRARY"], dict(DEFAULTS, node_a=1, joint_b=1), root, mock=True)
            app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: backend, mock=True, rows=24, cols=80)
            def wait(predicate, label, timeout=4):
                deadline = time.monotonic()+timeout
                while time.monotonic() < deadline:
                    app.poll()
                    if predicate():
                        return
                    time.sleep(.01)
                self.fail(label)
            def operations():
                path = root / "B" / "operations.jsonl"
                return [json.loads(row) for row in path.read_text().splitlines()] if path.exists() else []
            try:
                key(app, "enter")
                wait(lambda: app.startup_acquisition_state == 'satisfied' and
                     all(s and s.fresh for s in app.snaps), "native startup acquisition completed")
                # Startup may have needed one DISABLE to obtain B feedback.
                # Freeze that baseline before testing that e/q never add one.
                startup_disable_expected = int(backend.action_result(1, DISABLE)[0] > 0)
                wait(lambda: sum(row.get('action') == DISABLE for row in operations()) == startup_disable_expected,
                     "startup DISABLE receipt recorded")
                startup_disables = sum(row.get('action') == DISABLE for row in operations())
                self.assertLessEqual(startup_disables, 1)
                self.assertFalse(any(row.get('action') in (ENABLE, 14) for row in operations()))
                frames = root / 'B' / 'frames.jsonl'
                startup_frames = [json.loads(row) for row in frames.read_text().splitlines()] if frames.exists() else []
                startup_fc = []
                for frame in startup_frames:
                    if frame.get('direction') != 'TX':
                        continue
                    slot = bytes.fromhex(frame['bytes'])[2:12]
                    if slot == b'\xff'*9+b'\xfc':
                        startup_fc.append(frame)
                self.assertEqual(startup_fc, [], 'startup must not send FC/enable')
                self.assertFalse(app.snaps[1].enabled)
                key(app, "2")
                key(app, "e")
                wait(lambda: app.snaps[1].enabled, "native enable")
                key(app, "q")
                for _ in range(12):
                    app.poll()
                    time.sleep(.01)
                self.assertFalse(app.exit_ready)
                self.assertEqual(sum(row.get('action') == DISABLE for row in operations()), startup_disables,
                                 'enable and q must not add automatic DISABLE')
                key(app, "d")
                self.assertEqual(app.view, "exit")
                for _ in range(8): key(app,"enter"); key(app,"y"); app.poll(); time.sleep(.01)
                wait(lambda: app.exit_ready, "native close after explicit disable")
                rows = operations()
                self.assertEqual(sum(row.get("action") == DISABLE for row in rows), startup_disables+1,
                                 'the explicit d key adds exactly one DISABLE')
                target = os.environ.get("KM3_LIFT_UI_EVIDENCE")
                if target:
                    Path(target).mkdir(parents=True, exist_ok=True)
                    (Path(target)/"native-exit-operations.json").write_text(json.dumps(rows, indent=2)+"\n")
            finally:
                if backend.handle:
                    backend.destroy()  # Mock only; no SDK or physical target.


if __name__ == "__main__":
    unittest.main()
