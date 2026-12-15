"""M22 mechanical-zero receipt/confirmation tests; fake events are not hardware evidence."""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import MagicMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import (Backend, DEFAULTS, ZeroOperation, Config, Snapshot,
    Diagnostics, MotionState, MECHANICAL_ZERO_WITH_CAPTURE, MECHANICAL_ZERO, STOP,
    ENABLE, DISABLE, ACK)
from lift_bench.app import BenchApp
from test_app import FakeBackend
from test_exit_motion import key
import test_layout


class ZeroWorkflowTests(unittest.TestCase):
    def setUp(self):
        self.backend = FakeBackend()
        self.app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: self.backend,
                            mock=True, rows=20, cols=60)
        key(self.app, "enter")
        self.app.poll()
        key(self.app, "2")

    def submit(self):
        for name in ("m", "enter", "y"):
            key(self.app, name)

    def publish(self, **fields):
        op = self.backend.zero_operations[1]
        for name, value in fields.items():
            setattr(op, name, value)
        self.app.poll()
        return op

    def test_enabled_direct_zero_submits_one_native_transaction_without_ui_fd_fc_ack(self):
        self.backend.snapshots[1].enabled=1
        for s in self.backend.snapshots:s.review_ready=1
        key(self.app,'m')
        self.assertTrue(all(not s.review_ready for s in self.app.snaps))
        self.assertEqual(self.backend.requests,[(1,MECHANICAL_ZERO_WITH_CAPTURE,0,1.,2)])
        self.assertEqual(self.app.view,'main')
        for _ in range(3):key(self.app,'enter');key(self.app,'y');self.app.poll()
        self.assertEqual(len(self.backend.requests),1)
        key(self.app,'tab');self.assertEqual(self.app.axis,0)
        self.assertEqual(self.backend.stops,0)

    def test_escape_after_direct_zero_requests_stop_without_retracting_native_action(self):
        key(self.app,'m');key(self.app,'esc');self.app.poll()
        self.assertEqual(self.backend.requests,[(1,MECHANICAL_ZERO_WITH_CAPTURE,0,1.,2),(1,STOP)])
        self.assertIsNotNone(self.app.mechanical_pending[1])
        self.assertTrue(self.app.mechanical_pending[1]['cancelled'])
        for _ in range(3):key(self.app,'enter');key(self.app,'y');self.app.poll()
        self.assertEqual(len(self.backend.requests),2)

    def test_action_result_and_old_terminal_cannot_complete_new_operation(self):
        self.publish(operation_seq=7, stage=6, phase=2, ef_admitted=1,
                     ef_phase=2, zero_readback_confirmed=1)
        self.submit()
        self.backend.action_results[1][15] = (100, 0)
        self.backend.snapshots[1].error = 0
        self.app.poll()
        self.assertIsNotNone(self.app.mechanical_pending[1])
        self.assertNotIn("已读回", self.app.message)
        self.publish(operation_seq=8, active=1, stage=1, phase=0,
                     ef_admitted=0, ef_phase=0, zero_readback_confirmed=0)
        self.assertIn("请求已受理", self.app.message)
        for stage, text in ((2, "FD失能采集"), (3, "安全失能反馈"),
                            (4, "单次EF准入"), (5, "EF严格匹配")):
            self.publish(stage=stage, fd_admitted=1, fd_phase=4)
            self.assertIn(text, self.app.message)
            self.assertIn("FD 结果未知", self.app.message)
            self.assertIsNotNone(self.app.mechanical_pending[1])

    def test_admission_rejection_never_claims_any_ef(self):
        self.backend.request_code = 2002
        self.submit()
        self.assertIsNone(self.app.mechanical_pending[1])
        self.assertIn("本次未发送EF", self.app.message)
        self.assertIn("2002", self.app.message)
        for _ in range(10):
            self.app.poll()
        self.assertEqual(len(self.backend.requests), 1)

    def test_fd_only_failure_and_ef_unknown_are_distinct(self):
        for admitted, text in ((0, "本次未发送EF"), (1, "EF结果未知，不重发")):
            self.setUp()
            self.submit()
            self.publish(operation_seq=1, stage=6, phase=4, error=2004,
                         fd_admitted=1, fd_phase=4, ef_admitted=admitted, ef_phase=4)
            self.assertIsNone(self.app.mechanical_pending[1])
            self.assertIn(text, self.app.message)
            self.assertNotIn("已读回", self.app.message)
            for _ in range(10):
                self.backend.snapshots[1].error = 0
                self.app.poll()
                self.assertIn(text, self.app.message)
            self.assertEqual(len(self.backend.requests), 1)

    def test_only_strict_ef_and_readback_confirm_success_persistence_unverified(self):
        for phase, ef_phase, readback in ((4, 4, 0), (2, 2, 0), (2, 4, 1), (2, 2, 1)):
            self.setUp()
            self.submit()
            self.backend.snapshots[1].enabled = 0
            self.backend.snapshots[1].alarm = 1  # Historical host alarm is separate.
            op = self.publish(operation_seq=1, stage=6, phase=phase,
                              fd_admitted=1, fd_phase=4, ef_admitted=1,
                              ef_phase=ef_phase, zero_readback_confirmed=readback)
            success = phase == ef_phase == 2 and readback
            self.assertEqual("机械零反馈已读回" in self.app.message, bool(success))
            self.assertEqual(op.persistence_verified, 0)
            self.assertNotIn("永久", self.app.message)
            self.assertEqual(self.backend.requests, [(1, 15, 0, 1.0, 2)])
            if success:
                self.assertIn("e重新使能，!确认报警", self.app.message)
                receipt = self.app.mechanical_result[1]
                for _ in range(10):
                    self.app.poll()
                self.assertEqual(self.app.mechanical_result[1], receipt)
                from lift_bench.render_views import diagnostic_rows
                text = "\n".join(diagnostic_rows(self.app))
                self.assertIn("FD结果未知 / EF确认", text)
                # Unrelated special diagnostics cannot change retained zero receipt.
                key(self.app, "!")
                self.app.poll()
                self.assertEqual(self.app.mechanical_result[1], receipt)

    def test_deadline_keeps_guard_without_retry_until_native_terminal(self):
        self.submit()
        self.app.mechanical_pending[1]["started"] -= 6
        self.publish(operation_seq=1, stage=3, active=1, fd_admitted=1, fd_phase=4)
        self.assertIn("等待超时，结果未知", self.app.message)
        before = list(self.backend.requests)
        for name in ("m", "e", "!", "f", "z", "r", "p"):
            key(self.app, name)
        self.assertEqual(before, self.backend.requests)
        self.assertIsNotNone(self.app.mechanical_pending[1])
        self.publish(stage=6, active=0, phase=4, error=2004)
        self.assertIsNone(self.app.mechanical_pending[1])
        self.assertIn("本次未发送EF", self.app.mechanical_result[1])

    def test_stop_cancel_quit_keep_sequence_until_terminal_and_no_more_zero(self):
        for name in (" ", "x", "esc", "q"):
            self.setUp()
            self.submit()
            self.publish(operation_seq=1, stage=3, active=1, fd_admitted=1)
            key(self.app, name)
            self.assertIsNotNone(self.app.mechanical_pending[1])
            self.assertTrue(self.app.mechanical_pending[1]["cancelled"])
            self.app.poll()
            self.assertIn("等待操作终态", self.app.mechanical_result[1])
            self.publish(stage=6, active=0, phase=4, error=2005)
            self.assertIsNone(self.app.mechanical_pending[1])
            self.assertIn("本次未发送EF", self.app.mechanical_result[1])
            self.assertEqual(sum(r[1] == 15 for r in self.backend.requests), 1)
            self.assertFalse(any(r[1] in (ENABLE, DISABLE, ACK) for r in self.backend.requests))

    def test_close_observes_terminal_before_destroy_and_release_serializes_mutations(self):
        self.submit()
        self.publish(operation_seq=1, stage=3, active=1, fd_admitted=1)
        # Simulate completion between the last UI tick and Close's gate.
        self.backend.zero_operations[1].active = 0
        self.backend.zero_operations[1].stage = 6
        self.backend.zero_operations[1].phase = 4
        self.backend.zero_operations[1].error = 2005
        self.backend.snapshots[1].enabled = 0
        self.assertTrue(key(self.app, "q"))
        self.assertIsNone(self.app.mechanical_pending[1])
        self.assertIn("本次未发送EF", self.app.mechanical_result[1])
        self.assertEqual(self.backend.destroy_calls, 1)
        self.setUp()
        self.submit()
        self.app.release_started = True
        before = list(self.backend.requests)
        for name in (" ", "x", "q", "m", "enter"):
            key(self.app, name)
        self.assertEqual(self.backend.requests, before)
        self.assertEqual(self.backend.stops, 0)

    def test_direct_zero_has_no_confirmation_page_at_supported_sizes(self):
        for cols,rows in ((80,24),(60,20)):
            self.setUp();self.app.cols,self.app.rows=cols,rows
            key(self.app,'m');self.app.poll()
            lines=self.app.build().to_lines();linear=''.join(x.strip() for x in lines)
            self.assertEqual(self.app.view,'main')
            self.assertEqual(self.backend.requests,[(1,MECHANICAL_ZERO_WITH_CAPTURE,0,1.,2)])
            self.assertNotIn('y 确认执行',linear)
            self.assertIn('机械设零已入队',linear)
            self.assertEqual(len(lines),rows)


class ZeroAbiTests(unittest.TestCase):
    def test_independent_layout_and_cached_query_contract(self):
        self.assertEqual([C.sizeof(t) for t in (Config, Snapshot, Diagnostics, MotionState, ZeroOperation)],
                         [1704, 200, 120, 96, 112])
        self.assertEqual(ZeroOperation.error.offset, 28)
        self.assertEqual(ZeroOperation.operation_seq.offset, 72)
        backend = Backend.__new__(Backend)
        backend.library, backend.handle = MagicMock(), 123
        def query(handle, axis, ptr):
            op = C.cast(ptr, C.POINTER(ZeroOperation)).contents
            self.assertEqual((handle, axis, op.size, op.abi_version), (123, 1, 112, 1))
            op.operation_seq, op.phase = 9, 4
            return 0
        backend.library.km3_lift_bench_zero_operation.side_effect = query
        self.assertEqual(backend.zero_operation(1).operation_seq, 9)
        for invalid in (-1, 2**32, True, 1.0, None):
            with self.assertRaises(ValueError):
                backend.zero_operation(invalid)
        backend.library.km3_lift_bench_zero_operation.side_effect = None
        backend.library.km3_lift_bench_zero_operation.return_value = 1001
        with self.assertRaisesRegex(RuntimeError, "1001"):
            backend.zero_operation(1)


@unittest.skipUnless(os.environ.get("KM3_LIFT_TEST_LIBRARY"), "explicit host DSO mock library required")
class NativeZeroWorkflowTests(unittest.TestCase):
    def test_actual_native_enabled_capture_zero_keeps_disabled_without_motion(self):
        with tempfile.TemporaryDirectory() as directory:
            settings = dict(DEFAULTS, node_a=1, joint_b=1)
            backend = Backend(os.environ["KM3_LIFT_TEST_LIBRARY"], settings, directory, mock=True)
            app = BenchApp(settings, lambda: backend, mock=True, rows=24, cols=80)
            def wait(predicate, label):
                deadline = time.monotonic()+4
                while time.monotonic() < deadline:
                    app.poll()
                    if predicate():
                        return
                    time.sleep(.01)
                self.fail(label + ": " + app.message)
            try:
                key(app, "enter")
                wait(lambda: all(s and s.fresh for s in app.snaps), "mock initial feedback")
                self.assertEqual(backend.zero_operation(0).applicable, 0)
                key(app, "2")
                key(app, "e")
                wait(lambda: app.snaps[1].enabled, "mock B enabled")
                before = backend.zero_operation(1).operation_seq
                key(app, "m")
                self.assertEqual(app.view,"main")
                for _ in range(3): key(app,"enter");key(app,"y");app.poll()
                wait(lambda: app.mechanical_pending[1] is None, "mock zero terminal")
                op = backend.zero_operation(1)
                self.assertEqual((op.operation_seq, op.active, op.stage, op.phase), (before+1, 0, 6, 2))
                self.assertEqual((op.used_capture, op.fd_admitted, op.ef_admitted,
                                  op.ef_phase, op.zero_readback_confirmed, op.persistence_verified),
                                 (1, 1, 1, 2, 1, 0))
                self.assertFalse(backend.snapshot(1).enabled)
                self.assertIn("机械零反馈已读回", app.message)
                receipt = app.mechanical_result[1]
                for _ in range(15):
                    app.poll()
                    time.sleep(.01)
                self.assertEqual(app.mechanical_result[1], receipt)
                frames = [json.loads(row) for row in (Path(directory)/"B"/"frames.jsonl").read_text().splitlines()]
                operations = [json.loads(row) for row in (Path(directory)/"B"/"operations.jsonl").read_text().splitlines()]
                counts = dict(FD=0, EF=0, FC=0, control=0)
                for row in frames:
                    if row.get("direction") != "TX" or row["mono_us"] < op.fd_mono_us:
                        continue
                    slot = bytes.fromhex(row["bytes"])[2:12]
                    if slot[:9] == b"\xff"*9 and slot[9] in (0xFD, 0xEF, 0xFC):
                        counts[{0xFD: "FD", 0xEF: "EF", 0xFC: "FC"}[slot[9]]] += 1
                    else:
                        counts["control"] += 1
                self.assertEqual(counts, dict(FD=1, EF=1, FC=0, control=0))
                self.assertEqual(sum(row.get("action") == 15 for row in operations), 1)
                self.assertFalse(any(row.get("action") in (4, 6, 7, 8, 10, 11) for row in operations))
                target = os.environ.get("KM3_LIFT_UI_EVIDENCE")
                if target:
                    target = Path(target)
                    target.mkdir(parents=True, exist_ok=True)
                    (target/"native-zero-operations.json").write_text(json.dumps(operations, indent=2)+"\n")
                    (target/"native-zero-frames.json").write_text(json.dumps(frames, indent=2)+"\n")
                    (target/"native-zero-receipt.json").write_text(json.dumps({name: getattr(op, name) for name, _ in ZeroOperation._fields_}, indent=2)+"\n")
                    (target/"native-zero-counts.json").write_text(json.dumps(counts, indent=2)+"\n")
                key(app, "q")
                wait(lambda: app.exit_ready, "mock close after mechanical zero")
            finally:
                if backend.handle:
                    backend.destroy()  # Mock only: no USB, SDK or physical device.


if __name__ == "__main__":
    unittest.main()
