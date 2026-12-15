"""机身抬降双轴中文 TUI；只调用 C ABI，不访问 CAN 或 USB。"""
from __future__ import annotations
import sys
import select
import math
import time
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from .errors import (error_text, explain_message, exception_text, exception_diagnostic,
                     action_name, fault_summary, clear_result_text, mechanical_origin_result)

_tools = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(_tools / "hwtui"))
from tui import TuiApp, fit  # noqa: E402
import tui  # noqa: E402
from .abi import (Backend, ENABLE, STOP, DISABLE, ZERO, RESET, REVIEW_ABS, REVIEW_REL,
                  EXECUTE, CALIBRATE, MECHANICAL_ZERO, ACK, ENABLE_WITH_CAPTURE,
                  MECHANICAL_ZERO_WITH_CAPTURE)  # noqa: E402

_STARTUP_LABELS = {
    "min_mm": "A 最小 mm", "max_mm": "A 最大 mm",
    "min_deg": "B 最小度", "max_deg": "B 最大度",
    "mm_per_rev": "A mm/电机轴转",
    "kp": "B Kp",
    "kd": "B Kd",
    "max_speed_rad_s": "B旧配置兼容字段（原生位置不用）",
    "torque_limit_nm": "B 扭矩门限 N·m",
    "node_a": "A 启动绑定偏好ID（不写电机）",
    "joint_b": "B 启动绑定偏好ID（不写电机）",
}


from .parameters import ParameterWorkflow


class BenchApp(ParameterWorkflow, TuiApp):
    title = "机身抬降双轴台架"
    log_rows = 5

    @property
    def message(self):
        return self._message

    @message.setter
    def message(self, text):
        self._message = explain_message(text)

    def _diagnostic(self, exc, operation):
        record = exception_diagnostic(exc, operation)
        self.diagnostic_records.append(record)
        del self.diagnostic_records[:-64]
        logger = getattr(self, 'logger', None)
        if logger:
            try:
                logger.record('diagnostic', diagnostic=record)
            except Exception:
                pass  # The separate log guard still owns logger failures.
        return exception_text(exc)

    def _record(self, event, **fields):
        if self.logger:
            try:
                if self.logger.record(event, **fields) is False:
                    self.log_error = '日志写入异常；请保留原始日志'
            except Exception as exc:
                self.diagnostic_records.append(exception_diagnostic(exc, 'record'))
                self.log_error = '日志写入异常；请保留原始日志'

    def __init__(self, settings, backend_factory, mock=False, discovery_factory=None, async_backend=False, **kwargs):
        super().__init__(poll_ms=30, **kwargs)
        self._parameters_init()
        self.diagnostic_records = []
        self.logger = None
        self.log_error = ''
        self.intent_seq = 0
        self.settings, self.backend_factory, self.mock = settings, backend_factory, mock
        self.backend = None
        self._startup_capture_owner = None
        self._startup_capture_attempted = False
        self._startup_capture_cancelled = False
        self.startup_acquisition_state = 'idle'
        self.startup_acquisition_pending = None
        self.startup_acquisition_started = 0.
        self._startup_capture_waiting_announced = False
        self.startup_acquisition_ticket = 0
        self.discovery_factory = discovery_factory
        self.async_backend = async_backend
        self.discovery = self.discovery_snap = None
        self.discovery_state = "idle"
        self.discovery_cancelled = False
        self.discovery_cancel_error = 0
        self.discovery_cancel_attempts = 0
        self.candidates = [[], []]
        self.selected_ids = [None, None]
        self.candidate_cursor = [None, None]
        self.pool = None
        self.task = self.task_kind = None
        self.usb_settling = threading.Event()
        self.interrupt_requested = False
        self.suspend_requested = False
        self.stop_when_open = False
        self.stop_axes_when_open = set()
        self.axis = 0
        self.view = "discovery" if discovery_factory else "startup"
        self.editor = ""
        self.edit_action = None
        self.step = [0.1, 0.2]
        # A is a physical linear speed. Do not carry legacy 15 motor rpm into
        # the new mm/s input; its former 4 mm/rev default was 1 mm/s.
        self.native_positions = {}
        self.speed = [1.0, 1.0]
        self.snaps = [None, None]
        self.fault_statuses = [None, None]
        self.clear_pending = [None, None]
        self.clear_result = ['', '']
        self.connection_state = 'not_connected'
        self.connection_message = '尚未连接'
        self.diagnostics = [None, None]
        self.motions = [None, None]
        self.pending_review = False
        self.review_request = None
        self.move_intent = None
        self.motion_targets = {}
        self.abandoned_reviews = {}
        self.dual_mode = False
        self.confirm_stage = 0
        self.confirm_action = None
        self.confirm_axis = None
        self.exiting = False
        self.exit_ready = False
        self.exit_message = ""
        self.exit_action_message = ""
        self.release_started = False
        self.exit_receipt = ""
        self.disable_pending = [None, None]
        self.message = "等待自动发现；JSON ID 不是连接证据，g 查看参数" if discovery_factory else "请核对绑定和参数，Enter 确认后才打开模块"
        self.last_completed = [0, 0]
        # Baseline per accepted mechanical command; admission is not completion.
        self.mechanical_pending = [None, None]
        self.a_zero_completions = {}
        self.mechanical_result = ["未执行机械设零", "未执行机械设零"]
        self.zero_operations = [None, None]
        self.page_scroll = 0
        self.native_error = ""
        self.native_fault = False
        self.cleanup_failed = False
        self.backend_closed = False

    def _reset_startup_acquisition(self):
        """Arm one acquisition for this newly created control owner, not discovery."""
        self._startup_capture_owner = self.backend
        self._startup_capture_attempted = False
        self._startup_capture_cancelled = bool(self.exiting or self.stop_when_open or self.stop_axes_when_open)
        self.startup_acquisition_state = 'waiting'
        self.startup_acquisition_pending = None
        self.startup_acquisition_started = time.monotonic()
        self._startup_capture_waiting_announced = False
        self.startup_acquisition_ticket = 0

    def startup_capture_hint(self):
        state = self.startup_acquisition_state
        if state in ('waiting', 'submitted'):
            return '启动自动采集中；请等待本次结果'
        if state in ('failed', 'cancelled'):
            return '自动采集未完成；'+('D可手动重采全部B' if hasattr(self, 'working') else 'd可手动重采本B')
        return 'e使能或D手动重采' if hasattr(self, 'working') else 'e使能；d手动重采本B'

    def _startup_acquisition_blocked(self, reason, state='failed'):
        self._startup_capture_attempted = True
        self.startup_acquisition_state = state
        self._record('startup_acquisition_finished', source='startup', state=state,
                     reason=reason, admission_rc=None, ticket=self.startup_acquisition_ticket,
                     ids=sorted(self.working[1]) if hasattr(self, 'working') else [self.settings['joint_b']])
        self.message = '自动采集未执行：'+reason+'；不自动重试；'+('D可手动重采' if hasattr(self, 'working') else 'd可手动重采本B')

    def _automatic_startup_acquisition(self):
        if self._startup_capture_owner is not self.backend:
            self._reset_startup_acquisition()
        if self._startup_capture_attempted:
            return
        if self.exiting or self.release_started or self.native_fault or self._startup_capture_cancelled:
            self._startup_acquisition_blocked('停止、退出或通信异常已取消启动采集', 'cancelled')
            return
        state, fault = self.snaps[1], self.fault_statuses[1]
        if fault is not None and fault.transport_quarantined:
            self._startup_acquisition_blocked('USB/CAN通信已隔离，状态未知')
            return
        identity = self.settings['joint_b']
        if state.online and state.fresh:
            self._startup_capture_attempted = True
            self.startup_acquisition_state = 'satisfied'
            self._record('startup_acquisition_satisfied', source='startup', ids=[identity],
                         reason='current_control_feedback_fresh', feedback_us=[state.feedback_us])
            return
        if state.busy:
            if time.monotonic()-self.startup_acquisition_started >= 5:
                self._startup_acquisition_blocked('初始化等待超时，仍有主机在途操作')
            elif not self._startup_capture_waiting_announced:
                self._startup_capture_waiting_announced = True
                self._record('startup_acquisition_waiting', source='startup', ids=[identity],
                             reason='control_owner_busy', timeout_seconds=5)
                self.message = '等待控制初始化；随后自动采集B状态，不使能'
            return
        # A single-axis Backend has no all-B transaction. Existing DISABLE is
        # the one-FD capture, with no FC/enable; only new feedback can finish it.
        self._startup_capture_attempted = True
        self.startup_acquisition_ticket += 1
        baseline = self.backend.action_result(1, DISABLE)[0]
        prior_feedback = state.feedback_us
        previous_axis = self.axis
        try:
            self.axis = 1
            code = self._request(DISABLE, confirmations=2)
        except (RuntimeError, ValueError, OSError):
            self.startup_acquisition_state = 'failed'
            self._record('startup_acquisition_finished', source='startup', ids=[identity],
                         ticket=self.startup_acquisition_ticket, state='failed',
                         reason='native_admission_exception_result_unknown', admission_rc=None)
            raise
        finally:
            self.axis = previous_axis
        self._record('startup_acquisition_submitted', source='startup', ids=[identity],
                     ticket=self.startup_acquisition_ticket, action=DISABLE, baseline=baseline,
                     admission_rc=code, confirmations=2, interaction_policy='direct',
                     confirmations_semantics='legacy_abi_adapter')
        if code:
            self.startup_acquisition_state = 'failed'
            self.message = '自动采集未入队：'+error_text(code)+'；不自动重试；d可手动重采本B'
            return
        self.startup_acquisition_state = 'submitted'
        self.startup_acquisition_pending = dict(baseline=baseline, feedback_us=prior_feedback,
                                               started=time.monotonic(), ids=[identity],
                                               ticket=self.startup_acquisition_ticket)
        self.message = '正在自动采集B状态（一次FD，不使能）；等待本次实际反馈'

    def _poll_startup_acquisition(self):
        pending = self.startup_acquisition_pending
        if not pending or hasattr(self, 'working'):
            return
        sequence, result = self.backend.action_result(1, DISABLE)
        state = self.snaps[1]
        observed = bool(state.feedback_us > pending['feedback_us'] and state.online and state.fresh and not state.enabled)
        terminal = sequence > pending['baseline'] and (bool(result) or observed)
        expired = time.monotonic()-pending['started'] >= 5
        if not terminal and not expired:
            return
        self.startup_acquisition_pending = None
        self.startup_acquisition_state = 'satisfied' if terminal and not result and observed else 'failed'
        self._record('startup_acquisition_finished', source='startup', ids=pending['ids'],
                     ticket=pending['ticket'], action=DISABLE, state=self.startup_acquisition_state,
                     baseline=pending['baseline'], completion=sequence, result=result,
                     feedback_observed=observed, fresh=state.fresh, online=state.online,
                     enabled=state.enabled, timed_out=not terminal)
        self.message = ('启动自动采集完成；已取得本次失能反馈，不表示机械制动' if self.startup_acquisition_state == 'satisfied' else
                        '自动采集结果未知或失败；不自动重试；d可手动重采本B')

    def _native_failure(self, exc):
        """Keep ownership and a visible, latched motion lock after an unknown result."""
        self.native_fault = True
        self.native_error = "原生操作异常：%s；结果未知，禁止新运动；空格停止，q退出" % self._diagnostic(exc, 'native')
        self.pending_review = self.dual_mode = False
        for target in self.motion_targets.values():
            if target.get('state') in ('审阅中', '执行结果待确认'):
                target['state'] = '结果未知'
        self.review_request = None
        self.move_intent = None
        if hasattr(self, "review_state"):
            self.review_state = None
        if self.view in ("review", "review_wait", "edit", "mechanical") or (
                self.view == "confirm" and self.confirm_action not in (DISABLE, "release_unknown", "acquire_all_b")):
            self.view = "exit" if self.exiting else "main" if self.backend else "discovery"
            self.confirm_stage = 0
        if self.backend and not self.release_started and not self.backend_closed:
            # Each owner gets its own best-effort revocation. One broken
            # owner must not prevent revoking the healthy owner's ticket.
            models = [m for m in (0, 1) if self.working[m]] if hasattr(self, "working") else [2]
            for model in models:
                try:
                    code = self.backend.invalidate(model) if hasattr(self, "working") else self.backend.invalidate_review(model)
                    if code:
                        self.native_error += "；撤销审阅失败：%d" % code
                except (RuntimeError, ValueError, OSError) as revoke:
                        self.native_error += "；撤销审阅也失败：%s" % self._diagnostic(revoke, 'invalidate_review')
        self.message = self.native_error
        self.log.append(self.native_error)

    def _recovery_key_allowed(self, name, key, floor=False):
        if key in (3, 32) or name in ("q", " ", "x", "esc"):
            return True
        if floor and not self.exiting:
            return False
        if self.view in ("confirm", "mechanical"):
            return self.confirm_action in (DISABLE, "release_unknown", "acquire_all_b") and name in ("enter", "y")
        return name in ("tab", "1", "2", "up", "down", "d", "D", "u", "!", "?")

    def _floor_key_allowed(self, name, key):
        # Below the operational floor, only cancellation and stop/quit work.
        # No invisible confirmation may submit a frame.
        if self.cols < 39 or self.rows < 10:
            return key in (3, 32) or name in ("q", " ", "x", "esc")
        return self._recovery_key_allowed(name, key, floor=True)

    def discovery_allowed_actions(self):
        """One guard for discovery keys and their displayed action hints."""
        if self.backend or self.exiting:
            return frozenset()
        actions = set()
        if self.discovery or self.task_kind == "discovery":
            actions.add("cancel")
        if (not self.discovery or self._discovery_handoff_ready()) and not self.task:
            if self.discovery_state in ("results", "cancelled", "error"):
                actions.add("rediscover")
            s = self.discovery_snap
            if (self.discovery_state == "results" and not self.discovery_cancelled and
                    s and s.phase == 3 and (s.resources_closed or self._discovery_handoff_ready()) and not s.error):
                actions.add("select")
                if all(identity is not None for identity in self.selected_ids):
                    actions.add("open")
        return frozenset(actions)

    def hints(self):
        if self.release_started:
            return ["等待通信线程结束 / 已停止接纳新命令"]
        if self.view in ("help", "settings"):
            return ["上下/PgUp/PgDn 滚动", "Esc 返回", "? 帮助"]
        if self.view in ("confirm", "mechanical"):
            return ["热键直接提交", "Esc 返回", "? 帮助"]
        if self.view == "edit":
            return ["Enter 执行本台目标" if self.edit_action in (REVIEW_ABS, REVIEW_REL) else "Enter 保存",
                    "Esc 取消", "Tab 切电机"]
        if self.exiting:
            return (["u 释放通信/结果未知"] if self.release_eligible() else []) + ["Tab 切电机", "d 失能", "! 确认主机提示", "? 帮助"]
        if not self.backend:
            if self.discovery_factory:
                allowed = self.discovery_allowed_actions()
                hints = ["Tab 选类型", "上下 选ID"] if "select" in allowed else []
                if "open" in allowed:
                    hints += ["Enter 打开控制"]
                elif "select" in allowed:
                    hints += ["Enter 确认候选"]
                if "rediscover" in allowed:
                    hints += ["R 重新发现"]
                if "cancel" in allowed:
                    hints += ["Esc 取消发现"]
                return hints + ["g 参数", "? 帮助"]
            return ["Tab 选类型", "上下 选ID", "Enter 选择/打开", "g 参数", "? 帮助"]
        return ["Tab 选电机", "g 设置", "? 帮助"]

    def fit_hints(self, hints, mark, width):
        return fit(super().fit_hints(hints, mark, width).replace("keys", "键").replace("key", "键"), width)

    def run(self):
        self.log.append("台架已启动，终端尺寸 %d 行 %d 列" % (self.rows, self.cols))
        if not self._curses_usable():
            self._emit_plain(self.build())
            return 0
        try:
            return tui.curses.wrapper(self._main)
        finally:
            if self.pool:
                self.pool.shutdown(wait=False)
            if self.exit_ready and self.exit_receipt:
                print(self.exit_receipt, flush=True)

    def emit_summary(self):
        """Linear, read-only receipt. Never performs discovery or opens a backend."""
        from .render_views import detail, discovery_rows
        print("机身抬降 / " + ("模拟模式" if self.mock else "真实设备模式"))
        if self.backend:
            old = self.axis
            for i in (0, 1):
                self.axis = i
                print("\n".join(detail(self)))
            self.axis = old
        else:
            print("连接状态：待发现；配置 ID 不是已连接证据")
            print("A：SDK channel %d，CANopen 1M；B：SDK channel %d，ISO CAN FD 1M/5M" % (self.settings["channel_a"], self.settings["channel_b"]))
            print("A mm/转：%g（未校准）" % self.settings["mm_per_rev"])
            if self.discovery_snap:
                print("\n".join(discovery_rows(self)))
        print("状态：" + self.message)
        if self.native_error:
            print(self.native_error)
        print("通信资源释放中，已停止接纳新命令；停止状态与未确认命令结果仍未知。" if self.release_started else
              "停止：空格全部停止；x 当前停止。退出：q/Ctrl-C 走原生安全守卫。")
        print("交互终端启动可自动发现；--no-tui 提供中文逐行操作。")

    def run_plain(self):
        """Same transitions and guards in an append-only, keyboard-complete session."""
        from .render_views import action_rows, help_rows, settings_rows
        print("中文线性会话：每行输入一个键；热键直接执行，回车提交目标或参数，切换=Tab，停止=空格，返回=Esc。")
        print("A位移/B角度可输入 r 12；回车后直接提交执行。e/d/v/m/z/!直接提交当前台动作。")
        last_message = None
        try:
            self._running = True
            while self._running and not self.exit_ready:
                self.poll()
                if self.message != last_message:
                    print("状态：" + self.message, flush=True)
                    last_message = self.message
                if not select.select([sys.stdin], [], [], .03)[0]:
                    continue
                raw = sys.stdin.readline()
                if not raw:
                    if self.on_key("q", 3):
                        break
                    # EOF never bypasses close; signal/terminal can still request stops.
                    continue
                text = raw.rstrip("\r\n")
                aliases = {"": "enter", "回车": "enter", "切换": "tab", "返回": "esc", "停止": " ", "帮助": "?", "状态": "status", "上": "up", "下": "down"}
                name = aliases.get(text, text)
                if name == "status":
                    self.emit_summary()
                    continue
                if len(name) > 1 and name not in ("enter", "tab", "esc", "up", "down"):
                    pieces = text.split(maxsplit=1)
                    if len(pieces) == 2 and pieces[0] in ("r", "p", "a", "s", "c", "t", "n"):
                        self.dispatch_key(pieces[0], ord(pieces[0]))
                        for ch in pieces[1]:
                            self.dispatch_key(ch, ord(ch))
                        self.dispatch_key("enter", 10)
                    else:
                        print("无法识别；输入 帮助 查看按键。", flush=True)
                        continue
                elif self.dispatch_key(name, {"enter": 10, "tab": 9, "esc": 27, "up": -2, "down": -3}.get(name, ord(name) if len(name) == 1 else 0)):
                    break
                if self.view == "help":
                    print("\n".join(help_rows(self)))
                elif self.view == "settings":
                    print("\n".join(settings_rows(self)))
                elif self.view in ("confirm", "mechanical", "edit", "review", "review_wait"):
                    print("\n".join(action_rows(self)))
                else:
                    self.emit_summary()
        finally:
            self._running = False
            if self.pool:
                self.pool.shutdown(wait=False)
            if self.exit_ready and self.exit_receipt:
                print(self.exit_receipt, flush=True)
        return 0

    def _schedule(self, kind, function):
        if self.task is not None:
            return
        if self.pool is None:
            self.pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="lift-ui-io")
        self.task_kind = kind
        self.task = self.pool.submit(function)

    def _schedule_destroy(self, kind, destroy):
        # Resource destruction is the final boundary; no subsequent open is
        # implied. Successful discovery instead transfers the live owner.
        self._schedule(kind, destroy)

    def _discovery_handoff_ready(self):
        method = getattr(self.discovery, 'handoff_ready', None)
        return bool(callable(method) and method() is True)

    def _cancel_discovery_owner(self):
        self.discovery_cancel_attempts += 1
        code = self.discovery.cancel()
        self.discovery_cancel_error = code if code not in (0, 2002) else 0
        if self.discovery_cancel_error:
            self.message = "发现通信资源关闭失败（错误码%s）；资源仍保留，q 重试清理" % code
            self._record('discovery_cancel_failed', result=code)
        return code

    def _consume_discovery(self, create):
        return create(self.discovery)

    def _open_backend(self):
        if self.task or (self.discovery and not self._discovery_handoff_ready()):
            return
        self.connection_state = 'connecting'
        self.connection_message = '连接中，等待实际反馈'
        if self.async_backend:
            self.view = "opening"
            self.message = "正在后台打开控制会话；尚未使能，q 可请求安全关闭"
            self._schedule("backend", lambda: self._consume_discovery(self.backend_factory)
                           if self._discovery_handoff_ready() else self.backend_factory())
        else:
            try:
                self.backend = (self._consume_discovery(self.backend_factory)
                                if self._discovery_handoff_ready() else self.backend_factory())
                if self.discovery:
                    self.discovery.destroy()
                    self.discovery = None
                self._reset_startup_acquisition()
                self.view = "main"
                self.message = "通信会话已建立；连接中，等待实际反馈"
            except (ValueError, RuntimeError, OSError) as exc:
                self.connection_state = 'failed'
                self.connection_message = '连接失败；USB/CAN通信不可用'
                self.message = "打开失败：" + self._diagnostic(exc, 'open')
                self.log.append(self.message)

    def _collect_task(self):
        if self.task is None or not self.task.done():
            return
        task, kind = self.task, self.task_kind
        self.task = self.task_kind = None
        try:
            result = task.result()
            if kind == "discovery":
                self.discovery = result
                self.discovery_state = "scanning"
                if self.exiting or self.discovery_cancelled:
                    self._cancel_discovery_owner()
            elif kind == "discovery_destroy":
                self.discovery = None
                if self.exiting:
                    self.exit_ready, self._running = True, False
                else:
                    failed = self.discovery_snap and self.discovery_snap.phase == 5
                    self.discovery_state = "error" if failed else ("cancelled" if self.discovery_cancelled else "results")
                    self.view = "discovery"
                    self.message = ("发现失败，错误码 %d；资源已关闭，禁止打开控制，R 重新发现" % self.discovery_snap.error if failed else ("发现已取消且资源已关闭；未知 ID 不可绑定，R 重新发现" if self.discovery_cancelled else "发现资源已关闭；请选择已发现的电机，Enter 打开控制"))
            elif kind == "backend_destroy":
                self.backend = None
                self.exit_ready, self._running = True, False
            elif kind == "backend_release":
                self._release_result(result)
            elif kind == "backend":
                if self.discovery:
                    self.discovery.destroy()  # Only the UI thread retires this handle.
                self.discovery = None
                self.backend = result
                self._reset_startup_acquisition()
                self.view = "exit" if self.exiting else "main"
                self.connection_state = 'connecting'
                self.connection_message = '连接中，等待实际反馈'
                self.message = "通信会话已建立；连接中，等待实际反馈"
                self._record('session_owner_created', connection_state='connecting', feedback_ready=False)
                if self.exiting or self.stop_when_open:
                    self.backend.stop_all()
                elif self.stop_axes_when_open:
                    for axis in self.stop_axes_when_open:
                        self.backend.request(axis, STOP)
                self.stop_when_open = False
                self.stop_axes_when_open.clear()
        except Exception as exc:
            if kind in ("backend_release", "backend_destroy", "discovery_destroy"):
                self.cleanup_failed = True
                self.exit_action_message = self.message = "通信资源释放异常：%s；结果未知，句柄仍保留；q 重试清理，请保留日志" % self._diagnostic(exc, kind)
                self.log.append(self.message)
                # Never reinterpret a failed release/destroy as a successful exit.
                return
            if self.backend:
                self._native_failure(exc)
                return
            # Keep diagnostics bounded and outside the raw SDK stream.
            self.discovery_state = "error"
            self.connection_state = 'failed'
            self.connection_message = '连接失败；USB/CAN通信不可用'
            self.view = "discovery" if self.discovery_factory else "startup"
            self.message = "连接失败：%s；请保存会话日志，R 重新发现" % self._diagnostic(exc, kind)
            self.log.append(self.message)
            if self.exiting and not self.backend:
                if kind == "backend" and self.discovery:
                    self.discovery_cancelled = True
                    self._cancel_discovery_owner()
                elif not self.discovery:
                    self.exit_ready, self._running = True, False

    def _begin_discovery(self):
        if self.task or self.backend or (self.discovery and not self._discovery_handoff_ready()):
            return
        retained = self.discovery if self._discovery_handoff_ready() else None
        self.discovery_cancelled = False
        self.discovery_cancel_error = 0
        self.discovery_state, self.view = "loading", "discovery"
        self.discovery_snap = None
        self.candidates, self.selected_ids, self.candidate_cursor = [[], []], [None, None], [None, None]
        self.settings["node_a"] = self.settings["joint_b"] = 0
        self.message = "发现中：A 有界只读扫描；B 自动全通道FD发现"
        self._schedule("discovery", retained.restart if retained else self.discovery_factory)

    def _poll_discovery(self):
        if not self.discovery or self.task_kind in ("discovery_destroy", "backend"):
            return
        s = self.discovery.poll()
        self.discovery_snap = s
        candidates = [[(n.node_id, "SDO 1000:00 / Profile402") for n in s.nodes if n.state == 2],
                      [(j.joint_id, "匹配 MSGID%d / 失能已确认" % j.msgid if j.disable_confirmed else "状态观察 MSGID%d / 非失能确认" % j.msgid) for j in s.joints if j.observed]]
        for i, values in enumerate(candidates):
            self.candidates[i] = values
            identities = [v[0] for v in values]
            if self.candidate_cursor[i] not in identities:
                self.candidate_cursor[i] = identities[0] if identities else None
            complete = s.a_complete if i == 0 else s.b_complete
            if complete and len(identities) == 1:
                self.selected_ids[i] = identities[0]
            elif self.selected_ids[i] not in identities:
                self.selected_ids[i] = None
        if s.phase == 3 and not s.error and self._discovery_handoff_ready():
            if self.discovery_state != "results":
                self.message = "发现完成；通信资源保留，Enter 打开控制；R 复用通道重新发现"
            self.discovery_state = "results"
        elif s.phase in (3, 4, 5) and s.resources_closed:
            self.discovery_state = "closing"
            if s.phase == 4:
                self.discovery_cancelled = True
            if s.phase == 5:
                self.message = "发现失败，错误码 %d；正在释放资源，禁止打开控制" % s.error
            self._schedule_destroy("discovery_destroy", self.discovery.destroy)

    def _discovery_key(self, name):
        if self.task_kind == "backend":
            return False
        allowed = self.discovery_allowed_actions()
        if name == "R" and "rediscover" in allowed:
            self._begin_discovery()
        elif name in ("up", "down") and "select" in allowed:
            ids = [c[0] for c in self.candidates[self.axis]]
            if ids:
                old = ids.index(self.candidate_cursor[self.axis]) if self.candidate_cursor[self.axis] in ids else 0
                self.candidate_cursor[self.axis] = ids[(old + (1 if name == "down" else -1)) % len(ids)]
        elif name == "enter" and "select" in allowed:
            i = self.axis
            if self.selected_ids[i] != self.candidate_cursor[i] and self.candidate_cursor[i] is not None:
                self.selected_ids[i] = self.candidate_cursor[i]
                self.message = "%s 已选择 ID%d；再按 Enter 检查并打开控制" % ("AB"[i], self.selected_ids[i])
            elif "open" in allowed:
                self.settings["node_a"], self.settings["joint_b"] = self.selected_ids
                self._open_backend()
            else:
                self.message = "仍有电机 ID 未知或多候选未选择；不能打开双轴会话。Tab 切类型后选择，R 重新发现"
        return False

    def _emit_plain(self, grid):
        sys.stderr.write("输出不是可交互 TTY，仅显示一帧（%d 行 %d 列）\n" % (grid.rows, grid.cols))
        sys.stdout.write("\n".join(line.rstrip() for line in grid.to_lines()) + "\n")
        sys.stdout.flush()

    def dispatch_key(self, name, key):
        try:
            return self._dispatch_key(name, key)
        except (RuntimeError, ValueError, OSError) as exc:
            self._native_failure(exc)
            return False

    def _dispatch_key(self, name, key):
        if self.exit_ready:
            return True
        if self.cleanup_failed:
            if name == "q" or key == 3:
                self.cleanup_failed = False
                if self.backend_closed:
                    return self._finish_close()
                if self.discovery:
                    self._schedule_destroy("discovery_destroy", self.discovery.destroy)
                    return False
                if self.release_started:
                    self._poll_release()
                    return False
            else:
                return False
        if self.release_started or self.task_kind == "backend_destroy":
            # ctypes calls release the GIL. ReleaseUnknown/Shutdown owns the
            # native mutator boundary until its future completes; do not race
            # it with Close, StopAll, Request, action-result queries or Destroy.
            # Admission already required disabled A + B FD barrier/no host work.
            self.message = "通信资源释放中，已停止接纳新命令；等待线程结束，结果仍未知"
            return False
        if key == 26:
            self.suspend_requested = True
            return False
        # Stop keys precede all editors, pages and confirmations. Never delegate
        # first to TuiApp.focused_form (its default order consumes edit characters).
        if key == 32 or name == " ":
            self._startup_capture_cancelled = True
            if self.backend:
                self._abandon_mechanical()
                code = self.backend.stop_all()
                self._cancel("已请求两轴停止；请观察两轴反馈，软件停止尚需确认" if not code else
                             "全部停止请求未全部受理；错误码%d，逐台结果未知/待核对" % code)
            else:
                if self.task_kind == "backend":
                    self.stop_when_open = True
                    self._cancel("控制会话仍在打开；完成后立即请求两轴停止")
                else:
                    if self.discovery and self.task_kind not in ("discovery_destroy", "backend"):
                        self._cancel_discovery_owner()
                    if self.discovery or self.task_kind == "discovery":
                        self.discovery_cancelled = True
                    self._cancel("取消发现中：等待在途调用结束及资源关闭；尚未建立控制会话" if self.discovery_cancelled else "尚未建立控制会话，无运动请求")
            return False
        if name == "x":
            self._startup_capture_cancelled = True
            if self.backend:
                self._abandon_mechanical(self.axis)
                code = self.backend.request(self.axis, STOP)
                self._cancel("已请求当前轴停止" if not code else "本台停止请求未受理；错误码%d，物理结果未知/待核对" % code)
            else:
                if self.task_kind == "backend":
                    self.stop_axes_when_open.add(self.axis)
                    self._cancel("控制会话仍在打开；完成后立即请求当前轴停止")
                else:
                    self._cancel("尚未建立控制会话，无当前轴运动请求")
            return False
        if (self.cols < 60 or self.rows < 20) and not self._floor_key_allowed(name, key):
            self.message = "终端过小；39列10行起可处理退出确认，空格/x停止、q退出"
            return False
        if self.native_fault and not self._recovery_key_allowed(name, key):
            self.message = self.native_error
            return False
        return self.on_key(name, key)

    def _cancel(self, message):
        self.parameter_kind = self.parameter_key = None
        code = self._abandon_review(message)
        if code:
            message += "；原生审阅撤销失败（%d），界面不执行" % code
        self.page_scroll = 0
        self.editor, self.edit_action = "", None
        self.pending_review = False
        self.confirm_stage = 0
        self.confirm_axis = None
        self.view = "exit" if self.exiting else ("main" if self.backend else ("discovery" if self.discovery_factory else "startup"))
        self.message = message
        self.log.append(message)

    def _abandon_review(self, reason='cancel_or_state_change'):
        if self.move_intent is not None:
            self._record('move_intent_cancelled', intent=self.move_intent, reason=reason)
            target = self.motion_targets.get(self.move_intent['key'])
            if target:
                target['state'] = '已撤销'
        self.move_intent = None
        pending = self.review_request
        self.review_request = None
        self.pending_review = False
        if not pending or not self.backend or self.release_started:
            return 0
        axis, action, baseline, _, _ = pending
        try:
            sequence, _ = self.backend.action_result(axis, action)
        except (RuntimeError, ValueError, OSError) as exc:
            self._native_failure(exc)
            return 2004
        if sequence <= baseline:
            # A late completion must not be mistaken for a later request in
            # the same retained result slot.
            self.abandoned_reviews[(axis, action)] = baseline
        return self.backend.invalidate_review(axis)

    @staticmethod
    def _execute_blocker(s):
        if s.fault:
            return "故障或安全锁存未解除，请先处理状态后重新审阅"
        if not s.online or not s.fresh:
            return "反馈过期或未知，请恢复新鲜反馈后重新审阅"
        if s.alarm:
            return "主机提示待确认：!仅确认主机提示，不清电机报警；核对后重新审阅"
        if not s.enabled:
            return "电机未使能，请确认状态后重新审阅"
        if s.busy:
            return "轴线程正处理请求，请等待后重新审阅"
        if not s.review_ready:
            return "审阅已失效，请重新审阅"
        return None

    def _request(self, action, value=0, confirmations=0):
        if self._parameter_blocked(self._parameter_current(), action):
            return
        if not self.backend:
            return
        if self.release_started:
            self.message = "通信资源释放中，已停止接纳新命令；结果仍未知"
            return 2002
        fault = self.fault_statuses[self.axis]
        snap = self.snaps[self.axis]
        if self.clear_pending[self.axis] is not None and action not in (STOP, DISABLE, ACK):
            self.message = '本台手动清错仍在途；等待实际结果，不重复提交'
            return 2002
        if action not in (STOP, DISABLE, ACK) and (
                (fault is not None and fault.transport_quarantined) or
                (snap is not None and not snap.online and snap.error in (2001,2003,2004) and
                 not (action == ENABLE_WITH_CAPTURE and snap.error in (2001,2004)))):
            reason = 'USB/CAN通信不可用，设备状态未知' if fault is not None and fault.transport_quarantined else '设备反馈不可用，状态未知'
            self.message = reason + ('（代码%d）' % snap.error if snap is not None and snap.error else '') + '；本次未提交，请先核对或采集状态'
            self._record('request_blocked_transport', model=self.axis,
                         id=self.settings['joint_b' if self.axis else 'node_a'], action=action,
                         cached_error=snap.error if snap else None, admission_rc=None)
            return 2001
        if action in (ENABLE, ENABLE_WITH_CAPTURE, REVIEW_ABS, REVIEW_REL, EXECUTE) and fault is not None and fault.valid and fault.fresh and fault.motion_blocked:
            self.message = fault_summary(fault, self.axis)+'；v 手动清错；本次未提交（2005）'
            self._record('request_blocked_device_alarm', model=self.axis,
                         id=self.settings['joint_b' if self.axis else 'node_a'], action=action,
                         active_alarm=fault.active_alarm, warning=fault.warning,
                         error_register=fault.error_register, last_device_error=fault.last_device_error,
                         fault_bits=fault.fault_bits, admission_rc=None)
            return 2005
        if action in (ENABLE, ENABLE_WITH_CAPTURE) and fault is not None and fault.valid and (fault.device_fault or fault.active_alarm or fault.motion_blocked):
            self.message = fault_summary(fault, self.axis)+'；v 手动清错；普通e不清故障（2005）'
            self._record('request_blocked_device_alarm', model=self.axis,
                         id=self.settings['joint_b' if self.axis else 'node_a'], action=action,
                         valid=fault.valid, fresh=fault.fresh, active_alarm=fault.active_alarm,
                         last_device_error=fault.last_device_error, fault_bits=fault.fault_bits, admission_rc=None)
            return 2005
        if any(value is not None for value in self.mechanical_pending) and action != STOP:
            self.message = "机械设零结果待确认；请等待轴线程，空格/x 可停止"
            if self.exiting and action == DISABLE:
                self.exit_action_message = self.message = "失能未提交：机械设零仍在途（2002）；不会自动重试"
            return 2002
        baseline = None
        if action in (MECHANICAL_ZERO, MECHANICAL_ZERO_WITH_CAPTURE):
            code = self.backend.invalidate_review(2)
            if code:
                self.message = "机械设零未提交：取消旧审阅失败，错误码 %d" % code
                if action == MECHANICAL_ZERO_WITH_CAPTURE:
                    self.message += "；本次未发送EF"
                return code
            self.pending_review = self.dual_mode = False
            self.review_request = None
            for snap in self.snaps:
                if snap:
                    snap.review_ready = 0
            if action == MECHANICAL_ZERO_WITH_CAPTURE:
                baseline = self.backend.zero_operation(self.axis).operation_seq
            else:
                baseline, _ = self.backend.action_result(self.axis, MECHANICAL_ZERO)
        if action == DISABLE:
            baseline, _ = self.backend.action_result(self.axis, DISABLE)
        if action == RESET:
            baseline, _ = self.backend.action_result(self.axis, RESET)
        code = self.backend.request(self.axis, action, value, self.speed[self.axis], confirmations)
        self.message = "请求已受理，等待轴线程结果" if not code else ("[%s] ID%d %s未入队：%s" %
            ("AB"[self.axis], self.settings['joint_b' if self.axis else 'node_a'], action_name(action),
             error_text(code, 'mechanical_zero' if action == MECHANICAL_ZERO and self.axis == 0 else 'admission', self.snaps[self.axis])))
        if action == DISABLE:
            label = "[%s] ID%d" % ("AB"[self.axis], self.settings["joint_b" if self.axis else "node_a"])
            self.message = (label + " 失能已入队；等待轴线程，尚非失能确认" if not code else
                            label + " 失能未提交，错误码 %d；本次未发帧，不自动重试" % code)
            if not code:
                self.disable_pending[self.axis] = baseline
            if self.exiting:
                self.exit_action_message = self.message
        if action == EXECUTE and code == 2005:
            snap = self.backend.snapshot(self.axis)
            self.snaps[self.axis] = snap
            reason = self._execute_blocker(snap) or "审阅已失效或状态变化，请重新审阅"
            self.message = "未入队：%s（2005）" % reason
        if action == RESET:
            if not code:
                self.clear_pending[self.axis] = dict(baseline=baseline, started=time.monotonic())
                self.clear_result[self.axis] = self.message = '手动清错已入队；等待本台实际设备结果'
            self._record('manual_clear_submitted', model=self.axis,
                id=self.settings['joint_b' if self.axis else 'node_a'], action=RESET,
                baseline=baseline, admission_rc=code, reenables=bool(self.axis))
        if action in (MECHANICAL_ZERO, MECHANICAL_ZERO_WITH_CAPTURE):
            if not code:
                if self.axis == 0:
                    self.a_zero_completions.pop(self._parameter_current(), None)
                self.mechanical_pending[self.axis] = (dict(baseline=baseline, started=time.monotonic(),
                                                         sequence=None, cancelled=False)
                                                     if action == MECHANICAL_ZERO_WITH_CAPTURE else baseline)
                self.mechanical_result[self.axis] = "机械设零已入队；等待轴线程与零点读回"
                self.message = self.mechanical_result[self.axis]
            else:
                if action == MECHANICAL_ZERO_WITH_CAPTURE:
                    self.message = "机械设零未入队，错误码 %d；本次未发送EF，不自动重试" % code
                self.mechanical_result[self.axis] = self.message
        if action in (ZERO, CALIBRATE):
            self.message += "；坐标/比例改变后，请重新核对当前软件范围；驱动器607D仍独立有效"
        self.log.append(self.message)
        return code

    def _abandon_mechanical(self, axis=None):
        for i in ((0, 1) if axis is None else (axis,)):
            if self.mechanical_pending[i] is not None:
                self.mechanical_result[i] = "机械设零已请求停止；结果未知，不自动重试"
                # B's retained operation is still authoritative after Stop,
                # cancel or quit. Never discard its sequence at cancellation.
                if i == 1 and isinstance(self.mechanical_pending[i], dict):
                    self.mechanical_pending[i]["cancelled"] = True
                    continue
            self.mechanical_pending[i] = None

    def _refresh_a_zero_receipt(self, key, snapshot):
        if key not in self.a_zero_completions:
            return
        old = self.receipts.get(key, '') if hasattr(self, 'receipts') else self.mechanical_result[0]
        if not old.startswith('机械原点已确认'):
            return
        text = mechanical_origin_result(snapshot)
        if hasattr(self, 'receipts'):
            self.receipts[key] = text
        else:
            self.mechanical_result[0] = text
        if self.message == old:
            self.message = text

    def _poll_mechanical_zero(self, pending):
        """Follow admission through the retained native receipt, never action15=0.

        A native SDK call may outlive the UI deadline. Keep the guard and the
        sequence until its real terminal publication; Stop/quit remain usable.
        """
        op = self.zero_operations[1]
        expired = time.monotonic() - pending["started"] >= 5
        if op.operation_seq <= pending["baseline"]:
            result = "机械设零已入队；等待本次操作序号，尚未确认FD或EF发送"
        else:
            if pending["sequence"] is None:
                pending["sequence"] = op.operation_seq
            if op.operation_seq != pending["sequence"]:
                result = "机械设零操作序号变化，结果未知；禁止重入，不自动重试"
            elif not op.active and op.stage == 6:
                self.mechanical_pending[1] = None
                if op.phase == 2 and op.ef_admitted and op.ef_phase == 2 and op.zero_readback_confirmed:
                    result = "机械零反馈已读回，保持失能；e重新使能，!确认报警；掉电保持待验证"
                elif not op.ef_admitted:
                    result = "机械设零结束，错误码 %d；本次未发送EF，不自动重试" % op.error
                    if op.fd_admitted and op.fd_phase == 4:
                        result += "；FD结果未知"
                else:
                    result = "EF结果未知，不重发；错误码 %d；请核对失能反馈，掉电保持待验证" % op.error
                self.mechanical_result[1] = self.message = result
                if self.exiting:
                    self.exit_action_message = result
                self.log.append(result)
                return
            else:
                stage = {0: "等待开始", 1: "请求已受理", 2: "等待FD失能采集",
                         3: "等待新鲜安全失能反馈", 4: "等待单次EF准入",
                         5: "等待EF严格匹配及零位读回", 6: "等待终态发布"}.get(op.stage, "阶段未知")
                phase = {0: "已受理", 1: "已发送", 2: "已确认", 3: "失败", 4: "结果未知"}
                fd = phase.get(op.fd_phase, "未知") if op.fd_admitted else "未准入"
                ef = phase.get(op.ef_phase, "未知") if op.ef_admitted else "未准入"
                result = "机械设零 #%d：%s；FD %s / EF %s" % (op.operation_seq, stage, fd, ef)
        if expired:
            result = "机械设零等待超时，结果未知；禁止重入，不重发；" + result
        if pending["cancelled"]:
            result = "已请求取消，等待操作终态；" + result
        self.mechanical_result[1] = result
        if self.view not in ("help", "settings") and not self.exiting:
            self.message = result

    def _set_speed(self, value):
        if value <= 0:
            raise ValueError()
        if self.axis == 1:
            self.message = "B原生位置模式不提供限速；s仅适用于A"
            return
        # A generation barrier cancels both frozen reviews and in-flight review
        # publication. It sends no CAN frame and never changes a running move.
        code = self.backend.invalidate_review(2)
        if code:
            self.message = "速度未修改：取消旧审阅失败，错误码 %d" % code
            return
        self.speed[self.axis] = value
        self.dual_mode = False
        for snap in self.snaps:
            if snap:
                snap.review_ready = 0
        self._cancel("速度已设置为 %g %s；两轴旧审阅失效，下次目标须重新审阅" %
                     (value, "mm/s" if self.axis == 0 else "度/秒"))

    def _review(self, action, value):
        if self._parameter_blocked(self._parameter_current()):
            return
        axis = self.axis
        key = (axis, action)
        if key in self.abandoned_reviews:
            # Invalidation can remove a queued review without a completion.
            # The worker sets busy while popping under the same mutex used by
            # invalidation and publication; idle means it cannot publish later.
            if self.backend.snapshot(axis).busy:
                self.message = "上次审阅尚在收尾；等待结束后才能重新审阅"
                return
            del self.abandoned_reviews[key]
        # Read only after the idle check so an old completion cannot arrive
        # between the baseline and admission of the next review.
        baseline, _ = self.backend.action_result(axis, action)
        if self._request(action, value) == 0:
            self.intent_seq += 1
            self.pending_review = True
            self.review_request = (axis, action, baseline, value, time.monotonic())
            key = (axis, self.settings['joint_b' if axis else 'node_a'])
            self.move_intent = dict(intent_id=self.intent_seq, generation=self.intent_seq,
                key=key, axis=axis, id=key[1], action=action, value=value, relative=action == REVIEW_REL,
                speed=self.speed[axis], speed_unit='mm/s' if axis == 0 else 'not_applicable_native_position',
                settings=dict(self.settings), settings_basis='startup_ui_config_cache_not_native_readback',
                ready=False, native_review_baseline=baseline)
            self.motion_targets[key] = dict(relative=action == REVIEW_REL, value=value,
                speed=self.speed[axis], state='审阅中')
            self.view = "review_wait"
            self._record('move_intent_submitted', intent=self.move_intent, admission_rc=0)
            self.message = "目标已提交，正在校验；Esc取消，空格停止"

    def _execute_direct_intent(self):
        intent = self.move_intent
        if not intent or not intent['ready']:
            return
        if (self.exiting or self.release_started or self.native_fault or self.view != 'review_wait' or self.cols < 60 or self.rows < 20 or
                self.axis != intent['axis'] or (self.axis == 0 and self.speed[self.axis] != intent['speed']) or
                self.settings != intent['settings']):
            self._cancel('本次目标已撤销；未执行')
            return
        snap = self.backend.snapshot(intent['axis'])
        self.snaps[intent['axis']] = snap
        if snap.busy:
            return  # Wait for review publication to finish, before the only execute admission.
        reason = self._execute_blocker(snap)
        if reason:
            self._cancel('目标未执行：'+reason)
            return
        target = self.motion_targets[intent['key']]
        target['absolute'] = snap.review_target
        # Consume the input authority before calling a mutator. A Busy or an
        # exception never retries this input, and repeated Enter/y has no power.
        self.move_intent = self.review_request = None
        self.pending_review = False
        self.view = 'main'
        target['state'] = '执行结果待确认'
        self._record('move_execute_attempt', intent=intent, native_review_target=snap.review_target,
                     native_review_speed=snap.review_speed)
        try:
            code = self._request(EXECUTE)
        except Exception:
            target['state'] = '结果未知'
            self._record('move_execute_unknown', intent=intent, reason='execute_exception')
            raise
        self._record('move_execute_submitted', intent=intent, native_review_target=snap.review_target,
            native_review_input_speed=snap.review_input_speed, native_review_speed=snap.review_speed,
            admission_rc=code)
        target['state'] = '被拒绝' if code else '执行已提交'
        if code:
            self.backend.invalidate_review(intent['axis'])
        else:
            self.message = '[%s] ID%d 目标已提交执行' % ('AB'[intent['axis']], intent['key'][1])

    def _confirm(self, action):
        fault = self.fault_statuses[self.axis]
        if action == ENABLE_WITH_CAPTURE and fault is not None and fault.valid and (fault.device_fault or fault.active_alarm or fault.motion_blocked):
            self.message = fault_summary(fault, self.axis)+'；v 手动清错；普通e不清故障'
            self._record('request_blocked_device_alarm', model=self.axis,
                         id=self.settings['joint_b' if self.axis else 'node_a'], action=action,
                         valid=fault.valid, fresh=fault.fresh, active_alarm=fault.active_alarm,
                         fault_bits=fault.fault_bits, admission_rc=None)
            return
        if action == RESET and fault is not None and fault.transport_quarantined:
            self.message = 'USB/CAN通信不可用；清错不能修复USB连接，本次未提交'
            return
        if action == RESET and self.clear_pending[self.axis] is not None:
            self.message = '本台手动清错仍在途；不重复提交'
            return
        self._abandon_review()
        self.exit_action_message = ""
        self.view = "exit" if self.exiting else "main"
        if action == "release_unknown":
            if self.release_eligible():
                self.release_started = True
                self.view = "exit"
                self.exit_action_message = self.message = "已请求释放通信；等待最终资源边界，结果仍未知"
                self._poll_release()
            else:
                self.message = "通信释放条件已变化；未提交，请等待主机在途操作结束"
        else:
            # The operator authorized direct commands for this session. Native
            # admission and actual result tracking still own every safety check.
            self._request(action, confirmations=2)

    def _update_connection(self, states, faults):
        if not states:
            return
        failed = any(f is not None and f.transport_quarantined for f in faults)
        connected = [bool(s.online and s.fresh) for s in states]
        state = 'failed' if failed else 'ready' if all(connected) else 'partial' if any(connected) else 'connecting'
        text = {'failed':'USB/CAN通信不可用；运动状态未知，请检查连接后退出重开',
                'ready':'设备反馈已连接；活动报错与使能状态见当前台',
                'partial':'部分电机反馈可用；其余台连接中或状态未知',
                'connecting':'连接中，等待实际设备反馈'}[state]
        if state != self.connection_state:
            self.connection_state, self.connection_message = state, text
            self._record('connection_state_changed', state=state, feedback_ready=all(connected),
                         online=[bool(s.online) for s in states], fresh=[bool(s.fresh) for s in states],
                         cached_errors=[s.error for s in states])
            if self.view not in ('confirm','mechanical','edit') and (state == 'failed' or self.message.startswith('通信会话已建立')):
                self.message = text

    def _poll_manual_clear(self, axis):
        pending = self.clear_pending[axis]
        if pending is None:
            return
        sequence, result = self.backend.action_result(axis, RESET)
        terminal = False
        if sequence <= pending['baseline']:
            text = '手动清错仍在途；等待本次动作完成序号'
        elif result:
            terminal = True
            text = '手动清错未确认：'+error_text(result, 'special')+'；结果未知，不自动重试'
        else:
            text = clear_result_text(axis, self.snaps[axis], self.fault_statuses[axis], self.diagnostics[axis])
            terminal = text is not None and not self.snaps[axis].busy
            text = text or '清错动作已处理；等待新鲜设备状态确认，不重发'
        if not terminal and time.monotonic()-pending['started'] >= 5:
            text = '清错等待超时，结果未知；不重复提交，仍追踪本台终态'
        if text != self.clear_result[axis]:
            self.clear_result[axis] = text
            self._record('manual_clear_finished' if terminal else 'manual_clear_progress',
                model=axis, id=self.settings['joint_b' if axis else 'node_a'], action=RESET,
                baseline=pending['baseline'], completion=sequence, result=result, message=text,
                active_alarm=self.fault_statuses[axis].active_alarm if self.fault_statuses[axis] else None,
                warning=self.fault_statuses[axis].warning if self.fault_statuses[axis] else None,
                last_device_error=self.fault_statuses[axis].last_device_error if self.fault_statuses[axis] else None,
                fault_bits=self.fault_statuses[axis].fault_bits if self.fault_statuses[axis] else None)
            if self.axis == axis and self.view in ('main','exit','review_wait'):
                self.message = text
        if terminal:
            self.clear_pending[axis] = None

    def _close_pending(self):
        # Close only observes the native gate after its initial stop request.
        # It never probes FD or retries a physical operation. Poll promptly so
        # the operator's explicit disabled reply can satisfy B's 100 ms budget.
        if self.release_started:
            self._poll_release()
            return False
        code = self.backend.close()
        if not code:
            if isinstance(self.mechanical_pending[1], dict):
                # Close can finish between keyboard dispatch and the next tick.
                # Read the retained terminal before Destroy removes the handle.
                self.zero_operations[1] = self.backend.zero_operation(1)
                self._poll_mechanical_zero(self.mechanical_pending[1])
                if self.mechanical_pending[1] is not None:
                    self.exit_message = "关闭守卫已满足；机械零结果仍未知，等待操作终态"
                    return False
            return self._finish_close()
        if code not in (2002, 2004):
            self.exit_message = "关闭未确认：%s；保留界面和停止入口，请保存日志" % error_text(code, 'close')
        elif code == 2004:
            self.exit_message = "退出等待：运动状态未知；普通关闭尚未满足，B 无周期读取；"+error_text(code, 'close')
        elif self.snaps[1] and self.snaps[1].enabled:
            self.exit_message = "退出等待：B 仍使能，保持线程继续；切 B 按 d 失能"
        else:
            self.exit_message = "退出等待：仍有轨迹、主机操作或关闭观测未满足；空格/x 可停止"
        # A refresh must not replace a confirmation or an admission failure.
        if self.view == "exit":
            self.message = self.exit_action_message or self.exit_message
        return False

    def release_eligible(self):
        m = self.motions[1]
        return bool(self.backend and self.exiting and not self.release_started and
                    m and m.resource_release_eligible)

    def _finish_close(self):
        self.backend_closed = True
        if self.async_backend or not self.mock:
            self._schedule_destroy("backend_destroy", self.backend.destroy)
            self.message = "正在后台释放控制会话资源"
            return False
        try:
            self.backend.destroy()
        except (RuntimeError, ValueError, OSError):
            self.cleanup_failed = True
            raise
        self.backend = None
        self.exit_ready, self._running = True, False
        return True

    def _poll_release(self):
        if self.task is not None:
            return
        if self.async_backend:
            self._schedule("backend_release", lambda: self.backend.release_unknown(2))
        else:
            self._release_result(self.backend.release_unknown(2))

    def _release_result(self, code):
        if code == 0:
            self.exit_receipt = "通信资源已释放并退出；停止状态未知，未确认命令结果仍未知，请保留会话日志。"
            self.log.append(self.exit_receipt)
            self._finish_close()
        elif code == 2002:
            self.exit_action_message = self.message = "通信资源释放中，已停止接纳新命令；等待线程结束，结果仍未知"
        else:
            self.release_started = False
            self.exit_action_message = self.message = "通信释放未受理，错误码 %d；结果仍未知，不自动重试" % code

    def on_key(self, name, key):
        if self.exit_ready:
            return True
        if key == 3 or name == "q":
            if not self.backend:
                if self.discovery or self.task:
                    self.exiting = True
                    self.discovery_cancelled = True
                    if self.discovery and self.task_kind not in ("discovery_destroy", "backend"):
                        self._cancel_discovery_owner()
                    if not self.discovery_cancel_error:
                        self.message = "安全退出：等待发现/连接资源关闭"
                    return False
                return True
            if not self.exiting:
                self.exiting = True
                self._abandon_mechanical()
                code = self.backend.stop_all()
                self.exiting = True
                self.dual_mode = False
                self._cancel("已请求安全退出，已取消待执行的审阅和输入" if not code else
                             "全部停止请求未全部受理；错误码%d，逐台结果未知/待核对" % code)
                if code:
                    self.exit_action_message = self.message
            self.exiting, self.view = True, "exit"
            return self._close_pending()
        if self.exiting:
            # This gate precedes every editor/review/confirmation page. Native
            # admission enforces the same rule for callers bypassing the UI.
            if name == "d":
                if self.release_started:
                    self.message = "通信资源释放中；不再提交失能操作"
                    return False
                self._confirm(DISABLE)
                return False
            if name == "u":
                if self.release_eligible():
                    self._confirm("release_unknown")
                else:
                    self.message = "尚不允许释放通信：须满足原生线程/资源边界且无主机在途操作；结果仍未知"
                return False
            if name == "!":
                self._request(ACK)
                return False
            if name == "?":
                self.view = "help"
                return False
            disable_enter = (name in ("enter", "y") and self.view == "confirm"
                             and self.confirm_action in (DISABLE, "release_unknown"))
            if name not in ("esc", "tab", "1", "2") and not disable_enter:
                self.message = "安全退出中禁止新运动和参数操作；仅可停止、切轴、! 确认主机提示、d 失能"
                return False
        if self._parameter_key_event(name, key):
            return False
        if name == "esc":
            if not self.backend and self.view == "discovery" and (self.discovery or self.task_kind == "discovery"):
                self.discovery_cancelled = True
                if self.discovery and self.task_kind not in ("discovery_destroy", "backend"):
                    self._cancel_discovery_owner()
                self.message = "正在取消发现并关闭资源；已请求的FD结果见发现状态"
                return False
            if isinstance(self.mechanical_pending[1], dict):
                self._abandon_mechanical(1)
                self.backend.request(1, STOP)
                self._cancel("机械设零已请求取消；等待操作终态，已准入命令不能撤回，不自动重试")
            else:
                self._cancel("已取消当前输入")
            return False
        if name == "tab" or (name in ("1", "2") and (self.exiting or self.view != "edit")):
            if self.view in ("confirm", "mechanical"):
                self.message = "确认对象已锁定；先 Esc 取消，再切换电机"
                return False
            self.axis = (1 - self.axis) if name == "tab" else int(name) - 1
            self._cancel("当前操作轴：" + ("B（度）" if self.axis else "A（mm）"))
            return False
        if self.view in ("help", "settings") and name in ("up", "down", "pgup", "pgdn"):
            self.page_scroll = max(0, self.page_scroll + ({"up": -1, "down": 1, "pgup": -8, "pgdn": 8}[name]))
            return False
        if name == "?":
            if self.pending_review:
                self._abandon_review()
            self.page_scroll = 0
            self.view = "main" if self.view == "help" and self.backend else ("discovery" if self.view == "help" and self.discovery_factory else "help")
            return False
        if self.view == "help":
            return False
        if name == "i":
            self._abandon_review()
            self.page_scroll = 0
            self.view = 'main' if self.view == 'diagnostics' else 'diagnostics'
            return False
        if self.view == 'diagnostics':
            if name in ('up', 'down', 'pgup', 'pgdn'):
                self.page_scroll = max(0, self.page_scroll+{'up':-1,'down':1,'pgup':-8,'pgdn':8}[name])
            return False
        if name == "g":
            if self.pending_review:
                self._abandon_review()
            self.page_scroll = 0
            self.view = "settings"
            return False
        if self.view == "review_wait":
            if name == "s" and self.axis == 0:
                if self.review_request:
                    self._abandon_review()
                self.edit_action = "speed"
                self.editor, self.view = "", "edit"
                return False
            self.message = "审阅处理中；Esc 取消，空格/x 停止"
            return False
        if any(value is not None for value in self.mechanical_pending):
            self.message = "机械设零结果待确认；请等待轴线程，空格/x 可停止"
            return False
        if self.view in ("discovery", "opening") and not self.backend:
            return self._discovery_key(name)
        if self.view in ("startup", "settings") and not self.backend:
            if self.task_kind == "backend":
                self.message = "连接参数已锁定，正在打开控制会话；q 请求安全关闭"
                return False
            if name == "enter":
                if self.discovery_factory:
                    self.view = "discovery"
                else:
                    self._open_backend()
            elif name in ("c", "k", "j", "s", "t", "n", "o", "4", "5", "6", "7"):
                if self.discovery_factory and name in ("n", "o"):
                    self.message = "ID 只能从 原生驱动已发现候选选择，不能手输绑定"
                    return False
                self.edit_action = ("startup", {"4": "min_mm", "5": "max_mm", "6": "min_deg", "7": "max_deg", "c": "mm_per_rev", "k": "kp", "j": "kd", "s": "max_speed_rad_s", "t": "torque_limit_nm", "n": "node_a", "o": "joint_b"}[name])
                self.editor, self.view = "", "edit"
            return False
        if self.view == "edit":
            if name == "enter":
                try:
                    value = float(self.editor)
                    if not math.isfinite(value):
                        raise ValueError()
                    if isinstance(self.edit_action, tuple):
                        field = self.edit_action[1]
                        if field in ("node_a", "joint_b"):
                            if value != int(value):
                                raise ValueError()
                            value = int(value)
                        self.settings[field] = value
                        self.view = "settings" if self.discovery_factory else "startup"
                        self.message = "参数已修改，仅本次会话使用；C++ 执行范围校验"
                    elif self.edit_action == "step":
                        if value <= 0:
                            raise ValueError()
                        self.step[self.axis] = value
                        self._cancel("点动步长已设置")
                    elif self.edit_action == "speed":
                        self._set_speed(value)
                    elif self.edit_action == "calibrate":
                        self._request(CALIBRATE, value)
                        self.view = "main"
                    else:
                        self._review(self.edit_action, value)
                except ValueError:
                    self.message = "请输入有效有限数值"
            elif name == "backspace" or key in (8, 127):
                self.editor = self.editor[:-1]
            elif 0 <= key < 128 and chr(key) in "0123456789+-.eE":
                self.editor += chr(key)
            return False
        if name in ("up", "down"):
            self.axis = 1 - self.axis
            self._cancel("当前操作电机：" + "AB"[self.axis])
        elif name == "u":
            self.message = "u仅在退出时释放通信；同型号组启动请使用--multi的g/R"
        elif name in ("r", "p", "a", "s", "c"):
            if name == "s" and self.axis == 1:
                self.message = "B原生位置模式不提供限速；s仅适用于A，?查看说明"
            elif name == "c" and self.axis == 1:
                self.message = "B 使用关节度数；方向和参数在启动配置内，z 仅设会话软件零点"
            else:
                self.edit_action = {"r": REVIEW_REL, "p": REVIEW_ABS, "a": "step", "s": "speed", "c": "calibrate"}[name]
                self.editor, self.view = "", "edit"
        elif name in ("f", "b"):
            self._review(REVIEW_REL, self.step[self.axis] * (1 if name == "f" else -1))
        elif name == "e":
            if self.axis == 1 and (not self.snaps[1] or not self.snaps[1].fresh):
                self._confirm(ENABLE_WITH_CAPTURE)
            else:
                self._request(ENABLE)
        elif name == "z":
            self._request(ZERO)
        elif name == "d":
            self._confirm(DISABLE)
        elif name == "m":
            self._confirm(MECHANICAL_ZERO_WITH_CAPTURE if self.axis else MECHANICAL_ZERO)
        elif name == "v":
            self._confirm(RESET)
        elif name == "!":
            self._request(ACK)
        return False

    def poll(self):
        try:
            return self._poll()
        except (RuntimeError, ValueError, OSError) as exc:
            self._native_failure(exc)

    def _poll(self):
        if self.exit_ready:
            return
        if self.suspend_requested:
            self.suspend_requested = False
            self.message = "硬件会话不能挂起：暂停进程会中断保持线程；请 q 安全退出后返回 shell"
        if self.interrupt_requested:
            self.interrupt_requested = False
            if self.on_key("q", 3):
                self.exit_ready, self._running = True, False
                return
        self._collect_task()
        if self.task_kind in ("backend_release", "backend_destroy") or self.cleanup_failed or self.backend_closed:
            return
        if self.discovery_factory and self.discovery_state == "idle" and not self.exiting:
            self._begin_discovery()
        self._poll_discovery()
        if not self.backend:
            return
        self.snaps = [self.backend.snapshot(i) for i in range(2)]
        self.diagnostics = [self.backend.diagnostics(i) for i in range(2)]
        self.motions = [self.backend.motion_state(i) for i in range(2)]
        self.zero_operations = [self.backend.zero_operation(i) for i in range(2)]
        self.fault_statuses = [self.backend.fault_status(i) for i in range(2)]
        query = getattr(self.backend, 'native_position', None)
        if callable(query):
            self.native_positions[(1,self.settings['joint_b'])] = query(1)
        self._parameters_poll()
        self._update_connection(self.snaps, self.fault_statuses)
        self._automatic_startup_acquisition()
        self._poll_startup_acquisition()
        for i, snap in enumerate(self.snaps):
            if i == 0:
                self._refresh_a_zero_receipt((0, self.settings["node_a"]), snap)
            self._poll_manual_clear(i)
            if snap.commands_completed != self.last_completed[i]:
                self.last_completed[i] = snap.commands_completed
                self.log.append("%s 轴操作完成：%s" % ("AB"[i], error_text(snap.error)))
            disable_baseline = self.disable_pending[i]
            if disable_baseline is not None and not self.release_started:
                sequence, result_code = self.backend.action_result(i, DISABLE)
                if sequence > disable_baseline:
                    self.disable_pending[i] = None
                    result = ("[%s] 失能处理失败，错误码 %d；结果未知，不自动重试" % ("AB"[i], result_code)
                              if result_code else "[%s] 失能请求已处理；是否失能见反馈，特殊命令结果见诊断" % "AB"[i])
                    result = explain_message(result)
                    self.log.append(result)
                    if self.exiting:
                        self.exit_action_message = result
                        if self.view == "exit":
                            self.message = result
            baseline = self.mechanical_pending[i]
            if baseline is None:
                continue
            if i == 1 and isinstance(baseline, dict):
                self._poll_mechanical_zero(baseline)
                continue
            sequence, result_code = self.backend.action_result(i, MECHANICAL_ZERO)
            # Only this action's retained result can complete this operation.
            # Auto-stop and refresh can change the snapshot counter/error.
            if sequence > baseline and (not snap.busy or (i == 0 and result_code == 0)):
                if result_code:
                    self.mechanical_pending[i] = None
                    self.mechanical_result[i] = (error_text(result_code, 'mechanical_zero') if result_code == 2002 else
                                                 "机械设零失败，错误码 %d；结果未知，不自动重试" % result_code)
                elif i == 1:
                    self.mechanical_pending[i] = None
                    self.mechanical_result[i] = "EF 命令已提交；等待新鲜零位反馈，掉电保持待验证"
                else:
                    # The retained native result proves the completed origin event.
                    # A later sample may already drift, age out, or reflect a new enable.
                    self.mechanical_pending[i] = None
                    self.a_zero_completions[(0, self.settings["node_a"])] = sequence
                    self.mechanical_result[i] = mechanical_origin_result(snap)
                self.message = self.mechanical_result[i]
        if self.pending_review and self.review_request and self.view == "review_wait" and not self.release_started:
            axis, action, baseline, _, started = self.review_request
            sequence, result_code = self.backend.action_result(axis, action)
            if time.monotonic() - started >= 5:
                code = self._abandon_review()
                self.view = "main"
                self.message = ("目标校验等待超时，结果未知；已撤销本次执行，不自动重试" if not code else
                                "目标校验等待超时；撤销失败（%d），界面不执行" % code)
            elif sequence > baseline:
                snap = self.backend.snapshot(axis)
                self.snaps[axis] = snap
                if result_code:
                    self._abandon_review()
                    self.view = "main"
                    self.message = "目标校验失败："+error_text(result_code, context='review', snapshot=snap)+"；未执行运动"
                elif snap.review_ready and self.move_intent:
                    if not self.move_intent['ready']:
                        self._record('move_review_finished', intent=self.move_intent, result=result_code,
                            absolute=snap.review_target, review_input_speed=snap.review_input_speed,
                            review_speed=snap.review_speed)
                    self.move_intent['ready'] = True
                    self._execute_direct_intent()
                elif not snap.review_ready:
                    self._cancel("目标校验已失效或状态变化；未执行运动")
        if self.exiting:
            self._close_pending()

    def build(self):
        from .render_views import build_frame
        return build_frame(self)
