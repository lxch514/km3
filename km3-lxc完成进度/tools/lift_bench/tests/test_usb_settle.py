"""Live-owner handoff and bounded post-close generation checks; no SDK/USB IO."""
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from lift_bench.abi import DEFAULTS
from lift_bench.app import BenchApp
from lift_bench.multi_app import MultiBenchApp
from lift_bench import usb_preflight as usb
from test_discovery_ui import FakeDiscovery, discovered
from test_app import FakeBackend


class RetainedDiscovery(FakeDiscovery):
    def __init__(self):
        super().__init__(discovered(closed=False))
        self.ready = True
        self.restart_calls = 0

    def handoff_ready(self):
        return self.ready and self.snap.phase == 3

    def restart(self):
        self.restart_calls += 1
        return self


class UsbHandoffTests(unittest.TestCase):
    def spin(self, app, predicate):
        deadline = time.monotonic() + 2
        while not predicate():
            app.poll()
            self.assertLess(time.monotonic(), deadline)
            threading.Event().wait(.001)

    def app(self, cls, discovery, factory):
        app = cls(dict(DEFAULTS), factory, mock=False,
                  discovery_factory=Mock(return_value=discovery), async_backend=True,
                  rows=24, cols=80)
        self.addCleanup(lambda: app.pool.shutdown(wait=True) if app.pool else None)
        return app

    def test_successful_discovery_keeps_real_resource_state_and_reuses_on_R(self):
        for cls in (BenchApp, MultiBenchApp):
            with self.subTest(cls=cls.__name__):
                native = RetainedDiscovery()
                if cls is MultiBenchApp:
                    # Empty success keeps the owner available for a new scan;
                    # nonempty multi discovery now opens automatically.
                    native.snap = discovered((), (), closed=False)
                app = self.app(cls, native, Mock())
                self.spin(app, lambda: app.discovery_state == 'results')
                self.assertIs(app.discovery, native)
                self.assertFalse(app.discovery_snap.resources_closed)
                native.destroy.assert_not_called()
                self.assertNotIn('等待USB重新枚举', '\n'.join(app.build().to_lines()))
                app.dispatch_key('R', ord('R'))
                self.spin(app, lambda: app.task is None)
                self.assertEqual(native.restart_calls, 1)
                app.discovery_factory.assert_called_once()
                native.destroy.assert_not_called()

    def test_enter_consumes_exact_discovery_owner_and_destroys_only_after_factory(self):
        native = RetainedDiscovery()
        backend = FakeBackend()
        seen = []
        def create(owner):
            self.assertIs(owner, native)
            native.destroy.assert_not_called()
            seen.append(owner)
            native.ready = False
            return backend
        app = self.app(BenchApp, native, create)
        self.spin(app, lambda: app.discovery_state == 'results')
        app.dispatch_key('enter', 10)
        self.spin(app, lambda: app.backend is backend)
        self.assertEqual(seen, [native])
        native.destroy.assert_called_once()
        self.assertIsNone(app.discovery)

    def test_quit_cancels_retained_owner_then_waits_real_close_without_settle(self):
        for cls in (BenchApp, MultiBenchApp):
            with self.subTest(cls=cls.__name__):
                native = RetainedDiscovery()
                if cls is MultiBenchApp:
                    native.snap = discovered((), (), closed=False)
                app = self.app(cls, native, Mock())
                self.spin(app, lambda: app.discovery_state == 'results')
                app.dispatch_key('q', ord('q'))
                self.spin(app, lambda: app.exit_ready)
                native.cancel.assert_called()
                native.destroy.assert_called_once()
                self.assertFalse(app.usb_settling.is_set())

    def test_final_destroy_never_waits_for_future_reopen(self):
        for cls in (BenchApp, MultiBenchApp):
            with self.subTest(cls=cls.__name__):
                backend = Mock()
                app = self.app(cls, RetainedDiscovery(), Mock())
                app.backend, app.exiting = backend, True
                (app._finish_close if cls is BenchApp else app._finish_multi_close)()
                self.spin(app, lambda: app.exit_ready)
                backend.destroy.assert_called_once()
                self.assertFalse(app.usb_settling.is_set())


    def test_quit_during_factory_failure_before_consumption_closes_retained_owner(self):
        for cls in (BenchApp, MultiBenchApp):
            with self.subTest(cls=cls.__name__):
                native = RetainedDiscovery()
                entered, finish = threading.Event(), threading.Event()
                def create(*args):
                    entered.set()
                    self.assertTrue(finish.wait(2))
                    raise RuntimeError('配置拒绝，尚未消费owner')
                app = self.app(cls, native, create)
                self.spin(app, lambda: app.discovery_state == 'results')
                if cls is BenchApp:
                    app._open_backend()
                self.assertTrue(entered.wait(2))
                app.dispatch_key('q', ord('q'))
                native.cancel.assert_not_called()
                self.assertFalse(app.exit_ready)
                finish.set()
                self.spin(app, lambda: app.exit_ready)
                native.cancel.assert_called_once()
                native.destroy.assert_called_once()
                self.assertTrue(native.snap.resources_closed)

    def test_failed_cancel_is_visible_and_next_q_retries_exactly_once(self):
        class FailingCancel(RetainedDiscovery):
            def __init__(self):
                super().__init__()
                self.attempts, self.closing = 0, False

            def _cancel(self):
                self.attempts += 1
                if self.attempts == 1:
                    self.ready = False
                    self.snap.phase, self.snap.error = 5, 1000
                    return 1000
                self.closing = True
                return 2002

            def poll(self):
                if self.closing:
                    self.snap.phase, self.snap.resources_closed = 4, 1
                return self.snap

        for cls in (BenchApp, MultiBenchApp):
            with self.subTest(cls=cls.__name__):
                native = FailingCancel()
                if cls is MultiBenchApp:
                    native.snap = discovered((), (), closed=False)
                app = self.app(cls, native, Mock())
                self.spin(app, lambda: app.discovery_state == 'results')
                app.dispatch_key('q', ord('q'))
                self.assertEqual(native.cancel.call_count, 1)
                self.assertFalse(app.exit_ready)
                self.assertFalse(native.snap.resources_closed)
                self.assertIn('1000', app.message)
                self.assertIn('q 重试清理', app.message)
                self.assertIn('1000', '\n'.join(app.build().to_lines()))
                for _ in range(3):
                    app.poll()
                self.assertEqual(native.cancel.call_count, 1)
                native.destroy.assert_not_called()
                app.dispatch_key('q', ord('q'))
                self.assertEqual(native.cancel.call_count, 2)
                self.assertFalse(app.exit_ready)
                self.spin(app, lambda: app.exit_ready)
                native.destroy.assert_called_once()
                self.assertTrue(native.snap.resources_closed)


class ReopenGenerationTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.port = '3-1.2'
        self.device = self.root / self.port
        self.device.mkdir()
        for name, value in [('busnum', '3'), ('devnum', '12'), ('idVendor', '3068'), ('idProduct', '0009')]:
            (self.device / name).write_text(value)
        usb._closed_generations.clear()
        self.addCleanup(usb._closed_generations.clear)
        self.clock = 0.

    def test_delayed_reset_old_presence_cannot_pass_then_new_generation_stabilizes(self):
        usb.require_reenumeration(self.port, usb.generation(self.port, self.root))
        def pause(seconds):
            self.clock += seconds
            if self.clock >= 6.4:
                (self.device / 'devnum').write_text('13')
        usb.wait_for_reopen(self.port, root=self.root, monotonic=lambda: self.clock, pause=pause)
        self.assertGreaterEqual(self.clock, 7.4)
        self.assertNotIn(self.port, usb._closed_generations)

    def test_old_generation_times_out_without_clearing_first_generation(self):
        old = usb.generation(self.port, self.root)
        usb.require_reenumeration(self.port, old)
        def pause(seconds):
            self.clock += seconds
        with self.assertRaisesRegex(RuntimeError, '本次未打开SDK'):
            usb.wait_for_reopen(self.port, timeout=2, root=self.root,
                                monotonic=lambda: self.clock, pause=pause)
        self.assertEqual(usb._closed_generations[self.port], old)

    def test_quit_during_reopen_wait_cancels_without_clearing_generation(self):
        old = usb.generation(self.port, self.root)
        usb.require_reenumeration(self.port, old)
        with self.assertRaisesRegex(RuntimeError, '已取消.*未打开SDK'):
            usb.wait_for_reopen(self.port, root=self.root, cancel=lambda: True)
        self.assertEqual(usb._closed_generations[self.port], old)

    def test_unknown_generation_requires_observed_missing_then_new_presence(self):
        usb.require_reenumeration(self.port, None)
        def pause(seconds):
            self.clock += seconds
            if 1. <= self.clock < 2. and self.device.exists():
                for entry in self.device.iterdir():
                    entry.unlink()
                self.device.rmdir()
            elif self.clock >= 2.:
                self.device.mkdir(exist_ok=True)
                for name, value in [('busnum', '3'), ('devnum', '13'), ('idVendor', '3068'), ('idProduct', '0009')]:
                    (self.device / name).write_text(value)
        usb.wait_for_reopen(self.port, root=self.root, monotonic=lambda: self.clock, pause=pause)
        self.assertGreaterEqual(self.clock, 3.)
        self.assertNotIn(self.port, usb._closed_generations)

    def test_unknown_generation_unreadable_sysfs_is_not_missing(self):
        usb.require_reenumeration(self.port, None)
        def pause(seconds):
            self.clock += seconds
        with patch.object(Path, 'iterdir', side_effect=PermissionError(13, 'denied')):
            self.assertFalse(usb._confirmed_missing(self.port, self.root))
        real_generation, real_iterdir = usb.generation, Path.iterdir
        def probe(port, root):
            return None if self.clock < .2 else real_generation(port, root)
        def enumerate_path(path):
            if self.clock < .2:
                raise PermissionError(13, 'denied')
            return real_iterdir(path)
        with patch.object(usb, 'generation', side_effect=probe), \
             patch.object(Path, 'iterdir', enumerate_path):
            with self.assertRaisesRegex(RuntimeError, '本次未打开SDK'):
                usb.wait_for_reopen(self.port, timeout=1., root=self.root,
                                    monotonic=lambda: self.clock, pause=pause)
        self.assertIn(self.port, usb._closed_generations)
        self.assertFalse(usb._confirmed_missing(self.port, self.root))


if __name__ == '__main__':
    unittest.main()
