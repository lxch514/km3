import importlib.util
import json
import stat
import os
from pathlib import Path
import tempfile
import subprocess
import traceback
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location("km3_acme", Path(__file__).with_name("km3-acme.py"))
acme = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(acme)
IMAGE = "docker.io/certbot/certbot@sha256:" + "a" * 64
VALID = "CERTBOT_IMAGE=" + IMAGE + "\nACME_EMAIL=operator@example.org\n"


class ConfigurationTests(unittest.TestCase):
    def test_pinned_official_image_and_confirmed_email(self):
        self.assertEqual(acme.settings(VALID)["CERTBOT_IMAGE"], IMAGE)

    def test_rejects_unpinned_mirror_unknown_duplicate_placeholder(self):
        cases = [VALID.replace(IMAGE, "certbot/certbot:latest"), VALID.replace("docker.io", "dockerXio"),
                 VALID + "UNKNOWN=1\n", VALID + "ACME_EMAIL=other@example.org\n",
                 VALID.replace("operator@example.org", "REPLACE_WITH_CONTACT"),
                 VALID.replace("operator@example.org", "operator@exampleXorg")]
        for text in cases:
            with self.subTest(text=text):
                with self.assertRaises(acme.DeploymentError):
                    acme.settings(text)

    def test_disk_gate_never_cleans_and_reserves_one_gibibyte(self):
        with patch.object(acme.shutil, "disk_usage") as usage:
            usage.return_value.free = 1024 ** 3 + 32 * 1024 ** 2
            with self.assertRaises(acme.DeploymentError):
                acme.disk_gate()
            usage.return_value.free = 2 * 1024 ** 3
            acme.disk_gate()

    def test_certbot_has_no_ports_or_socket_and_requires_preloaded_digest(self):
        with tempfile.TemporaryDirectory() as directory, patch.object(acme, "CERTROOT", Path(directory)):
            with patch.object(acme, "run", return_value=b"") as run:
                acme.certbot(acme.settings(VALID), "issue")
        inspect, execute = [call.args[0] for call in run.call_args_list]
        self.assertEqual(inspect, ["/usr/bin/docker", "image", "inspect", IMAGE])
        for option in ["--pull=never", "--read-only", "--cap-drop=ALL", "10001:10001", "--domain=" + acme.DOMAIN]:
            self.assertIn(option, execute)
        self.assertNotIn("-p", execute)
        self.assertFalse(any("docker.sock" in argument for argument in execute))
        self.assertNotIn("--standalone", execute)
        self.assertIn("--webroot", execute)

    def test_staging_dry_run_does_not_request_deploy_hooks(self):
        with patch.object(acme, "run", return_value=b"") as run:
            acme.certbot(acme.settings(VALID), "dry-run")
        execute = run.call_args_list[-1].args[0]
        self.assertIn("--dry-run", execute)
        self.assertIn("--no-directory-hooks", execute)
        self.assertNotIn("--run-deploy-hooks", execute)


class LocalImageTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.proof = Path(self.temp.name) / "acme-provenance.json"
        self.image = "sha256:" + "b" * 64
        self.manifest = {"imageId": self.image, "baseDigest": "python@sha256:" + "c" * 64,
                         "certbotVersion": "5.4.0", "wheels": [{"name": "certbot", "version": "5.4.0", "sha256": "d" * 64}]}
        self.proof.write_text(json.dumps(self.manifest), encoding="utf-8")
        self.proof.chmod(0o600)
        self.override = patch.object(acme, "PROVENANCE", self.proof)
        self.override.start()
        self.addCleanup(self.override.stop)
        self.config = "CERTBOT_IMAGE=" + self.image + "\nACME_EMAIL=operator@example.org\nACME_PROVENANCE_PATH=" + str(self.proof) + "\n"

    def root_file(self):
        # Unprivileged tests exercise real files; only root ownership is simulated.
        actual = self.proof.stat()
        values = list(actual)
        values[4] = 0
        return os.stat_result(values)

    def test_local_id_with_private_proof_and_matching_inspect_runs_without_pull(self):
        with patch.object(acme.os, "fstat", return_value=self.root_file()), patch.object(acme, "run", side_effect=[(self.image + "\n").encode(), b""]) as command:
            acme.certbot(acme.settings(self.config), "dry-run")
        inspect, execute = [call.args[0] for call in command.call_args_list]
        self.assertEqual(inspect, [acme.DOCKER, "image", "inspect", "--format", "{{.Id}}", self.image])
        self.assertIn("--pull=never", execute)
        self.assertIn(self.image, execute)
        self.assertEqual(self.manifest["imageId"], self.image)

    def test_missing_or_uncontrolled_proof_and_invalid_manifest_are_rejected(self):
        for text in [self.config.replace("ACME_PROVENANCE_PATH=" + str(self.proof) + "\n", ""),
                     self.config.replace(str(self.proof), "/etc/other/proof.json")]:
            with self.subTest(config="missing-or-wrong-path"), self.assertRaises(acme.DeploymentError):
                acme.settings(text)
        archived = self.proof.with_suffix(".saved")
        self.proof.rename(archived)
        try:
            with patch.object(acme, "run") as command:
                with self.assertRaises(acme.DeploymentError):
                    acme.certbot(acme.settings(self.config), "dry-run")
                self.proof.symlink_to(archived)
                with self.assertRaises(acme.DeploymentError):
                    acme.certbot(acme.settings(self.config), "dry-run")
                command.assert_not_called()
        finally:
            if self.proof.is_symlink():
                self.proof.unlink()
            archived.rename(self.proof)
        invalid = [dict(self.manifest, imageId="sha256:" + "e" * 64),
                   dict(self.manifest, baseDigest="mirror.invalid/python@sha256:" + "c" * 64),
                   dict(self.manifest, certbotVersion="9.9.9"), dict(self.manifest, wheels=[]),
                   dict(self.manifest, wheels=[{"name": "certbot", "version": "5.4.0", "sha256": "invalid"}])]
        for manifest in invalid:
            self.proof.write_text(json.dumps(manifest), encoding="utf-8")
            with self.subTest(manifest="invalid"), patch.object(acme.os, "fstat", return_value=self.root_file()), patch.object(acme, "run") as command:
                with self.assertRaises(acme.DeploymentError):
                    acme.certbot(acme.settings(self.config), "dry-run")
                command.assert_not_called()
        self.proof.write_text(json.dumps(self.manifest), encoding="utf-8")
        for mode, owner in [(0o644, 0), (0o600, 1000)]:
            info = list(self.proof.stat())
            info[0], info[4] = stat.S_IFREG | mode, owner
            with self.subTest(mode=mode, owner=owner), patch.object(acme.os, "fstat", return_value=os.stat_result(info)), patch.object(acme, "run") as command:
                with self.assertRaises(acme.DeploymentError):
                    acme.certbot(acme.settings(self.config), "dry-run")
                command.assert_not_called()

    def test_actual_inspect_id_mismatch_rejects_before_certbot_execution(self):
        with patch.object(acme.os, "fstat", return_value=self.root_file()), patch.object(acme, "run", return_value=("sha256:" + "f" * 64).encode()) as command:
            with self.assertRaises(acme.DeploymentError):
                acme.certbot(acme.settings(self.config), "dry-run")
            self.assertEqual(command.call_count, 1)


class CommandBoundaryTests(unittest.TestCase):
    def test_timeout_and_oserror_become_safe_deployment_errors(self):
        arguments = [acme.DOCKER, "exec", "private-test-argument"]
        failures = [subprocess.TimeoutExpired(arguments, 600, output=b"private-test-output", stderr=b"private-test-stderr"),
                    OSError("private-test-oserror")]
        for failure in failures:
            with self.subTest(failure=type(failure).__name__):
                with patch.object(acme.subprocess, "run", side_effect=failure) as command:
                    with self.assertRaises(acme.DeploymentError) as caught:
                        acme.run(arguments, data=b"private-test-input")
                command.assert_called_once_with(arguments, input=b"private-test-input", stdout=subprocess.PIPE,
                                                stderr=subprocess.PIPE, check=False, timeout=600)
                rendered = "".join(traceback.format_exception(caught.exception))
                self.assertNotIn("private-test-", rendered)


class PublishTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.certroot = self.root / "certificates"
        (self.certroot / "releases").mkdir(parents=True)
        self.files = {}
        for name in ["fullchain.pem", "privkey.pem"]:
            path = self.root / name
            path.write_bytes(b"safe-test-fixture-not-a-real-key")
            self.files[name] = path
        self.override = patch.object(acme, "CERTROOT", self.certroot)
        self.override.start()
        self.addCleanup(self.override.stop)
        self.addCleanup(self.temp.cleanup)

    def test_first_issue_does_not_reload_old_ingress(self):
        with patch.object(acme, "run") as run:
            self.assertTrue(acme.publish(self.files, "b" * 64, False))
        self.assertFalse(run.called)
        self.assertEqual(os.readlink(self.certroot / "current"), "releases/" + "b" * 64)
        self.assertEqual((self.certroot / "current/privkey.pem").stat().st_mode & 0o777, 0o600)

    def test_issue_rejects_existing_current_before_any_command(self):
        current = self.certroot / "current"
        existing = self.certroot / "existing"
        existing.mkdir()
        for kind in ["file", "valid-link", "broken-link"]:
            with self.subTest(kind=kind):
                if kind == "file":
                    current.write_bytes(b"existing-pointer-must-not-change")
                else:
                    current.symlink_to("existing" if kind == "valid-link" else "missing")
                before = current.lstat()
                target = os.readlink(current) if current.is_symlink() else current.read_bytes()
                try:
                    success = subprocess.CompletedProcess([], 0, stdout=b"", stderr=b"")
                    with patch.object(acme.subprocess, "run", return_value=success) as command:
                        with self.assertRaisesRegex(acme.DeploymentError, "renew"):
                            acme.certbot(acme.settings(VALID), "issue")
                    command.assert_not_called()
                    self.assertEqual(current.lstat().st_ino, before.st_ino)
                    self.assertEqual(os.readlink(current) if current.is_symlink() else current.read_bytes(), target)
                finally:
                    current.unlink()

    def test_unchanged_certificate_never_reloads(self):
        acme.publish(self.files, "b" * 64, False)
        with patch.object(acme, "run") as run:
            self.assertFalse(acme.publish(self.files, "b" * 64, True))
        self.assertFalse(run.called)

    def test_test_failure_restores_previous_pointer_without_restart(self):
        acme.publish(self.files, "b" * 64, False)
        with patch.object(acme, "run", side_effect=[acme.DeploymentError("test failure"), b"", b""]) as run:
            with self.assertRaises(acme.DeploymentError):
                acme.publish(self.files, "c" * 64, True)
        self.assertEqual(os.readlink(self.certroot / "current"), "releases/" + "b" * 64)
        commands = [call.args[0] for call in run.call_args_list]
        self.assertEqual(commands, [[acme.DOCKER, "exec", "rtmp-server", "nginx", "-t"],
                                    [acme.DOCKER, "exec", "rtmp-server", "nginx", "-t"],
                                    [acme.DOCKER, "exec", "rtmp-server", "nginx", "-s", "reload"]])
        self.assertFalse(any("restart" in command for command in commands))

    def test_real_command_timeout_or_oserror_restores_previous_pointer(self):
        acme.publish(self.files, "b" * 64, False)
        success = subprocess.CompletedProcess([], 0, stdout=b"", stderr=b"")
        failures = [subprocess.TimeoutExpired(["private-test-argument"], 600, output=b"private-test-output"),
                    OSError("private-test-oserror")]
        for stage in [0, 1]:
            for failure in failures:
                with self.subTest(stage=stage, failure=type(failure).__name__):
                    acme.switch_link("releases/" + "b" * 64)
                    effects = [success] * stage + [failure, success, success]
                    with patch.object(acme.subprocess, "run", side_effect=effects) as command:
                        with self.assertRaisesRegex(acme.DeploymentError, "已恢复旧指向") as caught:
                            acme.publish(self.files, "c" * 64, True)
                    self.assertEqual(os.readlink(self.certroot / "current"), "releases/" + "b" * 64)
                    commands = [call.args[0] for call in command.call_args_list]
                    expected = [[acme.DOCKER, "exec", "rtmp-server", "nginx", "-t"]]
                    if stage == 1:
                        expected.append([acme.DOCKER, "exec", "rtmp-server", "nginx", "-s", "reload"])
                    expected.extend([[acme.DOCKER, "exec", "rtmp-server", "nginx", "-t"],
                                     [acme.DOCKER, "exec", "rtmp-server", "nginx", "-s", "reload"]])
                    self.assertEqual(commands, expected)
                    self.assertNotIn("private-test-", "".join(traceback.format_exception(caught.exception)))

    def test_rollback_command_failure_reports_unknown_nginx_state(self):
        acme.publish(self.files, "b" * 64, False)
        success = subprocess.CompletedProcess([], 0, stdout=b"", stderr=b"")
        for rollback_stage in [0, 1]:
            for rollback_failure in [subprocess.TimeoutExpired(["private-test-rollback"], 600),
                                     OSError("private-test-rollback")]:
                with self.subTest(stage=rollback_stage, failure=type(rollback_failure).__name__):
                    acme.switch_link("releases/" + "b" * 64)
                    effects = [success, subprocess.TimeoutExpired(["private-test-publish"], 600)]
                    effects.extend([success] * rollback_stage + [rollback_failure])
                    with patch.object(acme.subprocess, "run", side_effect=effects) as command:
                        with self.assertRaisesRegex(acme.DeploymentError, "回滚未完成.*Nginx状态未知") as caught:
                            acme.publish(self.files, "c" * 64, True)
                    self.assertEqual(os.readlink(self.certroot / "current"), "releases/" + "b" * 64)
                    self.assertEqual(command.call_count, 3 + rollback_stage)
                    self.assertNotIn("已恢复旧指向", str(caught.exception))
                    self.assertNotIn("private-test-", "".join(traceback.format_exception(caught.exception)))
                    self.assertFalse(any("restart" in call.args[0] for call in command.call_args_list))

    def test_uncontrolled_current_pointer_rejected(self):
        (self.certroot / "current").symlink_to("/outside")
        with self.assertRaises(acme.DeploymentError):
            acme.publish(self.files, "b" * 64, True)


if __name__ == "__main__":
    unittest.main()
