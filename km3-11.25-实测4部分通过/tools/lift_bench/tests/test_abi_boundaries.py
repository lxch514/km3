import ctypes as C
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import MagicMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import Backend, Config, Snapshot, Diagnostics, DEFAULTS, UINT32_MAX, load_config
from lift_bench.app import BenchApp


INVALID = (2**32 + 1, -(2**32) + 1, 2**32, -1, True, False, 1.0, "1", None)


class AbiBoundaryTests(unittest.TestCase):
    def test_abi2_layout_and_old_version_rejection(self):
        self.assertEqual(C.sizeof(Config), 1704)
        self.assertEqual(C.sizeof(Snapshot), 200)
        self.assertEqual(C.sizeof(Diagnostics), 120)
        self.assertEqual(Diagnostics.sample_seq.offset, 56)
        self.assertEqual(Diagnostics.special_observation_mono_us.offset, 112)
        self.assertEqual(Config.device_type.offset, 20)
        self.assertEqual(Config.serial.offset, 104)
        with patch("lift_bench.abi.C.CDLL") as cdll:
            cdll.return_value.km3_lift_bench_abi_version.return_value = 1
            with self.assertRaisesRegex(RuntimeError, "版本不匹配"):
                Backend("/missing/library.so", dict(DEFAULTS), "/tmp")
            cdll.return_value.km3_lift_bench_create.assert_not_called()

    def test_load_config_rejects_unrepresentable_nodes(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "config.json"
            for field in ("node_a", "joint_b", "device_type", "channel_a", "channel_b"):
                for value in INVALID:
                    with self.subTest(field=field, value=value):
                        path.write_text(json.dumps({field: value}), encoding="utf-8")
                        with self.assertRaises(ValueError):
                            load_config(path)
                for value in (0, UINT32_MAX):
                    path.write_text(json.dumps({field: value}), encoding="utf-8")
                    self.assertEqual(load_config(path)[field], value)

    def test_direct_settings_rejected_before_library_load(self):
        for field in ("node_a", "joint_b", "device_type", "channel_a", "channel_b"):
            for value in INVALID:
                with self.subTest(field=field, value=value), patch("lift_bench.abi.C.CDLL") as cdll:
                    settings = dict(DEFAULTS, **{field: value})
                    with self.assertRaises(ValueError):
                        Backend("/missing/library.so", settings, "/tmp")
                    cdll.assert_not_called()

    def test_representable_nodes_reach_native_create(self):
        for value in (0, UINT32_MAX):
            with self.subTest(value=value), patch("lift_bench.abi.C.CDLL") as cdll:
                lib = cdll.return_value
                lib.km3_lift_transport_handoff_abi_version.return_value = 1
                lib.km3_lift_bench_abi_version.return_value = 2
                lib.km3_lift_bench_linear_speed_abi_version.return_value = 1
                lib.km3_lift_bench_fault_status_abi_version.return_value = 1
                for feature in ("profile", "node_id", "trajectory_limit", "native_position"):
                    getattr(lib, "km3_lift_bench_"+feature+"_abi_version").return_value = 1
                lib.km3_lift_bench_create.return_value = 223
                captured = []
                def create(config, timeout):
                    self.assertEqual(timeout,30000)
                    config = C.cast(config, C.POINTER(Config)).contents
                    captured.append((config.node_a, config.joint_b))
                    return 123
                lib.km3_lift_bench_create_native_position.side_effect = create
                Backend("/missing/library.so", dict(DEFAULTS, node_a=value, joint_b=value), "/tmp")
                self.assertEqual(captured, [(value, value)])

    def test_request_and_snapshot_validate_before_native_call(self):
        backend = Backend.__new__(Backend)
        backend.library, backend.handle = MagicMock(), 123
        for field in ("axis", "action", "confirmations"):
            for value in INVALID:
                with self.subTest(field=field, value=value):
                    args = dict(axis=0, action=1, confirmations=0)
                    args[field] = value
                    with self.assertRaises(ValueError):
                        backend.request(**args)
                    backend.library.km3_lift_bench_request.assert_not_called()
        for value in INVALID:
            with self.subTest(snapshot_axis=value):
                with self.assertRaises(ValueError):
                    backend.snapshot(value)
                backend.library.km3_lift_bench_snapshot.assert_not_called()
                with self.assertRaises(ValueError):
                    backend.diagnostics(value)
                backend.library.km3_lift_bench_diagnostics.assert_not_called()
        backend.library.km3_lift_bench_snapshot.return_value = 0
        for value in (0, UINT32_MAX):
            backend.request(value, value, confirmations=value)
            backend.library.km3_lift_bench_request.assert_called_with(123, value, value, 0, 1, value)
            backend.snapshot(value)
            self.assertEqual(backend.library.km3_lift_bench_snapshot.call_args.args[1], value)

    def test_diagnostics_initializes_version_and_reports_errors(self):
        backend = Backend.__new__(Backend)
        backend.library, backend.handle = MagicMock(), 123
        def query(handle, axis, pointer):
            self.assertEqual((handle, axis), (123, 1))
            d = C.cast(pointer, C.POINTER(Diagnostics)).contents
            self.assertEqual((d.size, d.abi_version), (120, 1))
            d.applicable, d.special_phase = 1, 4
            return 0
        backend.library.km3_lift_bench_diagnostics.side_effect = query
        self.assertEqual(backend.diagnostics(1).special_phase, 4)
        backend.library.km3_lift_bench_diagnostics.side_effect = None
        backend.library.km3_lift_bench_diagnostics.return_value = 1001
        with self.assertRaisesRegex(RuntimeError, "1001"):
            backend.diagnostics(1)

    def test_nonfinite_or_unrepresentable_doubles_never_reach_native(self):
        backend = Backend.__new__(Backend)
        backend.library, backend.handle = MagicMock(), 123
        for invalid in (float("nan"), float("inf"), -(10 ** 400), True):
            with self.subTest(invalid=str(invalid)):
                with self.assertRaises(ValueError):
                    backend.request(0, 1, invalid)
                with self.assertRaises(ValueError):
                    backend.request(0, 1, speed=invalid)
                with patch("lift_bench.abi.C.CDLL") as cdll:
                    with self.assertRaises(ValueError):
                        Backend("/missing/library.so", dict(DEFAULTS, kp=invalid), "/tmp")
                    cdll.assert_not_called()
        backend.library.km3_lift_bench_request.assert_not_called()

    def test_ui_edited_node_rejected_before_library_load(self):
        for key, field in (("n", "node_a"), ("o", "joint_b")):
            with self.subTest(field=field), patch("lift_bench.abi.C.CDLL") as cdll:
                settings = dict(DEFAULTS)
                app = BenchApp(settings, lambda: Backend("/missing/library.so", settings, "/tmp"), rows=32, cols=110)
                app.dispatch_key(key, ord(key))
                for digit in str(2**32 + 1):
                    app.dispatch_key(digit, ord(digit))
                app.dispatch_key("enter", 10)
                self.assertEqual(settings[field], 2**32 + 1)
                app.dispatch_key("enter", 10)
                self.assertIsNone(app.backend)
                self.assertIn(field, app.message)
                cdll.assert_not_called()

    def test_ui_nonfinite_startup_node_is_rejected(self):
        settings = dict(DEFAULTS)
        factory = MagicMock()
        app = BenchApp(settings, factory, rows=32, cols=110)
        app.dispatch_key("n", ord("n"))
        for char in "1e999":
            app.dispatch_key(char, ord(char))
        app.dispatch_key("enter", 10)
        self.assertEqual(settings["node_a"], DEFAULTS["node_a"])
        self.assertEqual(app.message, "请输入有效有限数值")
        self.assertIsNone(app.backend)
        factory.assert_not_called()

    def test_ui_nonfinite_speed_is_rejected_and_space_still_stops(self):
        backend = MagicMock()
        app = BenchApp(dict(DEFAULTS), lambda: backend, rows=32, cols=110)
        app.dispatch_key("enter", 10)
        old_speed = app.speed[0]
        app.dispatch_key("s", ord("s"))
        for char in "1e999":
            app.dispatch_key(char, ord(char))
        app.dispatch_key("enter", 10)
        self.assertEqual(app.speed[0], old_speed)
        self.assertEqual(app.message, "请输入有效有限数值")
        backend.request.assert_not_called()
        backend.stop_all.assert_not_called()
        app.dispatch_key(" ", 32)
        backend.stop_all.assert_called_once_with()
        backend.request.assert_not_called()


if __name__ == "__main__":
    unittest.main()
