#!/usr/bin/env python3
"""只设置内建 CAN 接口状态/位速率；不打开 CAN socket、不发送帧。"""
import argparse
from contextlib import contextmanager
import fcntl
import json
import os
import pwd
from pathlib import Path
import re
import subprocess
import stat
import sys
import time


def commands(config, stop=False):
    result = []
    seen = set()
    for bus in config['bus']['can']:
        iface, bitrate = bus['iface'], bus['bitrate']
        if not re.fullmatch(r'[A-Za-z0-9_-]{1,15}', iface) or iface in seen:
            raise ValueError('CAN 接口名非法或重复')
        if not isinstance(bitrate, int) or isinstance(bitrate, bool) or not 10000 <= bitrate <= 1000000:
            raise ValueError('CAN 位速率非法')
        seen.add(iface)
        result.append(['ip', 'link', 'set', 'dev', iface, 'down'])
        if not stop:
            result.extend([['ip', 'link', 'set', 'dev', iface, 'type', 'can', 'bitrate', str(bitrate)],
                           ['ip', 'link', 'set', 'dev', iface, 'up']])
    if not seen:
        raise ValueError('未配置内建 CAN 接口')
    return result


def check_interfaces(config, sysroot=Path('/sys/class/net')):
    # 先核对全部接口类型，再做任何 down；配置误写 eth0 时不能影响SSH上行。
    for bus in config['bus']['can']:
        iface = bus['iface']
        if (sysroot / iface / 'type').read_text().strip() != '280':  # Linux ARPHRD_CAN
            raise ValueError('配置端点不是内核CAN接口：' + iface)


def _regular(info, owner):
    if (not stat.S_ISREG(info.st_mode) or info.st_uid != owner or
            info.st_nlink != 1 or info.st_mode & 0o022):
        raise ValueError('CAN 日志必须是归属正确、不可被其他用户写入的单链接普通文件')


def _log_directory(root):
    path = Path(root)
    if not path.is_absolute() or '..' in path.parts:
        raise ValueError('storage.data_root 必须是无父目录跳转的绝对路径')
    # No mkdir/chmod/chown of existing paths: provisioning owns directory policy.
    # Traverse with openat + NOFOLLOW, never following an intermediate symlink.
    owner = pwd.getpwnam('km3').pw_uid if os.geteuid() == 0 else os.geteuid()
    fd = os.open('/', os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try:
        for component in (*path.parts[1:], 'logs'):
            next_fd = os.open(component, os.O_RDONLY | os.O_DIRECTORY |
                              os.O_CLOEXEC | os.O_NOFOLLOW, dir_fd=fd)
            os.close(fd)
            fd = next_fd
            info = os.fstat(fd)
            if info.st_uid not in (0, owner):
                raise ValueError('CAN 日志路径归属非法')
            if info.st_mode & 0o022:
                # /tmp is allowed only as a sticky, root-owned ancestor (tests).
                if not (info.st_uid == 0 and info.st_mode & stat.S_ISVTX):
                    raise ValueError('CAN 日志路径可被其他用户写入')
        info = os.fstat(fd)
        if info.st_uid != owner or info.st_mode & 0o077:
            raise ValueError('CAN logs 目录必须属于 km3 且权限为 0700')
        return fd, info.st_uid, info.st_gid
    except BaseException:
        os.close(fd)
        raise


def _positive(storage, name, default):
    value = storage.get(name, default)
    if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
        raise ValueError('storage.' + name + ' 必须是正整数')
    return value


@contextmanager
def maintain_log(config, reopen=False):
    """Serialize the entire oneshot, so no earlier writer can grow an archive.

    Maintenance-only callers must ensure the CAN unit has no active process.
    This helper never executes commands or inspects network interfaces.
    """
    storage = config['storage']
    max_bytes = _positive(storage, 'log_max_bytes', 1048576)
    days = _positive(storage, 'log_retention_days', 30)
    quota = _positive(storage, 'log_archive_max_bytes', 67108864)
    directory, owner, group = _log_directory(storage['data_root'])
    active = next_fd = -1
    temporary = None
    try:
        fcntl.flock(directory, fcntl.LOCK_EX)
        name = 'km3-can.log'
        flags = os.O_RDWR | os.O_APPEND | os.O_CLOEXEC | os.O_NOFOLLOW
        try:
            active = os.open(name, flags | os.O_CREAT | os.O_EXCL, 0o600, dir_fd=directory)
        except FileExistsError:
            active = os.open(name, flags, dir_fd=directory)
        else:
            # root may create km3-owned files only in this verified directory.
            os.fchown(active, owner, group)
        info = os.fstat(active)
        _regular(info, owner)
        now = time.time()
        def expired(entry):
            return now > entry.st_mtime and now - entry.st_mtime >= days * 86400
        archives = []
        for entry in os.listdir(directory):
            if not entry.startswith(name + '.archive.'):
                continue
            if not re.fullmatch(re.escape(name) + r'\.archive\.[0-9]{20}', entry):
                raise ValueError('CAN 日志归档名非法')
            item = os.stat(entry, dir_fd=directory, follow_symlinks=False)
            _regular(item, owner)
            archives.append((entry, item))
            if len(archives) > 4096:
                raise ValueError('CAN 日志归档数量超限')
        archives.sort()
        generation = int(archives[-1][0].rsplit('.', 1)[1]) + 1 if archives else 1
        retained = []
        for entry, item in archives:
            if expired(item):
                os.unlink(entry, dir_fd=directory)
            else:
                retained.append((entry, item))
        total = sum(item.st_size for _, item in retained)
        if info.st_size and (info.st_size >= max_bytes or expired(info)):
            while retained and total + info.st_size > quota:
                entry, item = retained.pop(0)
                os.unlink(entry, dir_fd=directory)
                total -= item.st_size
            if info.st_size > quota - total or generation >= 10 ** 20:
                raise ValueError('CAN 日志归档配额不足')
            # Create via the verified dirfd. No path resolution races or truncation.
            for attempt in range(128):
                candidate = '.km3-can.pending.' + os.urandom(12).hex()
                try:
                    next_fd = os.open(candidate, os.O_RDWR | os.O_APPEND | os.O_CREAT |
                                      os.O_EXCL | os.O_CLOEXEC | os.O_NOFOLLOW,
                                      0o600, dir_fd=directory)
                    temporary = candidate
                    break
                except FileExistsError:
                    continue
            if next_fd < 0:
                raise OSError('无法创建 CAN 日志替换文件')
            os.fchown(next_fd, owner, group)
            os.fsync(active)
            os.fsync(next_fd)
            archive = name + '.archive.' + format(generation, '020d')
            # All participants hold this directory lock; do not replace archives.
            try:
                os.stat(archive, dir_fd=directory, follow_symlinks=False)
            except FileNotFoundError:
                pass
            else:
                raise ValueError('CAN 日志归档已存在')
            os.rename(name, archive, src_dir_fd=directory, dst_dir_fd=directory)
            try:
                os.rename(temporary, name, src_dir_fd=directory, dst_dir_fd=directory)
                temporary = None
                os.fsync(directory)
            except BaseException:
                os.rename(archive, name, src_dir_fd=directory, dst_dir_fd=directory)
                os.fsync(directory)
                raise
            os.close(active)
            active, next_fd = next_fd, -1
        elif total > quota:
            raise ValueError('CAN 日志归档配额不足')
        if reopen:
            # systemd may have opened the old inode BEFORE this process obtained
            # the lock. Always reattach both streams, including no-rotation runs.
            sys.stdout.flush()
            sys.stderr.flush()
            os.dup2(active, 1)
            os.dup2(active, 2)
        os.fsync(directory)
        yield
    finally:
        if temporary is not None:
            try:
                os.unlink(temporary, dir_fd=directory)
            except FileNotFoundError:
                pass
        if next_fd >= 0:
            os.close(next_fd)
        if active >= 0:
            os.close(active)
        os.close(directory)  # Releases flock after all command output completes.


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', required=True)
    parser.add_argument('--stop', action='store_true')
    parser.add_argument('--dry-run', action='store_true')
    parser.add_argument('--maintain-log-only', action='store_true')
    args = parser.parse_args(argv)
    with open(args.config) as source:
        config = json.load(source)
    if args.maintain_log_only:
        if not args.dry_run:
            with maintain_log(config):
                pass
        return 0
    plan = commands(config, args.stop)
    if args.dry_run:
        for command in plan:
            print(json.dumps(command), flush=True)
        return 0
    with maintain_log(config, reopen=True):
        check_interfaces(config)
        for command in plan:
            print(json.dumps(command), flush=True)
            subprocess.run(command, check=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
