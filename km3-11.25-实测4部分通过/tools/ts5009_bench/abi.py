"""ABI 1 ctypes adapter. No CAN, wire encoding or motor-unit conversion."""
import ctypes as C
import json

ABI_VERSION = 1
STOP, RUN, BRAKE_APPLY, BRAKE_RELEASE, JOG, RETURN_ORIGIN = range(1, 7)
CLEAR_FAULT, SET_MECHANICAL_ZERO, SET_SESSION_ZERO = range(7, 10)
BRAKE_TOGGLE = 10
MAINTENANCE_ACTIONS = frozenset((CLEAR_FAULT, SET_MECHANICAL_ZERO, SET_SESSION_ZERO))
MAINTENANCE_ABI_VERSION = 1
COMMAND_REJECTED = 2005
BUFFER = 1005
MAX_OUTPUT_CAPACITY = 4 * 1024 * 1024  # Includes the terminating NUL.
MAX_OUTPUT_READS = 4


def _integer(name, value, minimum, maximum):
    if isinstance(value, bool) or not isinstance(value, int) or not minimum <= value <= maximum:
        raise ValueError("%s 必须是范围 %s 到 %s 内的整数" % (name, minimum, maximum))
    return value


def error_text(code):
    reasons = {1000: "内部处理错误", 1001: "请求参数无效", 1002: "尚未认证",
               1003: "没有操作权限", 1004: "请求的对象不存在", 1005: "输出缓冲区不足",
               2001: "设备离线或通信不可用", 2002: "设备或会话忙", 2003: "设备状态或通信数据异常",
               2004: "超时：未在时限内收到有效 CAN 应答", 2005: "请求被拒绝",
               2006: "控制权被占用", 4001: "配置无效", 4002: "配置冲突"}
    return reasons.get(code, "原生操作错误") + "（代码 %s）" % code


class BenchError(RuntimeError):
    def __init__(self, code, detail="", context="", uncertain=False):
        self.code, self.detail, self.context = code, detail, context
        text = (context + "：" if context else "") + error_text(code)
        if uncertain and code == 2004:
            text += "；结果未知"
        super().__init__(text + ("；" + detail if detail else ""))


class MaintenanceUnavailable(RuntimeError):
    """The optional extension was absent; no native action was called."""


class GroupMotionUnavailable(RuntimeError):
    """A genuinely multi-member request needs the complete group extension."""


class GroupBrakeUnavailable(MaintenanceUnavailable):
    """The group brake extension was absent; no native action was called."""


class GroupMechanicalZeroUnavailable(MaintenanceUnavailable):
    """The group mechanical zero extension was absent; no action was called."""


def _node_mask(nodes):
    mask = 0
    for node in nodes:
        mask |= 1 << (_integer("节点", node, 1, 32) - 1)
    return mask


class Backend:
    def __init__(self, library, config, mock=False, readonly=True, require_output_motion=False,
                 require_linear_motion=False, require_range=False, require_peer_sampling=False):
        self.library_path = str(library)
        self.lib = C.CDLL(self.library_path)
        signatures = {
            "abi_version": ([], C.c_uint32),
            "create": ([C.c_char_p, C.c_uint32, C.c_uint32, C.POINTER(C.c_void_p)], C.c_int),
            "refresh": ([C.c_void_p, C.c_uint32, C.c_uint32], C.c_int),
            "snapshot_json": ([C.c_void_p, C.c_void_p, C.c_size_t, C.POINTER(C.c_size_t)], C.c_int),
            "action": ([C.c_void_p, C.c_uint32, C.c_uint32, C.c_int64, C.c_uint32, C.c_uint32], C.c_int),
            "close": ([C.c_void_p], C.c_int), "destroy": ([C.c_void_p], C.c_int),
            "last_error": ([C.c_void_p, C.c_size_t, C.POINTER(C.c_size_t)], C.c_int),
        }
        self.fn = {}
        for suffix, (arguments, result) in signatures.items():
            function = getattr(self.lib, "km3_ts5009_bench_" + suffix)
            function.argtypes, function.restype = arguments, result
            self.fn[suffix] = function
        if self.fn["abi_version"]() != ABI_VERSION:
            raise BenchError(1001, "C ABI版本不匹配")
        if require_output_motion:
            self.require_output_motion()
        if require_linear_motion:
            self.require_linear_motion()
        if require_range:
            self.require_range()
        if require_peer_sampling:
            self.require_peer_sampling()
        marker = getattr(self.lib, "km3_ts5009_bench_maintenance_abi_version", None)
        self.maintenance_abi_version = 0
        if marker is not None:
            marker.argtypes, marker.restype = [], C.c_uint32
            self.maintenance_abi_version = marker()
        self.handle = C.c_void_p()
        self.closed = False
        self._check(self.fn["create"](json.dumps(config, allow_nan=False).encode(),
                                     int(mock), int(readonly), C.byref(self.handle)))

    def require_output_motion(self):
        """Require all extension exports and marker 1; never creates a handle."""
        if "move_output" in self.fn:
            return
        signatures = {
            "output_motion_abi_version": ([], C.c_uint32),
            "validate_output_motion": ([C.c_void_p, C.c_uint32, C.c_uint32,
                                         C.c_double, C.c_double], C.c_int),
            "move_output": ([C.c_void_p, C.c_uint32, C.c_uint32,
                             C.c_double, C.c_double], C.c_int),
        }
        pending = {}
        try:
            for suffix, (arguments, result) in signatures.items():
                function = getattr(self.lib, "km3_ts5009_bench_" + suffix)
                function.argtypes, function.restype = arguments, result
                pending[suffix] = function
        except AttributeError as error:
            raise BenchError(1001, "C ABI缺少输出轴运动扩展") from error
        if pending["output_motion_abi_version"]() != 1:
            raise BenchError(1001, "输出轴运动扩展版本不匹配")
        self.fn.update(pending)

    def _output_motion(self, suffix, node, absolute, angle_degrees, speed_degrees_s):
        _integer("节点", node, 0, 2**32 - 1)
        if not isinstance(absolute, (bool, int)) or absolute not in (0, 1):
            raise ValueError("绝对标志必须为布尔值或整数 0、1")
        # Only guard ctypes input types here. Native owns finite values, exact
        # quantization, configured ratio/direction, field limits and all budgets.
        if any(isinstance(value, bool) or not isinstance(value, (int, float))
               for value in (angle_degrees, speed_degrees_s)):
            raise ValueError("角度与速度必须为数字")
        self.require_output_motion()
        try:
            self._check(self.fn[suffix](self.handle, node, int(absolute),
                                        angle_degrees, speed_degrees_s))
        except BenchError as error:
            context = "ID%d %s%s" % (node, "绝对" if absolute else "相对", "目标检查" if suffix.startswith("validate") else "位置动作")
            raise BenchError(error.code, error.detail, context, suffix == "move_output") from error

    def validate_output_motion(self, node, absolute, angle_degrees, speed_degrees_s):
        self._output_motion("validate_output_motion", node, absolute,
                            angle_degrees, speed_degrees_s)

    def move_output(self, node, absolute, angle_degrees, speed_degrees_s):
        self._output_motion("move_output", node, absolute, angle_degrees, speed_degrees_s)

    def require_linear_motion(self):
        """Require the complete linear extension before creating a control session."""
        if "stop_linear" in self.fn:
            return
        motion_args = [C.c_void_p, C.c_uint32, C.c_uint32, C.c_double, C.c_double]
        signatures = {
            "linear_motion_abi_version": ([], C.c_uint32),
            "validate_linear_motion": (motion_args, C.c_int),
            "move_linear": (motion_args, C.c_int),
            "stop_linear": ([C.c_void_p, C.c_uint32], C.c_int),
        }
        pending = {}
        try:
            for suffix, (arguments, result) in signatures.items():
                function = getattr(self.lib, "km3_ts5009_bench_" + suffix)
                function.argtypes, function.restype = arguments, result
                pending[suffix] = function
        except AttributeError as error:
            raise BenchError(1001, "C ABI缺少线性运动扩展；请更新整套台架工具") from error
        if pending["linear_motion_abi_version"]() != 1:
            raise BenchError(1001, "线性运动扩展版本不匹配")
        self.fn.update(pending)

    def _linear_motion(self, suffix, node, absolute, position_mm, speed_mm_s):
        _integer("节点", node, 0, 2**32 - 1)
        if not isinstance(absolute, (bool, int)) or absolute not in (0, 1):
            raise ValueError("绝对标志必须为布尔值或整数 0、1")
        if any(isinstance(value, bool) or not isinstance(value, (int, float))
               for value in (position_mm, speed_mm_s)):
            raise ValueError("位置与速度必须为数字")
        self.require_linear_motion()
        moving = suffix == "move_linear"
        try:
            self._check(self.fn[suffix](self.handle, node, int(absolute),
                                        position_mm, speed_mm_s))
        except BenchError as error:
            context = "ID%d %s%s" % (node, "绝对" if absolute else "相对",
                                      "位置动作" if moving else "输入检查")
            raise BenchError(error.code, error.detail, context, moving) from error

    def validate_linear_motion(self, node, absolute, position_mm, speed_mm_s):
        self._linear_motion("validate_linear_motion", node, absolute, position_mm, speed_mm_s)

    def move_linear(self, node, absolute, position_mm, speed_mm_s):
        self._linear_motion("move_linear", node, absolute, position_mm, speed_mm_s)

    def stop_linear(self, node):
        _integer("节点", node, 0, 2**32 - 1)
        self.require_linear_motion()
        try:
            self._check(self.fn["stop_linear"](self.handle, node))
        except BenchError as error:
            raise BenchError(error.code, error.detail, "ID%d 停止" % node, True) from error

    def require_group_motion(self):
        if 'move_linear_group' in self.fn:
            return
        signatures = {
            'group_motion_abi_version': ([], C.c_uint32),
            'move_linear_group': ([C.c_void_p, C.c_uint32, C.c_uint32, C.c_double, C.c_double], C.c_int),
            'stop_linear_group': ([C.c_void_p, C.c_uint32], C.c_int),
        }
        pending = {}
        try:
            for suffix, (arguments, result) in signatures.items():
                function = getattr(self.lib, 'km3_ts5009_bench_' + suffix)
                function.argtypes, function.restype = arguments, result
                pending[suffix] = function
        except AttributeError as error:
            raise GroupMotionUnavailable('原生库缺少同组起动扩展；未提交，请更新整套台架工具') from error
        if pending['group_motion_abi_version']() != 1:
            raise GroupMotionUnavailable('同组起动扩展版本不匹配；未提交，请更新整套台架工具')
        self.fn.update(pending)

    def move_linear_group(self, nodes, absolute, position_mm, speed_mm_s):
        mask = _node_mask(nodes)
        if mask.bit_count() < 2:
            raise ValueError('同组起动至少要求两个不同节点')
        if not isinstance(absolute, (bool, int)) or absolute not in (0, 1):
            raise ValueError('绝对标志必须为布尔值或整数 0、1')
        if any(isinstance(value, bool) or not isinstance(value, (int, float))
               for value in (position_mm, speed_mm_s)):
            raise ValueError('位置与速度必须为数字')
        self.require_group_motion()
        try:
            self._check(self.fn['move_linear_group'](self.handle, mask, int(absolute), position_mm, speed_mm_s))
        except BenchError as error:
            raise BenchError(error.code, error.detail, '同组起动', True) from error

    def stop_linear_group(self, nodes):
        mask = _node_mask(nodes)
        if not mask:
            raise ValueError('未选联停成员')
        self.require_group_motion()
        try:
            self._check(self.fn['stop_linear_group'](self.handle, mask))
        except BenchError as error:
            raise BenchError(error.code, error.detail, '组内联停', True) from error

    def toggle_group_brake(self, nodes):
        mask = _node_mask(nodes)
        if mask.bit_count() < 2:
            raise ValueError('组抱闸至少要求两个不同节点')
        if 'toggle_group_brake' not in self.fn:
            try:
                marker = self.lib.km3_ts5009_bench_group_brake_abi_version
                toggle = self.lib.km3_ts5009_bench_toggle_group_brake
            except AttributeError as error:
                raise GroupBrakeUnavailable('原生库缺少组抱闸扩展；未提交，请更新整套台架工具') from error
            marker.argtypes, marker.restype = [], C.c_uint32
            if marker() != 1:
                raise GroupBrakeUnavailable('组抱闸扩展版本不匹配；未提交，请更新整套台架工具')
            toggle.argtypes, toggle.restype = [C.c_void_p, C.c_uint32], C.c_int
            self.fn['toggle_group_brake'] = toggle
        try:
            self._check(self.fn['toggle_group_brake'](self.handle, mask))
        except BenchError as error:
            raise BenchError(error.code, error.detail, '组抱闸切换', True) from error

    def set_group_mechanical_zero(self, nodes, confirmation):
        mask = _node_mask(nodes)
        if mask.bit_count() < 2:
            raise ValueError('组机械零至少要求两个不同节点')
        _integer("确认", confirmation, 1, 1)
        suffix = 'set_group_mechanical_zero'
        if suffix not in self.fn:
            try:
                marker = self.lib.km3_ts5009_bench_group_mechanical_zero_abi_version
                setter = self.lib.km3_ts5009_bench_set_group_mechanical_zero
            except AttributeError as error:
                raise GroupMechanicalZeroUnavailable(
                    '原生库缺少组机械零扩展；未提交，请更新整套台架工具') from error
            marker.argtypes, marker.restype = [], C.c_uint32
            if marker() != 1:
                raise GroupMechanicalZeroUnavailable(
                    '组机械零扩展版本不匹配；未提交，请更新整套台架工具')
            setter.argtypes, setter.restype = [C.c_void_p, C.c_uint32, C.c_uint32], C.c_int
            self.fn[suffix] = setter
        try:
            self._check(self.fn[suffix](self.handle, mask, confirmation))
        except BenchError as error:
            raise BenchError(error.code, error.detail, '组机械零', True) from error

    def require_range(self):
        """Require the additive range ABI before creating a unified control session."""
        if "set_range_mm" in self.fn:
            return
        try:
            marker = self.lib.km3_ts5009_bench_range_abi_version
            setter = self.lib.km3_ts5009_bench_set_range_mm
        except AttributeError as error:
            raise BenchError(1001, "C ABI缺少物理软件范围扩展；请更新整套台架工具") from error
        marker.argtypes, marker.restype = [], C.c_uint32
        if marker() != 1:
            raise BenchError(1001, "物理软件范围扩展版本不匹配")
        setter.argtypes = [C.c_void_p, C.c_uint32, C.c_double, C.c_double]
        setter.restype = C.c_int
        self.fn["set_range_mm"] = setter

    def set_range_mm(self, nodes, minimum, maximum):
        mask = _node_mask(nodes)
        if not mask:
            raise ValueError("未选范围设置成员")
        if any(isinstance(value, bool) or not isinstance(value, (int, float))
               for value in (minimum, maximum)):
            raise ValueError("范围端点必须为数字")
        self.require_range()
        self._check(self.fn["set_range_mm"](self.handle, mask, minimum, maximum))

    def _read(self, suffix, handle=True):
        function = self.fn[suffix]
        prefix = [self.handle] if handle else []
        length = C.c_size_t()
        code = function(*prefix, None, 0, C.byref(length))
        if code != BUFFER or not 0 < length.value <= MAX_OUTPUT_CAPACITY:
            raise BenchError(code, "C ABI输出长度无效")
        # Only the pure output function is retried; actions and lifecycle calls
        # are never repeated. A fresh snapshot can grow between ABI calls.
        for _ in range(MAX_OUTPUT_READS):
            capacity = length.value
            buffer = C.create_string_buffer(capacity)
            code = function(*prefix, buffer, capacity, C.byref(length))
            if code == BUFFER:
                if not capacity < length.value <= MAX_OUTPUT_CAPACITY:
                    raise BenchError(code, "C ABI输出长度无效")
                continue
            if code:
                raise BenchError(code, "C ABI输出读取失败")
            if not 0 < length.value <= capacity or buffer.raw[length.value - 1] != 0:
                raise BenchError(code, "C ABI输出长度无效")
            return buffer.raw[:length.value - 1].decode("utf-8")
        raise BenchError(BUFFER, "C ABI输出读取重试次数已耗尽")

    def _check(self, code):
        if code:
            detail = self._read("last_error", False)
            raise BenchError(code, detail)

    def snapshot(self):
        return json.loads(self._read("snapshot_json"))

    def refresh(self, node, full=True):
        _integer("节点", node, 0, 2**32 - 1)
        if not isinstance(full, (bool, int)) or full not in (0, 1):
            raise ValueError("完整刷新必须为布尔值或整数 0、1")
        try:
            self._check(self.fn["refresh"](self.handle, node, int(full)))
        except BenchError as error:
            raise BenchError(error.code, error.detail, "ID%d 状态采集" % node) from error

    def require_peer_sampling(self):
        """Require both peer exports and marker 1, without creating a handle."""
        suffix = 'refresh_peer_sample'
        if suffix not in self.fn:
            location = getattr(self, 'library_path', '当前TS5009共享库')
            outcome = '本次未采集' if hasattr(self, 'handle') else '未创建控制会话'
            remedy = '；' + outcome + '。请更新整套台架工具，并核对 --ts5009-library 指向同版共享库：' + location
            try:
                marker = self.lib.km3_ts5009_bench_peer_sample_abi_version
                sampler = self.lib.km3_ts5009_bench_refresh_peer_sample
            except AttributeError as error:
                raise MaintenanceUnavailable('原生库缺少完整旁台采集扩展（须有 peer_sample_abi_version 与 refresh_peer_sample）' + remedy) from error
            marker.argtypes, marker.restype = [], C.c_uint32
            version = marker()
            if version != 1:
                raise MaintenanceUnavailable('旁台采集扩展版本不匹配（需要 1，实际 %s）' % version + remedy)
            sampler.argtypes, sampler.restype = [C.c_void_p, C.c_uint32, C.c_uint32], C.c_int
            self.fn[suffix] = sampler

    def refresh_peer_sample(self, node, field):
        """One bounded read of an idle peer; native owns safety admission."""
        _integer("节点", node, 1, 32)
        _integer("采集字段", field, 0, 3)
        self.require_peer_sampling()
        try:
            self._check(self.fn['refresh_peer_sample'](self.handle, node, field))
        except BenchError as error:
            raise BenchError(error.code, error.detail, "ID%d 旁台采集" % node) from error

    def action(self, node, action, delta=0, speed=0, confirmation=0):
        _integer("节点", node, 0, 2**32 - 1)
        _integer("动作", action, 0, 2**32 - 1)
        _integer("位移", delta, -(2**63), 2**63 - 1)
        _integer("速度", speed, 0, 2**32 - 1)
        _integer("确认", confirmation, 0, 2**32 - 1)
        if (action in MAINTENANCE_ACTIONS and
                getattr(self, "maintenance_abi_version", 0) != MAINTENANCE_ABI_VERSION):
            raise MaintenanceUnavailable("TS5009 原生库缺少兼容的维护扩展；未提交，请更新整套台架工具")
        try:
            self._check(self.fn["action"](self.handle, node, action, delta, speed, confirmation))
        except BenchError as error:
            name = {1: "停止", 2: "使能", 3: "抱闸刹住", 4: "抱闸释放", 5: "点动", 6: "回原点", 7: "清错", 8: "机械设零", 9: "会话设零", 10: "抱闸切换"}.get(action, "动作%d" % action)
            raise BenchError(error.code, error.detail, "ID%d %s" % (node, name), True) from error

    def close(self):
        if self.closed:
            if self.close_error is not None:
                raise self.close_error
            return self.close_result, self.exit_report
        self.close_result, self.exit_report, self.close_error = None, None, None
        try:
            self.close_result = self.fn["close"](self.handle)
            self.exit_report = self.snapshot()
        except BaseException as error:
            self.close_error = error
        finally:
            try:
                destroyed = self.fn["destroy"](self.handle)
                self.close_result = self.close_result or destroyed
            except BaseException as error:
                if self.close_error is None:
                    self.close_error = error
            finally:
                self.handle = C.c_void_p()
                self.closed = True
        if self.close_error is not None:
            raise self.close_error
        return self.close_result, self.exit_report
