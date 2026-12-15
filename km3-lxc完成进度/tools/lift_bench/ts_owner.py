"""One TS5009 actor owns every ABI call, including create and close/destroy.

The draw thread sees immutable published copies. STOP/close cancel unadmitted
work and run before ordinary work. A blocking native call cannot be preempted.
Unknown action outcomes are retained and never retried.
"""
from collections import deque
from concurrent.futures import Future
from copy import deepcopy
import math
import threading
import time

from .ts_onboarding import plan_ts_onboarding

from ts5009_bench.abi import (
    BRAKE_TOGGLE, BenchError, CLEAR_FAULT, COMMAND_REJECTED, MAINTENANCE_ACTIONS,
    MaintenanceUnavailable, RUN, SET_MECHANICAL_ZERO, SET_SESSION_ZERO,
)


def _zero_reply_text(receipt):
    layout = receipt.get('reply_layout')
    offset = receipt.get('encoder_offset')
    if layout == 'bus_identical' and 'encoder_offset' in receipt and offset is None:
        return '收到总线同形回包（不解析零偏），保持停止，待人工重新上电核实'
    if layout == 'field_variant' and 'encoder_offset' in receipt and offset is None:
        return '收到兼容格式回包（不解析零偏），保持停止，待人工重新上电核实'
    if layout in (None, 'v2_35') and type(offset) is int and 0 <= offset <= 65535:
        return '收到回包（偏移 %d），保持停止，待重新上电核实' % offset
    return None


class MaintenanceFailure(RuntimeError):
    def __init__(self, text, quarantine=False):
        super().__init__(text)
        self.quarantine = quarantine


class SubmissionRefused(RuntimeError):
    """A new request was not submitted to the native backend."""


def mechanical_zero_range_issue(nodes, rows):
    """Reject group zero when raw-count limits are configured."""
    if len(nodes) > 1:
        blocked = [node for node in nodes if any(
            rows.get(node, {}).get(key) is not None for key in ('soft_min_raw', 'soft_max_raw'))]
        if blocked:
            return '%s 已设置原始计数限位；本次机械零未写入，可用 z 设会话零' % (
                '、'.join('ID%d' % node for node in blocked))
    return ''


class TsOwner:
    def __init__(self, factory, config, readonly=False, capacity=16, refresh_period=.1, discover=None, saved=None):
        self.factory, self.config, self.readonly = factory, deepcopy(config), readonly
        # The UI may edit member settings while the scan runs. This owner only
        # uses the durable settings that were loaded at session startup.
        self.saved = deepcopy(saved or {})
        self.auto_unobserved = frozenset()
        self.discover = discover
        self.discovery = None
        self.no_backend = False
        self.active_nodes = frozenset(n['node_id'] for n in config['nodes']) if discover is None else frozenset()
        self.capacity, self.refresh_period = capacity, refresh_period
        self.cv = threading.Condition()
        self.queue = deque()
        self.brake_pending = {}
        self.ready = Future()
        self.generation = 0
        self.stop_nodes = set()
        self.stop_inflight = False
        self.stop_waiters = []
        self.close_future = None
        self.started = False
        self.closed = False
        self.failed = ''
        self.snapshot_cache = {'nodes': [], 'configuration_only': True}
        self.zero_diagnostic = None
        self.events = deque(maxlen=64)
        self.active = None
        self.batch = frozenset()
        self.batch_hold = set()
        self.batch_stopping = False
        self.batch_fault = False
        self.batch_fault_reported = False
        self.batch_observed = False
        self.batch_feedback_nodes = frozenset()
        self.stopping = set()
        self.motion_reserved = False
        self.motion_inflight = False
        self.thread = None
        self.backend = None
        self.peer_last_node = 0
        self.peer_fields = {}
        self.peer_errors = {}
        self.peer_blocked = set()
        self.peer_extension_missing = False

    def start(self):
        with self.cv:
            if self.started:
                return
            self.started = True
            self.thread = threading.Thread(target=self._run, name='ts5009-owner', daemon=True)
            self.thread.start()

    def published(self):
        with self.cv:
            snapshot = deepcopy(self.snapshot_cache)
            if self.discovery is not None:
                snapshot['discovery'] = deepcopy(self.discovery)
            snapshot['owner_group_feedback_nodes'] = sorted(self.batch_feedback_nodes)
            snapshot['owner_peer_feedback_errors'] = dict(self.peer_errors)
            snapshot['owner_peer_blocked_nodes'] = sorted(self.peer_blocked)
            if self.zero_diagnostic is not None:
                snapshot['owner_zero_diagnostic'] = deepcopy(self.zero_diagnostic)
            return snapshot, self.failed, list(self.events)

    def _event(self, text):
        with self.cv:
            self.events.append(text)

    def _publish(self):
        value = self.backend.snapshot()
        with self.cv:
            self.snapshot_cache = deepcopy(value)
        return value

    def submit(self, kind, nodes, *args):
        future = Future()
        nodes = tuple(nodes)
        brake_toggle = kind == 'action' and args and args[0] == BRAKE_TOGGLE
        with self.cv:
            if self.closed or self.close_future is not None or self.failed:
                future.set_exception(SubmissionRefused('TS5009 会话已关闭或因先前失败锁止；本次未提交，不自动重试'))
            elif self.snapshot_cache.get('peer_control_locked') and kind != 'validate':
                future.set_exception(SubmissionRefused('TS5009 旁台通信超时，新控制已锁止；在途反馈与停止继续，请人工核对'))
            elif self.readonly:
                future.set_exception(RuntimeError('只读会话不接受控制'))
            elif self.active is not None or self.batch or self.stopping or self.motion_inflight:
                future.set_exception(SubmissionRefused('TS5009 已有运动或停止待确认；运动中拒绝新的操作，本次未提交，请待本轮结束后重试'))
            elif kind == 'action' and args and args[0] == RUN:
                future.set_exception(SubmissionRefused('TS5009 台架不提供手动使能；未提交'))
            elif self.discover is not None and (not self.ready.done() or
                    not set(nodes) <= self.active_nodes or not self.auto_unobserved.isdisjoint(nodes)):
                future.set_exception(SubmissionRefused('TS5009 仅已发现且已配置的节点允许控制；未提交'))
            elif brake_toggle and any(n in self.brake_pending for n in nodes):
                future.set_exception(SubmissionRefused('所选节点存在抱闸切换待回执；重复请求未提交'))
            elif len(self.queue) >= self.capacity:
                future.set_exception(RuntimeError('TS5009 操作队列已满，本次未提交'))
            elif kind == 'move' and (self.motion_reserved or self.stop_nodes or self.stop_inflight or self.stopping):
                future.set_exception(RuntimeError('TS5009 同型号已有运动或组操作'))
            elif kind == 'range' and (self.motion_reserved or self.stop_nodes or self.stop_inflight or self.stopping):
                future.set_exception(SubmissionRefused('运动或停止待确认，未修改软件范围'))
            elif not nodes:
                future.set_exception(ValueError('未选组成员'))
            elif (kind == 'action' and args and args[0] == SET_MECHANICAL_ZERO and
                    (args != (SET_MECHANICAL_ZERO, 0, 0, 1) or
                     any(type(value) is not int for value in args) or
                     any(type(node) is not int or not 1 <= node <= 32 for node in nodes) or
                     len(set(nodes)) != len(nodes))):
                future.set_exception(SubmissionRefused('组机械零须明确确认有效且不重复的成员；未提交'))
            else:
                if kind == 'move':
                    self.motion_reserved = True
                if brake_toggle:
                    for node in nodes:
                        self.brake_pending[node] = future
                    future.add_done_callback(lambda completed: self._forget_brake(nodes, completed))
                self.queue.append((future, kind, nodes, args, self.generation))
                self.cv.notify()
        return future

    def _forget_brake(self, nodes, future):
        with self.cv:
            for node in nodes:
                if self.brake_pending.get(node) is future:
                    del self.brake_pending[node]

    def _cancel(self):
        self.generation += 1
        while self.queue:
            future, *_ = self.queue.popleft()
            future.cancel()
        self.motion_reserved = self.active is not None or bool(self.batch) or self.motion_inflight

    def stop(self, nodes=None):
        future = Future()
        with self.cv:
            if self.closed or self.readonly:
                future.set_result([])
                return future
            self._cancel()
            targets = self.active_nodes if nodes is None else self.active_nodes.intersection(nodes)
            if self.active is not None:
                targets = targets | {self.active}
            if not targets and not self.batch:
                future.set_result([])
                return future
            self.stop_nodes.update(targets)
            self.stop_nodes.update(self.batch)
            if self.stop_waiters:
                # One queued batch shares one receipt; the actor may also own
                # one detached in-flight batch. STOP spam cannot grow a queue.
                future = self.stop_waiters[0]
            else:
                self.stop_waiters.append(future)
            self.cv.notify()
        return future

    def close(self):
        with self.cv:
            if self.close_future is None:
                self.close_future = Future()
                self._cancel()
                if not self.started:
                    self.closed = True
                    self.close_future.set_result((0, {'exit': {'offline': True}}))
                self.cv.notify()
            return self.close_future

    @staticmethod
    def _unhealthy(row):
        return bool(row.get('isolated') or row.get('brake_tainted') or
                    row.get('last_error') or row.get('abort_reason') or
                    row.get('device_fault') or row.get('error_state'))

    @staticmethod
    def _held(row):
        return (row.get('motion_active') is False and row.get('automatic_brake_pending') is False and
                row.get('automatic_brake_confirmed') is True and row.get('brake') == '刹住')

    def _batch_pollable(self, row):
        # Early-held members still need fresh feedback during healthy motion.
        # After a fault, the native session admits only healthy pending peers.
        return (row.get('managed_group_member') is True and
                (not self.batch_fault or row.get('automatic_brake_pending') is True) and
                not (row.get('isolated') or row.get('brake_tainted')))

    def _observe_batch(self, snapshot, rows):
        if not self.batch:
            return
        mask = snapshot.get('managed_group_mask')
        if type(mask) is int and mask == sum(1 << (node - 1) for node in self.batch):
            self.batch_observed = True
        held = {node for node in self.batch if self._held(rows.get(node, {}))}
        faults = {node for node in self.batch if node not in rows or self._unhealthy(rows[node])}
        if (faults or snapshot.get('control_quarantined') or type(mask) is not int) and not self.batch_fault:
            self.batch_fault = True
            self.failed = 'TS5009 组运动故障；等待组内联停及各台抱闸确认'
            self._event(self.failed + ('；故障节点 '+','.join(map(str, sorted(faults))) if faults else ''))
            with self.cv:
                self._cancel()
        for node in sorted(held - self.batch_hold):
            self._event('TS5009 ID%d 已确认停稳并抱闸；等待本组终态' % node)
        self.batch_hold = held
        if self.batch_fault and not self.batch_fault_reported and not any(
                self._batch_pollable(rows.get(node, {})) for node in self.batch):
            uncertain = self.batch - held
            if uncertain and mask != 0:
                self._event('TS5009 故障联停：节点 %s 的停稳或抱闸未确认；已锁止' %
                            ','.join(map(str, sorted(uncertain))))
            elif mask != 0:
                self._event('TS5009 故障联停；各台均已停稳并抱闸，保留故障锁止')
            self.batch_fault_reported = True
        if type(mask) is int and mask == 0:
            members = ','.join(map(str, sorted(self.batch)))
            if held != self.batch or not self.batch_observed:
                self.failed = 'TS5009 组终态未确认；请核对各台，已锁止'
                self._event(self.failed + '；节点 '+members)
            else:
                state = '故障联停' if self.batch_fault else '联停完成' if self.batch_stopping else '组运动结束'
                self._event('TS5009 %s；节点 %s 均已停稳并抱闸' % (state, members))
            with self.cv:
                self.batch = frozenset()
                self.motion_reserved = False

    def _observe_motion(self, snapshot):
        with self.cv:
            stopping = set(self.stopping)
        monitored = stopping | ({self.active} if self.active is not None else set())
        rows = {r['node_id']: r for r in snapshot.get('nodes', [])}
        self._observe_batch(snapshot, rows)
        for node in sorted(monitored):
            row = rows.get(node)
            stopped = node in stopping
            held = row and self._held(row)
            # The native timeout terminal preserves the error but sets these
            # observation flags only after a fresh, verified brake readback.
            if (held and row.get('last_error') == 2004 and row.get('abort_reason') == 1
                    and not (row.get('isolated') or row.get('brake_tainted') or row.get('device_fault') or row.get('error_state'))):
                with self.cv:
                    self.failed = 'TS5009 到位超时；已确认停稳并抱闸'
                    self.stopping.discard(node)
                    if self.active == node:
                        self.active = None
                    self._cancel()
                self._event('TS5009 ID%d 到位超时，未到位；已确认停稳并抱闸' % node)
                return
            if (not row or self._unhealthy(row) or snapshot.get('control_quarantined') or
                    (row.get('motion_active') is False and row.get('automatic_brake_pending') is not True
                     and (row.get('automatic_brake_confirmed') is not True or row.get('brake') != '刹住'))):
                with self.cv:
                    self.failed = 'TS5009 原生反馈故障或停止/抱闸未确认'
                    self._cancel()
                self._event('TS5009 ID%d 停止/抱闸未确认；已锁止，不重试' % node)
                return
            if held:
                with self.cv:
                    self.stopping.discard(node)
                    if self.active == node:
                        self.active = None
                    if not self.batch and not self.stopping and self.active is None:
                        self.motion_reserved = False
                self._event('TS5009 ID%d %s；已确认停稳并抱闸' %
                            (node, '停止完成' if stopped else '运动已结束'))

    def _refresh(self):
        # Ordinary refresh remains exclusive to the managed members. Only the
        # additive native peer accessor may sample an uninvolved sibling.
        batch = self.batch
        monitored = bool(batch) or self.active is not None or bool(self.stopping)
        nodes = (sorted(batch) if batch else [self.active] if self.active is not None else sorted(self.stopping)
                 if self.stopping else [r['node_id'] for r in self.config['nodes']])
        if not monitored:
            mask = self.snapshot_cache.get('peer_timeout_node_mask', 0)
            nodes = [node for node in nodes if node not in self.peer_blocked and
                     not (type(mask) is int and mask & (1 << (node - 1)))]
        for node in nodes:
            with self.cv:
                if ((self.failed and not batch) or self.close_future is not None or self.stop_nodes or
                        (batch and not self.batch)):
                    return
                if batch:
                    row = next((r for r in self.snapshot_cache.get('nodes', []) if r['node_id'] == node), {})
                    if not self._batch_pollable(row):
                        continue
            try:
                self.backend.refresh(node, not monitored)
            except Exception as error:
                snapshot = self._publish()
                if not batch:
                    raise
                if not self.batch_fault:
                    self.batch_fault = True
                    self.failed = 'TS5009 组成员 ID%d 采集失败；等待组内联停回执：%s' % (node, error)
                    self._event(self.failed)
                    with self.cv:
                        self._cancel()
            else:
                snapshot = self._publish()
                if not monitored and node in self.peer_errors:
                    row = next((r for r in snapshot.get('nodes', []) if r['node_id'] == node), {})
                    if row and not self._unhealthy(row):
                        with self.cv:
                            self.peer_errors.pop(node, None)
            self._observe_motion(snapshot)
            if snapshot.get('control_quarantined') and not self.failed:
                raise RuntimeError('TS5009 原生会话已锁止')
        if monitored:
            self._refuse_managed_queue()
            self._refresh_peer()
        if not monitored and self.auto_unobserved:
            with self.cv:
                if not self.failed and self.close_future is None and not self.stop_nodes:
                    self.discovery['auto_activated'] = sorted(self.auto_unobserved)
                    self.discovery['unconfigured_responders'] = [
                        node for node in self.discovery['unconfigured_responders']
                        if node not in self.auto_unobserved]
                    self.auto_unobserved = frozenset()

    def _peer_candidates(self):
        protected = self.batch | self.stopping | ({self.active} if self.active is not None else set())
        return sorted(row['node_id'] for row in self.snapshot_cache.get('nodes', [])
                      if row['node_id'] in self.active_nodes and row['node_id'] not in protected
                      and row['node_id'] not in self.peer_blocked
                      and not (row.get('isolated') or row.get('brake_tainted') or
                               row.get('last_error') or row.get('abort_reason') or
                               row.get('mechanical_zero_pending') or row.get('mechanical_zero_attempted')))

    def _refuse_managed_queue(self):
        # Work admitted before a motion became active must also finish without
        # waiting for a gap in safety IO. Refusal is bounded by queue capacity
        # and never calls native validation, maintenance or control APIs.
        with self.cv:
            if (self.failed or self.stop_nodes or self.stop_inflight or self.close_future is not None or
                    not (self.active is not None or self.batch or self.stopping or self.motion_inflight)):
                return
            pending = tuple(self.queue)
            self.queue.clear()
        for future, *_ in pending:
            if future.set_running_or_notify_cancel():
                future.set_exception(SubmissionRefused('TS5009 已有运动或停止待确认；运动中拒绝新的操作，本次未提交，请待本轮结束后重试'))

    def _refresh_peer(self):
        # One transaction per slice, after every managed safety cycle. Never
        # fall back to Refresh: that API has different safety/ownership rules.
        with self.cv:
            if (self.failed or self.batch_fault or self.batch_stopping or self.stopping or
                    self.stop_nodes or self.stop_inflight or self.close_future is not None or
                    self.brake_pending or self.queue or self.snapshot_cache.get('control_quarantined') or
                    (not self.batch and self.active is None) or self.peer_extension_missing):
                return
            candidates = self._peer_candidates()
            if not candidates:
                return
            node = next((node for node in candidates if node > self.peer_last_node), candidates[0])
            field = self.peer_fields.get(node, 0)
            self.peer_last_node = node
            before = next((row for row in self.snapshot_cache.get('nodes', [])
                           if row['node_id'] == node), {})
            previous_status_us = before.get('samples', {}).get('0x9A', {}).get('received_mono_us')
        sample = getattr(self.backend, 'refresh_peer_sample', None)
        if sample is None:
            self.peer_extension_missing = True
            self._event('TS5009 原生库缺少旁台采集扩展；旁台显示保留实际时间及过期状态')
            return
        peer_error = None
        try:
            sample(node, field)
        except MaintenanceUnavailable as error:
            self.peer_extension_missing = True
            self._event(str(error))
        except Exception as error:
            peer_error = error
        else:
            with self.cv:
                self.peer_fields[node] = (field + 1) % 4
                self.peer_errors.pop(node, None)
        snapshot = self._publish()
        if peer_error is not None:
            # A disconnected idle peer must not kill the managed owner. The
            # native accessor isolates that node and retains its real samples;
            # any session quarantine is still handled below, without retries.
            # Busy is native's zero-TX budget refusal, not a failed sample.
            # Leave this field due so repeated refusals cannot skip it forever.
            if not (isinstance(peer_error, BenchError) and peer_error.code == 2002):
                row = next((row for row in snapshot.get('nodes', []) if row['node_id'] == node), {})
                status = row.get('samples', {}).get('0x9A', {})
                received = status.get('received_mono_us')
                # Native reports a lone idle 9A device fault without isolation.
                # Positively identify that new observation; a cached fault must
                # never turn a generic IO exception into an observable fault.
                observable_fault = (isinstance(peer_error, BenchError) and peer_error.code == 2003 and field == 0 and
                    not snapshot.get('control_quarantined') and row.get('device_fault') is True and
                    type(row.get('error_state')) is int and row['error_state'] != 0 and
                    row.get('last_error') == 2003 and status.get('valid') is True and
                    type(received) is int and type(previous_status_us) is int and received > previous_status_us and
                    not any(row.get(key) for key in ('isolated', 'brake_tainted', 'abort_reason',
                        'motion_active', 'automatic_brake_pending', 'managed_group_member')))
                message = str(peer_error)
                if self.peer_errors.get(node) != message:
                    self._event(('TS5009 ID%d 已观察到旁台设备故障；运动结束后可继续采集及手动清错：%s'
                                 if observable_fault else 'TS5009 ID%d 旁台采集未完成：%s') % (node, message))
                with self.cv:
                    self.peer_errors[node] = message
                    if not observable_fault:
                        self.peer_blocked.add(node)
        self._observe_motion(snapshot)
        if snapshot.get('control_quarantined') and not self.failed:
            raise RuntimeError('TS5009 原生会话已锁止')

    def _peer_period(self, peers):
        # Four fields per peer, with 10% scheduling headroom. Keep the original
        # cadence whenever it suffices (e.g. two peers with the default 1s age).
        # The attainable revisit interval is 4*N*max(period, measured IO cost):
        # slow IO can still expire samples; native admission refuses optional
        # work that would delay safety, and actual timestamps remain decisive.
        ages = [row.get('max_preflight_age_ms', 1000) for row in self.config['nodes']
                if row['node_id'] in peers]
        ages = [age for age in ages if type(age) in (int, float) and math.isfinite(age) and age > 0]
        return min(self.refresh_period, min(ages, default=1000) / (4400 * len(peers)))

    def _stop_batch(self, nodes):
        if self.readonly:
            return []
        # A local TS STOP also covers the active managed member(s) if the
        # operator has moved the cursor. The queue was canceled at submission.
        if self.active is not None:
            nodes = sorted(set(nodes) | {self.active})
        results = []
        if self.batch:
            batch = self.batch
            target = sorted(batch | set(nodes))
            previous = self.snapshot_cache.get('last_action') or {}
            self.batch_stopping = True
            try:
                self.backend.stop_linear_group(target)
                results.extend((node, None) for node in target)
                with self.cv:
                    self.stopping.update(set(target) - batch)
            except Exception as error:
                self.failed = 'TS5009 组内联停回执异常：'+str(error)
                self.batch_fault = True
                sent = {}
                try:
                    sent = self._group_receipt(target, error, self._publish(), previous, 'linear_group_stop') or {}
                except Exception:
                    pass
                with self.cv:
                    self._cancel()
                    self.stopping.update(node for node in set(target)-batch if sent.get(node) is True)
                results.extend((node, None if sent.get(node) is True else str(error)) for node in target)
            nodes = []
        for node in nodes:
            try:
                if self.backend is None:
                    raise RuntimeError('原生会话未创建；停止状态未知')
                self.backend.stop_linear(node)
                with self.cv:
                    self.stopping.add(node)
                results.append((node, None))
            except Exception as error:
                with self.cv:
                    self.failed = str(error)
                    self._cancel()
                results.append((node, str(error)))
        for node, error in results:
            if error:
                self._event('TS5009 ID%d 停止未确认：%s' % (node, error))
            else:
                self._event('TS5009 ID%d 停止请求已发送；等待停稳和抱闸确认' % node)
        return results

    @staticmethod
    def _known_rejection(error, snapshot):
        return (isinstance(error, BenchError) and error.code == COMMAND_REJECTED and
                snapshot.get('control_quarantined') is False)

    @staticmethod
    def _group_receipt(nodes, error, snapshot, previous, action):
        receipt = snapshot.get('last_action') or {}
        seq = receipt.get('action_seq')
        old_seq = previous.get('action_seq', 0)
        mask = sum(1 << (node - 1) for node in nodes)
        if (not isinstance(error, BenchError) or type(seq) is not int or type(old_seq) is not int or
                seq <= old_seq or receipt.get('action') != action or receipt.get('error') != error.code or
                receipt.get('node_mask') != mask):
            return None
        sent = {entry['node_id']: entry.get('sent') for entry in receipt.get('members', [])}
        return sent if set(sent) == set(nodes) and all(type(v) is bool for v in sent.values()) else None

    def _group_rejected(self, nodes, error, snapshot, previous):
        sent = self._group_receipt(nodes, error, snapshot, previous, 'linear_group_motion')
        return (isinstance(error, BenchError) and error.code in (1001, COMMAND_REJECTED) and
                snapshot.get('control_quarantined') is False and snapshot.get('managed_group_mask') == 0 and
                sent is not None and not any(sent.values()))

    def _move_rejection(self, node, error, snapshot):
        if not self._known_rejection(error, snapshot):
            return None
        row = next((row for row in snapshot.get('nodes', []) if row['node_id'] == node), {})
        if row.get('automatic_brake_pending') is True:
            with self.cv:
                self.stopping.add(node)
            return '位置请求被拒绝；原生已发送停止，等待停稳和抱闸确认：'+str(error)
        return '位置请求被拒绝：'+str(error)

    def _maintenance(self, node, args):
        action = args[0]
        if action == SET_MECHANICAL_ZERO:
            with self.cv:
                self.zero_diagnostic = None
        previous = self.snapshot_cache.get('last_action') or {}
        prefix = 'ID%d ' % node
        error = None
        try:
            self.backend.action(node, *args)
        except MaintenanceUnavailable:
            raise
        except Exception as exc:
            error = exc
        snapshot = self._publish()
        receipt = snapshot.get('last_action') or {}
        seq = receipt.get('action_seq')
        old_seq = previous.get('action_seq', 0)
        code = 0 if error is None else getattr(error, 'code', None)
        if (type(seq) is not int or seq <= old_seq or receipt.get('node_id') != node or
                receipt.get('action') != action or code is None or receipt.get('error') != code):
            raise MaintenanceFailure(prefix+'无本次原生回执，结果未知；已锁止，不重试', True) from error

        if action == SET_MECHANICAL_ZERO and receipt.get('write_attempted') and (not receipt.get('reply_confirmed') or receipt.get('reply_layout') in ('field_variant', 'bus_identical')):
            with self.cv:
                self.zero_diagnostic = deepcopy({'receipt': receipt, 'tx_audit': snapshot.get('tx_audit', {})})
        quarantined = snapshot.get('control_quarantined') is not False
        if quarantined or error is not None:
            if (action == SET_MECHANICAL_ZERO and receipt.get('write_attempted') and
                    not receipt.get('reply_confirmed')):
                text = '机械零写入结果未知；保持停止，禁止重试'
                quarantined = True
            elif (action == CLEAR_FAULT and receipt.get('reply_confirmed') and
                  isinstance(receipt.get('fault_readback_error'), int) and
                  receipt['fault_readback_error'] != 0):
                text = '清错后新读 0x9A 仍报故障 0x%02X；未自动使能' % receipt['fault_readback_error']
            elif not receipt.get('write_attempted') and not quarantined and self._known_rejection(error, snapshot):
                text = '维护前置条件未满足；本次未写入'
            else:
                text = '维护结果未知；禁止重试'
                quarantined = True
            if quarantined:
                text += '；已锁止'
            if error is not None:
                text += '：'+str(error)
            raise MaintenanceFailure(prefix+text, quarantined) from error

        if action == CLEAR_FAULT and receipt.get('readback_confirmed'):
            text = '清错后新读 0x9A 无故障' if receipt.get('sent') else '新读 0x9A 已无故障；未发送清错'
            text += '；未自动使能'
        elif (action == SET_MECHANICAL_ZERO and all(receipt.get(f) is True for f in
              ('write_attempted', 'sent', 'reply_confirmed', 'pending_repower')) and
              (zero_text := _zero_reply_text(receipt)) is not None):
            text = '机械零' + zero_text
            if receipt.get('reply_layout') != 'field_variant':
                text = text.replace('待重新上电核实', '人工重新上电后核实')
        elif action == SET_SESSION_ZERO and receipt.get('observation_confirmed') and not receipt.get('sent'):
            text = '会话零已设置；仅本次会话有效'
        else:
            raise MaintenanceFailure(prefix+'原生维护回执缺少确认，结果未知；已锁止，不重试', True)
        self._event('TS5009 '+prefix+text)

    def _group_mechanical_zero(self, nodes, confirmation):
        with self.cv:
            self.zero_diagnostic = None
        previous = self.snapshot_cache.get('last_action') or {}
        unknown = '组机械零节点 %s 无有效本次回执，结果未知；已锁止，不重试' % ','.join(map(str, nodes))
        error = None
        try:
            self.backend.set_group_mechanical_zero(nodes, confirmation)
        except MaintenanceUnavailable:
            raise
        except Exception as exc:
            error = exc
        try:
            snapshot = self._publish()
        except Exception as exc:
            raise MaintenanceFailure(unknown, True) from exc
        receipt = snapshot.get('last_action') or {}
        seq, old_seq = receipt.get('action_seq'), previous.get('action_seq', 0)
        code = 0 if error is None else getattr(error, 'code', None)
        mask = sum(1 << (node - 1) for node in nodes)
        members = receipt.get('members')
        flags = ('write_attempted', 'sent', 'reply_confirmed', 'pending_repower')
        if not (type(seq) is int and type(old_seq) is int and seq > old_seq and
                receipt.get('action') == 'group_mechanical_zero' and code is not None and
                receipt.get('error') == code and receipt.get('node_mask') == mask and
                isinstance(members, list) and len(members) == len(nodes) and
                all(isinstance(entry, dict) and type(entry.get('node_id')) is int and
                    type(entry.get('error')) is int and all(type(entry.get(f)) is bool for f in flags)
                    for entry in members) and {entry['node_id'] for entry in members} == set(nodes)):
            raise MaintenanceFailure(unknown, True) from error
        if any(entry['write_attempted'] and (not entry['reply_confirmed'] or entry.get('reply_layout') in ('field_variant', 'bus_identical')) for entry in members):
            with self.cv:
                self.zero_diagnostic = deepcopy({'receipt': receipt, 'tx_audit': snapshot.get('tx_audit', {})})
        by_id = {entry['node_id']: entry for entry in members}
        states = []
        confirmed = 0
        attempted = False
        for node in nodes:
            entry = by_id[node]
            if (entry['write_attempted'] and entry['sent'] and entry['reply_confirmed'] and
                    entry['pending_repower'] and entry['error'] == 0 and
                    (zero_text := _zero_reply_text(entry)) is not None):
                state = zero_text
                confirmed += 1
                attempted = True
            elif any(entry[f] for f in flags):
                state = '写入结果未知'
                attempted = True
            else:
                state = '未尝试写入'
            states.append('ID%d %s' % (node, state))
        prefix = '组机械零：'+'；'.join(states)
        quarantined = snapshot.get('control_quarantined') is not False
        if code == 0 and confirmed == len(nodes) and not quarantined:
            return prefix
        failed_node = receipt.get('failed_node')
        source = 'ID%d ' % failed_node if type(failed_node) is int and failed_node in by_id else ''
        phase = receipt.get('phase')
        reason = {
            'range': '原生版本拒绝了范围或原始计数限位；可用 z 设会话零',
            'eligibility': '节点或会话状态不允许机械零',
            'stability': '未确认停稳和抱闸',
            'freshness': '停稳和抱闸反馈已超时',
            'write': '本次写入未确认',
        }.get(phase, '前置检查未通过')
        if code != 0:
            prefix += '；'+source+reason
        if code != 0 and not attempted and not quarantined:
            raise MaintenanceFailure(prefix+'，本次未写入：'+str(error)) from error
        # Once a ROM write is attempted, an incomplete group is never replayed.
        prefix += '；已锁止，保持停止，不重试'
        raise MaintenanceFailure(prefix + ('：'+str(error) if error else ''), True) from error

    def _toggle_brake(self, node, args):
        previous = self.snapshot_cache.get('last_action') or {}
        error = None
        try:
            self.backend.action(node, *args)
        except MaintenanceUnavailable:
            raise
        except Exception as exc:
            error = exc
        prefix = 'ID%d 抱闸切换' % node
        unknown = prefix + '结果未知；已锁止，不重试'
        try:
            snapshot = self._publish()
        except Exception as exc:
            raise MaintenanceFailure(unknown, True) from exc
        receipt = snapshot.get('last_action') or {}
        seq = receipt.get('action_seq')
        old_seq = previous.get('action_seq', 0)
        code = 0 if error is None else getattr(error, 'code', None)
        if (type(seq) is int and type(old_seq) is int and seq > old_seq and receipt.get('node_id') == node and
                receipt.get('action') == BRAKE_TOGGLE and code is not None and receipt.get('error') == code and
                snapshot.get('control_quarantined') is False):
            if error is None and receipt.get('observation_confirmed') is True and receipt.get('brake') in ('刹住', '释放'):
                return prefix + '：已确认' + receipt['brake']
            if self._known_rejection(error, snapshot):
                raise MaintenanceFailure(prefix + '未准入：' + str(error)) from error
        raise MaintenanceFailure(unknown + ("：" + str(error) if error else ""), True) from error

    def _toggle_group_brake(self, nodes):
        before = self.snapshot_cache.get('last_action') or {}
        prefix = '组抱闸节点 %s' % ','.join(map(str, nodes))
        error = None
        try:
            self.backend.toggle_group_brake(nodes)
        except MaintenanceUnavailable:
            raise
        except Exception as exc:
            error = exc
        try:
            snapshot = self._publish()
        except Exception as exc:
            raise MaintenanceFailure(prefix+'结果未知；已锁止，不重试', True) from exc
        receipt = snapshot.get('last_action') or {}
        seq, old_seq = receipt.get('action_seq'), before.get('action_seq', 0)
        code = 0 if error is None else getattr(error, 'code', None)
        mask = sum(1 << (node - 1) for node in nodes)
        members = receipt.get('members')
        if (type(seq) is int and type(old_seq) is int and seq > old_seq and
                receipt.get('action') == 'group_brake_toggle' and code is not None and receipt.get('error') == code and
                receipt.get('node_mask') == mask and isinstance(members, list) and len(members) == len(nodes) and
                all(isinstance(entry, dict) and type(entry.get('node_id')) is int and
                    type(entry.get('sent')) is bool for entry in members) and
                {entry['node_id'] for entry in members} == set(nodes)):
            target = receipt.get('brake')
            if snapshot.get('control_quarantined') is False:
                if error is None and target in ('刹住', '释放') and all(
                        entry.get('observation_confirmed') is True and entry.get('brake') == target
                        for entry in members):
                    return prefix+'：各台已确认'+target
                if (isinstance(error, BenchError) and error.code in (1001, COMMAND_REJECTED) and
                        receipt.get('write_attempted') is not True and
                        not any(r['sent'] or r.get('write_attempted') is True for r in members)):
                    raise MaintenanceFailure(prefix+'未准入；本次未写入：'+str(error)) from error
            states = '；'.join('ID%d %s' % (entry['node_id'], entry['brake'])
                if entry.get('observation_confirmed') is True and entry.get('brake') in ('刹住', '释放')
                else 'ID%d 未确认' % entry['node_id'] for entry in members)
            prefix += '（'+states+'）'
        raise MaintenanceFailure(prefix+'结果未知；已锁止，不重试'+('：'+str(error) if error else ''), True) from error

    def _move(self, node, absolute, position_mm, speed_mm_s):
        with self.cv:
            self.motion_inflight = True
            self.motion_reserved = True
        try:
            self.backend.move_linear(node, absolute, position_mm, speed_mm_s)
        except BaseException:
            with self.cv:
                self.motion_inflight = False
            raise
        with self.cv:
            self.active = node
            self.motion_inflight = False
        self._publish()
        self._event('TS5009 ID%d 目标已提交；等待到位、停稳及抱闸确认' % node)

    def _start_batch(self, nodes):
        # Freeze the identity while still under the same lock as admission.
        self.batch = self.batch_feedback_nodes = frozenset(nodes)
        self.batch_hold = set()
        self.batch_stopping = self.batch_fault = self.batch_fault_reported = self.batch_observed = False

    def _move_group(self, nodes, args):
        try:
            self.backend.move_linear_group(nodes, *args)
        finally:
            with self.cv:
                self.motion_inflight = False
        snapshot = self._publish()
        if snapshot.get('managed_group_mask') != sum(1 << (node - 1) for node in nodes):
            raise RuntimeError('同组起动已受理，但原生组成员回读不一致')
        self.batch_observed = True
        self._event('TS5009 节点 %s 同组起动已提交；等待各台到位并抱闸' % ','.join(map(str, nodes)))

    def _ordinary(self, item):
        future, kind, nodes, args, generation = item
        brake_toggle = kind == 'action' and args and args[0] == BRAKE_TOGGLE
        maintenance = kind == 'action' and args and args[0] in MAINTENANCE_ACTIONS
        mechanical_zero = maintenance and args[0] == SET_MECHANICAL_ZERO
        group_mechanical_zero = mechanical_zero and len(nodes) > 1
        receipt_action = maintenance or brake_toggle
        result = None
        known_rejection = None
        attempted_motion = False
        attempted_control = False
        previous_receipt = self.snapshot_cache.get('last_action') or {}
        try:
            with self.cv:
                if generation != self.generation or self.failed:
                    future.cancel()
                    return
                if self.snapshot_cache.get('peer_control_locked') and kind != 'validate':
                    raise SubmissionRefused('TS5009 旁台通信超时，新控制已锁止；本次未提交，请人工核对')
                if self.active is not None or self.batch or self.stopping or self.motion_inflight:
                    raise SubmissionRefused('TS5009 已有运动或停止待确认；运动中拒绝新的操作，本次未提交，请待本轮结束后重试')
            if kind == 'move':
                if self.stopping:
                    raise SubmissionRefused('停止/抱闸确认待完成')
                # A real group must go through native's atomic admission;
                # single-node preflight is retained for the legacy path only.
                if len(nodes) > 1:
                    self.backend.require_group_motion()
                else:
                    self.backend.validate_linear_motion(nodes[0], *args)
                with self.cv:
                    if generation != self.generation or self.stop_nodes or self.close_future is not None:
                        future.cancel()
                        return
                    self.motion_inflight = True
                    if len(nodes) > 1:
                        self._start_batch(nodes)
                attempted_motion = True
                if len(nodes) > 1:
                    self._move_group(nodes, args)
                else:
                    self._move(nodes[0], *args)
            elif kind == 'validate':
                for node in nodes:
                    self.backend.validate_linear_motion(node, *args)
                with self.cv:
                    if generation != self.generation or self.stop_nodes or self.close_future is not None:
                        future.cancel()
                        return
            elif kind == 'range':
                with self.cv:
                    if generation != self.generation or self.stop_nodes or self.close_future is not None:
                        future.cancel()
                        return
                    if self.motion_reserved or self.stopping:
                        raise SubmissionRefused('运动或停止待确认，未修改软件范围')
                self.backend.set_range_mm(nodes, *args)
                try:
                    snapshot = self._publish()
                    rows = {row['node_id']: row for row in snapshot['nodes']}
                    result = {node: (rows[node]['range_requested_min_mm'],
                                     rows[node]['range_requested_max_mm']) for node in nodes}
                    if any(endpoints != args for endpoints in result.values()):
                        raise ValueError('回读端点不一致')
                except Exception as error:
                    raise RuntimeError('原生已接受，但软件范围回读未确认；未保存：'+str(error)) from error
            elif kind == 'action':
                if self.motion_reserved or self.stopping:
                    raise RuntimeError('运动中拒绝新的 TS5009 控制')
                if mechanical_zero:
                    issue = mechanical_zero_range_issue(
                        nodes, {row['node_id']: row for row in self.snapshot_cache.get('nodes', [])})
                    if issue:
                        raise SubmissionRefused(issue)
                if len(nodes) > 1 and (brake_toggle or group_mechanical_zero):
                    with self.cv:
                        if generation != self.generation or self.stop_nodes or self.close_future is not None:
                            future.cancel()
                            return
                    attempted_control = True
                    if group_mechanical_zero:
                        result = self._group_mechanical_zero(nodes, args[-1])
                        self._event('TS5009 '+result)
                    else:
                        result = self._toggle_group_brake(nodes)
                for node in (() if len(nodes) > 1 and (brake_toggle or group_mechanical_zero) else nodes):
                    with self.cv:
                        if generation != self.generation or self.stop_nodes or self.close_future is not None:
                            future.cancel()
                            return
                    attempted_control = True
                    if brake_toggle:
                        result = self._toggle_brake(node, args)
                    elif maintenance:
                        self._maintenance(node, args)
                    else:
                        self.backend.action(node, *args)
                if not receipt_action:
                    self._publish()
            else:
                raise ValueError('未知 TS5009 操作')
            future.set_result(result)
        except Exception as error:
            lock = attempted_motion or attempted_control
            if attempted_control and receipt_action:
                lock = (not isinstance(error, (MaintenanceUnavailable, MaintenanceFailure)) or
                        isinstance(error, MaintenanceFailure) and error.quarantine)
            elif lock:
                try:
                    snapshot = self._publish()
                    if attempted_motion:
                        if len(nodes) == 1:
                            known_rejection = self._move_rejection(nodes[0], error, snapshot)
                        elif self._group_rejected(nodes, error, snapshot, previous_receipt):
                            known_rejection = '同组起动未准入：'+str(error)
                            with self.cv:
                                self.batch = self.batch_feedback_nodes = frozenset()
                        lock = known_rejection is None
                    else:
                        lock = not self._known_rejection(error, snapshot)
                except Exception:
                    pass
            if kind in ('move', 'action'):
                with self.cv:
                    if lock:
                        self.failed = str(error)
                        self._cancel()
                    elif kind == 'move':
                        self.motion_reserved = (self.active is not None or bool(self.batch) or
                                                bool(self.stopping) or self.motion_inflight)
            if attempted_motion and len(nodes) > 1 and not known_rejection:
                self.batch_fault = True
                self._event('TS5009 同组起动未完整确认；核对组内联停和各台反馈，不重试')
                self._observe_batch(self.snapshot_cache, {row['node_id']: row for row in self.snapshot_cache['nodes']})
            if kind in ('move', 'validate') and not attempted_motion:
                error = SubmissionRefused('输入未通过检查，未提交动作：'+str(error))
            elif known_rejection:
                error = SubmissionRefused(known_rejection)
            if kind == 'range':
                pass  # The UI reports and logs the range receipt once.
            elif receipt_action or isinstance(error, SubmissionRefused):
                self._event('TS5009 %s' % error)
            else:
                self._event('TS5009 操作失败或结果未知，不重试：%s' % error)
            future.set_exception(error)

    def _discover(self):
        interface = self.config.get('interface', 'can1')
        try:
            if interface != 'can1' or self.config.get('bus', 'can-2') != 'can-2':
                raise ValueError('只允许 can-2（can1）')
            replies = self.discover(interface)
            found_ids = set(replies)
            if any(type(node) is not int or not 1 <= node <= 32 for node in found_ids):
                raise ValueError('扫描返回无效节点')
            configured = {row['node_id'] for row in self.config['nodes']}
            rows, pending = plan_ts_onboarding(self.config, replies, self.saved)
            active = {row['node_id'] for row in rows}
        except Exception as error:
            with self.cv:
                self.discovery = {'status': 'failed', 'interface': interface, 'error': str(error)}
                self.no_backend = True
            raise RuntimeError('TS5009 %s 自动发现失败：%s' % (interface, error)) from error
        explicit = configured & active
        with self.cv:
            self.discovery = {'status': 'complete', 'interface': interface,
                              'responding_nodes': sorted(found_ids), 'configured_responders': sorted(explicit),
                              'unconfigured_responders': sorted(found_ids - explicit),
                              'absent_configured': sorted(configured - found_ids),
                              'auto_pending': pending, 'auto_activated': []}
            self.active_nodes = frozenset(active)
            self.auto_unobserved = frozenset(active - configured)
            self.config = dict(self.config, nodes=rows)
            closing = self.close_future is not None
            self.no_backend = not active or closing
        def ids(nodes):
            return ','.join(map(str, nodes)) or '无'
        self._event('TS5009 %s 发现：已配置响应 %s；待采集登记 %s；仅发现/未配置 %s；配置未响应 %s' %
                    (interface, ids(sorted(explicit)), ids(sorted(active - configured)),
                     ids(sorted(pending)), ids(self.discovery['absent_configured'])))
        if not active:
            self._event('TS5009 没有可接入的响应节点；未创建原生会话')

    def _run(self):
        try:
            # The interactive factory checks the linear extension before create.
            if self.discover is not None:
                self._discover()
                if self.no_backend:
                    self.ready.set_result(None)
                    with self.cv:
                        self.cv.wait_for(lambda: self.close_future is not None)
                    return
                self.backend = self.factory(self.config)
            else:
                self.backend = self.factory()
            try:
                self._publish()
                self._refresh()
                self.ready.set_result(None)
            except Exception as error:
                with self.cv:
                    self.failed = str(error)
                    self._cancel()
                self.ready.set_exception(error)
                self._event('TS5009 初始采集失败，已锁止；停止/退出仍可用：%s' % error)
            next_refresh = time.monotonic()+self.refresh_period
            while True:
                with self.cv:
                    closing = self.close_future
                    stop_nodes = sorted(self.stop_nodes)
                    self.stop_nodes.clear()
                    waiters, self.stop_waiters = self.stop_waiters, []
                    item = None
                    self.stop_inflight = bool(stop_nodes) and not closing
                    batch_polling = self.batch and any(self._batch_pollable(row) for row in self.snapshot_cache['nodes']
                                                        if row['node_id'] in self.batch)
                    safety_refresh_due = ((batch_polling or (not self.failed and (self.active is not None or self.stopping)))
                                          and time.monotonic() >= next_refresh)
                    if not closing and not stop_nodes and self.queue and not safety_refresh_due:
                        item = self.queue.popleft()
                if closing is not None:
                    for future in waiters:
                        future.cancel()
                    break
                if stop_nodes:
                    results = self._stop_batch(stop_nodes)
                    with self.cv:
                        self.stop_inflight = False
                    # A failed STOP never suppresses attempts on other nodes.
                    for future in waiters:
                        future.set_result(results)
                    try:
                        self._observe_motion(self._publish())
                    except Exception as error:
                        self._event('TS5009 停止后快照未知：%s' % error)
                elif item is not None:
                    self._ordinary(item)
                elif (batch_polling or (not self.failed and not self.batch)) and time.monotonic() >= next_refresh:
                    refresh_started = time.monotonic()
                    try:
                        self._refresh()
                    except Exception as error:
                        with self.cv:
                            self.failed = str(error)
                            self._cancel()
                        self._event('TS5009 采集失败，已锁止；停止/退出仍可用：%s' % error)
                    # Use a start-based deadline while peers need sampling;
                    # slow safety IO must not accumulate an extra UI delay.
                    peers = (not self.failed and not self.stopping and not self.batch_stopping and
                             (self.batch or self.active is not None) and not self.peer_extension_missing and
                             self._peer_candidates())
                    period = self._peer_period(peers) if peers else self.refresh_period
                    next_refresh = refresh_started+period if peers else time.monotonic()+period
                else:
                    with self.cv:
                        if not self.queue and not self.stop_nodes and self.close_future is None:
                            refreshable = batch_polling or (not self.failed and not self.batch)
                            remaining = next_refresh-time.monotonic()
                            if refreshable and remaining <= 0:
                                continue
                            self.cv.wait(min(.02, remaining) if refreshable else .02)
        except Exception as error:
            self.failed = str(error)
            if not self.ready.done():
                self.ready.set_exception(error)
            self._event('TS5009 owner 创建/运行失败：%s' % error)
            # Do not destroy a live native owner silently on a fault. Remain
            # available for the operator's mandatory Close/report sequence.
            with self.cv:
                self._cancel()
            while True:
                with self.cv:
                    if self.close_future is not None:
                        break
                    nodes = sorted(self.stop_nodes)
                    self.stop_nodes.clear()
                    waiters, self.stop_waiters = self.stop_waiters, []
                    if not nodes:
                        self.cv.wait(.02)
                results = self._stop_batch(nodes) if nodes else []
                for future in waiters:
                    future.set_result(results)
        finally:
            result, error = None, None
            if self.backend is not None:
                try:
                    result = self.backend.close()
                    if isinstance(result, tuple) and isinstance(result[1], dict):
                        with self.cv:
                            self.snapshot_cache = deepcopy(result[1])
                except Exception as exc:
                    error = exc
            elif self.no_backend:
                report, _, _ = self.published()
                report['exit'] = {'no_native_session': True, 'discovery': self.discovery}
                result = (int(bool(self.failed)), report)
            else:
                error = RuntimeError(self.failed or 'TS5009 未建立原生会话')
            with self.cv:
                self.closed = True
                self._cancel()
                for future in self.stop_waiters:
                    future.cancel()
                self.stop_waiters.clear()
                if self.close_future:
                    if error:
                        self.close_future.set_exception(error)
                    else:
                        self.close_future.set_result(result)
