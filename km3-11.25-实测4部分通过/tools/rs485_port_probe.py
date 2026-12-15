#!/usr/bin/env python3
"""@file
@brief  RS485 端口探测：在候选串口上按 Modbus RTU 读一次 L7P 的状态寄存器，看哪一路有应答。
@hardware
  型号：雷赛 L7P 交流伺服（爬绳器）
  通信：Modbus RTU 8N1，9600，从站地址取 device.json 里 climb.main 的 address
@note  只读探测：只发一个 0x03 读保持寄存器请求，不写任何寄存器。
       运行前必须停掉 km3-rt-controller，否则串口被驱动占用，探测结果不可信：
         systemctl stop km3-rt-controller
         python3 tools/rs485_port_probe.py ttyS3 ttyS8 ttyS9
         systemctl start km3-rt-controller
"""

import os
import sys
import termios
import time
import tty

BAUD = 9600
SLAVE = 2
REG_STATE = 0x0B05


def crc16(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return bytes([crc & 0xFF, (crc >> 8) & 0xFF])


def request(slave, reg, count):
    body = bytes([slave & 0xFF, 0x03, (reg >> 8) & 0xFF, reg & 0xFF,
                  (count >> 8) & 0xFF, count & 0xFF])
    return body + crc16(body)


def speed_constant():
    return getattr(termios, "B%d" % BAUD)


def probe(port):
    path = "/dev/" + port
    if not os.path.exists(path):
        return "%s: 节点不存在" % port
    try:
        fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    except OSError as exc:
        return "%s: 打不开（%s）" % (port, exc.strerror)
    try:
        attrs = termios.tcgetattr(fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0
        attrs[4] = speed_constant()
        attrs[5] = speed_constant()
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(fd, termios.TCSANOW, attrs)

        frame = request(SLAVE, REG_STATE, 1)
        os.write(fd, frame)
        tty.tcdrain(fd)
        deadline = time.time() + 2.0
        buf = b""
        while time.time() < deadline and len(buf) < 7:
            chunk = os.read(fd, 64)
            if chunk:
                buf += chunk
                deadline = time.time() + 0.6
            else:
                time.sleep(0.02)
        if not buf:
            return "%s: 无应答（发出 %s）" % (port, frame.hex())
        return "%s: 收到 %d 字节 %s" % (port, len(buf), buf.hex())
    finally:
        os.close(fd)


def main():
    ports = sys.argv[1:] or ["ttyS3", "ttyS8", "ttyS9"]
    print("从站地址 %d，读寄存器 0x%04X，%d 8N1" % (SLAVE, REG_STATE, BAUD))
    for port in ports:
        print(probe(port))


if __name__ == "__main__":
    main()
