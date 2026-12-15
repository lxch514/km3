#!/usr/bin/env python3
"""Stage, verify, activate and roll back the mechanical viewer (Linux user systemd)."""

import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import fcntl
import http.client
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time

# Keep a dry-run read-only even when invoked without Python's -B flag.
sys.dont_write_bytecode = True
from serve import (
    DEFAULT_BIND, DEFAULT_PORT, NAME, REQUIRED, active_id, content_type,
    directory, network_config, open_release, regular_file, release_id, release_network,
)

UNIT = "km3-mechanical-viewer.service"
APP = "km3-mechanical-viewer"
OPS = Path(__file__).resolve().parent


def xdg_base(variable, fallback):
    value = os.environ.get(variable)
    if not value:
        return (Path.home() / fallback).resolve()
    path = Path(value)
    if not path.is_absolute():
        raise ValueError(f"{variable} 必须为绝对路径")
    return path.resolve()


def valid_branch(parts):
    return len(parts) < 12 and all(
        NAME.fullmatch(p) and p not in {"build", "node_modules"} and not p.startswith("build-") for p in parts
    )


def scan_tree(fd, parts, source):
    for name in sorted(os.listdir(fd)):
        path = (*parts, name)
        info = os.stat(name, dir_fd=fd, follow_symlinks=False)
        mime = content_type(path)
        if stat.S_ISDIR(info.st_mode) or (stat.S_ISLNK(info.st_mode) and mime is None):
            branch = (path[0] == "vendor" or path == ("assets",)) and valid_branch(path)
            if branch:
                with directory(name, fd) as child:
                    yield from scan_tree(child, path, source)
            elif not source:
                raise ValueError(f"禁止发布目录：{'/'.join(path)}")
            continue
        if mime is None or (source and path == ("reference.txt",)):
            if source:
                continue
            raise ValueError(f"禁止发布文件：{'/'.join(path)}")
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError(f"不是普通独立文件：{'/'.join(path)}")
        yield path


def validate_payload(public_fd, files, require_reference=True):
    paths = {"/".join(parts) for parts in files}
    required = REQUIRED if require_reference else REQUIRED - {"reference.txt"}
    if not required <= paths:
        raise ValueError(f"缺少必需文件：{', '.join(sorted(required - paths))}")
    for parts in files:
        with regular_file(public_fd, parts) as (file, info):
            if not info.st_size:
                raise ValueError(f"空文件：{'/'.join(parts)}")
            if parts == ("assets", "scene.json") and not isinstance(json.load(file), dict):
                raise ValueError("scene.json 必须是 JSON 对象")
            if parts == ("assets", "model.glb"):
                header = file.read(12)
                if len(header) != 12 or struct.unpack("<4sII", header) != (b"glTF", 2, info.st_size) or info.st_size < 20:
                    raise ValueError("model.glb 必须是完整的 glTF 2.0 容器（长度与文件一致）")


def source_plan(source_fd, site_fd):
    files = list(scan_tree(site_fd, (), source=True))
    validate_payload(site_fd, files, require_reference=False)
    with regular_file(source_fd, ("README.md",)) as (file, _):
        if not file.read(1):
            raise ValueError("README.md 为空")
    return files


def fsync_dir(path):
    with directory(path) as fd:
        os.fsync(fd)


def stage(root, source_fd, site_fd, files, network):
    version = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ-") + secrets.token_hex(6)
    releases = root / "releases"
    with directory(releases):
        pass
    with tempfile.TemporaryDirectory(prefix=".stage-", dir=releases) as staging:
        work = Path(staging) / "release"
        work.mkdir(mode=0o700)
        public = work / "public"
        public.mkdir(mode=0o700)
        for parent, parts, target in [(site_fd, p, p) for p in files] + [(source_fd, ("README.md",), ("reference.txt",))]:
            dest = public.joinpath(*target)
            dest.parent.mkdir(parents=True, exist_ok=True)
            with regular_file(parent, parts) as (src, before), dest.open("xb") as out:
                shutil.copyfileobj(src, out, 1024 * 1024)
                after = os.fstat(src.fileno())
                if (out.tell(), after.st_mtime_ns, after.st_ctime_ns) != (before.st_size, before.st_mtime_ns, before.st_ctime_ns):
                    raise ValueError(f"源文件在复制期间发生变化：{'/'.join(parts)}")
        (work / "serve.py").write_bytes((OPS / "serve.py").read_bytes())
        (work / "network.json").write_text(json.dumps({
            "bind": network.bind, "allow_cidr": str(network.allow_cidr), "port": network.port,
        }) + "\n", encoding="utf-8")
        with directory(public) as fd:
            validate_payload(fd, list(scan_tree(fd, (), source=False)))
        for parent, _, names in os.walk(work, topdown=False):
            for name in names:
                with (Path(parent) / name).open("rb") as file:
                    os.fchmod(file.fileno(), 0o400)
                    os.fsync(file.fileno())
            fsync_dir(parent)
        work.rename(releases / version)
        fsync_dir(releases)
    return version


@contextmanager
def deployment_lock(root, create=False):
    if create:
        root.mkdir(mode=0o700, parents=True, exist_ok=True)
    with directory(root) as root_fd:
        info = os.fstat(root_fd)
        if info.st_uid != os.getuid() or info.st_mode & 0o077:
            raise ValueError(f"发布根应仅供当前用户访问（0700）：{root}")
        flags = os.O_RDWR | os.O_NOFOLLOW | os.O_NONBLOCK | (os.O_CREAT if create else 0)
        fd = os.open(".lock", flags, 0o600, dir_fd=root_fd)
        try:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1 or info.st_uid != os.getuid() or info.st_mode & 0o077:
                raise ValueError("不安全的发布锁")
            fcntl.flock(fd, fcntl.LOCK_EX)
            if create:
                try:
                    os.mkdir("releases", mode=0o700, dir_fd=root_fd)
                except FileExistsError:
                    pass
            yield root_fd
        finally:
            os.close(fd)


def read_current(root_fd):
    try:
        return active_id(root_fd)
    except FileNotFoundError:
        return None


def set_current(root_fd, version):
    if version is None:
        try:
            os.unlink("current", dir_fd=root_fd)
        except FileNotFoundError:
            pass
        return
    name = ".link-" + secrets.token_hex(6)
    os.symlink("releases/" + release_id(version), name, dir_fd=root_fd)
    try:
        os.replace(name, "current", src_dir_fd=root_fd, dst_dir_fd=root_fd)
    except BaseException:
        os.unlink(name, dir_fd=root_fd)
        raise


def inspect_release(root_fd, version, check_public=True):
    with open_release(root_fd, version) as fd:
        if check_public:
            with directory("public", fd) as pub_fd:
                validate_payload(pub_fd, list(scan_tree(pub_fd, (), source=False)))
        with regular_file(fd, ("serve.py",)) as (file, _):
            code = file.read()
            compile(code, "serve.py", "exec")
        return release_network(fd), code


def quote_unit(value):
    path = str(value)
    if any(ord(char) < 32 or ord(char) == 127 for char in path):
        raise ValueError("systemd 路径不能包含控制字符")
    return '"' + path.replace('\\', '\\\\').replace('"', '\\"').replace('%', '%%') + '"'


def render_unit(root):
    template = (OPS / UNIT).read_text(encoding="utf-8")
    return template.replace("@SERVER@", quote_unit(root / "current" / "serve.py"), 1).replace(
        "@ROOT@", quote_unit(root), 1).encode("utf-8")


def install_unit(config, content):
    parent = config / "systemd" / "user"
    parent.mkdir(parents=True, exist_ok=True)
    with directory(parent) as parent_fd:
        try:
            with regular_file(parent_fd, (UNIT,)) as (file, _):
                if file.read() != content:
                    raise ValueError(f"不同内容的同名 unit 已存在，拒绝覆盖：{parent / UNIT}")
                return False
        except FileNotFoundError:
            pass
        # Never overwrite an existing unit (including symlinks), even on first install.
        with tempfile.NamedTemporaryFile(dir=parent, prefix=".km3-unit-") as tmp:
            tmp.write(content)
            tmp.flush()
            os.fsync(tmp.fileno())
            os.link(tmp.name, parent / UNIT)
        os.fsync(parent_fd)
    return True


def ctl(*args, check=True):
    return subprocess.run(["systemctl", "--user", *args], check=check, timeout=20)


def unit_state():
    result = subprocess.run([
        "systemctl", "--user", "show", "--property=LoadState,ActiveState,UnitFileState,FragmentPath,DropInPaths", UNIT,
    ], capture_output=True, text=True, timeout=20)
    props = dict(line.split("=", 1) for line in result.stdout.splitlines() if "=" in line)
    if props.get("LoadState") == "not-found" and not props.get("FragmentPath"):
        return "inactive", "not-found", ""
    if result.returncode or props.get("LoadState") != "loaded":
        raise RuntimeError(result.stderr.strip() or f"无法读取用户服务状态：{props.get('LoadState', '未知')}")
    if props.get("DropInPaths"):
        raise RuntimeError("发现用户服务的额外覆盖配置，拒绝管理")
    return props["ActiveState"], props["UnitFileState"], props["FragmentPath"]


def api_health(network, version, seconds=6):
    until = time.monotonic() + seconds
    last = None
    while True:
        try:
            for path in ("/", "/styles.css", "/app.js", "/reference.txt", "/assets/scene.json", "/assets/model.glb"):
                conn = http.client.HTTPConnection(network.bind, network.port, timeout=1, source_address=(network.bind, 0))
                try:
                    conn.request("HEAD", path)
                    response = conn.getresponse()
                    if (response.status != 200 or response.getheader("X-KM3-Release") != version
                            or response.getheader("Content-Type") != content_type(("index.html",) if path == "/" else tuple(path[1:].split("/")))):
                        raise RuntimeError(f"HTTP 健康检查失败：{path} {response.status}")
                finally:
                    conn.close()
            return
        except (OSError, http.client.HTTPException, RuntimeError) as exc:
            last = exc
            if time.monotonic() >= until:
                raise RuntimeError(f"版本 {version} 未通过 HTTP 健康检查：{last}") from exc
            time.sleep(0.15)


def activate(root, config, root_fd, version):
    new_net, new_code = inspect_release(root_fd, version)
    old_version = read_current(root_fd)
    old_net, old_code = inspect_release(root_fd, old_version, check_public=False) if old_version else (None, None)
    managed_path = config / "systemd" / "user" / UNIT
    old_active, old_enabled, fragment = unit_state()
    if fragment and Path(fragment).resolve() != managed_path:
        raise RuntimeError(f"发现不属于本发布根的同名用户 unit：{fragment}")
    if old_active not in {"active", "inactive", "failed", "unknown", ""} or old_enabled not in {"enabled", "disabled", "not-found", ""}:
        raise RuntimeError(f"不支持接管 unit 状态：{old_active}/{old_enabled}")
    was_running, was_enabled = old_active == "active", old_enabled == "enabled"
    if (was_running or was_enabled) and old_version is None:
        raise RuntimeError("发现同名服务，但没有本发布根的活版本；拒绝接管")
    # Fail before switching if address/port is not local/available. No socket listens here.
    same_endpoint = old_net and (old_net.bind, old_net.port) == (new_net.bind, new_net.port)
    if not (was_running and same_endpoint):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            probe.bind((new_net.bind, new_net.port))
    installed = install_unit(config, render_unit(root))
    switched = False
    started = False
    enabled = False
    try:
        if installed or not fragment:
            ctl("daemon-reload")
        _, _, installed_fragment = unit_state()
        if not installed_fragment or Path(installed_fragment).resolve() != managed_path:
            raise RuntimeError("systemd 用户管理器没有加载本次安装的 unit；请核对 XDG_CONFIG_HOME")
        set_current(root_fd, version)
        switched = True
        if not was_running or (old_net, old_code) != (new_net, new_code):
            started = True  # A failed systemctl command can already have affected service state.
            ctl("restart" if was_running else "start", UNIT)
        api_health(new_net, version)
        if not was_enabled:
            enabled = True
            ctl("enable", UNIT)
        if unit_state()[:2] != ("active", "enabled"):
            raise RuntimeError("发布后服务没有同时处于 active / enabled")
        os.fsync(root_fd)
    except BaseException:
        failures = []

        def repair(action, *args):
            try:
                action(*args)
            except Exception as error:
                failures.append(str(error))

        if switched:
            repair(set_current, root_fd, old_version)
            repair(os.fsync, root_fd)
        if enabled:
            repair(ctl, "disable", UNIT)
        if started and was_running:
            repair(ctl, "restart", UNIT)
        elif started:
            repair(ctl, "stop", UNIT)
        if installed and not was_running and not was_enabled:
            repair((config / "systemd" / "user" / UNIT).unlink)
            repair(ctl, "daemon-reload")
        if was_running:
            repair(api_health, old_net, old_version)
        if failures:
            print("注意：恢复失败，请人工检查：" + "; ".join(failures), file=sys.stderr)
        raise


def main():
    parser = argparse.ArgumentParser(description="机械模型站点：用户级发布与回滚")
    sub = parser.add_subparsers(dest="action", required=True)
    publish = sub.add_parser("publish", help="验证、发布并启用用户级服务")
    publish.add_argument("--bind", default=DEFAULT_BIND, help=f"RFC1918 IPv4，默认 {DEFAULT_BIND}")
    publish.add_argument("--allow-cidr", help="允许实际对端 IPv4 网段，默认站点 /23 或自定义地址的 /24")
    publish.add_argument("--port", default=DEFAULT_PORT, type=int, help=f"独立高端口，默认 {DEFAULT_PORT}")
    publish.add_argument("--dry-run", action="store_true", help="只读检查源文件和白名单，不写文件也不连接 systemd")
    verify = sub.add_parser("verify", help="验证发布文件、当前服务和本机 HTTP")
    verify.add_argument("--offline", action="store_true", help="仅验证发布文件")
    sub.add_parser("list", help="列出保留版本和当前指针")
    rollback = sub.add_parser("rollback", help="启用指定历史版本")
    rollback.add_argument("version")
    sub.add_parser("disable", help="停止并停用用户服务，保留所有发布文件")
    args = parser.parse_args()
    try:
        root = xdg_base("XDG_DATA_HOME", ".local/share") / APP
        config = xdg_base("XDG_CONFIG_HOME", ".config")
        os.umask(0o077)
        if args.action == "publish":
            network = network_config(args.bind, args.allow_cidr, args.port)
            print(f"发布根：{root}；HTTP http://{network.bind}:{network.port}/；允许源 {network.allow_cidr}")
            with directory(OPS.parent) as source_fd, directory("site", source_fd) as site_fd:
                files = source_plan(source_fd, site_fd)
                if args.dry_run:
                    print("白名单：\n" + "\n".join(sorted("/".join(p) for p in files + [("reference.txt",)])))
                    return
                with deployment_lock(root, create=True) as root_fd:
                    version = stage(root, source_fd, site_fd, files, network)
                    activate(root, config, root_fd, version)
            print(f"已发布：{version}")
            return
        if args.action == "disable":
            with deployment_lock(root) as root_fd:
                active_id(root_fd)
                _, _, fragment = unit_state()
                managed = config / "systemd" / "user" / UNIT
                if not fragment or Path(fragment).resolve() != managed:
                    raise RuntimeError("拒绝停用不属于本发布根的 unit")
                with directory(managed.parent) as fd:
                    with regular_file(fd, (UNIT,)) as (file, _):
                        if file.read() != render_unit(root):
                            raise RuntimeError("拒绝停用指向其他发布根的 unit")
                ctl("disable", "--now", UNIT)
            print("服务已停止并停用；发布文件未删除")
            return
        if args.action == "rollback":
            with deployment_lock(root) as root_fd:
                activate(root, config, root_fd, release_id(args.version))
            print(f"已切换至：{args.version}")
            return
        with directory(root) as root_fd:
            if args.action == "list":
                current = read_current(root_fd)
                with directory("releases", root_fd) as release_fd:
                    for version in sorted(os.listdir(release_fd), reverse=True):
                        try:
                            release_id(version)
                            with directory(version, release_fd):
                                pass
                        except (ValueError, OSError):
                            continue
                        print(f"{'*' if version == current else ' '} {version}")
                return
            version = active_id(root_fd)
            network, _ = inspect_release(root_fd, version)
            if not args.offline:
                if unit_state()[:2] != ("active", "enabled"):
                    raise RuntimeError("服务未同时处于 active / enabled")
                api_health(network, version)
            print(f"验证通过：{version}（{'离线' if args.offline else '用户服务与本机 HTTP'}）")
    except (OSError, ValueError, KeyError, TypeError, RuntimeError, SyntaxError, subprocess.SubprocessError) as exc:
        parser.exit(1, f"失败：{exc}\n")


if __name__ == "__main__":
    main()
