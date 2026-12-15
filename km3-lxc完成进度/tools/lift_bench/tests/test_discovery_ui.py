"""Cheap state tests and pinned Grid frames; no transport or SDK use."""
import copy
import ctypes as C
import json
import os
from pathlib import Path
import sys
import threading
import time
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import (DEFAULTS, Config, Snapshot, DiscoveryConfig, DiscoverySnapshot,
                           Discovery, ENABLE, ENABLE_WITH_CAPTURE)
from lift_bench.app import BenchApp
from lift_bench.render_views import wrap_cells
from test_app import FakeBackend
from tui import _display_width, render


def discovered(nodes=(1,), joints=(1,), phase=3, closed=True):
    s = DiscoverySnapshot()
    s.phase, s.resources_closed = phase, closed
    s.a_complete, s.b_complete = 1, int(phase != 2)
    s.a_candidates, s.b_candidates = len(nodes), len(joints)
    s.elapsed_ms, s.active_node_a = 820, 127
    for identity in nodes:
        n = s.nodes[identity-1]
        n.node_id, n.state = identity, 2
    for identity in joints:
        j = s.joints[identity-1]
        j.joint_id, j.observed, j.source, j.msgid = identity, 1, 1, 0
    return s


class FakeDiscovery:
    def __init__(self, snap=None):
        self.snap = snap or discovered()
        self.confirm_p65 = Mock(return_value=0)
        self.destroy = Mock()
        self.cancel = Mock(side_effect=self._cancel)

    def _cancel(self):
        self.snap.phase, self.snap.resources_closed = 4, 1
        return 0

    def poll(self):
        return self.snap


class DiscoveryStateTests(unittest.TestCase):
    def test_discovery_layout_keeps_abi2_independent(self):
        self.assertEqual(C.sizeof(Config), 1704)
        self.assertEqual(C.sizeof(Snapshot), 200)
        self.assertEqual(C.sizeof(DiscoveryConfig), 1736)
        self.assertEqual(DiscoveryConfig.transport.offset, 8)
        self.assertEqual(C.sizeof(DiscoverySnapshot), 3352)
        self.assertEqual(DiscoverySnapshot.nodes.offset, 88)
        self.assertEqual(DiscoverySnapshot.joints.offset, 3136)

    def setUp(self):
        self.backend = FakeBackend()
        self.native = FakeDiscovery()
        self.factory = Mock(return_value=self.backend)
        self.app = BenchApp(dict(DEFAULTS, node_a=99, joint_b=3), self.factory,
                            discovery_factory=lambda: self.native, rows=24, cols=80, mock=True)
        self.addCleanup(lambda: self.app.pool.shutdown() if self.app.pool else None)

    def settle(self, desired="results"):
        for _ in range(100):
            self.app.poll()
            if self.app.discovery_state == desired:
                return
            time.sleep(.002)
        self.fail("state did not settle: " + self.app.discovery_state)

    def key(self, name):
        return self.app.dispatch_key(name, ord(name) if len(name) == 1 else {"enter": 10, "tab": 9, "esc": 27}.get(name, -2))

    def test_no_factory_access_until_poll_and_no_guess_binding(self):
        self.assertEqual(self.app.discovery_state, "idle")
        self.factory.assert_not_called()
        self.settle()
        self.assertEqual(self.app.settings["node_a"], 0)
        self.assertEqual(self.app.settings["joint_b"], 0)
        self.assertEqual(self.app.selected_ids, [1, 1])
        self.assertIn("非失能确认", "\n".join(self.app.build().to_lines()))
        self.native.destroy.assert_called_once()
        self.key("enter")
        self.factory.assert_called_once()
        self.assertEqual((self.app.settings["node_a"], self.app.settings["joint_b"]), (1, 1))

    def test_open_requires_resources_closed(self):
        self.native.snap = discovered(closed=False)
        self.app.poll()
        time.sleep(.01)
        self.app.poll()
        self.key("enter")
        self.factory.assert_not_called()
        self.native.destroy.assert_not_called()
        self.native.snap.resources_closed = 1
        self.settle()
        self.key("enter")
        self.factory.assert_called_once()

    def test_failed_discovery_keeps_evidence_but_never_opens_control(self):
        self.native.snap = discovered(phase=5)
        self.native.snap.error = 2004
        self.settle("error")
        self.assertEqual(self.app.selected_ids, [1, 1])
        self.assertFalse(self.app.discovery_cancelled)
        self.assertIn("错误码 2004", self.app.message)
        self.assertIn("禁止打开控制", self.app.message)
        self.assertEqual(self.app.discovery_allowed_actions(), frozenset({"rediscover"}))
        self.assertNotIn("Enter", " ".join(self.app.hints()))
        self.assertNotIn("取消中", "\n".join(self.app.build().to_lines()))
        for key in ("enter", "tab", "enter", "d", "enter"):
            self.key(key)
        self.factory.assert_not_called()
        self.native.confirm_p65.assert_not_called()
        self.native.destroy.assert_called_once()

    def test_error_release_does_not_allow_enter_while_destroy_pending(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        self.native.snap = discovered(phase=5)
        self.native.snap.error = 2004
        self.native.destroy = Mock(side_effect=gate.wait)
        self.settle("closing")
        self.key("enter")
        self.factory.assert_not_called()
        self.assertNotEqual(self.app.discovery_state, "results")
        gate.set()
        self.settle("error")

    def test_discovery_action_guard_rejects_non_success_snapshots(self):
        self.settle()
        for phase, error, closed in ((5, 2004, 1), (4, 0, 1), (3, 2004, 1), (3, 0, 0)):
            with self.subTest(phase=phase, error=error, closed=closed):
                self.app.discovery_snap.phase = phase
                self.app.discovery_snap.error = error
                self.app.discovery_snap.resources_closed = closed
                self.assertNotIn("open", self.app.discovery_allowed_actions())
                self.key("enter")
                self.factory.assert_not_called()

    def test_multiple_candidates_require_explicit_id_per_axis(self):
        self.native.snap = discovered((1, 7), (1, 4))
        self.settle()
        self.assertEqual(self.app.selected_ids, [None, None])
        self.key("down")
        self.key("enter")
        self.factory.assert_not_called()
        self.assertEqual(self.app.selected_ids, [7, None])
        self.key("tab")
        self.key("down")
        self.key("enter")
        self.factory.assert_not_called()
        self.key("enter")
        self.factory.assert_called_once()
        self.assertEqual((self.app.settings["node_a"], self.app.settings["joint_b"]), (7, 4))

    def test_empty_and_partial_never_open(self):
        for nodes, joints in (((), ()), ((1,), ()), ((), (1,))):
            with self.subTest(nodes=nodes, joints=joints):
                self.native.snap = discovered(nodes, joints)
                self.app.discovery_state = "scanning"
                self.app.discovery = self.native
                self.settle()
                self.key("enter")
                self.key("tab")
                self.key("enter")
                self.factory.assert_not_called()
                self.assertIn("无回包不等于无设备", "\n".join(self.app.build().to_lines()))

    def test_auto_discovery_has_no_manual_fd_action_or_retry(self):
        self.native.snap = discovered((1,), (), 1, False)
        self.native.snap.probe_sent = 1
        self.app.poll()
        time.sleep(.01)
        for _ in range(5):
            self.app.poll()
            self.app.build()
            self.key("d")
            self.key("y")
        self.assertEqual(self.app.view, "discovery")
        self.assertNotIn("probe", self.app.discovery_allowed_actions())
        self.native.confirm_p65.assert_not_called()
        self.key(" ")
        self.native.cancel.assert_called_once()

    def test_auto_entry_required_before_any_create(self):
        from unittest.mock import patch, MagicMock
        lib = MagicMock()
        lib.km3_lift_transport_handoff_abi_version.return_value = 1
        del lib.km3_lift_discovery_create_auto_fd
        with patch("lift_bench.abi.C.CDLL", return_value=lib):
            with self.assertRaisesRegex(RuntimeError, "更新完整交付包"):
                Discovery("/missing/library.so", dict(DEFAULTS), "/tmp")
        lib.km3_lift_discovery_create.assert_not_called()

    def test_auto_entry_is_used_and_legacy_create_is_not_called(self):
        from unittest.mock import patch, MagicMock
        lib = MagicMock()
        lib.km3_lift_transport_handoff_abi_version.return_value = 1
        lib.km3_lift_discovery_create_auto_fd.return_value = 123
        with patch("lift_bench.abi.C.CDLL", return_value=lib):
            discovery = Discovery("/missing/library.so", dict(DEFAULTS), "/tmp")
        self.assertEqual(discovery.handle, 123)
        lib.km3_lift_discovery_create_auto_fd.assert_called_once()
        lib.km3_lift_discovery_create.assert_not_called()

    def test_rediscover_creates_new_session(self):
        factory = Mock(side_effect=lambda: FakeDiscovery())
        self.app.discovery_factory = factory
        self.settle()
        self.key("R")
        self.settle()
        self.assertEqual(factory.call_count, 2)

    def test_quit_during_create_waits_for_cleanup(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        self.app.discovery_factory = lambda: (gate.wait(), self.native)[1]
        started = time.monotonic()
        self.app.poll()
        self.assertLess(time.monotonic()-started, .1)
        self.assertFalse(self.key("q"))
        gate.set()
        self.settle("closing")
        for _ in range(100):
            self.app.poll()
            if self.app.exit_ready:
                break
            time.sleep(.002)
        self.assertTrue(self.app.exit_ready)
        self.native.cancel.assert_called()
        self.native.destroy.assert_called_once()
        self.factory.assert_not_called()

    def test_stop_during_async_open_is_applied_when_handle_arrives(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        self.app.async_backend = True
        self.app.backend_factory = lambda: (gate.wait(), self.backend)[1]
        self.app._open_backend()
        self.key(" ")
        self.assertTrue(self.app.stop_when_open)
        gate.set()
        for _ in range(100):
            self.app._collect_task()
            if self.app.backend:
                break
            time.sleep(.002)
        self.assertIs(self.app.backend, self.backend)
        self.assertEqual(self.backend.stops, 1)
        self.assertFalse(self.app.stop_when_open)

    def test_stale_b_enable_capture_is_direct_and_preserves_native_guard(self):
        self.app.backend = self.backend
        self.app.axis, self.app.view = 1, "main"
        self.app.snaps = self.backend.snapshots
        self.backend.snapshots[1].fresh = 0
        self.key("e")
        self.assertEqual(self.app.view, "main")
        self.assertEqual(self.backend.requests, [(1, ENABLE_WITH_CAPTURE, 0, 1., 2)])
        self.key("enter"); self.key("y")
        self.assertEqual(len(self.backend.requests), 1)
        self.backend.snapshots[1].fresh = 1
        self.key("e"); self.assertEqual(self.backend.requests[-1][1], ENABLE)

    def test_plain_lines_share_review_stop_and_safe_exit_transitions(self):
        import contextlib
        import io
        stream, output = io.StringIO("r 12\n停止\nq\n"), io.StringIO()
        self.app.discovery_factory = None
        self.app.backend, self.app.view = self.backend, "main"
        self.backend.snapshots[1].enabled = 0
        with unittest.mock.patch("lift_bench.app.sys.stdin", stream), unittest.mock.patch("lift_bench.app.select.select", return_value=([stream], [], [])), contextlib.redirect_stdout(output):
            self.assertEqual(self.app.run_plain(), 0)
        self.assertEqual(self.backend.requests[0][2], 12)
        self.assertGreaterEqual(self.backend.stops, 2)
        self.assertEqual(self.backend.destroy_calls, 1)
        self.assertIn("中文线性会话", output.getvalue())
        self.assertNotIn("\x1b", output.getvalue())

    def test_unknown_close_error_retains_handle_and_reports_code(self):
        self.app.backend = self.backend
        self.app.view = "main"
        self.backend.close = Mock(return_value=1000)
        self.key("q")
        self.assertFalse(self.app.exit_ready)
        self.assertIs(self.app.backend, self.backend)
        self.assertEqual(self.backend.destroy_calls, 0)
        self.assertIn("错误码 1000", self.app.message)

    def test_no_manual_id_override_in_discovery_mode(self):
        self.key("g")
        self.key("o")
        self.assertNotEqual(self.app.view, "edit")
        self.assertIn("只能从 原生驱动", self.app.message)


class FrameTests(unittest.TestCase):
    def app(self, cols, rows):
        backend = FakeBackend()
        app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: backend, mock=True, rows=rows, cols=cols)
        app.backend, app.snaps, app.view = backend, backend.snapshots, "main"
        app.candidates = [[(1, "SDO 1000:00 / Profile402")], [(1, "状态观察 MSGID0 / 非失能确认")]]
        app.message = "电机已连接；选中电机后 e 使能，f/b 点动，r/p 位移；空格始终全部停止"
        return app

    def test_pinned_frames_and_monochrome(self):
        captures, audits = [], []
        for cols, rows in ((80, 24), (60, 24), (120, 36), (60, 20), (42, 12)):
            with self.subTest(size=(cols, rows)):
                app = self.app(cols, rows)
                with unittest.mock.patch.dict(os.environ, {"NO_COLOR": "1"}):
                    lines = app.build().to_lines()
                    self.assertEqual([_display_width(r) for r in lines], [cols]*rows)
                    self.assertEqual(render(lines, lines), [])
                    payload = "".join(app.render_frame(None, lines))
                    self.assertNotRegex(payload, r"\x1b\[[0-9;]*m")
                frame = "\n".join(lines)
                self.assertIn("空格 全部停止", frame)
                self.assertIn("q", frame)
                if cols < 60:
                    self.assertIn("终端过小", frame)
                else:
                    self.assertIn("> A" if cols >= 80 else "[A]", frame)
                    self.assertIn("0.0000 mm", frame)
                # Count cells whose role is static chrome/labels/repeated
                # action text. Spaces/padding are counted separately. This is
                # a conservative upper bound; numeric/identity/status values
                # are actual data and not counted as chrome.
                chrome_rows = [0, rows-2, rows-1] + ([2] if cols >= 60 else [])
                chrome = sum(_display_width(lines[y].replace(" ", "")) for y in chrome_rows)
                labels = ("来源", "位置", "速度", "故障", "报警", "错误码", "正在执行", "步长", "驱动(按配置)", "最近操作", "ID", "f/b 点动", "r/p 位移", "e 使能")
                for y, line in enumerate(lines):
                    if y not in chrome_rows:
                        chrome += sum(line.count(label)*_display_width(label.replace(" ", "")) for label in labels)
                nonblank = sum(_display_width(line.replace(" ", "")) for line in lines)
                audits.append(dict(size=[cols, rows], border_depth=0, selected_markers=sum(line.count("> ") for line in lines), status_encodings="one Chinese word; no color or status icon", chrome_label_cells=chrome, total_cells=cols*rows, chrome_share_of_grid=round(chrome/(cols*rows),4), chrome_share_of_occupied=round(chrome/max(1,nonblank),4), nonblank_cells=nonblank, padding_or_spacing_cells=cols*rows-nonblank, note="static chrome/labels/actions counted; whitespace separate, source/status values excluded"))
                captures.append("=== %dx%d / NO_COLOR / 实际Grid文本帧 ===\n%s" % (cols, rows, frame))
        directory = os.environ.get("KM3_LIFT_UI_EVIDENCE")
        if directory:
            path = Path(directory)
            path.mkdir(parents=True, exist_ok=True)
            (path / "pinned-frame.txt").write_text("\n\n".join(captures)+"\n")
            (path / "clutter-audit.json").write_text(json.dumps(audits, ensure_ascii=False, indent=2)+"\n")

    def test_all_views_at_floor_and_unsafe_hidden_input_is_blocked(self):
        for cols in (60, 80, 120):
            app = self.app(cols, 24)
            for view in ("main", "settings", "help", "confirm", "mechanical", "edit", "review", "exit"):
                app.view, app.edit_action, app.confirm_action = view, "speed", ENABLE_WITH_CAPTURE
                lines = app.build().to_lines()
                self.assertEqual([_display_width(r) for r in lines], [cols]*24)
                self.assertIn("空格 全部停止", "\n".join(lines))
        app = self.app(42, 12)
        app.dispatch_key("e", ord("e"))
        self.assertEqual(app.backend.requests, [])
        app.dispatch_key(" ", 32)
        self.assertEqual(app.backend.stops, 1)
        app.dispatch_key("", 3)
        self.assertTrue(app.exiting)

    def test_combining_emoji_and_untrusted_controls_have_bounded_cells(self):
        app = self.app(60, 24)
        app.view = "settings"
        app.settings["serial"] = "中文e\u0301😀\x1b[31m" * 8
        for line in app.build().to_lines():
            self.assertEqual(_display_width(line), 60)
            self.assertNotIn("\x1b", line)
            self.assertNotIn("\u0301", line)
        self.assertTrue(all(_display_width(s) <= 7 for s in wrap_cells("中文混排e\u0301abc😀", 7)))


@unittest.skipUnless(os.environ.get("KM3_LIFT_TEST_LIBRARY"), "需显式指定本地 mock C ABI 库")
class NativeDiscoveryTests(unittest.TestCase):
    def test_actual_native_mock_single_empty_multiple(self):
        import subprocess
        # Empty discovery intentionally quarantines timed-out targets for this
        # process. Independent fixtures must not reset that protection.
        script = r"""
import json,sys,tempfile,time
from lift_bench.abi import Discovery,DEFAULTS
with tempfile.TemporaryDirectory() as directory:
    discovery = Discovery(sys.argv[1],dict(DEFAULTS),directory,True,scenario=int(sys.argv[2]))
    try:
        deadline=time.monotonic()+12
        while True:
            s=discovery.poll()
            if s.phase in (4,5) or (s.phase==3 and s.resources_closed):
                break
            assert time.monotonic()<deadline
            time.sleep(.01)
        print(json.dumps(dict(a=s.a_candidates,b=s.b_candidates,phase=s.phase,closed=s.resources_closed,probe=s.probe_sent,tx_b=s.tx_b,probe_msgid=s.probe_msgid)))
    finally:
        discovery.cancel()
        discovery.destroy()
"""
        for scenario, expected in ((0, (1, 1)), (1, (0, 0)), (2, (2, 2))):
            with self.subTest(scenario=scenario):
                result = subprocess.run([sys.executable, "-c", script, os.environ["KM3_LIFT_TEST_LIBRARY"], str(scenario)], env=dict(os.environ, PYTHONPATH=str(Path(__file__).resolve().parents[2])), capture_output=True, text=True, timeout=16, check=True)
                receipt = json.loads(result.stdout)
                self.assertEqual((receipt["a"], receipt["b"]), expected)
                self.assertEqual(receipt["probe"], 1)
                self.assertEqual(receipt["tx_b"], 1)
                self.assertNotEqual(receipt["probe_msgid"], 0)
                self.assertEqual(receipt["phase"], 3)
                self.assertEqual(receipt["closed"], 1)


if __name__ == "__main__":
    unittest.main()
