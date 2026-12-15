#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
@file    usb_camera_state.py
@brief   采集六路 UVC 相机的 USB 端口状态、电源管理参数与已绑定驱动，用于判断反复重新枚举的原因
@note    只读 /sys 与 /proc，不修改任何内容
"""

import os
import subprocess

PORTS = ["4-1.1.1", "4-1.1.2", "4-1.1.3", "4-1.2.1", "4-1.2.2", "4-1.2.3"]
HUBS = ["4-1", "4-1.1", "4-1.2"]
BASE = "/sys/bus/usb/devices"


def read(path):
    """读取 sysfs 单行内容"""
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            return handle.read().strip()
    except OSError:
        return "-"


def drivers(port):
    """列出一个 USB 设备各接口绑定的驱动"""
    result = []
    root = os.path.join(BASE, port)
    for name in sorted(os.listdir(root)):
        if not name.startswith(port + ":"):
            continue
        link = os.path.join(root, name, "driver")
        if os.path.islink(link):
            result.append("%s->%s" % (name.split(":")[-1], os.path.basename(os.readlink(link))))
        else:
            result.append("%s->(未绑定)" % name.split(":")[-1])
    return ", ".join(result) if result else "(无接口)"


def main():
    """打印每个相机的关键状态"""
    print("== 相机 ==")
    header = "%-10s %-8s %-8s %-10s %-12s %s" % (
        "端口", "速度", "电流", "电源控制", "运行时状态", "接口驱动")
    print(header)
    for port in PORTS:
        print("%-10s %-8s %-8s %-10s %-12s %s" % (
            port,
            read(os.path.join(BASE, port, "speed")),
            read(os.path.join(BASE, port, "bMaxPower")),
            read(os.path.join(BASE, port, "power", "control")),
            read(os.path.join(BASE, port, "power", "runtime_status")),
            drivers(port),
        ))
    print()
    print("== 上游集线器 ==")
    for hub in HUBS:
        print("%-8s control=%-6s 端口数=%s" % (
            hub,
            read(os.path.join(BASE, hub, "power", "control")),
            read(os.path.join(BASE, hub, "maxchild")),
        ))
    print()
    print("== 全局 USB 自动挂起策略 ==")
    print("usbcore.autosuspend =", read("/sys/module/usbcore/parameters/autosuspend"))
    print()
    print("== 图传进程 ==")
    pid = subprocess.run(["systemctl", "show", "km3-video", "-p", "MainPID", "--value"],
                         capture_output=True, text=True).stdout.strip()
    print(subprocess.run(["ps", "-o", "pid,pcpu,pmem,etime,cmd", "-p", pid],
                         capture_output=True, text=True).stdout.strip())


if __name__ == "__main__":
    main()
