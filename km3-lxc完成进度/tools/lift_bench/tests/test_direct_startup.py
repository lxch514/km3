"""Direct interaction and request-only B feedback; fake backend, no hardware."""
import unittest
import time
from concurrent.futures import Future
from unittest.mock import MagicMock

from lift_bench.abi import DEFAULTS, ENABLE, ENABLE_WITH_CAPTURE
from lift_bench.app import BenchApp
from lift_bench.render_views import detail
from lift_bench.multi_render import member_rows
from test_app import FakeBackend
from test_multi_ui import fixture, key


class DirectStartupTests(unittest.TestCase):
    def initial_b(self):
        app, fake = fixture({0: [], 1: [1, 2, 3, 4]})
        app.model = 1
        for k, member in fake.snapshots.items():
            member.state.online = member.state.fresh = member.state.enabled = 0
            member.state.error = 2001
            member.state.feedback_us = 0
            fake.fault_statuses[k].valid = fake.fault_statuses[k].fresh = 0
        app.poll()
        return app, fake

    def test_request_only_b_initial_cache_is_unknown_not_failed_transport(self):
        app, fake = self.initial_b()
        self.assertEqual(app.connection_state, 'connecting')
        self.assertEqual(fake.requests, [])
        frame = '\n'.join(app.build().to_lines())
        self.assertIn('未采集/状态未知', frame)
        self.assertIn('D可手动重采', frame)
        self.assertIn('待采集', frame)
        self.assertNotIn('USB/CAN通信不可用', frame)
        app.view = 'diagnostics'
        rows = '\n'.join(member_rows(app, (1, 1)))
        self.assertIn('使能状态未知', rows)
        self.assertIn('位置/速度未知', rows)
        self.assertIn('未采集/状态未知', rows)
        self.assertNotIn('USB/CAN通信不可用', rows)

    def test_initial_multi_b_enable_waits_for_explicit_all_b_capture(self):
        app, fake = self.initial_b()
        key(app, 'e')
        self.assertEqual(fake.requests, [])
        self.assertEqual(app.view, 'main')
        self.assertIn('使能未提交', app.message)
        self.assertIn('ID2,3,4尚未采集', app.message)
        self.assertIn('启动采集未完成，D可手动重采', app.message)
        self.assertNotIn('USB/CAN通信不可用', app.message)
        for _ in range(4): key(app, 'enter'); key(app, 'y'); app.poll()
        self.assertEqual(fake.requests, [])
        self.assertTrue(all(not m.state.fresh for m in app.members.values()))

    def test_initial_b_explicit_D_acquires_all_registered_ids_once(self):
        app, fake = self.initial_b()
        key(app, 'D')
        self.assertEqual(fake.requests, [('acquire', 1, 2)])
        self.assertEqual(set(app.pending_actions), {(1, i) for i in (1, 2, 3, 4)})
        for _ in range(4): key(app, 'enter'); key(app, 'y'); app.poll()
        self.assertEqual(fake.requests, [('acquire', 1, 2)])
        self.assertTrue(all(not m.state.fresh for m in app.members.values()))

    def test_explicit_all_b_feedback_then_current_enable_submits_once(self):
        app, fake = self.initial_b()
        app.logger = MagicMock()
        key(app, 'D')
        self.assertEqual(fake.requests, [('acquire', 1, 2)])
        # Only simulated replies update the cache; a D request itself never does.
        for k, member in fake.snapshots.items():
            member.state.online = member.state.fresh = 1
            member.state.enabled = member.state.error = 0
            member.state.feedback_us = 1
            fake.fault_statuses[k].valid = fake.fault_statuses[k].fresh = 1
            fake.results[(*k, 17)] = (1, 0)
        app.poll()
        self.assertFalse(app.pending_actions)
        key(app, 'e')
        self.assertEqual(fake.requests, [('acquire', 1, 2), (1, 1, ENABLE, 0, 1., 0)])
        for _ in range(4): key(app, 'enter'); key(app, 'y'); app.poll()
        self.assertEqual(len(fake.requests), 2)
        self.assertIn((1, 1), app.pending_actions)
        records = [c for c in app.logger.record.call_args_list if c.args[0] == 'action_submitted']
        self.assertEqual(len(records), 1)
        self.assertEqual(records[0].kwargs['interaction_policy'], 'direct')
        self.assertEqual(records[0].kwargs['confirmations_semantics'], 'legacy_abi_adapter')

    def test_single_b_in_multi_session_can_capture_directly(self):
        app, fake = fixture({0: [], 1: [1]})
        app.model = 1
        member = fake.snapshots[(1, 1)]
        member.state.online = member.state.fresh = member.state.feedback_us = 0
        member.state.error = 2001
        fake.fault_statuses[(1, 1)].valid = fake.fault_statuses[(1, 1)].fresh = 0
        app.poll(); key(app, 'e')
        self.assertEqual(fake.requests, [(1, 1, ENABLE_WITH_CAPTURE, 0, 1., 2)])
        for _ in range(3): key(app, 'enter'); key(app, 'y'); app.poll()
        self.assertEqual(len(fake.requests), 1)
        self.assertFalse(app.members[(1, 1)].state.fresh)

    def test_all_b_disabled_feedback_can_age_before_explicit_current_capture(self):
        app, fake = self.initial_b()
        key(app, 'D')
        for k, member in fake.snapshots.items():
            # D's reply was observed in this session, then aged past the TTL.
            member.state.online = member.state.fresh = member.state.enabled = 0
            member.state.feedback_us = 1
            member.state.error = 2004
            fake.results[(*k, 17)] = (1, 0)
        app.poll()
        self.assertFalse(app._uncaptured_b_siblings((1, 1)))
        key(app, 'e')
        self.assertEqual(fake.requests, [('acquire', 1, 2), (1, 1, ENABLE_WITH_CAPTURE, 0, 1., 2)])
        for _ in range(4): key(app, 'enter'); key(app, 'y'); app.poll()
        self.assertEqual(len(fake.requests), 2)
        self.assertTrue(all(not member.state.fresh for member in app.members.values()))

    def test_single_stale_capture_accepts_timeout_but_preserves_transport_and_data_guards(self):
        for error, quarantined, allowed in ((2004, 0, True), (2003, 0, False), (2004, 1, False)):
            fake = FakeBackend()
            app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: fake, mock=True, rows=24, cols=80)
            key(app, 'enter'); app.poll(); key(app, '2')
            state, fault = fake.snapshots[1], fake.fault_statuses[1]
            state.online = state.fresh = 0
            state.feedback_us, state.error = 1, error
            fault.valid = fault.fresh = 0
            fault.transport_quarantined = quarantined
            app.poll(); key(app, 'e')
            self.assertEqual(fake.requests, [(1, ENABLE_WITH_CAPTURE, 0, 1., 2)] if allowed else [])
            self.assertFalse(app.snaps[1].fresh)

    def test_actual_quarantine_remains_visible_and_blocks_enable_capture(self):
        app, fake = self.initial_b()
        for fault in fake.fault_statuses.values(): fault.transport_quarantined = 1
        app.poll(); key(app, 'e')
        self.assertEqual(fake.requests, [])
        self.assertEqual(app.connection_state, 'failed')
        self.assertIn('USB/CAN通信不可用', '\n'.join(app.build().to_lines()))

    def test_single_initial_b_capture_has_same_direct_policy_and_no_fake_feedback(self):
        fake = FakeBackend()
        app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: fake, mock=True, rows=24, cols=80)
        key(app, 'enter'); app.poll(); key(app, '2')
        s, fault = fake.snapshots[1], fake.fault_statuses[1]
        s.online = s.fresh = s.enabled = s.feedback_us = 0
        s.error = 2001; fault.valid = fault.fresh = 0
        app.poll()
        rows = '\n'.join(detail(app))
        self.assertIn('未采集/状态未知', rows)
        self.assertNotIn('上次观测失能', rows)
        key(app, 'e'); key(app, 'enter'); key(app, 'y')
        self.assertEqual(fake.requests, [(1, ENABLE_WITH_CAPTURE, 0, 1., 2)])
        self.assertFalse(app.snaps[1].fresh)


class AutomaticStartupTests(unittest.TestCase):
    def cold_multi(self, *, code=0, busy=False, quarantine=False, stop=False, exiting=False):
        app, fake = fixture({0: [], 1: [1, 2, 3, 4]})
        app.model = 1
        app.logger = MagicMock()
        fake.request_code = code
        for k, member in fake.snapshots.items():
            member.state.online = member.state.fresh = member.state.enabled = 0
            member.state.feedback_us = 0
            member.state.error = 2001
            member.state.busy = int(busy)
            fake.fault_statuses[k].valid = fake.fault_statuses[k].fresh = 0
            fake.fault_statuses[k].transport_quarantined = int(quarantine)
        # Deliver the completed factory exactly as the normal and --no-tui
        # shared poll loop does; no discovery snapshot supplies this feedback.
        app.backend = None
        app.stop_when_open, app.exiting = stop, exiting
        app.task = Future(); app.task_kind = 'multi_backend'; app.task.set_result(fake)
        app.poll()
        return app, fake

    def finish_multi(self, app, fake, result=0):
        for k, member in fake.snapshots.items():
            fake.results[(*k, 17)] = (1, result)
            if result == 0:
                member.state.online = member.state.fresh = 1
                member.state.feedback_us = 1
                member.state.enabled = member.state.error = 0
        app.poll()

    def test_cold_four_b_are_automatically_acquired_once_without_enable(self):
        app, fake = self.cold_multi()
        self.assertEqual(fake.requests, [('acquire', 1, 2)])
        self.assertEqual(app.startup_acquisition_state, 'submitted')
        self.assertEqual(set(app.pending_actions), {(1, i) for i in (1, 2, 3, 4)})
        self.assertTrue(all(not m.state.fresh for m in app.members.values()))
        self.assertIn('自动采集', '\n'.join(app.build().to_lines()))
        for _ in range(8): app.poll(); key(app, 'enter'); key(app, 'y')
        self.assertEqual(fake.requests, [('acquire', 1, 2)])
        self.finish_multi(app, fake)
        self.assertEqual(app.startup_acquisition_state, 'satisfied')
        self.assertTrue(all(not m.state.enabled for m in app.members.values()))
        events = [c for c in app.logger.record.call_args_list if c.args[0] == 'p65_acquire_submitted']
        self.assertEqual(len(events), 1)
        self.assertEqual(events[0].kwargs['source'], 'startup')
        self.assertEqual(events[0].kwargs['ids'], [1, 2, 3, 4])
        self.assertEqual(events[0].kwargs['admission_rc'], 0)
        self.assertEqual(len([c for c in app.logger.record.call_args_list if c.args[0] == 'startup_acquisition_member_finished']), 4)

    def test_current_fresh_feedback_satisfies_startup_and_later_staleness_never_repeats_fd(self):
        app, fake = fixture({0: [], 1: [1, 2, 3, 4]})
        self.assertEqual(app.startup_acquisition_state, 'satisfied')
        self.assertEqual(fake.requests, [])
        for member in fake.snapshots.values(): member.state.online = member.state.fresh = 0
        for _ in range(8): app.poll()
        self.assertEqual(fake.requests, [])
        cold, owner = self.cold_multi(); self.finish_multi(cold, owner)
        for member in owner.snapshots.values():
            member.state.online = member.state.fresh = 0; member.state.error = 2004
        for _ in range(8): cold.poll()
        self.assertEqual(owner.requests, [('acquire', 1, 2)])
        key(cold, 'e')
        self.assertEqual(owner.requests[-1], (1, 1, ENABLE_WITH_CAPTURE, 0, 1., 2))

    def test_quarantine_exit_and_stop_cancel_automatic_attempt_without_retry(self):
        for options in ({'quarantine': True}, {'stop': True}, {'exiting': True}):
            app, fake = self.cold_multi(**options)
            self.assertEqual(fake.requests, [], options)
            self.assertIn(app.startup_acquisition_state, ('failed', 'cancelled'))
            for fault in fake.fault_statuses.values(): fault.transport_quarantined = 0
            app.exiting = False; app._startup_capture_cancelled = False
            for _ in range(5): app.poll()
            self.assertEqual(fake.requests, [], options)

    def test_initial_busy_waits_then_attempts_once_or_times_out_without_retry(self):
        app, fake = self.cold_multi(busy=True)
        self.assertEqual(fake.requests, [])
        for _ in range(3): app.poll()
        for member in fake.snapshots.values(): member.state.busy = 0
        app.poll(); self.assertEqual(fake.requests, [('acquire', 1, 2)])
        app, fake = self.cold_multi(busy=True)
        app.startup_acquisition_started -= 6; app.poll()
        self.assertEqual(app.startup_acquisition_state, 'failed')
        self.assertIn('初始化等待超时', app.message)
        for member in fake.snapshots.values(): member.state.busy = 0
        for _ in range(3): app.poll()
        self.assertEqual(fake.requests, [])

    def test_admission_failure_and_unknown_result_do_not_retry_or_fake_freshness(self):
        app, fake = self.cold_multi(code=2002)
        self.assertEqual(app.startup_acquisition_state, 'failed')
        fake.request_code = 0
        for _ in range(4): app.poll()
        self.assertEqual(fake.requests, [('acquire', 1, 2)])
        app, fake = self.cold_multi()
        for pending in app.pending_actions.values(): pending['started'] -= 6
        app.poll()
        self.assertEqual(app.startup_acquisition_state, 'failed')
        self.assertIsNotNone(app.startup_acquisition_pending)
        self.assertEqual(len(app.pending_actions), 4)
        self.assertTrue(all(not m.state.fresh for m in app.members.values()))
        self.assertIn('自动采集未完成', app.b_capture_hint((1, 1)))
        for _ in range(4): app.poll()
        self.assertEqual(fake.requests, [('acquire', 1, 2)])
        self.assertEqual(len([c for c in app.logger.record.call_args_list if c.args[0] == 'startup_acquisition_unknown']), 1)
        self.finish_multi(app, fake, 2004)
        self.assertEqual(app.startup_acquisition_state, 'failed')
        self.assertFalse(app.pending_actions)
        key(app, 'D')
        self.assertEqual(fake.requests, [('acquire', 1, 2), ('acquire', 2, 2)])

    def test_new_control_owner_rearms_one_attempt(self):
        app, first = self.cold_multi(code=2002)
        from test_multi_ui import FakeMulti
        second = FakeMulti({0: [], 1: [1, 2, 3, 4]})
        for member in second.snapshots.values():
            member.state.online = member.state.fresh = member.state.feedback_us = 0
            member.state.error = 2001
        app.backend = None
        app.task = Future(); app.task_kind = 'multi_backend'; app.task.set_result(second)
        app.poll()
        self.assertEqual(first.requests, [('acquire', 1, 2)])
        self.assertEqual(second.requests, [('acquire', 2, 2)])
        for _ in range(4): app.poll()
        self.assertEqual(len(second.requests), 1)

    def cold_single(self, asynchronous=False):
        fake = FakeBackend()
        fake.snapshots[1].online = fake.snapshots[1].fresh = fake.snapshots[1].feedback_us = 0
        fake.snapshots[1].enabled = 0; fake.snapshots[1].error = 2001
        fake.fault_statuses[1].valid = fake.fault_statuses[1].fresh = 0
        app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: fake, mock=True, rows=24, cols=80)
        if asynchronous:
            app.task = Future(); app.task_kind = 'backend'; app.task.set_result(fake)
        else:
            key(app, 'enter')
        app.poll()
        return app, fake

    def test_single_sync_and_async_use_one_existing_disable_and_wait_for_new_feedback(self):
        for asynchronous in (False, True):
            app, fake = self.cold_single(asynchronous)
            self.assertEqual(fake.requests, [(1, 3, 0, 1., 2)])
            self.assertEqual(app.axis, 0)
            fake.action_results[1][3] = (1, 0)
            for _ in range(4): app.poll()
            self.assertEqual(app.startup_acquisition_state, 'submitted')
            self.assertFalse(app.snaps[1].fresh)
            fake.snapshots[1].online = fake.snapshots[1].fresh = 1
            fake.snapshots[1].feedback_us = 2
            app.poll(); self.assertEqual(app.startup_acquisition_state, 'satisfied')
            fake.snapshots[1].online = fake.snapshots[1].fresh = 0
            for _ in range(3): app.poll()
            self.assertEqual(fake.requests, [(1, 3, 0, 1., 2)])

    def test_single_unknown_result_retains_factual_failure_without_retry(self):
        app, fake = self.cold_single()
        app.startup_acquisition_pending['started'] -= 6
        app.poll()
        self.assertEqual(app.startup_acquisition_state, 'failed')
        self.assertFalse(app.snaps[1].fresh)
        for _ in range(4): app.poll()
        self.assertEqual(fake.requests, [(1, 3, 0, 1., 2)])
