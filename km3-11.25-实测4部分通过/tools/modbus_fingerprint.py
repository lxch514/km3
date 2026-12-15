#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
@file    modbus_fingerprint.py
@brief   对指定串口上的 Modbus 从站做寄存器指纹采集，用来判断它是哪一类设备
@note    只发功能码 0x03（读保持寄存器），不写任何寄存器
"""

import argparse
import os
import struct
import sys
import termios
import time

BAUD_MAP = {
    4800: termios.B4800,
    9600: termios.B9600,
    19200: termios.B19200,
    38400: termios.B38400,
    57600: termios.B57600,
    115200: termios.B115200,
}

# 待探测的寄存器分区：L7P 的 P00/P03/P05/P0B 区段
REGIONS = [
    (0x0000, 0x0010),
    (0x0100, 0x0104),
    (0x0300, 0x0314),
    (0x0500, 0x0544),
    (0x0B00, 0x0B10),
]


def crc16(data):
    """Modbus RTU 的 CRC16"""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def build_read(slave, reg, count=1):
    """构造读保持寄存器的请求帧"""
    body = struct.pack(">BBHH", slave, 0x03, reg, count)
    return body + struct.pack("<H", crc16(body))


def configure(fd, baud, fmt):
    """配置波特率与帧格式"""
    attrs = termios.tcgetattr(fd)
    cflag = termios.CREAD | termios.CLOCAL | termios.CS8
    if fmt == "8N2":
        cflag |= termios.CSTOPB
    elif fmt == "8E1":
        cflag |= termios.PARENB
    attrs[0] = termios.IGNPAR
    attrs[1] = 0
    attrs[2] = cflag
    attrs[3] = 0
    attrs[4] = BAUD_MAP[baud]
    attrs[5] = BAUD_MAP[baud]
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)


def query(fd, slave, reg, wait):
    """发一帧并取应答"""
    termios.tcflush(fd, termios.TCIOFLUSH)
    os.write(fd, build_read(slave, reg))
    time.sleep(wait)
    try:
        return os.read(fd, 256)
    except (BlockingIOError, OSError):
        return b""


def parse(reply, slave):
    """解析应答，返回 (类型, 值)"""
    if len(reply) < 5 or reply[0] != slave:
        return None
    if crc16(reply[:-2]) != int.from_bytes(reply[-2:], "little"):
        return None
    if reply[1] == 0x83 and len(reply) == 5:
        return ("异常", reply[2])
    if reply[1] == 0x03 and len(reply) == 7:
        return ("值", int.from_bytes(reply[3:5], "big"))
    return None


def main():
    """逐个寄存器读取并打印合法项"""
    parser = argparse.ArgumentParser(description="Modbus 寄存器指纹")
    parser.add_argument("--port", default="/dev/ttyUSB0")
    parser.add_argument("--baud", type=int, default=9600)
    parser.add_argument("--slave", type=int, default=1)
    parser.add_argument("--format", default="8N1")
    parser.add_argument("--wait", type=float, default=0.08)
    args = parser.parse_args()

    fd = os.open(args.port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    configure(fd, args.baud, args.format)
    legal = []
    illegal = 0
    try:
        for start, end in REGIONS:
            row = []
            for reg in range(start, end):
                reply = query(fd, args.slave, reg, args.wait)
                parsed = parse(reply, args.slave)
                if parsed is None:
                    row.append("%04X:--" % reg)
                elif parsed[0] == "异常":
                    row.append("%04X:E%02X" % (reg, parsed[1]))
                    illegal += 1
                else:
                    row.append("%04X:%d" % (reg, parsed[1]))
                    legal.append((reg, parsed[1]))
            print(" ".join(row))
    finally:
        os.close(fd)

    print()
    print("可读寄存器 %d 个，非法地址 %d 个" % (len(legal), illegal))
    for reg, value in legal:
        print("  0x%04X = %d" % (reg, value))
    return 0 if legal else 1


if __name__ == "__main__":
    sys.exit(main())
