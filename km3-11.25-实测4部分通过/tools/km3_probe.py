#!/usr/bin/env python3
"""KM3 路径 A 只读观测客户端：订阅 STATUS_REPORT 并打印目标能力与实测状态。

只做观测：不发送任何 COMMAND，不写设备状态。帧格式与 protobuf 字段按
device/proto/km3.proto 与 device/src/middleware/frame.cpp 实现。
"""
import json
import socket
import struct
import sys
import time
import uuid

# ---- 帧层：Length(4) | Type(2) | SeqNum(2) | CRC16(2) | Payload ----


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def encode_frame(ftype: int, seq: int, payload: bytes) -> bytes:
    total = 10 + len(payload)
    head = struct.pack(">IHH", total, ftype, seq)
    body = struct.pack(">H", ftype) + struct.pack(">H", seq) + payload
    return head + struct.pack(">H", crc16(body)) + payload


def read_exact(sock: socket.socket, size: int) -> bytes:
    buf = b""
    while len(buf) < size:
        chunk = sock.recv(size - len(buf))
        if not chunk:
            raise EOFError("连接关闭")
        buf += chunk
    return buf


def read_frame(sock: socket.socket):
    total = struct.unpack(">I", read_exact(sock, 4))[0]
    if total < 10 or total > 8 * 1024 * 1024:
        raise ValueError("长度非法")
    rest = read_exact(sock, total - 4)
    ftype, seq, wire_crc = struct.unpack(">HHH", rest[:6])
    payload = rest[6:]
    if crc16(rest[:4] + payload) != wire_crc:
        raise ValueError("CRC 不符")
    return ftype, seq, payload


# ---- protobuf 最小解析 ----


def varint(buf: bytes, pos: int):
    shift = 0
    value = 0
    while True:
        byte = buf[pos]
        pos += 1
        value |= (byte & 0x7F) << shift
        if not byte & 0x80:
            return value, pos
        shift += 7


def parse_fields(buf: bytes):
    """返回 {字段号: [(wire_type, 值)]}，值按 wire type 给出 int 或 bytes。"""
    out = {}
    pos = 0
    while pos < len(buf):
        key, pos = varint(buf, pos)
        field, wire = key >> 3, key & 7
        if wire == 0:
            value, pos = varint(buf, pos)
        elif wire == 2:
            size, pos = varint(buf, pos)
            value = buf[pos:pos + size]
            pos += size
        elif wire == 5:
            value = buf[pos:pos + 4]
            pos += 4
        elif wire == 1:
            value = buf[pos:pos + 8]
            pos += 8
        else:
            raise ValueError("不支持的 wire type %d" % wire)
        out.setdefault(field, []).append((wire, value))
    return out


def text(fields, number, default=""):
    item = fields.get(number)
    return item[-1][1].decode("utf-8", "replace") if item else default


def number(fields, number, default=0):
    item = fields.get(number)
    return item[-1][1] if item else default


def repeated_bytes(fields, number):
    return [v for _, v in fields.get(number, [])]


def string_map(raw: bytes):
    entry = parse_fields(raw)
    return text(entry, 1), text(entry, 2)


COMMAND_NAMES = {
    1: "climb.set_velocity", 2: "motion.stop", 3: "suspension.set_position",
    4: "thruster.set_output", 5: "lift.set_position", 6: "brush.set_enabled",
    7: "suction.set_enabled", 8: "airknife.set_enabled", 9: "estop",
    10: "config.update", 11: "estop.clear", 12: "relay.set_channel", 30: "device.reboot",
}


def describe_status(payload: bytes):
    msg = parse_fields(payload)
    status = parse_fields(msg[14][-1][1])
    caps = parse_fields(status[16][-1][1]) if 16 in status else {}
    report = {
        "device_id": text(status, 1),
        "firmware": text(status, 2),
        "boot_id": text(status, 11),
        "sample_seq": number(status, 12),
        "schema_version": number(status, 15),
        "validity": number(status, 18),
        "estop_latched": bool(number(status, 22)),
        "estop_state_known": bool(number(status, 23)),
        "estop_reasons": [v.decode() for v in repeated_bytes(status, 24)],
        "estop_clear_supported": bool(number(status, 25)),
        "estop_clear_blockers": [v.decode() for v in repeated_bytes(status, 26)],
        "protocol_version": text(caps, 1),
        "dictionary_version": number(caps, 2),
        "targets": [],
        "states": [],
    }
    for raw in repeated_bytes(caps, 3):
        cap = parse_fields(raw)
        report["targets"].append({
            "target_id": text(cap, 1),
            "kind": text(cap, 2),
            "commands": [COMMAND_NAMES.get(v, str(v)) for v in
                         [x for _, x in cap.get(3, [])]],
            "feedback": text(cap, 5),
            "available": bool(number(cap, 6)),
            "reason": text(cap, 7),
            "ranges": [dict(zip(("parameter", "min", "max", "unit"),
                                [text(parse_fields(r), i) for i in (1, 2, 3, 4)]))
                       for r in repeated_bytes(cap, 4)],
        })
    for raw in repeated_bytes(status, 17):
        state = parse_fields(raw)
        measured, target = {}, {}
        for entry in repeated_bytes(state, 11):
            k, v = string_map(entry)
            measured[k] = v
        for entry in repeated_bytes(state, 10):
            k, v = string_map(entry)
            target[k] = v
        report["states"].append({
            "target_id": text(state, 1),
            "validity": number(state, 6),
            "error_code": text(state, 8),
            "measured": measured,
            "target": target,
            "valid_fields": [v.decode() for v in repeated_bytes(state, 12)],
        })
    return report


def heartbeat_message(seq: int) -> bytes:
    hb = b""  # Heartbeat{sequence}: 0 时按 protobuf 默认省略
    if seq:
        hb = b"\x08" + encode_varint(seq)
    inner = b""
    inner += b"\x08\x01"                                   # type = HEARTBEAT
    inner += b"\x12" + encode_varint(36) + str(uuid.uuid4()).encode()   # id
    inner += b"\x18" + encode_varint(int(time.time() * 1_000_000))      # ts_us
    inner += b"\x20" + encode_varint(seq)                  # seq_num 必须与帧序号一致
    inner += b"\x52" + encode_varint(len(hb)) + hb          # payload: heartbeat(10)
    return inner


def encode_varint(value: int) -> bytes:
    out = b""
    while True:
        byte = value & 0x7F
        value >>= 7
        out += bytes([byte | (0x80 if value else 0)])
        if not value:
            return out


def main():
    host = sys.argv[1] if len(sys.argv) > 1 else "192.168.144.11"
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 8888
    want = int(sys.argv[3]) if len(sys.argv) > 3 else 2
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(5)
    # 绑定源地址：同机回连时源地址必须是白名单里的那个，否则设备直接断开。
    sock.bind((host, 0))
    sock.connect((host, port))
    seq = 0
    seen = 0
    last_hb = 0.0
    statuses = []
    while seen < want:
        now = time.time()
        if now - last_hb > 2.0:
            sock.sendall(encode_frame(0x0001, seq & 0xFFFF, heartbeat_message(seq)))
            seq += 1
            last_hb = now
        try:
            ftype, _, payload = read_frame(sock)
        except socket.timeout:
            continue
        if ftype == 0x0200:
            statuses.append(describe_status(payload))
            seen += 1
        elif ftype == 0xFFFF:
            print("设备返回错误帧")
            break
    sock.close()
    print(json.dumps(statuses[-1], ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
