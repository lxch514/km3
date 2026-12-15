#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
@file    dt_serial_map.py
@brief   列出设备树中所有串口节点的使能状态、寄存器基址与 RS485 DE 引脚，建立 UART 与 ttySx 的对应关系
@note    只读 /proc/device-tree 与 /sys/class/tty，不修改任何内容
"""

import os
import re

DT_ROOT = "/proc/device-tree"


def read_prop(path):
    """读取属性原始字节"""
    try:
        with open(path, "rb") as handle:
            return handle.read()
    except OSError:
        return None


def as_text(raw):
    """把属性按字符串形式返回"""
    if not raw:
        return ""
    return raw.replace(b"\x00", b"").decode("ascii", "replace")


def as_cells(raw):
    """把属性按 32 位单元列表返回"""
    if not raw or len(raw) % 4:
        return []
    return [int.from_bytes(raw[i:i + 4], "big") for i in range(0, len(raw), 4)]


def alias_map():
    """收集 serialN 别名到节点的映射"""
    result = {}
    alias_dir = os.path.join(DT_ROOT, "aliases")
    for name in sorted(os.listdir(alias_dir)):
        match = re.fullmatch(r"serial(\d+)", name)
        if match:
            result[as_text(read_prop(os.path.join(alias_dir, name)))] = int(match.group(1))
    return result


def main():
    """打印每个使能串口的属性"""
    aliases = alias_map()
    print("%-8s %-9s %-12s %-22s %s" % ("节点", "tty", "状态", "RS485 DE 引脚", "设备名"))
    for name in sorted(os.listdir(DT_ROOT)):
        if not name.startswith("serial@"):
            continue
        node = os.path.join(DT_ROOT, name)
        status = as_text(read_prop(os.path.join(node, "status"))) or "(未标注)"
        base = as_cells(read_prop(os.path.join(node, "reg")))
        base_text = "0x%x" % base[1] if len(base) >= 2 else "?"
        de = as_cells(read_prop(os.path.join(node, "rs485-de-gpios")))
        de_text = "gpio ctrl 0x%x pin %d" % (de[0], de[1]) if len(de) >= 2 else "无"
        index = aliases.get("/" + name)
        tty = "ttyS%d" % index if index is not None else "-"
        label = "%s@%s" % (tty, base_text)
        print("%-8s %-9s %-12s %-22s %s" % (name, tty, status, de_text, label))


if __name__ == "__main__":
    main()
