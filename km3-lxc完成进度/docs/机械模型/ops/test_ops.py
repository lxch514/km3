"""Isolated policy, temporary-release and localhost HTTP tests; no real systemd calls."""

from contextlib import contextmanager
import http.client
import ipaddress
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

import deploy
import serve


ASSETS = {
    "index.html": b"<html>mechanical</html>", "styles.css": b"html {display:block}", "app.js": b"export {};",
    "assets/scene.json": b"{}", "assets/model.glb": struct.pack("<4sIII4s4s", b"glTF", 2, 24, 4, b"JSON", b"{}  "),
    "assets/iso.webp": b"WebP", "assets/side.png": b"PNG", "assets/icon.svg": b"SVG",
    "vendor/lib.js": b"export {};", "vendor/addons/lib.mjs": b"export {};",
    "vendor/LICENSE": b"BSD", "vendor/THREE-LICENSE.txt": b"MIT", "vendor/pkg-LICENSE.md": b"MIT",
}
EXCLUDED = ("wrong.html", ".git/config", "assets/.git/hidden.png", "assets/source.step", "assets/other.json",
            "assets/build/extra.png", "assets/close/private.png", "build/extract.webp", "vendor/three.lock.json", "vendor/lib.js.map",
            "vendor/NOTES.txt", "vendor/node_modules/payload.js", "reference.txt")


class DeploymentTests(unittest.TestCase):
    def setUp(self):
        logs = patch.object(serve.Handler, "log_request")
        self.addCleanup(logs.stop)
        logs.start()
        tmp = tempfile.TemporaryDirectory(prefix="km3-ops-", dir="/tmp")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.source = self.work / "mechanical"
        self.source.mkdir()
        self.site = self.source / "site"
        self.site.mkdir()
        self.reference = "原始模型参考资料\n".encode()
        (self.source / "README.md").write_bytes(self.reference)
        for name, value in ASSETS.items():
            self.put(self.site, name, value)
        for name in EXCLUDED:
            self.put(self.site, name, b"not public")
        self.root = self.work / deploy.APP
        self.net = serve.network_config(serve.DEFAULT_BIND, None, serve.DEFAULT_PORT)

    def put(self, base, name, data):
        p = base / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        return p

    def stage(self):
        with serve.directory(self.source) as source, serve.directory(self.site) as site:
            files = deploy.source_plan(source, site)
            with deploy.deployment_lock(self.root, create=True):
                return deploy.stage(self.root, source, site, files, self.net)

    def select(self, version):
        with serve.directory(self.root) as fd:
            deploy.set_current(fd, version)

    @contextmanager
    def server(self, version):
        self.select(version)
        # The real CLI rejects all loopback binds. Tests instantiate the class
        # directly, confine it to loopback and let the kernel allocate its port.
        network = serve.Network("127.0.0.1", ipaddress.IPv4Network("127.0.0.1/32"), 0)
        with patch.object(serve, "release_network", return_value=network), serve.StaticServer(self.root, network) as server:
            thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02}, daemon=True)
            thread.start()
            try:
                yield server
            finally:
                server.shutdown()
                thread.join(timeout=2)
                self.assertFalse(thread.is_alive())

    def request(self, server, path, method="GET", **kwargs):
        conn = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=2, **kwargs.pop("connection", {}))
        try:
            conn.request(method, path, **kwargs)
            resp = conn.getresponse()
            return resp.status, resp.headers, resp.read()
        finally:
            conn.close()

    def test_01_ipv4_bind_acl_and_reserved_ports(self):
        self.assertEqual(str(self.net.allow_cidr), "192.168.0.0/23")
        self.assertEqual(self.net.port, 8796)
        self.assertEqual(str(serve.network_config("10.22.1.5", None, 18888).allow_cidr), "10.22.1.0/24")
        for address in ("0.0.0.0", "127.0.0.1", "8.8.8.8", "100.64.1.1", "169.254.1.1", "::", "192.168.1.255"):
            with self.subTest(address=address), self.assertRaises(ValueError):
                serve.network_config(address, None, 18796)
        for cidr in ("0.0.0.0/0", "192.168.2.0/24", "192.168.0.0/15", "2001:db8::/32"):
            with self.subTest(cidr=cidr), self.assertRaises(ValueError):
                serve.network_config(serve.DEFAULT_BIND, cidr, 18796)
        for port in (0, 80, 3080, 8088, 3009, 8788, 65536):
            with self.subTest(port=port), self.assertRaises(ValueError):
                serve.network_config(serve.DEFAULT_BIND, None, port)

    def test_02_dry_run_has_no_side_effects(self):
        ops = self.source / "ops"
        ops.mkdir()
        for name in ("deploy.py", "serve.py", deploy.UNIT):
            self.put(ops, name, (deploy.OPS / name).read_bytes())
        for name in ("XDG_DATA_HOME", "XDG_CONFIG_HOME"):
            self.assertFalse((self.work / name).exists())
        env = dict(os.environ, **{n: str(self.work / n) for n in ("XDG_DATA_HOME", "XDG_CONFIG_HOME")})
        resp = subprocess.run([sys.executable, str(ops / "deploy.py"), "publish", "--dry-run"],
                              capture_output=True, text=True, env=env, check=True)
        expected = set(ASSETS) | {"reference.txt"}
        self.assertEqual(set(resp.stdout.splitlines()[2:]), expected)
        self.assertEqual({x.name for x in ops.iterdir()}, {"deploy.py", "serve.py", deploy.UNIT})
        self.assertFalse((self.work / "XDG_DATA_HOME").exists())
        self.assertFalse((self.work / "XDG_CONFIG_HOME").exists())

    def test_03_release_exact_copy_and_immutable_files(self):
        v = self.stage()
        path = self.root / "releases" / v / "public"
        result = {str(f.relative_to(path)) for f in path.rglob("*") if f.is_file()}
        self.assertEqual(result, set(ASSETS) | {"reference.txt"})
        self.assertEqual((path / "reference.txt").read_bytes(), self.reference)
        for name in result:
            self.assertEqual((path / name).stat().st_mode & 0o777, 0o400)
        self.assertFalse((self.root / "current").exists())
        self.assertEqual((self.root / "releases" / v / "network.json").parent, path.parent)

    def test_04_invalid_source_keeps_live_release(self):
        live = self.stage()
        self.select(live)
        for name, broken in (("assets/model.glb", b"short"), ("assets/scene.json", b"not JSON"), ("styles.css", b"")):
            with self.subTest(name=name), self.assertRaises(ValueError):
                p = self.put(self.site, name, broken)
                try:
                    self.stage()
                finally:
                    p.write_bytes(ASSETS[name])
        (self.site / "assets" / "model.glb").unlink()
        with self.assertRaisesRegex(ValueError, "缺少必需文件"):
            self.stage()
        with serve.directory(self.root) as fd:
            self.assertEqual(serve.active_id(fd), live)

    def test_05_bad_source_entries_are_not_copied(self):
        victim = self.put(self.work, "outside.txt", b"private")
        link = self.site / "assets" / "bad.webp"
        link.symlink_to(victim)
        with self.assertRaises((ValueError, OSError)):
            self.stage()
        link.unlink()
        os.link(victim, link)
        with self.assertRaises((ValueError, OSError)):
            self.stage()
        link.unlink()
        os.mkfifo(link)
        with self.assertRaises((ValueError, OSError)):
            self.stage()
        link.unlink()
        (self.site / "vendor" / "bad").symlink_to(self.work, target_is_directory=True)
        with self.assertRaises((ValueError, OSError)):
            self.stage()

    def test_06_http_get_head_and_mime(self):
        v = self.stage()
        with self.server(v) as server:
            for path, mime, body in (
                ("/?module=drive", "text/html; charset=utf-8", ASSETS["index.html"]),
                ("/styles.css", "text/css; charset=utf-8", ASSETS["styles.css"]),
                ("/app.js", "text/javascript; charset=utf-8", ASSETS["app.js"]),
                ("/vendor/addons/lib.mjs", "text/javascript; charset=utf-8", ASSETS["vendor/addons/lib.mjs"]),
                ("/vendor/LICENSE", "text/plain; charset=utf-8", ASSETS["vendor/LICENSE"]),
                ("/assets/scene.json", "application/json", ASSETS["assets/scene.json"]),
                ("/assets/model.glb", "model/gltf-binary", ASSETS["assets/model.glb"]),
                ("/assets/iso.webp", "image/webp", ASSETS["assets/iso.webp"]),
                ("/assets/side.png", "image/png", ASSETS["assets/side.png"]),
                ("/assets/icon.svg", "image/svg+xml", ASSETS["assets/icon.svg"]),
                ("/reference.txt", "text/plain; charset=utf-8", self.reference),
            ):
                with self.subTest(path=path):
                    for method in ("GET", "HEAD"):
                        status, headers, got = self.request(server, path, method)
                        self.assertEqual((status, headers["Content-Type"], int(headers["Content-Length"])), (200, mime, len(body)))
                        self.assertEqual(headers["X-KM3-Release"], v)
                        self.assertEqual(headers["X-Content-Type-Options"], "nosniff")
                        self.assertEqual(headers["Cache-Control"], "no-store")
                        self.assertEqual(got, body if method == "GET" else b"")

    def test_07_http_only_two_methods_and_literal_host(self):
        with self.server(self.stage()) as server:
            for method in ("POST", "PUT", "DELETE", "OPTIONS", "CONNECT", "PATCH", "TRACE", "BREW"):
                with self.subTest(method=method):
                    status, headers, _ = self.request(server, "/", method)
                    self.assertEqual((status, headers["Allow"]), (405, "GET, HEAD"))
            status, _, _ = self.request(server, "/", headers={"Host": "example.invalid"})
            self.assertEqual(status, 400)
            status, _, _ = self.request(server, "/", headers={"Content-Length": "2"}, body=b"hi")
            self.assertEqual(status, 400)

    def test_08_no_listing_or_non_whitelisted_routes(self):
        with self.server(self.stage()) as server:
            for path in ("/assets", "/assets/", "/vendor/", "/../serve.py", "/.git/config", "/build/info.txt",
                         "/assets/source.step", "/network.json", "/vendor/three.lock.json", "/assets/%2e%2e/index.html",
                         "/assets%2fiso.webp", "/%252e%252e/index.html", "/assets/%00iso.webp", "/assets/%x.png",
                         "//index.html", "http://127.0.0.1/index.html"):
                with self.subTest(path=path):
                    status, headers, body = self.request(server, path)
                    self.assertEqual((status, body), (404, b"404 Not Found\n"))
                    self.assertNotIn("Location", headers)

    def test_09_http_refuses_links_and_special_files_even_inside_live_root(self):
        v = self.stage()
        public = self.root / "releases" / v / "public"
        victim = self.put(self.work, "outside.png", b"private outside")
        (public / "assets" / "linked.png").symlink_to(victim)
        (public / "vendor" / "folder").symlink_to(self.work, target_is_directory=True)
        self.put(self.work, "outside.js", b"private js")
        os.link(victim, public / "assets" / "hardlink.png")
        os.mkfifo(public / "assets" / "special.png")
        self.put(public, "unlisted.txt", b"private inside")
        with self.server(v) as server:
            for path in ("/assets/linked.png", "/vendor/folder/outside.js", "/assets/hardlink.png", "/assets/special.png", "/unlisted.txt"):
                with self.subTest(path=path):
                    self.assertEqual(self.request(server, path)[0], 404)

    def test_10_real_peer_acl_ignores_forwarding_headers(self):
        with self.server(self.stage()) as server:
            self.assertEqual(self.request(server, "/", headers={"X-Forwarded-For": "8.8.8.8"})[0], 200)
            self.assertFalse(server.verify_request(None, ("172.16.4.9", 53333)))
            with self.assertRaises((ConnectionError, http.client.RemoteDisconnected)):
                self.request(server, "/", connection={"source_address": ("127.0.0.2", 0)},
                             headers={"X-Forwarded-For": "127.0.0.1"})

    def test_11_atomic_switch_rollback_and_bad_pointer(self):
        a = self.stage()
        self.put(self.site, "index.html", b"version B")
        b = self.stage()
        with self.server(a) as server:
            self.assertEqual(self.request(server, "/")[2], ASSETS["index.html"])
            self.select(b)
            self.assertEqual(self.request(server, "/")[2], b"version B")
            self.select(a)
            self.assertEqual(self.request(server, "/")[2], ASSETS["index.html"])
            (self.root / "current").unlink()
            (self.root / "current").symlink_to(self.site)
            self.assertEqual(self.request(server, "/")[0], 404)

    def test_12_failed_activation_restores_live_version(self):
        old, new = self.stage(), self.stage()
        self.select(old)
        config = self.work / "config"
        managed = config / "systemd" / "user" / deploy.UNIT
        deploy.install_unit(config, deploy.render_unit(self.root))
        called = []

        def health(_, version):
            called.append(version)
            if version == new:
                raise RuntimeError("failed fixture health check")

        with serve.directory(self.root) as fd, patch.object(deploy, "api_health", side_effect=health), \
                patch.object(deploy, "ctl") as ctl, patch.object(deploy, "unit_state", return_value=("active", "enabled", str(managed))):
            with self.assertRaisesRegex(RuntimeError, "failed fixture health check"):
                deploy.activate(self.root, config, fd, new)
            self.assertEqual(serve.active_id(fd), old)
            self.assertEqual(called, [new, old])
            ctl.assert_not_called()

    def test_13_restart_failure_recovers_original_service(self):
        old = self.stage()
        self.net = serve.network_config(serve.DEFAULT_BIND, serve.DEFAULT_BIND + "/32", serve.DEFAULT_PORT)
        new = self.stage()
        self.select(old)
        config = self.work / "config"
        managed = config / "systemd" / "user" / deploy.UNIT
        deploy.install_unit(config, deploy.render_unit(self.root))
        calls = []

        def ctl(*args):
            with serve.directory(self.root) as fd:
                calls.append((args, serve.active_id(fd)))
            if len(calls) == 1:
                raise subprocess.CalledProcessError(1, args)

        with serve.directory(self.root) as fd, patch.object(deploy, "api_health") as health, \
                patch.object(deploy, "ctl", side_effect=ctl), patch.object(deploy, "unit_state", return_value=("active", "enabled", str(managed))):
            with self.assertRaises(subprocess.CalledProcessError):
                deploy.activate(self.root, config, fd, new)
            self.assertEqual(serve.active_id(fd), old)
            self.assertEqual(calls, [(('restart', deploy.UNIT), new), (('restart', deploy.UNIT), old)])
            health.assert_called_once_with(serve.network_config(serve.DEFAULT_BIND, None, serve.DEFAULT_PORT), old)

    def test_14_first_activation_enables_only_after_http_health(self):
        version = self.stage()
        config = self.work / "config"
        managed = config / "systemd" / "user" / deploy.UNIT
        old = ("inactive", "not-found", "")
        installed = ("inactive", "disabled", str(managed))
        live = ("active", "enabled", str(managed))
        order = []
        with serve.directory(self.root) as fd, patch.object(deploy, "ctl", side_effect=lambda *args: order.append(args)), \
                patch.object(deploy, "unit_state", side_effect=[old, installed, live]), patch.object(deploy.socket, "socket"), \
                patch.object(deploy, "api_health", side_effect=lambda net, vid: order.append(("health", vid, serve.active_id(fd)))):
            deploy.activate(self.root, config, fd, version)
            self.assertEqual(serve.active_id(fd), version)
        self.assertEqual(order, [("daemon-reload",), ("start", deploy.UNIT), ("health", version, version), ("enable", deploy.UNIT)])

    def test_15_unit_is_separate_and_never_overwrites(self):
        config = self.work / "config"
        unit = deploy.render_unit(self.work / 'a %quoted " name')
        self.assertIn(b"ExecStart=:/usr/bin/python3 -I -B -u", unit)
        self.assertIn(b"%%quoted " + bytes((92, 34)) + b" name", unit)
        self.assertIn(b"WantedBy=default.target", unit)
        self.assertNotIn(b"@SERVER@", unit)
        self.assertTrue(deploy.install_unit(config, unit))
        self.assertFalse(deploy.install_unit(config, unit))
        with self.assertRaisesRegex(ValueError, "拒绝覆盖"):
            deploy.install_unit(config, unit + b"# changes")


if __name__ == "__main__":
    unittest.main()
