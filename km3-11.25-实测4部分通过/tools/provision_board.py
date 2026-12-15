#!/usr/bin/env python3
"""KM3 主框架字段/配置指定的 eth1 静态地址置备入口；默认只读 dry-run。"""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
import sys
from deploy_board import SSH
import board_backup_uplink as backup_uplink


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host', default='192.168.0.246')
    parser.add_argument('--user', default='root')
    parser.add_argument('--port', type=int, default=22)
    parser.add_argument('--spec-file', type=Path, required=True)
    parser.add_argument('--apply', action='store_true')
    parser.add_argument('--expected-plan-sha256')
    parser.add_argument('--backup-uplink-site', type=Path, help='外部持久备份上行站点JSON；置备持久文件，不激活/重绑定备份接口')
    parser.add_argument('--network-rollback-seconds', type=int, default=600, help='网络变更前预排并验证自动回滚，180..900秒（默认600）')
    args = parser.parse_args(argv)
    spec = json.loads(args.spec_file.read_text())
    backup_uplink.need(type(args.network_rollback_seconds) is int and 180 <= args.network_rollback_seconds <= 900, 'invalid rollback duration')
    if args.backup_uplink_site:
        site = backup_uplink.load(args.backup_uplink_site)
        backup_uplink.need('backup_uplink_site' not in spec, 'site must come from explicit --backup-uplink-site')
        backup_uplink.need(site['expected_serial'] == spec['expected_serial'] and site['main_iface'] == spec['uplink_iface'] and site['direct_iface'] == spec['direct_iface'], 'site and provision spec differ')
        spec['backup_uplink_site'] = site
    else:
        backup_uplink.need('backup_uplink_site' not in spec, 'site requires explicit --backup-uplink-site')
    remote = backup_uplink.remote_source(Path(__file__).with_name('provision_board_remote.py'))
    flags = ['--apply', '--expected-plan-sha256', args.expected_plan_sha256 or ''] if args.apply else []
    flags.extend(['--network-rollback-seconds', str(args.network_rollback_seconds)])
    result = subprocess.run(SSH(args).base + [shlex.join(['python3', '-c', remote, *flags])],
                            input=json.dumps(spec).encode(), stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=180)
    sys.stdout.buffer.write(result.stdout);sys.stderr.buffer.write(result.stderr)
    return result.returncode


if __name__ == '__main__':
    sys.exit(main())
