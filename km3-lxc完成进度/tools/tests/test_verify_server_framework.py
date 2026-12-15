"""Offline regression checks for real-core command evidence; no processes or DB."""
import contextlib
import io
import json
from pathlib import Path
import queue
import sys
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/testing"))
from verify_server_framework import Run


COMMAND_ID = "01a1db0c-cdb7-7cf9-9d04-16e8c182d40f"


def state(status, command_id=COMMAND_ID, **extra):
    return "wire-unused", {"type": "command_state", "payload": {
        "command_id": command_id, "status": status, **extra}}


def completed(**data):
    return state("completed", result={"success": True, "data": {
        "execution_state": "confirmed", "completion_basis": "feedback_reached", **data}})


class CoreCommandEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.run = Run.__new__(Run)
        self.run.output = Path(self.directory.name)
        self.run.events = []
        self.run.checks = []
        self.run.postgres = True
        self.run.http = Mock(return_value=(200, {"data": {
            "command_id": COMMAND_ID, "status": "sent"}}))
        self.run.sql = Mock(return_value="[]")
        self.peer = Mock()
        self.peer.closed = threading.Event()
        self.peer.close_code = None
        self.peer.error = None
        self.now = 100.0

    def receive(self, *events):
        pending = iter(events)
        def next_event(kind=None, timeout=5):
            self.assertGreater(timeout, 0)
            self.assertLessEqual(timeout, 6)
            item = next(pending, queue.Empty())
            if isinstance(item, Exception):
                self.now += timeout
                raise item
            self.now += .001
            return item
        self.peer.receive.side_effect = next_event

    def wait(self):
        with patch("verify_server_framework.time.monotonic", side_effect=lambda: self.now), \
                contextlib.redirect_stdout(io.StringIO()):
            return self.run.wait_core_command_result(self.peer, COMMAND_ID, "PRIVATE_TOKEN")

    def evidence(self):
        path = self.run.output / "core-interop-command.json"
        self.assertTrue(path.is_file(), "failure evidence must survive before fixture cleanup")
        return json.loads(path.read_text())

    def test_queue_empty_reports_assertion_at_original_six_second_deadline(self):
        self.receive(state("sent"), queue.Empty())
        with self.assertRaisesRegex(AssertionError, "ACK precedes RESULT"):
            self.wait()
        self.assertLessEqual(self.now, 106.001)
        self.assertEqual(self.evidence()["transitions"], ["sent"])
        self.run.http.assert_called_once_with("GET", "/api/v1/commands/" + COMMAND_ID,
                                              token="PRIVATE_TOKEN")
        self.run.sql.assert_called_once()
        self.assertEqual(self.evidence()["command_snapshot"]["state"]["status"], "sent")

    def test_terminal_failed_without_result_is_reported_immediately(self):
        self.receive(state("sent"), state("failed", error_code="EDEVICE_REJECTED"))
        with self.assertRaisesRegex(AssertionError, "failed.*EDEVICE_REJECTED"):
            self.wait()
        self.assertLess(self.now, 101)
        self.assertEqual(self.peer.receive.call_count, 2)
        self.assertEqual(self.evidence()["transitions"], ["sent", "failed"])
        self.assertEqual(self.evidence()["command_states"][-1]["error_code"], "EDEVICE_REJECTED")

    def test_normal_ack_then_result_retains_original_semantic_assertions(self):
        self.receive(state("acked", command_id="other-command"), state("sent"),
                     state("acked"), completed())
        terminal = self.wait()
        self.assertEqual(terminal["status"], "completed")
        evidence = self.evidence()
        self.assertEqual(evidence["transitions"], ["sent", "acked", "completed"])
        self.assertEqual(len(evidence["command_states"]), 4)
        self.assertEqual(evidence["command_states"][-1]["result"]["data"]["execution_state"],
                         "confirmed")
        self.assertEqual([check["name"] for check in self.run.checks], [
            "actual M2 core ACK precedes RESULT", "actual M2 RT confirmation evidence retained"])
        self.assertTrue(all(check["passed"] for check in self.run.checks))
        self.assertTrue(all(not call.args for call in self.peer.receive.call_args_list),
                        "receive all kinds so error frames remain visible")
        self.run.http.assert_not_called()
        self.run.sql.assert_not_called()

    def test_completed_before_ack_still_fails_without_using_get_to_prove_ack(self):
        self.receive(completed(), state("acked"))
        self.run.http.return_value = (200, {"data": {"command_id": COMMAND_ID,
            "status": "completed", "result": {"success": True, "data": {
                "execution_state": "confirmed", "completion_basis": "feedback_reached"}}}})
        with self.assertRaisesRegex(AssertionError, "ACK precedes RESULT"):
            self.wait()
        self.assertEqual(self.evidence()["transitions"], ["completed"])

    def test_unconfirmed_result_still_fails(self):
        self.receive(state("acked"), completed(completion_basis="unconfirmed"))
        with self.assertRaisesRegex(AssertionError, "confirmation evidence retained"):
            self.wait()
        self.assertFalse(self.run.checks[-1]["passed"])

    def test_closed_peer_error_frame_and_sensitive_values_are_sanitized(self):
        self.peer.close_code = 4001
        self.peer.error = "PRIVATE_TOKEN invalid parse"
        def mark_closed(*args, **kwargs):
            self.now += .1
            self.peer.closed.set()
            return "unused", {"type": "error", "payload": {
                "error_code": "EAUTH", "token": "PRIVATE_TOKEN", "sig": "PRIVATE_SIG"}}
        self.peer.receive.side_effect = mark_closed
        self.run.http.return_value = (200, {"data": {"command_id": COMMAND_ID,
            "status": "failed", "token": "PRIVATE_TOKEN", "sig": "PRIVATE_SIG",
            "result": {"data": {"execution_state": "unknown", "private_key": "PRIVATE_KEY"}}}})
        with self.assertRaises(AssertionError):
            self.wait()
        evidence = self.evidence()
        self.assertTrue(evidence["peer"]["closed"])
        self.assertEqual(evidence["peer"]["close_code"], 4001)
        self.assertTrue(evidence["peer"]["error_present"])
        self.assertEqual(evidence["peer_events"], [{"type": "error", "error_code": "EAUTH"}])
        serialized = json.dumps([evidence, self.run.events, self.run.checks])
        for secret in ("PRIVATE_TOKEN", "PRIVATE_SIG", "PRIVATE_KEY"):
            self.assertNotIn(secret, serialized)

    def test_snapshot_failure_does_not_hide_original_semantic_failure(self):
        self.receive(queue.Empty())
        self.run.http.side_effect = RuntimeError("PRIVATE_TOKEN")
        self.run.sql.side_effect = RuntimeError("PRIVATE_TOKEN")
        with self.assertRaisesRegex(AssertionError, "ACK precedes RESULT"):
            self.wait()
        evidence = self.evidence()
        self.assertEqual(evidence["command_snapshot"]["error_kind"], "RuntimeError")
        self.assertEqual(evidence["audit_snapshot"]["error_kind"], "RuntimeError")
        self.assertNotIn("PRIVATE_TOKEN", json.dumps(evidence))


if __name__ == "__main__":
    unittest.main()
