#!/usr/bin/env python3
"""Small IPv4-only HTTP server for the mechanical-viewer release layout (Linux)."""

import argparse
from contextlib import contextmanager
from dataclasses import dataclass
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import os
from pathlib import PurePosixPath
import re
import shutil
import stat
import threading
from urllib.parse import unquote

DEFAULT_BIND = "192.168.1.131"
DEFAULT_PORT = 8796
RFC1918 = tuple(map(ipaddress.IPv4Network, ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")))
RESERVED_PORTS = {3080, 8088, 3009, 8788}
DIR_FLAGS = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
FILE_FLAGS = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_NOCTTY
NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}", re.ASCII)
RELEASE = re.compile(r"[0-9]{8}T[0-9]{6}Z-[0-9a-f]{12}", re.ASCII)
REQUIRED = frozenset({"index.html", "styles.css", "app.js", "reference.txt", "assets/scene.json", "assets/model.glb"})
MIME = {
    ".html": "text/html; charset=utf-8", ".css": "text/css; charset=utf-8",
    ".js": "text/javascript; charset=utf-8", ".mjs": "text/javascript; charset=utf-8",
    ".txt": "text/plain; charset=utf-8", ".md": "text/plain; charset=utf-8",
    ".json": "application/json", ".glb": "model/gltf-binary",
    ".png": "image/png", ".webp": "image/webp", ".svg": "image/svg+xml",
}
CSP = ("default-src 'none'; script-src 'self'; style-src 'self'; "
       "img-src 'self' data: blob:; connect-src 'self'; base-uri 'none'; "
       "frame-ancestors 'none'; form-action 'none'")


@dataclass(frozen=True)
class Network:
    bind: str
    allow_cidr: ipaddress.IPv4Network
    port: int


def network_config(bind, allow_cidr, port):
    addr = ipaddress.IPv4Address(bind)
    if not any(addr in private_net for private_net in RFC1918):
        raise ValueError("--bind 必须为指定的 RFC1918 IPv4 地址，不可用通配、环回或公网地址")
    if not allow_cidr:
        allow_cidr = "192.168.0.0/23" if bind == DEFAULT_BIND else str(ipaddress.IPv4Network(f"{bind}/24", strict=False))
    network = ipaddress.IPv4Network(allow_cidr)
    if addr not in network or not any(network.subnet_of(private_net) for private_net in RFC1918):
        raise ValueError("--allow-cidr 必须是包含绑定地址的 RFC1918 IPv4 网段")
    if network.prefixlen <= 30 and addr in (network.network_address, network.broadcast_address):
        raise ValueError("--bind 不能是网段的网络或广播地址")
    if type(port) is not int or not 1024 <= port <= 65535 or port in RESERVED_PORTS:
        raise ValueError("--port 必须是 1024–65535 且不能占用现有服务端口")
    return Network(str(addr), network, port)


def content_type(parts):
    """Shared allowlist for both staging and each HTTP request."""
    if (not parts or len(parts) > 12 or not all(NAME.fullmatch(p) for p in parts)
            or any(p == "build" or p.startswith("build-") or p == "node_modules" for p in parts[:-1])):
        return None
    path = "/".join(parts)
    name = parts[-1]
    ext = PurePosixPath(name).suffix
    if path in REQUIRED:
        return MIME[ext]
    if len(parts) == 2 and parts[0] == "assets" and ext in {".webp", ".png", ".svg"}:
        return MIME[ext]
    if len(parts) >= 2 and parts[0] == "vendor":
        if ext in {".js", ".mjs"}:
            return MIME[ext]
        if re.fullmatch(r"(?:[A-Za-z0-9_.-]+-)?LICEN[CS]E(?:[-_][A-Za-z0-9_-]+)?(?:\.txt|\.md)?", name, re.IGNORECASE):
            return MIME[ext.lower() or ".txt"]
    return None


def request_parts(raw_target):
    path = raw_target.partition("?")[0]
    if not path.startswith("/") or "#" in raw_target:
        return ()
    if path == "/":
        return ("index.html",)
    # Decode segments independently so an escaped slash cannot become a path separator.
    if re.search(r"%(?![0-9a-fA-F]{2})", path):
        return ()
    try:
        return tuple(unquote(part, errors="strict") for part in path[1:].split("/"))
    except UnicodeError:
        return ()


@contextmanager
def directory(path, parent=None):
    fd = os.open(path, DIR_FLAGS, dir_fd=parent)
    try:
        yield fd
    finally:
        os.close(fd)


@contextmanager
def regular_file(parent, parts):
    if len(parts) > 1:
        with directory(parts[0], parent) as fd:
            with regular_file(fd, parts[1:]) as result:
                yield result
        return
    fd = os.open(parts[0], FILE_FLAGS, dir_fd=parent)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise OSError("不是普通独立文件")
        with os.fdopen(fd, "rb", closefd=False) as file:
            yield file, info
    finally:
        os.close(fd)


def release_id(value):
    if not isinstance(value, str) or not RELEASE.fullmatch(value):
        raise ValueError("无效发布版本号")
    return value


def active_id(root_fd):
    link = os.readlink("current", dir_fd=root_fd)
    prefix = "releases/"
    if not link.startswith(prefix):
        raise ValueError("不安全的 current 指针")
    return release_id(link[len(prefix):])


@contextmanager
def open_release(root_fd, version):
    with directory("releases", root_fd) as releases_fd:
        with directory(release_id(version), releases_fd) as version_fd:
            yield version_fd


def release_network(version_fd):
    with regular_file(version_fd, ("network.json",)) as (file, _):
        config = json.load(file)
    return network_config(config["bind"], config["allow_cidr"], config["port"])


class Handler(BaseHTTPRequestHandler):
    server_version = "km3-static"
    sys_version = ""
    protocol_version = "HTTP/1.0"

    def version_string(self):
        return self.server_version

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy", CSP)
        self.send_header("Connection", "close")
        super().end_headers()

    def send_error(self, code, message=None, explain=None):
        # Never reflect form data, targets, or the filesystem in an error.
        body = f"{code} {self.responses.get(code, ('Error',))[0]}\n".encode("ascii")
        self.send_response(code)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        if code == 405:
            self.send_header("Allow", "GET, HEAD")
        self.end_headers()
        self.close_connection = True
        if self.command != "HEAD":
            self.wfile.write(body)

    def parse_request(self):
        if not super().parse_request():
            # The base parser may generate a response for an invalid request line.
            return False
        self.close_connection = True
        if self.request_version not in {"HTTP/1.0", "HTTP/1.1"}:
            self.request_version = "HTTP/1.0"
            self.send_error(505)
            return False
        if self.headers.get_all("Host") not in ([self.server.bind_host], [self.server.host_port]):
            self.send_error(400)
            return False
        if self.command not in {"GET", "HEAD"}:
            self.send_error(405)
            return False
        lengths = self.headers.get_all("Content-Length", [])
        if lengths not in ([], ["0"]) or self.headers.get("Transfer-Encoding") is not None:
            self.send_error(400)
            return False
        return True

    def serve_file(self):
        # Use the original target because BaseHTTPRequestHandler normalizes a leading //.
        parts = request_parts(self.requestline.split()[1])
        mime = content_type(parts)
        if not mime:
            self.send_error(404)
            return
        started = False
        try:
            with directory(self.server.deployment) as root_fd:
                version = active_id(root_fd)
                with open_release(root_fd, version) as version_fd:
                    if release_network(version_fd) != self.server.network:
                        self.send_error(503)  # Fail closed during a listener policy change.
                        return
                    with directory("public", version_fd) as public_fd:
                        with regular_file(public_fd, parts) as (file, info):
                            started = True
                            self.send_response(200)
                            self.send_header("Content-Type", mime)
                            self.send_header("Content-Length", str(info.st_size))
                            self.send_header("X-KM3-Release", version)
                            self.end_headers()
                            if self.command == "GET":
                                shutil.copyfileobj(file, self.wfile, 128 * 1024)
        except (OSError, ValueError, KeyError, TypeError):
            if not started:
                self.send_error(404)

    do_GET = serve_file
    do_HEAD = serve_file

    def log_request(self, code="-", size="-"):
        # Do not record paths, query strings or supplied headers in the journal.
        self.log_message("HTTP %s", code)

    def log_error(self, format, *args):
        pass


class StaticServer(ThreadingHTTPServer):
    request_queue_size = 32

    def __init__(self, deployment, network):
        self.deployment = deployment
        self.network = network
        self.bind_host = network.bind
        self._workers = threading.BoundedSemaphore(16)
        super().__init__((network.bind, network.port), Handler)
        self.host_port = f"{network.bind}:{self.server_port}"

    def get_request(self):
        sock, address = super().get_request()
        sock.settimeout(5)
        return sock, address

    def verify_request(self, request, client_address):
        # Only the actual peer counts; X-Forwarded-For and similar headers are ignored.
        return ipaddress.IPv4Address(client_address[0]) in self.network.allow_cidr

    def process_request(self, request, client_address):
        if not self._workers.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self._workers.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._workers.release()


def main():
    parser = argparse.ArgumentParser(description="机械模型浏览器：专用内网静态服务")
    parser.add_argument("--deployment", required=True, help="受控的发布根目录（不是源码或公共目录）")
    args = parser.parse_args()
    with directory(args.deployment) as root_fd:
        with open_release(root_fd, active_id(root_fd)) as version_fd:
            network = release_network(version_fd)
    with StaticServer(args.deployment, network) as server:
        print(f"机械模型站点 http://{server.host_port}/；允许源 {network.allow_cidr}", flush=True)
        server.serve_forever()


if __name__ == "__main__":
    main()
