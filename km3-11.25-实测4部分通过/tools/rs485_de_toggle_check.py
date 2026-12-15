#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
@file    rs485_de_toggle_check.py
@brief   在发送数据的同时采样 RS485 DE 引脚状态，判断内核是否真的在驱动收发方向
@note    只发送填充字节，不涉及任何 Modbus 寄存器写操作
"""

import fcntl
import os
import re
import struct
import sys
import termios
import threading
import time

TIOCSRS485 = 0x542F
SER_RS485_ENABLED = 1 << 0
SER_RS485_RTS_ON_SEND = 1 << 1
SER_RS485_RX_DURING_TX = 1 << 4

GPIO_DEBUG = "/sys/kernel/debug/gpio"


def snapshot(line_name):
    """读取指定 gpio 名字当前的电平"""
    try:
        with open(GPIO_DEBUG, "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read()
    except OSError:
        return None
    for row in text.splitlines():
        if "|%s" % line_name not in row:
            continue
        match = re.search(r"\b(out|in)\s+(hi|lo)\b", row)
        if match:
            return match.group(2)
    return None


def sample(line_name, stop_flag, states):
    """持续采样引脚状态"""
    while not stop_flag.is_set():
        value = snapshot(line_name)
        if value is not None:
            states[value] = states.get(value, 0) + 1


def main():
    """打开串口并对比发送前后的引脚电平分布"""
    port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyS9"
    line_name = sys.argv[2] if len(sys.argv) > 2 else "rs485-de"

    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = termios.IGNPAR
    attrs[1] = 0
    attrs[2] = termios.CREAD | termios.CLOCAL | termios.CS8
    attrs[3] = 0
    attrs[4] = termios.B9600
    attrs[5] = termios.B9600
    termios.tcsetattr(fd, termios.TCSANOW, attrs)

    flags = SER_RS485_ENABLED | SER_RS485_RTS_ON_SEND | SER_RS485_RX_DURING_TX
    fcntl.ioctl(fd, TIOCSRS485, struct.pack("IIIIIIII", flags, 0, 0, 0, 0, 0, 0, 0))

    idle = snapshot(line_name)
    print("发送前空闲电平: %s" % idle)

    stop_flag = threading.Event()
    states = {}
    worker = threading.Thread(target=sample, args=(line_name, stop_flag, states), daemon=True)
    worker.start()
    time.sleep(0.05)

    payload = b"\x55" * 64

    def send_once():
        """发送一次；发送缓冲满时退让后重试"""
        try:
            os.write(fd, payload)
        except BlockingIOError:
            time.sleep(0.005)

    drive = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
    if drive > 0:
        print("持续发送 %g 秒，此时可用万用表量 A/B 之间的差分电压" % drive)
        deadline = time.time() + drive
        while time.time() < deadline:
            send_once()
            time.sleep(0.005)
    else:
        for _ in range(30):
            send_once()
            time.sleep(0.02)
    time.sleep(0.05)

    stop_flag.set()
    worker.join(timeout=2)
    os.close(fd)

    print("发送期间采样到: %s" % states)
    toggle = "hi" in states and "lo" in states
    print("是否观察到翻转: %s" % ("是（DE 已在工作）" if toggle else "否（DE 电平未变化）"))
    return 0 if toggle else 1


if __name__ == "__main__":
    sys.exit(main())
