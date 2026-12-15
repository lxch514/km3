#!/usr/bin/env python3
"""M10 元数据探针：不打开设备，不创建 socket，也不执行外部命令。"""
import argparse
import json
import re
import stat
from pathlib import Path

SYS_ROOT = Path('/sys')
DEV_ROOT = Path('/dev')


def safe_absolute(value):
    path = Path(value)
    if not path.is_absolute() or '..' in path.parts:
        raise ValueError('路径必须为绝对路径且不得包含 ..')
    return path


def contained(root, path):
    root = root.resolve(strict=True)
    resolved = path.resolve(strict=True)
    if not resolved.is_relative_to(root):
        raise ValueError('路径越出允许的目录')
    return resolved


def inspect(config, can_names, serial_paths):
    """仅读配置文件、sysfs 属性及串口节点元数据；异常时拒绝。"""
    config = safe_absolute(config)
    if not config.is_file():
        raise ValueError('配置文件不存在或不是普通文件')
    with config.open(encoding='utf-8') as stream:
        data = json.load(stream)
    network = data.get('network') if isinstance(data, dict) else None
    if not isinstance(network, dict) or network.get('sync_enabled') is not False:
        raise ValueError('配置须明确设置 network.sync_enabled 为 false')
    findings = ['配置 SYNC：关闭（仅配置证据，不证明运行进程状态）']
    for name in can_names:
        if not re.fullmatch(r'[A-Za-z0-9_.-]{1,15}', name) or name in ('.', '..'):
            raise ValueError('CAN 接口名无效')
        link = contained(SYS_ROOT, SYS_ROOT / 'class/net' / name)
        kind = int(contained(SYS_ROOT, link / 'type').read_text().strip(), 10)
        flags = int(contained(SYS_ROOT, link / 'flags').read_text().strip(), 0)
        if kind != 280:
            raise ValueError(f'{name} 不是 CAN 接口')
        if flags & 1:
            raise ValueError(f'{name} 处于 UP，拒绝继续')
        findings.append(f'{name}: CAN DOWN (flags={flags:#x})')
    for value in serial_paths:
        path = safe_absolute(value)
        if not path.is_relative_to('/dev'):
            raise ValueError('串口路径必须位于 /dev')
        resolved = contained(DEV_ROOT, DEV_ROOT / path.relative_to('/dev'))
        if not stat.S_ISCHR(resolved.stat().st_mode):
            raise ValueError(f'{value} 不是字符设备')
        findings.append(f'{value}: 字符设备节点存在（未打开）')
    return findings


def main(argv=None):
    parser = argparse.ArgumentParser(description='M10 零发帧只读元数据探针；默认仅打印计划。')
    parser.add_argument('--config', required=True, help='设备配置 JSON 的绝对路径')
    parser.add_argument('--can', action='append', default=[], metavar='接口名', help='检查 CAN 元数据，可重复')
    parser.add_argument('--serial', action='append', default=[], metavar='/dev/路径', help='检查串口节点元数据，可重复')
    parser.add_argument('--execute', action='store_true', help='执行元数据检查；不打开设备或发送数据')
    args = parser.parse_args(argv)
    print('计划：读取配置 SYNC 标志，检查指定 CAN 链路和串口节点元数据；不打开总线。')
    print(f'配置={args.config} CAN={args.can} 串口={args.serial}')
    if not args.can:
        print('未指定 CAN 接口：无法判断任何 CAN 的状态。')
    if not args.execute:
        print('默认预演：未读取配置或设备元数据。')
        return 0
    try:
        for line in inspect(args.config, args.can, args.serial):
            print(line)
    except (OSError, ValueError, TypeError, json.JSONDecodeError) as exc:
        print(f'拒绝：{exc}')
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
