"""A mm/s contract: explicit native capability, unchanged inputs and frozen units."""
import ctypes as C
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time
import unittest
from unittest.mock import MagicMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import Backend, DEFAULTS, REVIEW_ABS, REVIEW_REL, CALIBRATE
from lift_bench.multi_abi import MultiBackend, ReviewRequest
from lift_bench.render_views import speed_setting, review_rows
from test_app import FakeBackend
from lift_bench.app import BenchApp
from test_multi_ui import fixture, key


def capable_library():
    lib = MagicMock()
    lib.km3_lift_transport_handoff_abi_version.return_value = 1
    lib.km3_lift_bench_abi_version.return_value = 2
    lib.km3_lift_multi_abi_version.return_value = 1
    lib.km3_lift_bench_linear_speed_abi_version.return_value = 1
    lib.km3_lift_bench_fault_status_abi_version.return_value = 1
    for feature in ("profile", "node_id", "trajectory_limit", "native_position"):
        getattr(lib, "km3_lift_bench_"+feature+"_abi_version").return_value = 1
    lib.km3_lift_bench_create_native_position.return_value = 123
    lib.km3_lift_multi_create_native_position.return_value = 456
    return lib


class LinearSpeedBindingTests(unittest.TestCase):
    def test_single_a_reviews_use_mm_s_entry_unchanged_at_each_scale(self):
        for scale in (4, 8):
            with self.subTest(scale=scale), patch('lift_bench.abi.C.CDLL', return_value=capable_library()) as cdll:
                backend = Backend('/mock/library.so', dict(DEFAULTS, mm_per_rev=scale), '/tmp', mock=True)
                lib = cdll.return_value
                lib.km3_lift_bench_request_linear_mm_s.return_value = 2005
                for action in (REVIEW_ABS, REVIEW_REL):
                    self.assertEqual(backend.request(0, action, .2, 1, 0), 2005)
                    lib.km3_lift_bench_request_linear_mm_s.assert_called_with(123, 0, action, .2, 1, 0)
                lib.km3_lift_bench_request.assert_not_called()  # No error fallback to rpm.
                backend.request(1, REVIEW_REL, 2, 1, 0)
                lib.km3_lift_bench_request.assert_called_once_with(123, 1, REVIEW_REL, 2, 1, 0)
                backend.request(0, CALIBRATE, 8, 1, 0)
                lib.km3_lift_bench_request.assert_called_with(123, 0, CALIBRATE, 8, 1, 0)

    def test_multi_a_review_uses_explicit_entry_and_b_keeps_original(self):
        backend = MultiBackend.__new__(MultiBackend)
        backend.library, backend.handle = capable_library(), 456
        captured = []
        def review(handle, pointer):
            request = C.cast(pointer, C.POINTER(ReviewRequest)).contents
            captured.append((handle, request.model, request.ticket, request.targets[0].speed))
            return 2005
        backend.library.km3_lift_multi_review_linear_mm_s.side_effect = review
        self.assertEqual(backend.review(0, 17, [dict(id=7, relative=True, value=.2, speed=1)]), 2005)
        self.assertEqual(captured, [(456, 0, 17, 1)])
        backend.library.km3_lift_multi_review.assert_not_called()
        backend.review(1, 18, [dict(id=1, relative=False, value=2, speed=1)])
        backend.library.km3_lift_multi_review.assert_called_once()
        self.assertEqual(len(captured), 1)

    def test_missing_or_wrong_capability_refuses_creation_without_destroying_handle(self):
        required = ('km3_lift_bench_linear_speed_abi_version',
                    'km3_lift_bench_request_linear_mm_s', 'km3_lift_multi_review_linear_mm_s')
        for cls in (Backend, MultiBackend):
            for missing in (*required, 'wrong_version'):
                with self.subTest(cls=cls.__name__, missing=missing):
                    lib = capable_library()
                    if missing == 'wrong_version':
                        lib.km3_lift_bench_linear_speed_abi_version.return_value = 2
                    else:
                        delattr(lib, missing)
                    existing = cls.__new__(cls)
                    existing.handle = 789
                    with patch('lift_bench.abi.C.CDLL', return_value=lib), self.assertRaisesRegex(RuntimeError, '同套完整交付包'):
                        if cls is Backend:
                            cls.__init__(existing, '/mock/library.so', dict(DEFAULTS), '/tmp', mock=True)
                        else:
                            cls.__init__(existing, '/mock/library.so', dict(DEFAULTS),
                                {0:[dict(id=1, scale=4, minimum=-50, maximum=50)]}, '/tmp', mock=True)
                    self.assertEqual(existing.handle, 789)
                    lib.km3_lift_bench_create.assert_not_called()
                    lib.km3_lift_multi_create.assert_not_called()
                    lib.km3_lift_bench_destroy.assert_not_called()
                    lib.km3_lift_multi_destroy.assert_not_called()

    def test_invalid_a_speed_never_calls_either_native_request(self):
        backend = Backend.__new__(Backend)
        backend.library, backend.handle = capable_library(), 123
        for value in (0, -1, float('nan'), float('inf'), True):
            with self.subTest(value=value), self.assertRaises(ValueError):
                backend.request(0, REVIEW_REL, .2, value)
        backend.library.km3_lift_bench_request.assert_not_called()
        backend.library.km3_lift_bench_request_linear_mm_s.assert_not_called()


class LinearSpeedUiTests(unittest.TestCase):
    def test_single_scale_changes_keep_physical_setting_and_frozen_mm_s(self):
        fake = FakeBackend()
        app = BenchApp(dict(DEFAULTS), lambda: fake, mock=True, cols=80, rows=24)
        key(app, 'enter'); app.poll()
        self.assertEqual(app.speed, [1, 1])
        for scale in (4, 8):
            app.settings['mm_per_rev'] = scale
            self.assertEqual(speed_setting(app), '设速 1 mm/s')
            key(app, 'r'); app.editor = '.2'; key(app, 'enter')
            self.assertEqual(fake.requests[-1], (0, REVIEW_REL, .2, 1, 0))
            app.snaps[0].review_ready = 1
            app.snaps[0].review_input_speed = app.snaps[0].review_speed = 1
            self.assertIn('冻结速度 1 mm/s', '\n'.join(review_rows(app)))
            key(app, 'esc')

    def test_multi_scale_readback_and_scientific_input_keep_mm_s_and_log_units(self):
        app, fake = fixture()
        app.logger = MagicMock()
        for scale in (4, 8):
            fake.configs[(0, 1)].scale = scale
            app.poll()
            self.assertEqual(app.speeds[(0, 1)], 1)
            key(app, 's')
            for char in '1e+0':
                key(app, char)
            key(app, 'enter')
            self.assertEqual(app.speeds[(0, 1)], 1)
            key(app, 'r'); app.editor = '.2'; key(app, 'enter')
            self.assertEqual(fake.reviews[-1][2][0]['speed'], 1)
            fake.finish_review(0); app.poll()
            self.assertEqual(app.executions[0]['frozen'][0]['speed'], 1)
            self.assertEqual(app.executions[0]['frozen'][0]['speed_unit'], 'mm/s')
            fake.groups[0].execute_active = 0
            fake.snapshots[(0,1)].phase = 2
            app.poll()
            key(app, 'esc')
        events = [(c.args[0], c.kwargs) for c in app.logger.record.call_args_list]
        for event in ('speed_changed', 'review_submitted', 'review_ready'):
            rows = [fields for name, fields in events if name == event]
            self.assertEqual(len(rows), 2)
            self.assertTrue(all(row['speed_unit'] == 'mm/s' for row in rows))
        for value in ('nan', 'inf', '-1e-3', '0'):
            before = len(fake.reviews), len(fake.requests)
            key(app, 's'); app.editor = value; key(app, 'enter')
            self.assertEqual(app.speeds[(0, 1)], 1)
            self.assertEqual((len(fake.reviews), len(fake.requests)), before)
            key(app, 'esc')


@unittest.skipUnless(os.environ.get('KM3_LIFT_TEST_LIBRARY'), 'explicit host DSO mock required')
class NativeLinearSpeedUiTests(unittest.TestCase):
    def test_single_native_ui_reviews_one_mm_s_at_scales_4_and_8(self):
        for scale in (4, 8):
            with self.subTest(scale=scale), tempfile.TemporaryDirectory() as directory:
                settings = dict(DEFAULTS, node_a=1, joint_b=1, mm_per_rev=scale)
                backend = Backend(os.environ['KM3_LIFT_TEST_LIBRARY'], settings, directory, mock=True)
                app = BenchApp(settings, lambda: backend, mock=True, cols=80, rows=24)
                def wait(predicate, label):
                    deadline = time.monotonic()+8
                    while time.monotonic() < deadline:
                        app.poll()
                        if predicate():
                            return
                        time.sleep(.01)
                    self.fail(label+': '+app.message)
                try:
                    key(app, 'enter')
                    wait(lambda: all(s and s.fresh for s in app.snaps), 'single fresh feedback')
                    self.assertEqual(backend.library.km3_lift_bench_linear_speed_abi_version(), 1)
                    key(app, 'e')
                    wait(lambda: app.snaps[0].enabled and not app.snaps[0].busy, 'single enabled')
                    self.assertEqual(speed_setting(app), '设速 1 mm/s')
                    key(app, 'r'); app.editor = '.2'; key(app, 'enter')
                    wait(lambda: app.view == 'main' and app.move_intent is None, 'single mm/s automatic execution')
                    frozen = backend.snapshot(0)
                    self.assertEqual((frozen.review_input_speed, frozen.review_speed), (1, 1))
                    self.assertEqual(app.motion_targets[(0,1)]['speed'],1)
                    target = os.environ.get('KM3_LIFT_UI_EVIDENCE')
                    if target:
                        path = Path(target)/('native-single-mm-s-scale-'+str(scale))
                        shutil.copytree(directory, path, dirs_exist_ok=True)
                        (path/'review.json').write_text(json.dumps(dict(mock=True, hardware=False, scale=scale,
                            speed_setting=app.speed[0], speed_unit='mm/s', review_input_speed=frozen.review_input_speed,
                            review_speed=frozen.review_speed, review_motor_units=frozen.review_motor_units,
                            review_seconds=frozen.review_seconds, linear_speed_abi=1), indent=2)+'\n')
                finally:
                    backend.destroy()  # Mock only; no SDK or physical target.


if __name__ == '__main__':
    unittest.main()
