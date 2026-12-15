"""Pure multi-member Grid views; shared hwtui owns terminal cells and sanitizing."""
from __future__ import annotations
import math
from tui import Grid, fit as _fit, _display_width
from .render_views import wrap_cells, preview_target
from .abi import DISABLE, RESET, ENABLE_WITH_CAPTURE
from .errors import error_text, explain_message, fault_summary, device_error_text
from .multi_app import parse_range_endpoints
from .multi_abi import A_POSITION_TOLERANCE_MM


def fit(text, width):
    value = _fit(str(text), width)
    return value+' '*max(0, width-_display_width(value))


def identity(key):
    return "[%s] ID%s" % ("AB"[key[0]], key[1]) if key else "尚未选择电机"


def debug_notice(app):
    return 'B调试：软件限位关闭 / 主机扭矩上限关闭'


def b_mode_label(app, key=None, keys=None):
    if not getattr(app, 'debug_mode', False):
        return '原生位置'
    selected = tuple(keys) if keys is not None else ((key,) if key else tuple(app._control_keys()))
    values = [app.b_motion_modes.get(k) for k in selected]
    if not values or any(v is None for v in values):
        return '模式缓存未知'
    if any(v.mode != values[0].mode for v in values):
        return '模式混合'
    return '主机步进' if values[0].mode else '原生位置'


def b_step_summary(app, key):
    value = app.b_motion_modes.get(key)
    if value is None:
        return '步进参数缓存未知'
    return '[s]速%g度/s [w]每帧%g度' % (value.speed_deg_s, value.max_step_deg)


def precision_values(app, key):
    """Cache-only per-member comparison, never a mechanical measurement.

    An old native goal must not be paired with a new draft/rejected intent. A
    fresh numerical error requires an actual final target send and a subsequent
    strictly matched feedback in this member's current execution.
    """
    target = app.motion_targets.get(key, {})
    requested = target.get('absolute')
    member = app.members.get(key)
    native = app.native_positions.get(key)
    valid_goal = (key[0] == 1 and requested is not None and native and native.valid and
                  native.applicable and math.isfinite(requested) and
                  math.isclose(requested, native.requested_target_deg, rel_tol=0, abs_tol=1e-9))
    execution = app.member_executions.get(key)
    # Debug native/host-step share the new cache. Requiring this even when a
    # separately queried mode still says native prevents an old mode snapshot
    # from pairing an intermediate ACK with a newly sent final reference.
    mode = app.b_motion_modes.get(key) if getattr(app, 'debug_mode', False) else None
    final_tx = mode.final_reference_tx_us if mode else 0
    final_reply = (not getattr(app, 'debug_mode', False) or
                   (mode and mode.reference_sent and mode.reference_complete and
                    final_tx > (target.get('intent_created_us') or 0) and
                    member and final_tx >= member.first_start_tx_us and
                    member.diagnostics.matched_reply_mono_us > final_tx and
                    math.isclose(mode.final_goal_deg, native.quantized_final_deg,
                                 rel_tol=0, abs_tol=1e-9))) if valid_goal else False
    usable = (valid_goal and member and native.target_sent and member.admitted and
              final_reply and
              execution and execution.ticket == target.get('ticket') and
              target.get('intent_created_us') and
              member.first_start_tx_us > target['intent_created_us'] and
              target.get('state') in ('执行已提交', '执行结果待确认', '完成已确认') and
              member.first_start_tx_us and
              member.diagnostics.matched_reply_mono_us > member.first_start_tx_us and
              member.diagnostics.observation_source == 2 and
              member.diagnostics.feedback_mono_us == member.diagnostics.matched_reply_mono_us and
              member.state.feedback_us == member.diagnostics.feedback_mono_us and
              member.state.online and member.state.fresh and not app.native_fault and
              not (member.state.error or member.state.fault or member.state.alarm))
    error = member.state.position-requested if usable else None
    return requested, native.quantized_final_deg if valid_goal else None, error


def edit_feedback_rows(app):
    """Frozen facts from the Enter that was rejected; cache-only rendering."""
    receipt = getattr(app, 'edit_feedback', None)
    if not receipt:
        return []
    rows = ['全部未提交；输入保留，可修改后Enter重新校验']
    if 'minimum' in receipt:
        unit = 'mm' if app.model == 0 else '度'
        tolerance = next((row.get('range_boundary_tolerance') for row in receipt.get('observations', ()) if row.get('range_boundary_tolerance') is not None), A_POSITION_TOLERANCE_MM if app.model == 0 else 0.)
        rows += ['本次请求 [%g,%g] %s；边界容差%g%s' % (receipt['minimum'], receipt['maximum'], unit, tolerance, unit)]
    else:
        unit = 'mm' if app.model == 0 else '度'
    failed = [row for row in receipt.get('observations', ()) if row.get('reason')]
    if failed:
        for row in failed:
            reason = row['reason'].replace('当前坐标不在新区间', '坐标超出请求区间').replace('通信/设备反馈不可用，结果未知', '通信不可用/状态未知')
            position = ('缓存%+.12g%s' % (row['cache_position'], unit)) if row.get('cache_available') else '缓存缺失'
            rows += ['ID%d %s：%s' % (row['id'], position, reason)]
        rows += ['以上为本次校验使用的缓存；不是实时实测。']
    else:
        rows += [receipt['message']]
    return rows


def help_rows(debug_mode=False):
    return ["多电机帮助 / Esc返回", "启动自动扫描；显示扫描动画。",
            "扫描完成自动全选并进入控制；A最多8台/B最多6台。",
            "g切组模式，j调整成员；空组不提交设置或动作。",
            "B自动全通道FD发现；一次请求不代表ACK。",
            "进入控制后自动采集全部B一次，不使能；先承托。",
            "主屏：Tab切型号，上下选台；位置/速度保留原始反馈。",
            "位置稳定仅表示连续反馈观测，不证明机械静止或制动。",
            ("h B原生位置/主机步进切换；组选混合时明确设为主机步进。" if debug_mode else "s仅设A PP速度mm/s；B原生位置不提供限速。"),
            *(["B步进s设度/s、w设最大每帧度；a仍是人工点动步长。",
               "切换不运动、不使能；模式与步进参数不保存，启动原生。"] if debug_mode else []),
            "t A轨迹加速度,减速度（mm/s²），默认50,50。",
            ("k B调试输入Kp,Kd；各台扭矩缓存保留且本会话不作上限。" if debug_mode else "k B输入Kp,Kd,主机扭矩N·m，Enter提交；不使能、不发目标。"),
            "B后续控制帧使用新参数；已准入帧字节不变。",
            "设置按型号/ID保存到独立文件；替换同ID电机须重新核对。",
            "本台配置确认后，下一次运动时应用；两型号旧目标失效。",
            "仅正常PP轨迹；QuickStop按605A，本工具不改停止策略。",
            "n 改电机ID；A仅本台接总线，保存全部参数，断电重上电。",
            "Enter直接提交；写入后A控制冻结，关闭后重新发现。",
            "B改ID请用厂家上位机核对；本工具未提供命令。",
            "l软件范围：输入端点1,端点2，自动排序；不写607D。",
            "范围不含当前坐标即拒绝；c仅A比例标定，读有效值。",
            "r/p本台相对/绝对目标；f/b本台正反点动。",
            "单台：目标Enter提交，原生校验通过后执行。",
            "g切同型号组模式；j选入/移出当前台。",
            "组选后所有设置与动作作用于选中成员；J全选/清空。",
            "r/p输入一次共同增量/目标，Enter校验后整组启动。",
            "组目标审阅通过后执行；每台结果独立保留。",
            "软件队列全入或全拒；实际发送不能整体回滚，不保证机械同步。",
            "每台失败/结果未知独立保留；显示主机发送时差。",
            "组参数/设备操作逐台等真实终态；未知不重试。",
            "m直接机械零；组模式作用于全部选中成员。",
            "B m必要时FD断线圈，安全失能后单次严格EF。",
            "EF不能确认不重发；成功保持失能，掉电保持待验证。",
            "A m方式35短暂使能后失能；掉电保持须断电复验。",
            "v选中成员手动清错：A保持失能，B清错并重新使能。",
            "成功后同时确认本台主机提示；失败不重试，不清全组。",
            "B同帧其他登记台须有安全通信状态；缺失时可显式D失能采集。",
            "D会断开登记B线圈；v不会暗发FD或代替D采集。",
            "自动采集失败不重试；D手动重采，e才使能。",
            "!仅确认主机提示，不清电机报警、不解除通信隔离。",
            "到位超时：先检查电机报警、行程及负载原因。",
            "v：A清错后失能；B会重新使能，界面明确显示。",
            "Esc撤销页面/审阅；在途结果继续追踪，不自动重试。",
            "空格任何页面全部停止；x单台/选中组停止；仍需反馈。",
            "同型号组在途时，x当前台停止会联停该组。",
            "q/Ctrl-C进入退出；提示具体阻挡ID，承托后d失能或D采集。",
            "u仅在原生资源边界满足时，直接释放未知通信。",
            "主屏显示全部型号；P完整参数，Esc返回；60列20行可用。",
            "上下/PgUp/PgDn滚动帮助和完整审阅；NO_COLOR可用。"]


def confirmation_rows(app):
    if app.parameter_kind:
        return app.parameter_rows()
    action, key = app.confirm_action, app.confirm_key
    if action == "acquire_all_b":
        rows = ["全部登记B / 失能状态采集", "目标ID："+",".join(map(str, sorted(app.working[1]))),
                "",
                "一张FD帧断开上述全部线圈；无机械制动。",
                "负载可能下落！不会自动使能或重试。",
                "成功只表示新鲜失能状态观测，不升级FD的ACK。"]
    elif action == "release_unknown":
        rows = ["释放通信 / 物理结果未知", "仅释放通信资源，不追加任何帧。",
                "可能仍使能或运行；不证明停止或制动。", "具体准入边界由原生在确认时核验。",
                "未确认命令结果仍未知；等待线程结束。"]
        if app.working[0]:
            rows += ["A目标ID："+",".join(map(str, sorted(app.working[0])))]
        if app.working[1]:
            rows += ["B目标ID："+",".join(map(str, sorted(app.working[1])))]
        uncertain = [k[1] for k, m in app.members.items() if k[0] == 0 and m.transport_uncertain]
        if uncertain:
            rows = ["释放通信 / 物理结果未知", "隔离 PMMP ID："+",".join(map(str, sorted(uncertain))),
                    "保留上次使能/运动观测；可能继续运行或保持！",
                    "结束通信不等于停止，不补帧、不解除隔离。",
                    "须由现场处理硬件停止；本操作仅释放通信。",
                    "具体准入边界由原生核验；不追加任何帧。"]
    elif action == 15:
        rows = [identity(key)+" / 机械零：FD采集→单次EF",
                "当前位置设为机械零；不执行目标角度0。",
                "必要时FD断线圈；过程不自动重试。",
                "无制动，负载可能下落！",
                "安全失能后单次EF；成功保持失能不运动。",
                "EF不能确认不重试；掉电保持待验证。",
                "两型号旧审阅失效；不自动使能或确认报警。"]
    elif action == 10:
        rows = [identity(key)+" / 机械零（方式35）", "当前位置设为机械原点；旧审阅失效。",
                "流程切换模式并短暂使能，完成后失能。", "",
                "完成仅表示零位反馈读回，掉电保持须断电复验。"]
    elif action == ENABLE_WITH_CAPTURE:
        rows = [identity(key)+" / 启用前失能采集", "FD断线圈，无机械制动。",
                "负载可能下落！新鲜安全失能后才FC保持。", "不会自动调用全部B采集；失败不自动重试。"]
    elif action == RESET:
        rows = ([identity(key)+" / 手动清错",
                 "清除本台设备报错，完成后保持失能。",
                 "成功后同时确认本台主机提示；不自动重新使能。"] if key[0] == 0 else
                [identity(key)+" / 清错并重新使能",
                 "发送一次FC恢复，成功后本台重新使能。",
                 "并确认本台主机提示；不发送FD/EF，不自动重试。"])
    else:
        rows = [identity(key)+(" / 失能确认" if action == DISABLE else " / 受限故障复位"),
                "", "失能断开线圈，无机械制动；负载可能下落。",
                "操作对象已锁定；切台须先Esc取消。"]
    if action in (10, 15):
        rows += ["坐标/比例改变后，请重新核对当前软件范围；驱动器607D仍独立有效。"]
    cfg = app.effective.get(key)
    if key and cfg:
        unit = "mm" if key[0] == 0 else "度"
        rows.insert(1, (("设速 %g mm/s / " % app.speeds[key]) if key[0] == 0 else "原生位置 / ")+"范围 [%g, %g] %s" % (cfg.minimum, cfg.maximum, unit))
    return rows


def review_rows(app):
    review = app.review_state
    if not review:
        return ["当前无有效审阅，须重新生成"]
    rows = ["完整审阅 / %s组 票据%d" % ("AB"[review["model"]], review["ticket"]),
            "软件组全入或全拒；实际发送不能整体回滚，不保证机械同步。",
            "每台可能失败或结果未知；目标校验后自动执行一次。"]
    for item in review.get("frozen", ()):
        rows += ["ID%d 绝对目标 %g%s" % (item["id"], item["absolute"], "mm" if review["model"] == 0 else "度")+
                 ("  速度%gmm/s" % item["speed"] if review["model"] == 0 else "  原生位置"),
                 ("  B调试：软件限位关闭" if app.debug_mode and review["model"] == 1 else "  软件范围[%g,%g]" % (item["minimum"], item["maximum"]))]
        if item.get('profile'):
            profile = item['profile']
            rows += ['  冻结加/减 %g/%g mm/s²；6083=%d 6084=%d U/s²' %
                     (profile['acceleration_mm_s2'], profile['deceleration_mm_s2'],
                      profile['acceleration_units_s2'], profile['deceleration_units_s2'])]
    if not review.get("frozen"):
        rows += ["ID%d %s输入%g" % (t["id"], "相对" if t["relative"] else "绝对", t["value"])+
                 (" / 速度%gmm/s" % t["speed"] if review["model"] == 0 else " / 原生位置") for t in review["targets"]]
    return rows


def member_rows(app, key):
    if not key or key not in app.members:
        return ["本型号没有选入电机；Tab查看另一型号"]
    member, cfg = app.members[key], app.effective[key]
    state = member.state
    model = key[0]
    unit = "mm" if model == 0 else "度"
    fresh = "缓存/结果未知" if app.native_fault else "新鲜" if state.online and state.fresh else "过期/未知"
    enabled = "使能状态未知" if not state.online and not state.feedback_us else "使能" if state.enabled else "失能"
    trajectory = member.motion.trajectory_active if model == 1 else state.moving
    rows = [identity(key)+" / "+fresh+" / "+enabled,
            ("位置/速度未知；本会话尚无反馈" if not state.online and not state.feedback_us else
             "位置%.4f%s  速度%.4f%s/s" % (state.position, unit, state.velocity, unit)),
            (error_text(state.error, 'motion' if cfg.motion_timed_out else None, state).split('；')[0] if state.error else
             "轨迹%s / %s  故障%d 主机提示%d 错误码0" % ("在途" if trajectory else "无在途", "主机忙" if state.busy else "主机空闲", state.fault, state.alarm)),
            ("设速%g mm/s  " % app.speeds[key] if model == 0 else "原生位置  ")+"软件范围[%g,%g]" % (cfg.minimum, cfg.maximum)]
    if model == 1 and app.debug_mode:
        rows[3] = debug_notice(app)
    if model == 1 and not state.online and not state.feedback_us and not (app.fault_statuses.get(key) and app.fault_statuses[key].transport_quarantined):
        rows.insert(1, "未采集/状态未知；"+app.b_capture_hint(key))
    if model == 0:
        rows += ["有效比例%g mm/转；主机软件限制，不写607D" % cfg.scale]
    else:
        d, op = member.diagnostics, member.zero_operation
        native = app.native_positions.get(key)
        rows += [(b_mode_label(app, key)+'；Vcmd=0；原生位置无内部限速证明。' if app.debug_mode else 'B原生位置：一次最终角度目标；Vcmd=0，无原生限速或内部profile证明。'),
                 ('s是主机参考推进速度；无设备原生限速保证，参考预算不是实际到位时间。' if app.debug_mode and app.b_motion_modes.get(key) and app.b_motion_modes[key].mode else 's不提供B限速；反馈实速不表示设定速度，不提供ETA或百分比。'),
                 'B改ID请用厂家上位机核对；本工具未提供命令。']
        mode = app.b_motion_modes.get(key)
        if mode and app.debug_mode:
            rows += [b_step_summary(app, key),
                     '已准入参考%g度 / 最终目标%g度 / 参考终点%d / 反馈到位%d' %
                     (mode.reference_deg, mode.final_goal_deg, mode.reference_complete, mode.arrival_observed),
                     '模式代次%d / 配置中%d / 终态%d；参考到终点不表示物理到位。' %
                     (mode.generation, mode.pending, mode.result)]
        if native and native.valid:
            tuning = app.p65_tunings.get(key)
            rows += ['原生配置缓存 Kp%g Kd%g；到位观察上界%g秒' % (tuning.kp if tuning else native.kp, tuning.kd if tuning else native.kd, native.arrival_timeout_us/1e6),
                     ('请求目标%g度 / 量化最终目标%g度 / 预测扭矩%g N*m / 已关闭的扭矩缓存%g N*m' if app.debug_mode else '请求目标%g度 / 量化最终目标%g度 / 预测扭矩%g N*m / 主机约束%g N*m') %
                     (native.requested_target_deg, native.quantized_final_deg, native.predicted_nm, native.torque_limit_nm),
                     '原生拒绝原因%d / 目标已发%d / 到位观测%d' % (native.rejection_reason, native.target_sent, native.arrival_observed)]
        rows += [("位置稳定/保持" if member.motion.stationary_observed else "静止观测未建立")+
                 " | %s %s" % ({0:"尚无特殊命令",1:"FC",2:"FD",3:"采集FD",4:"EF"}.get(d.special_command,"未知"), app.phase_label(d.special_phase))]
        if op.operation_seq:
            rows += ["机械零#%d FD%s / EF%s；掉电保持待验证" % (op.operation_seq,
                     app.phase_label(op.fd_phase) if op.fd_admitted else "未准入",
                     app.phase_label(op.ef_phase) if op.ef_admitted else "未准入")]
        execution = app.executions.get(model)
        group = app.groups.get(model)
        if not app.debug_mode and execution and group and group.execute_active and key in execution["keys"] and member.admitted and not member.motion.trajectory_active:
            target = next((r["absolute"] for r in execution.get("frozen", ()) if r["id"] == key[1]), state.review_target)
            rows[3] = "目标%.4f度 实际%.4f度 误差%.4f度" % (target, state.position, state.position-target)
            rows[4] = "等待实际目标反馈/稳定观测"
    if model == 1 and app.debug_mode:
        requested, quantized, error = precision_values(app, key)
        rows += [debug_notice(app), '误差=反馈-本次请求目标；单位度；反馈误差不是机械实测精度。',
                 '本次请求%s / 量化目标%s / 反馈%s / 误差%s' %
                 ('%g' % requested if requested is not None else '未知',
                  '%g' % quantized if quantized is not None else '未知',
                  '%g' % state.position if state.online and state.fresh else '缓存/未知',
                  '%+.6f' % error if error is not None else '未知（未发/反馈过期/结果未确认）')]
    rows += app.parameter_detail_rows(key)
    if cfg.motion_timed_out:
        rows += ["到位超时/完成未确认；检查电机报警及行程，!仅确认主机提示",
                 "停止处理：%s；结果仍须反馈核对" % error_text(cfg.motion_stop_error, 'motion')]
    fault = app.fault_statuses.get(key)
    if fault is not None:
        rows += [fault_summary(fault, model),
                 '设备缓存 valid%d fresh%d Fault%d warning%d 活动报警%d 禁止运动%d' %
                 (fault.valid, fault.fresh, fault.device_fault, fault.warning, fault.active_alarm, fault.motion_blocked),
                 '状态字6041:00=0x%04X 错误寄存器1001:00=0x%02X' % (fault.statusword, fault.error_register),
                 ('历史'+device_error_text(fault.last_device_error) if model == 0 else '设备故障位原码0x%X' % fault.fault_bits)]
    if model == 1:
        unknown = [identity_ for identity_ in sorted(app.working[1]) if identity_ != key[1] and
                   (app.fault_statuses.get((1,identity_)) is None or not app.fault_statuses[(1,identity_)].valid)]
        if unknown:
            rows += ['其他登记B尚无有效设备缓存：ID'+','.join(map(str,unknown)),
                     '可在此核对后显式D失能采集；会断线圈，v不会自动代办。']
    return rows


def page_rows(app, plain=False):
    if app.usb_settling.is_set():
        return ["等待USB重新枚举", "资源已销毁；等待结束后继续关闭或选择操作。"]
    if app.view == "help":
        return help_rows(getattr(app, "debug_mode", False))
    if app.view == "confirm":
        return confirmation_rows(app)
    if app.view == "parameters":
        return [identity(app.selected_key)+" / 完整参数 / Esc返回", *parameter_rows(app, app.selected_key), app.settings_status, "路径："+str(app.member_state.path) if app.member_state else "未启用持久设置", "恢复失败："+str(app.restore_failed) if app.restore_failed else "持久参数恢复无待处理失败"]
    if app.view == "diagnostics":
        rows = ["诊断 / Esc返回", *member_rows(app, app.selected_key), "最近结果：" + app.message]
        member = app.members.get(app.selected_key)
        if member:
            state = member.state
            rows += ["完整错误：" + error_text(state.error, snapshot=state)]
            if app.selected_key[0] == 1:
                d = member.diagnostics
                rows += ["特殊命令 %s / 结果 %s / 采集FD %s" % ({0:"无", 1:"FC", 2:"FD", 3:"采集FD", 4:"EF"}.get(d.special_command, "未知"), app.phase_label(d.special_phase), app.phase_label(d.capture_disable_phase)),
                         "最近特殊观测 MSGID 0x%04X / 次数%d" % (d.special_observation_msgid, d.special_observation_count)]
        rows += ["驱动错误：" + app.native_error, "日志错误：" + app.log_error]
        group = app.groups.get(app.model)
        if group:
            rows += ["主机发送时差%dus；反馈最大年龄%dus" % (group.start_send_skew_us, group.max_feedback_age_us)]
        if app.selected_key in app.receipts:
            rows += ["本台结果：" + app.receipts[app.selected_key]]
        return rows
    if app.view in ("review", "review_wait"):
        return review_rows(app)
    if app.view == "edit":
        if app.parameter_kind:
            rows = app.parameter_rows()
            feedback = edit_feedback_rows(app)
            return rows[:2]+feedback+['Enter提交 | Esc取消'] if feedback else rows
        labels = {"r":"相对目标", "p":"绝对目标", "s":"速度", "l":"软件范围：端点1,端点2", "c":"A比例mm/转", "a":"点动步长", "k":("B Kp,Kd" if app.debug_mode else "B Kp,Kd,主机扭矩N·m"), "w":"B最大每帧步幅（度）"}
        cfg = app.effective.get(app.edit_key)
        unit = "mm" if app.edit_key[0] == 0 else "度"
        context = ([("设速 %g mm/s" % app.speeds[app.edit_key]) if app.edit_key[0] == 0 else (b_mode_label(app, app.edit_key) if app.debug_mode else "原生位置 / 不提供限速"),
                    "范围 [%g, %g] %s" % (cfg.minimum, cfg.maximum, unit)] if cfg else [])
        if app.debug_mode and app.edit_key[0] == 1:
            context = [debug_notice(app), '保留协议编码范围、故障和反馈新鲜度检查。']
        if app.group_mode:
            context = group_parameter_rows(app, app.edit_keys)
        rows = [(group_identity(app, app.edit_keys) if app.group_mode else identity(app.edit_key))+" / "+labels[app.edit_kind], "输入："+app.editor+"_", *context,
                ("Enter执行整组同一目标。" if app.group_mode else "Enter执行本台。") if app.edit_kind in ("r", "p") else "Enter提交；逐台结果独立确认。",
                "软件范围不写607D；必须包含当前坐标。" if app.edit_kind == "l" else
                "A速度为mm/s；B一次最终位置目标，不提供限速。"]
        if app.edit_kind == 'k':
            rows = rows[:2]+[('预填ID%d有效配置；Ctrl+U清空，Backspace删改。' % app.tuning_prefill_key[1] if app.debug_mode and app.tuning_prefill_key else '已预填本台有效配置；Ctrl+U清空，Backspace删改。'),
                            ('格式：Kp,Kd；Enter直接提交，各台原扭矩值保留。' if app.debug_mode else '格式：Kp,Kd,主机扭矩N·m；Enter直接提交。'),
                            ('范围：(0,500]、(0,5]；增益量化后须非零。' if app.debug_mode else '范围：(0,500]、(0,5]、(0,100]N·m；增益量化后须非零。'),
                            *context, '只更新主机参数；不使能、不复位、不发目标。',
                            '确认后保存各台有效值；后续控制帧使用新参数，已准入帧不变。']
        if app.edit_kind in ("r", "p"):
            member = app.members.get(app.edit_key)
            preview = ('整组同一相对增量；各台从自身当前坐标计算目标' if app.edit_kind == 'r' else ('整组同一绝对目标；B协议编码范围有效' if app.debug_mode and app.model == 1 else '整组同一绝对目标；逐台校验各自范围')) if app.group_mode else preview_target(app.editor, app.edit_kind == "r", member.state if member else None, unit)
            if preview and not app.native_fault:
                rows.insert(4, preview)
        if app.edit_kind == "l":
            try:
                lower, upper = parse_range_endpoints(app.editor)
                rows.insert(2, "排序后范围 [%g, %g] %s；%s" % (lower, upper, unit, '全部选中成员' if app.group_mode else '仅本台'))
                if app.edit_key[0] == 0:
                    rows.insert(3, 'A范围边界容差%gmm；保留原始反馈坐标' % A_POSITION_TOLERANCE_MM)
            except (ValueError, OverflowError):
                pass
        if app.edit_kind in ("c", "l"):
            rows += ["坐标/比例改变后，请重新核对当前软件范围；驱动器607D仍独立有效。"]
        feedback = edit_feedback_rows(app)
        if feedback:
            # Rejection facts outrank unrelated speed/profile/scale context.
            rows = rows[:2]+feedback+['Enter重新校验 | Esc取消'+('；软件范围不写607D' if app.edit_kind == 'l' else '')]
        return rows
    if not app.backend:
        active = app.discovery_state in ("loading", "scanning", "closing")
        state = ("等待USB重新枚举" if app.usb_settling.is_set() else {"idle":"等待发现", "loading":"打开通道", "scanning":"扫描中", "closing":"关闭资源", "results":"发现完成", "cancelled":"发现已取消", "error":"发现失败"}.get(app.discovery_state, "等待发现状态"))
        rows = [("|/-\\"[app.discovery_frame] + " 正在扫描电机" if active else "电机发现") + " / " + state,
                "已发现 A %d 台 / B %d 台；耗时 %.1f 秒" % (len(app.candidate_ids[0]), len(app.candidate_ids[1]), app.discovery_elapsed_ms / 1000),
                "自动全通道FD发现：" + (("一次失能已请求 / " + ("观察结束" if app.discovery_snap.b_complete else "正在等待状态")) if app.discovery_snap and app.discovery_snap.probe_sent else "等待请求"),
                "请求不代表ACK；失败不自动重试。"]
        rows += ["发现无回包不等于无设备；ID不代表型号或使能确认。"]
        return rows
    rows = ["工作集 / "+("同型号组模式" if app.group_mode else "单台模式")]
    if app.group_mode:
        rows += [group_identity(app), *group_parameter_rows(app)]
    for model in ((0, 1) if plain else (app.model,)):
        rows += ["%s 型号 %d台 / 组选 %s" % ("AB"[model], len(app.working[model]), ",".join(map(str, sorted(app.group_members[model]))) or "空")]
        for identity_ in sorted(app.working[model]):
            key = (model, identity_)
            member = app.members.get(key)
            s = member.state if member else None
            rows += [(" >" if key == app.selected_key else "  ")+("[选]" if identity_ in app.group_members[model] else "[ ]")+
                     " ID%d %s %s" % (identity_, "新鲜" if s and s.fresh else "未知", app.phase_label(member.phase) if member else "待状态")]
    rows += member_rows(app, app.selected_key)
    if app.selected_key:
        rows += ["本台结果："+app.receipts.get(app.selected_key, "尚无")]
    group = app.groups.get(app.model)
    if group:
        rows += ["主机发送时差%dus；反馈最大年龄%dus" % (group.start_send_skew_us, group.max_feedback_age_us)]
        if group.working_set_invalid:
            rows += ["工作集失效：检测到未登记/未知B，禁止新控制，请退出核对。"]
    if app.exiting:
        rows += ["退出等待：逐台d直接失能；不自动失能或使能。"]
    return rows


def footer(app):
    if app.release_started:
        return "释放通信中 / 不接纳新命令 / 物理结果未知"
    if app.view == "confirm":
        return "热键直接提交 | Esc返回"
    if app.view in ("help", "diagnostics", "parameters"):
        return "上下/PgUp/PgDn滚动 | Esc返回"
    if app.view == "review":
        return "目标校验后自动执行 | Esc撤销"
    if app.view == "edit":
        return (("Enter执行整组" if app.group_mode else "Enter执行本台") + " | Esc取消" if app.edit_kind in ("r", "p") else "Enter提交 | Esc取消")
    if not app.backend:
        if app.task:
            return "等待发现或通信资源交接；空格取消 | q退出"
        return "空格取消 | R重发现 | q退出"
    if app.exiting:
        return "Tab切型 上下切台 D采集B d失能 u释放未知通信"
    return "Tab型号 上下切台 r/p目标 s速度 i诊断 ?帮助"


def _write(grid, row, text, col=1, width=None):
    if 0 <= row < grid.rows:
        grid.put(row, col, fit(text, width or grid.cols-col-1))


def _paragraphs(grid, rows, top, bottom, left=1, width=None):
    width = width or grid.cols-left-1
    row = top
    for text in rows:
        for line in wrap_cells(text, width) or [""]:
            if row >= bottom:
                return row
            _write(grid, row, line, left, width)
            row += 1
    return row


def build_frame(app):
    grid = _build_frame(app)
    if app.cols >= 60 and app.rows >= 20:
        error = getattr(app, "settings_error", "") or getattr(app, "log_error", "") or app.native_error
        if error:
            if app.backend and app.view in ('main', 'exit', 'review_wait'):
                grid.put(app.rows-2, 0, fit(error, app.cols))
            else:
                _write(grid, app.rows-3, error)
    return grid


def _build_frame(app):
    grid = Grid(app.rows, app.cols, strict=False)
    mode = (group_identity(app) if app.group_mode else "单台 / %s" % identity(app.selected_key)) if app.backend else "发现"
    compact_list = app.backend and 80 <= app.cols < 110
    connection_tag = ({'connecting':' / 连接中', 'partial':' / 部分反馈', 'failed':' / 连接失败'}.get(app.connection_state, '') if compact_list else '')
    _write(grid, 0, "机身抬降 / " + mode + " / " + ("模拟" if app.mock else "真实设备") + connection_tag + ((" / 列表位置 " + ("mm" if app.model == 0 else "度")) if compact_list else ""))
    if app.debug_mode:
        _write(grid, 0, debug_notice(app))
    if app.backend and not compact_list and app.connection_state != 'ready' and app.view not in ('confirm','edit','help','review','diagnostics'):
        _write(grid, 1, '连接：'+app.connection_message.split('；')[0])
    if app.cols < 60 or app.rows < 20:
        from .render_views import recovery_frame
        return recovery_frame(app)
    bottom = app.rows-3
    _write(grid, bottom, "-"*(app.cols-2))
    _write(grid, app.rows-2, footer(app))
    _write(grid, app.rows-1, "空格 全部停止 | x 当前停止 | q 安全退出")
    if app.usb_settling.is_set():
        _write(grid, 1, "等待USB重新枚举")
        _write(grid, 3, "资源已销毁；等待结束后继续关闭或选择操作。")
        return grid
    if app.backend and app.view == 'edit' and not app.parameter_kind and app.edit_kind in ('r', 'p'):
        return draw_dashboard(app, editing=True)
    if app.view in ("confirm", "edit"):
        rows = page_rows(app)
        _write(grid, 1, rows[0])
        _write(grid, 2, "-"*(app.cols-2))
        _paragraphs(grid, rows[1:], 4, bottom)
        return grid
    if app.view in ("help", "review", "diagnostics", "parameters"):
        rows = page_rows(app)
        wrapped = [line for item in rows[1:] for line in (wrap_cells(item, app.cols-2) or [""])]
        page = bottom-3
        offset = min(app.page_scroll, max(0, len(wrapped)-page))
        _write(grid, 1, rows[0]+" [%d-%d/%d]" % (offset+1, min(offset+page, len(wrapped)), len(wrapped)))
        _write(grid, 2, "-"*(app.cols-2))
        _paragraphs(grid, wrapped[offset:], 3, bottom)
        return grid
    if not app.backend:
        rows = page_rows(app)
        _write(grid, 1, rows[0])
        _paragraphs(grid, rows[1:4], 3, 6)
        ids = app.candidate_ids[app.model]
        cursor = ids.index(app.cursor[app.model]) if app.cursor[app.model] in ids else 0
        room = max(1, bottom-10)
        start = max(0, cursor-room+1)
        _paragraphs(grid, [(" >" if i == app.cursor[app.model] else "  ")+("[选]" if i in app.working[app.model] else "[ ]")+" ID%d" % i for i in ids[start:start+room]], 6, bottom-4)
        _paragraphs(grid, ["状态："+app.message], bottom-3, bottom)
        return grid
    return draw_dashboard(app)


def _right(text, width):
    text = fit(text, width).rstrip()
    return ' '*max(0, width-_display_width(text))+text


def motor_identity(key):
    return '%s / ID%d' % ('AB'[key[0]], key[1])


def group_identity(app, keys=None):
    ids = [k[1] for k in keys] if keys else sorted(app.group_members[app.model])
    return '组选%s ID%s (%d台)' % ('AB'[app.model], ','.join(map(str, ids)) or '空', len(ids))


def group_parameter_rows(app, keys=None):
    """Read cached common values; distinct member values remain visibly mixed."""
    keys = tuple(keys) if keys is not None else tuple((app.model, i) for i in sorted(app.group_members[app.model]))
    if not keys:
        return ['组选为空；j选入，J全选；未提交任何设置或动作']
    def common(get, fmt):
        values = [get(k) for k in keys]
        if any(v is None for v in values):
            return '缓存未知'
        return fmt(values[0]) if all(v == values[0] for v in values) else '混合'
    unit = '度' if app.model else 'mm'
    rows = []
    if app.model == 0:
        rows += [('速度', common(lambda k: app.speeds.get(k), lambda v: '%g mm/s' % v), '[s]'),
                 ('加/减速', common(lambda k: (app.profiles[k].acceleration_mm_s2, app.profiles[k].deceleration_mm_s2) if k in app.profiles else None,
                                  lambda v: '%g/%g mm/s^2' % v), '[t]'),
                 ('比例', common(lambda k: app.effective[k].scale if k in app.effective else None, lambda v: '%g mm/转' % v), '[c]')]
    if app.model == 1:
        rows += [('Kp/Kd/扭矩', common(lambda k: (app.p65_tunings[k].kp, app.p65_tunings[k].kd, app.p65_tunings[k].torque_limit_nm) if k in app.p65_tunings else None, lambda v: '%g/%g/%gN·m' % v), '[k]')]
    if app.model == 1 and app.debug_mode:
        rows = [('Kp/Kd', common(lambda k: (app.p65_tunings[k].kp, app.p65_tunings[k].kd) if k in app.p65_tunings else None, lambda v: '%g/%g' % v), '[k]'), ('模式', b_mode_label(app, keys=keys), '[h]'), ('步进速度', common(lambda k: app.b_motion_modes[k].speed_deg_s if k in app.b_motion_modes else None, lambda v: '%g 度/s' % v), '[s]'), ('每帧步幅', common(lambda k: app.b_motion_modes[k].max_step_deg if k in app.b_motion_modes else None, lambda v: '%g 度' % v), '[w]'), ('软件限位', '关闭', ''), ('主机扭矩上限', '关闭', '')]
        return [fit(label, 12)+fit(value, 23)+hint for label, value, hint in rows]
    rows += [('范围', common(lambda k: (app.effective[k].minimum, app.effective[k].maximum) if k in app.effective else None,
                             lambda v: '[%g,%g] %s' % (*v, unit)), '[l]'),
             ('步长', common(lambda k: app.steps.get(k), lambda v: '%g %s' % (v, unit)), '[a]')]
    return [fit(label, 10)+fit(value, 25)+hint for label, value, hint in rows]


def parameter_rows(app, key):
    """Values are native readback, or explicitly labelled local manual input."""
    if app.group_mode:
        return group_parameter_rows(app)
    if key is None or key not in app.effective:
        return ['参数未知：等待本台原生配置缓存']
    cfg = app.effective[key]
    unit = 'mm' if key[0] == 0 else '度'
    rows = []
    if key[0] == 0:
        rows.append(('速度', '%g mm/s' % app.speeds[key], '[s]'))
        profile = app.profiles.get(key)
        rows += [('加速度', '%g mm/s^2' % profile.acceleration_mm_s2 if profile else '-- 待缓存', '[t]'),
                 ('减速度', '%g mm/s^2' % profile.deceleration_mm_s2 if profile else '-- 待缓存', '[t]'),
                 ('比例', '%g mm/转' % cfg.scale, '[c]')]
    rows += [('范围', '[%g,%g] %s' % (cfg.minimum, cfg.maximum, unit), '[l]'),
             ('步长', '%g %s' % (app.steps[key], unit), '[a]')]
    if key[0] == 1:
        native = app.native_positions.get(key)
        valid = native and native.valid and native.applicable and not app.native_fault
        tuning = app.p65_tunings.get(key)
        rows += [('Kp', '%g' % (tuning.kp if tuning else native.kp) if tuning or valid else '-- 缓存未知', '[k]'),
                 ('Kd', '%g' % (tuning.kd if tuning else native.kd) if tuning or valid else '-- 缓存未知', '[k]'),
                 ('主机扭矩', '%g N·m' % tuning.torque_limit_nm if tuning else ('%g N·m' % native.torque_limit_nm if valid else '-- 缓存未知'), '[k]')]
        if tuning:
            rows += [('量化Kp/Kd', '%g/%g' % (tuning.effective_kp, tuning.effective_kd), '')]
    if key[0] == 1 and app.debug_mode:
        rows = [('软件限位', '关闭', '' ) if label == '范围' else ('主机扭矩上限', '关闭', '') if label == '主机扭矩' else (label, value, hint) for label, value, hint in rows]
    if key[0] == 1 and app.debug_mode:
        mode = app.b_motion_modes.get(key)
        rows.insert(0, ('模式', b_mode_label(app, key), '[h]'))
        if mode:
            rows.insert(1, ('步进速度', '%g 度/s' % mode.speed_deg_s, '[s]'))
            rows.insert(2, ('每帧步幅', '%g 度' % mode.max_step_deg, '[w]'))
    label_width, value_width = (12, 23) if key[0] == 1 and app.debug_mode else (10, 25)
    return [fit(label, label_width)+fit(value, value_width)+key_hint for label, value, key_hint in rows]


def _dashboard_status(app, key):
    member = app.members.get(key)
    if not member:
        return '等待反馈'
    s = member.state
    fault = app.fault_statuses.get(key)
    if fault is not None and fault.transport_quarantined:
        return 'USB/CAN通信不可用 / 状态未知'
    if not s.online and s.error:
        return ('未采集/状态未知；'+app.b_capture_hint(key) if key[0] == 1 and not s.feedback_us and s.error == 2001 else
                '尚无设备反馈 / 状态未知（%d）' % s.error)
    if app.native_fault or not s.online or not s.fresh:
        return '上次/反馈过期/未知' if s.feedback_us else '等待反馈/未知'
    cfg = app.effective.get(key)
    if s.error:
        return error_text(s.error, 'motion' if cfg and cfg.motion_timed_out else None, s).split('；')[0]
    if s.fault or s.alarm:
        return fault_summary(app.fault_statuses.get(key), key[0])
    target = app.motion_targets.get(key)
    if target and target.get('state') in ('执行已提交', '执行结果待确认'):
        return '执行中/未确认到位'
    if key in app.parameter_pending or key in app.pending_actions:
        return '操作中'
    return '运动中' if s.moving else '保持' if s.enabled else '失能'


def _table_status(app, key):
    member = app.members.get(key)
    if not member:
        return '未知'
    state = member.state
    if app.native_fault or not state.online:
        return '待采集' if key[0] == 1 and not state.feedback_us and not app.native_fault and not (app.fault_statuses.get(key) and app.fault_statuses[key].transport_quarantined) else '未知'
    if not state.fresh:
        return '过期'
    if state.error or state.fault or state.alarm:
        return '故障'
    if app.motion_targets.get(key, {}).get('state') in ('执行已提交', '执行结果待确认'):
        return '执行中'
    return '运动中' if state.moving else '保持' if state.enabled else '失能'


def _target_value(app, key):
    target = app.motion_targets.get(key)
    draft = app.drafts.get(key) if app.group_mode else None
    if draft and (not target or key not in (app.executions.get(key[0]) or {}).get('keys', ())):
        return ('相对' if draft['relative'] else '')+'%g' % draft['value']
    if not target:
        return '无'
    value = target.get('absolute', target.get('value'))
    return (('相对' if target.get('relative') else '') if 'absolute' not in target else '')+'%g' % value


def draw_dashboard(app, editing=False):
    """120x32 follows approved v2; narrow layouts keep eight rows and actions.

    The legal 8+6 capacity uses a viewport, never a reduced work-set limit.
    P expands parameters once into the existing scrollable auxiliary surface.
    """
    grid = Grid(app.rows, app.cols, strict=False)
    def put(row, text):
        if 0 <= row < app.rows:
            grid.put(row, 0, fit(text, app.cols))
    keys = [(m, ident) for m in (0, 1) for ident in sorted(app.working[m])]
    selected = app.edit_key if editing else app.selected_key
    mode = group_identity(app) if app.group_mode else '单台'
    put(0, (fit('机身抬降 / '+('B调试 / ' if app.debug_mode else '')+mode,59) if app.cols >= 120 else '机身抬降 / '+('B调试 / ' if app.debug_mode else '')+mode+'   ')+'A %d台 | B %d台' % (len(app.working[0]), len(app.working[1])))
    wide = app.cols >= 120 and app.rows >= 32
    if wide:
        put(1, 'A PMP4010   B P65MAX-S'+(' / 模拟' if app.mock else ''))
        head_row, first_row, table_room, control_top = 3, 5, 8, 15
        widths = (16, 22, 22, 20)
    else:
        head_row, first_row, table_room, control_top = 1, 2, 8, 11
        widths = (12, 17, 17, max(8, app.cols-49)) if app.cols >= 80 else (11, 14, 15, 17)
    if app.debug_mode:
        put(1, debug_notice(app))
        if not wide:
            head_row, first_row, table_room = 2, 3, 7
    cursor = keys.index(selected) if selected in keys else 0
    start = getattr(app, 'table_start', 0)
    if cursor < start:
        start = cursor
    if cursor >= start+table_room:
        start = cursor-table_room+1
    start = max(0, min(start, max(0, len(keys)-table_room)))
    app.table_start = start
    heading = '   '+fit('型号 / ID', widths[0])+fit('反馈位置', widths[1])+fit('反馈实速', widths[2])+fit('状态 / 草稿' if app.group_mode else '状态', widths[3])
    if wide:
        heading += '位置目标'
    if app.debug_mode:
        debug_widths = (10, 12, 12, 11, max(12, app.cols-48))
        heading = '   '+''.join(fit(label, width) for label, width in zip(('型号/ID','请求目标','反馈位置','反馈-请求','Kp/Kd 模式'), debug_widths))
    put(head_row, heading)
    if wide:
        put(4, '-'*(app.cols-4))
    for row, key in enumerate(keys[start:start+table_room], first_row):
        m = app.members.get(key)
        state = m.state if m else None
        unit = '度' if key[0] else 'mm'
        # Stale numbers are retained only with an explicit old-value marker.
        has_value = state and (state.fresh and state.online or state.feedback_us)
        fresh = state and state.fresh and state.online and not app.native_fault
        old = '' if fresh else '旧'
        pos = old+'%.2f %s' % (state.position, unit) if has_value else '-- '+unit
        vel = old+'%.2f %s/s' % (state.velocity, unit) if has_value else '-- '+unit+'/s'
        mark = ('>' if key == selected else ' ')+('*' if app.group_mode and key[1] in app.group_members[key[0]] and key[0] == app.model else ' ')+' '
        status = _table_status(app, key)
        if app.group_mode and key[0] == app.model:
            draft = app.drafts.get(key)
            target = app.motion_targets.get(key)
            status = ('草稿 '+_target_value(app, key)) if draft and not target else {'完成已确认':'完成','执行失败':'失败','结果未知':'未知','执行已提交':'执行中','执行结果待确认':'执行中'}.get(target.get('state'),status) if target else status
        text = mark+fit(motor_identity(key), widths[0])+_right(pos, widths[1])+_right(vel, widths[2])+fit('  '+status, widths[3])
        if wide:
            text += _target_value(app, key)+((' '+unit) if _target_value(app, key) != '无' else '')
        if app.debug_mode:
            requested, quantized, error = precision_values(app, key)
            tuning = app.p65_tunings.get(key)
            values = (motor_identity(key), ('%.4f' % requested) if requested is not None else '未发目标',
                      (old+'%.4f' % state.position) if has_value else '未知',
                      ('%+.4f' % error) if error is not None else '未知',
                      (('%g/%g' % (tuning.kp, tuning.kd)) if tuning else '--') + (' '+('步进' if app.b_motion_modes[key].mode else '原生') if key in app.b_motion_modes else ' 未知') if key[0] == 1 else '--')
            text = mark+''.join(fit(value, width) for value, width in zip(values, debug_widths))
        put(row, text)
    if not keys:
        put(first_row, '尚未加入电机')
    if len(keys) > table_room:
        put(first_row+table_room, '电机表 %d-%d/%d；上下自动滚动' % (start+1, min(start+table_room, len(keys)), len(keys)))
    member = app.members.get(selected)
    state = member.state if member else None
    model = selected[0] if selected else app.model
    unit = '度' if model else 'mm'
    status = _dashboard_status(app, selected)
    obj = motor_identity(selected) if selected else '尚未选择电机'
    object_mode = (group_identity(app, app.edit_keys if editing else None) if app.group_mode else obj)+'  '+(b_mode_label(app, keys=app._control_keys()) if model and app.group_mode else b_mode_label(app, selected) if model else '位置控制')
    put(control_top, fit(object_mode,47)+status.replace('/',' | ') if wide else object_mode+'  |  '+status)
    current = ('%.4f %s' % (state.position, unit) if state and state.online and state.fresh and not app.native_fault else
               '上次 %.4f %s' % (state.position, unit) if state and state.feedback_us else '-- '+unit)
    target = _target_value(app, selected) if selected else '无'
    params = parameter_rows(app, selected)
    if app.exiting:
        put(control_top+1, '当前 '+current+'  目标 '+target+(' '+unit if target != '无' else ''))
        put(control_top+2, '[d]当前台失能  [D]全部B失能采集')
        put(control_top+3, '上下/Tab切台；承托负载后操作')
        put(control_top+4, '通信关闭不表示停止或机械制动')
        put(control_top+5, '[x]当前停  [空格]全部停止  [u]未知释放')
    elif editing:
        put(control_top+1, ('[r] 相对目标' if app.edit_kind == 'r' else '[p] 绝对目标')+' 输入：'+app.editor+'_ '+unit)
        preview = ('整组同一相对增量；各台从自身当前坐标计算目标' if app.edit_kind == 'r' else ('整组同一绝对目标；B协议编码范围有效' if app.debug_mode and app.model == 1 else '整组同一绝对目标；逐台校验各自范围')) if app.group_mode else preview_target(app.editor, app.edit_kind == 'r', state, unit)
        put(control_top+2, preview or '输入有限数值；Esc取消，当前对象锁定')
        if app.group_mode:
            group_params = group_parameter_rows(app, app.edit_keys or None)
            shown = [group_params[0], group_params[3]] if app.model == 0 and len(group_params) >= 4 else group_params[:1]
            put(control_top+3, '共同 '+' / '.join(' '.join(row.split()) for row in shown))
        else:
            put(control_top+3, '当前 '+current+('；B软件限位关闭' if app.debug_mode and model == 1 else '；范围 '+('[%g,%g]' % (app.effective[selected].minimum, app.effective[selected].maximum) if selected in app.effective else '未知')))
        put(control_top+4, ('Enter执行整组；B限位关闭，保留编码范围' if app.debug_mode and model == 1 else 'Enter执行整组同一目标；各台独立限位') if app.group_mode else 'Enter执行本台；原生校验后仅执行一次')
    elif wide:
        left = {2:'位置', 4:fit('当前角度' if model else '当前位置', 12)+current,
                5:fit('目标角度' if model else '目标位置', 12)+target+(' '+unit if target != '无' else ''),
                8:'[p] 绝对目标  [r] 相对目标', 10:'[f] 正向      [b] 反向'}
        middle = {2:'参数', **{i+4:text for i,text in enumerate(params)}}
        right = {2:'设备操作', 4:'[e] 使能', 5:'[d] 失能', 7:'[v] '+('清错并重新使能' if model else '手动清错'), 9:'[m] 机械零'}
        if not model:
            right[10] = '[n] 改ID'
        for i in range(2, 12):
            put(control_top+i, fit(left.get(i,''), 37)+' | '+fit(middle.get(i,''),43)+' | '+fit(right.get(i,''),34))
    else:
        put(control_top+1, '当前 '+current+'  目标 '+target+(' '+unit if target != '无' else ''))
        put(control_top+2, '[p]绝对 [r]相对 [f]正向 [b]反向')
        if app.rows >= 24:
            if app.group_mode:
                compact = [' '.join(row.split()) for row in params]
                put(control_top+3, '共同：'+(' / '.join(compact[:2])))
                put(control_top+4, ' / '.join([compact[3], compact[4], compact[2]]) if len(compact) >= 5 else ' / '.join(compact))
            elif model:
                native = app.native_positions.get(selected)
                tuning = app.p65_tunings.get(selected)
                gain = ('Kp%g Kd%g' % (tuning.kp, tuning.kd) if tuning and not app.native_fault else
                        'Kp%g Kd%g' % (native.kp,native.kd) if native and native.valid and not app.native_fault else 'Kp/Kd 缓存未知')
                put(control_top+3, '[k]'+gain+'  [a]步长%g%s' % (app.steps.get(selected,0),unit))
                cfg = app.effective.get(selected)
                put(control_top+4, '[l]范围[%g,%g]%s' % (cfg.minimum,cfg.maximum,unit)+(' 扭矩%gN·m' % app.p65_tunings[selected].torque_limit_nm if selected in app.p65_tunings else '') if cfg else '范围缓存未知')
            else:
                profile = app.profiles.get(selected)
                accel = '%g/%g' % (profile.acceleration_mm_s2,profile.deceleration_mm_s2) if profile else '缓存未知'
                put(control_top+3, '[s]%gmm/s [a]步%gmm [t]加/减%s' % (app.speeds.get(selected,0),app.steps.get(selected,0),accel))
                cfg = app.effective.get(selected)
                put(control_top+4, '[l]范围[%g,%g]mm  [c]%gmm/转' % (cfg.minimum,cfg.maximum,cfg.scale) if cfg else '范围/比例缓存未知')
            action_row = control_top+5
        else:
            action_row = control_top+3
        put(action_row, '[e]使能 [d]失能 [v]'+('清错并使能' if model else '手动清错'))
        put(action_row+1, '[m]机械零'+(' [n]改ID' if not model else '')+'  [P]完整参数')
    if app.debug_mode and model == 1 and not editing and not app.exiting:
        tuning = app.p65_tunings.get(selected)
        gains = 'Kp%g Kd%g' % (tuning.kp, tuning.kd) if tuning else 'Kp/Kd缓存未知'
        if not wide:
            put(control_top+2, '[h]'+b_mode_label(app, keys=app._control_keys())+' [k]'+gains)
            if app.rows >= 24:
                put(control_top+4, b_step_summary(app, selected))
            else:
                put(control_top+4, '[s]步进速度 [w]每帧步幅 [P]完整参数')
    result = app.settings_error or app.log_error or app.native_error or app.message or '暂无动作结果'
    if app.exiting:
        result = app.settings_error or app.exit_message or app.exit_action_message or result
    put(app.rows-2, result)
    controls = ('Enter执行整组' if app.group_mode else 'Enter执行本台')+' Esc取消' if editing else '上下选台 Tab切型 g组控 j选 J全选 i诊断 ?帮助'
    if app.cols >= 100:
        controls += ' | 空格 全部停止 x本台停 q退出'
    else:
        controls = ('Enter提交 Esc取消' if editing else '上下/Tab选台 g组控 P参数')+' | 空格 全部停止 x停 q退出'
    if app.exiting:
        controls = '上下/Tab选台 d失能 D采集 | 空格全停 x停 q退出'
    put(app.rows-1, controls)
    return grid
