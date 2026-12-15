"""Offline fixed-snapshot acceptance using only disposable local Git repositories."""

import contextlib
import copy
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import MagicMock, patch


SCRIPT = Path(__file__).resolve().parents[1] / "fetch_third_party.py"
SPEC = importlib.util.spec_from_file_location("fetch_third_party", SCRIPT)
fetch = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fetch)


def local_git(root, *args):
    result = subprocess.run(["git", "-C", str(root), *args], check=True,
                            capture_output=True, env=fetch.git_environment())
    return result.stdout.decode().strip()


class FetchThirdPartyTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="km3-fetch-test-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.upstream = self.root / "upstream"
        self.upstream.mkdir()
        local_git(self.upstream, "init", "--quiet", "--template=")
        local_git(self.upstream, "config", "user.name", "Offline fixture")
        local_git(self.upstream, "config", "user.email", "fixture@example.invalid")
        self.files = {".gitignore": b"*.ignored\n", "payload.bin": b"fixed\x00payload\n", "dir/readme": b"fixture\n"}
        for path, content in self.files.items():
            target = self.upstream / path
            target.parent.mkdir(exist_ok=True)
            target.write_bytes(content)
        (self.upstream / "dir/link").symlink_to("../payload.bin")
        local_git(self.upstream, "add", ".")
        local_git(self.upstream, "commit", "--quiet", "-m", "fixture")
        self.commit = local_git(self.upstream, "rev-parse", "HEAD")
        self.tree = local_git(self.upstream, "rev-parse", "HEAD^{tree}")
        self.index = self.root / "index"
        self.index.mkdir()
        self.destination = self.root / "destination"
        self.sources = {"schema": 1, "snapshots": [
            {"name": name, "url": self.upstream.as_uri(), "commit": self.commit,
             "git_tree": self.tree, "regular_files": len(self.files),
             "regular_bytes": sum(map(len, self.files.values())),
             "tracked_entries": len(self.files) + 1,
             "symlinks": [{"path": "dir/link", "target": "../payload.bin"}],
             "submodules": [], "unresolved_lfs_pointers": []}
            for name in fetch.NAMES]}
        self.write_sources()
        self.manifest = "".join(hashlib.sha256(data).hexdigest() + "  " + name + "/" + path + "\n"
                                for name in fetch.NAMES for path, data in self.files.items())
        self.write_manifest()

    def write_sources(self):
        (self.index / "sources.json").write_text(json.dumps(self.sources))

    def write_manifest(self):
        (self.index / "SHA256SUMS").write_text(self.manifest)

    def run_tool(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = fetch.main(["--index-root", str(self.index), "--destination-root", str(self.destination), *args])
        return rc, out.getvalue(), err.getvalue()

    def apply(self, name="rcsdk-demo"):
        result = self.run_tool("--apply", "--snapshot", name)
        self.assertEqual(result[0], 0, result)
        return self.destination / name

    def export(self, name="rcsdk-demo"):
        target = self.destination / name
        shutil.copytree(self.upstream, target, symlinks=True, ignore=shutil.ignore_patterns(".git"))
        return target

    def assert_refused(self, *args, reason=None):
        rc, out, err = self.run_tool(*args)
        self.assertEqual(rc, 1, (out, err))
        if reason:
            self.assertIn(reason, err)
        return out, err

    def test_normal_fixed_commit_fetch_and_idempotent_git_skip(self):
        target = self.apply()
        self.assertEqual(local_git(target, "rev-parse", "HEAD"), self.commit)
        self.assertEqual(local_git(target, "rev-parse", "HEAD^{tree}"), self.tree)
        self.assertEqual((target / "payload.bin").read_bytes(), self.files["payload.bin"])
        self.assertEqual(os.readlink(target / "dir/link"), "../payload.bin")
        with patch.object(fetch, "fetch_one") as network:
            rc, out, err = self.run_tool("--apply", "--snapshot", "rcsdk-demo")
        self.assertEqual(rc, 0, err)
        self.assertIn("HEAD/tree/content verified", out)
        network.assert_not_called()

    def test_default_preview_has_zero_processes_network_or_destination_writes(self):
        before = {p.name: p.stat().st_mtime_ns for p in self.index.iterdir()}
        with patch.object(fetch.subprocess, "Popen", side_effect=AssertionError("no process")):
            rc, out, err = self.run_tool()
        self.assertEqual(rc, 0, err)
        self.assertEqual(out.count("PLAN "), 4)
        self.assertIn("no network or writes", out)
        self.assertFalse(self.destination.exists())
        self.assertEqual(before, {p.name: p.stat().st_mtime_ns for p in self.index.iterdir()})

    def test_explicit_dry_run_is_default_alias(self):
        self.assertEqual(self.run_tool(), self.run_tool("--dry-run"))

    def test_isolated_python_entrypoint(self):
        result = subprocess.run(["python3", "-I", str(SCRIPT), "--index-root", str(self.index),
                                 "--destination-root", str(self.destination), "--dry-run"], capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(self.destination.exists())

    def test_legacy_export_skips_without_git_and_preserves_metadata(self):
        target = self.export()
        before = {str(p.relative_to(target)): (p.lstat().st_mode, p.lstat().st_mtime_ns, p.lstat().st_ctime_ns)
                  for p in target.rglob("*")}
        with patch.object(fetch.subprocess, "Popen", side_effect=AssertionError("legacy needs no git")):
            rc, out, err = self.run_tool("--apply", "--snapshot", "rcsdk-demo")
        self.assertEqual(rc, 0, err)
        self.assertIn("content-index-consistent", out)
        self.assertIn("no Git HEAD claim", out)
        self.assertFalse((target / ".git").exists())
        self.assertEqual(before, {str(p.relative_to(target)): (p.lstat().st_mode, p.lstat().st_mtime_ns, p.lstat().st_ctime_ns)
                                  for p in target.rglob("*")})

    def test_only_selected_snapshot_checked_when_others_missing(self):
        self.export()
        rc, out, err = self.run_tool("--snapshot", "rcsdk-demo")
        self.assertEqual(rc, 0, err)
        self.assertEqual(out.count("SKIP "), 1)
        self.assertNotIn("PLAN ", out)

    def test_repeated_snapshot_selection_deduplicates(self):
        rc, out, err = self.run_tool("--apply", "--snapshot", "g11", "--snapshot", "g11", "--snapshot", "SkydroidDemo")
        self.assertEqual(rc, 0, err)
        self.assertEqual(out.count("FETCHED "), 2)
        self.assertEqual({p.name for p in self.destination.iterdir()}, {"g11", "SkydroidDemo"})

    def test_wrong_existing_commit_refuses_without_overwrite(self):
        target = self.apply()
        local_git(target, "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                  "commit", "--quiet", "--allow-empty", "-m", "different commit")
        changed = local_git(target, "rev-parse", "HEAD")
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="HEAD differs")
        self.assertEqual(local_git(target, "rev-parse", "HEAD"), changed)

    def test_unavailable_fixed_commit_cleans_only_own_staging(self):
        self.sources["snapshots"][0]["commit"] = "1" * 40
        self.write_sources()
        self.destination.mkdir()
        unrelated = self.destination / ".fetch-third-party-user"
        unrelated.mkdir()
        (unrelated / "keep").write_text("keep")
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="git fetch failed")
        self.assertEqual(list(self.destination.iterdir()), [unrelated])
        self.assertEqual((unrelated / "keep").read_text(), "keep")

    def test_wrong_fixed_tree_rejects_before_checkout(self):
        self.sources["snapshots"][0]["git_tree"] = "2" * 40
        self.write_sources()
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="tree differs")
        self.assertEqual(list(self.destination.iterdir()), [])

    def test_hash_mismatch_rejects_before_publication(self):
        self.manifest = self.manifest.replace(hashlib.sha256(self.files["payload.bin"]).hexdigest(), "0" * 64)
        self.write_manifest()
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="SHA256 mismatch")
        self.assertEqual(list(self.destination.iterdir()), [])

    def test_existing_modified_git_tree_refuses_and_preserves_bytes(self):
        target = self.apply()
        (target / "payload.bin").write_bytes(b"user change")
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="Git index/worktree")
        self.assertEqual((target / "payload.bin").read_bytes(), b"user change")

    def test_existing_dirty_index_refuses_even_when_worktree_restored(self):
        target = self.apply()
        (target / "payload.bin").write_bytes(b"staged change")
        local_git(target, "add", "payload.bin")
        (target / "payload.bin").write_bytes(self.files["payload.bin"])
        self.assert_refused("--snapshot", "rcsdk-demo", reason="Git index/worktree")
        self.assertEqual(local_git(target, "show", ":payload.bin"), "staged change")

    def test_untracked_and_ignored_git_files_both_refuse(self):
        target = self.apply()
        for name in ("user-file", "user.ignored"):
            with self.subTest(name=name):
                (target / name).write_text("user")
                self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="untracked/ignored")
                self.assertEqual((target / name).read_text(), "user")
                (target / name).unlink()

    def test_legacy_modified_content_refuses(self):
        target = self.export()
        (target / "payload.bin").write_bytes(b"modified")
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="SHA256 mismatch")
        self.assertEqual((target / "payload.bin").read_bytes(), b"modified")

    def test_legacy_executable_mode_change_refuses(self):
        target = self.export()
        (target / "payload.bin").chmod(0o755)
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="content/modes differ from fixed git_tree")
        self.assertEqual((target / "payload.bin").stat().st_mode & 0o777, 0o755)

    def test_git_tree_reconstruction_uses_git_directory_ordering(self):
        # Git compares a directory as if its name ended with '/'; '.' sorts first.
        (self.upstream / "dir.file").write_bytes(b"order")
        (self.upstream / "executable").write_bytes(b"script")
        (self.upstream / "executable").chmod(0o755)
        local_git(self.upstream, "add", ".")
        local_git(self.upstream, "commit", "--quiet", "-m", "ordered tree")
        objects = {}
        for record in fetch.git(self.upstream, "ls-tree", "-r", "-z", "HEAD").split(b"\0"):
            if record:
                metadata, path = record.split(b"\t", 1)
                mode, kind, oid = metadata.decode().split()
                objects[path.decode()] = mode, bytes.fromhex(oid)
        self.assertEqual(fetch.reconstructed_tree(objects), local_git(self.upstream, "rev-parse", "HEAD^{tree}"))

    def test_legacy_extra_missing_and_empty_directories_refuse(self):
        target = self.export()
        (target / "user").write_text("user")
        self.assert_refused("--snapshot", "rcsdk-demo", reason="extra=1")
        (target / "user").unlink()
        (target / "empty").mkdir()
        self.assert_refused("--snapshot", "rcsdk-demo", reason="extra/empty directories")
        (target / "empty").rmdir()
        (target / "payload.bin").unlink()
        self.assert_refused("--snapshot", "rcsdk-demo", reason="missing=1")

    def test_legacy_symlink_target_mismatch_refuses(self):
        target = self.export()
        (target / "dir/link").unlink()
        (target / "dir/link").symlink_to("../.gitignore")
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="symlink mismatch")

    def test_regular_file_replaced_with_escaping_symlink_never_read(self):
        target = self.export()
        (target / "payload.bin").unlink()
        outside = self.root / "private"
        outside.write_bytes(b"do not hash")
        (target / "payload.bin").symlink_to(outside)
        with patch.object(fetch, "noatime_open", wraps=fetch.noatime_open) as opened:
            self.assert_refused("--snapshot", "rcsdk-demo", reason="expected regular file")
        self.assertNotIn(outside, [call.args[0] for call in opened.call_args_list])

    def test_symlink_directory_is_not_traversed(self):
        target = self.export()
        shutil.rmtree(target / "dir")
        (target / "dir").symlink_to(self.upstream / "dir")
        self.assert_refused("--snapshot", "rcsdk-demo", reason="file coverage differs")

    def test_destination_symlink_refused(self):
        self.destination.mkdir()
        (self.destination / "rcsdk-demo").symlink_to(self.upstream, target_is_directory=True)
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="real directory")

    def test_parent_root_symlink_refused(self):
        self.destination.symlink_to(self.upstream, target_is_directory=True)
        self.assert_refused("--apply", reason="symlink in root")

    def test_harness_path_refused_before_access(self):
        with patch.object(fetch.Path, "is_symlink", side_effect=AssertionError("must not inspect")):
            with self.assertRaisesRegex(fetch.FetchError, "harness"):
                fetch.checked_root(self.root / "harness" / "forbidden")

    def test_git_metadata_symlink_and_external_git_file_refused(self):
        target = self.export()
        (target / ".git").symlink_to(self.upstream / ".git")
        self.assert_refused("--snapshot", "rcsdk-demo", reason="private directory")
        (target / ".git").unlink()
        (target / ".git").write_text("gitdir: " + str(self.upstream / ".git"))
        self.assert_refused("--snapshot", "rcsdk-demo", reason="private directory")

    def test_duplicate_json_key_and_snapshot_rejected(self):
        (self.index / "sources.json").write_text('{"schema":1,"schema":1,"snapshots":[]}')
        self.assert_refused(reason="duplicate JSON key")
        self.sources["snapshots"][1] = copy.deepcopy(self.sources["snapshots"][0])
        self.write_sources()
        self.assert_refused(reason="duplicate snapshot")

    def test_unknown_name_invalid_commit_and_submodule_rejected(self):
        original = copy.deepcopy(self.sources)
        for field, value, reason in (("name", "unexpected", "unknown snapshot"),
                                     ("commit", "main", "invalid fixed commit"),
                                     ("submodules", ["module"], "submodules")):
            with self.subTest(field=field):
                self.sources = copy.deepcopy(original)
                self.sources["snapshots"][0][field] = value
                self.write_sources()
                self.assert_refused(reason=reason)

    def test_unsafe_urls_and_credentials_refused(self):
        for url in ("ext::sh payload", "http://example.invalid/repo", "ssh://host/repo",
                    "https://user:password@example.invalid/repo", "https://example.invalid/../repo",
                    "https://example.invalid/repo?token=secret", "file://host/tmp/repo"):
            with self.subTest(url=url):
                self.sources["snapshots"][0]["url"] = url
                self.write_sources()
                with patch.object(fetch.subprocess, "Popen", side_effect=AssertionError("unsafe URL must not execute")):
                    self.assert_refused("--apply")

    def test_unsafe_duplicate_unknown_and_symlink_manifest_paths_rejected(self):
        original = self.manifest
        first = original.splitlines()[0]
        for path in ("/absolute", "rcsdk-demo/../outside", "rcsdk-demo//double", "rcsdk-demo/.git/config",
                     "rcsdk-demo/dir\\escape", "rcsdk-demo/nul\x00path", "other/file", "rcsdk-demo/dir/link"):
            with self.subTest(path=path):
                self.manifest = original + "0" * 64 + "  " + path + "\n"
                self.write_manifest()
                self.assert_refused("--apply")
        self.manifest = original + first + "\n"
        self.write_manifest()
        self.assert_refused(reason="duplicate SHA256SUMS")

    def test_incomplete_hash_manifest_and_invalid_symlink_target_rejected(self):
        self.manifest = "\n".join(self.manifest.splitlines()[1:]) + "\n"
        self.write_manifest()
        self.assert_refused(reason="incomplete file coverage")
        self.sources["snapshots"][0]["symlinks"][0]["target"] = "../../outside"
        self.write_sources()
        self.assert_refused(reason="unsafe relative path")

    def test_partial_failure_keeps_verified_success_and_no_staging_leak(self):
        self.sources["snapshots"][1]["commit"] = "3" * 40
        self.write_sources()
        rc, out, err = self.run_tool("--apply")
        self.assertEqual(rc, 1)
        self.assertEqual(out.count("FETCHED "), 3)
        self.assertIn("ERROR fpv-player-demo", err)
        self.assertEqual({p.name for p in self.destination.iterdir()}, {"rcsdk-demo", "g11", "SkydroidDemo"})

    def test_timeout_cleans_staging(self):
        original = fetch.git
        def timed(root, *args, **kwargs):
            if args[0] == "fetch":
                raise fetch.FetchError("git fetch timed out after 1 seconds")
            return original(root, *args, **kwargs)
        with patch.object(fetch, "git", side_effect=timed):
            self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="timed out")
        self.assertEqual(list(self.destination.iterdir()), [])

    def test_timeout_kills_git_transport_process_group(self):
        process = MagicMock()
        process.pid = 12345
        process.communicate.side_effect = [subprocess.TimeoutExpired("git fetch", 1), (b"", b"")]
        process.__enter__.return_value = process
        with patch.object(fetch.subprocess, "Popen", return_value=process) as start, patch.object(fetch.os, "killpg") as kill:
            with self.assertRaisesRegex(fetch.FetchError, "timed out"):
                fetch.git(self.upstream, "fetch", timeout=1)
        kill.assert_called_once_with(12345, fetch.signal.SIGKILL)
        self.assertTrue(start.call_args.kwargs["start_new_session"])
        self.assertFalse(start.call_args.kwargs["shell"])
        self.assertEqual(process.communicate.call_count, 2)

    def test_checkout_cannot_use_environment_template_hooks(self):
        marker = self.root / "should-not-exist"
        template = self.root / "template"
        (template / "hooks").mkdir(parents=True)
        (template / "hooks/post-checkout").write_text("#!/bin/sh\ntouch " + str(marker) + "\n")
        (template / "hooks/post-checkout").chmod(0o755)
        with patch.dict(os.environ, {"GIT_TEMPLATE_DIR": str(template)}):
            target = self.apply()
        self.assertFalse((target / ".git/hooks").exists())
        self.assertFalse(marker.exists())

    def test_inherited_global_smudge_and_checkout_hook_config_ignored(self):
        marker = self.root / "should-not-exist"
        self.files[".gitattributes"] = b"payload.bin filter=external\n"
        (self.upstream / ".gitattributes").write_bytes(self.files[".gitattributes"])
        local_git(self.upstream, "add", ".gitattributes")
        local_git(self.upstream, "commit", "--quiet", "-m", "filter attribute")
        self.commit = local_git(self.upstream, "rev-parse", "HEAD")
        self.tree = local_git(self.upstream, "rev-parse", "HEAD^{tree}")
        for entry in self.sources["snapshots"]:
            entry.update(commit=self.commit, git_tree=self.tree, regular_files=len(self.files),
                         regular_bytes=sum(map(len, self.files.values())), tracked_entries=len(self.files) + 1)
        self.write_sources()
        self.manifest = "".join(hashlib.sha256(data).hexdigest() + "  " + name + "/" + path + "\n"
                                for name in fetch.NAMES for path, data in self.files.items())
        self.write_manifest()
        malicious_config = self.root / "global-config"
        malicious_config.write_text('[core]\n\thooksPath = ' + str(self.root / 'hooks')
                                    + '\n[filter "external"]\n\tsmudge = '
                                    + json.dumps('touch ' + str(marker) + '; cat') + '\n')
        with patch.dict(os.environ, {"GIT_CONFIG_GLOBAL": str(malicious_config)}):
            self.apply()
        self.assertFalse(marker.exists())

    def test_upstream_symlink_metadata_mismatch_refuses_before_checkout(self):
        self.sources["snapshots"][0]["symlinks"][0]["target"] = "../.gitignore"
        self.write_sources()
        self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="upstream symlink differs")
        self.assertEqual(list(self.destination.iterdir()), [])

    def test_git_optional_locks_disabled_and_environment_configs_removed(self):
        with patch.dict(os.environ, {"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "core.hooksPath",
                                     "GIT_CONFIG_VALUE_0": "/unsafe", "GIT_DIR": "/unsafe"}):
            env = fetch.git_environment()
        self.assertEqual(env["GIT_OPTIONAL_LOCKS"], "0")
        self.assertEqual(env["GIT_CONFIG_GLOBAL"], os.devnull)
        self.assertNotIn("GIT_DIR", env)
        self.assertNotIn("GIT_CONFIG_COUNT", env)

    def test_failed_publish_never_removes_concurrent_destination(self):
        original = fetch.verify_content
        target = self.destination / "rcsdk-demo"
        def appeared(root, entry):
            original(root, entry)
            target.mkdir()
            (target / "user").write_text("keep")
        with patch.object(fetch, "verify_content", side_effect=appeared):
            self.assert_refused("--apply", "--snapshot", "rcsdk-demo", reason="appeared during fetch")
        self.assertEqual((target / "user").read_text(), "keep")
        self.assertEqual(list(self.destination.iterdir()), [target])


if __name__ == "__main__":
    unittest.main()
