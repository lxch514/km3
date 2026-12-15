#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
推进风扇（ESC）诊断工具：只读识别与监视、回环自检、使能与油门手动下发。

@file    x6_plus.py
@brief   推进风扇（ESC）的现场诊断入口，不参与设备端运行时

@hardware
  手册：Hobbywing ESC CAN Protocol B04.1.12-20230515
  帧格式：29bit 扩展数据帧，经典 CAN 2.0B，总线速率 1Mbps
  协议族：HW-UAVCAN（厂家自定义，不是 CANopen）

@note
  - 只用 Python 3 标准库与仓库内的 tools/hwtui 传输层，不新增任何 aarch64 二进制。
  - 本工具从不执行 `ip link set`，也不写任何配置文件。链路置位归 km3-can.service 调 setup_can.py，
    本工具只读 `ip -details link show`。物理接口名只从 device.json 读。
  - 只读命令可随时用；`--enable` / `--disable` / `--throttle` 是动作命令，
    不加 `--apply` 只打印帧不发送。使能与失能都是**广播帧**，两台电调一起变。
  - 全部命令都不写文件：`--init` 只读 device.json 与链路现状，速率不符只报不修。
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time

# --------------------------------------------------------------------------
# 复用仓库传输层：tools/hwtui 是框架的 SocketCAN 层，不另起一套
# --------------------------------------------------------------------------

_HERE = os.path.dirname(os.path.abspath(__file__))
_REPO = os.path.abspath(os.path.join(_HERE, "..", "..", "..", ".."))
_HWTUI = os.path.join(_REPO, "tools", "hwtui")
if os.path.isdir(_HWTUI) and _HWTUI not in sys.path:
    sys.path.append(_HWTUI)

try:
    from canbus import CanBus, CanBusError, InterfaceError
    from canopen import Frame
except ImportError as exc:                                # pragma: no cover
    sys.stderr.write("无法加载仓库传输层 %s: %s\n" % (_HWTUI, exc))
    sys.exit(2)

# --------------------------------------------------------------------------
# 协议常量（与 driver/x6_plus_protocol.hpp 一一对应，手册 4.3.2 P11-P12）
# --------------------------------------------------------------------------

BUS_LOGICAL = "can-1"            # 推进风扇所在的逻辑总线（device.json 的 bus.can[].logical）
BUS_BITRATE = 1000000            # 手册标称最高 1Mbps
CONTROLLER_NODE = 0x64           # 控制器自身节点号（旧示例同值）

PRIO_HIGHEST = 0x00
PRIO_MEDIUM = 0x10

MSG_THR_READY_CONTROL = 20012    # 手册 4.4.3 P14
MSG_GET_ESC_ID = 20013
MSG_STATUS_1 = 20050             # 手册 4.4.5 P15
MSG_STATUS_2 = 20051
MSG_STATUS_3 = 20052
MSG_RAW_COMMAND = 20100          # 手册 4.4.7 P17

CHANNEL_COUNT = 4
THROTTLE_MAX = 8191              # 14bit（bit13 为符号位，协议不支持负油门）

READY_ENABLE = 0xAA              # 手册 4.4.3 说明：0xAA 使能 / 0x55 禁用，广播
READY_DISABLE = 0x55

STATUS_SOURCE_PWM = 1 << 15
STATUS_REVERSE = 1 << 14
STATUS_COMM_ERROR = 1 << 13
STATUS_AMP_FAULT = 1 << 12
STATUS_MOTOR_OPEN = 1 << 11
STATUS_MOS_SHORT = 1 << 10
STATUS_MOS_OPEN = 1 << 9
STATUS_STALL = 1 << 8
STATUS_CAP_OVER_TEMP = 1 << 6
STATUS_MOS_OVER_TEMP = 1 << 5
STATUS_OVER_CURRENT = 1 << 4
STATUS_UNDER_VOLTAGE = 1 << 2
STATUS_OVER_VOLTAGE = 1 << 0

#: 功率级/通信故障位；不含油门源、方向、定位完成、油门未归零与油门丢失
FAULT_MASK = (STATUS_COMM_ERROR | STATUS_AMP_FAULT | STATUS_MOTOR_OPEN | STATUS_MOS_SHORT |
              STATUS_MOS_OPEN | STATUS_STALL | STATUS_CAP_OVER_TEMP | STATUS_MOS_OVER_TEMP |
              STATUS_OVER_CURRENT | STATUS_UNDER_VOLTAGE | STATUS_OVER_VOLTAGE)

FAULT_NAMES = [
    (STATUS_COMM_ERROR, "通信故障"), (STATUS_AMP_FAULT, "电流采样故障"),
    (STATUS_MOTOR_OPEN, "电机断线"), (STATUS_MOS_SHORT, "MOS 短路"),
    (STATUS_MOS_OPEN, "MOS 开路"), (STATUS_STALL, "堵转"),
    (STATUS_CAP_OVER_TEMP, "电容过温"), (STATUS_MOS_OVER_TEMP, "MOS 过温"),
    (STATUS_OVER_CURRENT, "过流"), (STATUS_UNDER_VOLTAGE, "欠压"),
    (STATUS_OVER_VOLTAGE, "过压"),
]

#: 遥测卡死判据：帧间隔小于该值视为异常高速率（对应 >500fps），连续命中即成帧
FAST_FRAME_US = 2000
FAST_STREAK_LIMIT = 50


# --------------------------------------------------------------------------
# 帧编解码
# --------------------------------------------------------------------------

def message_id(priority: int, message_type: int, source_node: int) -> int:
    """广播帧 ID：优先级 5bit | 帧类型 16bit | 源节点 8bit。"""
    return (priority << 24) | (message_type << 8) | (source_node & 0xFF)


def tail_byte(transfer_id: int = 0) -> int:
    """单帧尾字节：start=1 end=1 toggle=0。"""
    return 0xC0 | (transfer_id & 0x1F)


def pack_throttle(channels) -> bytes:
    """四通道 14bit 油门打包成 7 字节：每通道低 8 位在前、高 6 位在后，整体 MSB-first。"""
    bits = []
    for value in channels:
        raw = int(value) & THROTTLE_MAX
        low, high = raw & 0xFF, (raw >> 8) & 0x3F
        bits.extend((low >> shift) & 1 for shift in range(7, -1, -1))
        bits.extend((high >> shift) & 1 for shift in range(5, -1, -1))
    out = bytearray(7)
    for index, bit in enumerate(bits):
        if bit:
            out[index // 8] |= 0x80 >> (index % 8)
    return bytes(out)


def unpack_throttle(payload: bytes):
    """7 字节还原成四个 14bit 油门值。"""
    bits = []
    for byte in payload[:7]:
        bits.extend((byte >> shift) & 1 for shift in range(7, -1, -1))
    channels, cursor = [], 0
    for _ in range(CHANNEL_COUNT):
        low = 0
        for _ in range(8):
            low = (low << 1) | bits[cursor]
            cursor += 1
        high = 0
        for _ in range(6):
            high = (high << 1) | bits[cursor]
            cursor += 1
        channels.append((high << 8) | low)
    return channels


def encode_raw_command(channels, source_node: int = CONTROLLER_NODE) -> Frame:
    """构造 RawCommand 广播帧：7 字节油门 + 尾字节。"""
    payload = pack_throttle(channels) + bytes([tail_byte(0)])
    return Frame(message_id(PRIO_HIGHEST, MSG_RAW_COMMAND, source_node), payload, extended=True)


def encode_ready_control(enable: bool, source_node: int = CONTROLLER_NODE) -> Frame:
    """构造 Ready 控制广播帧。**本工具不会自动发它**，仅供人工授权场景复用。"""
    payload = bytes([READY_ENABLE if enable else READY_DISABLE, tail_byte(0)])
    return Frame(message_id(PRIO_HIGHEST, MSG_THR_READY_CONTROL, source_node), payload, extended=True)


def encode_get_esc_id(source_node: int = CONTROLLER_NODE) -> Frame:
    """构造 GET_ESC_ID 识别帧（只读识别用）。"""
    return Frame(message_id(PRIO_HIGHEST, MSG_GET_ESC_ID, source_node), bytes([tail_byte(0)]),
                 extended=True)


def decode_status_1(payload: bytes):
    """MSG1：转速 / PWM / 状态位（手册 4.4.5 P15）。"""
    if len(payload) < 6:
        return None
    rpm = payload[0] | (payload[1] << 8)
    pwm = payload[2] | (payload[3] << 8)
    status = payload[4] | (payload[5] << 8)
    return {"frame": 1, "rpm": rpm, "pwm": pwm, "status": status,
            "faults": [name for bit, name in FAULT_NAMES if status & bit],
            "raw": payload}


def decode_status_2(payload: bytes):
    """MSG2：电压 0.1V / 电流 0.1A / 温度 ℃。"""
    if len(payload) < 5:
        return None
    voltage = payload[0] | (payload[1] << 8)
    current = payload[2] | (payload[3] << 8)
    return {"frame": 2, "voltage_v": voltage / 10.0, "current_a": current / 10.0,
            "temperature_c": payload[4], "raw": payload}


def decode_status_3(payload: bytes):
    """MSG3：MOS / 电容 / 电机三处温度 ℃。"""
    if len(payload) < 3:
        return None
    return {"frame": 3, "mos_c": payload[0], "capacitor_c": payload[1],
            "motor_c": payload[2], "raw": payload}


DECODERS = {MSG_STATUS_1: decode_status_1, MSG_STATUS_2: decode_status_2,
            MSG_STATUS_3: decode_status_3}


def recv_or_error(bus, timeout):
    """收一帧；接口掉线等传输错误转成 (None, 错误文本)，不让异常穿到主流程。"""
    try:
        return bus.recv(timeout), None
    except CanBusError as exc:
        return None, str(exc)


def split_message_id(can_id: int):
    """拆 29bit 广播帧 ID，返回 (优先级, 帧类型, 源节点)；不是本协议形状时返回 None。"""
    priority = (can_id >> 24) & 0x1F
    message_type = (can_id >> 8) & 0xFFFF
    source = can_id & 0xFF
    if priority > 0x1F:
        return None
    return priority, message_type, source


# --------------------------------------------------------------------------
# 配置与环境读取（全部只读）
# --------------------------------------------------------------------------

DEVICE_JSON_CANDIDATES = [
    "/etc/km3/device.json",
    "/opt/km3/current/device.json",
    os.path.join(_REPO, "device", "config", "device.json"),
]


def load_device_json():
    """读 device.json，返回 (内容, 路径)；都不存在时抛 FileNotFoundError。"""
    for path in DEVICE_JSON_CANDIDATES:
        if os.path.isfile(path):
            with open(path, "r", encoding="utf-8") as handle:
                return json.load(handle), path
    raise FileNotFoundError("找不到 device.json（试过 %s）" % ", ".join(DEVICE_JSON_CANDIDATES))


def find_can_bus(config, logical=BUS_LOGICAL):
    """按逻辑名取总线条目，返回 dict 或 None。"""
    for entry in (config.get("bus") or {}).get("can") or []:
        if entry.get("logical") == logical:
            return entry
    return None


def link_details(iface: str):
    """只读取链路状态。**只调用 `ip -details link show`，绝不 `ip link set`。**"""
    try:
        proc = subprocess.run(["ip", "-details", "link", "show", iface],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True, timeout=10)
    except (OSError, subprocess.SubprocessError) as exc:
        return {"ok": False, "reason": "执行 ip 失败: %s" % exc, "raw": ""}
    if proc.returncode != 0:
        return {"ok": False, "reason": "接口 %s 不存在或不可读" % iface, "raw": proc.stderr}
    raw = proc.stdout
    info = {"ok": True, "raw": raw, "up": False, "state": "", "bitrate": None,
            "loopback": None, "fd": False}
    head = raw.splitlines()[0] if raw else ""
    info["up"] = bool(re.search(r"<[^>]*\bUP\b[^>]*>", head))
    found = re.search(r"state\s+(\S+)", raw)
    if found:
        info["state"] = found.group(1)
    found = re.search(r"\bbitrate\s+(\d+)", raw)
    if found:
        info["bitrate"] = int(found.group(1))
    found = re.search(r"\bloopback\s+(on|off)", raw)
    if found:
        info["loopback"] = found.group(1)
    else:
        # 另一套内核写法：回环是 ctrlmode 标志位，开启时打印 `can <LOOPBACK> state ...`，
        # 关闭时整组尖括号都不出现。
        mode = re.search(r"^\s*can\s+(?:<([^>]*)>\s+)?state", raw, re.M)
        if mode:
            info["loopback"] = "on" if "LOOPBACK" in (mode.group(1) or "").upper() else "off"
    info["fd"] = "dbitrate" in raw or "dtseg1" in raw
    return info


# --------------------------------------------------------------------------
# 输出
# --------------------------------------------------------------------------

class Out:
    """统一的缩进输出，便于人工看与 grep。"""

    @staticmethod
    def head(text):
        print("\n== %s" % text)

    @staticmethod
    def ok(text):
        print("  [OK]   %s" % text)

    @staticmethod
    def warn(text):
        print("  [注意] %s" % text)

    @staticmethod
    def bad(text):
        print("  [问题] %s" % text)

    @staticmethod
    def info(text):
        print("         %s" % text)


def need_root_commands(iface: str, bitrate: int, loopback: bool):
    """打印需要的 root 命令；工具自己绝不执行。"""
    Out.head("需要 root 执行的命令（本工具不会执行）")
    if loopback:
        print("  ip link set %s down" % iface)
        print("  ip link set %s type can bitrate %d loopback on" % (iface, bitrate))
        print("  ip link set %s up" % iface)
        Out.info("回环用完记得关：ip link set %s down && ip link set %s type can bitrate %d "
                 "loopback off && ip link set %s up" % (iface, iface, bitrate, iface))
    else:
        print("  ip link set %s down" % iface)
        print("  ip link set %s type can bitrate %d" % (iface, bitrate))
        print("  ip link set %s up" % iface)


# --------------------------------------------------------------------------
# --selftest：纯离线，不碰总线
# --------------------------------------------------------------------------

def cmd_selftest(_args) -> int:
    checks = failures = 0

    def check(condition, detail):
        nonlocal checks, failures
        checks += 1
        if not condition:
            failures += 1
            Out.bad(detail)

    Out.head("离线自检（不打开总线）")

    # 手册黄金向量：(1000,1000,1000,1000) -> E8 0F A0 3E 80 FA 03
    packed = pack_throttle([1000, 1000, 1000, 1000])
    check(packed == bytes([0xE8, 0x0F, 0xA0, 0x3E, 0x80, 0xFA, 0x03]),
          "黄金向量不符: %s" % packed.hex(" ").upper())
    check(unpack_throttle(packed) == [1000, 1000, 1000, 1000], "黄金向量反解不符")

    # 边界与回环
    for values in ([0, 0, 0, 0], [THROTTLE_MAX] * 4, [0, THROTTLE_MAX, 1, 2], [4095, 4096, 8191, 0]):
        check(unpack_throttle(pack_throttle(values)) == values, "往返失败: %s" % values)
    check(pack_throttle([THROTTLE_MAX + 100, 0, 0, 0]) == pack_throttle([99, 0, 0, 0]),
          "pack 未按 14bit 截断（量程校验在命令层做，不在打包层）")

    # 逐通道不串路：只动一路，其余三个通道的字节必须不变
    base = pack_throttle([0, 0, 0, 0])
    for index in range(CHANNEL_COUNT):
        values = [0, 0, 0, 0]
        values[index] = 1000
        moved = pack_throttle(values)
        check(any(a != b for a, b in zip(base, moved)), "通道 %d 改动没有体现在帧上" % (index + 1))
        check(unpack_throttle(moved)[index] == 1000, "通道 %d 回读不符" % (index + 1))

    # 帧 ID 与尾字节
    frame = encode_raw_command([0, 0, 0, 0])
    check(frame.extended, "RawCommand 必须是 29bit 扩展帧")
    check(frame.arbitration_id == message_id(PRIO_HIGHEST, MSG_RAW_COMMAND, CONTROLLER_NODE),
          "RawCommand 帧 ID 不符: 0x%X" % frame.arbitration_id)
    check(len(frame.data) == 8, "RawCommand 应为 8 字节，实际 %d" % len(frame.data))
    check(frame.data[7] == 0xC0, "尾字节不符: 0x%02X" % frame.data[7])
    decoded = split_message_id(frame.arbitration_id)
    check(decoded == (PRIO_HIGHEST, MSG_RAW_COMMAND, CONTROLLER_NODE), "帧 ID 拆分不符: %s" % (decoded,))

    ready_on = encode_ready_control(True)
    ready_off = encode_ready_control(False)
    check(ready_on.data[0] == READY_ENABLE and ready_off.data[0] == READY_DISABLE,
          "Ready 控制字节不符")
    check(ready_on.arbitration_id == ready_off.arbitration_id, "Ready 使能/禁用必须是同一帧 ID")

    identify = encode_get_esc_id()
    check(identify.arbitration_id == message_id(PRIO_HIGHEST, MSG_GET_ESC_ID, CONTROLLER_NODE),
          "GET_ESC_ID 帧 ID 不符")

    # 上报帧解码
    status = decode_status_1(bytes([0xE8, 0x03, 0xD0, 0x07, 0x00, 0x20] + [0, 0]))
    check(status["rpm"] == 1000 and status["pwm"] == 2000, "MSG1 解码不符: %s" % status)
    check(bool(status["status"] & STATUS_COMM_ERROR), "MSG1 状态位 bit13 未识别")
    check("通信故障" in status["faults"], "故障名未命中")
    check(not (status["status"] & STATUS_SOURCE_PWM), "bit15 被误当故障")

    # bit15 是「油门源为 PWM」，明确不属于故障位；用它验证不误判
    benign = decode_status_1(bytes([0, 0, 0, 0, 0x00, 0x80]))
    check(benign["faults"] == [], "无故障状态位被误判: %s" % benign["faults"])
    check(bool(benign["status"] & STATUS_SOURCE_PWM), "bit15 未解码")

    status2 = decode_status_2(bytes([0x78, 0x1E, 0x32, 0x00, 45] + [0]))
    check(abs(status2["voltage_v"] - 780.0) < 1e-6 and abs(status2["current_a"] - 5.0) < 1e-6,
          "MSG2 解码不符: %s" % status2)
    check(status2["temperature_c"] == 45, "MSG2 温度不符")

    status3 = decode_status_3(bytes([50, 55, 60]))
    check((status3["mos_c"], status3["capacitor_c"], status3["motor_c"]) == (50, 55, 60),
          "MSG3 解码不符")

    # 短帧必须被拒绝而不是读越界
    check(decode_status_1(b"\x01\x02") is None, "MSG1 短帧未被拒绝")
    check(decode_status_2(b"\x01") is None, "MSG2 短帧未被拒绝")
    check(decode_status_3(b"") is None, "MSG3 空帧未被拒绝")

    print()
    if failures:
        print("%d check(s), %d failure(s)" % (checks, failures))
        return 1
    print("%d check(s), 0 failure(s)" % checks)
    return 0


# --------------------------------------------------------------------------
# --init：只读识别（不写文件）
# --------------------------------------------------------------------------

def cmd_init(args) -> int:
    Out.head("读取配置")
    try:
        config, config_path = load_device_json()
    except (FileNotFoundError, ValueError) as exc:
        Out.bad(str(exc))
        return 2
    Out.ok("device.json: %s" % config_path)

    entry = find_can_bus(config, args.bus)
    if entry is None:
        Out.bad("device.json 的 bus.can 里没有逻辑名 %s" % args.bus)
        Out.info("这是配置缺口，不是本工具的问题；需要 T00 在 device.json 里补该条目")
        return 2

    iface = (entry.get("iface") or "").strip()
    bitrate = entry.get("bitrate")
    protocol = entry.get("protocol") or "raw"
    Out.info("逻辑名 %s -> 接口 %s / bitrate %s / protocol %s"
             % (args.bus, iface or "(空)", bitrate, protocol))
    if not iface:
        Out.bad("iface 为空，设备尚未置备")
        return 2

    problems = 0
    if isinstance(bitrate, int) and bitrate != BUS_BITRATE:
        problems += 1
    if protocol not in ("raw", "classic"):
        Out.bad("protocol=%s，本型号是经典 CAN 自定义协议，不是 CANopen" % protocol)
        problems += 1

    Out.head("链路现状（只读）")
    details = link_details(iface)
    if not details["ok"]:
        Out.bad(details["reason"])
        Out.info("接口不存在通常意味着驱动没加载或设备树没配对，属系统层问题")
        return 2
    Out.info("UP=%s  state=%s  bitrate=%s  loopback=%s  FD能力=%s"
             % (details["up"], details["state"] or "(未知)", details["bitrate"],
                details["loopback"] or "(未知)", details["fd"]))
    if details["bitrate"] not in (None, BUS_BITRATE):
        Out.bad("接口已设 bitrate=%d，与要求的 %d 不符" % (details["bitrate"], BUS_BITRATE))
        problems += 1
    if not details["up"]:
        Out.warn("接口当前未 UP，任何收发都会失败")
        problems += 1

    Out.head("速率归属（本工具不写任何配置）")
    Out.info("链路置位：km3-can.service -> setup_can.py，按 device.json 的 bus.can[].bitrate 配")
    Out.info("本型号要求 %d；device.json 现值 %s" % (BUS_BITRATE, bitrate))
    if isinstance(bitrate, int) and bitrate == BUS_BITRATE:
        Out.ok("device.json 的速率与本型号一致，整机自启即可配成 %d" % BUS_BITRATE)
    else:
        Out.warn("整机自启会把接口配成 device.json 的值，需在 device.json 里改成 %d" % BUS_BITRATE)
        Out.info("临时手工置位见下面命令行；本次单机测试用完记得改回或改配置")

    if problems:
        need_root_commands(iface, BUS_BITRATE, loopback=False)

    if args.probe:
        Out.head("只读识别（发 GET_ESC_ID，等 MSG1）")
        if not details["up"]:
            Out.warn("接口未 UP，跳过识别")
        else:
            rc = probe_escs(iface, args.seconds)
            if rc != 0:
                problems += 1

    print()
    if problems:
        print("未就绪：%d 项需要处理（见上）" % problems)
        return 1
    print("就绪：配置与链路参数均符合本型号要求")
    return 0


def probe_escs(iface: str, seconds: float) -> int:
    """发识别帧并等上报，返回 0 表示收到至少一个节点的 MSG1。"""
    try:
        bus = CanBus(iface, loopback=True, receive_own_messages=False, timeout_default=0.2).open()
    except (CanBusError, InterfaceError) as exc:
        Out.bad("打开 %s 失败: %s" % (iface, exc))
        return 1
    seen = {}
    try:
        bus.send(encode_get_esc_id())
        deadline = time.monotonic() + max(seconds, 0.5)
        while time.monotonic() < deadline:
            frame, error = recv_or_error(bus, 0.2)
            if error:
                Out.bad("接收失败: %s" % error)
                return 1
            if frame is None or not frame.extended:
                continue
            split = split_message_id(frame.arbitration_id)
            if split is None or split[1] not in DECODERS:
                continue
            node = split[2]
            seen.setdefault(node, 0)
            seen[node] += 1
    finally:
        bus.close()

    if not seen:
        Out.warn("没有收到任何上报帧")
        Out.info("可能原因：ESC 未上电 / 未使能 / 总线未置位 / 通道或节点号不符。"
                 "本工具不区分这几种情况，也不猜")
        return 1
    for node in sorted(seen):
        Out.ok("节点 0x%02X 上报 %d 帧" % (node, seen[node]))
    Out.info("左右映射仍须现场核验：本工具只报告节点号，不假定谁是左谁是右")
    return 0


# --------------------------------------------------------------------------
# --test：控制器/套接字回环自检
# --------------------------------------------------------------------------

def cmd_test(args) -> int:
    Out.head("回环自检前置")
    try:
        config, config_path = load_device_json()
    except (FileNotFoundError, ValueError) as exc:
        Out.bad(str(exc))
        return 2
    entry = find_can_bus(config, args.bus)
    if entry is None or not (entry.get("iface") or "").strip():
        Out.bad("device.json 里没有 %s 的 iface" % args.bus)
        return 2
    iface = entry["iface"].strip()
    Out.ok("接口取自 %s" % config_path)

    details = link_details(iface)
    if not details["ok"]:
        Out.bad(details["reason"])
        return 2
    if not details["up"]:
        Out.bad("接口未 UP，无法收发")
        need_root_commands(iface, BUS_BITRATE, loopback=False)
        return 2
    Out.info("UP=True  bitrate=%s  loopback=%s  FD能力=%s"
             % (details["bitrate"], details["loopback"] or "(未知)", details["fd"]))
    if details["loopback"] != "on":
        Out.bad("控制器回环未开启，本命令拒绝执行")
        Out.info("本命令要发非零油门载荷（含四通道上限），回环关闭时这些帧会真的上总线，")
        Out.info("接到电调上就等于给油。要验证组帧与收发，请先把控制器置于回环模式。")
        need_root_commands(iface, BUS_BITRATE, loopback=True)
        return 2
    Out.ok("控制器回环已开启：帧在控制器内部环回，不出总线")

    Out.head("发送并回读")
    try:
        bus = CanBus(iface, loopback=True, receive_own_messages=True, timeout_default=0.5).open()
    except (CanBusError, InterfaceError) as exc:
        Out.bad("打开 %s 失败: %s" % (iface, exc))
        return 2

    checks = failures = 0

    def check(condition, detail):
        nonlocal checks, failures
        checks += 1
        if not condition:
            failures += 1
            Out.bad(detail)

    try:
        cases = [
            ("四通道零油门", [0, 0, 0, 0]),
            ("仅 CH1=1000", [1000, 0, 0, 0]),
            ("仅 CH2=1000", [0, 1000, 0, 0]),
            ("四通道上限", [THROTTLE_MAX] * 4),
        ]
        for name, values in cases:
            sent = encode_raw_command(values)
            try:
                bus.send(sent)
            except (CanBusError, InterfaceError) as exc:
                check(False, "%s 发送失败: %s" % (name, exc))
                continue
            found = None
            deadline = time.monotonic() + args.seconds
            while time.monotonic() < deadline:
                frame, error = recv_or_error(bus, 0.3)
                if error:
                    check(False, "%s 接收失败: %s" % (name, error))
                    break
                if frame is None:
                    continue
                if frame.arbitration_id == sent.arbitration_id and frame.data == sent.data:
                    found = frame
                    break
            check(found is not None, "%s 未收到回读帧" % name)
            if found is not None:
                check(unpack_throttle(found.data[:7]) == values,
                      "%s 回读载荷不符: %s" % (name, found.data.hex(" ").upper()))
                check(found.extended, "%s 回读丢掉了扩展帧标志" % name)
    finally:
        bus.close()

    print()
    if failures:
        print("%d check(s), %d failure(s)" % (checks, failures))
        Out.info("回读失败先查接线/终端电阻/接口状态，再查帧格式；本自检不覆盖电气层与 ESC 行为")
        return 1
    print("%d check(s), 0 failure(s)" % checks)
    Out.info("已证明：组帧、套接字收发、接口状态可用。这不等于 ESC 收到，也不等于风扇会转")
    return 0


# --------------------------------------------------------------------------
# --monitor：只读监视，不发送
# --------------------------------------------------------------------------

class NodeStats:
    """单个节点的上报统计与卡死判定。"""

    def __init__(self, node):
        self.node = node
        self.frames = 0
        self.malformed = 0
        self.last_us = None
        self.last_payload = None
        self.fast_streak = 0
        self.frozen = False
        self.frozen_frames = 0
        self.intervals = []
        self.latest = {}

    def feed(self, message_type, payload, now_us):
        self.frames += 1
        interval = None
        if self.last_us is not None:
            interval = now_us - self.last_us
            if 0 < interval < FAST_FRAME_US:
                self.fast_streak += 1
            else:
                self.fast_streak = 0
                self.frozen = False if self.frozen and interval >= FAST_FRAME_US else self.frozen
            if len(self.intervals) < 4096:
                self.intervals.append(interval)
        same = payload == self.last_payload
        if (not self.frozen and self.fast_streak >= FAST_STREAK_LIMIT and same
                and message_type == MSG_STATUS_1):
            self.frozen = True
        if self.frozen:
            self.frozen_frames += 1
            self.last_us = now_us
            return
        self.last_us = now_us
        self.last_payload = payload
        decoded = DECODERS[message_type](payload)
        if decoded is None:
            self.malformed += 1
        else:
            self.latest = decoded

    def summary(self, mark):
        rate = 0.0
        if self.intervals:
            mean = sum(self.intervals) / float(len(self.intervals))
            rate = 1000.0 / mean if mean > 0 else 0.0
        line = "%s 节点 0x%02X  帧 %d  非法 %d  平均 %.1f fps" % (
            mark, self.node, self.frames, self.malformed, rate)
        if self.latest.get("frame") == 1:
            line += "  rpm=%d pwm=%d" % (self.latest["rpm"], self.latest["pwm"])
        if self.latest.get("frame") == 2:
            line += "  %.1fV %.1fA %d℃" % (self.latest["voltage_v"], self.latest["current_a"],
                                           self.latest["temperature_c"])
        if self.latest.get("faults"):
            line += "  故障=" + "/".join(self.latest["faults"])
        if self.frozen:
            line += "  [遥测卡死 已丢弃 %d 帧]" % self.frozen_frames
        return line


def cmd_monitor(args) -> int:
    Out.head("只读监视（本工具不发送任何帧）")
    try:
        config, config_path = load_device_json()
    except (FileNotFoundError, ValueError) as exc:
        Out.bad(str(exc))
        return 2
    entry = find_can_bus(config, args.bus)
    if entry is None or not (entry.get("iface") or "").strip():
        Out.bad("device.json 里没有 %s 的 iface" % args.bus)
        return 2
    iface = entry["iface"].strip()
    Out.ok("接口取自 %s" % config_path)
    details = link_details(iface)
    if not details["ok"]:
        Out.bad(details["reason"])
        return 2
    if not details["up"]:
        Out.bad("接口未 UP，收不到任何帧")
        need_root_commands(iface, BUS_BITRATE, loopback=False)
        return 2
    Out.info("只看不改：不置链路、不发帧、不下发油门")
    Out.info("按 Ctrl+C 结束；结束时会打印汇总")

    try:
        bus = CanBus(iface, loopback=False, receive_own_messages=False, timeout_default=0.2).open()
    except (CanBusError, InterfaceError) as exc:
        Out.bad("打开 %s 失败: %s" % (iface, exc))
        Out.info("接口 DOWN 时无法收帧；先按 --init 打印的命令置位")
        return 2

    stats = {}
    foreign = 0
    start = time.monotonic()
    deadline = start + args.seconds if args.seconds else None
    try:
        while deadline is None or time.monotonic() < deadline:
            frame, error = recv_or_error(bus, 0.2)
            if error:
                Out.bad("接收失败: %s" % error)
                return 2
            if frame is None:
                continue
            if not frame.extended or len(frame.data) < 2:
                foreign += 1
                continue
            split = split_message_id(frame.arbitration_id)
            if split is None or split[1] not in DECODERS:
                foreign += 1
                continue
            node = split[2]
            stats.setdefault(node, NodeStats(node)).feed(split[1], frame.data,
                                                        int(time.monotonic() * 1000000))
    except KeyboardInterrupt:
        Out.info("收到中断，提前结束")
    finally:
        bus.close()

    elapsed = max(time.monotonic() - start, 1e-6)
    Out.head("汇总（%.1f 秒，非本协议帧 %d 个）" % (elapsed, foreign))
    if not stats:
        Out.warn("没有收到任何上报帧")
        Out.info("ESC 未上电 / 未使能 / 接口未置位 都会是这种表现，本工具不猜")
        return 1
    for node in sorted(stats):
        print("  " + stats[node].summary(""))


    frozen = [node for node in stats if stats[node].frozen]
    if frozen:
        Out.bad("节点 %s 遥测卡死在恒定载荷上" % ", ".join("0x%02X" % n for n in frozen))
        Out.info("现场已知故障：ESC 固件卡死后以极高帧率重发恒定帧，会把总线灌饱和。"
                 "先用 Set Freq 降上报频率再排查，不要盲目调超时阈值")
        return 1
    return 0


# --------------------------------------------------------------------------
# 动作类命令：--enable / --disable / --throttle（必须显式 --apply 才发）
# --------------------------------------------------------------------------

#: 手动测试默认的油门上限（协议原始值，14bit 满量程 8191；1638 约为满量程 20%），要更高必须显式 --limit
DEFAULT_LIMIT_RAW = 1638
#: 手动保持时的重发周期，50Hz。只够短时点动；要持续稳定转动须按手册 2.5ms/400Hz（用 C++ 台架）
HOLD_PERIOD_S = 0.02
#: 使能后持续零油门的重发周期：5ms（200Hz）。零油门丢帧本身无危害，但周期太稀会让
#: ESC 记"油门丢失"状态，待机态不确定，所以比 HOLD_PERIOD_S 密
ZERO_KEEP_PERIOD_S = 0.005


def resolve_iface(args):
    """取接口名并确认可用；返回 (iface, None) 或 (None, 退出码)。"""
    try:
        config, config_path = load_device_json()
    except (FileNotFoundError, ValueError) as exc:
        Out.bad(str(exc))
        return None, 2
    entry = find_can_bus(config, args.bus)
    if entry is None or not (entry.get("iface") or "").strip():
        Out.bad("device.json 里没有 %s 的 iface" % args.bus)
        return None, 2
    iface = entry["iface"].strip()
    details = link_details(iface)
    if not details["ok"]:
        Out.bad(details["reason"])
        return None, 2
    if not details["up"]:
        Out.bad("接口未 UP，发不出去")
        need_root_commands(iface, BUS_BITRATE, loopback=False)
        Out.info("上电自启时这一步由 km3-can.service 调 setup_can.py 完成，不需要手工做")
        return None, 2
    if details["bitrate"] not in (None, BUS_BITRATE):
        Out.bad("接口 bitrate=%s，本型号要求 %d；速率不对时电调收不到" % (details["bitrate"], BUS_BITRATE))
        return None, 2
    Out.ok("接口 %s 取自 %s（UP，bitrate=%s）" % (iface, config_path, details["bitrate"]))
    return iface, None


def print_frame(frame, note=""):
    """把要发的帧原样打印，便于留记录与复算。"""
    print("         帧 ID 0x%08X  扩展=%s  DLC=%d  数据 %s%s"
          % (frame.arbitration_id, frame.extended, len(frame.data),
             frame.data.hex(" ").upper(), ("  " + note) if note else ""))


def motion_gate(args, action):
    """动作类命令的统一闸门：没 --apply 就只打印不发送。"""
    if getattr(args, "apply", False):
        return True
    Out.warn("%s 属于动作指令，本次未加 --apply，**只打印不发送**" % action)
    Out.info("确认接线、方向与安全条件后，在命令末尾加 --apply 才会真的发出去")
    return False


def open_bus(args):
    iface, code = resolve_iface(args)
    if iface is None:
        return None, code
    try:
        return CanBus(iface, loopback=True, receive_own_messages=False,
                      timeout_default=0.3).open(), None
    except (CanBusError, InterfaceError) as exc:
        Out.bad("打开 %s 失败: %s" % (iface, exc))
        return None, 2


def send_and_report(bus, frame, note=""):
    """发一帧；失败不抛，返回是否成功。"""
    try:
        bus.send(frame)
    except (CanBusError, InterfaceError) as exc:
        Out.bad("发送失败: %s" % exc)
        return False
    print_frame(frame, note)
    return True


def cmd_enable(args, enable: bool) -> int:
    Out.head("Ready 控制：%s" % ("使能 0xAA" if enable else "禁用 0x55"))
    frame = encode_ready_control(enable)
    print_frame(frame)
    Out.info("这是**广播帧**：总线上两台电调会同时%s，没有单台选项" % ("使能" if enable else "失能"))
    if not enable:
        Out.info("禁用后电调不再响应油门；已经转着的风机会自行回零")
    if not motion_gate(args, "使能/禁用"):
        return 1

    bus, code = open_bus(args)
    if bus is None:
        return code
    zero = encode_raw_command([0] * CHANNEL_COUNT)
    try:
        # 先零后使能、先零后失能：Ready 生效那一刻油门必须是 0，ESC 不会沿用上一帧的
        # 残留值。使能后再补几帧，把待机态钉成确定的零。
        Out.head("先发零油门，把门控切换前后都钉在零")
        for index in range(3):
            if not send_and_report(bus, zero, "零油门 %d/3" % (index + 1)):
                return 1
        if not send_and_report(bus, frame, "Ready"):
            return 1
        Out.ok("已发送 1 帧 Ready（前面已有 3 帧零油门）")
        if not enable:
            return 0
        # 使能后不能"补几帧就走"：ESC 要求周期性油门帧，停发会被判油门丢失、退出待机。
        # 这里持续发零油门，直到人按 Ctrl-C 或 --enable-hold 到期；只发零，不发非零值。
        hold = float(getattr(args, "enable_hold", 0.0))
        deadline = 0.0 if hold <= 0 else time.monotonic() + hold
        Out.head("持续零油门保持%s" % ("（Ctrl-C 结束）" if deadline == 0.0 else "%.1f 秒" % hold))
        Out.info("周期 %.0f ms（%.0f Hz）；只发零油门，任何情况下都不会自己给油"
                 % (ZERO_KEEP_PERIOD_S * 1000, 1.0 / ZERO_KEEP_PERIOD_S))
        keep, window, last_report = 0, 0, time.monotonic()
        try:
            while deadline == 0.0 or time.monotonic() < deadline:
                bus.send(zero)
                keep += 1
                window += 1
                now = time.monotonic()
                if now - last_report >= 1.0:
                    Out.ok("零油门保持中：累计 %d 帧，近 1 秒 %.0f 帧"
                           % (keep, window / (now - last_report)))
                    window, last_report = 0, now
                time.sleep(ZERO_KEEP_PERIOD_S)
        except KeyboardInterrupt:
            Out.warn("收到中断，停止保持")
        for _ in range(3):
            bus.send(zero)
        Out.ok("结束前补发 3 帧零油门，电调停确定的零位")
    except (CanBusError, InterfaceError) as exc:
        Out.bad("发送失败: %s" % exc)
        return 1
    finally:
        bus.close()
    Out.info("使能只改变门控状态，不会让风扇转；转速要靠 --throttle 发")
    return 0


def cmd_throttle(args) -> int:
    """按协议原始油门值下发并保持，收尾强制归零。"""
    raw = int(args.throttle)
    limit = int(args.limit)
    if raw < 0:
        Out.bad("油门不能为负：协议不支持负油门（手册 P19 说明 2）")
        return 1
    if raw > THROTTLE_MAX:
        Out.bad("油门 %d 超出 14bit 量程 0..%d" % (raw, THROTTLE_MAX))
        return 1
    if raw > limit:
        Out.bad("本次上限是 raw %d，请求 raw %d 被拒绝" % (limit, raw))
        Out.info("确需更高时显式加 --limit %d，并先确认机械与人员安全" % raw)
        return 1

    channels = [0, 0, 0, 0]
    targets = {"both": (0, 1), "ch1": (0,), "ch2": (1,), "ch3": (2,), "ch4": (3,)}[args.channel]
    for index in targets:
        channels[index] = raw

    Out.head("下发油门 raw %d（约满量程 %.1f%%）到 %s，保持 %.1f 秒"
             % (raw, raw * 100.0 / THROTTLE_MAX, args.channel, args.hold))
    frame = encode_raw_command(channels)
    print_frame(frame)
    Out.info("重发周期 %.0f ms（%.0f Hz）。单发一帧电调会判油门丢失自动回零，所以必须保持重发"
             % (HOLD_PERIOD_S * 1000, 1.0 / HOLD_PERIOD_S))
    if not motion_gate(args, "下发油门"):
        return 1

    bus, code = open_bus(args)
    if bus is None:
        return code
    sent = 0
    zeroed = 0
    try:
        deadline = time.monotonic() + max(args.hold, 0.1)
        while time.monotonic() < deadline:
            if not send_and_report(bus, frame):
                return 1
            sent += 1
            time.sleep(HOLD_PERIOD_S)
        # 收尾必须回零：先连发三帧零油门，再确认
        Out.head("收尾归零")
        zero_frame = encode_raw_command([0, 0, 0, 0])
        for _ in range(3):
            if not send_and_report(bus, zero_frame):
                return 1
            zeroed += 1
            time.sleep(HOLD_PERIOD_S)
    except KeyboardInterrupt:
        Out.warn("收到中断，立即归零")
        try:
            for _ in range(3):
                bus.send(encode_raw_command([0, 0, 0, 0]))
                zeroed += 1
                time.sleep(HOLD_PERIOD_S)
        except (CanBusError, InterfaceError):
            pass
    finally:
        bus.close()

    Out.head("结果")
    Out.ok("油门帧 %d 帧，归零帧 %d 帧" % (sent, zeroed))
    Out.info("若风扇没转，先查：电调是否已 --enable、通道号是否对应、机械是否卡滞")
    return 0


# --------------------------------------------------------------------------
# 入口
# --------------------------------------------------------------------------

def build_parser():
    parser = argparse.ArgumentParser(
        prog="x6_plus.py",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        description="推进风扇（ESC）诊断工具。只读命令随时可用；动作命令必须显式 --apply。",
        epilog="""\
只读命令（不需要 --apply）
  --init       只读识别：device.json、链路现状、速率归属；不写任何文件
  --test       控制器回环自检；要求控制器 loopback on，否则拒发（含满油门用例）
  --monitor    只读监视上报帧，带帧率与遥测卡死判定
  --selftest   纯离线自检，不打开总线

动作命令（不加 --apply 只打印不发）
  --enable     发 Ready 0xAA 使能（广播，两台一起），随后**持续发零油门**保持待机态：
               默认一直保持到 Ctrl-C，--enable-hold N 表示只保持 N 秒
  --disable    发 Ready 0x55 失能（广播，两台一起）
  --throttle N 下发原始油门值 N（0..8191，非百分比）并保持 --hold 秒，结束时自动归零

退出码
  0 通过   1 失败/未加 --apply/有待处理项   2 环境或前置不满足

注意
  本工具从不执行 ip link set；链路置位归 km3-can.service 的 setup_can.py。
  动作命令的每一次发送都会把帧 ID 与 8 字节载荷打印出来，便于留记录与复算。
""")
    parser.add_argument("--bus", default=BUS_LOGICAL,
                        help="逻辑总线名，默认 " + BUS_LOGICAL
                             + "（对应 device.json 的 bus.can[].logical）")
    parser.add_argument("--seconds", type=float, default=2.0,
                        help="每步等待秒数（--monitor 时为总时长，0 表示不限），默认 2")
    parser.add_argument("--init", action="store_true", help="只读识别（不写文件）")
    parser.add_argument("--test", action="store_true", help="控制器回环自检（需 loopback on）")
    parser.add_argument("--monitor", action="store_true", help="只读监视")
    parser.add_argument("--selftest", action="store_true", help="离线自检（不打开总线）")
    parser.add_argument("--probe", action="store_true",
                        help="配合 --init：发 GET_ESC_ID 并等上报，用于确认节点在线")
    parser.add_argument("--enable", action="store_true", help="发 Ready 0xAA 使能（广播）")
    parser.add_argument("--disable", action="store_true", help="发 Ready 0x55 失能（广播）")
    parser.add_argument("--enable-hold", type=float, default=0.0, metavar="SEC",
                        help="配合 --enable：使能后持续零油门保持多久，0（默认）表示一直保持到 Ctrl-C")
    parser.add_argument("--throttle", type=int, metavar="RAW",
                        help="下发协议原始油门值 0.." + str(THROTTLE_MAX)
                             + "（14bit，不是百分比），需配合 --apply；结束时自动归零")
    parser.add_argument("--channel", default="both", choices=["both", "ch1", "ch2", "ch3", "ch4"],
                        help="油门作用的通道，默认 both（CH1+CH2 同值，两台一起）")
    parser.add_argument("--hold", type=float, default=2.0,
                        help="油门保持秒数，默认 2")
    parser.add_argument("--limit", type=int, default=DEFAULT_LIMIT_RAW, metavar="RAW",
                        help="本次油门原始值上限，默认 " + str(DEFAULT_LIMIT_RAW)
                             + "（约满量程五分之一）；要更高必须显式给定这个参数")
    parser.add_argument("--apply", action="store_true",
                        help="真正发送动作帧；不加只打印")
    return parser


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    motion = [name for name in ("enable", "disable") if getattr(args, name)]
    if args.throttle is not None:
        motion.append("throttle")
    readonly = [name for name in ("init", "test", "monitor", "selftest") if getattr(args, name)]

    if len(motion) + len(readonly) != 1:
        parser.print_help()
        if not motion and not readonly:
            sys.stderr.write("\n必须指定一个一级命令（见上面的清单）\n")
        else:
            sys.stderr.write("\n一次只能指定一个一级命令，收到: %s\n"
                             % ", ".join(readonly + motion))
        return 2

    if args.enable:
        return cmd_enable(args, True)
    if args.disable:
        return cmd_enable(args, False)
    if args.throttle is not None:
        return cmd_throttle(args)

    handlers = {"init": cmd_init, "test": cmd_test, "monitor": cmd_monitor,
                "selftest": cmd_selftest}
    return handlers[readonly[0]](args)


if __name__ == "__main__":
    sys.exit(main())
