import contextlib
import importlib.util
import io
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

SPEC = importlib.util.spec_from_file_location("m7_g30_field", Path(__file__).resolve().parents[1] / "testing/m7_g30_field.py")
g = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(g)
SECRET = "NEVER-PRINT-" + "credential-sentinel"
TRACE = "command_hash=0123456789abcdef device_hash=fedcba9876543210 channel=DIRECT elapsed_ns=123456789 result=write_flush_success"


def ui(extra=None, estop=True):
    root = ET.Element("hierarchy", rotation="0")
    page = ET.SubElement(root, "node", package=g.APP, bounds="[0,0][1000,800]")
    def node(parent=page, **attrs):
        return ET.SubElement(parent, "node", {"package": g.APP, "bounds": "[0,0][1000,800]", **attrs})
    for value in ("路径 A · 直连", "新鲜 · 0 秒前收到", "设备状态", "设备", "控制", SECRET):
        node(text=value)
    if estop:
        button = node(clickable="true", enabled="true", bounds="[800,20][980,100]")
        node(button, text="急停\nESTOP", bounds="[800,20][980,100]")
    button = node(clickable="true", enabled="true", bounds="[10,120][180,180]")
    node(button, text="状态", bounds="[10,120][180,180]")
    mode = node(bounds="[20,200][300,300]")
    node(mode, text="mode", bounds="[20,200][100,230]")
    node(mode, text="mock", bounds="[20,240][100,270]")
    if extra:
        extra(root, page, node)
    return '<?xml version="1.0"?>' + ET.tostring(root, encoding="unicode") + "\r\nUI hierchary dumped to: /dev/tty\r\n"


class FakeField(g.Field):
    def __init__(self, artifacts, fail_tap=False):
        super().__init__(artifacts=Path(artifacts), sleep=lambda _: None)
        self.calls = []
        self.tapped = False
        self.fail_tap = fail_tap

    def command(self, args, name, **kwargs):
        self.calls.append(args)
        if args == ["shell", "-tt", "uiautomator", "dump", "/dev/tty"]:
            return ui()
        if args == ["shell", "pidof", g.APP]:
            return "12345"
        if args[0] == "logcat":
            return TRACE if self.tapped else ""
        if args[:3] == ["shell", "input", "tap"]:
            self.tapped = True
            if self.fail_tap:
                raise g.Stop("COMMAND_FAILED")
            return ""
        raise AssertionError(args)


class UiTests(unittest.TestCase):
    def test_public_allowlist_drops_unknown_text(self):
        view = g.View(ui())
        self.assertEqual(view.summary["classification"], "SENSITIVE_OR_EDITABLE")
        # The arbitrary sentinel deliberately contains 'credential'; plain
        # arbitrary user text is also omitted, without classifying it as safe data.
        view = g.View(ui().replace(SECRET, "untrusted-device-name"))
        self.assertEqual(view.summary["classification"], "PUBLIC_APP")
        self.assertNotIn("untrusted-device-name", json.dumps(view.summary))
        self.assertEqual(view.summary["mode"], "mock")
        self.assertEqual(view.summary["freshness"], "FRESH")
        self.assertEqual(view.summary["age_seconds"], 0)
        self.assertTrue(view.summary["estop_enabled"])

    def test_all_sensitive_forms_stop_with_classification_only(self):
        for attrs in ({"password": "true", "text": SECRET}, {"class": "android.widget.EditText"},
                      {"editable": "true"}, {"text": "密码"}, {"content-desc": "access_token=" + SECRET},
                      {"resource-id": "private_key"}):
            with self.subTest(attrs=attrs):
                raw = ui(lambda root, page, node: node(**attrs))
                with patch.object(g.hashlib, "sha256", side_effect=AssertionError("must not hash UI")):
                    view = g.View(raw)
                self.assertEqual(view.summary, {"classification": "SENSITIVE_OR_EDITABLE"})
                self.assertEqual(view.nodes, [])
                self.assertIsNone(view.root)
                with self.assertRaisesRegex(g.Stop, "UI_ACTION_BLOCKED"):
                    view.selector("status")

    def test_malformed_entity_and_size_never_expose_raw(self):
        for raw in (SECRET, "<hierarchy><node", '<!DOCTYPE hierarchy [<!ENTITY a "secret">]><hierarchy/>', "x" * 2_000_001):
            self.assertEqual(g.View(raw).summary, {"classification": "MALFORMED"})

    def test_foreign_overlay_blocks_tap(self):
        raw = safe_ui(lambda root, page, node: ET.SubElement(root, "node", package="com.android.systemui", text="overlay"))
        self.assertEqual(g.View(raw).summary, {"classification": "FOREIGN_OR_OVERLAY"})

    def test_exact_unique_button_and_allowlisted_actions(self):
        view = g.View(safe_ui())
        self.assertEqual(view.selector("estop"), (890, 60))
        self.assertEqual(view.selector("status"), (95, 150))
        for action in ("control", "debug", "login", "motion.stop"):
            with self.assertRaisesRegex(g.Stop, "UI_ACTION_NOT_ALLOWED"):
                view.selector(action)

    def test_prefix_text_cannot_select(self):
        raw = safe_ui().replace('text="急停&#10;ESTOP"', 'text="急停&#10;ESTOP extra"')
        with self.assertRaisesRegex(g.Stop, "UI_SELECTOR_NOT_UNIQUE"):
            g.View(raw).selector("estop")

    def test_duplicate_disabled_too_small_or_clipped_rejected(self):
        def duplicate(root, page, node):
            node(text="急停\nESTOP", clickable="true", enabled="true", bounds="[600,20][780,100]")
        with self.assertRaisesRegex(g.Stop, "UI_SELECTOR_NOT_UNIQUE"):
            g.View(safe_ui(duplicate)).selector("estop")
        for old, new, error in (("enabled=\"true\"", "enabled=\"false\"", "UI_BUTTON_DISABLED"),
                                ("[800,20][980,100]", "[800,20][810,30]", "UI_BUTTON_TOO_SMALL"),
                                ("[800,20][980,100]", "[800,20][1080,100]", "UI_BUTTON_CLIPPED"),
                                ("[800,20][980,100]", "[-1,20][980,100]", "UI_BOUNDS")):
            with self.subTest(error=error), self.assertRaisesRegex(g.Stop, error):
                g.View(safe_ui().replace(old, new)).selector("estop")

    def test_sensitive_capture_blocks_followup_on_same_session(self):
        field = g.Field(runner=lambda *a, **k: subprocess.CompletedProcess(a, 0, ui().encode(), b""))
        with patch.object(g, "existing_listener"):
            view = field.capture()
            self.assertEqual(view.summary["classification"], "SENSITIVE_OR_EDITABLE")
            with self.assertRaisesRegex(g.Stop, "UI_ACTION_BLOCKED"):
                field.capture()
            with self.assertRaisesRegex(g.Stop, "UI_ACTION_BLOCKED"):
                field.tap(view, "status")


def safe_ui(extra=None):
    return ui(extra).replace(SECRET, "untrusted-device-name")


class TraceTests(unittest.TestCase):
    def test_exact_schema_only(self):
        records = g.parse_trace("--------- beginning of main\n" + TRACE + "\n")
        self.assertEqual(records, [{"command_hash": "0123456789abcdef", "device_hash": "fedcba9876543210",
                                   "channel": "DIRECT", "elapsed_ns": 123456789, "result": "write_flush_success"}])

    def test_injected_extra_null_negative_channel_and_overflow_rejected(self):
        for raw in (TRACE + " token=" + SECRET, TRACE.replace("123456789", "-1"),
                    TRACE.replace("DIRECT", "RELAY"), TRACE.replace("0123456789abcdef", "null"),
                    TRACE.replace("123456789", str(2**63)), TRACE.replace("write_flush_success", "write_failed"),
                    SECRET, "x" * 32769, "\n" * 129):
            with self.subTest(raw=raw[:20]), self.assertRaises(g.Stop):
                g.parse_trace(raw)

    def test_pid_bound_filtered_no_clear(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = FakeField(tmp)
            self.assertEqual(field.trace(), [])
            log = next(c for c in field.calls if c[0] == "logcat")
            self.assertEqual(log, ["logcat", "--pid", "12345", "-d", "-t", "64", "-v", "raw", "-s", "KM3_ESTOP_TRACE:I", "*:S"])


class ActionTests(unittest.TestCase):
    def test_dryrun_never_constructs_field_or_touches_adb(self):
        for action in g.ACTIONS:
            with patch.object(g, "Field", side_effect=AssertionError("no execution")), contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(g.main([action]), 0)
            self.assertEqual(json.loads(out.getvalue())["status"], "LOCAL_DRY_RUN")

    def test_one_global_estop_across_sessions_and_no_retry(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = FakeField(tmp)
            with patch.object(field, "capture", side_effect=lambda: g.View(safe_ui())):
                result = field.estop(True)
            self.assertEqual(result["tap_count"], 1)
            self.assertEqual(result["trace"][0]["elapsed_ns"], 123456789)
            other = FakeField(tmp)
            with patch.object(other, "capture", side_effect=lambda: g.View(safe_ui())), self.assertRaisesRegex(g.Stop, "GLOBAL_ESTOP_BUDGET"):
                other.estop(True)
            self.assertFalse(other.tapped)
            self.assertEqual(sum(c[:3] == ["shell", "input", "tap"] for c in field.calls + other.calls), 1)

    def test_no_board_go_means_no_device_commands(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = FakeField(tmp)
            with self.assertRaisesRegex(g.Stop, "BOARD_MOCK_CAN_DOWN_GO_REQUIRED"):
                field.estop(False)
            self.assertEqual(field.calls, [])

    def test_failed_tap_consumes_budget(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = FakeField(tmp, fail_tap=True)
            with patch.object(field, "capture", side_effect=lambda: g.View(safe_ui())), self.assertRaisesRegex(g.Stop, "COMMAND_FAILED"):
                field.estop(True)
            self.assertTrue((Path(tmp) / "estop-consumed.json").is_file())

    def test_symlink_marker_does_not_allow_second_tap(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "estop-consumed.json").symlink_to(Path(tmp) / "absent")
            field = FakeField(tmp)
            with patch.object(field, "capture", side_effect=lambda: g.View(safe_ui())), self.assertRaisesRegex(g.Stop, "GLOBAL_ESTOP_BUDGET"):
                field.estop(True)
            self.assertFalse(field.tapped)

    def test_stale_ui_does_not_consume_budget(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = FakeField(tmp)
            with patch.object(field, "capture", return_value=g.View(safe_ui().replace("新鲜", "陈旧"))), self.assertRaisesRegex(g.Stop, "ESTOP_PUBLIC_STATE_NOT_READY"):
                field.estop(True)
            self.assertFalse((Path(tmp) / "estop-consumed.json").exists())

    def test_command_failure_keeps_raw_stderr_and_stdout_private(self):
        field = g.Field(runner=lambda *a, **k: subprocess.CompletedProcess(a, 1, SECRET.encode(), SECRET.encode()))
        with patch.object(g, "existing_listener"), self.assertRaisesRegex(g.Stop, "^COMMAND_FAILED$"):
            field.command(["get-state"], "safe_name")
        self.assertNotIn(SECRET, json.dumps(field.events))

    def test_missing_existing_listener_never_invokes_adb(self):
        with patch.object(g, "existing_listener", side_effect=g.Stop("ADB_LISTENER_ABSENT")):
            field = g.Field(runner=lambda *a, **k: self.fail("ADB must not run"))
            with self.assertRaisesRegex(g.Stop, "ADB_LISTENER_ABSENT"):
                field.capture()

    def test_certificate_mismatch_does_not_install(self):
        field = g.Field()
        with patch.object(g, "sha", return_value=g.NEW_SHA), patch.object(field, "command", return_value="Signer #1 certificate SHA-256 digest: " + "0" * 64) as call:
            with self.assertRaisesRegex(g.Stop, "APK_CERTIFICATE_MISMATCH"):
                field.install()
        self.assertEqual(call.call_count, 1)
        self.assertNotIn("install", call.call_args.args[0])

    def test_installed_apk_accepts_only_exact_public_base_path(self):
        field = g.Field()
        for path in ("package:/data/user/0/com.km3.console/private.apk", "package:/sdcard/base.apk",
                     "package:/data/app/a/com.km3.console-b/base.apk\npackage:/data/app/a/com.km3.console-b/split.apk"):
            with patch.object(field, "command", return_value=path) as call, self.assertRaisesRegex(g.Stop, "INSTALLED_SINGLE_APK_REQUIRED"):
                field.installed_apk(Path("unused.apk"))
            self.assertEqual(call.call_count, 1)

    def test_upgrade_uses_only_install_r_after_both_cert_checks(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = g.Field(artifacts=Path(tmp))
            calls = []
            def command(args, name, **kwargs):
                calls.append((args, name))
                if name == "apk_certificate":
                    return "Signer #1 certificate SHA-256 digest: " + g.CERT + "\n"
                if name == "apk_package_debug":
                    return "package: name='com.km3.console' versionCode='1'\napplication-debuggable\n"
                if name == "installed_public_apk_path":
                    return "package:/data/app/public/com.km3.console-public/base.apk\n"
                if name in {"pull_public_installed_apk", "same_certificate_debug_upgrade"}:
                    return "Success\n"
                self.fail(name)
            with patch.object(field, "command", side_effect=command), patch.object(g, "sha", side_effect=lambda p: g.OLD_SHA if Path(p).name == "before.apk" else g.NEW_SHA):
                result = field.install()
            self.assertEqual(result["install"], "UPGRADED_SAME_CERT_DEBUG")
            index = next(i for i, (args, name) in enumerate(calls) if name == "same_certificate_debug_upgrade")
            self.assertEqual(calls[index][0], ["install", "-r", str(g.APK)])
            self.assertEqual(sum(name == "apk_certificate" for args, name in calls[:index]), 2)
            self.assertEqual(sum(name == "apk_certificate" for args, name in calls[index:]), 1)
            self.assertEqual(list(Path(tmp).iterdir()), [])

    def test_exact_installed_version_is_verified_without_reinstall(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = g.Field(artifacts=Path(tmp))
            with patch.object(g, "sha", return_value=g.NEW_SHA), patch.object(field, "certificate") as cert, patch.object(field, "installed_apk"), patch.object(field, "command") as command:
                result = field.install()
            self.assertEqual(result["install"], "ALREADY_EXACT_NO_REINSTALL")
            self.assertEqual(cert.call_count, 2)
            command.assert_not_called()

    def test_unknown_installed_hash_never_installs(self):
        with tempfile.TemporaryDirectory() as tmp:
            field = g.Field(artifacts=Path(tmp))
            with patch.object(g, "sha", side_effect=[g.NEW_SHA, "0" * 64]), patch.object(field, "certificate"), patch.object(field, "installed_apk"), patch.object(field, "command") as command:
                with self.assertRaisesRegex(g.Stop, "INSTALLED_APK_UNKNOWN"):
                    field.install()
            command.assert_not_called()


if __name__ == "__main__":
    unittest.main()
