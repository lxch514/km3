"""Choose native TS5009 rows from discovery and saved operator settings.

The scanner supplies read-only evidence. Setup records machine geometry and
range; neither source can substitute for the native motion and brake checks.
"""

from collections.abc import Mapping
from copy import deepcopy
import math

from .state import TS_GEOMETRY_FIELDS, validate_member


_MAX_ACTIVE_NODES = 4
_REQUEST = bytes((0x9A,)) + bytes(7)
_PROFILES = {
    0x00: 'pdf_00_10',
    0x10: 'pdf_00_10',
    0x20: 'firmware_20_30',
    0x30: 'firmware_20_30',
}
_PROFILE_SOURCES = {
    'pdf_00_10': 'V2.35 p6',
    'firmware_20_30': '现场固件差异补充-2026-11-17（用户提供的 20/30 状态映射）',
}
_SETUP_DEFAULTS = {
    'reduction_ratio': 36,
    'travel_mm_per_output_rev': 113.04,
    'direction': 1,
    'minimum': None,
    'maximum': None,
    'speed_mm_s': None,
}


def _exact_reply(data):
    return type(data) is bytes and len(data) == 8 and data[0] == 0x9A and data != _REQUEST


def _node_id(node):
    return type(node) is int and 1 <= node <= 32


def _valid_geometry(settings):
    if not all(name in settings for name in TS_GEOMETRY_FIELDS):
        return False
    try:
        validate_member(2, {name: settings[name] for name in TS_GEOMETRY_FIELDS})
    except (ValueError, OverflowError):
        return False
    return True


def _setup_value(settings, name, default):
    value = settings.get(name)
    if type(value) in (int, float):
        try:
            if math.isfinite(value):
                return value
        except OverflowError:
            pass
    return default


def _native_row(node, reply_hex, raw_status, profile, settings):
    observed = (f'can1 0x{0x140 + node:03X} 状态扫描：驱动确认发送后核验同 ID '
                f'非本地回环回复 [{reply_hex}]')
    return {
        'node_id': node,
        'reduction_ratio': settings['reduction_ratio'],
        'travel_mm_per_output_rev': settings['travel_mm_per_output_rev'],
        'direction': settings['direction'],
        'bench_min_mm': settings['minimum'],
        'bench_max_mm': settings['maximum'],
        # 19,440 motor dps is the existing TS5009-36 90 RPM output cap;
        # other ratios use the native bench default, without inferring a model.
        'jog_speed_dps': 19440 if settings['reduction_ratio'] == 36 else 3600,
        'response_policy': 'verified_same_id',
        'response_evidence': observed,
        'motor_state_profile': profile,
        'state_profile_evidence': (
            f'{observed}；DATA[6]=0x{raw_status:02X}，按 {_PROFILE_SOURCES[profile]} '
            '选用逐节点状态映射；未识别固件版本'
        ),
        'allow_identical_read_responses': True,
        'rx_origin_evidence': (
            f'{observed}；原生 SocketCanDevice(endpoint, false) 禁止本地发送回环'
        ),
        'brake_ack_contract_verified': True,
        'brake_ack_evidence': (
            'V2.35 p8/p9：8C 单电机请求一帧回复；须独占总线发起者，由原生会话串行发送，'
            'SocketCanDevice(endpoint, false) 禁止本地发送回环。原生独立采集 8C10，'
            '写操作另核验 ACK 及独立读回；状态扫描未检验实际写入或现场总线独占'
        ),
    }


def plan_ts_onboarding(config, found, saved):
    """Return (active native rows, pending metadata keyed by node ID).

    Explicit config wins for responding IDs. Legacy ID lists have no reply
    evidence and cannot activate automatically. Complete saved geometry and
    range plus a compatible new reply are required on each session start.
    """
    detailed = isinstance(found, Mapping)
    replies = {
        node: found[node] if detailed and _exact_reply(found[node]) else None
        for node in found if _node_id(node)
    }
    explicit = (config or {}).get('nodes', ())
    rows = [deepcopy(row) for row in explicit if row['node_id'] in replies]
    explicit_ids = {row['node_id'] for row in rows}
    pending = {}

    for node in sorted(replies.keys() - explicit_ids):
        reply = replies[node]
        raw_status = reply[6] if reply is not None else None
        reply_hex = reply.hex(' ').upper() if reply is not None else None
        profile = _PROFILES.get(raw_status)
        settings = (saved or {}).get(node, {})
        if not isinstance(settings, Mapping):
            settings = {}
        if reply is None:
            reason = 'missing_status'
        elif profile is None:
            reason = 'unsupported_status'
        elif len(rows) >= _MAX_ACTIVE_NODES:
            reason = 'capacity'
        elif not _valid_geometry(settings):
            reason = 'needs_setup'
        else:
            rows.append(_native_row(node, reply_hex, raw_status, profile, settings))
            continue
        pending[node] = {
            'node_id': node, 'can_id': 0x140 + node, 'raw_status': raw_status,
            'reply_hex': reply_hex, 'status_profile': profile, 'reason': reason,
            'configurable': reason == 'needs_setup',
            **{name: _setup_value(settings, name, default) for name, default in _SETUP_DEFAULTS.items()},
        }
    if len(rows) >= _MAX_ACTIVE_NODES:
        # A larger ID with already saved setup can consume the last slot.
        for details in pending.values():
            if details['reason'] == 'needs_setup':
                details.update(reason='capacity', configurable=False)
    return rows, pending
