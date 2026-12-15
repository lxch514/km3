"""Read-only TS5009 discovery, using the single-motor 0x9A request."""

import math
import socket
import struct
import time
from pathlib import Path


# Linux UAPI: struct can_frame, including len8_dlc, and struct can_filter.
_FRAME = struct.Struct('=IB2xB8s')
_FILTER = struct.Struct('=II')
_SFF_DATA_MASK = 0x80000000 | 0x40000000 | 0x7FF  # EFF, RTR, 11-bit identifier
_IFF_UP = 0x1
_IFF_ECHO = 1 << 18
_MAX_PROBE_TIMEOUT_S = 0.075
_REQUEST = bytes([0x9A]) + bytes(7)


def _read_link_flags(interface):
    return int((Path('/sys/class/net') / interface / 'flags').read_text(), 16)


def discover_ts5009(interface='can1', *, probe_timeout_s=_MAX_PROBE_TIMEOUT_S,
                    socket_factory=None, monotonic=None, link_flags=None):
    """Return responding node IDs in ascending order, or raise on transport failure.

    Use discover_ts5009_details to retain the exact status reply.
    """
    return list(discover_ts5009_details(
        interface, probe_timeout_s=probe_timeout_s, socket_factory=socket_factory,
        monotonic=monotonic, link_flags=link_flags,
    ))


def discover_ts5009_details(interface='can1', *, probe_timeout_s=_MAX_PROBE_TIMEOUT_S,
                            socket_factory=None, monotonic=None, link_flags=None) -> dict[int, bytes]:
    """Return each responding ID and its exact, independently received 8 bytes.

    Only V2.35 pp. 5–6 single-motor status reads are sent. A reply establishes
    presence only; its state and error bytes do not grant control authority.
    The injectable dependencies allow offline tests with no real SocketCAN socket.
    """
    if not interface or interface in ('.', '..') or '/' in interface or '\x00' in interface:
        raise ValueError('需要指定一个 SocketCAN 接口')
    if not math.isfinite(probe_timeout_s) or not 0 < probe_timeout_s <= _MAX_PROBE_TIMEOUT_S:
        raise ValueError('单节点扫描超时须大于 0 秒且不超过 0.075 秒')
    if not all(hasattr(socket, attr) for attr in (
        'AF_CAN', 'CAN_RAW', 'SOL_CAN_RAW', 'CAN_RAW_LOOPBACK',
        'CAN_RAW_RECV_OWN_MSGS', 'CAN_RAW_FILTER', 'MSG_CONFIRM', 'MSG_DONTROUTE',
    )):
        raise RuntimeError('TS5009 扫描需要支持发送确认的 Linux SocketCAN')

    open_socket = socket.socket if socket_factory is None else socket_factory
    clock = time.monotonic if monotonic is None else monotonic
    read_flags = _read_link_flags if link_flags is None else link_flags
    target = interface
    try:
        flags = read_flags(interface)
        if not flags & _IFF_UP:
            raise RuntimeError(f'{interface} 未处于 UP；请检查 CAN 接口状态后重新扫描')
        # Without IFF_ECHO the CAN core can synthesize MSG_CONFIRM on enqueue.
        if not flags & _IFF_ECHO:
            raise RuntimeError(
                f'{interface} 不支持驱动层发送确认（IFF_ECHO）；请检查 CAN 接口和驱动'
            )

        with open_socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW) as bus:
            bus.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_LOOPBACK, 1)
            bus.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_RECV_OWN_MSGS, 1)
            # Subscribe to nothing until the first target is selected.
            bus.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_FILTER, b'')
            bus.bind((interface,))
            found = {}
            for node_id in range(1, 33):
                can_id = 0x140 + node_id
                target = f'{interface} 0x{can_id:03X}'
                reply = _probe(bus, can_id, interface, clock, probe_timeout_s)
                if reply is not None:
                    found[node_id] = reply
            return found
    except (OSError, UnicodeError) as exc:
        raise RuntimeError(f'{target} 的 TS5009 扫描已中止；请检查 CAN 接口和总线：{exc}') from exc


def _probe(bus, can_id, interface, clock, timeout_s):
    bus.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_FILTER,
                   _FILTER.pack(can_id, _SFF_DATA_MASK))
    deadline = clock() + timeout_s
    bus.settimeout(timeout_s)
    if bus.send(_FRAME.pack(can_id, 8, 0, _REQUEST)) != _FRAME.size:
        raise RuntimeError(f'{interface} 0x{can_id:03X} 的 CAN 请求未完整发送；TS5009 扫描已中止')

    confirmed = False
    reply = None
    while (remaining := deadline - clock()) > 0:
        bus.settimeout(remaining)
        try:
            packet, _, flags, source = bus.recvmsg(_FRAME.size)
        except socket.timeout:
            break
        if clock() >= deadline:
            break
        if (len(packet) != _FRAME.size or source != (interface,)
                or flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC)):
            continue
        received_id, length, raw_dlc, data = _FRAME.unpack(packet)
        # Exact identifier equality excludes EFF, RTR and ERR flags.
        if received_id != can_id or length != 8 or raw_dlc not in (0, 8):
            continue
        if flags & socket.MSG_CONFIRM:
            confirmed |= data == _REQUEST
        elif not flags & socket.MSG_DONTROUTE:
            # Status1 has no fixed reserved fields beyond the opcode, but a
            # byte-for-byte request on the wire is ambiguous and is not a reply.
            if reply is None and data[0] == _REQUEST[0] and data != _REQUEST:
                reply = data
        # The remote reply and the driver's echo may be delivered in either order.
        if confirmed and reply is not None:
            return reply

    if not confirmed:
        raise RuntimeError(
            f'{interface} 0x{can_id:03X} 未收到 CAN 发送确认（MSG_CONFIRM），'
            'TS5009 扫描已中止；请检查接口状态、总线接线、终端电阻、波特率及对端是否上电'
        )
    return None
