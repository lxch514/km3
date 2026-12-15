"""One live working-set UI. AB retains its native discovery and group workflow."""
from collections import deque
import math
import time
from ts5009_bench.abi import BRAKE_TOGGLE, CLEAR_FAULT, SET_MECHANICAL_ZERO, SET_SESSION_ZERO
from .multi_app import MultiBenchApp, parse_range_endpoints
from .models import REGISTRY, identity
from .state import TS_GEOMETRY_FIELDS, validate_member
from .ts_fields import range_endpoint_text
from .ts_owner import SubmissionRefused, mechanical_zero_range_issue


TS_POSITION_SPEED_MM_S = 0.3  # Session default; native still enforces all limits.


class UnifiedBenchApp(MultiBenchApp):
    title = '统一电机台架'
    read_pages = ('help', 'history', 'parameters', 'diagnostics')

    def __init__(self, *args, models=(0, 1, 2), ts_config=None, ts_owner=None,
                 ts_member_state=None, view_clock=time.monotonic, **kwargs):
        super().__init__(*args, **kwargs)
        self.models = tuple(models)
        self.view_clock = view_clock
        self.ts_config, self.ts_owner = ts_config, ts_owner
        self.ts_snapshot = {'nodes': []}
        self.ts_rows = {}
        self.ts_discovery = None
        self.ts_control_nodes = set()
        self.ts_cursor = None
        self.ts_selected = set()
        self.ts_pending = []
        self._ts_events_seen = ()
        self.session_history = deque(maxlen=128)
        self._last_notice = ''
        self._notice_is_context = False
        self._read_return_view = 'main'
        self.ts_close = None
        self.ts_exit_report = None
        self.failure = False
        self.ts_edit = None
        self.ts_position_speeds = {}
        self.ts_speed_checks = {}
        self.ts_speed_restore = {}
        self.ts_speed_invalid = {}
        self.ts_range_checks = {}
        self.ts_range_prefilled = False
        self.ts_member_state = ts_member_state
        self.ts_settings_error = ''
        self.ts_settings_status = '仅本会话' if ts_member_state is None else '使用持久设置'
        self.ts_settings_finished = False
        self.ts_setup_writes = {}
        self.ts_setup_saved = {}
        self.input_screen = None
        self.ts_started = False
        self.ts_error = ''
        self.model = next((m for m in self.models if m in (0, 1)), 2)
        if ts_config and 2 in models:
            for row in ts_config['nodes']:
                node = row['node_id']
                self.ts_rows[node] = dict(row, configuration_only=True, samples={})
                if ts_member_state is not None and ts_owner and not getattr(ts_owner, 'readonly', False):
                    saved_speed = ts_member_state.member((2, node)).get('speed_mm_s')
                    if saved_speed is not None:
                        self.ts_speed_restore[node] = saved_speed
            self.ts_cursor = next(iter(self.ts_rows), None)
            self.ts_selected = set(self.ts_rows)
            self.ts_control_nodes = set(self.ts_rows)
        if not set(models) & {0, 1}:
            self.view = 'main'
            self.message = 'TS5009 等待会话；无 A/B USB 访问'

    def _say(self, text, event=None, **fields):
        super()._say(text, event, **fields)
        message = self.message
        self._last_notice = message
        self._notice_is_context = message.startswith((
            '当前电机：', '当前型号：', 'TS5009 输入对象已锁定；Enter', 'TS5009 等待会话',
        ))
        # Keep user-facing events only. The base class still owns the full
        # file log and receives structured fields unchanged.
        if (self._notice_is_context or not message.strip() or message.lstrip().startswith(('{', '[{'))):
            return
        if not self.session_history or self.session_history[-1][1] != message:
            self.session_history.append((time.strftime('%H:%M:%S'), message))

    def recent_result(self):
        alerts = (self.ts_error, self.native_error, self.settings_error, self.ts_settings_error, self.log_error)
        if (self.message in alerts or self.message.lstrip().startswith(('{', '[{')) or
                self.message == self._last_notice and self._notice_is_context):
            return next((message for _, message in reversed(self.session_history) if message not in alerts), '')
        return self.message

    def _read_page(self, name):
        if self.view not in self.read_pages:
            # Discovery may still be in progress when the operator reads help.
            self._read_return_view = self.view if self.view in ('startup', 'discovery', 'opening') else 'main'
        if self.backend and name in ('help', 'history'):
            self._invalidate(name)
        self.view = name
        self.page_scroll = 0

    def _leave_read_page(self):
        if self.exiting:
            self.view = 'exit'
        elif self.backend or not set(self.models) & {0, 1}:
            self.view = 'main'
        else:
            self.view = self._read_return_view
        self.page_scroll = 0

    @property
    def selected_key(self):
        return (2, self.ts_cursor) if self.model == 2 and self.ts_cursor is not None else None if self.model == 2 else super().selected_key

    def display_models(self):
        # Every discovered live B remains visible and reachable for STOP/disable
        # even when the requested AB filter was a-only; never weaken powered mask.
        return tuple(m for m in REGISTRY if m in self.models or m in (0,1) and self.working[m])

    def total_keys(self):
        return [(m, i) for m in self.display_models() for i in
                (sorted(self.ts_rows) if m == 2 else sorted(self.working[m]))]

    def _select(self, delta):
        if self.model in (0,1) and not self.backend and self.discovery_factory:
            return super()._select(delta)
        keys = self.total_keys()
        if keys:
            index = keys.index(self.selected_key) if self.selected_key in keys else 0
            model, node = keys[(index+delta) % len(keys)]
            self.model = model
            if model == 2:
                self.ts_cursor = node
            else:
                self.cursor[model] = node
        self._cancel_page('当前电机：'+identity(self.selected_key))

    def _ts_keys(self):
        if self.group_mode:
            return tuple(sorted(self.ts_selected & self.ts_control_nodes))
        return (self.ts_cursor,) if self.ts_cursor in self.ts_control_nodes else ()

    def ts_position_speed(self, node):
        if node in self.ts_speed_restore or node in self.ts_speed_invalid:
            return None
        return self.ts_position_speeds.get(node, TS_POSITION_SPEED_MM_S)

    def _ts_speed_issue(self, nodes, setting=False):
        if (self.ts_speed_restore.keys() & set(nodes) or
                any(kind == 's' and set(members) & set(nodes) for _, kind, members in self.ts_pending)):
            return 'TS5009 所选成员的位置速度正在校验，请稍候'
        invalid = self.ts_speed_invalid.keys() & set(nodes)
        if invalid and not setting:
            return 'TS5009 位置速度未通过校验（节点 %s）；请按 s 重设' % ','.join(map(str, sorted(invalid)))
        return ''

    def _restore_ts_speed(self):
        if (not self.ts_speed_restore or self.exiting or self.ts_close is not None or
                self.ts_error or self.ts_owner is None or
                getattr(self.ts_owner, 'discover', None) and not self.ts_owner.ready.done()) or any(
                kind == 'restore_s' for _, kind, _ in self.ts_pending):
            return
        # A single queued validation keeps even large saved configurations
        # within the owner queue budget and isolates a rejected node.
        node, speed = next(iter(self.ts_speed_restore.items()))
        future = self.ts_owner.submit('validate', (node,), 0, 0, speed)
        self.ts_speed_checks[future] = speed
        self._track(future, 'restore_s', (node,))

    def ts_brake_pending(self, node):
        return any(kind == 'b' and node in members for _, kind, members in self.ts_pending)

    def _track(self, future, kind, nodes=()):
        if not any(pending[0] is future for pending in self.ts_pending):
            self.ts_pending.append((future, kind, tuple(nodes)))
        return future

    def _start_ts_close(self):
        if self.ts_owner and self.ts_close is None:
            self.ts_close = self.ts_owner.close()

    def _request_stop(self, all_members):
        errors = []
        # TS first is nonblocking and cannot be suppressed by AB cache/ABI errors.
        if self.ts_owner and self.ts_close is None and (all_members or self.model == 2):
            try:
                self._track(self.ts_owner.stop(None if all_members else self._ts_keys()), 'stop')
            except Exception as error:
                errors.append('TS5009: '+str(error))
        if self.ts_edit is not None or self.model == 2 and self.view == 'edit':
            self.ts_edit = None
            self.editor = ''
            self.edit_kind = self.edit_key = None
            self.edit_keys = ()
            self.edit_feedback = None
            self.view = 'exit' if self.exiting else 'main'
        if all_members or self.model in (0, 1):
            selected_model = self.model
            if selected_model == 2:
                self.model = next((m for m in (0,1) if self.working[m]), 0)
            try:
                super()._request_stop(all_members)
            except Exception as error:
                errors.append('A/B: '+str(error))
                try:
                    self._native_failure(error)
                except Exception as diagnostic_error:
                    self.native_fault = True
                    self.native_error = 'A/B 停止结果未知，禁止新运动；诊断异常，请保留日志'
                    errors.append('A/B诊断：'+str(diagnostic_error))
            finally:
                self.model = selected_model
            if not set(self.models) & {0, 1}:
                self.view = 'exit' if self.exiting else 'main'
        else:
            self.view = 'exit' if self.exiting else 'main'
            self._say('TS5009 已请求停止；如有在途组则联停，仍需反馈确认')
        if errors:
            self.failure = True
            self._say('停止请求未全部确认；'+'；'.join(errors))

    def _finish_without_backend(self):
        self._start_ts_close()
        if self.ts_close is not None and not self.ts_close.done():
            self.message = 'A/B 已关闭；等待 TS5009 原生停止和抱闸核实报告'
            return
        self._consume_ts_close()
        if not self._finish_ts_settings():
            self.message = '通信已关闭；等待 TS5009 设置保存回执'
            return
        super()._finish_without_backend()

    def _consume_ts_close(self):
        if self.ts_close is None or not self.ts_close.done() or self.ts_exit_report is not None:
            return
        try:
            code, report = self.ts_close.result()
            self.ts_exit_report = report
            self.failure |= bool(code)
            if (report.get('exit') or {}).get('no_native_session'):
                self.exit_receipt += ' TS5009 未创建原生会话；'+self.ts_discovery_text()
            else:
                self.exit_receipt += ' TS5009 原生退出结果：%s；%s' % (code, report.get('exit', report))
            self._record('ts5009_close', result=code, report=report.get('exit', report))
        except Exception as error:
            self.failure = True
            self.ts_exit_report = {'error': str(error), 'physical_state': 'unknown'}
            self.exit_receipt += ' TS5009 退出失败，停止或抱闸结果未知：'+str(error)
            self._record('ts5009_close_failed', error=str(error))

    def _consume_ts_pending(self):
        for pending in self.ts_pending[:]:
            future, kind, nodes = pending
            if not future.done():
                continue
            self.ts_pending.remove(pending)
            speed = self.ts_speed_checks.pop(future, None)
            bounds = self.ts_range_checks.pop(future, None)
            if future.cancelled():
                if kind == 'restore_s':
                    # STOP cancels queued validation; keep the value guarded
                    # so it can be checked afterwards, unless exiting.
                    continue
                elif kind == 'stop':
                    self._say('TS5009 未准入停止请求已由退出接管；请核对原生退出报告')
                elif kind == 'b':
                    self._say('TS5009 节点 %s 已取消未准入抱闸切换' % ','.join(map(str, nodes)))
                elif kind == 'l':
                    self._say('TS5009 已取消未准入的软件范围修改')
                elif kind in ('v', 'm', 'z'):
                    self._say('TS5009 已取消未准入维护；如已有成员执行，请核对原生回执')
                else:
                    self._say('TS5009 未准入动作已取消')
                continue
            try:
                result = future.result()
                if kind == 'b':
                    self._say('TS5009 '+result)
                elif kind in ('s', 'restore_s'):
                    self.ts_position_speeds.update(dict.fromkeys(nodes, speed))
                    if kind == 'restore_s':
                        node = nodes[0]
                        self.ts_speed_restore.pop(node)
                        self._say('TS5009 ID%d 已恢复位置速度 %s mm/s' % (node, range_endpoint_text(speed)),
                                  'ts5009_speed_restored', nodes=nodes, speed_mm_s=speed)
                    else:
                        for node in nodes:
                            self.ts_speed_invalid.pop(node, None)
                        self._save_ts_settings('speed', nodes, dict(speed_mm_s=speed),
                                               '位置速度已设为 %s mm/s' % range_endpoint_text(speed))
                elif kind == 'l':
                    self._confirm_ts_range(nodes, bounds, result)
                elif kind == 'stop':
                    if any(error for _, error in result):
                        self.failure = True
                    if not result:
                        self._say('TS5009 停止：无可提交目标')
            except Exception as error:
                if kind == 'restore_s':
                    node = nodes[0]
                    self.ts_speed_restore.pop(node, None)
                    self.ts_speed_invalid[node] = str(error)
                    self._say('TS5009 ID%d 已保存速度未通过校验；请按 s 重设：%s' % (node, error),
                              'ts5009_speed_restore_rejected', nodes=nodes, speed_mm_s=speed)
                elif kind == 'l':
                    self._say('TS5009 '+str(error), 'ts5009_range_unconfirmed', nodes=nodes, bounds=bounds)
                elif isinstance(error, SubmissionRefused) or kind in ('b', 'v', 'm', 'z'):
                    self._say('TS5009 '+str(error))
                else:
                    self._say('TS5009 操作失败/结果未知，不重试：'+str(error))

    def _confirm_ts_range(self, nodes, bounds, result):
        if bounds is None or result != dict.fromkeys(nodes, bounds):
            raise ValueError('软件范围回读未确认；未保存')
        lo, hi = bounds
        self._save_ts_settings('range', nodes, dict(minimum=lo, maximum=hi), '物理软件范围已生效')

    def _save_ts_settings(self, kind, nodes, values, message):
        event = 'ts5009_%s_applied' % kind
        if self.ts_member_state is None:
            self._say('TS5009 '+message+'；仅本会话', event, nodes=nodes, **values)
            return
        state = self.ts_member_state
        try:
            state.update_many({(2, node): values for node in nodes})
        except Exception as error:
            self.ts_settings_error = 'TS5009 设置已在会话生效，未确认保存；可重提相同值：'+str(error)
            self.ts_settings_status = '未确认保存'
            self._say(self.ts_settings_error, 'ts5009_settings_save_failed')
            return
        if state.saved_revision == state.revision:
            self.ts_settings_error = ''
            self.ts_settings_status = '已保存'
            status = '已保存'
        else:
            self.ts_settings_status = '保存中'
            status = '正在保存'
        self._say('TS5009 '+message+'；'+status, event, nodes=nodes, revision=state.revision, **values)

    def ts_setup_available(self, row):
        return (row.get('configurable') is True and not self.exiting and self.ts_member_state is not None
                and self.ts_owner is not None and not getattr(self.ts_owner, 'readonly', False))

    def _begin_ts_setup(self):
        row = self.ts_rows.get(self.ts_cursor, {})
        if self.group_mode:
            self._say('TS5009 待设置参数仅限单台；请按 g 切回单台')
        elif row.get('configurable') is True and self.ts_member_state is None:
            self._say('TS5009 未启用持久设置；本台仍待设置')
        elif not self.ts_setup_available(row):
            self._say('TS5009 当前台不可使用 I 设置；请在 i 查看诊断')
        else:
            values = self.ts_setup_saved.get(self.ts_cursor, row)
            fields = [str(values[name]) if values.get(name) is not None else '' for name in TS_GEOMETRY_FIELDS]
            self.editor = ','.join(fields if any(fields[3:]) else fields[:4])
            self.ts_range_prefilled = False
            self.ts_edit = 'I', (self.ts_cursor,)
            self.view = 'edit'

    def _finish_ts_setup(self, node):
        if self.group_mode or not self.ts_setup_available(self.ts_rows.get(node, {})):
            raise ValueError('TS5009 设置对象已变化；Esc取消后重选')
        try:
            ratio, travel, direction, low, high = self.editor.split(',')
            values = dict(zip(TS_GEOMETRY_FIELDS, (float(ratio), float(travel), int(direction), float(low), float(high))))
        except ValueError as error:
            raise ValueError('请输入减速比,每圈mm,方向(-1/+1),物理下限mm,物理上限mm') from error
        validate_member(2, values)
        state = self.ts_member_state
        try:
            state.update((2, node), values)
        except (OSError, RuntimeError) as error:
            self._say('TS5009 ID%d 未确认保存：%s' % (node, error), 'ts5009_setup_save_failed', id=node)
            return
        self.ts_edit = None
        self.editor = ''
        self.view = 'main'
        if state.saved_revision == state.revision:
            self._ts_setup_ack(node, values, state.revision)
        else:
            self.ts_setup_writes[node] = state.revision, values
            self.ts_settings_status = '保存中'
            self._say('TS5009 ID%d 参数正在保存；本台仍待设置' % node,
                      'ts5009_setup_queued', id=node, revision=state.revision, **values)

    def _ts_setup_ack(self, node, values, revision):
        self.ts_setup_saved[node] = values
        self._say('TS5009 ID%d 已保存，正常退出重开后生效' % node,
                  'ts5009_setup_saved', id=node, revision=revision, **values)

    def _settings_poll(self):
        super()._settings_poll()
        self._ts_settings_poll()

    def _ts_settings_poll(self):
        state = self.ts_member_state
        if state is None or self.ts_settings_finished:
            return
        for revision, error in state.poll():
            setup = {node: values for node, (queued, values) in self.ts_setup_writes.items()
                     if queued <= revision}
            if error:
                context = ('TS5009 待设置参数未确认保存；可按 I 重提：' if setup else
                           'TS5009 设置已在会话生效，未确认保存；可重提相同值：')
                self.ts_settings_error = context + error
                if revision == state.revision:
                    self.ts_settings_status = '未确认保存'
                self._say(self.ts_settings_error, 'ts5009_settings_save_failed', revision=revision)
            else:
                self.ts_settings_error = ''
                if revision == state.revision:
                    self.ts_settings_status = '已保存'
                if setup:
                    # A later successful full snapshot also confirms earlier failed writes.
                    for node, values in setup.items():
                        del self.ts_setup_writes[node]
                        self._ts_setup_ack(node, values, revision)
                elif revision == state.revision:
                    self._say('TS5009 台架设置已保存', 'ts5009_settings_saved', revision=revision)

    def _finish_ts_settings(self):
        self._consume_ts_pending()
        if self.ts_settings_finished:
            return True
        self._ts_settings_poll()
        if self.ts_member_state is not None and not self.ts_member_state.finish():
            return False
        self.ts_settings_finished = True
        if self.ts_settings_error:
            self.failure = True
            self.exit_receipt += ' '+self.ts_settings_error
        return True

    def _apply_ts_discovery(self, discovery):
        if not discovery or discovery == self.ts_discovery:
            return
        self.ts_discovery = discovery
        activated = set(discovery.get('auto_activated', ()))
        active = set(discovery.get('configured_responders', ())) | activated
        previously_active = self.ts_control_nodes
        self.ts_control_nodes = active
        self.ts_rows = {node: row for node, row in self.ts_rows.items() if node in active}
        self.ts_rows.update((node, {'node_id': node, 'discovery_only': True, 'configuration_only': True})
                            for node in discovery.get('unconfigured_responders', ()) if node not in active)
        for node, row in discovery.get('auto_pending', {}).items():
            node = int(node)
            if node not in active:
                self.ts_rows[node] = dict(row, discovery_only=True, configuration_only=True)
        self.ts_selected.intersection_update(active)
        self.ts_selected.update(activated - previously_active)
        self.ts_speed_restore = {node: speed for node, speed in self.ts_speed_restore.items() if node in active}
        if self.ts_member_state is not None and not getattr(self.ts_owner, 'readonly', False):
            for node in activated - previously_active:
                saved_speed = self.ts_member_state.member((2, node)).get('speed_mm_s')
                if saved_speed is not None:
                    self.ts_speed_restore[node] = saved_speed
        if self.ts_cursor not in self.ts_rows:
            self.ts_cursor = min(active or set(self.ts_rows), default=None)

    def ts_discovery_text(self):
        if self.ts_discovery is None:
            return '等待自动发现' if self.ts_owner and getattr(self.ts_owner, 'discover', None) else '未扫描'
        scan = self.ts_discovery
        if scan.get('status') == 'failed':
            return '自动发现失败：'+scan.get('error', '未知')
        def ids(key):
            return ','.join(map(str, scan.get(key, ()))) or '无'
        return '已配置响应 %s；自动启用 %s；仅发现 %s；配置未响应 %s' % (
            ids('configured_responders'), ids('auto_activated'), ids('unconfigured_responders'), ids('absent_configured'))

    def poll(self):
        if (self.cols < 60 or self.rows < 20) and self.ts_edit:
            self.ts_edit = None
            self.editor = ''
            self.view = 'exit' if self.exiting else 'main'
            self._say('终端过小；已取消尚未提交的 TS5009 输入')
        if not self.ts_started:
            self.ts_started = True
            if self.ts_owner and not self.exiting:
                self.ts_owner.start()
        if self.ts_owner:
            self.ts_snapshot, self.ts_error, events = self.ts_owner.published()
            self._apply_ts_discovery(self.ts_snapshot.get('discovery'))
            for row in self.ts_snapshot.get('nodes', []):
                node = row['node_id']
                if self.ts_discovery is None or node in self.ts_control_nodes:
                    self.ts_rows[node] = row
            # The owner publishes its retained suffix, not a consumed queue.
            # Read every new event when a burst arrives between UI polls.
            events = tuple(events)
            self._consume_ts_pending()
            self._restore_ts_speed()
            if events != self._ts_events_seen:
                old = self._ts_events_seen
                overlap = next((n for n in range(min(len(old), len(events)), 0, -1)
                                if old[-n:] == events[:n]), 0)
                for event_text in events[overlap:]:
                    self._say(event_text, 'ts5009_event')
                self._ts_events_seen = events
            if self.ts_error:
                self.failure = True
        # Existing AB methods see AB model and AB-only working dictionaries.
        # TS has independent state, never fabricated MemberSnapshot/ABI data.
        selected_model = self.model
        if selected_model == 2:
            self.model = next((m for m in self.models if m in (0, 1)), 0)
        try:
            if set(self.models) & {0, 1}:
                super().poll()
            else:
                self._ts_settings_poll()
                if self.interrupt_requested:
                    self.interrupt_requested = False
                    self.dispatch_key('q', 3)
            if self.exiting and not self.backend and not self.task and not self.discovery:
                self._finish_without_backend()
        finally:
            if selected_model == 2:
                self.model = 2
        self._consume_ts_close()

    def _ts_action(self, name):
        if name in ('e', 'd'):
            self._say('TS5009 不提供手动使能或失能；未提交动作')
            return
        if self.ts_owner and getattr(self.ts_owner, 'discover', None) and not self.ts_owner.ready.done():
            self._say('TS5009 正在发现节点或采集初始状态；未提交动作')
            return
        if (not self.group_mode or name != 'm') and self.ts_rows.get(self.ts_cursor, {}).get('discovery_only'):
            self._say('TS5009 仅发现/未配置；只可查看，未提交动作')
            return
        if not self.ts_owner:
            self._say('TS5009 未配置或离线预览；未提交动作')
            return
        nodes = self._ts_keys()
        if name not in REGISTRY[2].capabilities:
            self._say('TS5009 不支持此操作；未发送任何替代协议')
        elif not nodes:
            self._say('TS5009 组内未选成员；j选入，J全选')
        elif name in ('r', 'p', 's', 'm', 'l'):
            if name in ('l', 's', 'm') and getattr(self.ts_owner, 'readonly', False):
                self._say('TS5009 只读会话；参数可在 P 查看')
                return
            if name == 'm':
                if self.ts_error or self.ts_snapshot.get('control_quarantined') is True:
                    self._say('TS5009 会话已锁止；本次机械零未提交，不重试')
                    return
                if any(kind == 'm' for _, kind, _ in self.ts_pending):
                    self._say('TS5009 机械零待回执；重复请求未提交')
                    return
                if issue := mechanical_zero_range_issue(nodes, self.ts_rows):
                    self._say('TS5009 '+issue)
                    return
            if name == 'l' and any(kind == 'l' for _, kind, _ in self.ts_pending):
                self._say('TS5009 软件范围待回读，请稍候')
                return
            if name in ('r', 'p', 's'):
                issue = self._ts_speed_issue(nodes, setting=name == 's')
                if issue:
                    self._say(issue)
                    return
            self.ts_edit = (name, nodes)
            self.editor = ''
            self.ts_range_prefilled = False
            if name == 'l':
                bounds = {(self.ts_rows[node].get('range_requested_min_mm'),
                           self.ts_rows[node].get('range_requested_max_mm')) for node in nodes}
                if len(bounds) == 1:
                    lo, hi = bounds.pop()
                    if lo is not None and hi is not None:
                        self.editor = ','.join(map(range_endpoint_text, (lo, hi)))
                        self.ts_range_prefilled = True
            self.view = 'edit'
            if name == 'm':
                self._say('TS5009 节点 %s 机械零：全部停稳且抱闸才写 ROM；现有毫米范围数值保留，重新上电后以新零点为基准；Enter确认，Esc取消'
                          % ','.join(map(str, nodes)))
            else:
                self._say('TS5009 输入对象已锁定；Enter提交一次，Esc取消')
        elif name == 'b':
            target = 'ID%d' % nodes[0] if len(nodes) == 1 else '节点 '+','.join(map(str, nodes))
            # Keep all selected members reserved until the draw loop consumes the receipt.
            if any(self.ts_brake_pending(node) for node in nodes):
                self._say('TS5009 %s 抱闸切换待回执；重复按键未提交' % target)
                return
            self._track(self.ts_owner.submit('action', nodes, BRAKE_TOGGLE, 0, 0, 1), 'b', nodes)
            self._say('TS5009 %s 抱闸切换待回执' % target)
        elif name in ('v', 'z'):
            action, confirm = (CLEAR_FAULT, 1) if name == 'v' else (SET_SESSION_ZERO, 0)
            self._track(self.ts_owner.submit('action', nodes, action, 0, 0, confirm), name, nodes=nodes)

    def _finish_ts_edit(self):
        kind, nodes = self.ts_edit
        try:
            if kind == 'I':
                return self._finish_ts_setup(nodes[0])
            if kind == 'm':
                future = self.ts_owner.submit('action', nodes, SET_MECHANICAL_ZERO, 0, 0, 1)
            elif kind == 'l':
                try:
                    bounds = parse_range_endpoints(self.editor)
                except ValueError as error:
                    raise ValueError('请输入两个不同的有限端点，格式：下限,上限（mm）') from error
                future = self.ts_owner.submit('range', nodes, *bounds)
                self.ts_range_checks[future] = bounds
            else:
                value = float(self.editor)
                if not math.isfinite(value):
                    raise ValueError('请输入有限数值')
                if kind == 's':
                    if value <= 0:
                        raise ValueError('位置速度必须大于 0 mm/s')
                    future = self.ts_owner.submit('validate', nodes, 0, 0, value)
                    self.ts_speed_checks[future] = value
                else:
                    if issue := self._ts_speed_issue(nodes):
                        raise ValueError(issue)
                    speeds = {self.ts_position_speed(node) for node in nodes}
                    if len(speeds) != 1:
                        raise ValueError('组内位置速度不同；请用 s 为选中成员设相同速度')
                    future = self.ts_owner.submit('move', nodes, int(kind == 'p'), value, speeds.pop())
            self._track(future, kind, nodes)
            self.ts_edit = None
            self.view = 'main'
            if kind == 'm':
                self._say('TS5009 节点 %s 已提交一次机械零请求；等待原生回执' % ','.join(map(str, nodes)))
            elif kind == 'l':
                self._say('TS5009 软件范围已提交；等待原生回读')
            elif kind == 's':
                self._say('TS5009 正在检查位置速度；仅设置 p/r 参数')
            elif len(nodes) > 1:
                self._say('TS5009 同组起动已排队；等待各台反馈，故障时组内联停')
            else:
                self._say('TS5009 位置请求已排队；等待到位、停稳及抱闸确认')
        except (ValueError, OverflowError) as error:
            self._say(str(error))

    def _dispatch_unified(self, name, key):
        if key == 32 or name == ' ':
            self._request_stop(True)
            return False
        if name == 'x':
            self._request_stop(False)
            return False
        if name == 'q' or key == 3:
            self._start_ts_close()
            self.ts_edit = None
            if set(self.models) & {0, 1}:
                if self.model == 2:
                    old = self.model
                    self.model = next(m for m in self.models if m in (0, 1))
                    try:
                        return super().dispatch_key(name, key)
                    finally:
                        self.model = old
                return super().dispatch_key(name, key)
            self.exiting = True
            self.view = 'exit'
            self._finish_without_backend()
            return self.exit_ready
        if self.cols < 60 or self.rows < 20:
            if self.ts_edit:
                self.ts_edit = None
                self.editor = ''
                self.view = 'exit' if self.exiting else 'main'
            if not self._floor_key_allowed(name,key):
                self._say('终端过小；至少60列20行；空格/x停止，q退出')
                return False
        if self.ts_edit:
            if name == 'esc':
                self.ts_edit = None
                self.editor = ''
                self.view = 'main'
            elif name == 'enter':
                self._finish_ts_edit()
            elif self.ts_edit[0] == 'I' and key == 21:
                self.editor = ''
            elif self.ts_edit[0] != 'm' and (name == 'backspace' or key in (8, 127)):
                self.ts_range_prefilled = False
                self.editor = self.editor[:-1]
            elif name in ('tab', 'up', 'down', '?', 'i'):
                self._say('输入对象已锁定；Esc取消后切台')
            elif self.ts_edit[0] != 'm' and 0 <= key < 128:
                allowed = '0123456789+-.eE' + (',' if self.ts_edit[0] in ('l', 'I') else '')
                if chr(key) in allowed:
                    if self.ts_range_prefilled:
                        self.editor = ''
                        self.ts_range_prefilled = False
                    self.editor += chr(key)
            return False
        if self.view == 'edit':
            return super().dispatch_key(name, key)
        if self.view in self.read_pages and (name == 'esc' or
                self.view == 'help' and name in ('?', 'f1') or
                self.view == 'history' and name == 'L'):
            self._leave_read_page()
            return False
        history_allowed = (self.view in self.read_pages or
                           self.view in ('main', 'startup', 'discovery', 'opening', 'review', 'review_wait'))
        if (not self.exiting and not self.release_started and not self.cleanup_failed and
                (name in ('?', 'f1') or name == 'L' and history_allowed)):
            self._read_page('history' if name == 'L' else 'help')
            return False
        if self.view in self.read_pages:
            if name in ('up', 'down', 'pgup', 'pgdn', 'home', 'end'):
                from .unified_render import page_room, page_lines
                room = page_room(self)
                limit = max(0, len(page_lines(self))-room)
                step = {'up': -1, 'down': 1, 'pgup': -room, 'pgdn': room,
                        'home': -limit, 'end': limit}[name]
                offset = -step if self.view == 'history' else step
                self.page_scroll = min(limit, max(0, self.page_scroll+offset))
            return False
        if name in ('tab','up','down') and self.model in (0,1) and (self.bulk or self.motion_mode_pending or self.restore_queue or self.restore_active):
            return super().dispatch_key(name, key)
        if name == 'tab':
            models = self.display_models()
            index = models.index(self.model) if self.model in models else -1
            self.model = models[(index+1) % len(models)]
            self._cancel_page('当前型号：'+REGISTRY[self.model].label)
            return False
        if name in ('up', 'down'):
            self._select(1 if name == 'down' else -1)
            return False
        if self.model == 2:
            if self.exiting:
                self._say('TS5009 退出中；等待原生停止和抱闸核实报告')
            elif name in ('P', 'i'):
                self._read_page('diagnostics' if name == 'i' else 'parameters')
            elif name == 'I':
                self._begin_ts_setup()
            elif name == 'g':
                self.group_mode = not self.group_mode
                self._say('TS5009 同组起动，组内联停；各台到位时间可不同' if self.group_mode else '单台模式')
            elif name == 'j' and self.group_mode and self.ts_cursor is not None:
                if self.ts_cursor in self.ts_control_nodes:
                    self.ts_selected.symmetric_difference_update((self.ts_cursor,))
                else:
                    self._say('TS5009 仅发现/未配置；不可加入组控')
            elif name == 'J' and self.group_mode:
                self.ts_selected = set() if self.ts_selected == self.ts_control_nodes else set(self.ts_control_nodes)
            elif name in REGISTRY[2].capabilities or name in ('e','d','c','k','t','n','D','!','h','w'):
                self._ts_action(name)
            return False
        return super().dispatch_key(name, key)

    def dispatch_key(self, name, key):
        # Include all buffered keys before admitting Enter: STOP/quit wins.
        if self.input_screen is not None:
            from hwtui.tui import key_name, curses
            keys = [(name, key)]
            full = True
            try:
                self.input_screen.timeout(0)
                for _ in range(64):
                    value = self.input_screen.getch()
                    if value == -1:
                        full = False
                        break
                    if curses is not None and value == getattr(curses, 'KEY_RESIZE', None):
                        self._winch = True
                    else:
                        keys.append((key_name(value), value))
            finally:
                self.input_screen.timeout(self.poll_ms)
            for n, k in keys:
                if n == 'q' or k == 3:
                    return self._dispatch_unified(n, k)
            if any(k == 32 or n == ' ' for n, k in keys):
                return self._dispatch_unified(' ', 32)
            if any(n == 'x' for n, _ in keys):
                return self._dispatch_unified('x', ord('x'))
            if full:
                self.ts_edit = None
                self._cancel_page('输入过多；已取消未提交输入，停止/退出仍可用')
                return False
            for n, k in keys:
                if self._dispatch_unified(n, k):
                    return True
            return False
        return self._dispatch_unified(name, key)

    def _main(self, screen):
        self.input_screen = screen
        try:
            return super()._main(screen)
        finally:
            self.input_screen = None

    def build(self):
        from .unified_render import build
        return build(self)

    def emit_summary(self):
        print('\n'.join(self.build().to_lines()))
        if set(self.models) & {0, 1} and not self.backend:
            print('机身抬降 / 统一多电机')
            print('连接状态：待发现；配置ID不是已连接证据')
            print('A mm/转：%g（未校准）' % self.settings.get('mm_per_rev', 0))
        if self.debug_mode:
            print('B调试：软件限位关闭 / 主机扭矩上限关闭；A保持普通限制；h切模式，k输入Kp,Kd')
        if not self.backend and not self.ts_started:
            print('离线预览：未加载共享库，未打开 USB/CAN，未创建日志。')

    def run_plain(self):
        import select
        import sys
        aliases = {'': 'enter', '回车':'enter', '切换':'tab', '返回':'esc', '停止':' ', '帮助':'?', '上':'up', '下':'down'}
        self._running = True
        last, eof = None, False
        try:
            while self._running and not self.exit_ready:
                self.poll()
                if self.message != last:
                    print('状态：'+self.message, flush=True)
                    last = self.message
                if eof or not select.select([sys.stdin], [], [], .03)[0]:
                    time.sleep(.01)
                    continue
                raw = sys.stdin.readline()
                if not raw:
                    eof = True
                    self.dispatch_key('q', 3)
                    continue
                text = raw.rstrip('\r\n')
                if text == '状态':
                    self.emit_summary()
                    continue
                parts = text.split(maxsplit=1)
                if len(parts) == 2 and parts[0] in ('r','p','s','a','B','k','l','c','t','n','w','I'):
                    self.dispatch_key(parts[0],ord(parts[0]))
                    if parts[0] == 'I' and self.ts_edit and self.ts_edit[0] == 'I' and parts[1].count(',') == 4:
                        self.editor = ''
                    for ch in parts[1]:
                        self.dispatch_key(ch,ord(ch))
                    self.dispatch_key('enter',10)
                else:
                    name = aliases.get(text,text)
                    self.dispatch_key(name, {'enter':10,'tab':9,'esc':27}.get(name,ord(name) if len(name)==1 else -1))
                print('\n'.join(self.build().to_lines()),flush=True)
            return int(self.failure)
        finally:
            self._ensure_ts_closed()
            if self.pool:
                self.pool.shutdown(wait=False)
            if self.exit_receipt:
                print(self.exit_receipt,flush=True)

    def _ensure_ts_closed(self):
        self._start_ts_close()
        if self.ts_close is not None:
            try:
                self.ts_close.result()
            except Exception:
                pass
            self._consume_ts_close()
        # Exceptional terminal shutdown still drains any already confirmed
        # range receipt and its writer before reporting the exit.
        while not self._finish_ts_settings():
            time.sleep(.01)

    def run(self):
        try:
            result = super().run()
            self._ensure_ts_closed()
            return int(result or self.failure)
        finally:
            self._ensure_ts_closed()
            if self.ts_exit_report is not None:
                print('TS5009 退出报告：%s' % self.ts_exit_report.get('exit',self.ts_exit_report), flush=True)
            if not self.exit_ready and self.ts_settings_error:
                print(self.ts_settings_error, flush=True)
