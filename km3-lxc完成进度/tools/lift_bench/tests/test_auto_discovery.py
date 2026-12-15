"""Discovery animation and one-shot automatic session opening; no SDK or IO."""
import threading
import time
import unittest
from unittest.mock import Mock, patch

from lift_bench.abi import DEFAULTS
from lift_bench.multi_app import MultiBenchApp
from lift_bench.multi_render import page_rows
from test_discovery_ui import FakeDiscovery, discovered
from test_multi_ui import FakeMulti, key
from tui import _display_width


class AutoDiscoveryTests(unittest.TestCase):
    def make_app(self, native, factory=None, discovery_factory=None):
        factory = factory or Mock(return_value=FakeMulti())
        app = MultiBenchApp(dict(DEFAULTS), factory, mock=True,
                            discovery_factory=discovery_factory or (lambda: native), cols=80, rows=24)
        self.addCleanup(lambda: app.pool.shutdown(wait=True) if app.pool else None)
        return app, factory

    def settle(self, app, condition):
        for _ in range(500):
            app.poll()
            if condition():
                return
            time.sleep(.001)
        self.fail('did not settle: ' + app.discovery_state)

    def test_animation_frames_and_pure_render(self):
        native = FakeDiscovery(discovered((1,), (), 1, False))
        app, factory = self.make_app(native)
        self.settle(app, lambda: app.discovery is native)
        frames = []
        start = app.discovery_started_at
        with patch('lift_bench.multi_app.time.monotonic', side_effect=[start, start + .100, start + .151, start + .301]) as clock:
            for _ in range(4):
                app._poll_multi_discovery()
                before = (app.discovery_frame, app.discovery_elapsed_ms, clock.call_count)
                frames.append(page_rows(app)[0])
                self.assertEqual(before, (app.discovery_frame, app.discovery_elapsed_ms, clock.call_count))
                self.assertIn('正在扫描电机', frames[-1])
        self.assertEqual(frames[0], frames[1])
        self.assertNotEqual(frames[1], frames[2])
        self.assertNotEqual(frames[2], frames[3])
        self.assertIn('已发现 A 1 台 / B 0 台', '\n'.join(page_rows(app)))
        for cols in (80, 60, 42):
            app.cols = cols
            self.assertEqual([_display_width(line) for line in app.build().to_lines()], [cols] * 24)
        factory.assert_not_called()
        native.confirm_p65.assert_not_called()

    def test_closed_success_selects_all_once(self):
        native = FakeDiscovery(discovered((1, 7), (1, 4)))
        app, factory = self.make_app(native)
        self.settle(app, lambda: app.backend is not None)
        self.assertEqual(app.working, {0: {1, 7}, 1: {1, 4}})
        self.assertEqual(app.group_members, app.working)
        self.assertEqual([[x['id'] for x in factory.call_args.args[0][m]] for m in (0, 1)], [[1, 7], [1, 4]])
        self.assertEqual(factory.call_count, 1)
        self.assertEqual(app.backend.requests, [])
        native.destroy.assert_called_once()
        for _ in range(3):
            app._poll_multi_discovery()
        self.assertEqual(factory.call_count, 1)

    def test_handoff_is_retained_until_factory(self):
        native = FakeDiscovery(discovered((1,), (), 3, False))
        native.handoff_ready = lambda: True
        def create(members, mask, owner):
            self.assertIs(owner, native)
            native.destroy.assert_not_called()
            return FakeMulti({0: [1], 1: []})
        factory = Mock(side_effect=create)
        app, _ = self.make_app(native, factory)
        self.settle(app, lambda: app.backend is not None)
        factory.assert_called_once()
        native.destroy.assert_called_once()
        self.assertEqual(app.backend.requests, [])

    def test_empty_over_capacity_error_cancel_and_partial_do_not_open(self):
        failed = discovered((1,), (), 3)
        failed.error = 2004
        cases = [(discovered((), ()), '未发现电机'),
                 (discovered(tuple(range(1, 10)), ()), '超过上限'),
                 (discovered((1,), (), 5), None),
                 (failed, None),
                 (discovered((1,), (), 4), None),
                 (discovered((1,), (), 3, False), None)]
        for snap, message in cases:
            with self.subTest(phase=snap.phase, count=snap.a_candidates, closed=snap.resources_closed):
                native = FakeDiscovery(snap)
                app, factory = self.make_app(native)
                self.settle(app, lambda: app.discovery_state in ('results', 'error', 'cancelled') or
                            (app.discovery is native and not snap.resources_closed))
                for _ in range(5):
                    key(app, 'enter'); app.poll()
                factory.assert_not_called()
                if message:
                    self.assertIn(message, app.message)
                    self.assertEqual(sum(message in entry for _, entry in app.log._entries), 1)

    def test_stop_before_factory_returns_prevents_open(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        native = FakeDiscovery(discovered())
        app, factory = self.make_app(native, discovery_factory=lambda: (gate.wait(), native)[1])
        app.poll()
        key(app, ' ')
        self.assertTrue(app.discovery_cancelled)
        gate.set()
        self.settle(app, lambda: app.discovery_state == 'cancelled')
        factory.assert_not_called()
        native.cancel.assert_called_once()

    def test_exit_before_factory_returns_prevents_open(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        native = FakeDiscovery(discovered())
        app, factory = self.make_app(native, discovery_factory=lambda: (gate.wait(), native)[1])
        app.poll()
        key(app, 'q')
        gate.set()
        self.settle(app, lambda: app.exit_ready)
        factory.assert_not_called()
        native.cancel.assert_called_once()

    def test_escape_before_factory_returns_prevents_open(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        native = FakeDiscovery(discovered())
        app, factory = self.make_app(native, discovery_factory=lambda: (gate.wait(), native)[1])
        app.poll()
        key(app, 'esc')
        gate.set()
        self.settle(app, lambda: app.discovery_state == 'cancelled')
        factory.assert_not_called()
        native.cancel.assert_called_once()

    def test_opening_ignores_discovery_selection_keys(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        native = FakeDiscovery(discovered((1, 7), ()))
        factory = Mock(side_effect=lambda *args: (gate.wait(), FakeMulti({0: [1, 7], 1: []}))[1])
        app, _ = self.make_app(native, factory)
        self.settle(app, lambda: app.task_kind == 'multi_backend')
        key(app, 'j'); key(app, 'enter')
        self.assertEqual(app.working[0], {1, 7})
        gate.set()
        self.settle(app, lambda: app.backend is not None)
        factory.assert_called_once()

    def test_restart_does_not_poll_old_handoff_while_restart_pending(self):
        gate = threading.Event()
        self.addCleanup(gate.set)
        native = FakeDiscovery(discovered((), (), 3, False))
        native.handoff_ready = lambda: True
        def restart():
            gate.wait()
            native.snap = discovered((1,), (), 3, False)
            return native
        native.restart = restart
        factory = Mock(return_value=FakeMulti({0: [1], 1: []}))
        app, _ = self.make_app(native, factory)
        self.settle(app, lambda: app.discovery_state == 'results')
        key(app, 'R')
        for _ in range(4):
            app.poll()
        self.assertEqual(app.discovery_state, 'loading')
        self.assertFalse(app.discovery_complete)
        factory.assert_not_called()
        gate.set()
        self.settle(app, lambda: app.backend is not None)
        factory.assert_called_once()

    def test_new_generation_allows_one_attempt(self):
        native = FakeDiscovery(discovered((), ()))
        next_native = FakeDiscovery(discovered((1,), ()))
        app, factory = self.make_app(native)
        self.settle(app, lambda: app.discovery_state == 'results')
        factory.assert_not_called()
        app.discovery_factory = lambda: next_native
        key(app, 'R')
        self.settle(app, lambda: app.backend is not None)
        factory.assert_called_once()


if __name__ == '__main__':
    unittest.main()
