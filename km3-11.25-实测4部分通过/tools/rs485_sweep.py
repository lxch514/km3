#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
@file    rs485_sweep.py
@brief   在指定串口上扫描 Modbus RTU 的波特率 × 帧格式 × 站号组合，用来判断"读不到"是参数不对还是线上没有设备
@note    只发功能码 0x03（读保持寄存器），不写任何寄存器；异常应答（0x83）也算设备存在
"""

import argparse
import os
import struct
import sys
import termios
import time

TIOCSRS485 = 0x542F
TIOCGRS485 = 0x542E

SER_RS485_ENABLED = 1 << 0
SER_RS485_RTS_ON_SEND = 1 << 1
SER_RS485_RX_DURING_TX = 1 << 4

BAUD_MAP = {
    4800: termios.B4800,
    9600: termios.B9600,
    19200: termios.B19200,
    38400: termios.B38400,
    57600: termios.B57600,
    115200: termios.B115200,
}

FORMATS = ["8N1", "8N2", "8E1"]

# 只用读命令探测；0x053F 是 P05.31 站号寄存器，0x0309 是速度给定
PROBE_REGISTERS = [0x053F, 0x0309]


def crc16(data):
    """Modbus RTU 的 CRC16"""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def build_read(slave, reg):
    """构造读单个保持寄存器的请求帧"""
    body = struct.pack(">BBHH", slave, 0x03, reg, 1)
    return body + struct.pack("<H", crc16(body))


def configure(fd, baud, fmt):
    """按波特率与帧格式配置串口，并打开 RS485 方向"""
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
    flags = SER_RS485_ENABLED | SER_RS485_RTS_ON_SEND | SER_RS485_RX_DURING_TX
    try:
        import fcntl
        fcntl.ioctl(fd, TIOCSRS485, struct.pack("IIIIIIII", flags, 0, 0, 0, 0, 0, 0, 0))
        return True
    except OSError:
        return False


def line_counters(port):
    """从 /proc/tty/driver/serial 取该串口的收发与错误计数（仅板载 ttySx 适用）"""
    if not port.startswith("/dev/ttyS"):
        return "(USB 串口无此计数)"
    index = int(port.replace("/dev/ttyS", ""))
    try:
        with open("/proc/tty/driver/serial", "r", encoding="utf-8") as handle:
            for row in handle:
                if row.startswith("%d:" % index):
                    return row.strip()
    except OSError:
        pass
    return "(读不到)"


def query(fd, slave, reg, wait):
    """发一帧并取应答"""
    termios.tcflush(fd, termios.TCIOFLUSH)
    os.write(fd, build_read(slave, reg))
    time.sleep(wait)
    try:
        return os.read(fd, 256)
    except (BlockingIOError, OSError):
        return b""


def valid_reply(reply, slave):
    """判断是否为合法 Modbus 应答（正常帧或异常帧，且 CRC 正确），返回描述"""
    if len(reply) < 5 or reply[0] != slave:
        return None
    function = reply[1]
    if function == 0x03 and len(reply) == 7:
        pass
    elif function == 0x83 and len(reply) == 5:
        pass
    else:
        return None
    if crc16(reply[:-2]) != int.from_bytes(reply[-2:], "little"):
        return None
    if function == 0x83:
        return "异常码 0x%02X" % reply[2]
    return "正常应答 值=0x%04X" % int.from_bytes(reply[3:5], "big")


def main():
    """扫描参数组合，每个组合打印命中情况"""
    parser = argparse.ArgumentParser(description="RS485 Modbus 参数扫描")
    parser.add_argument("--port", default="/dev/ttyS9")
    parser.add_argument("--ids", default="1-31")
    parser.add_argument("--bauds", default="9600,38400,19200,4800,57600,115200")
    parser.add_argument("--formats", default="8N1,8N2,8E1")
    parser.add_argument("--wait", type=float, default=0.06)
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    lo, _, hi = args.ids.partition("-")
    id_list = list(range(int(lo), int(hi or lo) + 1))
    bauds = [int(item) for item in args.bauds.split(",")]
    formats = [item for item in args.formats.split(",") if item in FORMATS]

    if not args.quiet:
        print("扫描前: %s" % line_counters(args.port))

    fd = os.open(args.port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    hits = []
    try:
        for fmt in formats:
            for baud in bauds:
                configure(fd, baud, fmt)
                time.sleep(0.05)
                found = []
                for slave in id_list:
                    for reg in PROBE_REGISTERS:
                        reply = query(fd, slave, reg, args.wait)
                        verdict = valid_reply(reply, slave)
                        if not verdict:
                            continue
                        found.append(slave)
                        hits.append((baud, fmt, slave, reg, reply))
                        print("  命中 baud=%d fmt=%s id=%d reg=0x%04X RX=%s (%s)"
                              % (baud, fmt, slave, reg, reply.hex(" "), verdict))
                        break
                if found:
                    print("%6d %-4s id %s -> 命中 %s" % (baud, fmt, args.ids, found))
    finally:
        os.close(fd)

    if not args.quiet:
        print("扫描后: %s" % line_counters(args.port))
    if hits:
        print("结论：找到应答设备，参数 %d %s id=%d" % (hits[0][0], hits[0][1], hits[0][2]))
    else:
        print("结论：该串口上 %s 组合全部无应答" % args.ids)
    return 0 if hits else 1


if __name__ == "__main__":
    sys.exit(main())
