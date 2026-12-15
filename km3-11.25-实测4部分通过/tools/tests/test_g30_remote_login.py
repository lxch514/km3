import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import pty
import select
import shlex
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

SPEC = importlib.util.spec_from_file_location("g30_remote_login", Path(__file__).resolve().parents[1] / "testing/g30_remote_login.py")
g = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(g)
# Constructed so even this source file does not contain the complete sentinel.
SECRET = "G30-SENTINEL-" + "'\"$()/%s with space;`\\!"


def xml_view(c, empty=True, devices=False, focused="password", public_values=None):
    root = ET.Element("hierarchy", rotation="0")
    parent = ET.SubElement(root, "node", package=g.APP, bounds="[0,0][1000,900]")
    def node(parent, **attrs):
        return ET.SubElement(parent, "node", {"package": g.APP, "bounds": "[20,20][300,60]", **attrs})
    if devices:
        node(parent, text="选择设备", bounds="[20,100][300,150]")
        node(parent, text="在线信息来自服务器；进入后以当前通道的状态新鲜度为准。", bounds="[20,160][800,200]")
        button = node(parent, clickable="true", bounds="[20,230][400,280]")
        node(button, text="刷新设备", bounds="[20,230][400,280]")
    else:
        for index, key in enumerate(("server", "username", "password")):
            box = "[20,%d][500,%d]" % (100 + index * 100, 170 + index * 100)
            boxnode = node(parent, bounds=box)
            value = "" if key == "password" and empty else "MASKED" if key == "password" else (public_values or {"server": c["server_url"], "username": c["username"]})[key]
            node(boxnode, **{"class": "android.widget.EditText", "text": value, "password": str(key == "password").lower(), "focused": str(key == focused).lower(), "bounds": box})
            node(boxnode, text=g.LABELS[key])
        button = node(parent, clickable="true", enabled="false", bounds="[20,450][400,510]")
        node(button, text=g.LABELS["login"])
    return '<?xml version="1.0" encoding="UTF-8"?>' + ET.tostring(root, encoding="unicode") + "\r\nUI hierchary dumped to: /dev/tty\r\n"


class FakeADB:
    def __init__(self, c):
        self.c = c
        self.calls = []
        self.stopped = False
        self.restarted = False
        self.secure = False
        self.fail_cleanup = False
        self.secret_failure = False
        self.bad = None
        self.devices = False
        self.bootstrap_delay = 0
        self.restart_captures = 0
        self.raw = None
        self.ime_shown = False
        self.ime_unknown = False
        self.ime_sequence = []
        self.focused = None
        self.navigated_back = False
        self.overlay_blocked_taps = 0
        self.public_values = {"server": c["server_url"], "username": c["username"]}

    def __call__(self, argv, **kw):
        self.calls.append((argv, kw))
        a = argv[7:]
        text, rc = "", 0
        if a == ["get-state"]:
            text = "device"
        elif a[:2] == ["shell", "getprop"]:
            text = "WRONG" if self.bad == "identity" else self.c["identity"][a[2]]
        elif a == ["shell", "id"]:
            text = "uid=2000(shell) gid=2000(shell) groups=2000(shell)"
        elif a == ["shell", "run-as", g.APP, "id", "-u"]:
            text = "10140"
        elif a[:3] == ["shell", "pm", "path"]:
            text = "package:" + self.c["apks"][a[3]]["path"]
        elif a[:2] == ["shell", "sha256sum"]:
            item = next(v for v in self.c["apks"].values() if v["path"] == a[2])
            text = ("0" * 64 if self.bad == "apk" else item["sha256"]) + "  " + a[2]
        elif a[:4] == ["shell", "run-as", g.APP, "stat"]:
            text = "10140:600:regular file"
        elif a[:4] == ["shell", "run-as", g.APP, "sha256sum"]:
            text = ("0" * 64 if self.bad == "policy" else self.c["policy_sha256"]) + "  " + g.POLICY
        elif a == ["shell", "dumpsys", "window", "policy"]:
            text = "KeyguardServiceDelegate\n  secure=" + str(self.secure).lower()
        elif a == ["shell", "dumpsys", "input_method"]:
            if self.ime_unknown:
                text = "no recognized flags"
            else:
                manager, decor = self.ime_sequence.pop(0) if self.ime_sequence else (self.ime_shown, self.ime_shown)
                text = "mInputShown=%s\nmDecorViewVisible=%s\nmIsInputViewShown=true" % (str(manager).lower(), str(decor).lower())
        elif a == ["shell", "-tt", "uiautomator", "dump", "/dev/tty"]:
            if self.restarted:
                self.restart_captures += 1
            show_devices = self.devices and self.restarted and self.restart_captures > self.bootstrap_delay
            text = self.raw if self.raw is not None else xml_view(self.c, devices=show_devices, focused=None if self.restarted else self.focused, public_values=self.public_values)
        elif a[:3] == ["shell", "input", "tap"]:
            if self.ime_shown:
                self.overlay_blocked_taps += 1
            else:
                y = int(a[4])
                self.focused = {135: "server", 235: "username", 335: "password"}.get(y)
                self.ime_shown = self.focused is not None
        elif a == ["shell", "input", "keyevent", "KEYCODE_BACK"]:
            if self.ime_shown:
                self.ime_shown = False
            else:
                self.navigated_back = True
        elif a == ["shell", "input", "keyevent", "KEYCODE_DEL"]:
            if self.focused in self.public_values:
                self.public_values[self.focused] = ""
        elif a == ["shell", "am", "force-stop", g.APP]:
            if self.fail_cleanup:
                raise RuntimeError(SECRET)
            self.stopped = True
        elif a == ["shell", "am", "start", "-n", g.APP + "/.MainActivity"]:
            self.restarted = self.stopped
        elif a == ["shell", "pidof", g.APP]:
            text = "202" if self.restarted else "" if self.stopped else "101"
            rc = 0 if text else 1
        elif a == ["shell", "-T", "sh", "-s"]:
            if kw["stdout"] == subprocess.DEVNULL:
                if self.secret_failure:
                    raise subprocess.TimeoutExpired(argv, 1, output=SECRET.encode(), stderr=SECRET.encode())
            elif self.focused in self.public_values:
                for line in kw["input"].decode().splitlines():
                    words = shlex.split(line)
                    if words[:2] == ["input", "text"]:
                        self.public_values[self.focused] += words[2]
                    elif words == ["input", "keyevent", "KEYCODE_SPACE"]:
                        self.public_values[self.focused] += " "
                # Actual G30 input text reopens IME even after it was hidden.
                self.ime_shown = True
        return subprocess.CompletedProcess(argv, rc, text.encode(), b"")


class LoginTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.c = json.loads((Path(__file__).parent / "fixtures/g30-login-site.json").read_text())
        # The runner is fake; an existing local executable supplies only its hash.
        self.c["adb"] = os.path.realpath(sys.executable)
        self.c["authorized_mode"] = "execute"
        self.c["attempt"] = "attempt-stub"
        self.c["source_sha256"] = {}
        for source in g.SOURCE_FILES:
            path = root / source
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("frozen stub source\n")
            self.c["source_sha256"][source] = g.sha(path)
        self.addCleanup(patch.stopall)
        patch.object(g, "ROOT", root).start()
        patch.object(g, "EVIDENCE", root / "evidence").start()
        self.fake = FakeADB(self.c)
        self.tty_calls = 0
        self.secret_calls = 0

    @contextlib.contextmanager
    def tty(self):
        self.tty_calls += 1
        yield io.StringIO()

    def secret(self, tty):
        self.secret_calls += 1
        return SECRET

    def run_mode(self, mode="execute", reader=None):
        if mode in {"probe", "prepare", "execute"}:
            self.c["authorized_mode"] = mode
            if mode == "probe":
                self.c["source_sha256"] = {g.SOURCE_FILES[0]: self.c["source_sha256"][g.SOURCE_FILES[0]]}
        return g.run(self.c, mode, g.plan_sha(g.plan(self.c)), runner=self.fake,
                     listener=lambda c: None, sleep=lambda s: None,
                     tty_context=self.tty, secret_reader=reader or self.secret)

    def test_default_dry_run_has_zero_adb_getpass_or_writes(self):
        result = self.run_mode("dry_run")
        self.assertEqual(result["mode"], "LOCAL_DRY_RUN_ZERO_ADB_ZERO_GETPASS")
        self.assertEqual((self.fake.calls, self.tty_calls, self.secret_calls), ([], 0, 0))
        self.assertFalse(g.EVIDENCE.exists())

    def test_metadata_only(self):
        result = self.run_mode("preflight")
        self.assertEqual(result["status"], "METADATA_GUARDS_MATCH")
        self.assertEqual(self.secret_calls, 0)
        self.assertFalse(any("uiautomator" in a or "input" in a for a, _ in self.fake.calls))

    def test_probe_exactly_one_dump_no_input_or_secret(self):
        result = self.run_mode("probe")
        self.assertEqual(result["prepared"]["field_count"], 3)
        self.assertEqual(sum("uiautomator" in a for a, _ in self.fake.calls), 1)
        self.assertFalse(any("-s" == a[-1] for a, _ in self.fake.calls))
        self.assertEqual(self.secret_calls, 0)

    def test_prepare_never_reads_password(self):
        result = self.run_mode("prepare")
        self.assertEqual(result["status"], "PUBLIC_FORM_READY_NO_PASSWORD")
        self.assertEqual(self.secret_calls, 0)

    def test_ime_overlay_cannot_steal_later_taps_or_redirect_public_values(self):
        self.fake.ime_shown = True
        self.fake.focused = "server"
        self.fake.public_values = {"server": self.c["username"], "username": ""}
        result = self.run_mode("prepare")
        self.assertEqual(result["status"], "PUBLIC_FORM_READY_NO_PASSWORD")
        self.assertEqual(self.fake.public_values, {"server": self.c["server_url"], "username": self.c["username"]})
        self.assertEqual(self.fake.focused, "password")
        self.assertTrue(self.fake.ime_shown)
        self.assertTrue(result["prepared"]["ime_shown_before_secret"])
        self.assertFalse(self.fake.navigated_back)
        self.assertEqual(self.fake.overlay_blocked_taps, 0)

    def test_unknown_ime_visibility_fails_closed_before_public_input_or_secret(self):
        self.fake.ime_unknown = True
        result = self.run_mode("prepare")
        self.assertEqual(result["status"], "STOPPED_REDACTED")
        self.assertFalse(any(a[7:10] == ["shell", "input", "tap"] for a, _ in self.fake.calls))
        self.assertEqual(self.secret_calls, 0)

    def test_cached_ime_view_true_does_not_override_hidden_decor(self):
        session = g.Session(self.c, self.fake, sleep=lambda _: None)
        self.assertFalse(session.ime_visible())
        self.assertTrue(session.ime_checks[-1]["mIsInputViewShown"]["values"][0])

    def test_post_back_transient_visibility_polls_once_without_second_back(self):
        self.fake.ime_shown = True
        self.fake.ime_sequence = [(True, True), (False, True), (False, False)]
        session = g.Session(self.c, self.fake, sleep=lambda _: None)
        session.hide_ime()
        self.assertEqual(sum(a[-1] == "KEYCODE_BACK" for a, _ in self.fake.calls), 1)
        self.assertEqual(len(session.ime_checks), 3)
        self.assertTrue(all(kw["timeout"] <= 0.75 for a, kw in self.fake.calls if a[-1] == "input_method" and kw["timeout"] != 35))

    def test_permanent_post_back_unknown_never_proceeds_or_sends_second_back(self):
        self.fake.ime_shown = True
        self.fake.ime_sequence = [(True, True)] + [(False, True)] * 6
        session = g.Session(self.c, self.fake, sleep=lambda _: None)
        with self.assertRaisesRegex(g.Stop, "^IME_NOT_HIDDEN$"):
            session.hide_ime()
        self.assertEqual(sum(a[-1] == "KEYCODE_BACK" for a, _ in self.fake.calls), 1)
        self.assertEqual(len(session.ime_checks), 7)

    def test_wrong_identity_apk_policy_all_stop_before_secret(self):
        for kind in ("identity", "apk", "policy"):
            with self.subTest(kind=kind):
                self.c["attempt"] = "attempt-" + kind
                self.fake.bad = kind
                result = self.run_mode()
                self.assertEqual(result["status"], "STOPPED_REDACTED")
                self.assertEqual(self.secret_calls, 0)
                self.assertFalse(any("uiautomator" in a for a, _ in self.fake.calls))

    def test_secure_lock_refused_before_gui(self):
        self.fake.secure = True
        result = self.run_mode()
        self.assertEqual(result["status"], "STOPPED_REDACTED")
        self.assertEqual(self.secret_calls, 0)
        self.assertFalse(any("input" in a for a, _ in self.fake.calls))

    def test_non_tty_refused_before_adb(self):
        with patch.object(g.sys.stdin, "isatty", return_value=False):
            with self.assertRaises(g.Stop):
                g.run(self.c, "execute", g.plan_sha(g.plan(self.c)), runner=self.fake)
        self.assertEqual(self.fake.calls, [])

    def test_getpass_fallback_warning_is_error(self):
        def fallback(*args, **kwargs):
            import warnings
            warnings.warn("do not echo", g.getpass.GetPassWarning)
            return SECRET
        with patch.object(g.getpass, "getpass", side_effect=fallback):
            with self.assertRaises(g.getpass.GetPassWarning):
                g.tty_secret(io.StringIO())

    def test_real_pty_roundtrip_hides_echo_and_restores_terminal(self):
        child, master = pty.fork()
        if child == 0:
            try:
                before = termios.tcgetattr(0)
                with g.local_tty() as tty:
                    value = g.tty_secret(tty)
                ok = value == SECRET and termios.tcgetattr(0) == before
                os.write(1, b"PTY_OK\n" if ok else b"PTY_FAIL\n")
                os._exit(0 if ok else 1)
            except BaseException:
                os.write(1, b"PTY_FAIL\n")
                os._exit(1)
        output = bytearray()
        sent = False
        echo_disabled = False
        deadline = time.monotonic() + 5
        status = None
        try:
            while time.monotonic() < deadline:
                if not select.select([master], [], [], 0.1)[0]:
                    continue
                try:
                    chunk = os.read(master, 8192)
                except OSError:
                    break
                if not chunk:
                    break
                output.extend(chunk)
                if b"G30 " in output and not sent:
                    echo_disabled = not bool(termios.tcgetattr(master)[3] & termios.ECHO)
                    os.write(master, SECRET.encode() + b"\n")
                    sent = True
                if b"PTY_OK" in output or b"PTY_FAIL" in output:
                    break
            waited, status = os.waitpid(child, os.WNOHANG)
            if not waited:
                if b"PTY_OK" not in output:
                    os.kill(child, 9)
                _, status = os.waitpid(child, 0)
        finally:
            os.close(master)
        self.assertTrue(sent)
        self.assertTrue(echo_disabled)
        self.assertEqual(os.waitstatus_to_exitcode(status), 0)
        self.assertIn(b"PTY_OK", output)
        self.assertNotIn(SECRET.encode(), output)
        self.assertEqual(self.fake.calls, [])
        self.assertFalse(g.EVIDENCE.exists())

    def test_exact_ascii_roundtrip_without_shell_expansion_or_percent_rewrite(self):
        for value in (SECRET, "".join(map(chr, range(32, 127)))):
            payload = g.secret_payload(value, (90, 80))
            # Stub input in a real POSIX shell; arguments stay in memory, no files.
            script = b'input() { printf "%s\\000" "$@"; }\n' + payload
            p = subprocess.run(["sh", "-s"], input=script, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
            args = p.stdout.decode().split("\0")[:-1]
            output, i = "", 0
            while i < len(args):
                op = args[i]
                if op == "text":
                    output += args[i + 1].replace("%s", " ")
                    i += 2
                elif op == "keyevent":
                    self.assertEqual(args[i + 1], "KEYCODE_SPACE")
                    output += " "
                    i += 2
                elif op == "tap":
                    self.assertEqual(args[i + 1:i + 3], ["90", "80"])
                    i += 3
                else:
                    self.fail("unexpected input operation")
            self.assertEqual(output, value)
            self.assertEqual(p.stderr, b"")

    def test_unicode_control_empty_and_overlength_rejected(self):
        for value in ("", "中文", "a\n", "a\x7f", "a" * 129):
            with self.subTest(length=len(value)):
                with self.assertRaisesRegex(g.Stop, "^PASSWORD_UNSUPPORTED$"):
                    g.secret_payload(value, (1, 2))

    def test_credential_activation_is_opt_in_one_back_settle_and_one_tap(self):
        generic = g.secret_payload(SECRET, (90, 80)).decode().splitlines()
        self.assertNotIn("input keyevent KEYCODE_BACK", generic)
        credential = g.secret_payload(SECRET, (90, 80), credential_activation=True).decode().splitlines()
        self.assertEqual(credential[-3:], ["input keyevent KEYCODE_BACK", "sleep 0.8", "input tap 90 80"])
        self.assertEqual(credential.count("input keyevent KEYCODE_BACK"), 1)
        self.assertEqual(sum(line.startswith("input tap ") for line in credential), 1)
        self.assertNotIn("KEYCODE_ENTER", "\n".join(credential))

    def test_sentinel_absent_outputs_receipts_files_errors_and_host_argv(self):
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            result = self.run_mode()
        self.assertEqual(result["status"], "CLEAN_RESTART_CONFIRMED")
        self.assertEqual(result["login_result"], "UNKNOWN")
        self.assertTrue(result["cleanup_confirmed"])
        self.assertNotIn(SECRET, stdout.getvalue() + stderr.getvalue() + json.dumps(result))
        for a, kw in self.fake.calls:
            self.assertNotIn(SECRET, " ".join(a))
            if kw["stdout"] == subprocess.DEVNULL:
                self.assertEqual(kw["stderr"], subprocess.DEVNULL)
                self.assertEqual(a[-4:], ["shell", "-T", "sh", "-s"])
        for path in g.EVIDENCE.rglob("*"):
            if path.is_file():
                self.assertNotIn(SECRET.encode(), path.read_bytes())

    def test_no_dump_between_secret_and_new_process(self):
        result = self.run_mode()
        self.assertTrue(result["prepared"]["ime_shown_before_secret"])
        self.assertTrue(result["prepared"]["password_empty"])
        self.assertTrue(result["prepared"]["password_focused"])
        self.assertTrue(result["prepared"]["public_values_match"])
        self.assertEqual(result["prepared"]["login_bounds_source"], "PROVEN_IME_HIDDEN_LAYOUT")
        phases = [e["phase"] for e in result["commands"]]
        segment = phases[phases.index("secret_stdin"):]
        self.assertEqual(segment[:5], ["secret_stdin", "cleanup_stop", "cleanup_pid", "cleanup_start", "cleanup_pid"])
        self.assertEqual(segment[5:], ["ui_empty_only"] * 3)

    def test_restart_failure_retains_hold_blocks_all_other_modes(self):
        self.fake.fail_cleanup = True
        result = self.run_mode()
        self.assertTrue(result["hold_retained"])
        self.assertFalse(result["cleanup_confirmed"])
        self.assertTrue((g.EVIDENCE / "hold.json").exists())
        self.c["attempt"] = "attempt-next"
        calls = len(self.fake.calls)
        with self.assertRaises(g.Stop):
            self.run_mode("preflight")
        self.assertEqual(len(self.fake.calls), calls)
        self.assertNotIn(SECRET, json.dumps(result))

    def test_secret_failure_redacted_and_cleanup_still_runs(self):
        self.fake.secret_failure = True
        result = self.run_mode()
        self.assertEqual(result["status"], "STOPPED_REDACTED")
        self.assertTrue(result["cleanup_confirmed"])
        self.assertFalse(result["hold_retained"])
        self.assertNotIn(SECRET, json.dumps(result))

    def test_getpass_cancel_and_credential_exception_both_cleanup(self):
        for i, error in enumerate((KeyboardInterrupt(), RuntimeError(SECRET))):
            self.c["attempt"] = "attempt-cancel-" + str(i)
            self.fake.stopped = self.fake.restarted = False
            def reader(tty):
                raise error
            result = self.run_mode(reader=reader)
            self.assertTrue(result["cleanup_confirmed"])
            self.assertNotIn(SECRET, json.dumps(result))

    def test_duplicate_execute_cannot_retry(self):
        self.run_mode()
        calls = len(self.fake.calls)
        with self.assertRaises(FileExistsError):
            self.run_mode()
        self.assertEqual(len(self.fake.calls), calls)
        self.assertEqual(self.secret_calls, 1)

    def test_missing_label_or_nonempty_password_blocks_before_getpass(self):
        for i, raw in enumerate((xml_view(self.c).replace("服务器地址（HTTPS）", "UNKNOWN"), xml_view(self.c, empty=False))):
            self.c["attempt"] = "attempt-invalid-" + str(i)
            self.fake.raw = raw
            result = self.run_mode("prepare")
            self.assertEqual(result["status"], "STOPPED_REDACTED")
            self.assertEqual(self.secret_calls, 0)

    def test_post_restart_devices_page_is_required_for_positive_status(self):
        self.fake.devices = True
        result = self.run_mode()
        self.assertEqual(result["login_result"], "POST_RESTART_DEVICES_PAGE")

    def test_devices_known_label_normalization_has_positive_and_collision_guards(self):
        raw = xml_view(self.c, devices=True)
        public = {"server": self.c["server_url"], "username": self.c["username"]}
        self.assertEqual(g.ui_summary(raw, public)["page"], "DEVICES")
        for label in ("选择设备", "刷新设备", "在线信息来自服务器；进入后以当前通道的状态新鲜度为准。"):
            raw = raw.replace(label, "".join(ch if ord(ch) <= 126 else "?" for ch in label))
        self.assertEqual(g.ui_summary(raw, public)["page"], "DEVICES")
        # Four question marks alone cannot establish two distinct labels.
        self.assertEqual(g.ui_summary(raw.replace('clickable="true"', 'clickable="false"'), public)["page"], "UNKNOWN")
        description = "在线信息来自服务器；进入后以当前通道的状态新鲜度为准。"
        self.assertEqual(g.ui_summary(raw.replace("?" * len(description), "unknown"), public)["page"], "UNKNOWN")

    def test_execute_cli_is_concise_and_never_claims_unknown_as_success(self):
        for login_result, cleanup, hold, expected_rc in (("POST_RESTART_DEVICES_PAGE", True, False, 0), ("UNKNOWN", True, False, 2), ("UNKNOWN", False, True, 1)):
            result = {"status": "CLEAN_RESTART_CONFIRMED", "login_result": login_result, "cleanup_confirmed": cleanup, "hold_retained": hold, "commands": [{"argv": ["public-adb"]}] * 100}
            output, errors = io.StringIO(), io.StringIO()
            with patch.object(g, "run", return_value=result), patch.object(g, "read_json", return_value=self.c), patch.object(g.signal, "signal"), contextlib.redirect_stdout(output), contextlib.redirect_stderr(errors):
                rc = g.main(["--execute", "--approved-plan-sha256", "0" * 64])
            self.assertEqual(rc, expected_rc)
            self.assertNotIn("argv", output.getvalue())
            self.assertNotIn(SECRET, output.getvalue() + errors.getvalue())
            self.assertIn("脱敏回执：", output.getvalue())
            self.assertLessEqual(len(output.getvalue().splitlines()), 4)
            self.assertIn("请等待密码提示后再输入", output.getvalue())
            if login_result == "UNKNOWN":
                self.assertNotIn("登录状态已确认", output.getvalue())

    def test_post_restart_bootstrap_wait_is_bounded_and_after_new_pid(self):
        self.fake.devices = True
        self.fake.bootstrap_delay = 2
        result = self.run_mode()
        self.assertEqual(result["login_result"], "POST_RESTART_DEVICES_PAGE")
        self.assertEqual(self.fake.restart_captures, 3)

    def test_capture_barrier_rejects_arbitrary_commands(self):
        session = g.Session(self.c, self.fake)
        session.secret_active = True
        with self.assertRaises(g.Stop):
            session.capture()
        with self.assertRaises(g.Stop):
            session.ime_visible()
        self.assertEqual(self.fake.calls, [])

    def test_concurrent_copy_refused_by_phase_lock_before_adb(self):
        g.EVIDENCE.mkdir()
        fd = os.open(g.EVIDENCE / "phase.lock", os.O_CREAT | os.O_RDWR, 0o600)
        try:
            g.fcntl.flock(fd, g.fcntl.LOCK_EX | g.fcntl.LOCK_NB)
            with self.assertRaisesRegex(g.Stop, "^EXCLUSIVE_PHASE_BUSY$"):
                self.run_mode("preflight")
            self.assertEqual(self.fake.calls, [])
        finally:
            os.close(fd)

    def test_approval_and_source_drift_refused(self):
        self.c["authorized_mode"] = "prepare"
        with self.assertRaises(g.Stop):
            g.run(self.c, "prepare", "0" * 64, runner=self.fake)
        self.c["source_sha256"][g.SOURCE_FILES[0]] = "0" * 64
        with self.assertRaises(g.Stop):
            self.run_mode()
        self.assertEqual(self.fake.calls, [])

    def test_probe_plan_cannot_authorize_prepare_or_execute(self):
        self.c["authorized_mode"] = "probe"
        self.c["source_sha256"] = {g.SOURCE_FILES[0]: self.c["source_sha256"][g.SOURCE_FILES[0]]}
        approved = g.plan_sha(g.plan(self.c))
        for mode in ("prepare", "execute"):
            with self.assertRaisesRegex(g.Stop, "^PLAN_MODE_MISMATCH$"):
                g.run(self.c, mode, approved, runner=self.fake, tty_context=self.tty, secret_reader=self.secret)
        self.assertEqual((self.fake.calls, self.tty_calls, self.secret_calls), ([], 0, 0))

    def test_legacy_ascii_dump_labels_require_exact_form(self):
        raw = xml_view(self.c)
        for label in g.LABELS.values():
            raw = raw.replace(label, "".join(ch if ord(ch) <= 126 else "?" for ch in label))
        summary = g.ui_summary(raw, {"server": self.c["server_url"], "username": self.c["username"]})
        self.assertTrue(summary["password_empty"])
        self.assertTrue(summary["public_values_match"])
        with self.assertRaises(g.Stop):
            g.ui_summary(raw.replace("??????HTTPS?", "unknown"), {"server": self.c["server_url"], "username": self.c["username"]})


if __name__ == "__main__":
    unittest.main()
