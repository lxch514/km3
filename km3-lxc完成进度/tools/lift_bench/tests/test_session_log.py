import json
import tempfile
import threading
import unittest
from pathlib import Path

from lift_bench.session_log import SessionLog
from lift_bench.log_summary import summarize


class SessionLogTests(unittest.TestCase):
    def test_order_validation_and_close(self):
        with tempfile.TemporaryDirectory() as d:
            log = SessionLog(d, {"source_sha": "abc", "members": [1, 2]})
            self.assertTrue(log.record("请求", value=1.5))
            self.assertFalse(log.record("bad", value=float("nan")))
            self.assertFalse(log.record("bad", value=object()))
            status = log.close(2)
            self.assertFalse(status["worker_alive"])
            self.assertEqual((status["written"], status["dropped"], status["pending"]), (2, 2, 0))
            rows = [json.loads(x) for x in (Path(d) / "ui-events.jsonl").read_text().splitlines()]
            self.assertEqual([r["event_seq"] for r in rows], [1, 2])
            self.assertEqual(rows[1]["event"], "请求")
            self.assertEqual(json.loads((Path(d) / "ui-session.json").read_text())["metadata"]["config_sha"], "unknown")
            self.assertFalse(log.record("after_close"))

    def test_rotation_retains_recent_events(self):
        with tempfile.TemporaryDirectory() as d:
            log = SessionLog(d, {}, max_bytes=800, max_files=2)
            for n in range(12):
                self.assertTrue(log.record("item", n=n, text="x" * 60))
            self.assertFalse(log.close(2)["worker_alive"])
            files = list(Path(d).glob("ui-events.jsonl*"))
            self.assertEqual(len(files), 2)
            rows = [json.loads(x) for p in files for x in p.read_text().splitlines()]
            self.assertEqual(max(r.get("n", -1) for r in rows), 11)
            self.assertTrue((Path(d) / "ui-session.json").exists())

    def test_queue_full_and_bounded_close(self):
        gate = threading.Event()
        class Delayed(SessionLog):
            def _run(self):
                gate.wait()
                super()._run()
        with tempfile.TemporaryDirectory() as d:
            log = Delayed(d, {}, queue_size=1)
            self.assertFalse(log.record("stop"))
            state = log.close(0.01)
            self.assertTrue(state["worker_alive"])
            self.assertEqual((state["pending"], state["dropped"]), (1, 1))
            gate.set()
            self.assertEqual(log.close(2)["pending"], 0)

    def test_io_failure_visible(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "file"
            path.write_text("not a directory")
            log = SessionLog(path, {})
            log.record("stop")
            state = log.close(2)
            self.assertGreaterEqual(state["errors"], 1)
            self.assertGreaterEqual(state["dropped"], 1)
            self.assertEqual(state["pending"], 0)
            self.assertTrue(state["last_error"])

    def test_summary_tolerates_bad_tail_and_missing_metadata(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "ui-events.jsonl"
            p.write_text('{"event":"zero_finished","result":0}\n{"event":"review_rejected","reason":"忙"}\n{"event":"resource_unknown"}\n{"bad":', encoding="utf-8")
            text = summarize(d)
            self.assertIn("机械零最近事件", text)
            self.assertIn("忙", text)
            self.assertIn("resource_unknown", text)
            self.assertIn("坏行或坏文件: 1", text)
            self.assertIn("缺失文件: 2", text)


if __name__ == "__main__":
    unittest.main()
