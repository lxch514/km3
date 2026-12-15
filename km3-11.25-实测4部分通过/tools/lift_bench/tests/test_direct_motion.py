"""输入即提交：一次意图、原生校验、一次执行，取消后迟到结果没有权限。"""
import copy
import contextlib
import io
import unittest
from unittest.mock import MagicMock, patch

from lift_bench.abi import DEFAULTS, REVIEW_REL, REVIEW_ABS, EXECUTE, MECHANICAL_ZERO
from lift_bench.app import BenchApp
from test_app import FakeBackend
from test_multi_ui import fixture, key


class DirectSingleTests(unittest.TestCase):
    def test_hint_enter_distinguishes_motion_save_and_single_hazard_confirmation(self):
        app, _ = self.make()
        app.view = 'edit'
        for action in (REVIEW_ABS, REVIEW_REL):
            app.edit_action = action
            self.assertIn('Enter 执行本台目标', app.hints())
        for action in ('speed', 'step', 'calibrate'):
            app.edit_action = action
            self.assertIn('Enter 保存', app.hints())
        app.view, app.confirm_stage = 'confirm', 1  # Even a historical fixture cannot advertise another layer.
        text = ' '.join(app.hints())
        self.assertIn('热键直接提交', text)
        self.assertNotIn('Enter', text)

    def test_plain_intro_uses_enter_for_inputs_and_y_only_for_hazard(self):
        app = BenchApp(dict(DEFAULTS), None, cols=80, rows=24)
        out, stdin = io.StringIO(), io.StringIO('q\n')
        with contextlib.redirect_stdout(out), patch('lift_bench.app.sys.stdin', stdin), patch('lift_bench.app.select.select', return_value=([stdin], [], [])):
            self.assertEqual(app.run_plain(), 0)
        first = out.getvalue().splitlines()[0]
        self.assertIn('热键直接执行，回车提交目标或参数', first)
        self.assertNotIn('确认危险动作', first)
        self.assertNotIn('首确认', first)
        self.assertNotIn('y=最终执行', first)

    def make(self):
        fake = FakeBackend()
        app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: fake, cols=80, rows=24)
        key(app, 'enter'); app.poll()
        app.logger = MagicMock()
        return app, fake

    def submit(self, app, name='r'):
        key(app, name); app.editor = '.2'; key(app, 'enter')

    def finish_review(self, app, fake, action=REVIEW_REL):
        fake.snapshots[0].review_ready = 1
        fake.snapshots[0].review_target = .2
        fake.action_results[0][action] = (1, 0)
        app.poll()

    def test_enter_starts_once_without_y_and_logs_frozen_input(self):
        for name, action in (('r', REVIEW_REL), ('p', REVIEW_ABS), ('f', REVIEW_REL)):
            app, fake = self.make()
            if name == 'f': key(app, name)
            else: self.submit(app, name)
            for _ in range(4): key(app, 'enter')
            self.assertEqual([r[1] for r in fake.requests], [action])
            self.finish_review(app, fake, action)
            self.assertEqual([r[1] for r in fake.requests], [action, EXECUTE])
            self.assertIsNone(app.move_intent)
            for _ in range(4): key(app, 'enter'); key(app, 'y'); app.poll()
            self.assertEqual([r[1] for r in fake.requests], [action, EXECUTE])
            logs = [(c.args[0], c.kwargs) for c in app.logger.record.call_args_list]
            execute = next(fields for event, fields in logs if event == 'move_execute_submitted')
            self.assertEqual(execute['admission_rc'], 0)
            self.assertEqual(execute['intent']['speed_unit'], 'mm/s')
            self.assertEqual(execute['intent']['settings']['mm_per_rev'], 4)
            self.assertEqual(execute['intent']['settings_basis'], 'startup_ui_config_cache_not_native_readback')

    def test_cancel_stop_quit_selection_and_parameters_revoke_late_review(self):
        for event in ('esc', ' ', 'x', 'q', 'tab', 's', 'g', '?', 'i', 'scale_change'):
            with self.subTest(event=event):
                app, fake = self.make(); self.submit(app)
                if event == 'scale_change': app.settings['mm_per_rev'] = 8
                else: key(app, event)
                self.finish_review(app, fake)
                for _ in range(3): app.poll(); key(app, 'enter'); key(app, 'y')
                self.assertNotIn(EXECUTE, [r[1] for r in fake.requests])

    def test_busy_tail_waits_before_only_admission_and_timeout_revokes(self):
        app, fake = self.make(); self.submit(app)
        fake.snapshots[0].busy = 1
        self.finish_review(app, fake)
        for _ in range(4): app.poll()
        self.assertEqual([r[1] for r in fake.requests], [REVIEW_REL])
        fake.snapshots[0].busy = 0; app.poll()
        self.assertEqual([r[1] for r in fake.requests], [REVIEW_REL, EXECUTE])
        app, fake = self.make(); self.submit(app)
        axis, action, base, value, started = app.review_request
        app.review_request = (axis, action, base, value, started-6)
        self.finish_review(app, fake)
        self.assertNotIn(EXECUTE, [r[1] for r in fake.requests])
        self.assertIn('超时', app.message)

    def test_execute_busy_or_rejected_consumes_input_without_retry(self):
        for code in (2002, 2005):
            app, fake = self.make(); self.submit(app)
            fake.request_code = code
            self.finish_review(app, fake)
            self.assertEqual([r[1] for r in fake.requests], [REVIEW_REL, EXECUTE])
            self.assertIn(str(code), app.message)
            self.assertIn('未入队', app.message)
            self.assertIsNone(app.move_intent)
            fake.request_code = 0
            for _ in range(4): app.poll(); key(app, 'enter'); key(app, 'y')
            self.assertEqual([r[1] for r in fake.requests], [REVIEW_REL, EXECUTE])

    def test_mechanical_hotkey_submits_once_and_old_confirmation_keys_do_not_replay(self):
        app, fake = self.make(); key(app, 'm')
        self.assertEqual(app.view, 'main')
        self.assertEqual(fake.requests, [(0, MECHANICAL_ZERO, 0, 1, 2)])
        for _ in range(4): key(app, 'enter'); key(app, 'y'); app.poll()
        self.assertEqual(len(fake.requests), 1)
        key(app, 'tab'); self.assertEqual(app.axis, 1)
        self.assertEqual(fake.requests[0][0], 0)


class DirectMultiTests(unittest.TestCase):
    def test_execute_exception_keeps_consumed_intent_unknown_and_attempt_log(self):
        for multi in (False, True):
            with self.subTest(multi=multi):
                if multi:
                    app, fake = fixture()
                    app.logger = MagicMock()
                    self.submit(app)
                    fake.execute = MagicMock(side_effect=RuntimeError('execute code 2004'))
                    fake.finish_review(0); app.poll()
                    execute_call = fake.execute
                    self.assertIsNone(app.review_state)
                    key_ = (0,1)
                    attempt = 'execute_attempt'
                else:
                    helper = DirectSingleTests()
                    app, fake = helper.make(); helper.submit(app)
                    original = fake.request
                    def request(*args):
                        if args[1] == EXECUTE:
                            raise RuntimeError('execute code 2004')
                        return original(*args)
                    fake.request = MagicMock(side_effect=request)
                    helper.finish_review(app, fake)
                    execute_call = fake.request
                    self.assertIsNone(app.move_intent)
                    key_ = (0,1)
                    attempt = 'move_execute_attempt'
                self.assertTrue(app.native_fault)
                self.assertEqual(app.motion_targets[key_]['state'], '结果未知')
                self.assertIn('结果未知', app.message)
                self.assertEqual(execute_call.call_count, 1)
                events = [c.args[0] for c in app.logger.record.call_args_list]
                self.assertIn(attempt, events)
                self.assertLess(events.index(attempt), events.index('diagnostic'))
                for _ in range(4): app.poll(); key(app,'enter'); key(app,'y')
                self.assertEqual(execute_call.call_count, 1)

    def submit(self, app, group=False):
        if group: key(app, 'g')
        key(app, 'r'); app.editor = '.2'; key(app, 'enter')

    def test_single_and_group_auto_execute_once_and_freeze_ticket(self):
        for group in (False, True):
            app, fake = fixture(); self.submit(app, group)
            self.assertEqual(len(fake.reviews), 1)
            ticket = app.review_state['ticket']
            expected = copy.deepcopy(fake.reviews[-1][2])
            self.assertEqual([target['id'] for target in expected], [1, 7] if group else [1])
            self.assertTrue(all(target['relative'] and target['value'] == .2 for target in expected))
            if group:
                self.assertEqual(app.review_state['keys'], ((0, 1), (0, 7)))
                key(app, 'R')  # The old start key cannot create or replace this intent.
                self.assertEqual(app.review_state['ticket'], ticket)
            fake.finish_review(0); app.poll()
            self.assertEqual(fake.executes, [(0, ticket)])
            self.assertIsNone(app.review_state)
            self.assertEqual(app.executions[0]['targets'], expected)
            self.assertEqual(len(app.executions[0]['frozen']), 2 if group else 1)
            for _ in range(4):
                key(app, 'enter'); key(app, 'y')
                if group: key(app, 'R')
                app.poll()
            self.assertEqual(len(fake.reviews), 1)
            self.assertEqual(fake.executes, [(0, ticket)])

    def test_late_review_after_cancel_or_changed_parameters_cannot_execute(self):
        for event in ('esc', ' ', 'x', 'q', 'tab', 'down', 's', '?', 'i', 'speed_change', 'scale_change'):
            with self.subTest(event=event):
                app, fake = fixture(); self.submit(app)
                if event == 'speed_change': app.speeds[(0,1)] = .8
                elif event == 'scale_change': fake.configs[(0,1)].scale = 8
                else: key(app, event)
                fake.finish_review(0); app.poll()
                self.assertEqual(fake.executes, [])

    def test_busy_tail_wait_is_bounded_and_rejection_is_not_retried(self):
        app, fake = fixture(); self.submit(app)
        fake.snapshots[(0,1)].state.busy = 1
        fake.finish_review(0); app.poll()
        self.assertEqual(fake.executes, [])
        app.review_state['ready_at'] -= 6; app.poll()
        fake.snapshots[(0,1)].state.busy = 0; app.poll()
        self.assertEqual(fake.executes, [])
        for code in (2002, 2005):
            app, fake = fixture(); self.submit(app)
            fake.execute_code = code
            fake.finish_review(0); app.poll()
            self.assertEqual(fake.executes, [(0,1)])
            self.assertIsNone(app.review_state)
            self.assertIn(str(code), app.message)
            self.assertIn('本次未入队', app.message)
            fake.execute_code = 0
            for _ in range(3): app.poll(); key(app, 'enter'); key(app, 'y')
            self.assertEqual(fake.executes, [(0,1)])


if __name__ == '__main__':
    unittest.main()
