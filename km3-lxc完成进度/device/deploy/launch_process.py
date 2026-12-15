#!/usr/bin/env python3
"""将非实时进程绑定到现场配置的 boundary CPU 后 exec 正式程序。"""
import argparse
import json
import os
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', required=True)
    parser.add_argument('--app', choices=('km3-core', 'km3-video'), required=True)
    args = parser.parse_args()
    with open(args.config) as source:
        config = json.load(source)
    cpus = config['runtime']['boundary_cpus']
    if not cpus or any(type(c) is not int or c < 0 for c in cpus) or len(set(cpus)) != len(cpus):
        raise ValueError('非实时 CPU 配置非法')
    os.sched_setaffinity(0, cpus)
    if os.sched_getaffinity(0) != set(cpus):
        raise ValueError('非实时 CPU 绑定校验失败')
    binary = Path(__file__).resolve().with_name(args.app)
    os.execv(binary, [str(binary), '--config', args.config])


if __name__ == '__main__':
    main()
