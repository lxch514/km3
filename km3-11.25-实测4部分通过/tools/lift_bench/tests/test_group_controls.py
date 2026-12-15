"""Selection-first group intents and terminal-driven serial configuration.

The optional native tests use only the explicitly supplied host mock DSO.
"""
import copy
import json
import os
from pathlib import Path
import tempfile
import time
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from test_multi_ui import fixture, key
from test_parameters import features
import test_multi_native as native_cases
from lift_bench.abi import SET_PROFILE, ProfileState
from lift_bench.multi_render import page_rows, group_parameter_rows


def edit(app, kind, text):
    key(app, kind)
    assert app.view == 'edit', app.message
    app.editor = str(text)
    key(app, 'enter')


class GroupControlsTests(unittest.TestCase):
    def make(self, model=0, subset=None):
        app, fake = fixture({0: [1, 2, 3, 4], 1: [1, 2, 3, 4]})
        app.model = model
        app.group_mode = True
        if subset is not None:
            app.group_members[model] = set(subset)
        for member in fake.snapshots.values():
            member.motion.stationary_observed = 1
        app.poll()
        return app, fake

    def finish(self, app, fake, action, result=0):
        active = app.bulk['active']
        old = fake.action_result(*active, action)[0]
        fake.results[(*active, action)] = (old+1, result)
        if action == 16 and not result:
            fake.configs[active].minimum, fake.configs[active].maximum = app.bulk['values']
        if action == SET_PROFILE and not result:
            acceleration, deceleration = app.bulk['values']
            fake.profile_cache[active] = ProfileState(size=56, abi_version=1, source=1,
                acceleration_mm_s2=acceleration, deceleration_mm_s2=deceleration)
        app.poll()

    def test_common_speed_step_subset_and_mixed_cache(self):
        app, fake = self.make(subset=(2, 4))
        app.speeds[(0, 4)] = 3
        self.assertIn('混合', '\n'.join(group_parameter_rows(app)))
        edit(app, 's', .8)
        edit(app, 'a', .25)
        self.assertEqual([app.speeds[(0, i)] for i in range(1, 5)], [1, .8, 1, .8])
        self.assertEqual([app.steps[(0, i)] for i in (2, 4)], [.25, .25])
        self.assertFalse(fake.requests)
        self.assertIn('组选A ID2,4', '\n'.join(page_rows(app)))

    def test_relative_and_absolute_one_input_one_execute_and_no_replay(self):
        for kind in ('r', 'p'):
            app, fake = self.make(subset=(2, 4))
            edit(app, kind, 2)
            self.assertEqual([row['id'] for row in fake.reviews[0][2]], [2, 4])
            self.assertEqual([row['value'] for row in fake.reviews[0][2]], [2, 2])
            self.assertEqual([row['relative'] for row in fake.reviews[0][2]], [kind == 'r']*2)
            fake.finish_review(0)
            app.poll()
            self.assertEqual([row['absolute'] for row in app.executions[0]['frozen']], [4, 6] if kind == 'r' else [2, 2])
            for name in ('enter', 'R', 'enter', 'y'):
                key(app, name)
                app.poll()
            self.assertEqual(len(fake.reviews), 1)
            self.assertEqual(fake.executes, [(0, 1)])

    def test_range_both_orders_serial_all_four_and_per_member_readback(self):
        for model in (0, 1):
            for text in ('20,-20', '-20,20'):
                app, fake = self.make(model)
                edit(app, 'l', text)
                self.assertEqual(fake.ranges, [(model, 1, -20, 20)])
                for identity in range(1, 5):
                    self.assertEqual(len(fake.ranges), identity)
                    self.finish(app, fake, 16)
                self.assertIsNone(app.bulk)
                self.assertEqual([r[1] for r in fake.ranges], [1, 2, 3, 4])
                self.assertTrue(all(app.effective[(model, i)].minimum == -20 for i in range(1, 5)))
                self.assertIn('逐台完成', app.message)

    def test_all_range_preflight_failure_ids_no_admission_and_closed_endpoints(self):
        app, fake = self.make()
        fake.snapshots[(0, 1)].state.position = -200
        fake.snapshots[(0, 2)].state.position = 0
        fake.snapshots[(0, 3)].state.position = 1
        fake.snapshots[(0, 4)].state.position = 2
        app.poll()
        edit(app, 'l', '0,-200')
        self.assertFalse(fake.ranges)
        self.assertIn('ID3', app.message)
        self.assertIn('ID4', app.message)
        app.group_members[0] = {1, 2}
        key(app, 'enter')
        self.assertFalse(fake.ranges)  # Changed frozen editor cannot apply.
        edit(app, 'l', '0,-200')
        self.assertEqual(fake.ranges, [(0, 1, -200, 0)])

    def test_b_stale_or_unstable_member_blocks_entire_range(self):
        for stale in (True, False):
            app, fake = self.make(1)
            fake.snapshots[(1, 4)].state.fresh = 0 if stale else 1
            fake.snapshots[(1, 4)].motion.stationary_observed = 1 if stale else 0
            app.poll()
            edit(app, 'l', '-20,20')
            self.assertFalse(fake.ranges)
            self.assertIn('ID4', app.message)

    def test_profile_serial_actual_terminals_and_partial_results(self):
        app, fake = self.make(subset=(1, 2, 3, 4))
        # Extend the standard fake parameter API to this four-member workset.
        features(fake, True)
        for i in (2, 3, 4):
            fake.profile_cache[(0, i)] = copy.copy(fake.profile_cache[(0, 1)])
            fake.node_cache[(0, i)] = copy.copy(fake.node_cache[(0, 1)])
        app.poll()
        edit(app, 't', '80,120')
        self.assertEqual(fake.profile_calls, [(0, 1, 80, 120)])
        for i in range(1, 5):
            self.assertEqual(len(fake.profile_calls), i)
            self.finish(app, fake, 18, 2005 if i == 2 else 0)
        self.assertIsNone(app.bulk)
        self.assertIn('ID2 失败', app.message)
        self.assertIn('部分完成', app.message)
        self.assertEqual(fake.profile_cache[(0, 2)].acceleration_mm_s2, 50)
        self.assertEqual(fake.profile_cache[(0, 4)].acceleration_mm_s2, 80)

    def test_actions_serial_subset_all_names_and_empty_group(self):
        for name, action in (('e', 1), ('d', 3), ('v', 5), ('z', 4), ('!', 11), ('m', 10)):
            app, fake = self.make(subset=(2, 4))
            key(app, name)
            self.assertEqual([r[:3] for r in fake.requests], [(0, 2, action)])
            self.finish(app, fake, action)
            self.assertEqual([r[:3] for r in fake.requests], [(0, 2, action), (0, 4, action)])
            self.finish(app, fake, action)
            self.assertIsNone(app.bulk)
        for name in ('r', 'p', 's', 'a', 'c', 'l', 't', 'f', 'b', 'e', 'd', 'v', 'z', '!', 'm', 'x'):
            app, fake = self.make(subset=())
            key(app, name)
            self.assertFalse(fake.requests, name)
            self.assertFalse(fake.ranges, name)
            self.assertFalse(fake.reviews, name)
            self.assertIsNone(app.bulk, name)

    def test_group_enable_preflight_failure_does_not_touch_other_members(self):
        app, fake = self.make()
        fake.fault_statuses[(0, 4)].device_fault = 1
        app.poll()
        key(app, 'e')
        self.assertFalse(fake.requests)
        self.assertIn('ID4', app.message)

    def test_b_enable_refreshes_each_first_admission_after_earlier_member_finishes(self):
        app, fake = self.make(1)
        key(app, 'e')
        self.assertEqual([r[:3] for r in fake.requests], [(1, 1, 1)])
        for i in (2, 3, 4):
            fake.snapshots[(1, i)].state.fresh = 0
        self.finish(app, fake, 1)
        for identity in (2, 3, 4):
            self.assertEqual(fake.requests[-1][:3], (1, identity, 14))
            self.finish(app, fake, 14)
        self.assertIsNone(app.bulk)
        self.assertEqual([r[:3] for r in fake.requests], [(1, 1, 1), (1, 2, 14), (1, 3, 14), (1, 4, 14)])
        for _ in range(3):
            app.poll()
        self.assertEqual(len(fake.requests), 4)

    def test_calibration_serial_and_group_id_refuses_broadcast(self):
        app, fake = self.make(subset=(2, 4))
        edit(app, 'c', 5)
        self.finish(app, fake, 9)
        self.finish(app, fake, 9)
        self.assertEqual([(r[1], r[2], r[3]) for r in fake.requests], [(2, 9, 5), (4, 9, 5)])
        key(app, 'n')
        self.assertIn('切单台', app.message)
        self.assertEqual(app.view, 'main')

    def test_profile_cursor_excluded_and_f_b_use_only_frozen_subset(self):
        app, fake = self.make(subset=(2, 4))
        features(fake, True)
        for i in (2, 3, 4):
            fake.profile_cache[(0, i)] = copy.copy(fake.profile_cache[(0, 1)])
            fake.node_cache[(0, i)] = copy.copy(fake.node_cache[(0, 1)])
        app.poll()
        self.assertEqual(app.selected_key, (0, 1))
        key(app, 't')
        self.assertIn('组选ID2,4', '\n'.join(page_rows(app)))
        app.editor = '70,80'
        key(app, 'enter')
        self.finish(app, fake, 18)
        self.finish(app, fake, 18)
        self.assertEqual([row[:2] for row in fake.profile_calls], [(0, 2), (0, 4)])
        self.assertEqual(fake.profile_cache[(0, 1)].acceleration_mm_s2, 50)
        for name in ('f', 'b'):
            key(app, name)
            self.assertEqual([row['id'] for row in fake.reviews[-1][2]], [2, 4])
            self.assertEqual([row['value'] for row in fake.reviews[-1][2]], [.1 if name == 'f' else -.1]*2)
            key(app, 'esc')
            app.poll()

    def test_stop_exit_escape_cancel_remaining_keep_real_receipt_and_selection_frozen(self):
        for name in ('x', ' ', 'q', 'esc'):
            app, fake = self.make(subset=(2, 4))
            edit(app, 'l', '-20,20')
            for conflict in ('j', 'J', 'g', 'tab', 'down', 's', 'a', 'p', 'e'):
                key(app, conflict)
            self.assertEqual(app.group_members[0], {2, 4})
            self.assertEqual(app.cursor[0], 1)
            key(app, name)
            self.finish(app, fake, 16)
            self.assertIsNone(app.bulk)
            self.assertEqual(len(fake.ranges), 1)
            if name == 'x':
                self.assertEqual([r[:3] for r in fake.requests], [(0, 2, 2), (0, 4, 2)])
            elif name in (' ', 'q'):
                self.assertEqual(fake.stops, 1)

    def test_unknown_never_resubmits_and_late_result_never_advances_new_group(self):
        app, fake = self.make(subset=(2, 4))
        edit(app, 'l', '-20,20')
        app.pending_actions[(0, 2)]['started'] -= 6
        for _ in range(5):
            app.poll()
            key(app, 'enter')
        self.assertEqual(len(fake.ranges), 1)
        self.assertTrue(app.bulk['cancelled'])
        app.group_members[0] = {1, 3}  # External object mutation also cancels.
        self.finish(app, fake, 16)
        self.assertIsNone(app.bulk)
        self.assertEqual(len(fake.ranges), 1)
        self.assertIn('ID4 未提交', app.message)

    def test_exception_consumes_admission_tracks_late_terminal_without_retry(self):
        app, fake = self.make(subset=(2, 4))
        original = fake.set_range
        def ambiguous(*args):
            original(*args)
            raise RuntimeError('mock ambiguous admission')
        fake.set_range = ambiguous
        edit(app, 'l', '-20,20')
        self.assertTrue(app.native_fault)
        self.assertEqual(len(fake.ranges), 1)
        self.assertIn((0, 2), app.pending_actions)
        self.finish(app, fake, 16)
        self.assertIsNone(app.bulk)
        self.assertEqual(len(fake.ranges), 1)

    def test_actual_unknown_terminal_cancels_later_members_and_preserves_result(self):
        app, fake = self.make(subset=(2, 4))
        edit(app, 'l', '-20,20')
        self.finish(app, fake, 16, 2004)
        self.assertIsNone(app.bulk)
        self.assertEqual(len(fake.ranges), 1)
        self.assertIn('ID2 结果未知', app.message)
        self.assertIn('ID4 未提交', app.message)

    def test_j_selection_never_moves_J_all_and_motion_invalid_member_no_execute(self):
        app, fake = self.make(subset=())
        key(app, 'j')
        key(app, 'down')
        key(app, 'j')
        self.assertEqual(app.group_members[0], {1, 2})
        self.assertFalse(fake.requests)
        key(app, 'J')
        self.assertEqual(app.group_members[0], {1, 2, 3, 4})
        fake.configs[(0, 4)].maximum = 1
        app.poll()
        edit(app, 'p', 2)
        fake.finish_review(0, 2005)
        app.poll()
        self.assertFalse(fake.executes)
        key(app, 'J')
        self.assertFalse(app.group_members[0])


@unittest.skipUnless(os.environ.get('KM3_LIFT_MULTI_TEST_LIBRARY'), 'explicit host mock DSO required')
class NativeFourGroupTests(unittest.TestCase):
    make = native_cases.NativeMultiUiTests.make
    wait = native_cases.NativeMultiUiTests.wait
    finish = native_cases.NativeMultiUiTests.finish
    _finish = native_cases.NativeMultiUiTests._finish
    execute_ready = native_cases.NativeMultiUiTests.execute_ready
    evidence = native_cases.NativeMultiUiTests.evidence

    def test_A4_small_raw_offsets_saved_without_clamp_and_targets_stay_strict(self):
        with tempfile.TemporaryDirectory(prefix='M33-range-tolerance-') as root:
            app, backend = self.make(root, {0: [1, 2, 3, 4]})
            try:
                self.wait(app, lambda: all(app.members[(0, i)].state.fresh for i in range(1, 5)), 'four A initial feedback')
                key(app, 'g'); key(app, 'e')
                self.wait(app, lambda: app.bulk is None, 'four A enable')
                self.wait(app, lambda: all(not backend.member_snapshot(0, i).state.busy for i in range(1, 5)), 'native enable tail')
                with patch.object(backend, 'execute', wraps=backend.execute) as execute:
                    edit(app, 'p', .0039)
                    self.execute_ready(app, 'small positive actual encoder offsets')
                    self.wait(app, lambda: all(0 < app.members[(0, i)].state.position <= .01 for i in range(1, 5)), 'actual positive encoder observations')
                    actual = [app.members[(0, i)].state.position for i in range(1, 5)]
                    edit(app, 'l', '-200,0')
                    self.wait(app, lambda: app.bulk is None, 'range accepts all small actual offsets')
                    self.assertTrue(all((app.effective[(0, i)].minimum, app.effective[(0, i)].maximum) == (-200, 0) for i in range(1, 5)), app.message)
                    self.assertEqual([app.members[(0, i)].state.position for i in range(1, 5)], actual)
                    self.wait(app, lambda: all(not backend.member_snapshot(0, i).state.busy for i in range(1, 5)), 'native range tail')
                    edit(app, 'p', .0039)
                    self.wait(app, lambda: app.view != 'review_wait', 'target beyond upper0 remains strict')
                    self.assertEqual(execute.call_count, 1)
                    self.assertNotIn(0, app.executions)
            finally:
                self.evidence(root, 'native-A4-range-tolerance', app)
                self.finish(app, backend)

    def test_A4_B4_serial_ranges_profiles_actions_and_one_group_execute(self):
        for model in (0, 1):
            with self.subTest(model=model), tempfile.TemporaryDirectory(prefix='M32-group-native-') as root:
                app, backend = self.make(root, {model: [1, 2, 3, 4]})
                events = []
                app.logger = SimpleNamespace(record=lambda event, **fields: events.append(dict(event=event, **fields)) or True,
                                             status=lambda: {})
                try:
                    self.wait(app, lambda: all(app.members[(model, i)].state.fresh for i in range(1, 5)) and not app.pending_actions,
                              'all four initial observations')
                    key(app, 'g')
                    key(app, 'e')
                    if model == 1:
                        # Disabled siblings do not refresh periodically. Force
                        # their cached observations past the native 100ms bound
                        # before the next member's first admission.
                        time.sleep(.15)
                    self.wait(app, lambda: app.bulk is None, 'all four enable terminals')
                    self.assertTrue(all(app.members[(model, i)].state.enabled for i in range(1, 5)), app.message)
                    if model == 1:
                        enables = [row for row in events if row['event'] == 'action_submitted' and row.get('action') in (1, 14)]
                        self.assertEqual([row['id'] for row in enables], [1, 2, 3, 4])
                        self.assertTrue(any(row['action'] == 14 for row in enables), enables)
                        self.wait(app, lambda: all(not backend.member_snapshot(model, i).state.busy for i in range(1, 5)), 'native enable tail before explicit acknowledgment')
                        key(app, '!')  # Explicit operator acknowledgment; never an automatic product action.
                        self.assertIsNotNone(app.bulk, app.message)
                        self.wait(app, lambda: app.bulk is None, 'all four explicit host acknowledgment terminals')
                    if model == 1:
                        self.wait(app, lambda: all(app.members[(model, i)].motion.stationary_observed for i in range(1, 5)),
                                  'all four B stationary observations')
                    edit(app, 'l', '20,-20')
                    self.wait(app, lambda: app.bulk is None, 'all four range terminals')
                    self.assertTrue(all((app.effective[(model, i)].minimum, app.effective[(model, i)].maximum) == (-20, 20) for i in range(1, 5)), app.message)
                    if model == 0:
                        edit(app, 'c', 5)
                        self.wait(app, lambda: app.bulk is None, 'all four calibration terminals')
                        self.assertTrue(all(app.effective[(0, i)].scale == 5 for i in range(1, 5)), app.message)
                        edit(app, 't', '75,90')
                        self.wait(app, lambda: app.bulk is None, 'all four profile terminals')
                        self.assertTrue(all(app.profiles[(0, i)].acceleration_mm_s2 == 75 for i in range(1, 5)), app.message)
                        edit(app, 's', .8)
                    self.wait(app, lambda: all(not backend.member_snapshot(model, i).state.busy for i in range(1, 5)), 'native action tail')
                    edit(app, 'p', .05)
                    self.execute_ready(app, 'four-member common absolute target')
                    group = backend.group_snapshot(model)
                    self.assertEqual(group.selected_count, 4)
                    ticket = group.completed_ticket
                    key(app, 'R'); key(app, 'enter')
                    app.poll()
                    self.assertEqual(backend.group_snapshot(model).completed_ticket, ticket)
                    key(app, 'd')
                    self.wait(app, lambda: app.bulk is None, 'all four disable terminals')
                    self.assertTrue(all(not app.members[(model, i)].state.enabled for i in range(1, 5)), app.message)
                finally:
                    (Path(root)/'group-events.json').write_text(json.dumps(events, ensure_ascii=False, indent=2)+'\n')
                    self.evidence(root, 'native-group-'+('AB'[model])+'4', app)
                    self.finish(app, backend)


if __name__ == '__main__':
    unittest.main()
