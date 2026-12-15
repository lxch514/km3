"""Manual B debug policy: offline ABI, frozen group gains and truthful display."""
import contextlib
import copy
import ctypes as C
import io
import os
from pathlib import Path
import tempfile
import time
import unittest
from concurrent.futures import Future
from unittest.mock import patch

from lift_bench import __main__ as cli
from lift_bench.abi import DEFAULTS, NativePositionState
from lift_bench.multi_abi import (MultiBackend, MemberExecution, BDebugPolicy,
                                 BDebugPolicyState, MultiConfig, BMotionModeState)
from lift_bench.multi_app import MultiBenchApp
from lift_bench.multi_render import precision_values, page_rows
from lift_bench.state import MemberState
from test_multi_ui import fixture, key
from test_persistence import tuning_features, drain
import test_multi_native as native_cases
from tui import _display_width


def debug_fixture(size=(80, 24)):
    app, fake = fixture({0: [7], 1: [1, 4]}, size)
    app.debug_mode = True
    app.model = 1
    tuning_features(fake)
    fake.tunings[(1, 1)].kp, fake.tunings[(1, 1)].torque_limit_nm = 11, 2.1
    fake.tunings[(1, 4)].kp, fake.tunings[(1, 4)].torque_limit_nm = 22, 3.5
    for member in fake.snapshots.values():
        member.motion.stationary_observed = 1
    app.poll()
    return app, fake


def finish_tuning(app, fake, result=0):
    model, ident, kp, kd, torque = fake.tuning_calls[-1]
    if not result:
        tuning = fake.tunings[(model, ident)]
        tuning.kp, tuning.kd, tuning.torque_limit_nm = kp, kd, torque
    seq = fake.action_result(model, ident, 20)[0]
    fake.results[(model, ident, 20)] = seq + 1, result
    app.poll()


class DebugModeTests(unittest.TestCase):
    def test_debug_cli_implies_multi_readonly_once_and_no_logs(self):
        with tempfile.TemporaryDirectory() as root, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(cli.main(['--debug', '--mock', '--once', '--log-root', root]), 0)
            self.assertEqual(list(Path(root).iterdir()), [])
        self.assertIn('B调试', out.getvalue())
        self.assertIn('软件限位关闭', out.getvalue())
        self.assertIn('主机扭矩上限关闭', out.getvalue())
        self.assertIn('A保持普通限制', out.getvalue())

    def test_group_two_field_gains_freeze_each_budget_and_persist_only_confirmed(self):
        app, fake = debug_fixture()
        app.group_mode = True
        with tempfile.TemporaryDirectory() as root:
            app.member_state = MemberState(Path(root)/'state.json')
            self.addCleanup(lambda: drain(app.member_state))
            key(app, 'k')
            self.assertEqual(app.editor, '11,0.2')
            app.editor = '450,0.3'
            key(app, 'enter')
            self.assertEqual(fake.tuning_calls, [(1, 1, 450, .3, 2.1)])
            self.assertEqual(app.member_state.member((1, 1)), {})
            # A later cache change cannot replace the frozen member proposal.
            app.p65_tunings[(1, 4)].torque_limit_nm = 99
            finish_tuning(app, fake)
            self.assertEqual(fake.tuning_calls[-1], (1, 4, 450, .3, 3.5))
            self.assertEqual(app.member_state.member((1, 1))['kp'], 450)
            self.assertEqual(app.member_state.member((1, 4)), {})
            finish_tuning(app, fake, 2005)
            self.assertIsNone(app.bulk)
            self.assertIn('部分完成', app.message)
            self.assertIn('ID4 失败', app.message)
            self.assertEqual(app.member_state.member((1, 4)), {})
            drain(app.member_state)

    def test_empty_group_and_missing_any_cache_never_submit(self):
        for missing in (None, (1, 4)):
            app, fake = debug_fixture()
            app.group_mode = True
            if missing:
                del app.p65_tunings[missing]
            else:
                app.group_members[1] = set()
            key(app, 'k')
            self.assertNotEqual(app.view, 'edit')
            self.assertEqual(fake.tuning_calls, [])

    def test_prefill_uses_selected_member_when_cursor_is_outside_debug_group(self):
        app, fake = debug_fixture()
        app.group_mode = True
        app.group_members[1] = {4}
        del app.p65_tunings[(1, 1)]
        key(app, 'k')
        self.assertEqual(app.editor, '22,0.2')
        self.assertIn('预填ID4', '\n'.join(page_rows(app)))

    def test_normal_three_field_editor_keeps_cursor_source_and_budget(self):
        app, fake = debug_fixture()
        app.debug_mode = False
        app.group_mode = True
        app.cursor[1] = 4
        key(app, 'k')
        self.assertEqual(app.editor, '22,0.2,3.5')
        app.editor = '30,.4,4'
        key(app, 'enter')
        self.assertEqual(fake.tuning_calls[0], (1, 1, 30, .4, 4))

    def test_stop_cancels_unsubmitted_members_and_unknown_never_retries(self):
        for stop in (False, True):
            app, fake = debug_fixture()
            app.group_mode = True
            key(app, 'k'); app.editor = '400,.4'; key(app, 'enter')
            if stop:
                key(app, ' ')
                finish_tuning(app, fake)
            else:
                finish_tuning(app, fake, 2004)
            for _ in range(4):
                app.poll()
            self.assertEqual(len(fake.tuning_calls), 1)
            self.assertIsNone(app.bulk)
            self.assertIn('ID4 未提交', app.message)

    def test_invalid_gains_preserve_editor_and_do_not_submit(self):
        for raw in ('0,.3', '1e-6,.3', '500,1e-6', '501,.3', '20,nan', '20,inf', '20,.3,5'):
            app, fake = debug_fixture()
            key(app, 'k'); app.editor = raw; key(app, 'enter')
            self.assertEqual(fake.tuning_calls, [], raw)
            self.assertEqual(app.view, 'edit', raw)

    def test_precision_is_per_member_and_requires_same_current_strict_reply(self):
        app, fake = debug_fixture()
        for ident, target, actual in ((1, 10, 10.25), (4, 20, 19.5)):
            k = 1, ident
            app.motion_targets[k] = dict(absolute=target, state='完成已确认', ticket=8, intent_created_us=100)
            app.member_executions[k] = MemberExecution(ticket=8)
            m = app.members[k]
            m.admitted, m.first_start_tx_us = 1, 200
            m.state.position, m.state.feedback_us = actual, 300
            m.diagnostics.feedback_mono_us = m.diagnostics.matched_reply_mono_us = 300
            m.diagnostics.observation_source = 2
            app.native_positions[k] = NativePositionState(valid=1, applicable=1, target_sent=1,
                requested_target_deg=target, quantized_final_deg=target+.01)
            app.b_motion_modes[k] = BMotionModeState(mode=0, reference_sent=1,
                reference_complete=1, final_goal_deg=target+.01, final_reference_tx_us=200)
        self.assertEqual(precision_values(app, (1, 1)), (10, 10.01, .25))
        self.assertEqual(precision_values(app, (1, 4)), (20, 20.01, -.5))
        m = app.members[(1, 1)]
        for attribute, value in (('fresh', 0), ('error', 2004)):
            old = getattr(m.state, attribute); setattr(m.state, attribute, value)
            self.assertIsNone(precision_values(app, (1, 1))[2])
            setattr(m.state, attribute, old)
        m.diagnostics.observation_source = 1  # new MID0 must not use old matched time
        m.state.feedback_us = m.diagnostics.feedback_mono_us = 301
        self.assertIsNone(precision_values(app, (1, 1))[2])
        m.diagnostics.observation_source = 2
        m.state.feedback_us = m.diagnostics.feedback_mono_us = 300
        app.motion_targets[(1, 1)]['ticket'] = 9  # repeated same target, not yet sent
        self.assertIsNone(precision_values(app, (1, 1))[2])
        app.member_executions[(1, 1)].ticket = 9
        app.motion_targets[(1, 1)]['intent_created_us'] = 400
        self.assertIsNone(precision_values(app, (1, 1))[2])
        app.motion_targets[(1, 4)]['state'] = '结果未知'
        self.assertIsNone(precision_values(app, (1, 4))[2])

    def test_debug_frames_keep_policy_gains_and_each_member_visible(self):
        output = os.environ.get('KM3_LIFT_DEBUG_RENDER_EVIDENCE')
        for cols, rows in ((60, 20), (80, 24), (120, 32)):
            app, fake = debug_fixture((cols, rows))
            lines = app.build().to_lines()
            text = '\n'.join(lines)
            self.assertEqual(len(lines), rows)
            self.assertTrue(all(_display_width(line) == cols for line in lines))
            for part in ('B调试', '软件限位关闭', '主机扭矩上限关闭', '反馈-请求', '11/0.2', '22/0.2', 'B / ID1', 'B / ID4'):
                self.assertIn(part, text)
            if output:
                path = Path(output); path.mkdir(parents=True, exist_ok=True)
                (path/('%dx%d.txt' % (cols, rows))).write_text(text+'\n')

    def test_policy_query_failure_keeps_created_backend_and_blocks_new_control(self):
        app, fake = debug_fixture()
        app.backend = None
        app.speeds.clear(); app.steps.clear(); app.receipts.clear()
        future = Future(); future.set_result(fake)
        app.task, app.task_kind = future, 'multi_backend'
        fake.verify_debug_policy = lambda: (_ for _ in ()).throw(RuntimeError('policy read failed'))
        app.poll()
        self.assertIs(app.backend, fake)
        self.assertTrue(app.native_fault)
        self.assertEqual(fake.destroys, 0)
        self.assertFalse(any(row[0] == 'acquire' for row in fake.requests))
        self.assertEqual(len(app.build().to_lines()), app.rows)


@unittest.skipUnless(os.environ.get('KM3_LIFT_MULTI_TEST_LIBRARY'), 'explicit native mock library required')
class NativeDebugTests(unittest.TestCase):
    wait = native_cases.NativeMultiUiTests.wait
    finish = native_cases.NativeMultiUiTests.finish
    _finish = native_cases.NativeMultiUiTests._finish
    action = native_cases.NativeMultiUiTests.action
    edit = native_cases.NativeMultiUiTests.edit

    def test_native_debug_factory_policy_and_two_motor_target(self):
        with tempfile.TemporaryDirectory() as root:
            members = {0: [], 1: [dict(id=i, scale=1., minimum=-1., maximum=1.) for i in (1, 4)]}
            initial = {(1, 1): dict(kp=450., kd=.2, torque_limit_nm=2.1),
                       (1, 4): dict(kp=500., kd=.3, torque_limit_nm=3.5)}
            backend = MultiBackend(os.environ['KM3_LIFT_MULTI_TEST_LIBRARY'], dict(DEFAULTS), members,
                root, mock=True, powered_b_mask=9, member_settings=initial, debug_mode=True)
            app = MultiBenchApp(dict(DEFAULTS), lambda *_: backend, mock=True, debug_mode=True, cols=80, rows=24)
            app.backend = backend; app.started_discovery = True; app.view = 'main'; app.model = 1
            app.working = {0: set(), 1: {1, 4}}; app.group_members = {0: set(), 1: {1, 4}}
            app.cursor = {0: None, 1: 1}; app._test_root = Path(root)
            for ident in (1, 4):
                app.speeds[(1, ident)] = 1.; app.steps[(1, ident)] = .2; app.receipts[(1, ident)] = ''
            try:
                policy = backend.verify_debug_policy()
                self.assertEqual((policy.software_position_limits_enabled, policy.host_torque_limit_enabled), (0, 0))
                self.wait(app, lambda: app.startup_acquisition_state == 'succeeded' or
                          (app._startup_capture_attempted and not app.pending_actions and
                           all(app.members.get((1, i)) and app.members[(1, i)].state.online for i in (1, 4))), 'initial capture')
                for ident in (1, 4):
                    app.cursor[1] = ident
                    self.action(app, 'e')
                app.group_mode = True
                self.edit(app, 'p', 200)
                self.wait(app, lambda: app.view != 'review_wait', 'debug target admitted')
                self.wait(app, lambda: not app.executions, 'debug target finished')
                for ident, kp in ((1, 450), (4, 500)):
                    native = backend.native_position(1, ident)
                    self.assertEqual((native.requested_target_deg, native.target_sent, native.kp), (200, 1, kp))
                    self.assertEqual(backend.p65_tuning(1, ident).torque_limit_nm, initial[(1, ident)]['torque_limit_nm'])
                self.assertEqual(C.sizeof(BDebugPolicy), 16)
                self.assertEqual(C.sizeof(BDebugPolicyState), 16)
                self.assertEqual(C.sizeof(MultiConfig), 2176)
            finally:
                self.finish(app, backend)
