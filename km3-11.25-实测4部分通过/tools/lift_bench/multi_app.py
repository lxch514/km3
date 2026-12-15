"""Chinese multi-member state machine. Native owns IO, units, guards and tokens."""
from __future__ import annotations
import math
import json
import select
import sys
import time
from .app import BenchApp
from .state import PersistentSettingsWorkflow
from .abi import (ENABLE, STOP, DISABLE, ZERO, RESET, CALIBRATE, MECHANICAL_ZERO,
                  MECHANICAL_ZERO_WITH_CAPTURE, ENABLE_WITH_CAPTURE, ACK, SET_PROFILE)
from .multi_abi import SET_RANGE, MAX_MEMBERS, A_POSITION_TOLERANCE_MM
from .errors import error_text, explain_message, exception_text, action_name, fault_summary, clear_result_text, mechanical_origin_result, a_pause_lock_warning


def parse_range_endpoints(text):
    pieces = text.split(",")
    if len(pieces) != 2:
        raise ValueError()
    first, second = map(float, pieces)
    if not all(math.isfinite(x) for x in (first, second)) or first == second:
        raise ValueError()
    return min(first, second), max(first, second)


class MultiBenchApp(PersistentSettingsWorkflow, BenchApp):
    title = "机身抬降多电机台架"

    def __init__(self, settings, backend_factory, mock=False, discovery_factory=None,
                 async_backend=True, logger=None, member_state=None, debug_mode=False, **kwargs):
        # Reuse only the proven terminal lifecycle and one background-task slot.
        super().__init__(settings, backend_factory, mock, discovery_factory,
                         async_backend=async_backend, **kwargs)
        self.debug_mode = bool(debug_mode)
        self._settings_init(member_state)
        self.model = 0
        self.candidate_ids = {0: [], 1: []}
        self.cursor = {0: None, 1: None}
        self.working = {0: set(), 1: set()}
        self.group_members = {0: set(), 1: set()}
        self.members = {}
        self.fault_statuses = {}
        self.effective = {}
        self.native_positions = {}
        self.b_motion_modes = {}
        self.motion_mode_pending = None
        self.member_executions = {}
        self.table_start = 0
        self.speeds = {}
        self.steps = {}
        self.drafts = {}
        self.receipts = {}
        self.pending_actions = {}
        self.groups = {}
        self.executions = {}
        self.review_watch = {}
        self.review_state = None
        self.ticket = 0
        self.group_mode = False
        self._exit_focus_follow = True
        self._exit_focus_applied = False
        self.edit_keys = ()
        self.edit_feedback = None
        self.bulk = None
        self.bulk_seq = 0
        self._bulk_dispatching = False
        self.edit_key = None
        self.edit_kind = None
        self.tuning_prefill_key = None
        self.confirm_key = None
        self.logger = logger
        self.log_error = ""
        self.last_log_states = {}
        self.started_discovery = False
        self.discovery_complete = False
        self.discovery_cancelled = False
        self.discovery_frame = 0
        self.discovery_elapsed_ms = 0
        self.discovery_started_at = None
        self.discovery_open_attempted = False
        self.discovery_open_rejected = False
        self.message = "等待自动发现电机"

    @property
    def selected_key(self):
        identity = self.cursor[self.model]
        return (self.model, identity) if identity is not None else None

    def _record(self, event, **fields):
        if getattr(self, 'bulk', None):
            fields.setdefault('operation_id', self.bulk['operation_id'])
            fields.setdefault('members', [k[1] for k in self.bulk['keys']])
        if self.logger:
            try:
                if self.logger.record(event, **fields) is False:
                    self.log_error = "日志异常：会话写入失败，请保留原始日志"
            except Exception:
                self.log_error = "日志异常：会话写入失败，请保留原始日志"

    def _say(self, text, event=None, **fields):
        text = explain_message(text)
        self.message = text
        self.log.append(text)
        if event:
            self._record(event, message=text, **fields)

    def _invalidate(self, reason, models=(0, 1)):
        if self.review_state:
            self._record('move_intent_cancelled', intent_id=self.review_state.get('intent_id'),
                         ticket=self.review_state['ticket'], reason=reason)
            for key in self.review_state['keys']:
                if key in self.motion_targets:
                    self.motion_targets[key]['state'] = '已撤销'
        self.review_state = None
        code = 0
        if self.backend and not self.release_started and not self.backend_closed:
            for model in models:
                if not self.working[model]:
                    continue
                try:
                    current = self.backend.invalidate(model)
                except (RuntimeError, ValueError, OSError) as exc:
                    self._native_failure(exc)
                    current = 2004
                code = code or current
        self._record("authority_invalidated", reason=reason, models=list(models), result=code)
        return code

    def _cancel_page(self, message):
        self.parameter_kind = self.parameter_key = None
        self._invalidate("cancel")
        self.editor, self.edit_kind, self.edit_key = "", None, None
        self.edit_keys = ()
        self.edit_feedback = None
        self.confirm_stage, self.confirm_key = 0, None
        self.page_scroll = 0
        self.view = "exit" if self.exiting else "main" if self.backend else "discovery"
        self._say(message, "cancel")

    def _current_pending(self, key=None):
        return (key or self.selected_key) in self.pending_actions

    def _model_busy(self, model):
        if model == 1 and self.motion_mode_pending:
            return True
        if self.bulk and self.bulk['model'] == model and not self._bulk_dispatching:
            return True
        if model in self.executions or model in self.review_watch or any(k[0] == model for k in self.pending_actions) or any(k[0] == model for k in self.parameter_pending):
            return True
        if self.backend:
            # Cache-only recheck at the key boundary: a terminal action receipt
            # and the next 30ms UI frame need not arrive in the same order.
            for identity in sorted(self.working[model]):
                key = (model, identity)
                self.members[key] = self.backend.member_snapshot(*key)
                if self.members[key].state.busy:
                    return True
        return False

    def _select(self, delta):
        if self.backend:
            keys = [(m, i) for m in (0, 1) for i in sorted(self.working[m])]
            if keys:
                old = keys.index(self.selected_key) if self.selected_key in keys else 0
                self.model, identity = keys[(old+delta) % len(keys)]
                self.cursor[self.model] = identity
        else:
            ids = self.candidate_ids[self.model]
            if ids:
                old = ids.index(self.cursor[self.model]) if self.cursor[self.model] in ids else 0
                self.cursor[self.model] = ids[(old+delta) % len(ids)]
        self._cancel_page("当前电机：%s ID%s" % ("AB"[self.model], self.cursor[self.model] or "待发现"))

    def _begin_discovery(self):
        if self.task or self.backend or (self.discovery and not self._discovery_handoff_ready()):
            return
        retained = self.discovery if self._discovery_handoff_ready() else None
        self.started_discovery = True
        self.discovery_complete = self.discovery_cancelled = False
        self.discovery_open_attempted = False
        self.discovery_open_rejected = False
        self.discovery_frame = self.discovery_elapsed_ms = 0
        self.discovery_started_at = time.monotonic()
        self.discovery_snap = None
        self.discovery_cancel_error = 0
        self.candidate_ids = {0: [], 1: []}
        self.working = {0: set(), 1: set()}
        self.cursor = {0: None, 1: None}
        self.view = "discovery"
        self.discovery_state = "loading"
        self._say("发现中：A只读扫描；B自动全通道FD发现", "discovery_started")
        self._schedule("multi_discovery", retained.restart if retained else self.discovery_factory)

    def _collect_multi_task(self):
        if self.task is None or not self.task.done():
            return
        task, kind = self.task, self.task_kind
        self.task = self.task_kind = None
        try:
            result = task.result()
            if kind == "multi_discovery":
                self.discovery = result
                self.discovery_state = "scanning"
                if self.exiting or self.discovery_cancelled:
                    self._cancel_discovery_owner()
            elif kind == "multi_discovery_destroy":
                self.discovery = None
                self.discovery_complete = bool(self.discovery_snap and self.discovery_snap.phase == 3 and self.discovery_snap.resources_closed and not self.discovery_snap.error and not self.discovery_cancelled)
                self.discovery_state = "results" if self.discovery_complete else ("error" if self.discovery_snap and (self.discovery_snap.phase == 5 or self.discovery_snap.error) else "cancelled")
                if self.exiting:
                    self._finish_without_backend()
                else:
                    self._say("发现资源已关闭，正在打开控制" if self.discovery_complete else
                              "发现取消或失败，未建立工作集；R重新发现" +
                              ("；"+error_text(self.discovery_snap.error) if self.discovery_snap and self.discovery_snap.error else ""),
                              "discovery_finished", complete=self.discovery_complete)
                    if self.discovery_complete:
                        self._auto_open_discovery()
            elif kind == "multi_backend":
                if self.discovery:
                    self.discovery.destroy()
                self.discovery = None
                self.backend = result
                self._reset_startup_acquisition()
                self.connection_state = 'connecting'
                self.connection_message = '连接中，等待实际反馈'
                self.view = "exit" if self.exiting else "main"
                self.group_members = {m: set(ids) for m, ids in self.working.items()}
                for model, identities in self.working.items():
                    if self.cursor[model] not in identities:
                        self.cursor[model] = min(identities) if identities else None
                    for identity in identities:
                        self.speeds[(model, identity)] = 1.0  # A mm/s; B 度/s, fresh session defaults.
                        self.steps[(model, identity)] = .1 if model == 0 else .2
                        self.receipts[(model, identity)] = "尚无本台动作结果"
                self._settings_opened()
                if not self.working[self.model]:
                    self.model = 1-self.model
                # Install ownership AND initialize exit/render state before
                # readback. Failure retains this owner without startup IO.
                if self.debug_mode:
                    self.backend.verify_debug_policy()
                self._say("通信会话已建立；连接中，等待实际设备反馈", "session_owner_created",
                          connection_state='connecting', feedback_ready=False,
                          working_set={str(m): sorted(v) for m, v in self.working.items()})
                if self.exiting or self.stop_when_open:
                    self.backend.stop_all()
                elif self.stop_axes_when_open:
                    for member_key in self.stop_axes_when_open:
                        self.backend.request(*member_key, STOP)
                self.stop_when_open = False
                self.stop_axes_when_open.clear()
            elif kind == "multi_release":
                if result in (0, 2002):
                    query = getattr(self.backend, 'close_status', None)
                    if result == 2002 and callable(query):
                        status = query()
                        if not status.cleanup_active and not status.release_unknown:
                            self.release_started = False
                            self.exit_message = '通信释放未受理：原生仍忙；d/D仍可操作，等待实际终态'
                            self._say(self.exit_message, 'release_busy_not_admitted')
                    if result == 0:
                        self.exit_receipt = "通信资源已释放；停止状态与未确认命令结果仍未知。"
                        self._finish_multi_close()
                else:
                    self.release_started = False
                    self._say("通信释放未受理，错误码%d；不自动重试" % result, "release_rejected", result=result)
            elif kind == "multi_destroy":
                self.backend = None
                self._say("通信资源已关闭；请保留会话日志")
                self._record("session_closed")
                self._finish_without_backend()
            elif kind == "multi_logger_close":
                self.logger = None
                self.exit_ready, self._running = True, False
                if isinstance(result, dict) and (result.get("pending") or result.get("errors") or result.get("dropped")):
                    self.exit_receipt += " 日志关闭：待写%d/错误%d/丢弃%d。" % (result.get("pending", 0), result.get("errors", 0), result.get("dropped", 0))
        except Exception as exc:
            cleanup = kind in ("multi_destroy", "multi_logger_close", "multi_release", "multi_discovery_destroy")
            self._say("后台操作失败：%s；结果未知，请保留日志%s" % (self._diagnostic(exc, kind), "；引用仍保留，q 重试清理" if cleanup else ""), "background_failed", operation=kind, diagnostic=self.diagnostic_records[-1])
            if kind == "multi_backend":
                self.connection_state = 'failed'
                self.connection_message = '连接失败；USB/CAN通信不可用'
                self.view = "exit" if self.exiting else "main" if self.backend else "discovery"
                if self.backend:
                    self._native_failure(exc)
                elif self.exiting:
                    if self.discovery:
                        self.discovery_cancelled = True
                        self._cancel_discovery_owner()
                    else:
                        self._finish_without_backend()
            elif kind.startswith("multi_discovery"):
                self.discovery_state = "error"
                if self.exiting and not self.discovery:
                    self._finish_without_backend()
            if cleanup:
                self.cleanup_failed = True
                self.release_started = self.release_started and kind != "multi_release"

    def _poll_multi_discovery(self):
        if self.discovery_state in ("loading", "scanning", "closing"):
            if self.discovery_started_at is not None:
                self.discovery_elapsed_ms = int((time.monotonic() - self.discovery_started_at) * 1000)
                self.discovery_frame = (self.discovery_elapsed_ms // 150) % 4
        if not self.discovery or self.task_kind in ("multi_discovery", "multi_discovery_destroy", "multi_backend"):
            return
        s = self.discovery_snap = self.discovery.poll()
        values = {0: sorted(n.node_id for n in s.nodes if n.state == 2),
                  1: sorted(j.joint_id for j in s.joints if j.observed)}
        for model, ids in values.items():
            if ids != self.candidate_ids[model]:
                self._record("discovery_candidates", model=model, ids=ids)
                self.candidate_ids[model] = ids
            if self.cursor[model] not in ids:
                self.cursor[model] = ids[0] if ids else None
        if s.phase == 3 and not s.error and not self.discovery_cancelled and not self.exiting and self._discovery_handoff_ready():
            if not self.discovery_complete:
                self._say("发现完成，正在打开控制",
                          "discovery_finished", complete=True, transport_retained=True)
            self.discovery_complete = True
            self.discovery_state = "results"
            self._auto_open_discovery()
        elif s.phase in (3, 4, 5) and s.resources_closed:
            self.discovery_state = "closing"
            self._schedule_destroy("multi_discovery_destroy", self.discovery.destroy)

    def _auto_open_discovery(self):
        if self.exiting or self.discovery_cancelled or self.discovery_open_attempted or self.discovery_open_rejected:
            return
        self.working = {m: set(ids) for m, ids in self.candidate_ids.items()}
        self._open_multi()

    def _open_multi(self):
        if self.exiting or self.discovery_cancelled or self.discovery_open_attempted or self.discovery_open_rejected:
            return
        if not self.discovery_complete or self.task or (self.discovery and not self._discovery_handoff_ready()):
            self._say("发现尚未完整结束并关闭，不能打开控制")
            return
        if not any(self.working.values()):
            self.discovery_open_rejected = True
            self._say("未发现电机，不能打开控制；R重新发现")
            return
        if any(len(self.candidate_ids[m]) > MAX_MEMBERS[m] or len(self.working[m]) > MAX_MEMBERS[m] for m in (0, 1)):
            self.discovery_open_rejected = True
            self._say("发现电机超过上限：A最多8台，B最多6台；不能打开控制")
            return
        missing = set(self.candidate_ids[1])-self.working[1]
        if missing:
            self._say("所有已发现接电B必须加入工作集，缺少ID："+",".join(map(str, sorted(missing))))
            return
        members = {m: [dict(id=i, scale=self.settings["mm_per_rev"] if m == 0 else 1.,
                                minimum=self.settings["min_mm" if m == 0 else "min_deg"],
                                maximum=self.settings["max_mm" if m == 0 else "max_deg"])
                        for i in sorted(ids)] for m, ids in self.working.items()}
        if self.member_state:
            for model, rows in members.items():
                for row in rows:
                    saved = self.member_state.member((model, row['id']))
                    row.update({name: saved[name] for name in ('scale', 'minimum', 'maximum') if name in saved})
        mask = sum(1 << (i-1) for i in self.candidate_ids[1])
        self._say("后台打开工作集；未使能，q可请求退出", "session_open_requested", members=members, powered_b_mask=mask)
        self.view = "opening"
        self.discovery_open_attempted = True
        if self._discovery_handoff_ready():
            self._schedule("multi_backend", lambda: self._consume_discovery(
                lambda discovery: self.backend_factory(members, mask, discovery)))
        else:
            self._schedule("multi_backend", lambda: self.backend_factory(members, mask))

    def _automatic_startup_acquisition(self):
        if self._startup_capture_owner is not self.backend:
            self._reset_startup_acquisition()
        if self._startup_capture_attempted:
            return
        ids = sorted(self.working[1])
        if self.exiting or self.release_started or self.native_fault or self._startup_capture_cancelled:
            self._startup_acquisition_blocked('停止、退出或通信异常已取消启动采集', 'cancelled')
            return
        if any(self.fault_statuses.get((1, i)) is not None and
               self.fault_statuses[(1, i)].transport_quarantined for i in ids):
            self._startup_acquisition_blocked('USB/CAN通信已隔离，状态未知')
            return
        if all(self.members[(1, i)].state.online and self.members[(1, i)].state.fresh for i in ids):
            self._startup_capture_attempted = True
            self.startup_acquisition_state = 'satisfied'
            self._record('startup_acquisition_satisfied', source='startup', ids=ids,
                         reason='current_control_feedback_fresh' if ids else 'no_b_members',
                         feedback_us=[self.members[(1, i)].state.feedback_us for i in ids])
            return
        if self._model_busy(1):
            if time.monotonic()-self.startup_acquisition_started >= 5:
                self._startup_acquisition_blocked('初始化等待超时，仍有主机在途操作')
            elif not self._startup_capture_waiting_announced:
                self._startup_capture_waiting_announced = True
                self._record('startup_acquisition_waiting', source='startup', ids=ids,
                             reason='control_owner_busy', timeout_seconds=5)
                self._say('等待控制初始化；随后自动采集全部B状态，不使能')
            return
        # Consume the one automatic attempt before querying baselines or calling
        # native: an exception cannot authorize a repeat FD on a later UI tick.
        self._startup_capture_attempted = True
        if self._invalidate('startup_acquisition'):
            self._startup_acquisition_blocked('撤销旧目标失败')
            return
        try:
            self._queue_all_b_acquisition('startup')
        except (RuntimeError, ValueError, OSError):
            self.startup_acquisition_state = 'failed'
            self._record('startup_acquisition_finished', source='startup', ids=ids,
                         ticket=self.ticket, state='failed', admission_rc=None,
                         reason='native_admission_exception_result_unknown')
            raise

    def _queue_all_b_acquisition(self, source):
        ids = sorted(self.working[1])
        baselines = {i: self.backend.action_result(1, i, 17)[0] for i in ids}
        self.ticket += 1
        ticket = self.ticket
        code = self.backend.acquire_p65_disabled(ticket, 2)
        self._record('p65_acquire_submitted', source=source, ticket=ticket, ids=ids,
                     confirmations=2, interaction_policy='direct',
                     confirmations_semantics='legacy_abi_adapter', admission_rc=code)
        if code:
            self._say(('启动自动采集' if source == 'startup' else '全部B采集')+
                      '未入队，错误码%d；不自动重试，D可手动重采' % code)
            if source == 'startup':
                self.startup_acquisition_state = 'failed'
                self._record('startup_acquisition_finished', source=source, ids=ids,
                             ticket=ticket, state='failed', admission_rc=code)
            return
        for identity, baseline in baselines.items():
            self.pending_actions[(1, identity)] = dict(action=17, baseline=baseline,
                started=time.monotonic(), cancelled=False, source=source, ticket=ticket)
        if source == 'startup':
            self.startup_acquisition_ticket = ticket
            self.startup_acquisition_state = 'submitted'
            self.startup_acquisition_pending = dict(ticket=ticket, remaining=set(ids), results={})
        self._say('启动自动采集全部B状态已入队；一次FD，不使能，等待本次实际反馈' if source == 'startup' else
                  '全部登记B失能采集已入队；不使能，不自动重试')
        if self.exiting:
            self.exit_action_message = self.message

    def _startup_member_finished(self, key, pending, result):
        startup = self.startup_acquisition_pending
        if pending.get('source') != 'startup' or not startup or startup['ticket'] != pending.get('ticket'):
            return
        startup['remaining'].discard(key[1])
        startup['results'][key[1]] = result
        self._record('startup_acquisition_member_finished', source='startup',
                     ticket=startup['ticket'], id=key[1], result=result,
                     online=self.members[key].state.online, fresh=self.members[key].state.fresh,
                     feedback_us=self.members[key].state.feedback_us)
        if startup['remaining']:
            return
        self.startup_acquisition_pending = None
        failed = any(startup['results'].values())
        self.startup_acquisition_state = 'failed' if failed else 'satisfied'
        self._record('startup_acquisition_finished', source='startup', ticket=startup['ticket'],
                     ids=sorted(startup['results']), results={str(i): r for i,r in startup['results'].items()},
                     state=self.startup_acquisition_state)
        if self.view == 'main' and self.model == 1:
            self._say('启动自动采集失败或结果未知；不自动重试，D可手动重采' if failed else
                      '启动自动采集完成；全部B已取得本次失能状态，不表示机械制动')

    def _uncaptured_b_siblings(self, key):
        """Mirror only the native unobserved-slot prerequisite; never create it.

        MultiP65Slots cannot build a per-member FD/FC frame until every other
        powered slot has an observation. D explicitly captures all registered B.
        Historical observations do not establish current freshness or safe carry;
        those admission checks remain native responsibilities.
        """
        if key is None or key[0] != 1:
            return ()
        missing = []
        for identity in sorted(self.working[1]):
            if identity == key[1]:
                continue
            member = self.members.get((1, identity))
            if member is None or (not member.state.online and not member.state.feedback_us):
                missing.append(identity)
        return tuple(missing)

    def b_capture_hint(self, key):
        if self.startup_acquisition_state in ('waiting', 'submitted', 'failed', 'cancelled'):
            return self.startup_capture_hint()
        return ("启动采集未覆盖全部B；D可手动重采" if self._uncaptured_b_siblings(key) else
                "e使能；D可手动重采")

    def _confirm_member(self, action):
        key = self.selected_key
        fault = self.fault_statuses.get(key)
        if action == ENABLE_WITH_CAPTURE and fault is not None and fault.valid and (fault.device_fault or fault.active_alarm or fault.motion_blocked):
            self._say(fault_summary(fault, key[0])+'；v 手动清错；普通e不清故障',
                      'request_blocked_device_alarm', model=key[0], id=key[1], action=action,
                      valid=fault.valid, fresh=fault.fresh, active_alarm=fault.active_alarm,
                      fault_bits=fault.fault_bits, admission_rc=None)
            return
        if action == RESET and key:
            fault = self.fault_statuses.get(key)
            state = self.members[key].state
            if (fault is not None and fault.transport_quarantined) or (not state.online and state.error in (2001,2003,2004)):
                self._say('USB/CAN通信不可用，设备状态未知；清错不能修复USB连接，本次未提交' if fault is not None and fault.transport_quarantined else '尚无有效设备状态；本次未提交清错，请先核对或D采集')
                return
        if action == "acquire_all_b":
            if not self.working[1] or (not self.native_fault and self._model_busy(1)):
                self._say("全部B采集未开始：工作集为空或本型号有在途操作")
                return
            self._invalidate("acquire_confirmation")
            key = None
        if action not in ("release_unknown", "acquire_all_b"):
            if key is None or (action != DISABLE and self._model_busy(key[0])):
                self._say("当前型号尚有在途操作；等待结果，空格/x可停止")
                return
            if self._invalidate("direct_action") and action != DISABLE:
                self._say("撤销旧审阅失败，本次未提交")
                return
        self.exit_action_message = ""
        self.view = "exit" if self.exiting else "main"
        if action == "release_unknown":
            if self.release_eligible():
                self.release_started = True
                self._say("已请求释放通信；等待原生资源边界，物理结果仍未知", "release_unknown_requested")
                self._poll_multi_close()
            else:
                self._say("释放条件变化，本次未提交")
        elif action == "acquire_all_b":
            self._queue_all_b_acquisition('manual')
        else:
            self._submit_action(key, action, confirmations=2)

    def _submit_action(self, key, action, value=0, confirmations=0):
        if key and self._parameter_blocked(key, action):
            return
        if not key or not self.backend or self.release_started:
            return
        fault = self.fault_statuses.get(key)
        state = self.members[key].state
        if action not in (STOP, DISABLE, ACK) and (
                (fault is not None and fault.transport_quarantined) or
                (not state.online and state.error in (2001,2003,2004) and
                 not (action == ENABLE_WITH_CAPTURE and state.error in (2001,2004)))):
            reason = 'USB/CAN通信不可用' if fault is not None and fault.transport_quarantined else '设备反馈不可用'
            self._say('[%s] ID%d %s，状态未知（代码%d）；本次未提交' % ('AB'[key[0]], key[1], reason, state.error),
                      'request_blocked_transport', model=key[0], id=key[1], action=action,
                      cached_error=state.error, admission_rc=None)
            return
        if action in (ENABLE, ENABLE_WITH_CAPTURE) and fault is not None and fault.valid and (fault.device_fault or fault.active_alarm or fault.motion_blocked):
            self._say(fault_summary(fault, key[0])+'；v 手动清错；使能本次未提交（2005）',
                      'request_blocked_device_alarm', model=key[0], id=key[1], action=action,
                      active_alarm=fault.active_alarm, warning=fault.warning,
                      last_device_error=fault.last_device_error, fault_bits=fault.fault_bits, admission_rc=None)
            return
        if action not in (STOP, DISABLE) and self._model_busy(key[0]):
            self._say("当前型号仍有在途操作，未提交；不会自动重试")
            return
        invalidation = self._invalidate("member_action")
        if invalidation and action not in (STOP, DISABLE):
            self._say("撤销旧审阅失败，动作未提交；错误码%d，结果未知" % invalidation)
            return
        model, identity = key
        baseline = self.members[key].zero_operation.operation_seq if action == 15 else self.backend.action_result(model, identity, action)[0]
        if self._bulk_dispatching:
            self.pending_actions[key] = dict(action=action, baseline=baseline, started=time.monotonic(), cancelled=False)
        code = self.backend.request(model, identity, action, value, self.speeds[key], confirmations)
        self._record("action_submitted", model=model, id=identity, action=action, value=value,
                     speed=self.speeds[key], speed_unit="mm/s" if model == 0 else "not_applicable_native_position",
                     confirmations=confirmations, interaction_policy='direct', confirmations_semantics='legacy_abi_adapter',
                     admission_rc=code, baseline=baseline)
        if code:
            if self._bulk_dispatching:
                self.pending_actions.pop(key, None)
            text = "%s %s未入队：%s；不自动重试" % (
                "[%s] ID%d" % ("AB"[model], identity), action_name(action), error_text(code, 'mechanical_zero' if action == MECHANICAL_ZERO and key[0] == 0 else 'admission', self.members[key].state))
            if action == 15:
                text += "；本次未发送EF"
            self.receipts[key] = text
            self._say(text)
            if self.exiting:
                self.exit_action_message = "[%s] ID%d：%s" % ("AB"[model], identity, text)
            return code
        if action == MECHANICAL_ZERO and key[0] == 0:
            self.a_zero_completions.pop(key, None)
        self.pending_actions[key] = dict(action=action, baseline=baseline, started=time.monotonic(), cancelled=False)
        self.receipts[key] = "%s已入队，等待本台独立结果" % action_name(action)
        if action in (ZERO, CALIBRATE):
            self.receipts[key] += "；坐标/比例改变后，请重新核对当前软件范围；驱动器607D仍独立有效"
        self._say(self.receipts[key])
        if self.exiting:
            self.exit_action_message = "[%s] ID%d：%s" % ("AB"[model], identity, self.receipts[key])
        return 0

    def _set_range(self, key, lower, upper):
        if self._parameter_blocked(key):
            return
        if self._model_busy(key[0]):
            self._say("当前型号有在途操作，范围未提交")
            return
        invalidation = self._invalidate("range_change")
        if invalidation:
            self._say("撤销旧审阅失败，软件范围未提交；错误码%d" % invalidation)
            return
        baseline = self.backend.action_result(*key, SET_RANGE)[0]
        if self._bulk_dispatching:
            self.pending_actions[key] = dict(action=SET_RANGE, baseline=baseline, started=time.monotonic(), cancelled=False)
        code = self.backend.set_range(*key, lower, upper)
        self._record("range_submitted", model=key[0], id=key[1], minimum=lower, maximum=upper,
                     range_boundary_tolerance=A_POSITION_TOLERANCE_MM if key[0] == 0 else 0., admission_rc=code)
        if code:
            if self._bulk_dispatching:
                self.pending_actions.pop(key, None)
            self._say("软件范围未入队，错误码%d；未修改设备行程" % code)
            return code
        self.pending_actions[key] = dict(action=SET_RANGE, baseline=baseline, started=time.monotonic(), cancelled=False)
        if self.view == 'edit':
            self.view = 'main'
        self._say("软件范围已入队；等待本台确认，不写607D")
        return 0

    def _control_keys(self):
        """An explicit selection, never a cursor fallback in group mode."""
        if self.group_mode:
            return tuple((self.model, i) for i in sorted(self.group_members[self.model]))
        return (self.selected_key,) if self.selected_key else ()

    def _group_preflight(self, keys, action=None, limits=None, movement=False):
        failures = []
        observations = []
        for key in keys:
            member = self.members.get(key)
            if key[1] not in self.working[key[0]] or member is None:
                failures.append('ID%d 不在当前工作集' % key[1])
                observations.append(dict(model=key[0], id=key[1], cache_available=False,
                                         reason='不在当前工作集'))
                continue
            state, fault = member.state, self.fault_statuses.get(key)
            tolerance = A_POSITION_TOLERANCE_MM if key[0] == 0 else 0.
            cfg = self.effective.get(key)
            observed = dict(model=key[0], id=key[1], cache_available=True,
                            cache_position=state.position, cache_fresh=bool(state.fresh),
                            cache_online=bool(state.online), cache_busy=bool(state.busy),
                            cache_error=state.error, cache_velocity=state.velocity,
                            cache_feedback_us=state.feedback_us,
                            cache_trajectory_active=bool(member.motion.trajectory_active),
                            cache_stationary_observed=bool(member.motion.stationary_observed),
                            cache_transport_quarantined=bool(fault and fault.transport_quarantined),
                            cache_fault_valid=bool(fault and fault.valid), cache_fault_fresh=bool(fault and fault.fresh),
                            cache_warning=bool(fault and fault.warning),
                            cache_last_device_error=fault.last_device_error if fault else None,
                            cache_statusword=fault.statusword if fault else None,
                            cache_error_register=fault.error_register if fault else None,
                            effective_minimum=cfg.minimum if cfg else None,
                            effective_maximum=cfg.maximum if cfg else None,
                            range_boundary_tolerance=tolerance if limits is not None else None)
            reason = None
            if self._parameter_blocked(key, action):
                reason = self.message
            elif action not in (STOP, DISABLE, ACK) and (
                    (fault is not None and fault.transport_quarantined) or
                    (not state.online and state.error in (2001, 2003, 2004) and
                     not (action == ENABLE_WITH_CAPTURE and state.error in (2001, 2004)))):
                reason = '通信/设备反馈不可用，结果未知'
            elif movement and key[0] == 0 and a_pause_lock_warning(fault):
                reason = '[A]ID%d 暂停锁轴警告记录0x2312；先v手动清错，核对后重试' % key[1]
            elif action in (ENABLE, ENABLE_WITH_CAPTURE) and fault is not None and fault.valid and (
                    fault.device_fault or fault.active_alarm or fault.motion_blocked):
                reason = fault_summary(fault, key[0])+'；v手动清错'
            elif action == RESET and (not state.online or (fault is not None and fault.transport_quarantined)):
                reason = '尚无有效设备状态；清错不能修复通信'
            elif limits is not None:
                lower, upper = limits
                if not math.isfinite(state.position) or not lower-tolerance <= state.position <= upper+tolerance:
                    reason = '当前坐标不在新区间'
                elif key[0] == 1 and (not state.fresh or not member.motion.stationary_observed):
                    reason = '位置稳定观测尚未建立或反馈过期'
                elif state.busy or member.motion.trajectory_active:
                    reason = '仍有在途操作或轨迹'
            if reason:
                failures.append(reason if movement and reason.startswith('[A]ID') else 'ID%d %s' % (key[1], reason))
            observed['reason'] = reason
            observations.append(observed)
        if failures:
            message = '组选预检拒绝，全部未提交：'+' / '.join(failures)
            if movement and any(reason.startswith('[A]ID') for reason in failures):
                # At 60 columns the full pause/lock reason and manual v action
                # fit; keep that recovery before the repeated group boilerplate.
                message = ' / '.join(failures)+('；整组全部未提交' if self.group_mode else '；本台未提交')
            request = dict(minimum=limits[0], maximum=limits[1]) if limits is not None else {}
            self._say(message, 'bulk_preflight_rejected', members=[list(k) for k in keys],
                      failures=failures, observations=observations,
                      input_text=self.editor if self.view == 'edit' else None,
                      observation_source='ui_cache_used_for_preflight', movement=movement, **request)
            if self.view == 'edit':
                self.edit_feedback = dict(message=message, input_text=self.editor,
                                          observations=observations, all_unsubmitted=True, **request)
            return False
        return True

    def _start_bulk(self, keys, kind, values=(), actions=None, member_values=None):
        """One frozen host intent; native permits one in-flight operation/model.

        Advance only from actual per-member terminal receipts. Unknown calls are
        consumed once and retain their fence; never retry or start later members.
        """
        keys = tuple(keys)
        if not keys:
            self._say('本型号未选组成员；j选入当前台，J全选')
            return
        model = keys[0][0]
        if self.bulk or self._model_busy(model):
            self._say('当前型号有在途操作，组操作全部未提交')
            return
        if kind not in ('action', 'enable') and not self._group_preflight(keys, limits=values if kind == 'range' else None):
            return
        if actions:
            checked = [self._group_preflight((key,), action) for key, action in zip(keys, actions)]
            if not all(checked):
                return
        if self._invalidate('bulk_start'):
            self._say('撤销旧目标失败，组操作全部未提交')
            return
        self.bulk_seq += 1
        self.bulk = dict(operation_id=self.bulk_seq, model=model, keys=keys,
                         kind=kind, values=tuple(values), actions=tuple(actions or ()),
                         member_values=dict(member_values or {}),
                         index=0, active=None, results={}, cancelled=False,
                         waiting_since=time.monotonic(),
                         group_members=tuple(sorted(self.group_members[model])), group_mode=self.group_mode)
        self._record('bulk_started', operation_id=self.bulk_seq, model=model,
                     members=[k[1] for k in keys], kind=kind, values=list(values), actions=list(actions or ()))
        self.view = 'exit' if self.exiting else 'main'
        self._poll_bulk()

    def _bulk_member_finished(self, key, result, message, unknown=False, terminal=True):
        bulk = self.bulk
        if not bulk or bulk['active'] != key:
            return
        unknown = unknown or result in (2001, 2003, 2004)
        bulk['results'][key] = dict(result=result, message=message, unknown=unknown)
        self._record('bulk_member_finished' if not unknown else 'bulk_member_unknown',
                     operation_id=bulk['operation_id'], model=key[0], id=key[1],
                     members=[k[1] for k in bulk['keys']], result=result, message=message)
        if unknown:
            bulk['cancelled'] = True
        if terminal:
            bulk['active'] = None
            bulk['waiting_since'] = time.monotonic()

    def _cancel_bulk(self, reason):
        if self.bulk:
            self.bulk['cancelled'] = True
            self.bulk['cancel_reason'] = reason
            self._record('bulk_cancelled', operation_id=self.bulk['operation_id'], reason=reason,
                         members=[k[1] for k in self.bulk['keys']])

    def _poll_bulk(self):
        bulk = self.bulk
        if not bulk:
            return
        if (tuple(sorted(self.group_members[bulk['model']])) != bulk['group_members'] or
                self.group_mode != bulk['group_mode'] or
                any(k[1] not in self.working[k[0]] for k in bulk['keys'])):
            self._cancel_bulk('selection_changed')
        active = bulk['active']
        if active:
            pending = self.pending_actions.get(active) or self.parameter_pending.get(active)
            if pending and time.monotonic()-pending['started'] >= 5 and not bulk['results'].get(active, {}).get('unknown'):
                self._bulk_member_finished(active, None, '等待超时，结果未知；后续成员未提交，不重试', unknown=True, terminal=False)
                self._say('组操作部分完成/结果未知；后续成员未提交，继续追踪当前台')
            return
        if bulk['cancelled'] or bulk['index'] == len(bulk['keys']):
            results = []
            for key in bulk['keys']:
                result = bulk['results'].get(key)
                label = ('结果未知' if result['unknown'] else '确认' if result['result'] == 0 else '失败') if result else '未提交'
                results.append(dict(id=key[1], status=label, result=result['result'] if result else None))
            complete = all(row['status'] == '确认' for row in results)
            self.bulk = None
            self._say('组操作%s：' % ('逐台完成' if complete else '部分完成/已中止')+
                      ' / '.join('ID%d %s' % (r['id'], r['status']) for r in results),
                      'bulk_finished', operation_id=bulk['operation_id'], model=bulk['model'],
                      members=[k[1] for k in bulk['keys']], results=results, complete=complete)
            return
        # Native busy may outlive its terminal receipt by a frame. Waiting here
        # is not resubmission: this member has not had an admission attempt yet.
        self._bulk_dispatching = True
        try:
            if self._model_busy(bulk['model']):
                if time.monotonic()-bulk['waiting_since'] >= 5:
                    self._cancel_bulk('native_tail_timeout')
                    self._say('组操作等待原生收尾超时；后续成员未提交，不重试')
                return
            key = bulk['keys'][bulk['index']]
            bulk['index'] += 1
            bulk['active'] = key  # Consume authority before an ambiguous call.
            self._record('bulk_member_admission', operation_id=bulk['operation_id'],
                         model=key[0], id=key[1], kind=bulk['kind'], values=list(bulk['values']))
            code = None
            if bulk['kind'] == 'range':
                code = self._set_range(key, *bulk['values'])
            elif bulk['kind'] == 'tuning':
                code = self._submit_tuning(key, bulk['member_values'].get(key, bulk['values']))
            elif bulk['kind'] == 'profile':
                baseline = self.backend.action_result(*key, SET_PROFILE)[0]
                self.parameter_pending[key] = dict(action=SET_PROFILE, baseline=baseline, started=time.monotonic())
                code = self.backend.set_profile(*key, *bulk['values'])
                self._record('profile_submitted', operation_id=bulk['operation_id'], model=key[0], id=key[1],
                             acceleration_mm_s2=bulk['values'][0], deceleration_mm_s2=bulk['values'][1], admission_rc=code)
                if not code:
                    self.parameter_pending[key] = dict(action=SET_PROFILE, baseline=baseline, started=time.monotonic())
                    self.receipts[key] = '加减速配置中，等待本台真实结果'
                else:
                    self.parameter_pending.pop(key, None)
                    self.receipts[key] = '加减速未入队：'+error_text(code, 'admission')
            else:
                action = bulk['actions'][bulk['index']-1]
                if bulk['kind'] == 'enable' and key[0] == 1:
                    # Freeze the requested operation, not a freshness-dependent
                    # adapter opcode. Disabled siblings have no periodic reply;
                    # they may age while earlier members finish. This remains
                    # this member's first and only admission attempt.
                    self.members[key] = self.backend.member_snapshot(*key)
                    self.fault_statuses[key] = self.backend.fault_status(*key)
                    action = ENABLE if self.members[key].state.fresh else ENABLE_WITH_CAPTURE
                code = self._submit_action(key, action,
                                           bulk['values'][0] if bulk['values'] else 0, confirmations=2)
            self._record('bulk_member_admitted', operation_id=bulk['operation_id'], model=key[0], id=key[1], admission_rc=code)
            if key not in self.pending_actions and key not in self.parameter_pending:
                self._bulk_member_finished(key, code if code is not None else 2005, self.message)
        except Exception:
            self._bulk_member_finished(bulk['active'], None, '调用异常，结果未知；不重发', unknown=True, terminal=False)
            raise
        finally:
            self._bulk_dispatching = False

    def _group_action(self, name, keys):
        actions = []
        for key in keys:
            action = {'e': ENABLE, 'd': DISABLE, 'v': RESET, 'm': 15 if key[0] else 10,
                      'z': ZERO, '!': ACK}[name]
            if name == 'e' and key[0] == 1:
                self.members[key] = self.backend.member_snapshot(*key)
                missing = self._uncaptured_b_siblings(key)
                if missing:
                    self._say('组选使能全部未提交：ID%s尚未采集；D采集全部已登记B' % ','.join(map(str, missing)))
                    return
                if not self.members[key].state.fresh:
                    action = ENABLE_WITH_CAPTURE
            actions.append(action)
        self._start_bulk(keys, 'enable' if name == 'e' else 'action', actions=actions)

    def _start_review(self, keys):
        if self._settings_blocked(keys):
            return
        if any(self._parameter_blocked(key) for key in keys):
            return
        if not keys:
            self._say("本型号未选组成员；j选入当前台")
            return
        model = keys[0][0]
        for key in keys:
            fault = self.fault_statuses.get(key)
            state = self.members[key].state
            if (fault is not None and fault.transport_quarantined) or (not state.online and state.error in (2001,2003,2004)):
                reason = 'USB/CAN通信不可用' if fault is not None and fault.transport_quarantined else '设备反馈不可用'
                self._say('ID%d %s，运动状态未知；本次未提交' % (key[1],reason))
                return
            if fault is not None and fault.valid and fault.fresh and fault.motion_blocked:
                self._say('ID%d %s；v 手动清错；本次未提交（2005）' % (key[1], fault_summary(fault, model)))
                return
        if not self._group_preflight(keys, movement=True):
            return
        if self._model_busy(model):
            self._say("本型号尚有在途请求；等待终态后再审阅")
            return
        if any(k not in self.drafts for k in keys):
            self._say("每台都须输入r/p目标；缺少ID："+",".join(str(k[1]) for k in keys if k not in self.drafts))
            return
        if self._invalidate("new_review"):
            self._say("撤销旧审阅失败，本次不生成审阅")
            return
        self.ticket += 1
        targets = [dict(id=k[1], relative=self.drafts[k]["relative"], value=self.drafts[k]["value"], speed=self.speeds[k],
                        speed_unit="mm/s" if model == 0 else "legacy_B_speed_ignored") for k in keys]
        ticket = self.ticket
        self.intent_seq += 1
        intent_id = self.intent_seq
        code = self.backend.review(model, ticket, targets)
        self._record("review_submitted", model=model, ticket=ticket, targets=targets,
                     intent_id=intent_id, generation=intent_id,
                     speed_unit="mm/s" if model == 0 else "not_applicable_native_position", admission_rc=code)
        if code:
            self._say("组审阅未入队，错误码%d；未运动" % code)
            return
        state = dict(model=model, ticket=ticket, keys=tuple(keys), targets=targets, intent_id=intent_id,
                     generation=intent_id, selected_key=self.selected_key, group_mode=self.group_mode,
                     group_members=tuple(sorted(self.group_members[model])), settings=dict(self.settings),
                     config=[dict(id=k[1], scale=self.effective[k].scale, minimum=self.effective[k].minimum,
                                  maximum=self.effective[k].maximum) for k in keys],
                     started=time.monotonic(), timed_out=False, ready=False)
        for k, target in zip(keys, targets):
            self.motion_targets[k] = dict(relative=target['relative'], value=target['value'], speed=target['speed'], state='审阅中', ticket=ticket, intent_created_us=int(time.monotonic()*1e6))
        self.review_state = state
        self.review_watch[model] = state
        self.view = "review_wait"
        self._say("目标已提交，正在校验；Esc取消，空格停止")

    def _execute_direct_review(self):
        state = self.review_state
        if not state or not state.get('ready'):
            return
        model = state['model']
        changed = (self.settings != state['settings'] or self.selected_key != state['selected_key'] or
                   self.group_mode != state['group_mode'] or tuple(sorted(self.group_members[model])) != state['group_members'])
        for cfg, target in zip(state['config'], state['targets']):
            key = (model, cfg['id'])
            live = self.effective[key]
            changed = changed or ((live.scale, live.minimum, live.maximum) !=
                                  (cfg['scale'], cfg['minimum'], cfg['maximum']) or (model == 0 and self.speeds[key] != target['speed']))
        if changed or self.exiting or self.native_fault or self.release_started or self.view != 'review_wait' or self.cols < 60 or self.rows < 20:
            self._cancel_page('本次目标已撤销；未执行')
            return
        if time.monotonic()-state['ready_at'] >= 5:
            self._cancel_page('执行准入等待超时；已撤销本次目标，不自动重试')
            return
        if any(self.members[key].state.busy for key in state['keys']):
            return  # No execute call has happened yet; bounded wait for review tail only.
        self._execute_review()

    def _execute_review(self):
        state = self.review_state
        if not state or not state.get('ready'):
            return
        model, ticket = state["model"], state["ticket"]
        group = self.backend.group_snapshot(model)
        if not group.review_ready or group.review_ticket != ticket:
            self._cancel_page("审阅已失效，请重新审阅；未执行")
            return
        self.review_state = None  # Consume input authority before the only execute admission.
        self.view = "main"
        for key in state['keys']:
            self.motion_targets[key]['state'] = '执行结果待确认'
        self._record('execute_attempt', model=model, ticket=ticket, intent_id=state['intent_id'],
                     generation=state['generation'], frozen=state['frozen'])
        try:
            code = self.backend.execute(model, ticket)
        except Exception:
            for key in state['keys']:
                self.motion_targets[key]['state'] = '结果未知'
            self._record('execute_unknown', model=model, ticket=ticket, intent_id=state['intent_id'], reason='execute_exception')
            raise
        self._record("execute_submitted", model=model, ticket=ticket, intent_id=state['intent_id'],
                     generation=state['generation'], admission_rc=code, frozen=state['frozen'])
        if code:
            self.backend.invalidate(model)
            for key in state['keys']:
                self.motion_targets[key]['state'] = '被拒绝'
            self._say("执行本次未入队：%s；请重新输入目标，不自动重试" % error_text(code, 'admission'),
                      'execute_rejected', model=model, ticket=ticket, intent_id=state['intent_id'], result=code)
            return
        for key in state['keys']:
            self.motion_targets[key]['state'] = '执行已提交'
        self.executions[model] = dict(state, started=time.monotonic(), timed_out=False)
        self._say("软件组全体已入队；实际发送不能整体回滚，逐台结果仍需确认")

    def _poll_actions(self):
        for key, pending in list(self.pending_actions.items()):
            member = self.members[key]
            action = pending["action"]
            terminal = False
            result = 0
            if action == 15:
                op = member.zero_operation
                if op.operation_seq <= pending["baseline"]:
                    text = "机械零已入队；等待本次操作序号，EF尚未确认"
                elif not op.active and op.stage == 6:
                    terminal = True
                    result = op.error
                    if op.phase == 2 and op.ef_phase == 2 and op.ef_admitted and op.zero_readback_confirmed:
                        text = "机械零反馈已读回，保持失能；e/!另行操作；掉电保持待验证"
                    elif not op.ef_admitted:
                        text = "机械零结束，错误码%d；本次未发送EF，不自动重试" % op.error
                    else:
                        text = "EF结果未知，不重发；错误码%d；请核对失能反馈，掉电保持未验证" % op.error
                else:
                    stages = {1: "请求受理", 2: "排队FD", 3: "等安全失能", 4: "排队单次EF", 5: "等严格EF及零位读回"}
                    text = "机械零#%d %s；FD%s / EF%s" % (op.operation_seq, stages.get(op.stage, "等待"),
                        "已准入" if op.fd_admitted else "未准入", "已准入" if op.ef_admitted else "未准入")
            else:
                sequence, result = self.backend.action_result(*key, action)
                terminal = sequence > pending["baseline"]
                if terminal:
                    if result:
                        text = ("软件范围未修改：%s；需新鲜静止观测、无轨迹、当前坐标在区间内" % error_text(result, snapshot=member.state)
                                if action == SET_RANGE else "%s失败：%s；结果未知，不自动重试" %
                                (action_name(action), error_text(result, 'mechanical_zero' if action == 10 and key[0] == 0 else 'special' if action in (3,10,14,15,17) else None, member.state)))
                    elif action in (CALIBRATE, SET_RANGE):
                        cfg = self.effective[key] = self.backend.effective_config(*key)
                        text = ("比例有效读回 %g mm/转" % cfg.scale if action == CALIBRATE else
                                "软件范围有效读回 [%g,%g]；不写607D" % (cfg.minimum, cfg.maximum))
                    elif action == RESET:
                        text = clear_result_text(key[0], member.state, self.fault_statuses.get(key), member.diagnostics)
                        if text is None or member.state.busy:
                            terminal = False
                            text = '清错动作已处理；等待新鲜设备状态确认，不重发'
                    elif action == MECHANICAL_ZERO:
                        if key[0] == 0:
                            self.a_zero_completions[key] = sequence
                            text = mechanical_origin_result(member.state)
                        else:
                            text = "机械零反馈已读回，完成后失能；掉电保持待验证"
                    elif action == 17:
                        text = "新鲜失能状态已观测；FD结果独立保留，不表示机械制动"
                    elif action in (ENABLE, ENABLE_WITH_CAPTURE, DISABLE):
                        text = "%s已处理；使能/失能见新鲜反馈，特殊命令的未知结果仍独立保留" % action_name(action)
                    else:
                        text = "%s已处理；请核对本台反馈" % action_name(action)
                else:
                    text = "%s已入队；等待独立完成序号" % action_name(action)
            if not terminal and time.monotonic()-pending["started"] >= 5:
                text = "等待超时，结果未知；禁止重入，不重试；"+text
                if pending.get('source') == 'startup' and self.startup_acquisition_state == 'submitted':
                    # Keep the native owner and action ledger. Unknown is a UI
                    # summary, not permission to repeat FD or drop an in-flight call.
                    self.startup_acquisition_state = 'failed'
                    self._record('startup_acquisition_unknown', source='startup',
                                 ticket=pending['ticket'], ids=sorted(self.working[1]),
                                 reason='terminal_result_timeout', timeout_seconds=5)
                    self._say('启动自动采集等待超时，结果未知；继续追踪在途操作，不自动重发')
            if pending["cancelled"] and not terminal:
                text = "已请求取消，继续追踪；"+text
            if text != self.receipts.get(key):
                text = explain_message(text)
                self.receipts[key] = text
                self._record("action_progress" if not terminal else "action_finished", model=key[0], id=key[1], action=action,
                             result=result, message=text, operation_seq=member.zero_operation.operation_seq,
                             source=pending.get('source', 'manual'), ticket=pending.get('ticket'))
                if terminal:
                    self._record("action_terminal_receipt", model=key[0], id=key[1], action=action,
                        baseline=pending["baseline"], completion=member.zero_operation.operation_seq if action == 15 else sequence,
                        phase=member.phase, result=result, admitted=member.admitted,
                        online=member.state.online, fresh=member.state.fresh, enabled=member.state.enabled,
                        fault=member.state.fault, alarm=member.state.alarm, position=member.state.position,
                        velocity=member.state.velocity, zero_readback_confirmed=member.zero_operation.zero_readback_confirmed,
                        zero_phase=member.zero_operation.phase, zero_fd_phase=member.zero_operation.fd_phase,
                        zero_ef_phase=member.zero_operation.ef_phase, persistence_verified=0)
                    if action in (10, 15):
                        self._record("mechanical_zero_finished", model=key[0], id=key[1], action=action,
                            result=result, message=text, operation_seq=member.zero_operation.operation_seq,
                            zero_phase=member.zero_operation.phase if action == 15 else (2 if not result else 3),
                            zero_readback_confirmed=member.zero_operation.zero_readback_confirmed if action == 15 else int(not result),
                            persistence_verified=0)
            if terminal:
                if not result and action in (CALIBRATE, SET_RANGE):
                    cfg = self.effective[key]
                    self._settings_clear_failures(key, ('scale',) if action == CALIBRATE else ('minimum', 'maximum'))
                    self._settings_saved(key, dict(scale=cfg.scale) if action == CALIBRATE else
                                         dict(minimum=cfg.minimum, maximum=cfg.maximum))
                self._startup_member_finished(key, pending, result)
                self._bulk_member_finished(key, result, text)
                del self.pending_actions[key]
                if self.selected_key == key and self.view in ("main", "exit"):
                    self.message = text
                    if self.exiting:
                        self.exit_action_message = "[%s] ID%d：%s" % ("AB"[key[0]], key[1], text)

    def _poll_groups(self):
        for model, pending in list(self.review_watch.items()):
            group = self.groups[model]
            ticket = pending["ticket"]
            if group.completed_ticket == ticket:
                del self.review_watch[model]
                if self.review_state is not pending:
                    continue
                if group.review_ready and group.review_ticket == ticket and not group.error:
                    pending["frozen"] = [dict(id=k[1], absolute=self.members[k].state.review_target,
                        speed=self.members[k].state.review_input_speed if model == 0 else self.members[k].state.review_speed,
                        speed_unit="mm/s" if model == 0 else "not_applicable_native_position",
                        estimated_seconds=self.members[k].state.review_seconds if model == 0 else None,
                        minimum=self.effective[k].minimum, maximum=self.effective[k].maximum) for k in pending["keys"]]
                    if model == 0:
                        for item in pending['frozen']:
                            profile = self.profile_reviews.get((model, item['id']))
                            if profile is not None and profile.ready:
                                item['profile'] = dict(acceleration_mm_s2=profile.acceleration_mm_s2,
                                    deceleration_mm_s2=profile.deceleration_mm_s2,
                                    acceleration_units_s2=profile.acceleration_units_s2,
                                    deceleration_units_s2=profile.deceleration_units_s2, profile_type=profile.profile_type,
                                    token=profile.token)
                    pending['ready'] = True
                    pending['ready_at'] = time.monotonic()
                    for key, frozen in zip(pending['keys'], pending['frozen']):
                        self.motion_targets[key]['absolute'] = frozen['absolute']
                    self._say("目标校验完成，正在提交执行", "review_ready", model=model, ticket=ticket,
                              intent_id=pending['intent_id'], generation=pending['generation'],
                              speed_unit="mm/s" if model == 0 else "not_applicable_native_position", frozen=pending["frozen"])
                else:
                    self.review_state = None
                    if len(pending['keys']) == 1 and not pending['group_mode']:
                        self.edit_key = pending['keys'][0]
                        self.edit_kind = 'r' if pending['targets'][0]['relative'] else 'p'
                        self.editor = str(pending['targets'][0]['value'])
                        self.view = 'edit'
                    else:
                        self.view = 'main' if self.backend else 'discovery'
                    blockers = []
                    for key in pending["keys"]:
                        s = self.members[key].state
                        reason = "报警待确认(!)" if s.alarm else "故障/隔离" if s.fault else "未使能" if not s.enabled else "反馈过期" if not s.fresh else "状态或参数已变化"
                        native = self.native_positions.get(key)
                        if native and native.valid and native.rejection_reason == 1:
                            reason = '最终目标预测扭矩%g N*m超过主机约束%g N*m；请调整目标或Kp' % (native.predicted_nm, native.torque_limit_nm)
                        blockers.append("%s / ID%d %s" % ('AB'[key[0]], key[1], reason))
                    self._say("组审阅失败或已撤销，错误码%d；未运动；%s" % (group.error, " / ".join(blockers)),
                              "review_failed", model=model, ticket=ticket, result=group.error)
            elif time.monotonic()-pending["started"] >= 30 and not pending["timed_out"]:
                pending["timed_out"] = True
                self._invalidate("review_timeout", (model,))
                self.view = "main"
                self._say("审阅等待超时，结果未知；已撤执行权限，不自动执行或重试", "review_timeout", model=model, ticket=ticket)
        for model, execution in list(self.executions.items()):
            group = self.groups[model]
            if group.completed_ticket == execution["ticket"] and not group.execute_active and not group.review_ready:
                del self.executions[model]
                phases = [(k[1], self.member_executions[k].phase if k in self.member_executions and
                           self.member_executions[k].ticket == execution['ticket'] else self.members[k].phase)
                          for k in execution['keys']]
                for key in execution['keys']:
                    retained = self.member_executions.get(key)
                    retained = retained if retained and retained.ticket == execution['ticket'] else None
                    phase = retained.phase if retained else self.members[key].phase
                    self.motion_targets[key]['state'] = {2:'完成已确认', 3:'执行失败', 4:'结果未知'}.get(phase, '结果未知')
                    cause = {1:'反馈过期', 2:'到位超时', 3:'当前报警', 4:'当前设备故障', 5:'通信失败', 6:'已取消', 7:'启动失败'}.get(retained.cause, '') if retained else ''
                    self.receipts[key] = self.motion_targets[key]['state']+('；%s ID%d触发组停止' % (cause, retained.trigger_id) if cause else '')+'；目标与实际反馈须逐台核对'
                    if retained:
                        self._record('member_execution_terminal', model=key[0], id=key[1], **{name:getattr(retained,name) for name in ('ticket','phase','result','group_error','cause','trigger_id','stop_attempted','stop_result','completed_us')})
                self._say("组执行已终结；发送时差%dus；逐台结果：" % group.start_send_skew_us+
                          " / ".join("ID%d %s" % (i, self.phase_label(p)) for i, p in phases)+
                          ("；"+next((('ID%d到位超时；组停止，已到位成员保留' % e.trigger_id) for e in self.member_executions.values() if e.ticket == execution['ticket'] and e.cause == 2), error_text(group.error, 'motion')) if group.error else ""),
                          "execute_finished", model=model, ticket=execution["ticket"], phases=phases,
                          send_skew_us=group.start_send_skew_us, result=group.error)
            else:
                expected = max((r.get("estimated_seconds") or 0 for r in execution.get("frozen", ())), default=0)
                budget = (self.settings.get("b_arrival_timeout_ms", 30000)/1000 if model == 1 else
                          min(600., max(2., math.ceil(2*expected*1000)/1000+2)))
                elapsed = ((time.monotonic()*1e6-group.first_start_tx_us)/1e6 if group.first_start_tx_us else
                           time.monotonic()-execution["started"])
                if model == 1 and group.execute_active:
                    frozen = {row["id"]: row for row in execution.get("frozen", ())}
                    actual = [dict(id=k[1], target=frozen[k[1]]["absolute"], actual=self.members[k].state.position,
                        error=self.members[k].state.position-frozen[k[1]]["absolute"], fresh=self.members[k].state.fresh,
                        stationary_observed=self.members[k].motion.stationary_observed,
                        matched_reply_mono_us=self.members[k].diagnostics.matched_reply_mono_us,
                        first_start_tx_us=self.members[k].first_start_tx_us)
                        for k in execution["keys"] if k[1] in frozen and self.members[k].admitted and not self.members[k].motion.trajectory_active]
                    signature = tuple((r["id"], r["actual"], r["fresh"], r["stationary_observed"]) for r in actual)
                    if actual and signature != execution.get("actual_signature"):
                        execution["actual_signature"] = signature
                        self._record("execute_waiting_actual_feedback", model=model, ticket=execution["ticket"],
                                     members=actual, budget_seconds=budget,
                                     deadline_mono_us=group.first_start_tx_us+int(budget*1e6))
                if elapsed >= (budget if group.first_start_tx_us else 30) and not execution.get("timed_out"):
                    execution["timed_out"] = True
                    self._say("组执行等待超过到位观察边界，结果未知；检查电机报警及行程，!仅确认主机提示；不重试，空格/x可请求停止", "execute_wait_unknown", model=model, ticket=execution["ticket"])

    @staticmethod
    def phase_label(phase):
        return {0: "已受理", 1: "已发送", 2: "确认", 3: "失败", 4: "结果未知"}.get(phase, "未知")

    def _request_stop(self, all_members):
        self._startup_capture_cancelled = True
        self._cancel_bulk('stop_all' if all_members else 'stop_selection')
        if self.release_started:
            return
        self._invalidate("stop")
        if self.backend:
            keys = self._control_keys()
            if not all_members and self.group_mode and not keys:
                self._cancel_page('本型号未选组成员；停止未提交，j选入或空格全工作集停止')
                return
            codes = [self.backend.stop_all()] if all_members else [self.backend.request(*k, STOP) for k in keys]
            code = next((rc for rc in codes if rc), 0) if codes else 2005
            for key, pending in self.pending_actions.items():
                if all_members or key in keys:
                    pending["cancelled"] = True
            self._record("stop_requested", all_members=all_members, key=self.selected_key,
                         members=[k[1] for k in keys], results=codes, result=code)
            if code:
                self._cancel_page(("全部停止请求未全部受理；错误码%d，逐台结果未知/待核对" if all_members else
                                   "本台停止请求未受理；错误码%d，物理结果未知/待核对") % code)
                return
        elif self.task_kind == "multi_backend":
            if all_members:
                self.stop_when_open = True
            elif self.selected_key:
                self.stop_axes_when_open.add(self.selected_key)
        elif self.task_kind == "multi_discovery":
            self.discovery_cancelled = True
        elif self.discovery:
            self.discovery_cancelled = True
            if self.task_kind != "multi_discovery_destroy":
                self._cancel_discovery_owner()
        if not self.discovery_cancel_error:
            self._cancel_page("已请求全部停止；仍需逐台反馈确认" if all_members else
                              "已请求选中组全部停止；仍需逐台反馈确认" if self.group_mode else "已请求当前台停止；同型号组在途时联停，尚非机械停机确认")

    def _finish_multi_close(self):
        self.backend_closed = True
        self._schedule_destroy("multi_destroy", self.backend.destroy)

    def _finish_without_backend(self):
        self._settings_poll()
        if self.member_state and not self.member_state.finish():
            self.settings_closing = True
            self.message = '通信已关闭；等待持久设置写入结束，未确认保存前不退出'
            return
        self.settings_closing = False
        self._settings_poll()
        if self.settings_error:
            self.exit_receipt += ' '+self.settings_error
        if self.logger:
            self._schedule("multi_logger_close", self._close_logger)
        else:
            self.exit_ready, self._running = True, False

    def _close_logger(self):
        """Runs only in the existing background worker, including final disk IO."""
        status = self.logger.close()
        if isinstance(status, dict) and status.get("worker_alive"):
            raise RuntimeError("日志工作线程仍在写入；q重试关闭，引用仍保留")
        if isinstance(status, dict) and hasattr(self.logger, "directory"):
            try:
                (self.logger.directory / "ui-close-status.json").write_text(json.dumps(status, ensure_ascii=False, indent=2)+"\n")
            except OSError as exc:
                status = dict(status, errors=status.get("errors", 0)+1, last_error=str(exc))
        return status

    def release_eligible(self):
        if not self.backend or not self.exiting or self.release_started or self.pending_actions or self.parameter_pending or self.bulk or self.executions or self.review_watch:
            return False
        # Native eligibility includes the narrowly defined hard transport
        # quarantine exception for A. Do not infer it from alarm/error alone.
        return bool(self.members and all(s.motion.resource_release_eligible for s in self.members.values()))

    def _poll_multi_close(self):
        if not self.backend or self.task or self.cleanup_failed or self.backend_closed:
            return
        if self.release_started:
            self._schedule("multi_release", lambda: self.backend.release_unknown(2))
            return
        code = self.backend.close()
        status_query = getattr(self.backend, 'close_status', None)
        status = status_query() if callable(status_query) else None
        if not code or (status is not None and status.resources_closed):
            # Cleanup may finish between Close's Busy return and this cache
            # read. Preserve its terminal error, never report Busy as failure.
            terminal_code = (status.result or (code if code != 2002 else 0)
                             if status is not None and status.resources_closed else code)
            self._finalize_closed_owner(terminal_code, status, close_poll_result=code)
        else:
            if status is not None:
                signature = (status.guard, status.model, status.id, status.cleanup_active, status.resources_closed, code)
                if signature != getattr(self, '_last_close_guard', None):
                    self._last_close_guard = signature
                    if status.guard == 3 and status.model == 1 and status.id in self.working[1]:
                        blocker = (1, status.id)
                        # Focus the first blocker once. Any later navigation
                        # belongs to the operator, including across a changed
                        # native guard or a different blocking motor.
                        if self._exit_focus_follow and not self._exit_focus_applied:
                            previous = self.selected_key
                            self._exit_focus_applied = True
                            self.model, self.cursor[1] = blocker
                            self._record('exit_blocker_selected', model=1, id=status.id,
                                         previous_model=previous[0] if previous else None,
                                         previous_id=previous[1] if previous else None,
                                         reason='enabled_b_close_guard')
                    self._record('close_guard', guard=status.guard, model=status.model, id=status.id,
                                 cleanup_active=status.cleanup_active, resources_closed=status.resources_closed, result=code)
                # q authorizes communication cleanup, not FD/disable or motion.
                # Native alone decides eligibility, retaining unknown observations.
                if not status.cleanup_active and status.guard in (4, 5, 6) and self.release_eligible():
                    release = self.backend.release_unknown(2)
                    after = status_query()
                    if release == 0 or (release == 2002 and (after.cleanup_active or after.release_unknown)):
                        self.release_started = True
                        self.exit_receipt = '通信退出：物理停止、失能及未确认动作结果仍未知。'
                        self._record('exit_unknown_release_requested', result=release, interaction_policy='direct')
                        if release == 0:
                            self._finish_multi_close()
                        return
                guards = {1:'等待原生排队任务', 2:'等待原生操作结束', 3:'B仍使能', 4:'设备反馈过期',
                          5:'运动状态待确认', 6:'原生释放条件未满足', 7:'等待通信/日志关闭'}
                self.exit_message = '退出：'+guards.get(status.guard, '原生守卫等待')+' [%s]ID%d；d本台失能 D全部B采集' % ('AB'[status.model] if status.model in (0,1) else '?', status.id)
                if self.view == 'exit':
                    self.message = self.exit_message
                return
            self.exit_message = "退出等待（%d）：u核验未知通信释放；D/d需先承托负载" % code
            if self.view == "exit":
                self.message = self.exit_action_message or self.exit_message

    def _finalize_closed_owner(self, code, status=None, close_poll_result=None):
        """Native resource completion is authoritative even after HAL Close error.

        Preserve the close error/physical uncertainty and any unresolved ledgers;
        a closed owner cannot complete another host transaction. The existing
        backend_closed/task fences guarantee exactly one Destroy attempt.
        """
        cache_error = None
        try:
            self._refresh_members()
            self._poll_actions()
            self._poll_groups()
            self._poll_bulk()
        except (RuntimeError, ValueError, OSError) as exc:
            cache_error = self._diagnostic(exc, 'closed_owner_final_cache')
            self._record('closed_owner_cache_unknown', close_result=code, diagnostic=cache_error)
        unresolved = bool(self.pending_actions or self.parameter_pending or self.executions or self.review_watch)
        unknown = bool(code or cache_error or unresolved or (status is not None and status.release_unknown))
        if unresolved:
            self._record('session_closed_with_unknown_results', pending_actions=[list(k) for k in self.pending_actions],
                         parameter_pending=[list(k) for k in self.parameter_pending], executions=list(self.executions),
                         review_watch=list(self.review_watch), physical_state='unknown')
        if code:
            self.exit_receipt = '通信资源已关闭；关闭失败（错误码%d）；物理停止/失能及未确认动作结果仍未知，请保留日志。' % code
        elif unknown:
            self.exit_receipt = '通信资源已关闭；未确认动作与物理停止/失能状态仍未知，请保留日志。'
        self._record('session_close_terminal', close_result=code, resources_closed=True,
                     close_poll_result=code if close_poll_result is None else close_poll_result,
                     native_result=status.result if status is not None else code,
                     release_unknown=bool(status is not None and status.release_unknown),
                     unresolved_results=unresolved, physical_state='unknown' if unknown else 'see_retained_observations')
        self._finish_multi_close()

    def _refresh_members(self):
        self.groups = {m: self.backend.group_snapshot(m) for m in (0, 1)}
        for model, ids in self.working.items():
            for identity in sorted(ids):
                key = (model, identity)
                member = self.members[key] = self.backend.member_snapshot(*key)
                fault = self.fault_statuses[key] = self.backend.fault_status(*key)
                cfg = self.effective[key] = self.backend.effective_config(*key)
                state = member.state
                execution_query = getattr(self.backend, 'member_execution', None)
                if callable(execution_query):
                    self.member_executions[key] = execution_query(*key)
                query = getattr(self.backend, 'native_position', None)
                if model == 1 and callable(query):
                    self.native_positions[key] = query(*key)
                mode_query = getattr(self.backend, 'b_motion_mode', None)
                if model == 1 and self.debug_mode and callable(mode_query):
                    self.b_motion_modes[key] = mode_query(identity)
                if model == 0:
                    self._refresh_a_zero_receipt(key, state)
                observed = (state.online, state.fresh, state.enabled, state.moving, state.fault, state.alarm,
                            state.error, member.phase, cfg.scale, cfg.minimum, cfg.maximum,
                            cfg.motion_timed_out, cfg.motion_stop_error, member.motion.stationary_observed,
                            member.motion.trajectory_active, fault.valid, fault.fresh, fault.device_fault,
                            fault.warning, fault.active_alarm, fault.motion_blocked, fault.transport_quarantined,
                            fault.statusword, fault.error_register, fault.last_device_error, fault.fault_bits)
                if observed != self.last_log_states.get(key):
                    self.last_log_states[key] = observed
                    self._record("member_state_changed", model=model, id=identity, online=state.online,
                                 fresh=state.fresh, enabled=state.enabled, fault=state.fault, alarm=state.alarm,
                                 position=state.position, velocity=state.velocity, phase=member.phase,
                                 scale=cfg.scale, minimum=cfg.minimum, maximum=cfg.maximum,
                                 motion_timed_out=cfg.motion_timed_out, motion_stop_error=cfg.motion_stop_error,
                                 stationary_observed=member.motion.stationary_observed, trajectory_active=member.motion.trajectory_active,
                                 device_fault=fault.device_fault, device_warning=fault.warning,
                                 active_alarm=fault.active_alarm, motion_blocked=fault.motion_blocked,
                                 transport_quarantined=fault.transport_quarantined, statusword=fault.statusword,
                                 error_register=fault.error_register, last_device_error=fault.last_device_error, fault_bits=fault.fault_bits)
        self._parameters_poll()
        self._update_connection([m.state for m in self.members.values()], list(self.fault_statuses.values()))

    def _poll_log_status(self):
        if self.logger:
            try:
                status = self.logger.status()
                if status.get("errors") or status.get("dropped"):
                    self.log_error = "日志异常：错误%d/丢弃%d；请保存原始日志" % (status.get("errors", 0), status.get("dropped", 0))
            except Exception as exc:
                self.log_error = "日志异常：%s；请保存原始日志" % self._diagnostic(exc, 'logger_status')

    def poll(self):
        self._poll_log_status()
        self._settings_poll()
        if self.settings_closing:
            self._finish_without_backend()
            return
        try:
            return self._poll_multi()
        except (RuntimeError, ValueError, OSError) as exc:
            self._native_failure(exc)

    def _poll_multi(self):
        if self.exit_ready:
            return
        if self.suspend_requested:
            self.suspend_requested = False
            self._say("硬件会话不能挂起；请q关闭后返回shell")
        if self.interrupt_requested:
            self.interrupt_requested = False
            self.dispatch_key("q", 3)
        self._collect_multi_task()
        if self.task_kind in ("multi_release", "multi_destroy", "multi_logger_close") or self.cleanup_failed or self.backend_closed:
            return
        if self.release_started:
            self._poll_multi_close()
            return
        if not self.backend:
            if self.discovery_factory and not self.started_discovery and not self.exiting:
                self._begin_discovery()
            self._poll_multi_discovery()
            return
        try:
            self._refresh_members()
            self._poll_motion_mode()
            self._automatic_startup_acquisition()
            self._poll_actions()
            self._poll_groups()
            self._poll_bulk()
            self._settings_restore_poll()
            self._execute_direct_review()
            if self.view == "review_wait" and self.review_state and self.review_state.get('ready'):
                group = self.groups[self.review_state["model"]]
                if not group.review_ready or group.review_ticket != self.review_state["ticket"]:
                    self._cancel_page("审阅已失效；须重新完整审阅")
            if self.exiting:
                self._poll_multi_close()
        except (RuntimeError, ValueError, OSError) as exc:
            self._native_failure(exc)
            self._record("cache_failed", error=str(exc))

    def dispatch_key(self, name, key):
        was_editing = self.view == 'edit'
        editor_before = self.editor
        if was_editing and name == 'enter':
            self.edit_feedback = None
        try:
            result = self._dispatch_multi_key(name, key)
            if self.view == 'edit':
                if not was_editing or (name != 'enter' and self.editor != editor_before):
                    self.edit_feedback = None
                elif was_editing and name == 'enter' and self.edit_feedback is None:
                    # The editor remained open: parsing/parameter admission was
                    # rejected. Capture this submission, not a later poll's text.
                    self.edit_feedback = dict(message=self.message, input_text=editor_before,
                                              observations=[], all_unsubmitted=True)
            return result
        except (RuntimeError, ValueError, OSError) as exc:
            self._native_failure(exc)
            self._record("native_failed", error=str(exc))
            return False

    def _dispatch_multi_key(self, name, key):
        if self.exit_ready:
            return True
        if self.cleanup_failed:
            if self.backend and not self.backend_closed and not self.release_started and (key == 32 or name in (" ", "x")):
                # A failed release call is not evidence that the native owner
                # is closed. Keep Stop reachable; the native gate arbitrates.
                self._request_stop(key == 32 or name == " ")
                return False
            if name == "q" or key == 3:
                self.cleanup_failed = False
                if self.backend_closed and self.backend:
                    self._finish_multi_close()
                elif self.discovery:
                    # Destroy is only scheduled after a resources_closed snapshot.
                    self._schedule_destroy("multi_discovery_destroy", self.discovery.destroy)
                elif not self.backend:
                    self._finish_without_backend()
            return False
        if self.release_started or self.task_kind in ("multi_release", "multi_destroy", "multi_logger_close"):
            self.message = "通信资源释放中，已停止接纳新命令；结果仍未知"
            return False
        if key == 26:
            self.suspend_requested = True
            return False
        if key == 32 or name == " ":
            self._request_stop(True)
            return False
        if name == "x":
            self._request_stop(False)
            return False
        if key == 3 or name == "q":
            cancel_attempts = self.discovery_cancel_attempts
            if not self.exiting:
                self.exiting = True
                self.view = "exit"
                self._request_stop(True)
                self._record("exit_requested")
            if not self.backend:
                if self.discovery:
                    # _request_stop already requested cancellation on the first
                    # q. Do not submit it twice while waiting for native close.
                    if ((not self.discovery_cancelled or self.discovery_cancel_error) and
                            self.discovery_cancel_attempts == cancel_attempts):
                        self.discovery_cancelled = True
                        if self.task_kind not in ("multi_discovery_destroy", "multi_backend"):
                            self._cancel_discovery_owner()
                elif not self.task:
                    self._finish_without_backend()
                    return self.exit_ready
            else:
                self._poll_multi_close()
            return False
        if self.exiting and name in ('up', 'down', 'tab') and self._exit_focus_follow:
            self._exit_focus_follow = False
            self._record('exit_focus_follow_cancelled', key_name=name,
                         model=self.model, id=self.cursor[self.model], automatic_follow=False)
        if (self.cols < 60 or self.rows < 20) and not self._floor_key_allowed(name, key):
            self.message = "终端过小；39列10行起可处理退出操作，空格/x停止、q退出"
            return False
        if self.native_fault and not self._recovery_key_allowed(name, key):
            self.message = self.native_error
            return False
        if self.motion_mode_pending and name not in ('?', 'i', 'P', 'pgup', 'pgdn', 'esc'):
            self._say('B模式配置中：对象与参数已冻结；空格/x停止，q退出')
            return False
        if self.bulk and name not in ('?', 'i', 'P', 'pgup', 'pgdn', 'esc'):
            self._say('组操作进行中：选组、参数和运动已冻结；空格/x停止，q退出')
            return False
        if (self.restore_queue or self.restore_active) and name not in ('?', 'i', 'P', 'esc', 'up', 'down', 'tab'):
            self._say('持久参数恢复中；等待逐台真实结果，空格/x停止、q退出')
            return False
        if self.view == 'parameters' and name in ('s', 'l', 'c', 'a', 'k', 't', 'n', 'h', 'w'):
            self.view = 'main'
        if self._parameter_key_event(name, key):
            return False
        if name == "esc":
            self._cancel_bulk('escape')
            if not self.backend and self.task_kind == "multi_discovery":
                self.discovery_cancelled = True
            elif not self.backend and self.discovery:
                self.discovery_cancelled = True
                if self.task_kind not in ("multi_discovery_destroy", "multi_backend"):
                    self._cancel_discovery_owner()
            if self.backend:
                for member_key, pending in self.pending_actions.items():
                    if pending["action"] in (10, 15):
                        self.backend.request(*member_key, STOP)
                        pending["cancelled"] = True
            self._cancel_page("已取消页面及旧审阅；在途动作继续追踪，不重试")
            return False
        if self.exiting:
            allowed_confirm = self.view == "confirm" and self.confirm_action in (DISABLE, "release_unknown", "acquire_all_b") and name in ("enter", "y")
            if not allowed_confirm and name not in ("tab", "up", "down", "d", "D", "!", "?", "u"):
                self.message = "退出中可停止、切台、D全部B采集、d失能、!报警、u释放未知通信"
                return False
        if self.view == 'edit' and not self.parameter_kind and name in ('tab', 'up', 'down', '?', 'i'):
            self._say('输入对象已锁定；Esc取消后切台')
            return False
        if name == 'P' and self.backend and self.view != 'edit':
            self.page_scroll = 0
            self.view = 'main' if self.view == 'parameters' else 'parameters'
            return False
        if name == 'i':
            self._invalidate('diagnostics')
            self.page_scroll = 0
            self.view = 'main' if self.view == 'diagnostics' else 'diagnostics'
            return False
        if name == "?":
            self._invalidate("help")
            self.page_scroll = 0
            self.view = "main" if self.view == "help" and self.backend else "discovery" if self.view == "help" else "help"
            return False
        if self.view in ("help", 'diagnostics', 'parameters'):
            if name in ("up", "down", "pgup", "pgdn"):
                self.page_scroll = max(0, self.page_scroll+{"up": -1, "down": 1, "pgup": -8, "pgdn": 8}[name])
            return False
        if self.view == 'edit' and name in ('tab', 'up', 'down', '?', 'i'):
            self._say('输入对象已锁定；Esc取消后切台')
            return False
        if name == "tab":
            self.model = 1-self.model
            self._cancel_page("当前型号："+"AB"[self.model])
            return False
        if name in ("up", "down") and self.view != "edit":
            self._select(1 if name == "down" else -1)
            return False
        if name in ("pgup", "pgdn") and self.view in ("review", "review_wait"):
            self.page_scroll = max(0, self.page_scroll+(8 if name == "pgdn" else -8))
            return False
        if not self.backend:
            if name == "j" and self.discovery_complete and not self.discovery_open_attempted:
                identity = self.cursor[self.model]
                if identity is not None:
                    chosen = self.working[self.model]
                    if identity in chosen:
                        chosen.remove(identity)
                    elif len(chosen) < MAX_MEMBERS[self.model]:
                        chosen.add(identity)
                    else:
                        self._say("工作集已达到本型号上限%d" % MAX_MEMBERS[self.model])
                    self._record("working_set_changed", model=self.model, ids=sorted(chosen))
            elif name == "enter":
                self._open_multi()
            elif name == "R" and (not self.discovery or self._discovery_handoff_ready()) and not self.task:
                self._begin_discovery()
            return False
        if self.view == "edit":
            if key == 21 and (self.edit_kind == "k" or
                              (self.debug_mode and self.edit_key and self.edit_key[0] == 1 and
                               self.edit_kind in ('s', 'w'))):
                self.editor = ""
            elif name == "enter":
                self._finish_edit()
            elif name == "backspace" or key in (8, 127):
                self.editor = self.editor[:-1]
            elif 0 <= key < 128 and chr(key) in "0123456789+-.eE,":
                self.editor += chr(key)
            return False
        if self.view == "review_wait":
            if name in ('r', 'p', 's', 'l', 'c', 'a'):
                self._cancel_page('旧目标已取消')
            else:
                return False
        current = self.selected_key
        keys = self._control_keys()
        if name in ('r', 'p', 'f', 'b', 'e') and self._settings_blocked(keys):
            return False
        if name == 'h' and self.debug_mode and self.model == 1:
            if not keys:
                self._say('本型号未选组成员；j选入当前台，J全选')
            elif any(k not in self.b_motion_modes for k in keys):
                self._say('B实际模式缓存未知；未提交，请更新同套完整交付包')
            else:
                # A mixed selection explicitly becomes host stepping. A common
                # host-step selection switches back to native final position.
                mode = 0 if all(self.b_motion_modes[k].mode == 1 for k in keys) else 1
                self._submit_motion_mode(keys, mode=mode)
        elif name == "g" and not self.exiting:
            self._invalidate("group_mode")
            self.group_mode = not self.group_mode
            self._say("同型号组模式：j选台/J全选；参数同时设置，r/p输入后Enter整组执行" if self.group_mode else "单台模式；r/p输入后Enter执行")
        elif name == "j" and self.group_mode and current:
            self._invalidate("group_selection")
            chosen = self.group_members[self.model]
            chosen.remove(current[1]) if current[1] in chosen else chosen.add(current[1])
            self._record("group_selection_changed", model=self.model, ids=sorted(chosen))
        elif name == 'J' and self.group_mode:
            self._invalidate('group_selection')
            self.group_members[self.model] = set() if self.group_members[self.model] == self.working[self.model] else set(self.working[self.model])
            self._record('group_selection_changed', model=self.model, ids=sorted(self.group_members[self.model]))
        elif name == "R":
            self._say('r/p输入一次同一目标，Enter直接执行；无需R启动')
        elif self.group_mode and name in ('e', 'd', 'v', 'm', 'z', '!'):
            self._group_action(name, keys)
        elif name in ("r", "p", "s", "l", "c", "a", "k", "w") and current:
            if not keys:
                self._say('本型号未选组成员；j选入当前台，J全选')
            elif name == 'k' and self.model == 0:
                self._say('Kp/Kd/主机扭矩仅适用于B')
            elif name == 'l' and self.model == 1 and self.debug_mode:
                self._say('B调试模式：软件限位关闭；协议角度编码范围仍有效')
            elif name == 'w' and not (self.model == 1 and self.debug_mode):
                self._say('每帧步幅仅适用于B调试主机步进')
            elif name in ('s', 'w') and self.model == 1 and not (
                    self.debug_mode and all(k in self.b_motion_modes and self.b_motion_modes[k].mode == 1 for k in keys)):
                self._say('B原生位置不提供限速；先h将所选成员切为主机步进' if self.debug_mode else 'B原生位置模式不提供限速；s仅适用于A，?查看说明')
            elif self._model_busy(self.model):
                self._say("当前型号有在途请求，等待终态后编辑")
            elif name == "c" and self.model == 1:
                self._say("B直接使用关节度数；A才有mm/转比例标定")
            else:
                self._invalidate("edit")
                self.edit_key, self.edit_kind, self.editor = current, name, ""
                if name in ('s', 'w') and self.model == 1:
                    cached = self.b_motion_modes[keys[0]]
                    # Roundtrip the actual double: %g can round the default
                    # speed above its native upper bound and reject plain Enter.
                    self.editor = format(cached.speed_deg_s if name == 's' else cached.max_step_deg, '.17g')
                if name == 'k':
                    self.tuning_prefill_key = current if not self.debug_mode or current in keys else keys[0]
                    tuning = self.p65_tunings.get(self.tuning_prefill_key)
                    if tuning is None or any(k not in self.p65_tunings for k in keys):
                        self._say('B有效参数缓存未知；未打开编辑，不用示例值替代')
                        return False
                    self.editor = ('%g,%g' % (tuning.kp, tuning.kd) if self.debug_mode else
                                   '%g,%g,%g' % (tuning.kp, tuning.kd, tuning.torque_limit_nm))
                self.edit_keys = tuple(keys)
                self.view = "edit"
        elif name in ("f", "b") and current:
            if not keys:
                self._say('本型号未选组成员；j选入当前台，J全选')
            elif self.group_mode and len({self.steps[k] for k in keys}) > 1:
                self._say('组选点动步长混合；先a设置共同步长，本次未运动')
            else:
                for member_key in keys:
                    self.drafts[member_key] = dict(relative=True, value=self.steps[member_key]*(1 if name == 'f' else -1))
                self._start_review(keys)
        elif name == "m" and current:
            self._confirm_member(15 if self.model else 10)
        elif name == "D":
            self._confirm_member("acquire_all_b")
        elif name == "d" and current:
            self._confirm_member(DISABLE)
        elif name == "v" and current:
            self._confirm_member(RESET)
        elif name == "e" and current:
            if self.model == 1:
                # Re-age the read-only cache at this key, rather than trusting
                # the previous 30ms frame near B's 100ms freshness boundary.
                self.members[current] = self.backend.member_snapshot(*current)
                for identity in sorted(self.working[1]):
                    if identity != current[1]:
                        member_key = (1, identity)
                        self.members[member_key] = self.backend.member_snapshot(*member_key)
                fault = self.fault_statuses.get(current)
                missing = self._uncaptured_b_siblings(current)
                device_blocked = fault is not None and (fault.transport_quarantined or
                    (fault.valid and (fault.device_fault or fault.active_alarm or fault.motion_blocked)))
                if missing and not device_blocked and self.members[current].state.error in (0,2001,2004):
                    self._say("使能未提交：同帧B ID%s尚未采集；启动采集未完成，D可手动重采" %
                              ','.join(map(str, missing)), "enable_waits_for_b_capture",
                              model=1, id=current[1], uncaptured_sibling_ids=list(missing))
                    return False
            if self.model == 1 and not self.members[current].state.fresh:
                self._confirm_member(ENABLE_WITH_CAPTURE)
            else:
                self._submit_action(current, ENABLE)
        elif name == "z" and current:
            self._submit_action(current, ZERO)
        elif name == "!" and current:
            self._submit_action(current, ACK)
        elif name == "u" and self.exiting:
            if self.release_eligible():
                self._confirm_member("release_unknown")
            else:
                self._say("释放通信尚不允许：须满足原生资源边界且无在途请求")
        return False

    def _submit_motion_mode(self, keys, **changes):
        keys = tuple(keys)
        if not keys or not self.debug_mode or any(k[0] != 1 for k in keys):
            self._say('B调试组选为空或模式不可用；未提交')
            return
        if self._model_busy(1):
            self._say('B仍有在途操作；模式本次未提交，不自动重试')
            return
        if any(k not in self.b_motion_modes for k in keys) or not callable(getattr(self.backend, 'set_b_motion_mode', None)):
            self._say('B实际模式缓存或接口未知，请更新同套完整交付包')
            return
        frozen = [dict(id=k[1], mode=self.b_motion_modes[k].mode,
                       speed_deg_s=self.b_motion_modes[k].speed_deg_s,
                       max_step_deg=self.b_motion_modes[k].max_step_deg) for k in keys]
        for row in frozen:
            row.update(changes)
        baseline = {k: self.b_motion_modes[k].completion for k in keys}
        if self._invalidate('b_motion_mode'):
            self._say('撤销旧目标失败；B模式本次未提交')
            return
        # Consume once; an exception means Unknown and must never replay Enter.
        self.view = 'main'
        self.motion_mode_pending = dict(keys=keys, baseline=baseline, started=time.monotonic(), timed_out=False)
        result = self.backend.set_b_motion_mode(frozen)
        self._record('b_motion_mode_submitted', members=frozen, admission_rc=result)
        if result:
            self.motion_mode_pending = None
            self._say('B模式全部未入队：'+error_text(result)+'；不自动重试')
        else:
            self._say('B模式配置中，等待所选成员共同终态；切换不运动')

    def _poll_motion_mode(self):
        pending = self.motion_mode_pending
        if not pending:
            return
        states = [self.b_motion_modes.get(k) for k in pending['keys']]
        if all(s and s.completion > pending['baseline'][k] and not s.pending
               for k, s in zip(pending['keys'], states)):
            result = next((s.result for s in states if s.result), 0)
            message = 'B模式全部配置已确认' if not result else 'B模式全部未应用：'+error_text(result)+'；不自动重试'
            for k in pending['keys']:
                self.receipts[k] = message
            self._record('b_motion_mode_finished', ids=[k[1] for k in pending['keys']], result=result,
                         modes=[s.mode for s in states], generations=[s.generation for s in states])
            self.motion_mode_pending = None
            self._say(message)
        elif time.monotonic() - pending['started'] > 5 and not pending['timed_out']:
            pending['timed_out'] = True
            self._say('B模式等待超时，结果未知；保留跟踪，不自动重试；空格停止/q退出')

    def _finish_edit(self):
        key, kind = self.edit_key, self.edit_kind
        keys = self.edit_keys or (key,)
        if tuple(keys) != self._control_keys():
            self._cancel_page('组选或输入对象已变化；本次未提交，请重新输入')
            return
        try:
            if kind in ('s', 'w') and key[0] == 1 and self.debug_mode:
                value = float(self.editor)
                if not math.isfinite(value) or value <= 0:
                    raise ValueError()
                if any(k not in self.b_motion_modes or self.b_motion_modes[k].mode != 1 for k in keys):
                    self._say('所选B须全部处于主机步进；本次未提交')
                    return
                self._submit_motion_mode(keys, **{'speed_deg_s' if kind == 's' else 'max_step_deg': value})
                return
            if kind == 'k':
                from .state import validate_member
                values = tuple(map(float, self.editor.split(',')))
                if len(values) != (2 if self.debug_mode else 3):
                    raise ValueError()
                if any(k not in self.p65_tunings for k in keys):
                    self._say('B有效参数缓存未知；全部未提交')
                    return
                member_values = {k: values + (self.p65_tunings[k].torque_limit_nm,) if self.debug_mode else values for k in keys}
                for proposal in member_values.values():
                    validate_member(1, dict(zip(('kp', 'kd', 'torque_limit_nm'), proposal)))
                if not self._group_preflight(keys):
                    return
                if self.group_mode:
                    self._start_bulk(keys, 'tuning', values, member_values=member_values)
                else:
                    self._submit_tuning(key, member_values[key])
                    self.view = 'main'
                return
            if kind == "l":
                lower, upper = parse_range_endpoints(self.editor)
                if not self._group_preflight(keys, limits=(lower, upper)):
                    return
                if self.group_mode:
                    self._start_bulk(keys, 'range', (lower, upper))
                else:
                    self._set_range(key, lower, upper)
                return
            value = float(self.editor)
            if not math.isfinite(value):
                raise ValueError()
            if kind in ("s", "a", "c") and value <= 0:
                raise ValueError()
            if kind in ('s', 'a') and self.group_mode and not self._group_preflight(keys):
                return
            if kind in ('s', 'a') and self.group_mode:
                self.bulk_seq += 1
                self._record('group_setting_applied', operation_id=self.bulk_seq, model=key[0],
                             members=[k[1] for k in keys], kind=kind, value=value)
            if kind == "s":
                if key[0] == 1:
                    self._say("B原生位置模式不提供限速；未修改")
                    return
                for member_key in keys:
                    self.speeds[member_key] = value
                    self._settings_saved(member_key, dict(speed_mm_s=value))
                self._say(("组选共同" if self.group_mode else "本台")+"下次审阅速度已设置；旧审阅失效", "speed_changed", model=key[0], id=key[1], members=[k[1] for k in keys], speed=value,
                          speed_unit="mm/s" if key[0] == 0 else "deg/s")
                self.view = "main"
            elif kind == "a":
                for member_key in keys:
                    self.steps[member_key] = value
                    self._settings_saved(member_key, dict(step=value))
                self.view = "main"
                self._say(("组选共同" if self.group_mode else "本台")+"点动步长已设置")
            elif kind == "c":
                self.view = "main"
                if self.group_mode:
                    self._start_bulk(keys, 'action', (value,), actions=[CALIBRATE]*len(keys))
                else:
                    self._submit_action(key, CALIBRATE, value)
            else:
                for member_key in keys:
                    self.drafts[member_key] = dict(relative=kind == "r", value=value)
                self.view = "main"
                self._start_review(keys)
        except (ValueError, OverflowError) as exc:
            message = (("请输入Kp,Kd；范围(0,500]、(0,5]；增益量化须非零" if self.debug_mode else "请输入Kp,Kd,主机扭矩；范围(0,500]、(0,5]、(0,100]N·m") if kind == "k" else "请输入两个不同的有限端点，格式：端点1,端点2" if kind == "l"
                       else "请输入有限数值；速度、步长和比例须大于零")
            if kind == "k" and str(exc).startswith("B"):
                message = str(exc)
            self._say(message, "input_rejected", key=key, kind=kind, input_text=self.editor)

    def hints(self):
        return ["空格全停", "x当前停", "q退出"]

    def build(self):
        from .multi_render import build_frame
        return build_frame(self)

    def emit_summary(self):
        from .multi_render import page_rows
        print("机身抬降 / 多电机 / "+("模拟" if self.mock else "真实设备"))
        if self.debug_mode:
            print("B调试：软件限位关闭 / 主机扭矩上限关闭；A保持普通限制；k输入Kp,Kd")
        print("\n".join(page_rows(self, plain=True)))
        print("状态："+self.message)
        if self.log_error:
            print(self.log_error)
        if self.native_error:
            print(self.native_error)
        print("空格全部停止；x当前停止；q/Ctrl-C退出。--no-tui逐行交互。")

    def run_plain(self):
        from .multi_render import page_rows
        aliases = {"": "enter", "回车": "enter", "切换": "tab", "返回": "esc", "停止": " ", "帮助": "?", "上": "up", "下": "down"}
        print("多电机中文线性会话：逐行输入键；j选台，Tab切型号；r 12回车执行；组内一次输入整组执行。")
        last = None
        last_error = None
        eof = False
        self._running = True
        try:
            while self._running and not self.exit_ready:
                self.poll()
                errors = self.log_error + ("；" if self.log_error and self.native_error else "") + self.native_error
                if errors and errors != last_error:
                    print(errors, flush=True)
                    last_error = errors
                if self.message != last:
                    print("状态："+self.message, flush=True)
                    last = self.message
                if eof:
                    time.sleep(.03)
                    continue
                if not select.select([sys.stdin], [], [], .03)[0]:
                    continue
                raw = sys.stdin.readline()
                if not raw:
                    eof = True
                    self.dispatch_key("q", 3)
                    continue
                text = raw.rstrip("\r\n")
                if text == "状态":
                    self.emit_summary()
                    continue
                name = aliases.get(text, text)
                pieces = text.split(maxsplit=1)
                if len(pieces) == 2 and pieces[0] in ("r", "p", "s", "l", "c", "a", "t", "n"):
                    self.dispatch_key(pieces[0], ord(pieces[0]))
                    for ch in pieces[1]:
                        self.dispatch_key(ch, ord(ch))
                    self.dispatch_key("enter", 10)
                elif len(name) == 1 or name in ("enter", "tab", "esc", "up", "down"):
                    self.dispatch_key(name, {"enter": 10, "tab": 9, "esc": 27}.get(name, ord(name) if len(name) == 1 else -1))
                else:
                    print("无法识别，输入帮助查看按键。", flush=True)
                print("\n".join(page_rows(self, plain=True)), flush=True)
        finally:
            if self.pool:
                self.pool.shutdown(wait=False)
            if self.exit_receipt:
                print(self.exit_receipt, flush=True)
        return 0
