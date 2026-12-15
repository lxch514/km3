#!/usr/bin/env python3
"""只按已核实行号插入 km3 include；保持 single-file bind inode，不自动 reload。"""
import argparse
import fcntl
import hashlib
import os
from pathlib import Path
import re
import stat
import sys

ORIGINAL = "838953624da3235e9387697b9468582e220af04b7b94950440435afd86f0667c"
INCLUDE = b"    include /certs/km3-ingress/km3.conf;\n"
TARGET = Path("/root/rtmp/nginx.conf")
BACKUP = Path("/etc/km3-driver-dashboard/backups/nginx.before-km3.conf")


def candidate(content, http_line, http_end_line):
    if hashlib.sha256(content).hexdigest() != ORIGINAL:
        raise ValueError("原配置 hash 已变化，须 Lead 重新核准，不能泛 replace")
    lines = content.splitlines(keepends=True)
    matches = [index for index, line in enumerate(lines) if re.fullmatch(rb"\s*http\s*\{\s*(?:#[^\n]*)?\n?", line)]
    if matches != [http_line - 1]:
        raise ValueError("只接受唯一、已核实的单行 http{ 开始位置")
    if b"/certs/km3-ingress/" in content:
        raise ValueError("km3 include 已存在，拒绝重复插入")
    if not lines[http_line - 1].endswith(b"\n"):
        raise ValueError("http 开始行缺少行终止符")
    if http_end_line != len(lines) or http_end_line <= http_line:
        raise ValueError("只接受已核实的 http 最终闭合行，拒绝内部 server 闭合行")
    if not re.fullmatch(rb"[ \t]*}[ \t]*(?:#[^\n]*)?\n?", lines[http_end_line - 1]):
        raise ValueError("核准 http 闭合行必须仅含最终右括号")
    # 旧 listen 没有 default_server；新站点必须排在全部旧 server 之后。
    lines.insert(http_end_line - 1, INCLUDE)
    result = b"".join(lines)
    # 除独立 include 一行外，逐字节保持旧内容。
    if result.replace(INCLUDE, b"", 1) != content:
        raise ValueError("旧配置未能逐字节保留")
    return result


def replace_same_inode(fd, expected_info, content):
    current = os.fstat(fd)
    if (current.st_dev, current.st_ino) != (expected_info.st_dev, expected_info.st_ino):
        raise ValueError("目标 inode 变化")
    os.lseek(fd, 0, os.SEEK_SET)
    view = memoryview(content)
    while view:
        written = os.write(fd, view)
        view = view[written:]
    os.ftruncate(fd, len(content))
    os.fsync(fd)


def main():
    parser = argparse.ArgumentParser(description="仅添加获准 km3 include；默认计划，不 reload、不 restart")
    parser.add_argument("--http-line", required=True, type=int)
    parser.add_argument("--http-end-line", required=True, type=int)
    parser.add_argument("--apply", action="store_true")
    parser.add_argument("--restore", action="store_true")
    options = parser.parse_args()
    if options.restore and not options.apply:
        raise ValueError("恢复也必须显式 --apply，且仅用于本次精确候选")
    if options.apply and os.geteuid() != 0:
        raise ValueError("只有独立远端部署任务 review 后才可 root apply")
    flags = (os.O_RDWR if options.apply else os.O_RDONLY) | os.O_NOFOLLOW
    fd = os.open(TARGET, flags)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX if options.apply else fcntl.LOCK_SH)
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_mode & 0o022:
            raise ValueError("原配置必须 root 拥有且无组/其他写权限")
        content = os.read(fd, info.st_size + 1)
        if options.restore:
            backup_info = BACKUP.lstat()
            if not stat.S_ISREG(backup_info.st_mode) or backup_info.st_uid != 0 or stat.S_IMODE(backup_info.st_mode) != 0o600:
                raise ValueError("备份必须为 root 拥有的普通0600文件")
            original = BACKUP.read_bytes()
            if content != candidate(original, options.http_line, options.http_end_line):
                raise ValueError("当前配置不是本次完整候选，拒绝覆盖后续其他修改")
            replace_same_inode(fd, info, original)
        else:
            output = candidate(content, options.http_line, options.http_end_line)
            print("候选SHA256=" + hashlib.sha256(output).hexdigest())
            if not options.apply:
                print("仅计划；未写文件，未执行 nginx test/reload")
                return
            parent = BACKUP.parent.stat()
            if parent.st_uid != 0 or stat.S_IMODE(parent.st_mode) != 0o700:
                raise ValueError("备份目录必须事先 root 0700 创建")
            backup_fd = os.open(BACKUP, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
            with os.fdopen(backup_fd, "wb") as backup:
                backup.write(content)
                backup.flush()
                os.fsync(backup.fileno())
            try:
                replace_same_inode(fd, info, output)
            except OSError:
                replace_same_inode(fd, info, content)
                raise
        print("已同 inode 写入；尚未 nginx -t/reload，必须继续独立核验")
    finally:
        os.close(fd)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError):
        print("配置变更拒绝或未完成；保留旧内容并请 Lead 本机复核，不输出完整旧配置", file=sys.stderr)
        sys.exit(1)
