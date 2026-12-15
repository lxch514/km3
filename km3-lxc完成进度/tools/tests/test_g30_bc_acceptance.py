import contextlib
import copy
import importlib.util
import io
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zlib


SPEC = importlib.util.spec_from_file_location("g30_bc", Path(__file__).resolve().parents[1] / "testing/g30_bc_acceptance.py")
bc = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(bc)


def picture(width=3, height=2):
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xffffffff)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress((b"\x00" + b"\x00\x00\x00\xff" * width) * height)) + chunk(b"IEND", b""))


class FakeADB:
    def __init__(self, config):
        self.config = config
        self.calls = []
        self.override = {}
        self.ui_output = "INSTRUMENTATION_RESULT: stream=\nOK (3 tests)\nINSTRUMENTATION_CODE: -1\n"
        self.mutation_error = None
        self.bad_picture = False

    def __call__(self, argv, **kwargs):
        self.calls.append(argv)
        args = argv[7:]
        key = tuple(args)
        if key in self.override:
            rc, text = self.override[key]
            return subprocess.CompletedProcess(argv, rc, text, "")
        if args == ["get-state"]:
            text = "device\n"
        elif args[:2] == ["shell", "getprop"]:
            text = bc.IDENTITY[args[2]] + "\n"
        elif args == ["shell", "id", "-u"]:
            text = "2000\n"
        elif args == ["shell", "run-as", bc.APP, "id", "-u"]:
            text = "10140\n"
        elif args[:3] == ["shell", "pm", "path"]:
            text = "package:" + self.config["apks"][args[3]]["path"] + "\n"
        elif args[:2] == ["shell", "sha256sum"]:
            a = next(a for a in self.config["apks"].values() if a["path"] == args[2])
            text = a["sha256"] + "  " + a["path"] + "\n"
        elif args[:3] == ["shell", "dumpsys", "package"]:
            a = self.config["apks"][args[3]]
            text = "versionCode=" + a["version_code"] + " minSdk=26\nversionName=" + a["version_name"] + "\n"
        elif args[:4] == ["shell", "run-as", bc.APP, "stat"]:
            text = "10140:600:regular file\n"
        elif args[:4] == ["shell", "run-as", bc.APP, "sha256sum"]:
            text = bc.POLICY_SHA + "  " + bc.POLICY + "\n"
        elif args == ["shell", "wm", "size"]:
            text = "Physical size: 3x2\n"
        elif args == ["shell", "wm", "density"]:
            text = "Physical density: 240\n"
        elif args == ["shell", "wm", "user-rotation"]:
            text = "free\n"
        elif args == ["shell", "pidof", bc.APP]:
            return subprocess.CompletedProcess(argv, 1, "", "")
        elif args in (bc.ui_command(), bc.launch_command()):
            if self.mutation_error:
                raise self.mutation_error
            text = self.ui_output if args == bc.ui_command() else "Starting: Intent { cmp=com.km3.console/.MainActivity }\n"
        elif args[0] == "pull":
            Path(args[2]).write_bytes(b"broken" if self.bad_picture else picture())
            text = "1 file pulled\n"
        else:
            raise AssertionError("unreviewed fake command " + repr(args))
        return subprocess.CompletedProcess(argv, 0, text, "")


class AcceptanceTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.config = {
            "schema": "km3-bc-site-v1", "adb": "/absolute/adb", "serial": "192.168.0.199:1234",
            "identity": dict(bc.IDENTITY), "shell_uid": 2000, "app_uid": 10140,
            "policy_sha256": bc.POLICY_SHA, "evidence_dir": str(self.base / "attempt-live-001"),
            "apks": {bc.APP: {"path": "/data/app/~~safe/com.km3.console-safe/base.apk", "sha256": bc.MAIN_SHA, "version_code": "1", "version_name": "0.1.0", "local": "/frozen/main.apk"},
                     bc.TEST: {"path": "/data/app/~~safe/com.km3.console.test-safe/base.apk", "sha256": bc.TEST_SHA, "version_code": "0", "version_name": "null", "local": "/frozen/test.apk"}},
        }
        self.inputs = {"schema": "km3-bc-inputs-v1", "config": self.config, "hashes": {"runner": "test-source", "site_config": "test-site", "public-proof": bc.PROOF_SHA}}
        self.fake = FakeADB(self.config)

    def session(self, stage="ui", inputs=None, fake=None):
        value = inputs or self.inputs
        approval = bc.digest(bc.canonical(bc.plan(value, stage)))
        return bc.Session(value, stage, approval, runner=fake or self.fake, listener=lambda: None, refresh=lambda: value)

    def test_default_plan_has_no_subprocess_device_or_evidence_writes(self):
        site = self.base / "site.json"
        site.write_text("{}")
        with patch.object(bc, "local_inputs", return_value=self.inputs), patch.object(bc.subprocess, "run", side_effect=AssertionError("subprocess")), patch.object(bc, "existing_listener", side_effect=AssertionError("listener")), contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(bc.main(["--config", str(site)]), 0)
        self.assertIn("LOCAL_DRY_RUN", output.getvalue())
        self.assertEqual(list(self.base.iterdir()), [site])

    def test_wrong_approval_stops_before_local_claim_and_remote_mutation(self):
        with self.assertRaisesRegex(bc.Stop, "exact stage plan"):
            bc.Session(self.inputs, "ui", "wrong", runner=self.fake)
        self.assertFalse(Path(self.config["evidence_dir"]).exists())
        self.assertEqual(self.fake.calls, [])

    def test_exact_ui_three_then_single_launch_no_post_launch_capture(self):
        ui = self.session().run()
        self.assertEqual(ui["status"], "UI_FIXTURE_ACCEPTED")
        self.assertEqual(set(ui["screens"]), set(bc.SHOTS))
        self.assertFalse(ui["real_bc_acceptance"])
        self.assertEqual(ui["path_a"], "DEFERRED")
        before = len(self.fake.calls)
        launch = self.session("launch").run()
        self.assertEqual(launch["status"], "APP_LAUNCH_RETURNED_MANUAL_AUTH_PENDING")
        self.assertEqual(self.fake.calls[-1][7:], bc.launch_command())
        self.assertFalse(any(a[7:8] == ["pull"] for a in self.fake.calls[before:]))
        with self.assertRaises(bc.Stop):
            self.session().run()
        with self.assertRaises(bc.Stop):
            self.session("launch").run()
        for path in Path(self.config["evidence_dir"]).rglob("*.json"):
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)

    def test_full_guard_before_each_mutation_and_exact_adb_prefix(self):
        self.session().run()
        self.session("launch").run()
        for index, argv in enumerate(self.fake.calls):
            self.assertEqual(argv[:7], ["/absolute/adb", "-H", "127.0.0.1", "-P", "5037", "-s", "192.168.0.199:1234"])
            if argv[7:] in (bc.ui_command(), bc.launch_command()):
                preceding = [a[7:] for a in self.fake.calls[index-17:index]]
                self.assertIn(["shell", "getprop", "ro.boot.Board"], preceding)
                self.assertIn(["shell", "run-as", bc.APP, "stat", "-c", "%u:%a:%F", bc.POLICY], preceding)
                self.assertEqual(preceding[-1], ["shell", "run-as", bc.APP, "sha256sum", bc.POLICY])

    def test_identity_apk_path_hash_version_uid_and_policy_drift_block(self):
        cases = [(["shell", "getprop", "ro.boot.Board"], "other\n"),
                 (["shell", "getprop", "ro.build.fingerprint"], "other\n"),
                 (["shell", "id", "-u"], "0\n"),
                 (["shell", "run-as", bc.APP, "id", "-u"], "10141\n"),
                 (["shell", "pm", "path", bc.APP], "package:/data/app/bad/base.apk\npackage:/data/app/split.apk\n"),
                 (["shell", "sha256sum", self.config["apks"][bc.TEST]["path"]], "0" * 64 + " bad.apk\n"),
                 (["shell", "dumpsys", "package", bc.APP], "versionCode=2\nversionName=0.1.0\n"),
                 (["shell", "run-as", bc.APP, "stat", "-c", "%u:%a:%F", bc.POLICY], "10140:644:regular file\n"),
                 (["shell", "run-as", bc.APP, "sha256sum", bc.POLICY], "0" * 64 + " " + bc.POLICY)]
        for number, (args, text) in enumerate(cases):
            with self.subTest(args=args):
                inputs = copy.deepcopy(self.inputs)
                inputs["config"]["evidence_dir"] = str(self.base / ("case-" + str(number)))
                fake = FakeADB(inputs["config"])
                fake.override[tuple(args)] = (0, text)
                with self.assertRaises(bc.Stop):
                    self.session(inputs=inputs, fake=fake).run()
                self.assertFalse(any(a[7:] == bc.ui_command() for a in fake.calls))

    def test_junit_failures_or_wrong_count_never_pull_or_launch(self):
        for number, text in enumerate(["OK (2 tests)\nINSTRUMENTATION_CODE: -1\n", "OK (3 tests)\nINSTRUMENTATION_CODE: 0\n", "FAILURES!!!\nOK (3 tests)\nINSTRUMENTATION_CODE: -1\n", "OK (3 tests)\nINSTRUMENTATION_CODE: -1\nINSTRUMENTATION_CODE: -1\n"]):
            with self.subTest(text=text):
                inputs = copy.deepcopy(self.inputs)
                inputs["config"]["evidence_dir"] = str(self.base / ("junit-" + str(number)))
                fake = FakeADB(inputs["config"])
                fake.ui_output = text
                with self.assertRaises(bc.Stop):
                    self.session(inputs=inputs, fake=fake).run()
                self.assertFalse(any(a[7] == "pull" for a in fake.calls))
                with self.assertRaises(bc.Stop):
                    self.session("launch", inputs, fake).run()

    def test_timeout_persists_pending_and_failed_raw_receipt_no_retry(self):
        self.fake.mutation_error = subprocess.TimeoutExpired("fake", 180, output="partial")
        with self.assertRaises(subprocess.TimeoutExpired):
            self.session().run()
        base = Path(self.config["evidence_dir"])
        self.assertTrue((base / "ui.pending.json").is_file())
        result = bc.sealed(base / "ui/result.json")
        self.assertTrue(result["remote_completion_unknown"])
        raw = bc.sealed(base / "ui" / result["commands"][-1]["path"])
        self.assertEqual(raw["stdout"], "partial")
        self.assertEqual(raw["remote_completion"], "UNKNOWN")
        count = len(self.fake.calls)
        with self.assertRaises(bc.Stop):
            self.session().run()
        with self.assertRaises(bc.Stop):
            self.session("launch").run()
        self.assertEqual(len(self.fake.calls), count)

    def test_interrupted_launch_pending_and_no_auto_cleanup(self):
        self.session().run()
        self.fake.mutation_error = KeyboardInterrupt()
        with self.assertRaises(KeyboardInterrupt):
            self.session("launch").run()
        base = Path(self.config["evidence_dir"])
        self.assertTrue((base / "launch.pending.json").exists())
        self.assertEqual(self.fake.calls[-1][7:], bc.launch_command())
        self.assertTrue(bc.sealed(base / "launch/result.json")["remote_completion_unknown"])

    def test_failed_receipt_write_keeps_pending(self):
        original = bc.seal
        def fail_command(path, value):
            if value.get("mutation") is True:
                raise OSError("disk full")
            return original(path, value)
        with patch.object(bc, "seal", side_effect=fail_command), self.assertRaises(OSError):
            self.session().run()
        self.assertTrue((Path(self.config["evidence_dir"]) / "ui.pending.json").exists())

    def test_missing_or_changed_ui_inputs_block_launch(self):
        with self.assertRaises(OSError):
            self.session("launch").run()
        self.assertEqual(self.fake.calls, [])
        self.session().run()
        changed = copy.deepcopy(self.inputs)
        changed["hashes"]["site_config"] = "changed"
        count = len(self.fake.calls)
        with self.assertRaisesRegex(bc.Stop, "identical inputs"):
            self.session("launch", inputs=changed).run()
        self.assertEqual(len(self.fake.calls), count)

    def test_tampered_command_or_picture_blocks_launch(self):
        self.session().run()
        base = Path(self.config["evidence_dir"])
        shot = base / "ui/screens/status.png"
        shot.write_bytes(picture() + b"extra")
        count = len(self.fake.calls)
        with self.assertRaises(bc.Stop):
            self.session("launch").run()
        self.assertEqual(len(self.fake.calls), count)
        shot.write_bytes(picture())
        result = bc.sealed(base / "ui/result.json")
        command = base / "ui" / result["commands"][0]["path"]
        command.write_text("{}\n")
        with self.assertRaises(bc.Stop):
            self.session("launch").run()

    def test_existing_process_unknown_wm_and_bad_png_are_unproven(self):
        cases = [(["shell", "pidof", bc.APP], (0, "123\n")), (["shell", "wm", "user-rotation"], (0, "unknown"))]
        for number, (args, value) in enumerate(cases):
            inputs = copy.deepcopy(self.inputs)
            inputs["config"]["evidence_dir"] = str(self.base / ("state-" + str(number)))
            fake = FakeADB(inputs["config"])
            fake.override[tuple(args)] = value
            with self.assertRaises(bc.Stop):
                self.session(inputs=inputs, fake=fake).run()
            self.assertFalse(any(a[7:] == bc.ui_command() for a in fake.calls))
        self.fake.bad_picture = True
        with self.assertRaises(bc.Stop):
            self.session().run()
        self.assertEqual(bc.sealed(Path(self.config["evidence_dir"]) / "ui/result.json")["status"], "FAILED_UNPROVEN")

    def test_local_missing_listener_blocks_before_remote_calls(self):
        s = self.session()
        s.listener = lambda: (_ for _ in ()).throw(bc.Stop("listener absent"))
        with self.assertRaisesRegex(bc.Stop, "listener absent"):
            s.run()
        self.assertEqual(self.fake.calls, [])

    def test_command_scope_no_fiber_writes_hardware_optin_or_secrets(self):
        self.session().run()
        self.session("launch").run()
        commands = [a[7:] for a in self.fake.calls]
        self.assertEqual(sum(a == bc.ui_command() for a in commands), 1)
        self.assertEqual(sum(a == bc.launch_command() for a in commands), 1)
        for args in commands:
            self.assertFalse(set(args) & {"sh", "install", "uninstall", "connect", "start-server", "kill-server", "root", "setprop", "broadcast", "clear", "input", "logcat", "screencap", "uiautomator", "settings"})
            self.assertFalse(any("km3_hardware" in word or "Bearer" in word or "password" in word or ";" in word for word in args))
            if args[:1] == ["pull"]:
                self.assertIn(args[1], [bc.PUBLIC + "/" + name + ".png" for name in bc.SHOTS])
        self.assertEqual(bc.IDENTITY["ro.boot.Board"], "0")
        self.assertNotIn("ro.product.board", bc.IDENTITY)

    def test_source_config_proof_drift_rechecked_immediately_before_mutation(self):
        session = self.session()
        session.refresh = lambda: {"changed": "source config or proof"}
        with self.assertRaisesRegex(bc.Stop, "local source/config/proof drift"):
            session.run()
        self.assertFalse(any(a[7:] == bc.ui_command() for a in self.fake.calls))
        self.assertFalse((Path(self.config["evidence_dir"]) / "ui.pending.json").exists())

    def test_prior_proof_and_review_bad_rejected_locally(self):
        # Construct valid public inputs for the negative guard cases. These are
        # synthetic values, never substituted at historical evidence paths.
        real_binding = {"test_apk_sha256": bc.TEST_SHA, "ui_source_sha256": bc.UI_SOURCE_SHA,
                        "reviewed": True, "files": {bc.UI_SOURCE: bc.UI_SOURCE_SHA}}
        real_proof = {"ok": True, "key_id": bc.KEY_ID, "process_uid": 10140, "target_uid": 10140,
                      "device_build_fingerprint": bc.IDENTITY["ro.build.fingerprint"],
                      "authorized_users_updated": False, "self_verified": True, "primary_retained": True}
        real_review = {"ok": True, "assertions": 24, "failures": 0, "checks": [True] * 24,
                       "key_id": bc.KEY_ID, "public_report_sha256": bc.PROOF_SHA, "trust_written": False}
        original_read = bc.read_json
        def valid_read(path):
            if Path(path) == bc.PREP / "binding.json": return real_binding
            if Path(path) == bc.ROOT / bc.PROOF_REL: return real_proof
            if Path(path) == bc.ROOT / bc.REVIEW_REL: return real_review
            return original_read(path)
        def valid_hash(path):
            relative = str(Path(path).relative_to(bc.ROOT)) if Path(path).is_relative_to(bc.ROOT) else "other"
            if relative == bc.PROOF_REL: return bc.PROOF_SHA
            return real_binding["files"].get(relative, "fixture")
        # Prove this fixture reaches the intended proof guards before testing
        # each rejection; a missing earlier prerequisite cannot make it pass.
        with patch.object(bc, "validate"), patch.object(bc, "read_json", side_effect=valid_read), patch.object(bc, "sha", side_effect=valid_hash):
            accepted = bc.local_inputs(self.config, self.base / "site.json")
        self.assertEqual(accepted["schema"], "km3-bc-inputs-v1")
        self.assertEqual(accepted["hashes"][bc.PROOF_REL], bc.PROOF_SHA)
        for field, replacement, review_case in [("key_id", "wrong", False), ("authorized_users_updated", True, False), ("failures", 1, True), ("assertions", 23, True), ("public_report_sha256", "wrong", True)]:
            with self.subTest(field=field):
                proof, review = copy.deepcopy(real_proof), copy.deepcopy(real_review)
                (review if review_case else proof)[field] = replacement
                def read(path):
                    if Path(path) == bc.PREP / "binding.json": return real_binding
                    if Path(path) == bc.ROOT / bc.PROOF_REL: return proof
                    if Path(path) == bc.ROOT / bc.REVIEW_REL: return review
                    return original_read(path)
                def hash_path(path):
                    relative = str(Path(path).relative_to(bc.ROOT)) if Path(path).is_relative_to(bc.ROOT) else "other"
                    if relative == bc.PROOF_REL: return bc.PROOF_SHA
                    return real_binding["files"].get(relative, "fixture")
                with patch.object(bc, "validate"), patch.object(bc, "read_json", side_effect=read), patch.object(bc, "sha", side_effect=hash_path):
                    with self.assertRaises(bc.Stop):
                        bc.local_inputs(self.config, self.base / "site.json")


if __name__ == "__main__":
    unittest.main()
