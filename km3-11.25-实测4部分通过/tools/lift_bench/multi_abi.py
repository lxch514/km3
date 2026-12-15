"""Independent multi ABI1; Python never encodes motor frames or converts units."""
from __future__ import annotations
import ctypes as C
import math
from pathlib import Path
from .errors import error_text
from .abi import (Config, Snapshot, Diagnostics, MotionState, ZeroOperation,
                  make_config, _uint32, _finite, _validate_settings, require_linear_speed_abi,
                  FaultStatus, require_fault_status_abi, require_m28_abi, ProfileConfig, ProfileState,
                  ProfileReview, NodeIdRequest, NodeIdOperation, TrajectoryLimitState, make_profile, make_node_id, NativePositionState, require_native_position_abi, arrival_timeout_ms, require_transport_handoff_abi)

MULTI_ABI_VERSION = 1
SET_RANGE = 16
MAX_MEMBERS = (8, 6)
# Fixed bench binding: mirrors LinearConfig::position_tolerance_mm's existing
# 0.01 mm default. The bench does not expose an independent tolerance setting.
# Native SetRange uses that same arrival tolerance for current-position bounds;
# target Review and B bounds retain their own strict policies.
A_POSITION_TOLERANCE_MM = 0.01


class BMotionModeMember(C.Structure):
    _fields_ = [("id", C.c_uint32), ("mode", C.c_uint32),
                ("speed_deg_s", C.c_double), ("max_step_deg", C.c_double)]


class BMotionModeRequest(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "count", "reserved")] + [
        ("members", BMotionModeMember * 6)]


class BMotionModeState(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "mode", "pending")] + [
        ("result", C.c_int32), ("reserved", C.c_uint32),
        ("generation", C.c_uint64), ("completion", C.c_uint64)] + [
        (n, C.c_double) for n in ("speed_deg_s", "max_step_deg", "reference_deg", "final_goal_deg")] + [
        (n, C.c_uint32) for n in ("reference_sent", "reference_complete", "arrival_observed", "reserved2")] + [
        ("arrival_deadline_us", C.c_uint64), ("final_reference_tx_us", C.c_uint64)]


class MemberConfig(C.Structure):
    _fields_ = [("id", C.c_uint32), ("reserved", C.c_uint32)] + [
        (n, C.c_double) for n in ("scale", "minimum", "maximum")]


class MultiConfig(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "a_count", "b_count", "powered_b_mask", "reserved")] + [
        ("transport", Config), ("a", MemberConfig * 8), ("b", MemberConfig * 6)]


class Target(C.Structure):
    _fields_ = [("id", C.c_uint32), ("relative", C.c_uint32), ("value", C.c_double), ("speed", C.c_double)]


class ReviewRequest(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "model", "count")] + [
        ("ticket", C.c_uint64), ("targets", Target * 8)]


class MemberSnapshot(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in (
        "size", "abi_version", "model", "id", "phase", "admitted", "start_observed", "transport_uncertain")] + [
        ("first_start_tx_us", C.c_uint64), ("state", Snapshot), ("diagnostics", Diagnostics),
        ("motion", MotionState), ("zero_operation", ZeroOperation)]


class GroupSnapshot(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in (
        "size", "abi_version", "model", "member_count", "review_ready", "selected_count", "execute_active", "resources_closed")] + [
        ("error", C.c_int32), ("working_set_invalid", C.c_uint32), ("reserved", C.c_uint32 * 2)] + [
        (n, C.c_uint64) for n in ("review_ticket", "completed_ticket", "first_start_tx_us", "last_start_tx_us", "start_send_skew_us", "max_feedback_age_us")]


class EffectiveConfig(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ("size", "abi_version", "model", "id")] + [
        (n, C.c_double) for n in ("scale", "minimum", "maximum")] + [
        ("motion_timed_out", C.c_uint32), ("motion_stop_error", C.c_int32)]



class BDebugPolicy(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ('size', 'abi_version', 'b_debug', 'reserved')]


class BDebugPolicyState(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ('size', 'abi_version', 'software_position_limits_enabled', 'host_torque_limit_enabled')]


class InitialMember(C.Structure):
    _fields_ = [('model', C.c_uint32), ('id', C.c_uint32)] + [(n, C.c_double) for n in ('acceleration_mm_s2', 'deceleration_mm_s2', 'kp', 'kd', 'torque_limit_nm')]


class InitialOptions(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ('size', 'abi_version', 'count', 'reserved')] + [('members', InitialMember * 14)]


def make_initial_options(member_settings, members):
    from .state import validate_member
    result = InitialOptions(size=C.sizeof(InitialOptions), abi_version=1)
    actual = {(m, row['id']) for m, rows in members.items() for row in rows}
    for key, values in sorted(member_settings.items()):
        _identity(*key)
        if key not in actual:
            raise ValueError('持久初始参数不在本次工作集')
        validate_member(key[0], values)
        names = ('acceleration_mm_s2', 'deceleration_mm_s2') if key[0] == 0 else ('kp', 'kd', 'torque_limit_nm')
        if names[0] not in values:
            continue
        result.members[result.count] = InitialMember(model=key[0], id=key[1], **{name:values[name] for name in names})
        result.count += 1
    return result


class P65Tuning(C.Structure):
    _fields_ = [('size', C.c_uint32), ('abi_version', C.c_uint32)] + [(n, C.c_double) for n in ('kp', 'kd', 'torque_limit_nm')]


class P65TuningState(C.Structure):
    _fields_ = [('size', C.c_uint32), ('abi_version', C.c_uint32)] + [(n, C.c_double) for n in ('kp', 'kd', 'torque_limit_nm', 'effective_kp', 'effective_kd')] + [('completion', C.c_uint64), ('result', C.c_int32), ('pending', C.c_uint32)]


class MemberExecution(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ('size', 'abi_version', 'model', 'id')] + [('ticket', C.c_uint64), ('phase', C.c_uint32), ('result', C.c_int32), ('group_error', C.c_int32)] + [(n, C.c_uint32) for n in ('cause', 'trigger_id', 'stop_attempted')] + [('stop_result', C.c_int32), ('reserved', C.c_uint32), ('completed_us', C.c_uint64)]


class CloseStatus(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ('size', 'abi_version', 'closing', 'cleanup_active', 'resources_closed', 'release_unknown')] + [('result', C.c_int32)] + [(n, C.c_uint32) for n in ('guard', 'model', 'id')]


def _identity(model, identity):
    _uint32(model, "model")
    _uint32(identity, "id")
    if model not in (0, 1) or not 1 <= identity <= (127 if model == 0 else 6):
        raise ValueError("电机型号或 ID 无效")


class MultiBackend:
    def __init__(self, library, settings, members, log_dir, mock=False, helper=None, powered_b_mask=0, discovery=None, member_settings=None, debug_mode=False):
        _validate_settings(settings)
        path = Path(library)
        if not path.is_absolute():
            raise ValueError("共享库路径必须为绝对路径")
        config = MultiConfig(size=C.sizeof(MultiConfig), abi_version=MULTI_ABI_VERSION)
        config.transport = make_config(path, settings, log_dir, mock, helper)
        _uint32(powered_b_mask, "powered_b_mask")
        if powered_b_mask > 63:
            raise ValueError("P65 接电集合无效")
        config.powered_b_mask = powered_b_mask
        total = 0
        for model, field in enumerate(("a", "b")):
            rows = list(members.get(model, ()))
            if len(rows) > MAX_MEMBERS[model]:
                raise ValueError("工作集超过型号容量")
            seen = set()
            for offset, row in enumerate(rows):
                _identity(model, row["id"])
                if row["id"] in seen:
                    raise ValueError("工作集包含重复 ID")
                seen.add(row["id"])
                for name in ("scale", "minimum", "maximum"):
                    _finite(row[name], name)
                if row["scale"] <= 0 or row["minimum"] >= row["maximum"]:
                    raise ValueError("工作集比例或软件范围无效")
                getattr(config, field)[offset] = MemberConfig(**row)
            setattr(config, field+"_count", len(rows))
            total += len(rows)
        if not total:
            raise ValueError("工作集为空")
        selected_b = sum(1 << (r["id"]-1) for r in members.get(1, ()))
        if powered_b_mask & ~selected_b:
            raise ValueError("所有已发现接电 P65 必须明确纳入工作集")
        initial = make_initial_options(member_settings or {}, members)
        try:
            lib = self.library = C.CDLL(str(path))
            lib.km3_lift_multi_abi_version.restype = C.c_uint32
            if lib.km3_lift_multi_abi_version() != MULTI_ABI_VERSION:
                raise RuntimeError("多电机 ABI 版本不匹配")
            require_linear_speed_abi(lib)
            require_fault_status_abi(lib)
            require_m28_abi(lib)
            require_native_position_abi(lib)
            require_transport_handoff_abi(lib)
            if debug_mode:
                lib.km3_lift_b_motion_mode_abi_version.restype = C.c_uint32
                if lib.km3_lift_b_motion_mode_abi_version() != 1:
                    raise RuntimeError('B运动模式ABI版本不匹配，请更新同套完整交付包')
                lib.km3_lift_multi_set_b_motion_mode.argtypes = [C.c_void_p, C.POINTER(BMotionModeRequest)]
                lib.km3_lift_multi_b_motion_mode.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(BMotionModeState)]
                lib.km3_lift_b_debug_policy_abi_version.restype = C.c_uint32
                if lib.km3_lift_b_debug_policy_abi_version() != 1:
                    raise RuntimeError('B调试策略ABI版本不匹配，请更新同套完整交付包')
                lib.km3_lift_multi_create_with_b_debug_policy.argtypes = [C.POINTER(MultiConfig), C.c_uint32, C.c_void_p, C.POINTER(InitialOptions), C.POINTER(BDebugPolicy)]
                lib.km3_lift_multi_create_with_b_debug_policy.restype = C.c_void_p
                lib.km3_lift_multi_b_debug_policy.argtypes = [C.c_void_p, C.POINTER(BDebugPolicyState)]
            lib.km3_lift_multi_create_native_position_with_initial.argtypes = [C.POINTER(MultiConfig), C.c_uint32, C.POINTER(InitialOptions)]
            lib.km3_lift_multi_create_native_position_with_initial.restype = C.c_void_p
            lib.km3_lift_multi_create_from_discovery_native_position_with_initial.argtypes = [C.POINTER(MultiConfig), C.c_uint32, C.c_void_p, C.POINTER(InitialOptions)]
            lib.km3_lift_multi_create_from_discovery_native_position_with_initial.restype = C.c_void_p
            lib.km3_lift_multi_create_from_discovery_native_position.argtypes = [C.POINTER(MultiConfig), C.c_uint32, C.c_void_p]
            lib.km3_lift_multi_create_from_discovery_native_position.restype = C.c_void_p
            lib.km3_lift_multi_create_native_position.argtypes = [C.POINTER(MultiConfig), C.c_uint32]
            lib.km3_lift_multi_create_native_position.restype = C.c_void_p
            lib.km3_lift_multi_native_position.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.POINTER(NativePositionState)]
            for name, cls in (("set_profile", ProfileConfig), ("profile", ProfileState),
                              ("profile_review", ProfileReview), ("configure_node_id", NodeIdRequest),
                              ("node_id_operation", NodeIdOperation), ("trajectory_limit", TrajectoryLimitState)):
                getattr(lib, "km3_lift_multi_"+name).argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.POINTER(cls)]
            lib.km3_lift_multi_set_p65_tuning.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.POINTER(P65Tuning)]
            lib.km3_lift_multi_p65_tuning.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.POINTER(P65TuningState)]
            lib.km3_lift_multi_member_execution.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.POINTER(MemberExecution)]
            lib.km3_lift_multi_close_status.argtypes = [C.c_void_p, C.POINTER(CloseStatus)]
            lib.km3_lift_multi_create.argtypes = [C.POINTER(MultiConfig)]
            lib.km3_lift_multi_create.restype = C.c_void_p
            lib.km3_lift_multi_request.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.c_uint32, C.c_double, C.c_double, C.c_uint32]
            lib.km3_lift_multi_set_range.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.c_double, C.c_double]
            lib.km3_lift_multi_action_result.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.c_uint32, C.POINTER(C.c_uint64), C.POINTER(C.c_int32)]
            lib.km3_lift_multi_review.argtypes = [C.c_void_p, C.POINTER(ReviewRequest)]
            lib.km3_lift_multi_review_linear_mm_s.argtypes = [C.c_void_p, C.POINTER(ReviewRequest)]
            lib.km3_lift_multi_fault_status.argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.POINTER(FaultStatus)]
            lib.km3_lift_multi_execute.argtypes = [C.c_void_p, C.c_uint32, C.c_uint64]
            lib.km3_lift_multi_acquire_p65_disabled.argtypes = [C.c_void_p, C.c_uint64, C.c_uint32]
            lib.km3_lift_multi_invalidate.argtypes = [C.c_void_p, C.c_uint32]
            for name, cls in (("member_snapshot", MemberSnapshot), ("effective_config", EffectiveConfig)):
                getattr(lib, "km3_lift_multi_"+name).argtypes = [C.c_void_p, C.c_uint32, C.c_uint32, C.POINTER(cls)]
            lib.km3_lift_multi_group_snapshot.argtypes = [C.c_void_p, C.c_uint32, C.POINTER(GroupSnapshot)]
            lib.km3_lift_multi_release_unknown.argtypes = [C.c_void_p, C.c_uint32]
            for name in ("stop_all", "close", "destroy"):
                getattr(lib, "km3_lift_multi_"+name).argtypes = [C.c_void_p]
            lib.km3_lift_multi_destroy.restype = None
        except OSError as exc:
            raise RuntimeError("无法加载多电机共享库，请检查路径、架构与依赖，并更新同套完整交付包") from exc
        except AttributeError as exc:
            raise RuntimeError("共享库缺少多电机完整接口，请更新同套交付包") from exc
        self.debug_mode = bool(debug_mode)
        if self.debug_mode:
            policy = BDebugPolicy(size=C.sizeof(BDebugPolicy), abi_version=1, b_debug=1)
            self.handle = lib.km3_lift_multi_create_with_b_debug_policy(
                C.byref(config), arrival_timeout_ms(settings), discovery.handle if discovery else None,
                C.byref(initial), C.byref(policy))
        elif initial.count:
            self.handle = (lib.km3_lift_multi_create_from_discovery_native_position_with_initial(
                C.byref(config), arrival_timeout_ms(settings), discovery.handle, C.byref(initial)) if discovery is not None else
                lib.km3_lift_multi_create_native_position_with_initial(C.byref(config), arrival_timeout_ms(settings), C.byref(initial)))
        elif discovery is not None:
            self.handle = lib.km3_lift_multi_create_from_discovery_native_position(
                C.byref(config), arrival_timeout_ms(settings), discovery.handle)
        else:
            self.handle = lib.km3_lift_multi_create_native_position(C.byref(config), arrival_timeout_ms(settings))
        if not self.handle:
            if discovery is not None and not discovery.handoff_ready():
                discovery.cancel()
            raise RuntimeError("多电机会话创建失败，请检查工作集、接电集合及配置")

        # Query only after the UI has installed this owner. A query failure must
        # retain its native handle and threads for the existing safe exit path.
        self.initial_settings_applied = True

    def verify_debug_policy(self):
        actual = self.debug_policy()
        if actual.software_position_limits_enabled or actual.host_torque_limit_enabled:
            raise RuntimeError('B调试策略原生读回不符；禁止控制')
        return actual

    def debug_policy(self):
        state = BDebugPolicyState(size=C.sizeof(BDebugPolicyState), abi_version=1)
        query = self.library.km3_lift_multi_b_debug_policy
        query.argtypes = [C.c_void_p, C.POINTER(BDebugPolicyState)]
        query.restype = C.c_int
        result = query(self.handle, C.byref(state))
        if result:
            raise RuntimeError('B调试策略查询失败：%d' % result)
        return state

    def b_motion_mode(self, identity):
        _identity(1, identity)
        if not self.debug_mode:
            raise RuntimeError('B运动模式切换仅显式调试会话可用')
        state = BMotionModeState(size=C.sizeof(BMotionModeState), abi_version=1)
        result = self.library.km3_lift_multi_b_motion_mode(self.handle, identity, C.byref(state))
        if result:
            raise RuntimeError('B实际运动模式查询失败：%d' % result)
        if (state.size != C.sizeof(BMotionModeState) or state.abi_version != 1 or
                state.mode not in (0, 1) or state.pending not in (0, 1) or
                any(getattr(state, n) not in (0, 1) for n in
                    ('reference_sent', 'reference_complete', 'arrival_observed')) or
                state.reserved or state.reserved2 or
                any(not math.isfinite(getattr(state, n)) for n in
                    ('speed_deg_s', 'max_step_deg', 'reference_deg', 'final_goal_deg')) or
                state.speed_deg_s <= 0 or state.max_step_deg <= 0):
            raise RuntimeError('B实际模式缓存版本或数值无效；停止接纳新控制，请更新同套完整交付包')
        return state

    def set_b_motion_mode(self, members):
        if not self.debug_mode:
            raise RuntimeError('B运动模式切换仅显式调试会话可用')
        rows = tuple(members)
        if not 1 <= len(rows) <= 6 or len({row['id'] for row in rows}) != len(rows):
            raise ValueError('B运动模式成员为空、重复或超过容量')
        request = BMotionModeRequest(size=C.sizeof(BMotionModeRequest), abi_version=1, count=len(rows))
        for index, row in enumerate(rows):
            _identity(1, row['id'])
            if row['mode'] not in (0, 1):
                raise ValueError('B运动模式无效')
            for field in ('speed_deg_s', 'max_step_deg'):
                _finite(row[field], field)
                if row[field] <= 0:
                    raise ValueError('B步进参数须为正有限数值')
            request.members[index] = BMotionModeMember(**row)
        return self.library.km3_lift_multi_set_b_motion_mode(self.handle, C.byref(request))

    def request(self, model, identity, action, value=0, speed=1, confirmations=0):
        _identity(model, identity)
        for name, number in (("action", action), ("confirmations", confirmations)):
            _uint32(number, name)
        if action in (18, 19):
            raise ValueError("加减速与改ID必须使用专用参数接口")
        _finite(value, "value")
        _finite(speed, "speed")
        return self.library.km3_lift_multi_request(self.handle, model, identity, action, value, speed, confirmations)

    def set_p65_tuning(self, model, identity, kp, kd, torque_limit_nm):
        _identity(model, identity)
        from .state import validate_member
        validate_member(1, dict(kp=kp, kd=kd, torque_limit_nm=torque_limit_nm))
        if model != 1:
            raise ValueError('Kp/Kd/扭矩仅适用于B')
        config = P65Tuning(size=C.sizeof(P65Tuning), abi_version=1, kp=kp, kd=kd, torque_limit_nm=torque_limit_nm)
        return self.library.km3_lift_multi_set_p65_tuning(self.handle, model, identity, C.byref(config))

    def p65_tuning(self, model, identity):
        return self._query('p65_tuning', P65TuningState, model, identity)

    def member_execution(self, model, identity):
        return self._query('member_execution', MemberExecution, model, identity)

    def close_status(self):
        result = CloseStatus(size=C.sizeof(CloseStatus), abi_version=1)
        code = self.library.km3_lift_multi_close_status(self.handle, C.byref(result))
        if code:
            raise RuntimeError('读取通信关闭状态失败：'+error_text(code))
        return result

    def native_position(self, model, identity):
        return self._query('native_position', NativePositionState, model, identity)

    def profile(self, model, identity):
        return self._query("profile", ProfileState, model, identity)

    def profile_review(self, model, identity):
        return self._query("profile_review", ProfileReview, model, identity)

    def node_id_operation(self, model, identity):
        return self._query("node_id_operation", NodeIdOperation, model, identity)

    def trajectory_limit(self, model, identity):
        return self._query("trajectory_limit", TrajectoryLimitState, model, identity)

    def set_profile(self, model, identity, acceleration, deceleration):
        _identity(model, identity)
        config = make_profile(acceleration, deceleration)
        return self.library.km3_lift_multi_set_profile(self.handle, model, identity, C.byref(config))

    def configure_node_id(self, model, identity, new_id, confirmations=0, single_motor_confirmed=0):
        _identity(model, identity)
        request = make_node_id(identity, new_id, confirmations, single_motor_confirmed)
        return self.library.km3_lift_multi_configure_node_id(self.handle, model, identity, C.byref(request))

    def set_range(self, model, identity, minimum, maximum):
        _identity(model, identity)
        _finite(minimum, "minimum")
        _finite(maximum, "maximum")
        return self.library.km3_lift_multi_set_range(self.handle, model, identity, minimum, maximum)

    def action_result(self, model, identity, action):
        _identity(model, identity)
        _uint32(action, "action")
        sequence, result = C.c_uint64(), C.c_int32()
        code = self.library.km3_lift_multi_action_result(self.handle, model, identity, action, C.byref(sequence), C.byref(result))
        if code:
            raise RuntimeError("读取单台动作结果失败：" + error_text(code))
        return sequence.value, result.value

    def _query(self, name, cls, model, identity=None):
        _uint32(model, "model")
        if model not in (0, 1):
            raise ValueError("型号无效")
        if identity is not None:
            _identity(model, identity)
        result = cls(size=C.sizeof(cls), abi_version=MULTI_ABI_VERSION)
        args = (self.handle, model) if identity is None else (self.handle, model, identity)
        code = getattr(self.library, "km3_lift_multi_"+name)(*args, C.byref(result))
        if code:
            label = {"member_snapshot": "单台状态", "effective_config": "有效会话配置", "group_snapshot": "同型号组状态"}.get(name, "状态")
            raise RuntimeError("读取多电机%s失败：" % label + error_text(code))
        return result

    def member_snapshot(self, model, identity):
        return self._query("member_snapshot", MemberSnapshot, model, identity)

    def effective_config(self, model, identity):
        return self._query("effective_config", EffectiveConfig, model, identity)

    def group_snapshot(self, model):
        return self._query("group_snapshot", GroupSnapshot, model)

    def fault_status(self, model, identity):
        return self._query('fault_status', FaultStatus, model, identity)

    def review(self, model, ticket, targets):
        _uint32(model, "model")
        if model not in (0, 1) or type(ticket) is not int or not 0 < ticket < 1 << 64:
            raise ValueError("组型号或审阅票据无效")
        if not 1 <= len(targets) <= MAX_MEMBERS[model]:
            raise ValueError("组选数量无效")
        request = ReviewRequest(size=C.sizeof(ReviewRequest), abi_version=MULTI_ABI_VERSION,
                                model=model, count=len(targets), ticket=ticket)
        seen = set()
        for offset, row in enumerate(targets):
            _identity(model, row["id"])
            if row["id"] in seen or type(row["relative"]) is not bool:
                raise ValueError("目标 ID 重复或相对标记无效")
            seen.add(row["id"])
            _finite(row["value"], "value")
            _finite(row["speed"], "speed")
            if row["speed"] <= 0:
                raise ValueError("速度必须大于0")
            request.targets[offset] = Target(row["id"], int(row["relative"]), row["value"], row["speed"])
        review = self.library.km3_lift_multi_review_linear_mm_s if model == 0 else self.library.km3_lift_multi_review
        return review(self.handle, C.byref(request))

    def execute(self, model, ticket):
        _uint32(model, "model")
        if model not in (0, 1) or type(ticket) is not int or not 0 < ticket < 1 << 64:
            raise ValueError("组型号或审阅票据无效")
        return self.library.km3_lift_multi_execute(self.handle, model, ticket)

    def invalidate(self, model):
        _uint32(model, "model")
        if model not in (0, 1):
            raise ValueError("型号无效")
        return self.library.km3_lift_multi_invalidate(self.handle, model)

    def acquire_p65_disabled(self, ticket, confirmations):
        if type(ticket) is not int or not 0 < ticket < 1 << 64:
            raise ValueError("采集票据无效")
        _uint32(confirmations, "confirmations")
        return self.library.km3_lift_multi_acquire_p65_disabled(self.handle, ticket, confirmations)

    def stop_all(self):
        return self.library.km3_lift_multi_stop_all(self.handle)

    def close(self):
        return self.library.km3_lift_multi_close(self.handle)

    def release_unknown(self, confirmations):
        _uint32(confirmations, "confirmations")
        return self.library.km3_lift_multi_release_unknown(self.handle, confirmations)

    def destroy(self):
        if self.handle:
            if not all(self.group_snapshot(model).resources_closed for model in (0, 1)):
                raise RuntimeError("通信资源尚未释放，拒绝销毁并保留句柄；先完成关闭或显式确认未知结果后释放")
            self.library.km3_lift_multi_destroy(self.handle)
            self.handle = None
