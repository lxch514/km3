#!/usr/bin/env python3
"""独立 km3 HTTP01 签发/续期；只有部署 review 后才可在主机运行。"""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile

DOMAIN = "km3.robot.klnzz.com"
STATE = Path("/var/lib/km3-driver-dashboard/acme")
WEBROOT = Path("/root/rtmp/well-known") / DOMAIN
CERTROOT = Path("/root/rtmp/certs") / DOMAIN
CONFIG = Path("/etc/km3-driver-dashboard/renewal.conf")
PROVENANCE = Path("/etc/km3-driver-dashboard/acme-provenance.json")
DOCKER = "/usr/bin/docker"
OPENSSL = "/usr/bin/openssl"
CONTAINER = "rtmp-server"
UID = 10001
MIN_REMAINING = 1024 ** 3
FLOOR = 500 * 1024 ** 2


class DeploymentError(Exception):
    pass


def settings(text):
    result = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        key, separator, value = line.partition("=")
        if not separator or key not in {"CERTBOT_IMAGE", "ACME_EMAIL", "ACME_PROVENANCE_PATH"} or key in result:
            raise DeploymentError("续期配置存在未知/重复键")
        result[key] = value
    image = result.get("CERTBOT_IMAGE", "")
    local = re.fullmatch(r"sha256:[0-9a-f]{64}", image)
    official = re.fullmatch(r"docker\.io/certbot/certbot@sha256:[0-9a-f]{64}", image)
    if not local and not official:
        raise DeploymentError("必须提供官方 Certbot 固定 digest 或有来源证明的本地 image ID，不能用 tag/占位符/mirror")
    proof = result.get("ACME_PROVENANCE_PATH")
    if (local or proof is not None) and proof != str(PROVENANCE):
        raise DeploymentError("本地 ACME image ID 必须提供固定 km3 来源证明路径")
    email = result.get("ACME_EMAIL", "")
    if not re.fullmatch(r"[A-Za-z0-9.!#$%&'*+/=?^_`{|}~-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}", email) or "REPLACE" in email:
        raise DeploymentError("必须提供用户确认的 ACME 联系邮箱")
    return result


def run(arguments, data=None):
    try:
        result = subprocess.run(arguments, input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False, timeout=600)
    except (subprocess.TimeoutExpired, OSError):
        # 命令异常含 argv/stdout/stderr，统一成安全失败才能触发发布回滚。
        raise DeploymentError("受控命令未完成：" + Path(arguments[0]).name) from None
    if result.returncode:
        # 不透出证书、账号信息、私钥或第三方日志；详细日志只留受限 ACME 状态目录。
        raise DeploymentError("受控命令失败：" + Path(arguments[0]).name)
    return result.stdout


def private_configuration(path):
    info = path.lstat()
    if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or stat.S_IMODE(info.st_mode) != 0o600:
        raise DeploymentError("续期配置必须为 root 拥有的普通 0600 文件")
    return settings(path.read_text(encoding="utf-8"))


def verify_local_image(config):
    if config.get("ACME_PROVENANCE_PATH") != str(PROVENANCE):
        raise DeploymentError("本地 ACME image ID 缺少受控来源证明")
    try:
        descriptor = os.open(PROVENANCE, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        with os.fdopen(descriptor, "r", encoding="utf-8") as source:
            info = os.fstat(source.fileno())
            if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or stat.S_IMODE(info.st_mode) != 0o600:
                raise DeploymentError("ACME 来源证明必须为 root 拥有的普通 0600 文件")
            text = source.read(131073)
            if len(text) > 131072:
                raise DeploymentError("ACME 来源证明超出大小限制")
            manifest = json.loads(text)
    except (OSError, UnicodeError, ValueError):
        raise DeploymentError("无法读取受控 ACME 来源证明") from None
    if not isinstance(manifest, dict) or manifest.get("imageId") != config["CERTBOT_IMAGE"]:
        raise DeploymentError("ACME 来源证明 image ID 不匹配")
    base = manifest.get("baseDigest", "")
    version = manifest.get("certbotVersion", "")
    wheels = manifest.get("wheels")
    if not isinstance(base, str) or not re.fullmatch(r"(?:python|docker\.io/library/python)@sha256:[0-9a-f]{64}", base):
        raise DeploymentError("ACME 来源证明必须记录官方 Python 基础镜像 digest")
    if not isinstance(version, str) or not re.fullmatch(r"[0-9][A-Za-z0-9.!+_-]{0,79}", version):
        raise DeploymentError("ACME 来源证明 Certbot 版本无效")
    if not isinstance(wheels, list) or not wheels:
        raise DeploymentError("ACME 来源证明缺少 wheel 哈希清单")
    names = set()
    certbot_locked = False
    for wheel in wheels:
        if not isinstance(wheel, dict):
            raise DeploymentError("ACME wheel 来源记录无效")
        name, wheel_version, digest = wheel.get("name"), wheel.get("version"), wheel.get("sha256")
        if (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,99}", name)
                or not isinstance(wheel_version, str) or not re.fullmatch(r"[0-9][A-Za-z0-9.!+_-]{0,79}", wheel_version)
                or not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest)):
            raise DeploymentError("ACME wheel 名称、版本或 SHA256 无效")
        normalized = re.sub(r"[-_.]+", "-", name).lower()
        if normalized in names:
            raise DeploymentError("ACME wheel 来源记录重复")
        names.add(normalized)
        if normalized == "certbot" and wheel_version == version:
            certbot_locked = True
    if not certbot_locked:
        raise DeploymentError("ACME Certbot 版本与 wheel 锁记录不一致")
    actual = run([DOCKER, "image", "inspect", "--format", "{{.Id}}", config["CERTBOT_IMAGE"]])
    try:
        actual_id = actual.decode("ascii").strip()
    except UnicodeError:
        raise DeploymentError("本地 ACME image ID 检查无效") from None
    if actual_id != config["CERTBOT_IMAGE"]:
        raise DeploymentError("本地 ACME 实际 image ID 与来源证明不匹配")


def disk_gate(required=64 * 1024 ** 2):
    free = shutil.disk_usage("/").free
    if free < FLOOR or free - required < MIN_REMAINING:
        raise DeploymentError("磁盘闸门拒绝：必须预留至少 1GiB，绝不清理旧资源")


def directory(path, mode, uid):
    if path.is_symlink():
        raise DeploymentError("目录不可是符号链接")
    if path.exists():
        info = path.stat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != uid or stat.S_IMODE(info.st_mode) != mode:
            raise DeploymentError("既有 km3 目录权限不符合预期；请人工核对，不自动 chown 旧目录")
        return
    path.mkdir(mode=mode)
    os.chown(path, uid, uid)
    os.chmod(path, mode)


def prepare():
    for parent in [Path("/root/rtmp/certs"), Path("/root/rtmp/well-known"), STATE.parent]:
        if not parent.is_dir() or parent.is_symlink():
            raise DeploymentError("部署前置路径未核实，拒绝创建/修改旧路径")
    directory(STATE, 0o700, 0)
    for name in ["config", "work", "logs"]:
        directory(STATE / name, 0o700, UID)
    directory(WEBROOT, 0o755, UID)
    directory(WEBROOT / ".well-known", 0o755, UID)
    directory(WEBROOT / ".well-known/acme-challenge", 0o755, UID)
    directory(CERTROOT, 0o700, 0)
    directory(CERTROOT / "releases", 0o700, 0)


def certbot(config, command):
    current = CERTROOT / "current"
    if command == "issue" and (current.exists() or current.is_symlink()):
        raise DeploymentError("issue 仅首次签发；已有 current，请使用 renew 并先核对异常指向")
    # 本地离线构建 ID 不是官方 RepoDigest；独立校验证明与实际 ID，绝不隐式 pull。
    if re.fullmatch(r"sha256:[0-9a-f]{64}", config["CERTBOT_IMAGE"]):
        verify_local_image(config)
    else:
        run([DOCKER, "image", "inspect", config["CERTBOT_IMAGE"]])
    arguments = [DOCKER, "run", "--rm", "--pull=never", "--user", "10001:10001", "--read-only",
                 "--cap-drop=ALL", "--security-opt=no-new-privileges:true", "--pids-limit=128",
                 "--memory=256m", "--cpus=0.5", "--tmpfs", "/tmp:rw,noexec,nosuid,size=32m,mode=0700,uid=10001,gid=10001"]
    for source, target in [(STATE / "config", "/etc/letsencrypt"), (STATE / "work", "/var/lib/letsencrypt"),
                           (STATE / "logs", "/var/log/letsencrypt"), (WEBROOT, "/webroot")]:
        arguments.extend(["--mount", "type=bind,source=" + str(source) + ",target=" + target])
    arguments.extend([config["CERTBOT_IMAGE"], "--max-log-backups=4"])
    if command in {"issue", "probe"}:
        arguments.extend(["certonly", "--non-interactive", "--webroot", "--webroot-path=/webroot",
                          "--preferred-challenges=http", "--cert-name=" + DOMAIN, "--domain=" + DOMAIN,
                          "--email=" + config["ACME_EMAIL"], "--agree-tos", "--keep-until-expiring", "--no-directory-hooks"])
        if command == "probe":
            arguments.append("--dry-run")
    else:
        arguments.extend(["renew", "--non-interactive", "--cert-name=" + DOMAIN, "--no-directory-hooks"])
        if command == "dry-run":
            arguments.append("--dry-run")
    run(arguments)


def certificate_files():
    result = {}
    base = (STATE / "config").resolve()
    for name in ["cert.pem", "chain.pem", "fullchain.pem", "privkey.pem"]:
        path = (base / "live" / DOMAIN / name).resolve(strict=True)
        if base not in path.parents or not path.is_file():
            raise DeploymentError("ACME 证书路径越界或不是文件")
        result[name] = path
    return result


def validate_certificate(files):
    run([OPENSSL, "x509", "-in", str(files["cert.pem"]), "-noout", "-checkend", "604800"])
    san = run([OPENSSL, "x509", "-in", str(files["cert.pem"]), "-noout", "-ext", "subjectAltName"]).decode()
    names = re.findall(r"DNS:([^,\s]+)", san)
    if names != [DOMAIN] or "IP Address:" in san or "URI:" in san:
        raise DeploymentError("证书 SAN 必须仅有精确 km3 域名，不准复用/通配旧证书")
    run([OPENSSL, "verify", "-verify_hostname", DOMAIN, "-untrusted", str(files["chain.pem"]), str(files["cert.pem"])])
    cert_key = run([OPENSSL, "x509", "-in", str(files["cert.pem"]), "-pubkey", "-noout"])
    private_key = run([OPENSSL, "pkey", "-in", str(files["privkey.pem"]), "-pubout"])
    if cert_key != private_key:
        raise DeploymentError("新证书与私钥不匹配")
    return hashlib.sha256(run([OPENSSL, "x509", "-in", str(files["cert.pem"]), "-outform", "DER"])).hexdigest()


def switch_link(target):
    candidate = CERTROOT / (".current-" + str(os.getpid()))
    if candidate.exists() or candidate.is_symlink():
        raise DeploymentError("证书切换临时路径已存在，拒绝覆盖")
    candidate.symlink_to(target)
    os.replace(candidate, CERTROOT / "current")


def publish(files, fingerprint, reload_nginx):
    current = CERTROOT / "current"
    previous = None
    if current.is_symlink():
        previous = os.readlink(current)
        if not re.fullmatch(r"releases/[0-9a-f]{64}", previous):
            raise DeploymentError("km3 证书 current 指向不受控路径")
        if not current.is_dir():
            raise DeploymentError("旧证书 current 目标缺失")
        if previous == "releases/" + fingerprint:
            for name in ["fullchain.pem", "privkey.pem"]:
                if (current / name).read_bytes() != files[name].read_bytes():
                    raise DeploymentError("同指纹既有证书内容不符，拒绝跳过")
            return False
    elif current.exists():
        raise DeploymentError("km3 current 不是受控符号链接")
    release = CERTROOT / "releases" / fingerprint
    if release.is_symlink():
        raise DeploymentError("证书版本目录不可是链接")
    if not release.exists():
        staging = Path(tempfile.mkdtemp(prefix=".new-", dir=CERTROOT / "releases"))
        try:
            for name in ["fullchain.pem", "privkey.pem"]:
                with (staging / name).open("xb") as output:
                    output.write(files[name].read_bytes())
                    output.flush()
                    os.fsync(output.fileno())
                os.chmod(staging / name, 0o600 if name == "privkey.pem" else 0o644)
            staging.rename(release)
        finally:
            if staging.exists():
                for entry in staging.iterdir():
                    entry.unlink()
                staging.rmdir()
    for name in ["fullchain.pem", "privkey.pem"]:
        if (release / name).read_bytes() != files[name].read_bytes():
            raise DeploymentError("既有证书版本内容不符，拒绝覆盖")
    switch_link("releases/" + fingerprint)
    if reload_nginx:
        try:
            run([DOCKER, "exec", CONTAINER, "nginx", "-t"])
            run([DOCKER, "exec", CONTAINER, "nginx", "-s", "reload"])
        except DeploymentError:
            try:
                if previous is not None:
                    switch_link(previous)
                    run([DOCKER, "exec", CONTAINER, "nginx", "-t"])
                    run([DOCKER, "exec", CONTAINER, "nginx", "-s", "reload"])
                else:
                    current.unlink()
            except (DeploymentError, OSError):
                raise DeploymentError("km3 证书回滚未完成；Nginx状态未知，必须人工复核") from None
            message = ("已恢复旧指向并请求重新加载" if previous is not None else "已撤销新指向")
            raise DeploymentError("km3 新证书校验/加载失败，" + message + "；必须人工复核") from None
    return True


def main():
    parser = argparse.ArgumentParser(description="km3 专属 HTTP01，禁止执行任何 DNS API")
    parser.add_argument("command", choices=["check-config", "probe", "issue", "renew", "dry-run"])
    parser.add_argument("--config", type=Path, default=CONFIG)
    options = parser.parse_args()
    if options.command == "check-config":
        settings(options.config.read_text(encoding="utf-8"))
        print("配置语法有效；未访问网络/未签发/未部署")
        return
    if os.geteuid() != 0:
        raise DeploymentError("仅经人工 review 后由受控 root 服务运行")
    os.umask(0o077)
    config = private_configuration(options.config)
    with Path("/run/lock/km3-driver-dashboard-acme.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        disk_gate()
        prepare()
        certbot(config, options.command)
        if options.command in {"probe", "dry-run"}:
            print("km3 HTTP01 staging 续期演练完成；未部署演练证书/未 reload")
            return
        files = certificate_files()
        fingerprint = validate_certificate(files)
        changed = publish(files, fingerprint, options.command == "renew")
        print("km3 证书已更新" if changed else "km3 证书未变化，未 reload")
        if options.command == "issue":
            print("首次签发仅发布证书；HTTPS vhost 需独立 review/test/reload")


if __name__ == "__main__":
    try:
        main()
    except (DeploymentError, OSError, subprocess.SubprocessError):
        print("km3 ACME 操作未完成；请本机受控诊断，不输出秘密，不重启旧容器", file=sys.stderr)
        sys.exit(1)
