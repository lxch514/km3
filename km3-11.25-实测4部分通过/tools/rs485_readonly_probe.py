#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
@file    rs485_readonly_probe.py
@brief   只读探测 L7P 爬绳器：打开 ttySx，按项目配置开启 RS485 方向，发 Modbus 读寄存器帧，不受控任何动作
@note    只使用功能码 0x03（读保持寄存器），不写任何寄存器，不会让电机转动
"""

import argparse
import fcntl
import os
import struct
import sys
import termios
import time

# 项目串口设备使用的 ioctl 号（asm-generic/ioctls.h）
TIOCSRS485 = 0x542F
TIOCGRS485 = 0x542E

SER_RS485_ENABLED = 1 << 0
SER_RS485_RTS_ON_SEND = 1 << 1
SER_RS485_RTS_AFTER_SEND = 1 << 2
SER_RS485_RX_DURING_TX = 1 << 4

# 待探测寄存器：ID(0x053F)、串口模式(0x053B)、波特率码(0x053D)、状态(0x0B05)
REGISTERS = [
    (0x053F, "P05.31 ID"),
    (0x053B, "P05.29 串口模式"),
    (0x053D, "P05.30 波特率码"),
    (0x0B05, "状态字"),
]

BAUD_MAP = {
    4800: termios.B4800,
    9600: termios.B9600,
    19200: termios.B19200,
    38400: termios.B38400,
    57600: termios.B57600,
    115200: termios.B115200,
}


def crc16(data: bytes) -> int:
    """计算 Modbus RTU 的 CRC16"""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc


def build_read(slave: int, reg: int) -> bytes:
    """构造读单个保持寄存器的请求帧"""
    body = struct.pack(">BBHH", slave, 0x03, reg, 1)
    return body + struct.pack("<H", crc16(body))


def set_rs485(fd: int, flags: int, delay_before: int, delay_after: int) -> int:
    """设置 RS485 方向控制，返回 ioctl 结果"""
    buf = struct.pack("IIIIIIII", flags, delay_before, delay_after, 0, 0, 0, 0, 0)
    try:
        fcntl.ioctl(fd, TIOCSRS485, buf)
        return 0
    except OSError as exc:
        return -exc.errno


def get_rs485(fd: int) -> str:
    """读取当前 RS485 配置"""
    buf = b"\x00" * 32
    try:
        out = fcntl.ioctl(fd, TIOCGRS485, buf)
        flags, d_before, d_after = struct.unpack("III", out[:12])
        return "flags=0x%08x delay_before=%d delay_after=%d" % (flags, d_before, d_after)
    except OSError as exc:
        return "ioctl 失败 errno=%d" % exc.errno


def open_port(port: str, baud: int, rs485: bool, parity: str) -> int:
    """打开串口并配置 8N1 / 8N2"""
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)

    cflag = termios.CREAD | termios.CLOCAL | termios.CS8
    if parity == "8N2":
        cflag |= termios.CSTOPB

    attrs[0] = termios.IGNPAR
    attrs[1] = 0
    attrs[2] = cflag
    attrs[3] = 0
    attrs[4] = BAUD_MAP[baud]
    attrs[5] = BAUD_MAP[baud]
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)

    if rs485:
        flags = SER_RS485_ENABLED | SER_RS485_RTS_ON_SEND | SER_RS485_RX_DURING_TX
        code = set_rs485(fd, flags, 0, 0)
        print("  TIOCSRS485: %s" % ("成功" if code == 0 else "失败 errno=%d" % -code))
        print("  TIOCGRS485: %s" % get_rs485(fd))
    else:
        print("  TIOCSRS485: 未启用（模拟测试程序的行为）")
        print("  TIOCGRS485: %s" % get_rs485(fd))

    return fd


def transact(fd: int, frame: bytes, wait: float) -> bytes:
    """发送一帧并等待应答"""
    termios.tcflush(fd, termios.TCIOFLUSH)
    os.write(fd, frame)
    time.sleep(wait)
    try:
        return os.read(fd, 256)
    except BlockingIOError:
        return b""


def probe(port: str, baud: int, slave: int, parity: str, rs485: bool, wait: float) -> int:
    """对指定寄存器逐个读取，返回拿到应答的个数"""
    fd = open_port(port, baud, rs485, parity)
    answered = 0
    try:
        for reg, name in REGISTERS:
            frame = build_read(slave, reg)
            reply = transact(fd, frame, wait)
            print("  %-14s 0x%04X TX=%s RX=%s" % (
                name, reg, frame.hex(" "), reply.hex(" ") if reply else "(无)"))
            if len(reply) >= 5 and reply[0] == slave and reply[1] == 0x03:
                value = struct.unpack(">H", reply[3:5])[0]
                print("                  -> %d" % value)
                answered += 1
            elif reply:
                print("                  -> 非法应答（站号或功能码不符）")
    finally:
        os.close(fd)
    return answered


def main() -> int:
    parser = argparse.ArgumentParser(description="L7P 爬绳器只读探测")
    parser.add_argument("--port", default="/dev/ttyS9")
    parser.add_argument("--baud", default="9600")
    parser.add_argument("--slave", type=int, default=2)
    parser.add_argument("--parity", default="8N1")
    parser.add_argument("--wait", type=float, default=0.35)
    parser.add_argument("--no-rs485", action="store_true")
    args = parser.parse_args()

    bauds = [int(item) for item in args.baud.split(",")]
    total = 0
    for baud in bauds:
        print("== %s %d %s id=%d rs485=%s ==" % (
            args.port, baud, args.parity, args.slave,
            "关" if args.no_rs485 else "开"))
        answered = probe(args.port, baud, args.slave, args.parity,
                         not args.no_rs485, args.wait)
        print("  应答寄存器数: %d/%d" % (answered, len(REGISTERS)))
        total += answered
    return 0 if total else 1


if __name__ == "__main__":
    sys.exit(main())
