"""Debug-only B motion modes: atomic native configuration, direct UI, no persistence."""
import copy
import ctypes as C
import os
from pathlib import Path
import tempfile
import time
import unittest
from unittest.mock import patch

from lift_bench.abi import DEFAULTS, NativePositionState, Config, Snapshot, Diagnostics, MotionState
from lift_bench.multi_abi import (BMotionModeState, BMotionModeRequest, BMotionModeMember,
                                 MultiBackend, MemberExecution)
from lift_bench.multi_app import MultiBenchApp
from lift_bench.multi_render import b_mode_label, page_rows, precision_values
from test_multi_ui import key
from test_debug_mode import debug_fixture
import test_multi_native as native_cases
from tui import _display_width


def fixture(size=(80, 24)):
    app, fake = debug_fixture(size)
    fake.modes = {i: BMotionModeState(size=C.sizeof(BMotionModeState), abi_version=1,
                                   speed_deg_s=5.729577951, max_step_deg=.05729577951,
                                   generation=1) for i in (1, 4)}
    fake.mode_calls = []
    fake.mode_result = 0
    fake.b_motion_mode = lambda i: copy.copy(fake.modes[i])
    def submit(rows):
        fake.mode_calls.append(copy.deepcopy(rows))
        if not fake.mode_result:
            for row in rows:
                fake.modes[row['id']].pending = 1
        return fake.mode_result
    fake.set_b_motion_mode = submit
    app.poll()
    return app, fake


def complete(app, fake, result=0):
    for row in fake.mode_calls[-1]:
        state = fake.modes[row['id']]
        if not result:
            for name in ('mode', 'speed_deg_s', 'max_step_deg'):
                setattr(state, name, row[name])
        state.pending, state.result = 0, result
        state.completion += 1
        state.generation += 1
    app.poll()


class MotionModeUiTests(unittest.TestCase):
    def precision_fixture(self):
        app, fake = fixture()
        k = (1, 1)
        app.motion_targets[k] = dict(absolute=1., state='执行已提交', ticket=8,
                                     intent_created_us=100)
        app.member_executions[k] = MemberExecution(ticket=8)
        member = app.members[k]
        member.admitted, member.first_start_tx_us = 1, 200
        member.state.position, member.state.feedback_us = .5, 300
        member.diagnostics.feedback_mono_us = member.diagnostics.matched_reply_mono_us = 300
        member.diagnostics.observation_source = 2
        app.native_positions[k] = NativePositionState(valid=1, applicable=1, target_sent=1,
            requested_target_deg=1., quantized_final_deg=1.)
        app.b_motion_modes[k] = BMotionModeState(mode=1, reference_sent=1,
            reference_complete=1, final_goal_deg=1., final_reference_tx_us=400)
        return app, k, member

    def test_precision_waits_for_strict_final_reference_reply_including_outside_tolerance(self):
        app, k, member = self.precision_fixture()
        # Same publication: final target sent but cached match is an intermediate ACK.
        self.assertEqual(precision_values(app, k), (1., 1., None))
        for timestamp in (0, 200, 300, 400, 401):
            member.state.feedback_us = member.diagnostics.feedback_mono_us = timestamp
            member.diagnostics.matched_reply_mono_us = timestamp
            self.assertEqual(precision_values(app, k)[2], -.5 if timestamp > 400 else None)
        self.assertFalse(app.b_motion_modes[k].arrival_observed)

    def test_precision_debug_missing_or_unsynchronized_mode_cache_fails_closed(self):
        app, k, member = self.precision_fixture()
        mode = app.b_motion_modes.pop(k)
        self.assertIsNone(precision_values(app, k)[2])
        app.b_motion_modes[k] = mode
        # New execution/member/native query, old mode query from the prior intent.
        app.motion_targets[k]['intent_created_us'] = 500
        member.first_start_tx_us = 600
        member.state.feedback_us = member.diagnostics.feedback_mono_us = 700
        member.diagnostics.matched_reply_mono_us = 700
        mode.mode = 0  # old native mode must not bypass the debug time boundary
        self.assertIsNone(precision_values(app, k)[2])
        mode.mode, mode.final_reference_tx_us = 1, 800
        self.assertIsNone(precision_values(app, k)[2])
        member.state.feedback_us = member.diagnostics.feedback_mono_us = 801
        member.diagnostics.matched_reply_mono_us = 801
        self.assertEqual(precision_values(app, k)[2], -.5)
        # A normal native UI still uses its existing first-send guard only.
        app.debug_mode = False
        app.b_motion_modes.clear()
        self.assertEqual(precision_values(app, k)[2], -.5)

    def test_precision_final_reply_retains_ticket_source_freshness_and_unknown_guards(self):
        mutations = (
            lambda a, k, m: setattr(a.member_executions[k], 'ticket', 9),
            lambda a, k, m: a.motion_targets[k].update(state='结果未知'),
            lambda a, k, m: a.motion_targets[k].update(state='执行失败'),
            lambda a, k, m: a.motion_targets[k].update(intent_created_us=None),
            lambda a, k, m: setattr(m.diagnostics, 'observation_source', 1),  # MID0
            lambda a, k, m: setattr(m.diagnostics, 'observation_source', 3),  # special
            lambda a, k, m: setattr(m.diagnostics, 'feedback_mono_us', 402),
            lambda a, k, m: setattr(m.state, 'feedback_us', 402),
            lambda a, k, m: setattr(m.state, 'fresh', 0),
            lambda a, k, m: setattr(m.state, 'fault', 1),
            lambda a, k, m: setattr(m.state, 'error', 2004),
            lambda a, k, m: setattr(a, 'native_fault', 'unknown'),
            lambda a, k, m: setattr(a.b_motion_modes[k], 'reference_complete', 0),
            lambda a, k, m: setattr(a.b_motion_modes[k], 'reference_sent', 0),
            lambda a, k, m: setattr(a.b_motion_modes[k], 'final_reference_tx_us', 0),
            lambda a, k, m: setattr(a.b_motion_modes[k], 'final_goal_deg', 2),
        )
        for index, mutate in enumerate(mutations):
            with self.subTest(case=index):
                app, k, member = self.precision_fixture()
                member.state.feedback_us = member.diagnostics.feedback_mono_us = 401
                member.diagnostics.matched_reply_mono_us = 401
                self.assertEqual(precision_values(app, k)[2], -.5)
                mutate(app, k, member)
                self.assertIsNone(precision_values(app, k)[2])

    def test_abi_layout_keeps_old_pods_and_final_reference_time_is_additive(self):
        self.assertEqual(C.sizeof(BMotionModeState), 104)
        self.assertEqual(BMotionModeState.final_reference_tx_us.offset, 96)
        for pod, size in ((Config, 1704), (Snapshot, 200), (Diagnostics, 120),
                          (MotionState, 96), (NativePositionState, 104),
                          (BMotionModeMember, 24), (BMotionModeRequest, 160)):
            self.assertEqual(C.sizeof(pod), size)

    def test_mode_query_rejects_old_size_and_nonboolean_reference_cache(self):
        backend = MultiBackend.__new__(MultiBackend)
        backend.debug_mode, backend.handle = True, 1
        class Library:
            update = {}
            def km3_lift_multi_b_motion_mode(self, handle, identity, output):
                state = output._obj
                state.speed_deg_s, state.max_step_deg = 4., .05
                for name, value in self.update.items():
                    setattr(state, name, value)
                return 0
        backend.library = Library()
        self.assertEqual(backend.b_motion_mode(1).size, 104)
        for fields in (dict(size=96), dict(reference_sent=2),
                       dict(reference_complete=2), dict(arrival_observed=2)):
            backend.library.update = fields
            with self.subTest(fields=fields), self.assertRaises(RuntimeError):
                backend.b_motion_mode(1)

    def test_group_toggle_freezes_ids_actual_cache_and_mixed_selection(self):
        app, fake = fixture()
        app.group_mode = True
        key(app, 'h')
        self.assertEqual([row['id'] for row in fake.mode_calls[0]], [1, 4])
        self.assertEqual([row['mode'] for row in fake.mode_calls[0]], [1, 1])
        self.assertEqual(b_mode_label(app), '原生位置')
        key(app, 'j'); key(app, 'h'); key(app, 's')
        self.assertEqual(app.group_members[1], {1, 4})
        self.assertEqual(len(fake.mode_calls), 1)
        complete(app, fake)
        self.assertEqual(b_mode_label(app), '主机步进')
        app.group_mode = False
        key(app, 'h'); complete(app, fake)
        app.group_mode = True
        self.assertEqual(b_mode_label(app), '模式混合')
        key(app, 'h')
        self.assertEqual([row['mode'] for row in fake.mode_calls[-1]], [1, 1])
        complete(app, fake)
        key(app, 'h'); complete(app, fake)
        self.assertEqual(b_mode_label(app), '原生位置')
        self.assertEqual(fake.requests, [])

    def test_empty_group_missing_cache_and_normal_do_not_submit(self):
        for kind in ('empty', 'missing', 'normal'):
            app, fake = fixture()
            app.group_mode = True
            if kind == 'empty': app.group_members[1].clear()
            elif kind == 'missing': app.b_motion_modes.pop((1, 4))
            else: app.debug_mode = False
            key(app, 'h')
            self.assertFalse(fake.mode_calls)

    def test_s_w_preserve_each_other_and_manual_a_step_not_persisted(self):
        app, fake = fixture()
        app.group_mode = True
        key(app, 's')
        self.assertNotEqual(app.view, 'edit')  # native offers no false speed limit
        key(app, 'h'); complete(app, fake)
        fake.modes[4].max_step_deg = .04
        app.poll()
        manual = dict(app.steps)
        with patch.object(app, '_settings_saved') as persisted:
            key(app, 's'); app.editor = '4'; key(app, 'enter')
            self.assertEqual([r['speed_deg_s'] for r in fake.mode_calls[-1]], [4, 4])
            self.assertEqual([r['max_step_deg'] for r in fake.mode_calls[-1]], [.05729577951, .04])
            complete(app, fake)
            key(app, 'w'); app.editor = '.03'; key(app, 'enter')
            self.assertEqual([r['max_step_deg'] for r in fake.mode_calls[-1]], [.03, .03])
            complete(app, fake)
            persisted.assert_not_called()
        self.assertEqual(app.steps, manual)
        for raw in ('0', '-1', 'nan', 'inf'):
            before = len(fake.mode_calls)
            key(app, 'w'); app.editor = raw; key(app, 'enter')
            self.assertEqual(len(fake.mode_calls), before)
            self.assertEqual(app.view, 'edit')
            key(app, 'esc')

    def test_s_w_default_roundtrip_and_ctrl_u_follow_real_key_events(self):
        app, fake = fixture()
        speed, step = 5.729577951308233, .057295779513082325
        for state in fake.modes.values():
            state.speed_deg_s, state.max_step_deg = speed, step
        app.poll()
        app.group_mode = True
        manual = dict(app.steps)
        key(app, 'h'); complete(app, fake)
        with patch.object(app, '_settings_saved') as persisted:
            for hotkey, field, original in (('s', 'speed_deg_s', speed),
                                             ('w', 'max_step_deg', step)):
                key(app, hotkey)
                self.assertEqual(float(app.editor), original)
                key(app, 'enter')  # unchanged real cache must remain admissible
                self.assertEqual([row[field] for row in fake.mode_calls[-1]], [original, original])
                complete(app, fake)
            for hotkey, field, text, expected in (('s', 'speed_deg_s', '4', 4.),
                                                   ('w', 'max_step_deg', '.05', .05)):
                key(app, hotkey)
                self.assertTrue(app.editor)
                app.dispatch_key('ctrl-u', 21)
                self.assertEqual(app.editor, '')
                for character in text:
                    key(app, character)
                self.assertEqual(app.editor, text)
                key(app, 'enter')
                self.assertEqual([row[field] for row in fake.mode_calls[-1]], [expected, expected])
                complete(app, fake)
            persisted.assert_not_called()
        self.assertEqual(app.steps, manual)

    def test_terminal_rejection_unknown_and_escape_never_retry(self):
        app, fake = fixture()
        key(app, 'h'); complete(app, fake, 2005)
        self.assertIn('未应用', app.message)
        self.assertEqual(b_mode_label(app), '原生位置')
        key(app, 'h')
        app.motion_mode_pending['started'] -= 10
        app.poll()
        self.assertIn('未知', app.message)
        key(app, 'esc')
        for _ in range(5): app.poll()
        self.assertEqual(len(fake.mode_calls), 2)
        key(app, ' ')
        self.assertGreater(fake.stops, 0)
        complete(app, fake, 2004)
        self.assertIsNone(app.motion_mode_pending)

    def test_all_viewports_show_per_member_native_modes_and_direct_keys(self):
        evidence = os.environ.get('KM3_LIFT_STEP_RENDER_EVIDENCE')
        for cols, rows in ((60, 20), (80, 24), (120, 32)):
            app, fake = fixture((cols, rows))
            fake.modes[4].mode = 1
            app.poll()
            text = '\n'.join(app.build().to_lines())
            self.assertTrue(all(_display_width(line) == cols for line in text.splitlines()))
            self.assertIn('原生', text); self.assertIn('步进', text)
            self.assertIn('[h]', text)
            if evidence:
                path = Path(evidence); path.mkdir(parents=True, exist_ok=True)
                (path/('%dx%d.txt' % (cols, rows))).write_text(text+'\n')
            app.group_mode = True
            self.assertIn('模式混合', '\n'.join(app.build().to_lines()))
            app.group_mode = False
            app.cursor[1] = 4
            key(app, 'w')
            self.assertEqual(app.view, 'edit')
            self.assertIn('每帧', '\n'.join(page_rows(app)))


@unittest.skipUnless(os.environ.get('KM3_LIFT_MULTI_TEST_LIBRARY'), 'explicit host mock DSO required')
class NativeMotionModeTests(unittest.TestCase):
    wait = native_cases.NativeMultiUiTests.wait
    finish = native_cases.NativeMultiUiTests.finish
    _finish = native_cases.NativeMultiUiTests._finish
    action = native_cases.NativeMultiUiTests.action
    edit = native_cases.NativeMultiUiTests.edit

    def test_real_dso_group_host_reference_then_native_and_restart_default(self):
        members = {0: [], 1: [dict(id=i, scale=1., minimum=-1., maximum=1.) for i in (1, 4)]}
        with tempfile.TemporaryDirectory() as root:
            backend = MultiBackend(os.environ['KM3_LIFT_MULTI_TEST_LIBRARY'], dict(DEFAULTS), members,
                                   root, mock=True, powered_b_mask=9, debug_mode=True)
            app = MultiBenchApp(dict(DEFAULTS), lambda *_: backend, mock=True, debug_mode=True)
            app.backend = backend; app.started_discovery = True; app.view = 'main'; app.model = 1
            app.working = {0: set(), 1: {1, 4}}; app.group_members = {0: set(), 1: {1, 4}}
            app.cursor = {0: None, 1: 1}; app._test_root = Path(root)
            for i in (1, 4):
                app.speeds[(1, i)] = 1.; app.steps[(1, i)] = .2; app.receipts[(1, i)] = ''
            try:
                self.wait(app, lambda: app._startup_capture_attempted and not app.pending_actions and
                          all(app.members.get((1, i)) and app.members[(1, i)].state.online for i in (1, 4)), 'capture')
                for i in (1, 4):
                    app.cursor[1] = i; self.action(app, 'e')
                self.wait(app, lambda: all(app.members[(1, i)].motion.stationary_observed for i in (1, 4)), 'stable')
                app.group_mode = True
                key(app, 'h')
                self.wait(app, lambda: app.motion_mode_pending is None, 'group mode finish')
                self.assertEqual([backend.b_motion_mode(i).mode for i in (1, 4)], [1, 1])
                manual = dict(app.steps)
                for hotkey, field in (('s', 'speed_deg_s'), ('w', 'max_step_deg')):
                    original = getattr(backend.b_motion_mode(1), field)
                    key(app, hotkey)
                    self.assertEqual(float(app.editor), original)
                    key(app, 'enter')
                    self.wait(app, lambda: app.motion_mode_pending is None, 'unchanged default '+hotkey)
                    for i in (1, 4):
                        actual = backend.b_motion_mode(i)
                        self.assertEqual(actual.result, 0)
                        self.assertEqual(getattr(actual, field), original)
                for hotkey, field, text, expected in (('s', 'speed_deg_s', '4', 4.),
                                                      ('w', 'max_step_deg', '.05', .05)):
                    key(app, hotkey)
                    app.dispatch_key('ctrl-u', 21)
                    self.assertEqual(app.editor, '')
                    for character in text:
                        key(app, character)
                    key(app, 'enter')
                    self.wait(app, lambda: app.motion_mode_pending is None, 'typed group '+hotkey)
                    for i in (1, 4):
                        actual = backend.b_motion_mode(i)
                        self.assertEqual(actual.result, 0)
                        self.assertEqual(getattr(actual, field), expected)
                self.assertEqual(app.steps, manual)
                self.edit(app, 'p', 1)
                self.wait(app, lambda: not app.executions and app.view != 'review_wait', 'host step final')
                for i in (1, 4):
                    mode = backend.b_motion_mode(i)
                    self.assertEqual((mode.mode, mode.reference_complete, mode.arrival_observed), (1, 1, 1))
                    self.assertEqual(mode.speed_deg_s, 4)
                    self.assertEqual(mode.max_step_deg, .05)
                    self.assertGreater(mode.final_reference_tx_us, app.motion_targets[(1, i)]['intent_created_us'])
                    self.assertGreater(app.members[(1, i)].diagnostics.matched_reply_mono_us,
                                       mode.final_reference_tx_us)
                    self.assertIsNotNone(precision_values(app, (1, i))[2])
                key(app, 'h')
                self.wait(app, lambda: app.motion_mode_pending is None, 'native mode finish')
                self.assertEqual([backend.b_motion_mode(i).mode for i in (1, 4)], [0, 0])
                self.edit(app, 'p', 2)
                self.wait(app, lambda: not app.executions and app.view != 'review_wait', 'native final')
                self.assertEqual(C.sizeof(BMotionModeState), 104)
                self.assertEqual(C.sizeof(BMotionModeRequest), 160)
                self.assertEqual(C.sizeof(BMotionModeMember), 24)
            finally:
                self.finish(app, backend)
