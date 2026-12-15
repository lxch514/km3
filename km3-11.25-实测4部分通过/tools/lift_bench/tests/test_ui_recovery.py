"""Fault injection at UI boundaries; no transport or native session is opened."""
import tempfile
from pathlib import Path
import unittest
from unittest.mock import MagicMock

from test_multi_ui import fixture, key
from test_app import FakeBackend
from lift_bench.abi import DEFAULTS, DISABLE, EXECUTE
from lift_bench.app import BenchApp
from lift_bench.multi_app import MultiBenchApp
from lift_bench.log_summary import summarize


class RecoveryTests(unittest.TestCase):
    def test_failed_invalidation_never_admits_new_member_operation(self):
        for operation in ("e", "z", "c", "range"):
            with self.subTest(operation=operation):
                app,backend=fixture()
                if operation == "c":
                    key(app,"c");app.editor="6"
                backend.invalidate=MagicMock(side_effect=RuntimeError("invalidate code 2004"))
                if operation == "range":
                    app._set_range((0,1),-10,10)
                else:
                    key(app,"enter" if operation == "c" else operation)
                self.assertEqual(backend.requests,[])
                self.assertEqual(backend.ranges,[])
                self.assertTrue(app.native_fault)
                key(app," ");self.assertEqual(backend.stops,1)

    def test_stop_all_partial_rejection_never_claims_all_rejected(self):
        app, backend = fixture()
        backend.stop_all=MagicMock(return_value=2004)
        key(app," ")
        self.assertIn("全部停止请求未全部受理",app.message)
        self.assertIn("2004",app.message)
        self.assertIn("逐台结果未知/待核对",app.message)
        backend.request_code=2002;key(app,"x")
        self.assertIn("本台停止请求未受理",app.message)
        self.assertIn("2002",app.message)
        backend=FakeBackend();backend.stop_all=MagicMock(return_value=2004)
        app=BenchApp(dict(DEFAULTS),lambda:backend,cols=80,rows=24)
        key(app,"enter");app.poll();key(app,"q")
        self.assertIn("全部停止请求未全部受理",app.message)
        self.assertIn("2004",app.message)
        self.assertTrue(app.exiting)

    def test_discovery_query_exception_keeps_owner_and_cancel_reachable(self):
        app = MultiBenchApp(dict(DEFAULTS), None, cols=80, rows=24)
        app.started_discovery = True
        discovery = app.discovery = MagicMock()
        discovery.poll.side_effect = RuntimeError("discovery code 1001")
        app.poll()
        self.assertIs(app.discovery, discovery)
        self.assertIn("1001", app.native_error)
        key(app, "q")
        self.assertTrue(app.exiting)
        discovery.cancel.assert_called()
        self.assertFalse(app.exit_ready)

    def test_key_query_exception_locks_motion_but_stop_and_exit_remain(self):
        app, backend = fixture()
        backend.member_snapshot = MagicMock(side_effect=RuntimeError("member code 2004"))
        key(app, "r")
        self.assertIs(app.backend, backend)
        self.assertIn("2004", app.native_error)
        key(app, "e")
        self.assertEqual(backend.requests, [])
        key(app, " ")
        self.assertEqual(backend.stops, 1)
        key(app, "q")
        self.assertTrue(app.exiting)

    def test_destroy_exception_retains_owner_until_explicit_retry(self):
        app, backend = fixture()
        backend.destroy = MagicMock(side_effect=[RuntimeError("destroy code 1001"), None])
        app.exiting = True
        app._finish_multi_close()
        app.pool.shutdown(wait=True)
        app._collect_multi_task()
        self.assertIs(app.backend, backend)
        self.assertFalse(app.exit_ready)
        self.assertIn("1001", app.message)
        backend.close_code = 0
        # A fresh explicit q retries cleanup, without another factory/open.
        app.pool = None
        key(app, "q")
        app.pool.shutdown(wait=True)
        app._collect_multi_task()
        self.assertIsNone(app.backend)
        self.assertTrue(app.exit_ready)
        self.assertEqual(backend.destroy.call_count, 2)

    def test_logger_error_visible_without_backend_and_on_modal_and_floor(self):
        app = MultiBenchApp(dict(DEFAULTS), None, cols=39, rows=10)
        app.started_discovery = True
        app.logger = MagicMock()
        app.logger.status.return_value = dict(errors=2, dropped=3)
        app.poll()
        self.assertIn("错误2/丢弃3", app.log_error)
        for size in ((39, 10), (60, 20), (80, 24)):
            app.cols, app.rows = size
            app.view, app.confirm_action, app.confirm_stage = "confirm", "release_unknown", 2
            self.assertIn("日志异常", "\n".join(app.build().to_lines()))

    def test_bad_utf8_json_row_is_counted_and_next_row_survives(self):
        with tempfile.TemporaryDirectory() as directory:
            (Path(directory)/"ui-events.jsonl").write_bytes(
                b'{"event":"result","message":"bad\xff"}\n'
                b'{"event":"zero_finished","result":0}\n')
            text = summarize(directory)
            self.assertIn("坏行或坏文件: 1", text)
            self.assertIn("zero_finished", text)
            self.assertNotIn("bad", text)

    def test_floor_exit_disable_direct_key_is_visible_and_reachable(self):
        app, backend = fixture({0:[],1:[1,4]}, size=(39,10)); app.model=1
        key(app,'q'); key(app,'d')
        self.assertEqual(app.view,'exit')
        self.assertEqual(backend.requests,[(1,1,DISABLE,0,1.,2)])
        frame='\n'.join(app.build().to_lines())
        for phrase in ('ID1','FD断线圈','无机械制动','负载可能下落','d直接失能'):
            self.assertIn(phrase,frame)
        for _ in range(3): key(app,'enter'); key(app,'y')
        self.assertEqual(len(backend.requests),1)
        self.assertIs(app.backend,backend)

    def test_direct_actions_submit_once_and_repeated_confirmation_keys_are_inert(self):
        for action in ('m','D','d','v'):
            app,backend=fixture(); key(app,action)
            self.assertEqual(len(backend.requests),1,action)
            self.assertNotIn(app.view,('confirm','mechanical'))
            for _ in range(8): key(app,'enter'); key(app,'y'); app.poll()
            self.assertEqual(len(backend.requests),1,action)
        app,backend=fixture(); key(app,'r');app.editor='2';key(app,'enter')
        backend.finish_review(0);app.poll()
        for _ in range(8):key(app,'enter');key(app,'y')
        self.assertEqual(backend.executes,[(0,1)])

    def test_absolute_and_group_review_ignore_enter_and_repeated_y_is_one_ticket(self):
        for grouped in (False, True):
            app, backend = fixture()
            if grouped: key(app, "g")
            key(app, "p");app.editor="2";key(app,"enter")
            self.assertEqual(len(backend.reviews), 1)
            ticket = app.review_state['ticket']
            expected = [dict(row) for row in backend.reviews[0][2]]
            self.assertEqual([row['id'] for row in expected], [1, 7] if grouped else [1])
            self.assertTrue(all(not row['relative'] and row['value'] == 2 for row in expected))
            if grouped:
                self.assertEqual(app.review_state['keys'], ((0, 1), (0, 7)))
                key(app,"R")
                self.assertEqual(app.review_state['ticket'], ticket)
            backend.finish_review(0);app.poll()
            self.assertEqual(app.view,"main")
            self.assertEqual(app.executions[0]['targets'], expected)
            self.assertEqual(len(app.executions[0]['frozen']), 2 if grouped else 1)
            for _ in range(8):key(app,"enter")
            self.assertEqual(backend.executes, [(0,ticket)])
            for _ in range(8):
                key(app,"y")
                if grouped: key(app,"R")
            self.assertEqual(len(backend.reviews), 1)
            self.assertEqual(backend.executes,[(0,ticket)])

    def test_default_review_and_mutator_exception_cannot_replay_y(self):
        backend = FakeBackend()
        app = BenchApp(dict(DEFAULTS), lambda: backend, cols=80, rows=24)
        key(app,"enter");app.poll()
        app._review(7,.2);backend.snapshots[0].review_ready=1
        backend.action_results[0][7]=(1,0)
        app.poll()
        for _ in range(8):key(app,"enter");key(app,"y")
        self.assertEqual([row[1] for row in backend.requests],[7,EXECUTE])
        backend.request=MagicMock(side_effect=RuntimeError("mutator code 1001"))
        key(app,"d");key(app,"enter");key(app,"y");key(app,"y")
        self.assertEqual(backend.request.call_count,1)
        self.assertEqual(app.confirm_stage,0)
        self.assertIs(app.backend,backend)

    def test_default_entry_repeated_enter_never_executes(self):
        backend = FakeBackend()
        app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: backend, cols=80, rows=24)
        key(app, "enter"); app.poll(); key(app, "m")
        for _ in range(8): key(app, "enter")
        self.assertEqual(len(backend.requests), 1)
        key(app, "y"); key(app, "y")
        self.assertEqual(len(backend.requests), 1)

    def test_default_discovery_and_poll_query_errors_keep_stop_owner(self):
        for source in ("discovery", "snapshot"):
            backend = FakeBackend()
            app = BenchApp(dict(DEFAULTS), lambda: backend, cols=80, rows=24)
            if source == "discovery":
                app.discovery = MagicMock()
                app.discovery.poll.side_effect = RuntimeError("poll code 1001")
                app.poll()
                self.assertIsNotNone(app.discovery)
                key(app, "q")
                app.discovery.cancel.assert_called()
            else:
                key(app, "enter"); app.poll()
                backend.snapshot = MagicMock(side_effect=RuntimeError("snapshot code 1001"))
                app.poll()
                self.assertIs(app.backend, backend)
                key(app, "e"); self.assertEqual(backend.requests, [])
                key(app, " "); self.assertEqual(backend.stops, 1)
                key(app, "q"); self.assertTrue(app.exiting)
            self.assertIn("1001", app.native_error)
            self.assertFalse(app.exit_ready)

    def test_failed_invalidation_does_not_block_stop_or_exit_disable(self):
        app, backend = fixture()
        backend.invalidate = MagicMock(side_effect=RuntimeError("invalidate code 2004"))
        key(app, " ")
        self.assertEqual(backend.stops, 1)
        key(app, "q"); key(app, "d")
        self.assertEqual(app.view, "exit")
        key(app, "enter"); key(app, "y")
        self.assertEqual(backend.requests[-1][:3], (0, 1, DISABLE))
        self.assertIn("2004", app.native_error)

    def test_default_async_destroy_failure_retains_owner_until_retry(self):
        backend = FakeBackend()
        backend.snapshots[1].enabled = 0
        backend.destroy = MagicMock(side_effect=[RuntimeError("destroy code 1001"), None])
        app = BenchApp(dict(DEFAULTS), lambda: backend, cols=80, rows=24, async_backend=True)
        app.backend, app.view = backend, "main"
        app.poll(); key(app, "q")
        app.pool.shutdown(wait=True); app._collect_task()
        self.assertIs(app.backend, backend)
        self.assertTrue(app.cleanup_failed)
        self.assertFalse(app.exit_ready)
        app.pool = None; key(app, "q")
        app.pool.shutdown(wait=True); app._collect_task()
        self.assertTrue(app.exit_ready)
        self.assertIsNone(app.backend)
        self.assertEqual(backend.destroy.call_count, 2)

    def test_logger_close_failure_retains_logger_without_destroying_backend_again(self):
        app, backend = fixture()
        logger = app.logger = MagicMock()
        logger.record.return_value = True
        logger.close.side_effect = [OSError("disk 1001"), dict(worker_alive=False, errors=0, pending=0, dropped=0)]
        app.exiting = True; app._finish_multi_close()
        app.pool.shutdown(wait=True)
        # Collect destroy on a fresh worker slot, then collect logger failure.
        app.pool = None; app._collect_multi_task()
        app.pool.shutdown(wait=True); app._collect_multi_task()
        self.assertIsNone(app.backend)
        self.assertIs(app.logger, logger)
        self.assertFalse(app.exit_ready)
        self.assertTrue(app.cleanup_failed)
        app.pool = None; key(app, "q")
        app.pool.shutdown(wait=True); app._collect_multi_task()
        self.assertTrue(app.exit_ready)
        self.assertIsNone(app.logger)
        self.assertEqual(backend.destroys, 1)
        self.assertEqual(logger.close.call_count, 2)

    def test_record_failure_stays_visible_through_all_pages(self):
        app, backend = fixture()
        logger = app.logger = MagicMock()
        logger.record.return_value = False
        logger.status.return_value = {}
        app._record("injected")
        for size in ((39,10), (60,20), (80,24)):
            for view in ("main", "help", "confirm", "edit", "review_wait", "discovery", "opening"):
                app.cols, app.rows = size
                app.view = view
                app.confirm_action, app.confirm_stage = "release_unknown", 2
                app.edit_key, app.edit_kind = (0,1), "c"
                app.poll()
                self.assertIn("日志异常", "\n".join(app.build().to_lines()), (size,view))
        key(app, " "); self.assertEqual(backend.stops, 1)

    def test_floor_all_b_and_unknown_release_direct_keys_keep_native_boundaries(self):
        app,backend=fixture({0:[120,121,122,123,124,125,126,127],1:[1,2,3,4,5,6]},size=(39,10))
        key(app,'q'); key(app,'D')
        self.assertEqual(backend.requests,[('acquire',1,2)])
        self.assertEqual(set(app.pending_actions),{(1,i) for i in range(1,7)})
        for i in range(1,7):backend.results[(1,i,17)]=(1,2004)
        for member in backend.snapshots.values():member.motion.resource_release_eligible=1
        app.poll();self.assertTrue(app.release_eligible())
        app.cols,app.rows=38,9; key(app,'u');self.assertEqual(backend.releases,0)
        app.cols,app.rows=39,10;key(app,'u')
        app.pool.shutdown(wait=True);app._collect_multi_task()
        self.assertEqual(backend.releases,1)
        self.assertTrue(app.release_started)
        self.assertIn('结果未知','\n'.join(app.build().to_lines()))

    def test_default_floor_resize_cannot_submit_hidden_motion_and_exit_disable_is_direct(self):
        backend=FakeBackend(); app=BenchApp(dict(DEFAULTS,node_a=1,joint_b=1),lambda:backend,cols=80,rows=24)
        key(app,'enter');app.poll();key(app,'r');app.editor='1'
        app.cols,app.rows=39,10;key(app,'enter');key(app,'y')
        self.assertEqual(backend.requests,[])
        key(app,'esc');key(app,'q');key(app,'2');key(app,'d')
        self.assertEqual(app.view,'exit')
        self.assertEqual(backend.requests,[(1,DISABLE,0,1.,2)])
        self.assertIn('无机械制动','\n'.join(app.build().to_lines()))
        key(app,'enter');key(app,'y');self.assertEqual(len(backend.requests),1)

    def test_direct_zero_preserves_current_session_numeric_bounds(self):
        app,backend=fixture(); original=bytes(app.effective[(0,1)])
        key(app,'m');self.assertEqual(backend.requests,[(0,1,10,0,1.,2)])
        self.assertEqual(bytes(app.effective[(0,1)]),original)
        backend.results[(0,1,10)]=(1,0);app.poll()
        key(app,'z')
        self.assertIn('重新核对当前软件范围',app.message)
        self.assertEqual(bytes(app.effective[(0,1)]),original)
        backend.results[(0,1,4)]=(1,0);app.poll()
        key(app,'c')
        text=''.join(x.strip() for x in app.build().to_lines())
        self.assertIn('重新核对当前软件范围',text)
        self.assertIn('607D仍独立有效',text)


if __name__ == "__main__":
    unittest.main()
