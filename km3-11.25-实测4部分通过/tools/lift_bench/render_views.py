"""纯 Grid 渲染：仅消费状态，不读取 ABI、文件、USB 或时钟。"""
from __future__ import annotations
import math
from tui import Grid, fit, _display_width, sanitize
from .abi import (REVIEW_REL, REVIEW_ABS, DISABLE, RESET, ENABLE_WITH_CAPTURE,
                  MECHANICAL_ZERO, MECHANICAL_ZERO_WITH_CAPTURE)
from .errors import error_text, explain_message, fault_summary, device_error_text


def wrap_cells(text, width):
    """共享计宽/净化规则下的中文段落；保证不切半个字。"""
    if width <= 0:
        return []
    lines, row, used = [], "", 0
    for ch in sanitize(str(text), strict=False, wide=True):
        cell = _display_width(ch)
        if used + cell > width:
            lines.append(row)
            row, used = "", 0
        row += ch
        used += cell
    return lines + ([row] if row else [])


def _write(grid, y, x, text, width=None):
    if 0 <= y < grid.rows:
        grid.put(y, x, fit(text, max(0, grid.cols-x-1 if width is None else width)))


def _lines(grid, lines, top, left=1, width=None, bottom=None):
    bottom = grid.rows if bottom is None else bottom
    for y, line in enumerate(lines, top):
        if y >= bottom:
            break
        _write(grid, y, left, line, width)


def _joined(items, width):
    out = ""
    for item in items:
        nxt = (out + "   " if out else "") + item
        if _display_width(nxt) > width:
            break
        out = nxt
    return out


def status(s):
    if s is None:
        return "等待反馈"
    if not s.online:
        return "未采集/状态未知" if not s.feedback_us else "离线/未知"
    return "在线" if s.fresh else "反馈过期/未知"


def enable_label(s):
    if not s.online and not s.feedback_us:
        return "使能状态未知"
    if not s.fresh:
        return "上次观测使能" if s.enabled else "上次观测失能"
    return "已使能" if s.enabled else "未使能"


def speed_setting(app):
    if app.axis:
        return "原生位置 / 不提供限速"
    return "设速 %g mm/s" % app.speed[0]


def motion_labels(app, i):
    """Separate host trajectory from feedback; preserve raw numeric velocity."""
    s, m = app.snaps[i], app.motions[i]
    p65 = m if i == 1 and m and m.applicable else None
    if i == 0:
        # Motion ABI's P65 fields are inapplicable to the PMMP axis.
        trajectory = "运动/轨迹反馈" if s and s.moving else "无运动反馈"
    else:
        trajectory = ("轨迹在途" if p65.trajectory_active else "无轨迹在途") if p65 else "轨迹状态未知"
    if not s or not s.fresh:
        observed = "运动状态未知"
    elif p65 and p65.stationary_observed and not p65.trajectory_active:
        observed = "位置稳定/保持"
    elif (p65.feedback_motion if p65 else s.moving):
        observed = "有速度反馈"
    elif s.velocity == 0:
        observed = "零速度反馈/保持"
    else:
        observed = "观测状态未知"
    return trajectory, observed


def review_rows(app):
    s = app.snaps[app.axis]
    if not s or not s.review_ready:
        return ["当前轴无可执行审阅；请重新输入目标"]
    if app.axis:
        return ["已审阅角度目标 %.4f 度" % s.review_target,
                "一次最终角度目标；Vcmd=0，不提供原生限速或ETA"]
    # Never substitute the mutable setting when the ABI lacks a frozen value.
    frozen = getattr(s, "review_input_speed", None)
    rows = ["已审阅位置目标 %.4f mm" % s.review_target,
            "冻结速度 %s mm/s / 线速度 %.4f mm/s" % ("未知" if frozen is None else "%g" % frozen, s.review_speed),
            "电机单位 %.6f / 预计 %.2f 秒" % (s.review_motor_units, s.review_seconds)]
    profile = app.profile_reviews.get((0, app.settings['node_a']))
    if profile is not None and profile.ready:
        rows += ['冻结加/减 %g/%g mm/s²；6083=%d 6084=%d U/s²' %
                 (profile.acceleration_mm_s2, profile.deceleration_mm_s2,
                  profile.acceleration_units_s2, profile.deceleration_units_s2)]
    return rows


def detail(app):
    i, s = app.axis, app.snaps[app.axis]
    unit = "mm" if i == 0 else "度"
    identity = app.settings["joint_b" if i else "node_a"]
    head = "B P65协议兼容关节 ID%s" % (identity or "待发现") if i else "A CANopen 节点%s / 402兼容" % (identity or "待发现")
    if s is None:
        return [head, "等待驱动状态；当前数值未知"]
    if i == 1 and not s.online and not s.feedback_us:
        fault = app.fault_statuses[i]
        unavailable = bool(fault is not None and fault.transport_quarantined)
        return [head, "USB/CAN通信不可用；设备状态未知" if unavailable else
                "未采集/状态未知；"+app.startup_capture_hint(),
                "位置/速度/使能状态未知；本会话尚无反馈。",
                error_text(s.error, snapshot=s) if s.error else "等待本次请求的实际反馈",
                *diagnostic_rows(app), *app.parameter_detail_rows((i, identity))]
    trajectory, motion = motion_labels(app, i)
    host_busy = s.busy or (i == 0 and app.motions[i] and app.motions[i].host_action_active)
    source = next((source for identity, source in app.candidates[i] if identity == app.settings["joint_b" if i else "node_a"]), "未记录（仅测试或旧调用）")
    rows = [head, status(s) + "  " + ("反馈新鲜" if s.fresh else "保留上次观测") + "  " + ("P65MAX-S" if i else "PMMP4010B") + "驱动(按配置)", "来源 " + source,
            ("角度" if i else "位置") + "  %12.4f %s" % (s.position, unit),
            "速度  %12.4f %s/s" % (s.velocity, unit),
            enable_label(s) + "  " + motion,
            "故障 %s  主机提示 %s" % ("有" if s.fault else "无", "待确认(!)" if s.alarm else "无"),
            error_text(s.error, snapshot=s) if s.error else "错误码 0：无主机错误",
            "轨迹：" + trajectory + " / " + ("轴线程处理请求" if host_busy else "无主机操作"),
            "步长 %g %s / " % (app.step[i], unit) + speed_setting(app),
            explain_message(app.mechanical_result[i])]
    rows += diagnostic_rows(app)
    rows += app.parameter_detail_rows((i, identity))
    fault = app.fault_statuses[i]
    if fault is not None:
        rows += [fault_summary(fault, i),
                 '设备缓存 valid%d fresh%d Fault%d warning%d 活动报警%d 禁止运动%d' %
                 (fault.valid, fault.fresh, fault.device_fault, fault.warning, fault.active_alarm, fault.motion_blocked),
                 '状态字6041:00=0x%04X 错误寄存器1001:00=0x%02X' % (fault.statusword, fault.error_register),
                 ('历史'+device_error_text(fault.last_device_error) if i == 0 else '设备故障位原码0x%X' % fault.fault_bits)]
    rows += [app.clear_result[i]] if app.clear_result[i] else []
    if i == 1:
        rows += ["位置稳定只表示连续反馈观测，不代表物理制动；速度保留原始值。"]
    if s.review_ready:
        rows += ["", *review_rows(app)]
    return rows


def diagnostic_rows(app):
    """Keep special command uncertainty independent of ordinary feedback freshness."""
    if app.axis != 1:
        return []
    d = app.diagnostics[1]
    if d is None or not d.applicable:
        return ["状态诊断未知 / 命令结果未知", "等待驱动诊断缓存"]
    policy = {0: "严格匹配", 1: "状态观测"}.get(d.special_reply_policy, "策略未知")
    command = {0: "尚无特殊命令", 1: "FC", 2: "FD", 3: "采集FD", 4: "EF"}.get(d.special_command, "特殊命令")
    phase = {0: "已受理", 1: "已发送待结果", 2: "匹配确认", 3: "失败", 4: "命令结果未知"}
    result = command if not d.special_command else command + " " + phase.get(d.special_phase, "命令结果未知")
    source = {0: "尚无", 1: "MSGID0", 2: "匹配回包", 3: "特殊回包"}.get(d.special_observation_source, "未知")
    capture = {1: "采集FD待结果 | ", 2: "采集FD匹配 | ", 3: "采集FD失败 | ", 4: "采集FD未知 | "}.get(d.capture_disable_phase, "")
    retained = app.zero_operations[1]
    if retained and retained.operation_seq:
        labels = {0: "受理", 1: "已发送", 2: "确认", 3: "失败", 4: "结果未知"}
        fd = labels.get(retained.fd_phase, "未知") if retained.fd_admitted else "未准入"
        ef = labels.get(retained.ef_phase, "未知") if retained.ef_admitted else "未准入"
        receipt = "机械零#%d FD%s / EF%s%s" % (retained.operation_seq, fd, ef,
                    " / 零位已读回" if retained.zero_readback_confirmed else "")
    else:
        receipt = capture + "最近特殊观测 " + source + (" MID0x%04X" % d.special_observation_msgid if d.special_observation_count else "")
    return [policy + " | " + result, receipt]


def settings_rows(app):
    c = app.settings
    rows = ["设置 / 参数审阅  (Esc 返回)",
            "模拟模式：一块卡、两个通道" if app.mock else "真实模式：一块 USBCANFD-2",
            "真实序列号：" + c["serial"] if c["serial"] else "未登记序列号，按唯一设备绑定",
            "A PMMP4010B驱动(按配置)：SDK channel %s  ID%s" % (c["channel_a"], c["node_a"] or "待发现"),
            "B P65MAX-S驱动(按配置)：SDK channel %s  ID%s" % (c["channel_b"], c["joint_b"] or "待发现"),
            "物理口/SDK 通道未经核实，以回包来源确认",
            "A mm/转 %g（未校准）" % c["mm_per_rev"],
            "A 行程 [%g, %g] mm；B [%g, %g] 度" % (c["min_mm"], c["max_mm"], c["min_deg"], c["max_deg"]),
            "B 配置输入 Kp=%g Kd=%g；原生位置无原生限速" % (c["kp"], c["kd"]),
            "B 扭矩门限 %g N*m" % c["torque_limit_nm"],
            "B实测超速不触发停机；无原生限速或内部profile证明"]
    if app.backend:
        rows += ["", "a 点动步长   s 运动速度   c A 比例标定",
                 app.profile_summary((0, c["node_a"])),
                 "t 设置本台A轨迹加速度,减速度；n 修改电机ID",
                 "z 会话软件零点   d 直接失能",
                 "v 受限故障复位   m 机械设零",
                 "A 设速 mm/s；比例只用于原生电机单位换算",
                 "B s不提供限速；反馈实速仅为观测",
                 "坐标/比例改变后，请重新核对当前软件范围；驱动器607D仍独立有效。",
                 "Kp/Kd 与行程需安全退出后修改，运行中只读"]
    else:
        rows += ["", "4/5 A下/上限  6/7 B下/上限",
                 "c mm/转  k Kp  j Kd  t 扭矩",
                 "启动ID仅绑定偏好，不写电机；真实改ID须n独立操作",
                 "ID 只能选 已发现候选，不靠配置猜测"]
    return rows


def help_rows(app):
    return ["操作帮助  (Esc / ? 返回)", "",
            "选择  Tab / 1 / 2 选择电机；方向键切换",
            "使能  e 保持使能；B过期先承托再直接采集",
            "点动  f/b 正反点动；a 输入步长",
            "目标  r/p 相对/绝对；A位移mm，B角度（度）",
            "      Enter 提交目标；A冻结速度，B原生位置",
            "组动  --multi中g选组，目标Enter整组执行",
            "停止  空格任何页面全部停止；x 当前停止",
            "设置  s仅A速度mm/s；B原生位置不提供限速；g 参数页",
            "      t 本台A轨迹加速度,减速度（mm/s²）；默认50,50",
            "      本台配置确认后，下一次运动时应用；旧目标失效",
            "      仅正常PP轨迹；QuickStop按605A，本工具不改策略",
            "改ID  n 输入新ID，Enter直接提交；A独占总线，保存全部参数",
            "      断电重上电生效，关闭后重新发现；不自动重试",
            "      B改ID请用厂家上位机核对；本工具未提供命令",
            "      改速使两轴旧审阅失效；运行轨迹不变",
            "      B 实测超速不触发停机；无原生限速或内部profile证明",
            "零点  z 会话软件零点；c A比例标定",
            "高危  m 机械设零；A方式35、B FD采集后单次EF",
            "      B需承托：必要时FD断线圈，成功后保持失能",
            "      EF不能确认不重试；e/!由操作者另行决定",
            "清错  v当前台手动清错：A保持失能，B重新使能",
            "      成功后同时确认本台主机提示；失败不重试",
            "      机械零点掉电保持须断电复验",
            "      上述热键直接提交一次",
            "报警  ! 仅确认主机提示，不清电机报警或通信隔离",
            "超时  检查电机报警及行程；未到位不等于已停止",
            "清错  v → y；A保持失能，B清错并重新使能",
            "发现  R 重新发现；Tab选类型，上下选ID，Enter确认",
            "退出  q / Ctrl-C 请求全停并等待安全关闭守卫",
            "      B仍使能时保持线程继续；d直接失能",
            "      普通关闭由驱动的新鲜反馈及失能守卫决定",
            "      满足原生资源边界，u直接释放通信",
            "      此方式保留停止/命令结果未知，退出后查日志"]


def preview_target(text, relative, state, unit):
    """Only estimate from a finite input and a fresh online observation."""
    try:
        value = float(text)
        position = float(state.position)
    except (TypeError, ValueError, AttributeError, OverflowError):
        return None
    if not state.online or not state.fresh or not math.isfinite(value) or not math.isfinite(position):
        return None
    absolute = position + value if relative else value
    if not math.isfinite(absolute):
        return None
    if relative:
        return "相对输入 %g %s / 预计绝对目标 %g %s" % (value, unit, absolute, unit)
    return "绝对目标 %g %s" % (absolute, unit)


def _action_content(app):
    if app.parameter_kind and app.view in ("edit", "confirm"):
        return app.parameter_rows()
    if app.view == "edit":
        labels = {REVIEW_REL: "相对角度（度）" if app.axis else "相对位移（mm）", REVIEW_ABS: "绝对角度（度）" if app.axis else "绝对位置（mm）", "step": "角度步长（度）" if app.axis else "位移步长（mm）", "speed": "线速度 mm/s" if app.axis == 0 else "原生位置不提供限速", "calibrate": "mm/电机转（未校准）"}
        if isinstance(app.edit_action, tuple):
            from .app import _STARTUP_LABELS
            label = _STARTUP_LABELS[app.edit_action[1]]
        else:
            label = labels.get(app.edit_action, "数值")
        identity = app.settings["joint_b" if app.axis else "node_a"]
        unit = "度" if app.axis else "mm"
        lo, hi = ((app.settings["min_deg"], app.settings["max_deg"]) if app.axis else
                  (app.settings["min_mm"], app.settings["max_mm"]))
        rows = ["[%s] ID%s / 输入 %s" % ("AB"[app.axis], identity, label),
                app.editor + "_", speed_setting(app),
                "范围 [%g, %g] %s" % (lo, hi, unit)]
        if app.edit_action in (REVIEW_REL, REVIEW_ABS):
            preview = preview_target(app.editor, app.edit_action == REVIEW_REL, app.snaps[app.axis], unit)
            if preview and not app.native_error:
                rows += [preview]
        if app.edit_action == "speed":
            rows += ["",
                     "仅用于下次新审阅目标；正在运行的轨迹不变。",
                     "提交后两轴旧审阅失效，双轴目标须全部重审。",
                     "A 上限由电机 607F/6080 的新目标审阅检查。" if not app.axis else
                     "B原生位置不提供限速；s仅适用于A"]
        if app.edit_action == "calibrate":
            rows += ["坐标/比例改变后，请重新核对当前软件范围；驱动器607D仍独立有效。"]
        return rows
    if app.view in ("confirm", "mechanical"):
        axis = app.confirm_axis if app.confirm_axis is not None else app.axis
        identity = app.settings["joint_b" if axis else "node_a"]
        if app.confirm_action == "release_unknown":
            rows = ["释放通信并退出 / 结果未知", "对象：[A] ID%d / [B] ID%d" % (app.settings["node_a"], app.settings["joint_b"]),
                    "仅释放通信，准入边界由原生核验。", "不会补发 FD，也不会证明物理静止或制动。", "可能仍使能或运行；不追加帧，结果仍未知。", "确认后等待通信线程结束，再恢复终端。"]
        elif app.confirm_action == ENABLE_WITH_CAPTURE:
            rows = ["P65 启用前采集 / 实际后果", "将先发一次 FD 失能采集新状态，线圈会断开。", "失能后无制动，负载可能下落。", "新鲜失能状态满足安全守卫后才 FC 使能保持。", "采集失败不使能、不自动重试。"]
        elif app.confirm_action == MECHANICAL_ZERO_WITH_CAPTURE:
            rows = ["B P65 / [B] ID%d 机械零点：FD采集 → 单次EF" % identity,
                    "当前位置设为机械零；不执行目标角度0。",
                    "必要时FD断线圈；过程不自动重试。",
                    "无制动，负载可能下落！",
                    "安全失能后单次EF；保持失能不运动。",
                    "EF不能确认不重试；掉电保持待验证。",
                    "两轴旧审阅失效；不自动使能/确认报警。"]
        elif app.confirm_action == MECHANICAL_ZERO:
            rows = (["A PMMP / 机械设零（方式35）", "将当前位置设为机械原点。",
                     "流程会切换模式并短暂使能，完成后失能。",
                     "",
                     "旧坐标与两轴旧审阅失效。",
                     "完成只表示零点读回；掉电保持需断电复验。"] if not app.axis else
                    ["B P65 / 机械角度零位 EF", "将当前位置设为机械角度零位，改变坐标。",
                     "实际失能状态仍由设备反馈核验。",
                     "旧角度与两轴旧审阅失效；不执行目标角度0。",
                     "EF 持久行为须断电复验，不表示已保存。"])
        elif app.confirm_action == RESET:
            rows = (["A 手动清错 / [A] ID%d" % identity,
                     "清除本台设备报错，完成后保持失能。",
                     "成功后同时确认本台主机提示；不自动重新使能。"] if axis == 0 else
                    ["B 清错并重新使能 / [B] ID%d" % identity,
                     "发送一次FC恢复，成功后电机重新使能。",
                     "并确认本台主机提示；不发送FD/EF，不自动重试。"])
        else:
            rows = [("失能确认" if app.confirm_action == DISABLE else "受限故障复位确认") + " / [%s] ID%d" % ("AB"[axis], identity), "失能后无制动，负载可能下落" if app.confirm_action == DISABLE and axis == 1 else "实际设备状态仍由反馈核验", "操作对象已锁定；切轴须先 Esc 取消。"]
        if app.confirm_action in (MECHANICAL_ZERO, MECHANICAL_ZERO_WITH_CAPTURE):
            rows += ["坐标/比例改变后，请重新核对当前软件范围；驱动器607D仍独立有效。"]
        if app.confirm_action not in ("release_unknown",):
            rows.insert(1, "对象：[%s] ID%s" % ("AB"[axis], identity))
            if app.backend:
                unit = "度" if axis else "mm"
                lo, hi = ((app.settings["min_deg"], app.settings["max_deg"]) if axis else (app.settings["min_mm"], app.settings["max_mm"]))
                rows.insert(2, ("原生位置 / " if axis else "设速 %g mm/s / " % app.speed[axis])+"范围 [%g, %g] %s" % (lo, hi, unit))
        return rows
    if app.view == "review_wait":
        return ["生成审阅中；尚未执行运动"]
    if app.view == "review":
        return ["角度目标审阅 / 尚未执行" if app.axis else "位置目标审阅 / 尚未执行",
                speed_setting(app), "", *review_rows(app)]
    if app.exiting:
        if app.release_started:
            return ["释放通信 / 结果未知", "等待通信线程结束；已停止接纳新命令。", "停止状态与未确认命令结果仍未知。"]
        rows = ["退出 / 等待关闭守卫", app.exit_message or "B仍使能时保持线程继续运行。", "切 B，d 直接失能。"]
        if app.release_eligible():
            rows += ["u 直接释放通信并退出 / 结果未知"]
        return rows + [app.exit_action_message or "空格/x 仍可请求停止。"]
    return []


def action_rows(app, include_controls=True):
    """线性模式需要完整操作说明；Grid 统一在底栏显示。"""
    rows = _action_content(app)
    if include_controls and rows:
        rows += ["", _footer(app), "空格 全部停止 | x 当前停止 | q 安全退出"]
    return rows


def _discovery_actions(app):
    """唯一可用动作来源在状态机；渲染层不推断准入条件。"""
    return app.discovery_allowed_actions()


def _discovery_state(app):
    snap = app.discovery_snap
    if app.usb_settling.is_set():
        return "等待USB重新枚举"
    if app.discovery_cancelled and app.discovery_state not in ("cancelled", "error"):
        return "正在取消 / 等待关闭"
    if app.discovery_state == "loading":
        return "正在打开发现通道"
    if snap and snap.phase == 5:
        return "发现失败 / " + error_text(snap.error)
    return {"idle": "等待自动发现", "scanning": "发现中", "closing": "正在关闭发现资源",
            "results": "发现完成 / 候选待核对", "error": "发现失败",
            "cancelled": "发现已取消"}.get(app.discovery_state, "等待发现状态")


def _axis_discovery_state(app, i):
    snap = app.discovery_snap
    if not snap:
        return "等待扫描" if i == 0 else "等待观察"
    complete = snap.a_complete if i == 0 else snap.b_complete
    if i == 0:
        if complete:
            return "扫描结束"
        if snap.active_node_a > 0:
            return "正在扫描 ID%d" % snap.active_node_a
        return "等待扫描" if snap.phase == 1 else "扫描结束 / 等待"
    return "观察结束" if complete else ("一次失能已请求 / 正在等待状态" if snap.probe_sent else "等待自动全通道FD发现")


def _candidate_rows(app, i, width, limit):
    candidates, selected = app.candidates[i], app.selected_ids[i]
    if not candidates:
        return ["尚未观测到候选", "无回包不等于无设备"]
    cursor = app.candidate_cursor[i]
    index = next((k for k, value in enumerate(candidates) if value[0] == cursor), 0)
    start = min(max(0, index - (limit-1)//2), max(0, len(candidates)-limit))
    rows = []
    for identity, source in candidates[start:start+limit]:
        marker = "> " if app.axis == i and identity == cursor else "  "
        rows.append(marker + "ID%d%s" % (identity, "  已选候选" if selected == identity else "  待选择"))
        # Sources are evidence, not a claim of readiness or a disable ACK.
        rows.extend(wrap_cells("来源 " + source, width)[:2])
    return rows


def _discovery_next(app):
    actions = _discovery_actions(app)
    snap = app.discovery_snap
    if app.usb_settling.is_set():
        return ["等待USB重新枚举；暂不能重新发现或打开控制。"]
    if (snap and snap.phase == 5) or app.discovery_state == "error":
        rows = ["本次发现失败；候选仅保留为回包证据，不能打开控制。"]
        if app.message and "错误码" not in _discovery_state(app):
            rows += [app.message.replace("native", "驱动")]
        return rows
    if app.discovery_cancelled or app.discovery_state == "closing":
        return ["等待在途调用结束及资源关闭；关闭前不能打开控制。"]
    if "open" in actions:
        return ["核对两轴已选候选后可打开控制；候选不代表已使能或机械安全。"]
    if "select" in actions:
        return ["仍有 ID 未选或未知；先核对当前类型的候选。", "候选仅是回包证据，不代表控制就绪。"]
    if app.discovery_state == "cancelled":
        return ["发现已取消；未知 ID 不可绑定。"]
    return ["A只读扫描；B自动全通道FD发现，不自动重试。",
            "一次失能已请求不等于ACK；无回包不等于无设备。" if snap and snap.probe_sent else "等待FD请求；无回包不等于无设备。"]


def discovery_rows(app):
    """线性输出复用同一信息，不将界面布局混入状态机。"""
    rows = ["自动发现电机 / " + _discovery_state(app)]
    for i in (0, 1):
        rows += [("A CANopen" if i == 0 else "B P65协议兼容关节") + " / " + _axis_discovery_state(app, i)]
        rows += _candidate_rows(app, i, max(58, app.cols-2), 3)
    return rows + ["下一步", *_discovery_next(app)]


def _rule(grid, y, label="", left=1, width=None):
    width = grid.cols-2 if width is None else width
    prefix = (label + " ") if label else ""
    _write(grid, y, left, prefix + "-"*max(0, width-_display_width(prefix)), width)


def _paragraphs(grid, rows, top, bottom, left=1, width=None):
    width = grid.cols-2 if width is None else width
    for text in rows:
        for line in wrap_cells(text, width) or [""]:
            if top >= bottom:
                return top
            _write(grid, top, left, line, width)
            top += 1
    return top


def _discovery_panel(grid, app, i, top, left, width, height):
    title = ("> " if app.axis == i else "  ") + ("A CANopen / 402兼容" if i == 0 else "B P65协议兼容关节")
    _write(grid, top, left, title, width)
    _write(grid, top+1, left, "%s | 候选 %d" % (_axis_discovery_state(app, i), len(app.candidates[i])), width)
    # Compact panes show the cursor item; all candidates remain reachable by arrows.
    limit = 1 if height < 8 else 2
    rows = _candidate_rows(app, i, width, limit)
    _lines(grid, rows, top+2, left, width, top+height-1)
    if len(app.candidates[i]) > limit:
        _write(grid, top+height-1, left, "候选共 %d 个 / 上下可浏览" % len(app.candidates[i]), width)
    elif i == 1 and app.candidates[i] and height >= 6:
        _write(grid, top+height-1, left, "状态回包不等于失能确认", width)


def _draw_discovery(grid, app, bottom):
    width = grid.cols-2
    if grid.cols >= 96:
        pane_width = (width-3)//2
        height = 8 if bottom >= 21 else 7
        _discovery_panel(grid, app, 0, 3, 1, pane_width, height)
        _discovery_panel(grid, app, 1, 3, pane_width+4, width-pane_width-3, height)
        for y in range(3, 3+height):
            _write(grid, y, pane_width+2, "|", 1)
        next_top = 4+height
    else:
        height = max(4, min(6, (bottom-7)//2))
        _discovery_panel(grid, app, 0, 3, 1, width, height)
        _rule(grid, 3+height)
        _discovery_panel(grid, app, 1, 4+height, 1, width, height)
        next_top = 4+2*height
    _rule(grid, next_top, "下一步")
    _paragraphs(grid, _discovery_next(app), next_top+1, bottom)


def _axis_summary(app, i):
    identity = app.settings["joint_b" if i else "node_a"]
    snap = app.snaps[i]
    if not snap:
        brief = "未知"
    else:
        brief = ("新" if snap.online and snap.fresh else "未知") + (" 使能" if snap.enabled and snap.fresh else " 失能" if snap.fresh else " 上次状态") + " %.2f" % snap.position
    return ("> " if app.axis == i else "  ") + "%s ID%s %s" % ("AB"[i], identity or "待发现", brief)


def _control_data(app):
    i, snap = app.axis, app.snaps[app.axis]
    unit = "mm" if i == 0 else "度"
    if snap is None:
        return ["等待驱动状态；当前数值未知"]
    trajectory, motion = motion_labels(app, i)
    execution = "轴线程处理请求" if snap.busy else trajectory
    rows = ["%s | %s | %s" % (status(snap), enable_label(snap), motion),
            ("角度" if i else "位置") + "  %12.4f %s" % (snap.position, unit),
            "速度  %12.4f %s/s" % (snap.velocity, unit),
            "故障 %s 主机提示 %s | %s" % ("有" if snap.fault else "无", "待确认(!)" if snap.alarm else "无",
                error_text(snap.error, snapshot=snap) if snap.error else "错误码 0"),
            "执行  " + execution]
    if i == 1:
        rows[2] += " | " + trajectory
        if snap.busy:
            rows[3] += " | 主机忙"
        rows.pop()
    return rows + diagnostic_rows(app)


def _shared_failure(app):
    return (any(f is not None and f.transport_quarantined for f in app.fault_statuses)
            and all(s and not s.online and not s.fresh and s.alarm and not s.review_ready and s.error in (2001, 2004) for s in app.snaps)
            and app.snaps[0].error == app.snaps[1].error)


def _aux_feedback(app):
    if _shared_failure(app):
        return "警报", "同一 USB 设备通信失效，两轴结果未知；软件停止未确认，请使用硬件急停或断电"
    message = app.message.replace("native", "驱动")
    # These are already present as a title, confirmation stage or footer.
    if message.startswith(("第一次确认", "第二次确认", "等待自动发现", "请核对绑定和参数", "控制会话已打开", "电机已连接", "正在读取状态并生成审阅", "审阅完成；再按")):
        return "", ""
    return "反馈", message


def _target_text(app, key, unit):
    target = getattr(app, "motion_targets", {}).get(key)
    if not target:
        return "目标  无"
    value = target.get("absolute")
    label = "绝对" if value is not None else ("相对" if target.get("relative") else "绝对")
    if value is None:
        value = target.get("value")
    return "目标  %s %s %s  %s" % (label, value, unit, target.get("state", ""))


def _draw_control(grid, app, bottom):
    i, snap = app.axis, app.snaps[app.axis]
    identity = app.settings["joint_b" if i else "node_a"]
    unit = "度" if i else "mm"
    key = (i, identity)
    wide = grid.cols >= 110
    left = 25 if wide else 1
    width = grid.cols-left-1
    if wide:
        _write(grid, 3, 1, "电机 位置 A:mm B:度", 22)
        _lines(grid, [_axis_summary(app, axis) for axis in (0, 1)], 5, 1, 22)
        _write(grid, 8, 1, "Tab 切电机", 22)
    elif grid.cols >= 80:
        _lines(grid, [_axis_summary(app, axis) for axis in (0, 1)], 2)
    else:
        _write(grid, 3, 1, "当前 [%s] ID%s  Tab切电机" % ("AB"[i], identity))
    _write(grid, 5, left, "数据" if grid.cols < 80 else "当前 [%s] ID%s / 数据" % ("AB"[i], identity), width)
    if snap:
        motion = motion_labels(app, i)[1]
        state = "%s  %s  %s" % (status(snap), enable_label(snap), motion)
        fault = app.fault_statuses[i]
        err = error_text(snap.error, snapshot=snap).split("；")[0] if snap.error else fault_summary(fault, i)
        limit = app.trajectory_limits.get(key)

        if i == 1 and not snap.online and not snap.feedback_us:
            rows = ["未采集/状态未知；"+app.startup_capture_hint(), "位置  未知", "速度  未知", "状态  " + err]
        else:
            rows = [state, "位置  %.4f %s" % (snap.position, unit),
                    "速度  %.4f %s/s" % (snap.velocity, unit), "状态  " + err]
    else:
        rows = ["等待反馈 / 状态未知", "位置  未知", "速度  未知", "状态  未知"]
    _lines(grid, rows, 6, left, width, bottom)
    _write(grid, 10, left, "参数 | "+app.profile_summary(key) if i == 0 else "参数", width)
    limits = (app.settings["min_deg"], app.settings["max_deg"]) if i else (app.settings["min_mm"], app.settings["max_mm"])
    native = app.native_positions.get(key)
    gain = ('Kp%g Kd%g' % (native.kp, native.kd) if native and native.valid and not app.native_fault else 'Kp/Kd 缓存未知')
    rows = [(speed_setting(app) if i == 0 else '原生位置 '+gain) + "  步长 %g %s" % (app.step[i], unit),
            "范围  [%g, %g] %s" % (*limits, unit), _target_text(app, key, unit)]
    _lines(grid, rows, 11, left, width, bottom)
    _write(grid, 14, left, "最近结果", width)
    message = ("双轴通信失败 / 停止未确认 / 硬件急停或断电" if _shared_failure(app) else app.message.replace("native", "驱动"))
    _write(grid, 15, left, message or "暂无", width)
    _write(grid, 16, left, "e 使能 | v 清错并重新使能 | m 机械零" if i else "e 使能 | v 手动清错 | m 机械零 | n改ID", width)


def _footer(app):
    if app.release_started:
        return "等待通信线程结束 / 已停止接纳新命令"
    if not app.backend and app.view == "startup":
        return "Enter 打开模块 | g 参数 | ? 帮助"
    if app.view in ("help", "settings", "diagnostics"):
        return "上下/PgUp/PgDn 滚动 | Esc 返回"
    if app.view in ("confirm", "mechanical"):
        return "热键直接提交 | Esc 返回"
    if app.view == "edit":
        return ("Enter 执行本台 | Esc 取消" if app.edit_action in (REVIEW_REL, REVIEW_ABS) else "Enter 保存 | Esc 取消")
    if app.view == "review":
        return "目标校验后自动执行 | Esc 取消"
    if app.exiting:
        if app.release_eligible():
            return "u 释放通信/结果未知 | Tab 切轴 | d 失能"
        return "Tab 切轴 | d 失能 | ! 确认主机提示 | ? 帮助"
    if not app.backend:
        actions = _discovery_actions(app)
        primary = []
        if "select" in actions:
            primary += ["Tab 类型", "上下 ID"]
        if "open" in actions:
            primary += ["Enter 打开控制"]
        elif "select" in actions:
            primary += ["Enter 选候选"]
        if "rediscover" in actions:
            primary += ["R 重新发现"]
        if "cancel" in actions:
            primary += ["Esc 取消"]
        return _joined(primary + ["g 参数"], app.cols-2-_display_width("   ? 帮助")) + "   ? 帮助"
    return "Tab 切电机 | f/b 点动 r/p 目标 "+("s 速度" if app.axis == 0 else "原生位置")+" | i 诊断 ? 帮助" if app.cols >= 80 else "f/b 点动 r/p 目标 "+("s 速度" if app.axis == 0 else "原生位置")+" | i 诊断 ? 帮助"


def recovery_frame(app):
    """39x10 exit-only floor. Every admitted danger has its full object/risk.

    Smaller terminals retain Stop/quit/Esc, but never accept confirmation.
    Ordinary discovery/control still needs 60x20.
    """
    grid = Grid(app.rows, app.cols, strict=False)
    if app.cols < 39 or app.rows < 10:
        _lines(grid, ["终端过小：退出操作需39列10行", "空格/x停止 q退出 Esc取消", "请放大终端完成失能/通信释放"], 0)
        return grid
    multi = hasattr(app, "working")
    action = app.confirm_action
    rows = ["终端过小 / 仅处理退出"]
    if app.release_started or app.task_kind in ("multi_destroy", "backend_destroy", "multi_logger_close"):
        rows += ["通信资源释放中 / 结果未知", "已停止接纳新命令；等待线程结束。", "可能仍使能或运行；不追加帧。"]
        controls = "等待完成；清理失败后q重试"
    elif app.view in ("confirm", "mechanical"):
        if multi:
            from .multi_render import identity
            target = identity(app.confirm_key)
        else:
            axis = app.confirm_axis if app.confirm_axis is not None else app.axis
            target = "[%s] ID%d" % ("AB"[axis], app.settings["joint_b" if axis else "node_a"])
        if action == "acquire_all_b":
            rows += ["全部B ID:"+",".join(map(str, sorted(app.working[1]))),
                     "一次失能采集；设备状态按反馈核验。",
                     "FD断线圈；无机械制动。", "负载可能下落！不自动使能或重试。"]
        elif action == "release_unknown":
            a_ids = sorted(i for m, i in app.members if m == 0) if multi else [app.settings["node_a"]]
            b_ids = sorted(app.working[1]) if multi else [app.settings["joint_b"]]
            rows += ["释放通信 / 停止及命令结果未知",
                     "A ID:"+(",".join(map(str, a_ids)) or "无"),
                     "B ID:"+(",".join(map(str, b_ids)) or "无"),
                     "可能继续运行/保持；不补帧。",
                     "不等于停止/制动；须现场处理。"]
        elif action == DISABLE:
            rows += [target+" / 失能确认", "按d直接提交当前台失能。",
                     "断线圈；无机械制动。", "负载可能下落！结果仍须反馈。"]
        else:
            # Resize may leave a pre-existing motion confirmation. It cannot
            # execute at this floor: only Esc/Stop/quit are admitted.
            rows += [target, "此动作需60列20行完整审阅。", "未执行；Esc取消，q退出。"]
        controls = "热键直接提交 | Esc返回"
        if action not in (DISABLE, "release_unknown", "acquire_all_b"):
            controls = "请放大终端 | Esc取消"
    else:
        target = ("[%s] ID%s" % ("AB"[app.model], app.cursor[app.model]) if multi else
                  "[%s] ID%d" % ("AB"[app.axis], app.settings["joint_b" if app.axis else "node_a"]))
        rows += [target, "停止/命令结果未知；退出仍需守卫。"]
        if app.exiting:
            rows += ["FD断线圈，无机械制动；负载可能下落！"]
        rows += (["先承托；Tab/上下切台，d失能。",
                  "D全部B采集；u释放未知通信。" if multi else "u释放未知通信；!确认报警。"] if app.exiting else
                 ["普通控制需60列20行。", "先q请求退出，再处理失能/释放。"])
        controls = "Esc取消 | q重试关闭" if app.cleanup_failed else "d直接失能 | u释放通信" if app.exiting else "q请求退出；放大后恢复完整显示"
    if app.exiting and not app.release_started:
        rows = rows[:6]+[app.message]
    # No borders and no repeated per-row markers; eight data cells win over
    # chrome at the floor. Error summaries remain visible on every page.
    for row, text in enumerate(rows[:7]):
        _write(grid, row, 1, text)
    _write(grid, 7, 1, controls)
    _write(grid, 8, 1, "空格 全部停止 | x停 | q退出")
    error = getattr(app, "log_error", "") or app.native_error
    if not error:
        member = app.members.get(app.selected_key) if multi else None
        state = member.state if member else (app.snaps[app.axis] if not multi else None)
        if state and state.error:
            error = error_text(state.error)
    _write(grid, 9, 1, error or ("清理失败；q重试，句柄仍保留" if app.cleanup_failed else "退出操作最低39列10行"))
    return grid


def build_frame(app):
    grid = Grid(app.rows, app.cols, strict=False)
    mode = "模拟" if app.mock else "真实设备"
    _write(grid, 0, 1, "机身抬降 / " + mode)
    if app.cols < 60 or app.rows < 20:
        return recovery_frame(app)
    bottom = app.rows-3
    _rule(grid, bottom)
    _write(grid, app.rows-2, 1, _footer(app))
    _write(grid, app.rows-1, 1, "通信资源释放中 | 结果未知" if app.release_started else "空格 全部停止 | x 当前停止 | q 安全退出")
    auxiliary = app.view in ("help", "settings", "startup", "edit", "confirm", "mechanical", "review")
    feedback_label, feedback = _aux_feedback(app) if auxiliary else ("", "")
    content_bottom = bottom
    if feedback:
        feedback_lines = wrap_cells(feedback, app.cols-2)
        content_bottom = bottom-min(3, len(feedback_lines))-1
        _rule(grid, content_bottom, feedback_label)
        _lines(grid, feedback_lines, content_bottom+1, bottom=bottom)
    if app.view in ("help", "settings", "diagnostics") or (not app.backend and app.view == "startup"):
        rows = (["诊断 / Esc 返回", *(["同一 USB 设备通信失效，两轴结果未知；软件停止未确认，请使用硬件急停或断电"] if _shared_failure(app) else []), *detail(app), "最近结果：" + app.message,
                 "驱动错误：" + app.native_error, "日志错误：" + app.log_error] if app.view == "diagnostics" else help_rows(app) if app.view == "help" else settings_rows(app))
        if app.view == "diagnostics":
            rows = [rows[0]] + [line for row in rows[1:] for line in (wrap_cells(row, app.cols-2) or [""])]
        page_size = max(1, content_bottom-3)
        offset = min(app.page_scroll, max(0, len(rows)-1-page_size))
        _write(grid, 1, 1, rows[0] + " [%d-%d/%d]" % (offset+1, min(len(rows)-1, offset+page_size), len(rows)-1))
        _rule(grid, 2)
        _lines(grid, rows[1+offset:], 3, bottom=content_bottom)
    elif app.view in ("edit", "confirm", "mechanical", "review"):
        rows = action_rows(app, include_controls=False)
        _write(grid, 1, 1, rows[0])
        _rule(grid, 2)
        _paragraphs(grid, rows[1:], 4, content_bottom)
    elif not app.backend:
        state = _discovery_state(app)
        if app.discovery_snap:
            state += " | %.1f 秒" % (app.discovery_snap.elapsed_ms/1000)
        _write(grid, 1, 1, state)
        _rule(grid, 2)
        _draw_discovery(grid, app, bottom)
    else:
        title = "等待USB重新枚举" if app.usb_settling.is_set() else (("释放通信 / 结果未知" if app.release_started else "退出 / 保持观察") if app.exiting else '连接：'+app.connection_message.split('；')[0])
        _write(grid, 1, 1, title + (" / 列表位置 A:mm B:度" if 80 <= app.cols < 110 else ""))
        _draw_control(grid, app, bottom)
    error = getattr(app, "log_error", "") or app.native_error
    if error:
        _write(grid, app.rows-3, 1, error)
    return grid
