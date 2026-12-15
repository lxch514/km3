"""Per-member host profiles and explicit ID transactions; no protocol or IO here."""
from __future__ import annotations
import math
import time
from .abi import SET_PROFILE, CONFIGURE_NODE_ID, STOP, DISABLE
from .errors import error_text


ID_STAGES = {0: '尚未开始', 1: '已入队', 2: '前置检查', 3: '写入新ID',
             4: '旧地址读回ID', 5: '保存全部参数', 6: '操作结束'}


def node_id_text(op):
    evidence = '写入%s / 读回%s / 保存%s' % (
        'ACK' if op.id_write_ack else '已尝试' if op.id_write_attempted else '未发送',
        '一致' if op.id_readback_confirmed else '未确认',
        'ACK' if op.save_ack else '已尝试' if op.save_attempted else '未发送')
    if not op.active and op.stage == 6:
        if op.phase == 2 and op.id_readback_confirmed and op.save_ack:
            result = 'RAM读回与保存ACK已取得；断电重上电后重新发现；持久化未验证'
        elif op.id_write_attempted:
            result = ('改ID失败，参数最终状态须核验' if op.phase == 3 else '结果未知')+'；禁止重试或旧地址控制；断电重上电后重新发现'
        else:
            result = '前置检查拒绝，本次未写ID；不自动重试'
        return result+'；'+evidence+('；'+error_text(op.error) if op.error else '')
    return '改ID#%d %s；%s' % (op.operation_seq, ID_STAGES.get(op.stage, '阶段未知'), evidence)


class ParameterWorkflow:
    def _parameters_init(self):
        self.profiles = {}
        self.profile_reviews = {}
        self.node_id_operations = {}
        self.trajectory_limits = {}
        self.parameter_pending = {}
        self.address_fenced = set()
        self.parameter_kind = self.parameter_key = None
        self.parameter_new_id = None
        self.parameter_keys = ()

    def _parameter_current(self):
        if hasattr(self, 'working'):
            return self.selected_key
        return self.axis, self.settings['joint_b' if self.axis else 'node_a']

    def _parameter_args(self, key):
        return key if hasattr(self, 'working') else (key[0],)

    def _parameter_call(self, name, key, *args, **kwargs):
        method = getattr(self.backend, name, None)
        if not callable(method):
            raise RuntimeError('共享库缺少加减速/改ID接口，请更新同套完整交付包')
        return method(*self._parameter_args(key), *args, **kwargs)

    def _parameter_invalidate(self, reason):
        if hasattr(self, 'working'):
            return self._invalidate(reason)
        result = self._abandon_review(reason)
        return result or self.backend.invalidate_review(2)

    def _parameter_message(self, key, text):
        self.message = text
        if hasattr(self, 'receipts'):
            self.receipts[key] = text

    def _parameter_blocked(self, key, action=None):
        if action in (STOP, DISABLE):
            return False
        if key[0] == 0 and self.address_fenced:
            self.message = '改ID后A控制已冻结；请关闭、人工断电重上电，再重新发现建立工作集'
            return True
        if key in self.parameter_pending:
            self.message = '本台参数操作仍在途；等待终态，不自动重试'
            return True
        return False

    def _parameter_busy(self, key):
        if hasattr(self, 'working'):
            return self._model_busy(key[0])
        return bool(self.snaps[key[0]] and self.snaps[key[0]].busy) or self.mechanical_pending[key[0]] is not None

    def _parameter_cancel(self):
        self.parameter_kind = self.parameter_key = None
        self.parameter_new_id = None
        self.parameter_keys = ()
        self.confirm_stage = 0
        self.editor = ''
        self.view = 'exit' if self.exiting else 'main'

    def _parameter_key_event(self, name, code):
        """Called after global Stop/quit/floor gates, before ordinary navigation."""
        if not self.backend or self.exiting:
            return False
        active = self.parameter_kind and self.view == 'edit'
        if active:
            key = self.parameter_key
            if name == 'esc':
                self._parameter_invalidate('parameter_cancel')
                self._parameter_cancel()
                self.message = '已取消参数输入，未提交设备写入'
            elif name == '?':
                self.message = 't输入加速度,减速度；n输入新ID后Enter提交；Esc取消，空格/x停止，q退出'
            elif name == 'enter':
                self._parameter_finish_edit(key)
            elif name == 'backspace' or code in (8, 127):
                self.editor = self.editor[:-1]
            elif name == 'tab':
                self._parameter_cancel()
                return False  # ordinary navigation invalidates reviews too
            elif 0 <= code < 128 and chr(code) in '0123456789+-.eE,':
                self.editor += chr(code)
            return True
        if self.view not in ('main', 'settings') or name not in ('t', 'n'):
            return False
        group = hasattr(self, 'working') and self.group_mode
        if group and name == 'n':
            self.message = '组模式不支持改ID；请g切单台后n修改，不能将多台设为同一ID'
            return True
        keys = self._control_keys() if group else ()
        if group and not keys:
            self.message = '本型号未选组成员；j选入当前台，J全选'
            return True
        key = self._parameter_current()
        if not key:
            self.message = '请先选择工作集中的电机'
            return True
        if key[0] == 1:
            self.message = ('P65改ID请用厂家上位机核对；现有协议未提供改ID命令' if name == 'n' else '加减速参数仅适用于A电机')
            return True
        if self._parameter_blocked(key) or self._parameter_busy(key):
            if key not in self.parameter_pending and not self.address_fenced:
                self.message = '本型号有在途操作，参数本次未提交'
            return True
        if not all(callable(getattr(self.backend, method, None)) for method in
                   (('profile', 'set_profile') if name == 't' else ('configure_node_id', 'node_id_operation'))):
            self.message = '共享库缺少加减速/改ID接口，请更新同套完整交付包'
            return True
        if self._parameter_invalidate('parameter_edit'):
            self.message = '撤销旧目标失败；参数本次未提交'
            return True
        self.parameter_kind, self.parameter_key = ('profile' if name == 't' else 'node_id'), key
        self.parameter_keys = tuple(keys)
        self.editor, self.view = '', 'edit'
        self.message = '输入轨迹加速度,减速度，单位mm/s²' if name == 't' else '输入新ID（1..127），Enter直接提交'
        return True

    def _parameter_finish_edit(self, key):
        submit_id = None
        try:
            if self.parameter_kind == 'profile':
                pieces = self.editor.split(',')
                if len(pieces) != 2:
                    raise ValueError()
                acceleration, deceleration = map(float, pieces)
                if not all(math.isfinite(x) and x > 0 for x in (acceleration, deceleration)):
                    raise ValueError()
                if getattr(self, 'parameter_keys', ()):
                    keys = self.parameter_keys
                    if keys != self._control_keys():
                        self._parameter_cancel()
                        self.message = '组选已变化；参数未提交，请重新输入'
                        return
                    self._parameter_cancel()
                    self._start_bulk(keys, 'profile', (acceleration, deceleration))
                    return
                if self._parameter_busy(key):
                    self.message = '本型号有在途操作，配置未提交'
                    return
                baseline = self._parameter_call('action_result', key, SET_PROFILE)[0]
                result = self._parameter_call('set_profile', key, acceleration, deceleration)
                self._record('profile_submitted', model=key[0], id=key[1], acceleration_mm_s2=acceleration,
                             deceleration_mm_s2=deceleration, admission_rc=result)
                self._parameter_cancel()
                if result:
                    self.message = '加减速配置未入队：'+error_text(result, 'admission')
                else:
                    self.parameter_pending[key] = dict(action=SET_PROFILE, baseline=baseline, started=time.monotonic())
                    self._parameter_message(key, '加减速配置中，等待本台结果；尚未下载设备')
            else:
                if not self.editor.isascii() or not self.editor.isdigit():
                    raise ValueError()
                new_id = int(self.editor)
                if not 1 <= new_id <= 127 or new_id == key[1]:
                    raise ValueError()
                if hasattr(self, 'working') and new_id in self.working[0]:
                    self.message = '新ID已在A工作集中；未提交'
                    return
                submit_id = new_id
        except (ValueError, OverflowError):
            self.message = ('请输入正有限加速度,减速度（mm/s²）' if self.parameter_kind == 'profile' else
                            '请输入1..127的整数新ID，且必须与旧ID及工作集其他ID不同')
            return
        if submit_id is not None:
            # Native exceptions describe an unknown operation, not invalid input.
            # Consume the editor first; repeated Enter/y cannot replay admission.
            self._parameter_cancel()
            self._parameter_submit_id(key, submit_id)

    def _parameter_submit_id(self, key, new_id):
        if self._parameter_blocked(key) or self._parameter_busy(key):
            self.message = '改ID条件变化，本次未提交；不自动重试'
            return
        if self._parameter_invalidate('node_id_submit'):
            self.message = '撤销旧审阅失败，改ID未提交'
            return
        baseline = self._parameter_call('node_id_operation', key).operation_seq
        # Unknown exceptions cannot prove that native admission/write did not occur.
        try:
            if hasattr(self, 'working'):
                result = self._parameter_call('configure_node_id', key, new_id, confirmations=2, single_motor_confirmed=1)
            else:
                result = self._parameter_call('configure_node_id', key, key[1], new_id, confirmations=2, single_motor_confirmed=1)
        except Exception:
            self.address_fenced.add(key)
            self._parameter_message(key, '改ID调用异常，结果未知；A控制冻结，禁止重试；请关闭后人工断电重上电再发现')
            raise
        self._record('node_id_submitted', model=key[0], id=key[1], new_id=new_id,
                     confirmations=2, single_motor_confirmed=1, interaction_policy='direct',
                     confirmations_semantics='legacy_abi_adapter', admission_rc=result)
        if result:
            self._parameter_message(key, '改ID未入队：'+error_text(result, 'admission')+'；不自动重试')
            return
        self.parameter_pending[key] = dict(action=CONFIGURE_NODE_ID, baseline=baseline, started=time.monotonic())
        self._parameter_message(key, '改ID已入队，等待分阶段结果；不重试，不自动切换地址')

    def _parameters_poll(self):
        if not self.backend or self.release_started or self.backend_closed:
            return
        keys = list(self.members) if hasattr(self, 'working') else [(0, self.settings['node_a']), (1, self.settings['joint_b'])]
        for key in keys:
            if key[0] == 1:
                if callable(getattr(self.backend, 'trajectory_limit', None)):
                    self.trajectory_limits[key] = self._parameter_call('trajectory_limit', key)
                continue
            # Legacy test doubles may lack capabilities. Production backends require
            # every marker and symbol before creating a native handle; never fallback.
            if not callable(getattr(self.backend, 'profile', None)):
                continue
            self.profiles[key] = self._parameter_call('profile', key)
            if callable(getattr(self.backend, 'profile_review', None)):
                self.profile_reviews[key] = self._parameter_call('profile_review', key)
            if callable(getattr(self.backend, 'node_id_operation', None)):
                op = self.node_id_operations[key] = self._parameter_call('node_id_operation', key)
                if op.controls_frozen or op.id_write_attempted:
                    self.address_fenced.add(key)
            pending = self.parameter_pending.get(key)
            if not pending:
                continue
            action = pending['action']
            if action == SET_PROFILE:
                sequence, result = self._parameter_call('action_result', key, action)
                terminal = sequence > pending['baseline']
                text = ('本台轨迹加减速配置已确认，下一次运动时应用。' if not result else
                        '加减速配置失败，保留原值；'+error_text(result)) if terminal else '加减速配置中，等待本台结果；尚未下载设备'
                receipt = dict(completion=sequence, result=result)
            else:
                op = self.node_id_operations[key]
                result = op.error
                terminal = op.operation_seq > pending['baseline'] and not op.active and op.stage == 6
                text = node_id_text(op) if op.operation_seq > pending['baseline'] else '改ID已入队，等待本次操作序号；未确认写入'
                receipt = {name: getattr(op, name) for name, _ in op._fields_}
            if not terminal and time.monotonic()-pending['started'] > 5:
                text = '等待超时，结果未知；不自动重试；'+text
            if text != pending.get('last_message'):
                self._record('parameter_finished' if terminal else 'parameter_progress', model=key[0], id=key[1],
                             action=action, message=text, **receipt)
                pending['last_message'] = text
                self._parameter_message(key, text)
            if terminal:
                if hasattr(self, '_bulk_member_finished'):
                    self._bulk_member_finished(key, result, text)
                del self.parameter_pending[key]

    def parameter_rows(self):
        key = self.parameter_key
        if not key:
            return []
        if self.parameter_kind == 'profile':
            target = ('[A] 组选ID'+','.join(str(k[1]) for k in self.parameter_keys)) if self.parameter_keys else '[A] ID%d' % key[1]
            if self.parameter_keys:
                from .multi_render import group_parameter_rows
                context = group_parameter_rows(self, self.parameter_keys)
            else:
                context = [self.profile_ramp_summary(key), self.profile_summary(key)]
            return [target+' / 轨迹加/减速', '输入：'+self.editor+'_',
                    '格式：加速度,减速度（mm/s²），例如50,50。',
                    *context, '梯形曲线；设置选中成员主机配置。',
                    '逐台配置确认后，下一次运动时应用。',
                    'Enter提交 | Esc取消 | ?帮助']
        return ['[A] ID%d / 修改设备ID' % key[1], '新ID：'+self.editor+'_',
                '请输入1..127整数，必须与旧ID不同。',
                '这是电机参数写入；仅本台接A总线，保存全部参数。',
                '断电重上电生效，写入后冻结A控制。',
                'Enter直接提交 | Esc取消 | ?帮助']

    def profile_summary(self, key):
        profile = self.profiles.get(key)
        if not profile:
            return '加/减 配置中；等待本台缓存'
        pending = self.parameter_pending.get(key)
        suffix = '配置中' if pending and pending['action'] == SET_PROFILE else '默认' if profile.source == 0 else '主机配置'
        return '加/减 %g/%g mm/s² [%s] t设置' % (profile.acceleration_mm_s2, profile.deceleration_mm_s2, suffix)

    def profile_ramp_summary(self, key):
        profile = self.profiles.get(key)
        if not profile or profile.acceleration_mm_s2 <= 0 or profile.deceleration_mm_s2 <= 0:
            return '等待本台加减速配置缓存，暂不估算时间'
        speed = self.speeds[key] if hasattr(self, 'working') else self.speed[key[0]]
        return '设速%g mm/s；名义加/减 %.3g/%.3g秒' % (
            speed, speed/profile.acceleration_mm_s2, speed/profile.deceleration_mm_s2)

    def parameter_detail_rows(self, key):
        if key[0] == 0:
            rows = [self.profile_summary(key), self.profile_ramp_summary(key), '本台配置确认后，下一次运动时应用；当前尚未向电机写入。',
                    '轨迹减速用于正常PP；x/空格QuickStop按605A及6084/6085或自由停，本工具不改策略。']
            p = self.profiles.get(key)
            if p:
                rows += ['配置代次%d / 梯形%d / 标定有效%d / 量化6083=%d 6084=%d U/s²' %
                         (p.generation, p.profile_type, p.calibration_valid, p.acceleration_units_s2, p.deceleration_units_s2)]
            op = self.node_id_operations.get(key)
            if op and op.operation_seq:
                rows += ['改ID [A] ID%d→ID%d / 阶段%d / phase%d' % (op.old_id, op.new_id, op.stage, op.phase),
                         node_id_text(op), '地址围栏%d / 上电复验%d / 保存能力读回%s' %
                         (op.controls_frozen, op.reboot_verified, str(op.save_readback_value) if op.save_readback_valid else '未取得')]
            if self.address_fenced:
                rows += ['A控制已冻结；停止、失能与退出仍可用；人工断电重上电后重新发现。']
            return rows
        native = self.native_positions.get(key)
        from .multi_render import b_mode_label, b_step_summary
        rows = [(b_mode_label(self, key)+'；Vcmd=0；原生位置无内部限速证明。' if getattr(self, 'debug_mode', False) else 'B原生位置：一次最终目标，Vcmd=0；无原生限速或内部profile证明。'),
                '最终目标预测扭矩超出主机约束则直接拒绝，不缩步、不重试。']
        if getattr(self, 'debug_mode', False) and key in getattr(self, 'b_motion_modes', {}):
            mode = self.b_motion_modes[key]
            rows += [b_step_summary(self, key), '已准入参考%g度 / 最终目标%g度 / 参考终点%d / 反馈到位%d' % (mode.reference_deg, mode.final_goal_deg, mode.reference_complete, mode.arrival_observed)]
        if not native or not native.valid:
            return rows+['Kp/Kd原生缓存未知；不从示例或Python输入替代。']
        return rows+['原生配置缓存 Kp%g Kd%g；到位观察上界%g秒' % (native.kp,native.kd,native.arrival_timeout_us/1e6),
                     '最终目标%g度 / 预测扭矩%g N*m / 主机约束%g N*m' % (native.quantized_final_deg,native.predicted_nm,native.torque_limit_nm),
                     '拒绝原因%d；到位观测%d；到位不等于机械制动。' % (native.rejection_reason,native.arrival_observed)]
