"""CLI/package config contracts without loading any native library."""
import contextlib
import io
import json
import os
import pty
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench import __main__ as cli


class CliTests(unittest.TestCase):
    def test_once_non_tty_and_no_color_do_not_load_or_create_logs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for flags in (("--once",), ("--no-tui",), ("--ascii", "--rows", "24")):
                out, err = io.StringIO(), io.StringIO()
                with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err), patch("lift_bench.abi.C.CDLL") as cdll, patch.dict(os.environ, {"NO_COLOR": "1"}):
                    self.assertEqual(cli.main([*flags, "--mock", "--library", "/must-not-load.so", "--log-root", str(root / "logs")]), 0)
                    cdll.assert_not_called()
                self.assertIn("连接状态：待发现", out.getvalue())
                self.assertNotIn("\x1b", out.getvalue())
                self.assertEqual(err.getvalue(), "")
                self.assertFalse((root / "logs").exists())

    def test_direct_module_uses_package_config_with_options_and_explicit_override(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "config.json").write_text('{"mm_per_rev":9}')
            (root / "libkm3_lift_bench.so").touch()  # Marks packaged layout only; never loaded.
            override = root / "custom.json"
            override.write_text('{"mm_per_rev":7}')
            for flags, expected in ((["--once", "--ascii", "--rows", "24"], 9), (["--once", "--config", str(override)], 7)):
                out = io.StringIO()
                with patch.object(cli, "__file__", str(root / "tools/lift_bench/__main__.py")), contextlib.redirect_stdout(out), patch("lift_bench.abi.C.CDLL") as cdll:
                    self.assertEqual(cli.main(flags), 0)
                    cdll.assert_not_called()
                self.assertIn("A mm/转：%d" % expected, out.getvalue())

    def test_invalid_arguments_report_chinese_without_loading(self):
        for flags in (["--rows", "abc"], ["--unknown"], ["--mock-discovery", "empty"]):
            err = io.StringIO()
            with contextlib.redirect_stderr(err), patch("lift_bench.abi.C.CDLL") as cdll, self.assertRaises(SystemExit) as raised:
                cli.main(flags)
            self.assertEqual(raised.exception.code, 2)
            self.assertIn("错误：", err.getvalue())
            self.assertNotIn("error:", err.getvalue())
            cdll.assert_not_called()

    def test_wrapper_options_keep_package_config_and_fixed_port(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            package = root / "package"
            package.mkdir()
            shutil.copyfile(Path(__file__).resolve().parents[1] / "run.sh", package / "run.sh")
            (package / "libkm3_lift_bench.so").touch()  # Never loaded: stub below records argv.
            (package / "config.json").write_text("{}")
            (package / "fixed-fd2-port.conf").write_text("3-1\n")
            bindir = root / "bin"
            bindir.mkdir()
            stub = bindir / "python3"
            stub.write_text("#!" + sys.executable + "\nimport sys,os,json\nprint(json.dumps(dict(args=sys.argv[1:],port=os.environ.get('KM3_LIFT_FIXED_FD2_PORT'))))\n")
            stub.chmod(0o755)
            env = dict(os.environ, PATH=str(bindir)+os.pathsep+os.environ["PATH"])
            for flags, expected in ((["--ascii", "--rows", "24", "--once"], ["--config", str(package / "config.json"), "--ascii", "--rows", "24", "--once"]),
                                    (["--config", "/user/config.json", "--ascii"], ["--config", "/user/config.json", "--ascii"]),
                                    (["--config=/user/config.json", "--rows", "24"], ["--config=/user/config.json", "--rows", "24"])):
                result = subprocess.run(["sh", str(package / "run.sh"), *flags], env=env, capture_output=True, text=True, check=True)
                receipt = json.loads(result.stdout)
                self.assertEqual(receipt["args"], ["-m", "lift_bench", *expected])
                self.assertEqual(receipt["port"], "3-1")

    def test_wrapper_auto_resolves_only_real_use_and_preserves_explicit_list(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            package = root / 'package'
            package.mkdir()
            shutil.copyfile(Path(__file__).resolve().parents[1] / 'run.sh', package / 'run.sh')
            (package / 'libkm3_lift_bench.so').touch()
            (package / 'fixed-fd2-port.conf').write_text('auto\n')
            bindir = root / 'bin'
            bindir.mkdir()
            calls = root / 'calls'
            stub = bindir / 'python3'
            stub.write_text('#!' + sys.executable + '\nimport json,os,sys\n'
                            'with open(os.environ["CALLS"], "a") as f: f.write(json.dumps([sys.argv[1:],os.environ.get("KM3_LIFT_FIXED_FD2_PORT")])+"\\n")\n'
                            'if sys.argv[-1] == "--resolve" or "--optional" in sys.argv:\n'
                            ' print("5-1.2" if os.environ.get("FAIL") != "1" else "", end="\\n" if os.environ.get("FAIL") != "1" else ""); sys.exit(int(os.environ.get("FAIL", "0")))\n')
            stub.chmod(0o755)
            helper = package / 'km3-lift-can-helper'
            helper.write_text('#!/bin/sh\nprintf "helper:%s\\n" "${KM3_LIFT_FIXED_FD2_PORT-unset}" >> "$CALLS"\n')
            helper.chmod(0o755)
            env = dict(os.environ, PATH=str(bindir) + os.pathsep + os.environ['PATH'], CALLS=str(calls))
            def run(flags, fail=False, tty=False):
                calls.write_text('')
                master, slave = pty.openpty()
                try:
                    result = subprocess.run(['sh', str(package / 'run.sh'), *flags], env=dict(env, FAIL='1' if fail else '0'),
                                            stdin=slave if tty else subprocess.DEVNULL,
                                            stdout=slave if tty else subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
                finally:
                    os.close(master)
                    os.close(slave)
                return result.returncode, calls.read_text().splitlines()
            for flags in (['--mock'], ['--once'], ['--help'], ['--no-tui'], []):
                code, lines = run(flags)
                self.assertEqual(code, 0)
                self.assertEqual(len(lines), 1)
                self.assertIsNone(json.loads(lines[0])[1])
            code, lines = run(['--no-tui'], tty=True)
            self.assertEqual(code, 0)
            self.assertEqual(len(lines), 2)
            self.assertEqual(json.loads(lines[0])[0][-1], '--resolve')
            self.assertEqual(json.loads(lines[1])[1], '5-1.2')
            code, lines = run(['--no-tui'], fail=True, tty=True)
            self.assertEqual(code, 1)
            self.assertEqual(len(lines), 1)
            code, lines = run(['--list-modules'])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(lines[0])[0][-1], '--resolve')
            self.assertEqual(json.loads(lines[1])[0][-1], '5-1.2')
            self.assertEqual(lines[2], 'helper:5-1.2')
            code, lines = run(['--list-modules', '--fixed-fd2-port', '3-1.2'])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(lines[0])[0][-1], '3-1.2')
            self.assertEqual(lines[1], 'helper:unset')

    def test_default_selection_precedes_preflight_and_preserves_config(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            package = root / "package"
            package.mkdir()
            shutil.copyfile(Path(__file__).resolve().parents[1] / "run.sh", package / "run.sh")
            (package / "libkm3_lift_bench.so").touch()
            (package / "fixed-fd2-port.conf").write_text("auto")
            (package / "config.json").write_text("{}")
            bindir = root / "bin"
            bindir.mkdir()
            calls = root / "calls"
            stub = bindir / "python3"
            stub.write_text("#!" + sys.executable + "\nimport json,os,sys\n"
                "with open(os.environ['CALLS'], 'a') as f: f.write(json.dumps(sys.argv[1:])+'\\n')\n"
                "if sys.argv[1:3] == ['-m', 'lift_bench.startup_picker']: print('a,ts5009')\n"
                "if '--resolve' in sys.argv: print('5-1.2')\n")
            stub.chmod(0o755)
            master, slave = pty.openpty()
            try:
                result = subprocess.run(['sh', str(package / 'run.sh')], stdin=slave, stdout=slave,
                    stderr=subprocess.PIPE, env=dict(os.environ, PATH=str(bindir)+os.pathsep+os.environ['PATH'], CALLS=str(calls)))
            finally:
                os.close(master)
                os.close(slave)
            self.assertEqual(result.returncode, 0)
            self.assertEqual([json.loads(line) for line in calls.read_text().splitlines()], [
                ['-m', 'lift_bench.startup_picker'], ['-m', 'lift_bench.usb_preflight', '--resolve'],
                ['-m', 'lift_bench', '--config', str(package / 'config.json'), '--models', 'a,ts5009']])

    def test_wrapper_preflight_only_for_real_start_and_listing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            package = root / 'package'
            package.mkdir()
            shutil.copyfile(Path(__file__).resolve().parents[1] / 'run.sh', package / 'run.sh')
            (package / 'libkm3_lift_bench.so').touch()
            (package / 'fixed-fd2-port.conf').write_text('5-1.2\n')
            bindir = root / 'bin'
            bindir.mkdir()
            calls = root / 'calls'
            stub = bindir / 'python3'
            stub.write_text('#!' + sys.executable + '\nimport json,os,sys\n'
                            'with open(os.environ["CALLS"], "a") as f: f.write(json.dumps(sys.argv[1:])+"\\n")\n'
                            'if "--optional" in sys.argv and os.environ.get("PREFLIGHT_FAIL") != "1": print("5-1.2")\n'
                            'sys.exit(int(os.environ.get("PREFLIGHT_FAIL", "0")) if sys.argv[1:3] == ["-m", "lift_bench.usb_preflight"] else 0)\n')
            stub.chmod(0o755)
            helper = package / 'km3-lift-can-helper'
            helper.write_text('#!/bin/sh\nprintf "helper\\n" >> "$CALLS"\n')
            helper.chmod(0o755)
            env = dict(os.environ, PATH=str(bindir) + os.pathsep + os.environ['PATH'], CALLS=str(calls))

            def run(flags, tty=False, fail=False):
                calls.write_text('')
                master, slave = pty.openpty()
                try:
                    result = subprocess.run(['sh', str(package / 'run.sh'), *flags],
                                            stdin=slave if tty else subprocess.DEVNULL,
                                            stdout=slave if tty else subprocess.DEVNULL,
                                            stderr=subprocess.PIPE, text=True,
                                            env=dict(env, PREFLIGHT_FAIL='1' if fail else '0'))
                finally:
                    os.close(master)
                    os.close(slave)
                return result.returncode, calls.read_text().splitlines()

            for flags, tty in ((['--mock'], True), (['--once'], True),
                               (['--help'], True), (['--no-tui'], False), ([], False)):
                code, lines = run(flags, tty)
                self.assertEqual(code, 0)
                self.assertEqual(len(lines), 1)
                self.assertEqual(json.loads(lines[0])[:2], ['-m', 'lift_bench'])
            code, lines = run(['--no-tui'], True)
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(lines[0]), ['-m', 'lift_bench.usb_preflight', '5-1.2'])
            self.assertEqual(json.loads(lines[1])[:2], ['-m', 'lift_bench'])
            code, lines = run(['--no-tui'], True, True)
            self.assertEqual(code, 1)
            self.assertEqual(len(lines), 1)
            code, lines = run(['--list-modules', '--fixed-fd2-port', '3-1.2'])
            self.assertEqual(code, 0)
            self.assertEqual(json.loads(lines[0]), ['-m', 'lift_bench.usb_preflight', '3-1.2'])
            self.assertEqual(lines[1], 'helper')
            code, lines = run(['--list-modules'], fail=True)
            self.assertEqual(code, 1)
            self.assertEqual(len(lines), 1)


    def test_rust_wrapper_options_keep_package_config_and_fixed_port(self):
        # Stub only the packaged executable boundary. Rust's own tests cover
        # config parsing and preflight; this fake .so is never dlopened.
        with tempfile.TemporaryDirectory() as directory:
            package = Path(directory)
            shutil.copyfile(Path(__file__).resolve().parents[1] / "run.sh", package / "run.sh")
            (package / "libkm3_lift_bench.so").touch()
            (package / "config.json").write_text("{}")
            (package / "fixed-fd2-port.conf").write_text("3-1\n")
            binary = package / "km3-lift-tui"
            binary.write_text('#!/bin/sh\nprintf "%s\\n" "$KM3_LIFT_BENCH_LIBRARY" "$KM3_LIFT_FIXED_FD2_PORT" "$@"\n')
            binary.chmod(0o755)
            for flags, expected in ((["--ascii", "--rows", "24", "--once"], ["--config", str(package / "config.json"), "--ascii", "--rows", "24", "--once"]),
                                    (["--config", "/user/config.json", "--ascii"], ["--config", "/user/config.json", "--ascii"]),
                                    (["--config=/user/config.json", "--rows", "24"], ["--config=/user/config.json", "--rows", "24"])):
                result = subprocess.run(["sh", str(package / "run.sh"), "--rust", *flags], capture_output=True, text=True, check=True)
                self.assertEqual(result.stdout.splitlines(), [str(package / "libkm3_lift_bench.so"), "3-1", *expected])

    def test_wrapper_auto_resolves_only_real_use_and_preserves_explicit_list(self):
        # Auto resolution moved into Rust so offline dispatch stays free of USB
        # inspection. The wrapper must preserve argv and auto intent verbatim.
        with tempfile.TemporaryDirectory() as directory:
            package = Path(directory)
            shutil.copyfile(Path(__file__).resolve().parents[1] / "run.sh", package / "run.sh")
            (package / "libkm3_lift_bench.so").touch()
            (package / "fixed-fd2-port.conf").write_text("auto\n")
            binary = package / "km3-lift-tui"
            binary.write_text('#!/bin/sh\nprintf "%s\\n" "$KM3_LIFT_FIXED_FD2_PORT" "$@"\n')
            binary.chmod(0o755)
            helper = package / "km3-lift-can-helper"
            helper.write_text('#!/bin/sh\nexit 93\n')
            helper.chmod(0o755)
            for flags in ([], ["--mock"], ["--once"], ["--help"], ["--no-tui"], ["--list-modules"],
                          ["--list-modules", "--fixed-fd2-port", "3-1.2"]):
                master, slave = pty.openpty()
                try:
                    result = subprocess.run(["sh", str(package / "run.sh"), "--rust", *flags], stdin=slave,
                                            capture_output=True, text=True, check=True)
                finally:
                    os.close(master)
                    os.close(slave)
                self.assertEqual(result.stdout.splitlines(), ["auto", *flags])

    def test_rust_wrapper_preflight_only_for_real_start_and_listing(self):
        with tempfile.TemporaryDirectory() as directory:
            package = Path(directory)
            shutil.copyfile(Path(__file__).resolve().parents[1] / "run.sh", package / "run.sh")
            (package / "libkm3_lift_bench.so").touch()  # Offline checks never load this placeholder.
            (package / "fixed-fd2-port.conf").write_text("must-not-inspect-real-usb\n")
            # Missing Rust must fail closed even if a legacy Python entry exists.
            bindir = package / "bin"
            bindir.mkdir()
            marker = package / "unexpected-python"
            python = bindir / "python3"
            python.write_text('#!/bin/sh\ntouch "' + str(marker) + '"\nexit 94\n')
            python.chmod(0o755)
            env = dict(os.environ, PATH=str(bindir) + os.pathsep + os.environ["PATH"])
            result = subprocess.run(["sh", str(package / "run.sh"), "--rust", "--once"], env=env,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 127)
            self.assertIn("Rust", result.stderr)
            self.assertFalse(marker.exists())
            # Use the actual built host Rust frontend, never a Python surrogate.
            source = Path(__file__).resolve().parents[1]
            binary = source / "rust/target/release/km3-lift-tui"
            if not binary.is_file():
                subprocess.run([str(source / "build.sh")], check=True, capture_output=True)
            shutil.copy2(binary, package / "km3-lift-tui")
            (package / "config.json").write_text('{"mm_per_rev":9}')
            direct = subprocess.run([str(package / "km3-lift-tui"), "--once"], env=env,
                                    capture_output=True, text=True, check=True)
            self.assertIn("导程 9", direct.stdout)
            override = package / "explicit.json"
            override.write_text('{"mm_per_rev":7}')
            direct = subprocess.run([str(package / "km3-lift-tui"), "--once", "--config=" + str(override)],
                                    env=env, capture_output=True, text=True, check=True)
            self.assertIn("导程 7", direct.stdout)
            for flags in (["--mock"], ["--once"], ["--help"], ["--no-tui"], []):
                result = subprocess.run(["sh", str(package / "run.sh"), "--rust", *flags,
                                         "--log-root", str(package / "must-not-create-logs")], env=env,
                                        stdin=subprocess.DEVNULL, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertFalse((package / "must-not-create-logs").exists())
                self.assertFalse(marker.exists())
            result = subprocess.run(["sh", str(package / "run.sh"), "--rust", "--mock", "--list-modules"],
                                    env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("--mock", result.stderr)
            self.assertFalse(marker.exists())


if __name__ == "__main__":
    unittest.main()
