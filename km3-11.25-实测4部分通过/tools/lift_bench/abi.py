"""版本化 ctypes 绑定；协议、单位换算和运动状态机全部在 C++。"""
from __future__ import annotations
import ctypes as C
import os
import json
import math
import os
from pathlib import Path
from .errors import error_text

ABI_VERSION = 2
DISCOVERY_ABI_VERSION = 1
DIAGNOSTICS_ABI_VERSION = 1
MOTION_ABI_VERSION = 1
ZERO_OPERATION_ABI_VERSION = 1
FAULT_STATUS_ABI_VERSION = 1
UINT32_MAX = (1 << 32) - 1
ENABLE, STOP, DISABLE, ZERO, RESET, REVIEW_ABS, REVIEW_REL, EXECUTE, CALIBRATE, MECHANICAL_ZERO, ACK, MOCK_FAULT, MOCK_DELAY, ENABLE_WITH_CAPTURE = range(1, 15)
MECHANICAL_ZERO_WITH_CAPTURE = 15


class Config(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "mock", "node_a", "joint_b", "device_type", "channel_a", "channel_b")] + [
        (n, C.c_double) for n in ("mm_per_rev", "min_mm", "max_mm", "min_deg", "max_deg", "kp", "kd", "max_speed_rad_s", "torque_limit_nm")
    ] + [("serial", C.c_char * 64), ("log_dir", C.c_char * 512), ("helper_path", C.c_char * 512), ("ownership_directory", C.c_char * 512)]


class Snapshot(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "online", "enabled", "moving", "fresh", "fault", "alarm", "busy", "review_ready")] + [
        ("error", C.c_int32)
    ] + [(n, C.c_uint64) for n in ("feedback_us", "commands_completed", "tx_count", "rx_count", "max_tx_gap_us")] + [
        (n, C.c_double) for n in ("position", "velocity", "review_target", "review_motor_units", "review_speed", "review_input_speed", "review_seconds")
    ] + [("serial", C.c_char * 64)]


class FaultStatus(C.Structure):
    """独立64字节缓存；603F是历史记录，active_alarm才表示当前设备报警。"""
    _fields_ = [(name, C.c_uint32) for name in (
        'size', 'abi_version', 'valid', 'fresh', 'device_fault', 'warning', 'active_alarm',
        'motion_blocked', 'transport_quarantined', 'statusword', 'error_register',
        'last_device_error', 'fault_bits')] + [('feedback_us', C.c_uint64)]


class Diagnostics(C.Structure):
    """Worker-published P65 diagnostics, independent of control ABI 2."""
    _fields_ = [(n, C.c_uint32) for n in (
        "size", "abi_version", "axis", "applicable", "special_reply_policy", "phase",
        "special_command", "special_phase", "capture_disable_phase", "observation_source",
        "special_observation_source", "pending_msgid", "special_observation_msgid", "disable_admitted"
    )] + [(n, C.c_uint64) for n in (
        "sample_seq", "feedback_mono_us", "tx_count", "unmatched_count", "matched_reply_count",
        "matched_reply_mono_us", "special_observation_count", "special_observation_mono_us"
    )]


class MotionState(C.Structure):
    """Cached observations and resource boundary; never a physical brake claim."""
    _fields_ = [(n, C.c_uint32) for n in (
        "size", "abi_version", "axis", "applicable", "trajectory_active",
        "feedback_motion", "stationary_observed", "feedback_near_zero",
        "stable_samples", "host_action_active", "disabled_exit_observed",
        "resource_release_eligible", "resources_closed", "resource_release_unknown"
    )] + [(n, C.c_uint64) for n in (
        "stable_since_us", "stable_last_us", "stable_window_us",
        "disabled_exit_mono_us", "disabled_exit_expires_us"
    )]


class ZeroOperation(C.Structure):
    """Retained operation receipt, independent of snapshots and special commands."""
    _fields_ = [(n, C.c_uint32) for n in (
        "size", "abi_version", "axis", "applicable", "active", "stage", "phase"
    )] + [("error", C.c_int32)] + [(n, C.c_uint32) for n in (
        "used_capture", "fd_admitted", "fd_phase", "fd_msgid", "ef_admitted",
        "ef_phase", "ef_msgid", "zero_readback_confirmed", "persistence_verified", "reserved"
    )] + [(n, C.c_uint64) for n in (
        "operation_seq", "started_us", "completed_us", "fd_mono_us", "ef_mono_us"
    )]


PROFILE_ABI_VERSION = NODE_ID_ABI_VERSION = TRAJECTORY_LIMIT_ABI_VERSION = 1
SET_PROFILE, CONFIGURE_NODE_ID = 18, 19


class ProfileConfig(C.Structure):
    _fields_ = [("size", C.c_uint32), ("abi_version", C.c_uint32),
                ("acceleration_mm_s2", C.c_double), ("deceleration_mm_s2", C.c_double),
                ("profile_type", C.c_uint32), ("reserved", C.c_uint32)]


class ProfileState(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "source", "profile_type")] + [
        (n, C.c_double) for n in ("acceleration_mm_s2", "deceleration_mm_s2")] + [
        (n, C.c_uint32) for n in ("acceleration_units_s2", "deceleration_units_s2", "calibration_valid", "reserved")] + [("generation", C.c_uint64)]


class ProfileReview(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "ready", "profile_type")] + [
        ("token", C.c_uint64)] + [(n, C.c_double) for n in ("acceleration_mm_s2", "deceleration_mm_s2")] + [
        (n, C.c_uint32) for n in ("acceleration_units_s2", "deceleration_units_s2")]


class NodeIdRequest(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "old_id", "new_id", "confirmations", "single_motor_confirmed")] + [("reserved", C.c_uint32 * 2)]


class NodeIdOperation(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "applicable", "active", "stage", "phase")] + [
        ("error", C.c_int32)] + [(n, C.c_uint32) for n in ("old_id", "new_id", "id_write_attempted", "id_write_ack", "id_readback_confirmed", "save_attempted", "save_ack", "save_readback_value", "controls_frozen", "reboot_required", "reboot_verified", "save_readback_valid", "reserved")] + [
        (n, C.c_uint64) for n in ("operation_seq", "started_us", "completed_us")]


class TrajectoryLimitState(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "axis", "applicable", "trajectory_torque_limited", "reserved")] + [
        (n, C.c_uint64) for n in ("torque_limit_count", "last_limit_mono_us")] + [
        (n, C.c_double) for n in ("requested_predicted_nm", "applied_predicted_nm")]



class NativePositionState(C.Structure):
    """Independent ABI1 cache; old snapshot and configuration PODs stay unchanged."""
    _fields_ = [(n, C.c_uint32) for n in ('size', 'abi_version', 'applicable', 'valid')] + [
        ('arrival_timeout_us', C.c_uint64)] + [(n, C.c_double) for n in (
        'kp', 'kd', 'feedforward_nm', 'torque_limit_nm', 'requested_target_deg',
        'quantized_final_deg', 'predicted_nm')] + [(n, C.c_uint32) for n in (
        'target_sent', 'arrival_observed', 'rejection_reason', 'reserved')] + [
        ('arrival_deadline_us', C.c_uint64)]


def require_transport_handoff_abi(library):
    try:
        marker = library.km3_lift_transport_handoff_abi_version
        marker.argtypes, marker.restype = [], C.c_uint32
        for name in ('km3_lift_discovery_create_handoff', 'km3_lift_discovery_handoff_ready',
                     'km3_lift_discovery_restart',
                     'km3_lift_bench_create_from_discovery_native_position',
                     'km3_lift_multi_create_from_discovery_native_position'):
            getattr(library, name)
    except AttributeError as exc:
        raise RuntimeError('共享库缺少通信资源交接接口，请更新同套完整交付包') from exc
    if marker() != 1:
        raise RuntimeError('通信资源交接ABI版本不匹配，请更新同套完整交付包')


def require_native_position_abi(library):
    try:
        marker = library.km3_lift_bench_native_position_abi_version
        marker.argtypes, marker.restype = [], C.c_uint32
        for prefix in ('km3_lift_bench_', 'km3_lift_multi_'):
            getattr(library, prefix+'create_native_position')
            getattr(library, prefix+'native_position')
    except AttributeError as exc:
        raise RuntimeError('共享库缺少B原生位置接口，请更新同套完整交付包') from exc
    if marker() != 1:
        raise RuntimeError('B原生位置 ABI版本不匹配，请更新同套完整交付包')


def arrival_timeout_ms(settings):
    timeout = settings.get('b_arrival_timeout_ms', 30000)
    _uint32(timeout, 'b_arrival_timeout_ms')
    if not 1000 <= timeout <= 600000:
        raise ValueError('B到位等待必须为1000..600000毫秒')
    return timeout

def make_profile(acceleration, deceleration):
    for name, value in (("加速度", acceleration), ("减速度", deceleration)):
        _finite(value, name)
        if value <= 0:
            raise ValueError(name+"必须大于0")
    return ProfileConfig(size=C.sizeof(ProfileConfig), abi_version=1,
                         acceleration_mm_s2=acceleration, deceleration_mm_s2=deceleration)


def make_node_id(old_id, new_id, confirmations, single_motor_confirmed):
    for name, value in (("旧ID", old_id), ("新ID", new_id), ("confirmations", confirmations),
                        ("single_motor_confirmed", single_motor_confirmed)):
        _uint32(value, name)
    if not 1 <= old_id <= 127 or not 1 <= new_id <= 127 or old_id == new_id:
        raise ValueError("ID必须为1..127且与旧ID不同")
    if confirmations != 2 or single_motor_confirmed != 1:
        raise ValueError("必须明确确认总线仅连接本台电机及保存全部参数")
    return NodeIdRequest(size=C.sizeof(NodeIdRequest), abi_version=1, old_id=old_id,
                         new_id=new_id, confirmations=confirmations, single_motor_confirmed=single_motor_confirmed)


def require_m28_abi(library):
    for feature, functions, label in (
        ("profile", ("set_profile", "profile", "profile_review"), "加减速配置"),
        ("node_id", ("configure_node_id", "node_id_operation"), "修改设备ID"),
        ("trajectory_limit", ("trajectory_limit",), "轨迹扭矩限值诊断")):
        try:
            marker = getattr(library, "km3_lift_bench_"+feature+"_abi_version")
            marker.argtypes, marker.restype = [], C.c_uint32
            for prefix in ("km3_lift_bench_", "km3_lift_multi_"):
                for name in functions:
                    getattr(library, prefix+name)
        except AttributeError as exc:
            raise RuntimeError("共享库缺少"+label+"接口，请更新同套完整交付包") from exc
        if marker() != 1:
            raise RuntimeError(label+" ABI版本不匹配，请更新同套完整交付包")


DEFAULTS = dict(node_a=0, joint_b=0, mm_per_rev=4.0, min_mm=-50.0, max_mm=50.0,
                min_deg=-30.0, max_deg=30.0, kp=3.0, kd=1.0,
                max_speed_rad_s=0.10, torque_limit_nm=2.1,
                device_type=41, channel_a=1, channel_b=0, serial="",
                ownership_directory="/data/km3/hwtools/lys-ownership", b_arrival_timeout_ms=30000)


def _uint32(value, name):
    """Reject values ctypes would truncate or reinterpret at the C ABI boundary."""
    if type(value) is not int or not 0 <= value <= UINT32_MAX:
        raise ValueError("必须是 uint32 整数：" + name)
    return value


def _finite(value, name):
    try:
        valid = not isinstance(value, bool) and isinstance(value, (int, float)) and math.isfinite(value)
    except OverflowError:
        valid = False
    if not valid:
        raise ValueError("配置数值无效：" + name)
    return value


def load_config(path=None, *, data=None):
    result = dict(DEFAULTS)
    if path:
        with open(path, encoding="utf-8") as stream:
            data = json.load(stream)
    if data is not None:
        if not isinstance(data, dict) or set(data) - set(result):
            raise ValueError("配置包含未知字段")
        result.update(data)
    for name in ("node_a", "joint_b", "device_type", "channel_a", "channel_b"):
        _uint32(result[name], name)
    for name in set(result) - {"serial", "ownership_directory", "node_a", "joint_b", "device_type", "channel_a", "channel_b"}:
        _finite(result[name], name)
    for name in ("serial", "ownership_directory"):
        if not isinstance(result[name], str):
            raise ValueError("模块序列号必须是文本")
    arrival_timeout_ms(result)
    return result


def _validate_settings(settings):
    arrival_timeout_ms(settings)
    for name in ("node_a", "joint_b", "device_type", "channel_a", "channel_b"):
        _uint32(settings[name], name)
    for name in ("mm_per_rev", "min_mm", "max_mm", "min_deg", "max_deg", "kp", "kd", "max_speed_rad_s", "torque_limit_nm"):
        _finite(settings[name], name)
    for name in ("serial", "ownership_directory"):
        if not isinstance(settings[name], str):
            raise ValueError("配置字段必须是文本：" + name)


def make_config(library, settings, log_dir, mock=False, helper=None):
    _validate_settings(settings)
    path = Path(library)
    config = Config()
    config.size, config.abi_version, config.mock = C.sizeof(Config), ABI_VERSION, int(mock)
    for name, value in settings.items():
        if name not in ("serial", "ownership_directory", "b_arrival_timeout_ms"):
            setattr(config, name, value)
    for name, value, limit in (("serial", settings["serial"], 64),
                               ("log_dir", str(Path(log_dir).absolute()), 512),
                               ("helper_path", str(Path(helper or path.parent / "km3-lift-can-helper").absolute()), 512),
                               ("ownership_directory", settings["ownership_directory"], 512)):
        raw = value.encode("utf-8")
        if len(raw) >= limit or b"\x00" in raw:
            raise ValueError("配置字段过长或包含空字符：" + name)
        setattr(config, name, raw)
    return config


LINEAR_SPEED_ABI_VERSION = 1


def require_linear_speed_abi(library):
    """Require explicit mm/s entry points before creating any control handle.

    The legacy bench ABI2 and multi ABI1 entry points still accept motor rpm
    for A. Never reinterpret those functions or convert the UI input in Python.
    """
    try:
        marker = library.km3_lift_bench_linear_speed_abi_version
        marker.restype = C.c_uint32
        getattr(library, "km3_lift_bench_request_linear_mm_s")
        getattr(library, "km3_lift_multi_review_linear_mm_s")
    except AttributeError as exc:
        raise RuntimeError("共享库缺少 A 速度 mm/s 接口，请更新同套完整交付包") from exc
    if marker() != LINEAR_SPEED_ABI_VERSION:
        raise RuntimeError("A 速度 mm/s ABI 版本不匹配，请更新同套完整交付包")


def require_fault_status_abi(library):
    try:
        marker = library.km3_lift_bench_fault_status_abi_version
        marker.argtypes, marker.restype = [], C.c_uint32
        getattr(library, 'km3_lift_bench_fault_status')
        getattr(library, 'km3_lift_multi_fault_status')
    except AttributeError as exc:
        raise RuntimeError('共享库缺少设备活动报错缓存接口，请更新同套完整交付包') from exc
    if marker() != FAULT_STATUS_ABI_VERSION:
        raise RuntimeError('设备报错缓存 ABI 版本不匹配，请更新同套完整交付包')


class Backend:
    def __init__(self, library, settings, log_dir, mock=False, helper=None, discovery=None):
        _validate_settings(settings)
        path = Path(library)
        if not path.is_absolute():
            raise ValueError("共享库路径必须为绝对路径")
        try:
            self.library = C.CDLL(str(path))
        except OSError as exc:
            raise RuntimeError("无法加载台架共享库，请检查路径、架构与依赖，并更新同套完整交付包") from exc
        lib = self.library
        try:
            for name in ('abi_version', 'create', 'request', 'action_result', 'invalidate_review',
                         'snapshot', 'execute_both', 'stop_all', 'close', 'destroy'):
                getattr(lib, 'km3_lift_bench_'+name)
        except AttributeError as exc:
            raise RuntimeError('共享库缺少台架基础接口，请更新同套完整交付包') from exc
        lib.km3_lift_bench_abi_version.restype = C.c_uint32
        if lib.km3_lift_bench_abi_version() != ABI_VERSION:
            raise RuntimeError("C ABI 版本不匹配，拒绝启动")
        require_linear_speed_abi(lib)
        require_fault_status_abi(lib)
        require_m28_abi(lib)
        require_native_position_abi(lib)
        require_transport_handoff_abi(lib)
        lib.km3_lift_bench_create_from_discovery_native_position.argtypes = [C.POINTER(Config), C.c_uint32, C.c_void_p]
        lib.km3_lift_bench_create_from_discovery_native_position.restype = C.c_void_p
        lib.km3_lift_bench_create_native_position.argtypes = [C.POINTER(Config), C.c_uint32]
        lib.km3_lift_bench_create_native_position.restype = C.c_void_p
        lib.km3_lift_bench_native_position.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(NativePositionState)]
        for name, cls in (("set_profile", ProfileConfig), ("profile", ProfileState),
                          ("profile_review", ProfileReview), ("configure_node_id", NodeIdRequest),
                          ("node_id_operation", NodeIdOperation), ("trajectory_limit", TrajectoryLimitState)):
            getattr(lib, "km3_lift_bench_"+name).argtypes = [C.c_void_p, C.c_uint32, C.POINTER(cls)]
        lib.km3_lift_bench_create.argtypes = [C.POINTER(Config)]
        lib.km3_lift_bench_create.restype = C.c_void_p
        lib.km3_lift_bench_request.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.c_double, C.c_double, C.c_uint32]
        lib.km3_lift_bench_request_linear_mm_s.argtypes = lib.km3_lift_bench_request.argtypes
        lib.km3_lift_bench_action_result.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32,
                                                     C.POINTER(C.c_uint64), C.POINTER(C.c_int32)]
        lib.km3_lift_bench_invalidate_review.argtypes = [C.c_void_p, C.c_uint32]
        lib.km3_lift_bench_snapshot.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(Snapshot)]
        lib.km3_lift_bench_fault_status.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(FaultStatus)]
        try:
            lib.km3_lift_bench_diagnostics.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(Diagnostics)]
            lib.km3_lift_bench_motion_state.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(MotionState)]
            lib.km3_lift_bench_zero_operation.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(ZeroOperation)]
            lib.km3_lift_bench_release_unknown.argtypes = [C.c_void_p, C.c_uint32]
        except AttributeError as exc:
            raise RuntimeError("共享库缺少状态诊断、机械零操作或退出资源接口，请更新完整交付包") from exc
        for name in ("execute_both", "stop_all", "close", "destroy"):
            getattr(lib, "km3_lift_bench_" + name).argtypes = [C.c_void_p]
        lib.km3_lift_bench_destroy.restype = None
        config = make_config(path, settings, log_dir, mock, helper)
        if discovery is not None:
            self.handle = lib.km3_lift_bench_create_from_discovery_native_position(
                C.byref(config), arrival_timeout_ms(settings), discovery.handle)
        else:
            self.handle = lib.km3_lift_bench_create_native_position(C.byref(config), arrival_timeout_ms(settings))
        if not self.handle:
            if discovery is not None and not discovery.handoff_ready():
                discovery.cancel()
            raise RuntimeError("台架创建失败：检查序列号、配置范围、日志目录与 C ABI")

    def request(self, axis, action, value=0, speed=1, confirmations=0):
        _uint32(axis, "axis")
        _uint32(action, "action")
        if action in (SET_PROFILE, CONFIGURE_NODE_ID):
            raise ValueError("加减速与改ID必须使用专用参数接口")
        _uint32(confirmations, "confirmations")
        _finite(value, "value")
        _finite(speed, "speed")
        if axis == 0 and action in (REVIEW_ABS, REVIEW_REL):
            if speed <= 0:
                raise ValueError("速度必须大于0")
            return self.library.km3_lift_bench_request_linear_mm_s(self.handle, axis, action, value, speed, confirmations)
        return self.library.km3_lift_bench_request(self.handle, axis, action, value, speed, confirmations)

    def action_result(self, axis, action=10):
        """Return the last completion sequence and code for one action only."""
        _uint32(axis, "axis")
        _uint32(action, "action")
        completion, result = C.c_uint64(), C.c_int32()
        code = self.library.km3_lift_bench_action_result(
            self.handle, axis, action, C.byref(completion), C.byref(result))
        if code:
            raise RuntimeError("读取动作结果失败：" + error_text(code))
        return completion.value, result.value

    def invalidate_review(self, axis=2):
        """Cancel frozen/queued/in-flight reviews without any transport IO."""
        _uint32(axis, "axis")
        return self.library.km3_lift_bench_invalidate_review(self.handle, axis)

    def snapshot(self, axis):
        _uint32(axis, "axis")
        result = Snapshot()
        result.size = C.sizeof(result)
        code = self.library.km3_lift_bench_snapshot(self.handle, axis, C.byref(result))
        if code:
            raise RuntimeError("读取快照失败：" + error_text(code))
        return result

    def diagnostics(self, axis):
        """Copy cached diagnostics; this query never admits a command or sends IO."""
        _uint32(axis, "axis")
        result = Diagnostics()
        result.size, result.abi_version = C.sizeof(result), DIAGNOSTICS_ABI_VERSION
        code = self.library.km3_lift_bench_diagnostics(self.handle, axis, C.byref(result))
        if code:
            raise RuntimeError("读取状态诊断失败：" + error_text(code))
        return result

    def fault_status(self, axis):
        _uint32(axis, 'axis')
        result = FaultStatus(size=C.sizeof(FaultStatus), abi_version=FAULT_STATUS_ABI_VERSION)
        code = self.library.km3_lift_bench_fault_status(self.handle, axis, C.byref(result))
        if code:
            raise RuntimeError('读取设备活动报错失败：'+error_text(code))
        return result

    def _m28_query(self, name, cls, axis):
        _uint32(axis, "axis")
        result = cls(size=C.sizeof(cls), abi_version=1)
        code = getattr(self.library, "km3_lift_bench_"+name)(self.handle, axis, C.byref(result))
        if code:
            raise RuntimeError("读取本台配置或诊断失败："+error_text(code))
        return result

    def native_position(self, axis):
        _uint32(axis, 'axis')
        result = NativePositionState(size=C.sizeof(NativePositionState), abi_version=1)
        code = self.library.km3_lift_bench_native_position(self.handle, axis, C.byref(result))
        if code:
            raise RuntimeError('读取原生位置缓存失败：'+error_text(code))
        return result

    def profile(self, axis):
        return self._m28_query("profile", ProfileState, axis)

    def profile_review(self, axis):
        return self._m28_query("profile_review", ProfileReview, axis)

    def node_id_operation(self, axis):
        return self._m28_query("node_id_operation", NodeIdOperation, axis)

    def trajectory_limit(self, axis):
        return self._m28_query("trajectory_limit", TrajectoryLimitState, axis)

    def set_profile(self, axis, acceleration, deceleration):
        _uint32(axis, "axis")
        config = make_profile(acceleration, deceleration)
        return self.library.km3_lift_bench_set_profile(self.handle, axis, C.byref(config))

    def configure_node_id(self, axis, old_id, new_id, confirmations=0, single_motor_confirmed=0):
        _uint32(axis, "axis")
        request = make_node_id(old_id, new_id, confirmations, single_motor_confirmed)
        return self.library.km3_lift_bench_configure_node_id(self.handle, axis, C.byref(request))

    def both(self):
        return self.library.km3_lift_bench_execute_both(self.handle)

    def motion_state(self, axis):
        _uint32(axis, "axis")
        result = MotionState()
        result.size, result.abi_version = C.sizeof(result), MOTION_ABI_VERSION
        code = self.library.km3_lift_bench_motion_state(self.handle, axis, C.byref(result))
        if code:
            raise RuntimeError("读取运动观测失败：" + error_text(code))
        return result

    def release_unknown(self, confirmations):
        _uint32(confirmations, "confirmations")
        return self.library.km3_lift_bench_release_unknown(self.handle, confirmations)

    def zero_operation(self, axis):
        """Copy the last native zero receipt; no IO or command admission."""
        _uint32(axis, "axis")
        result = ZeroOperation()
        result.size, result.abi_version = C.sizeof(result), ZERO_OPERATION_ABI_VERSION
        code = self.library.km3_lift_bench_zero_operation(self.handle, axis, C.byref(result))
        if code:
            raise RuntimeError("读取机械零操作失败：" + error_text(code))
        return result

    def stop_all(self):
        return self.library.km3_lift_bench_stop_all(self.handle)

    def close(self):
        return self.library.km3_lift_bench_close(self.handle)

    def destroy(self):
        if self.handle:
            self.library.km3_lift_bench_destroy(self.handle)
            self.handle = None


class DiscoveryConfig(C.Structure):
    _fields_ = [("size", C.c_uint32), ("abi_version", C.c_uint32), ("transport", Config)] + [
        (n, C.c_uint32) for n in ("preferred_node_a", "node_timeout_ms", "passive_ms", "probe_ms", "mock_scenario")]


class DiscoveryNode(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("node_id", "state", "device_type", "abort_code")] + [("raw", C.c_uint8 * 8)]


class DiscoveryJoint(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("joint_id", "observed", "source", "disable_confirmed", "msgid", "status")] + [("raw", C.c_uint8 * 12)]


class DiscoverySnapshot(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "phase")] + [("error", C.c_int32)] + [
        (n, C.c_uint32) for n in ("a_complete", "b_complete", "resources_closed", "active_node_a", "a_candidates", "b_candidates", "probe_sent", "probe_msgid")
    ] + [(n, C.c_uint64) for n in ("elapsed_ms", "tx_a", "tx_b", "rx_a", "rx_b")] + [("nodes", DiscoveryNode * 127), ("joints", DiscoveryJoint * 6)]


class Discovery:
    """Independent native scan. No Python CAN construction or ID inference."""
    def __init__(self, library, settings, log_dir, mock=False, helper=None, scenario=0,
                 retain_transport=False, cancel_wait=None):
        _validate_settings(settings)
        path = Path(library)
        if not path.is_absolute():
            raise ValueError("共享库路径必须为绝对路径")
        _uint32(scenario, "mock_scenario")
        try:
            self.library = C.CDLL(str(path))
        except OSError as exc:
            raise RuntimeError("无法加载台架共享库，请检查路径、架构与依赖，并更新同套完整交付包") from exc
        lib = self.library
        try:
            require_transport_handoff_abi(lib)
            lib.km3_lift_discovery_create_handoff.argtypes = [C.POINTER(DiscoveryConfig)]
            lib.km3_lift_discovery_create_handoff.restype = C.c_void_p
            lib.km3_lift_discovery_handoff_ready.argtypes = [C.c_void_p]
            lib.km3_lift_discovery_restart.argtypes = [C.c_void_p]
            lib.km3_lift_discovery_create_auto_fd.argtypes = [C.POINTER(DiscoveryConfig)]
            lib.km3_lift_discovery_create_auto_fd.restype = C.c_void_p
            lib.km3_lift_discovery_poll.argtypes = [C.c_void_p, C.POINTER(DiscoverySnapshot)]
            lib.km3_lift_discovery_confirm_p65.argtypes = [C.c_void_p, C.c_uint32]
            for name in ("cancel", "close", "destroy"):
                getattr(lib, "km3_lift_discovery_" + name).argtypes = [C.c_void_p]
            lib.km3_lift_discovery_destroy.restype = None
        except AttributeError as exc:
            raise RuntimeError("共享库不含电机发现接口，请更新完整交付包") from exc
        config = DiscoveryConfig()
        self.log_dir = Path(log_dir)
        self._usb_port = os.environ.get('KM3_LIFT_FIXED_FD2_PORT') if not mock else None
        self._usb_generation = None
        if self._usb_port:
            from .usb_preflight import wait_for_reopen, generation
            wait_for_reopen(self._usb_port, cancel=cancel_wait)
            self._usb_generation = generation(self._usb_port)
        config.size, config.abi_version = C.sizeof(config), DISCOVERY_ABI_VERSION
        config.transport = make_config(path, settings, log_dir, mock, helper)
        # Discovery ignores configured IDs. Never supply a guessed binding.
        config.transport.node_a = config.transport.joint_b = 0
        config.preferred_node_a, config.mock_scenario = 1, scenario
        create = lib.km3_lift_discovery_create_handoff if retain_transport else lib.km3_lift_discovery_create_auto_fd
        self.handle = create(C.byref(config))
        if not self.handle:
            raise RuntimeError("无法创建设备发现会话，请检查库版本、配置与日志目录")

    def poll(self):
        result = DiscoverySnapshot()
        result.size, result.abi_version = C.sizeof(result), DISCOVERY_ABI_VERSION
        code = self.library.km3_lift_discovery_poll(self.handle, C.byref(result))
        if code:
            raise RuntimeError("读取发现进度失败：" + error_text(code))
        if result.resources_closed and self._usb_port:
            from .usb_preflight import require_reenumeration
            require_reenumeration(self._usb_port, self._usb_generation)
        return result

    def confirm_p65(self, confirmations):
        _uint32(confirmations, "confirmations")
        return self.library.km3_lift_discovery_confirm_p65(self.handle, confirmations)

    def handoff_ready(self):
        return bool(self.handle and self.library.km3_lift_discovery_handoff_ready(self.handle) == 1)

    def restart(self):
        code = self.library.km3_lift_discovery_restart(self.handle)
        if code:
            raise RuntimeError('重新发现未受理：' + error_text(code))
        return self

    def cancel(self):
        return self.library.km3_lift_discovery_cancel(self.handle)

    def close(self):
        return self.library.km3_lift_discovery_close(self.handle)

    def destroy(self):
        if self.handle:
            self.library.km3_lift_discovery_destroy(self.handle)
            self.handle = None
