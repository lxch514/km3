"""Shared overview/detail layout, using native TS dictionaries without AB casts."""
import math
from ts5009_bench.abi import BRAKE_TOGGLE, error_text
from hwtui.tui import Grid, _display_width, draw_hsep, fit, sanitize
from .models import REGISTRY, identity
from .ts_fields import FIELD_LABELS, range_endpoint_text, value_text


_LEGACY_TRAVEL_CEILINGS = {'max_relative_mm', 'jog_max_raw', 'cumulative_max_raw'}
_RANGE_PAGE_SUMMARY = {'range_min_mm', 'range_max_mm', 'range_requested_min_mm',
                       'range_requested_max_mm', 'physical_position_mm'}


def _zero_rx_diagnostic(snapshot, node):
    context = snapshot.get('owner_zero_diagnostic') or {}
    receipt = context.get('receipt') or {}
    if receipt.get('action') == 'group_mechanical_zero':
        member = next((m for m in receipt.get('members', []) if m.get('node_id') == node), {})
    elif receipt.get('node_id') == node:
        member = receipt
    else:
        return []
    if member.get('reply_layout') == 'bus_identical' and member.get('reply_confirmed'):
        return ['机械零诊断：收到总线同形回包（不解析零偏），待人工重新上电核实']
    if member.get('reply_layout') == 'field_variant' and member.get('reply_confirmed'):
        return ['机械零诊断：收到兼容格式回包（不解析零偏），待人工重新上电核实']
    if not member.get('write_attempted') or member.get('reply_confirmed'):
        return []
    audit = context.get('tx_audit') or {}
    request_id = 0x140 + node  # TS5009 request ID, as used by the driver.
    records = (audit.get('mechanical_zero_rx') or {}).get('records', [])
    associated = [r for r in records if r.get('request_id') == request_id]
    candidates = [r for r in associated if r.get('id') in (request_id, 0x240 + node) and
                  not any(r.get(f) for f in ('extended', 'remote', 'fd')) and
                  str(r.get('hex', '')).replace(' ', '').upper().startswith('19')]
    lines = ['机械零诊断：结果未知，保持停止，禁止重试']
    if not candidates:
        lines.append('未捕获本台 0x19 候选帧')
    for r in associated:
        raw = str(r.get('hex', '')).replace(' ', '').upper()
        if r not in candidates:
            kind = '其他 ID、命令或帧类型，未确认'
        elif raw == '1900000000000000':
            kind = {'local_host': '请求形帧：已确认本机回显，未确认',
                    'bus': '请求形帧：来自总线，未确认',
                    'unknown': '请求形帧：来源未知，未确认'}.get(r.get('rx_origin'), '请求形帧：来源未知，未确认')
        elif len(raw) != 16 or raw[2:12] != '0000000000':
            kind = '0x19 布局异常'
        else:
            kind = '0x19 候选帧，未确认'
        origin = {'bus': '总线', 'local_host': '本机', 'unknown': '未知'}.get(r.get('rx_origin'), '未知')
        lines += [kind, '接收来源: '+origin, '原始 ID:%s 字节:%s' % (r.get('id_hex', hex(r['id'])), ' '.join(raw[i:i+2] for i in range(0, len(raw), 2))),
                  '帧标志 extended:%s remote:%s fd:%s' % (r.get('extended', False), r.get('remote', False), r.get('fd', False))]
    return lines


def _cell(value, width):
    text = fit(str(value), max(0, width))
    return text+' '*max(0, width-_display_width(text))


def _number(value):
    if type(value) not in (int, float) or not math.isfinite(value):
        return '--'
    return ('%.3f' % value).rstrip('0').rstrip('.') if value else '0'


def _ts_range(row, requested=False):
    prefix = 'range_requested_' if requested else 'range_'
    keys = (prefix+'min_mm', prefix+'max_mm')
    if not all(key in row for key in keys):
        return '未知'
    lo, hi = (row[key] for key in keys)
    if lo is None and hi is None:
        return '未设范围'
    if not all(type(value) in (int, float) and math.isfinite(value) for value in (lo, hi)):
        return '未知'
    if requested:
        return '%s 至 %s mm' % tuple(map(range_endpoint_text, (lo, hi)))
    # The bounds were quantized by native. Only the display is approximate.
    def rounded(value):
        if 0 < abs(value) < 1e-6:
            return format(value, '.6g')
        return ('%.6f' % value).rstrip('0').rstrip('.')
    return '约 %s 至 %s mm' % (rounded(lo), rounded(hi))


def _ts_travel_hint(row):
    if row.get('range_controls_travel') is True:
        return '绝对/相对目标：受物理范围限制'
    maximum = _number(row.get('max_relative_mm'))
    return '单次相对位移上限: %s mm' % maximum if maximum != '--' else ''


def _ts_physical(app, row):
    value = row.get('physical_position_mm')
    if ts_stale(app, row, '0x92') or type(value) not in (int, float) or not math.isfinite(value):
        return '未知'
    return '%s mm' % value


def ts_stale(app, row, command):
    sample = row.get('samples', {}).get(command, {})
    if _ts_collection_failed(app, row) or not sample.get('valid'):
        return True
    received = sample.get('received_mono_us')
    config = row.get('configuration', row)
    configured = next((r for r in (app.ts_config or {}).get('nodes', []) if r.get('node_id') == row.get('node_id')), {})
    age_ms = config.get('max_preflight_age_ms', configured.get('max_preflight_age_ms', 1000))
    if type(age_ms) not in (int,float) or not math.isfinite(age_ms) or age_ms <= 0:
        return True
    return type(received) not in (int,float) or not math.isfinite(received) or received <= 0 or not 0 <= app.view_clock()*1e6-received <= age_ms*1000


def _ts_collection_failed(app, row):
    # A group fault locks admission but healthy peers can still provide fresh
    # native feedback while settling. The timestamp still decides freshness.
    return (row.get('node_id') in app.ts_snapshot.get('owner_peer_blocked_nodes', ()) or
            app.ts_error and (row.get('node_id') not in app.ts_snapshot.get('owner_group_feedback_nodes', ()) or
                             row.get('isolated') or row.get('brake_tainted')))


def _ts_value(app, row, command, field, suffix):
    sample = row.get('samples', {}).get(command, {})
    if not sample.get('valid'):
        return '-- '+suffix
    value = _number(row.get(field))
    return '-- '+suffix if value == '--' else ('旧' if ts_stale(app, row, command) else '')+value+suffix


def ts_target(row):
    # Native initializes the numeric field to zero before a target exists.
    # Accepted native motion consumes a positive per-node raw budget; this is
    # evidence only, never a Python conversion or a reconstructed target.
    consumed=row.get('cumulative_raw',0)
    if row.get('configuration_only') or type(consumed) is not int or consumed <= 0:
        return '--'
    value=row.get('motion_target_mm')
    return _number(value)


TS_SETUP_REASONS = {
    'needs_setup': '已初始化/待设置',
    'missing_status': '0x9A 回包无效',
    'unsupported_status': '0x9A 状态不支持',
    'capacity': '超过会话节点上限',
}


def _ts_discovered_details(app, row):
    fallback = '仅发现/未配置；只可查看地址'
    if 'reason' not in row:
        return [fallback, app.ts_discovery_text()]
    values = app.ts_setup_saved.get(row['node_id'], row)
    state = row.get('raw_status')
    can_id = row.get('can_id')
    profile = row.get('status_profile') or '未知'
    physical_range = ('未设' if values.get('minimum') is None or values.get('maximum') is None else
                      '%s 至 %s mm' % (_number(values['minimum']), _number(values['maximum'])))
    details = [
        '%s  %s  0x9A:%s' % (ts_status(app, row) if row.get('configurable') else '仅发现/未配置',
                              ('0x%03X' % can_id if type(can_id) is int else '地址未知'),
                              '0x%02X' % state if type(state) is int else '未知'),
        '固件状态 %s' % profile,
        '减速比 %s  每圈 %s mm  方向 %s' % (_number(values.get('reduction_ratio')),
                                          _number(values.get('travel_mm_per_output_rev')),
                                          _number(values.get('direction'))),
        '物理上下限 %s' % physical_range,
    ]
    if not row.get('configurable'):
        details.insert(1, ts_status(app, row))
    if row['node_id'] in app.ts_setup_saved and row['node_id'] not in app.ts_setup_writes:
        details.append('已保存，正常退出重开后生效')
    if row.get('reply_hex'):
        details.append('发现帧：'+row['reply_hex'])
    return details


def ts_status(app, row):
    if row.get('discovery_only'):
        return TS_SETUP_REASONS.get(row.get('reason'), '仅发现/未配置')
    if app.ts_brake_pending(row.get('node_id')):
        return '抱闸切换待回执'
    if row.get('mechanical_zero_pending'):
        return '待重新上电'
    if row.get('mechanical_zero_attempted'):
        return '零点写入待核实'
    if row.get('configuration_only'):
        return '配置预览/未连接'
    if (row.get('last_error') == 2004 and row.get('abort_reason') == 1 and
            not row.get('isolated') and not row.get('brake_tainted') and
            row.get('motion_active') is False and row.get('automatic_brake_pending') is False and
            row.get('automatic_brake_confirmed') is True and row.get('brake') == '刹住'):
        return '超时/已抱闸'
    if row.get('isolated') or row.get('brake_tainted'):
        return '隔离/状态未知'
    if _ts_collection_failed(app, row):
        return '采集异常/旧值'
    if row.get('device_fault') and not ts_stale(app, row, '0x9A'):
        return '故障%s [v]' % row.get('error_state_hex', '--')
    if row.get('last_error') or row.get('abort_reason') or row.get('error_state') or row.get('device_fault'):
        return '故障/结果未知'
    if any(ts_stale(app, row, c) for c in ('0x92','0x9C','0x9A','0x8C')):
        return '反馈过期/未知'
    if row.get('automatic_brake_pending'):
        if row.get('managed_group_member'):
            return '组运动中' if row.get('motion_active') else '组内待抱闸'
        return '运动中/待停稳抱闸' if row.get('motion_active') else '待抱闸确认'
    if row.get('motion_active'):
        return '运动中/待稳定'
    if row.get('automatic_brake_confirmed') and row.get('brake') == '刹住':
        return '已确认抱闸'
    if app.cols < 80:
        return '闸:'+row.get('brake', '未知')
    if app.cols < 120:
        return row.get('motor_state_label', '等待反馈')+'/闸:'+row.get('brake', '未知')
    return row.get('motor_state_label', '等待反馈')+' / 抱闸:'+row.get('brake', '未知')


def _wrap(text, width, prefix='', indent=''):
    """Hard wrap in display cells, retaining whole glyphs and hanging indents."""
    lines = []
    for raw in str(text).replace('\r\n', '\n').split('\n'):
        line = prefix if not lines else indent
        used = _display_width(line)
        for char in sanitize(raw, strict=False, wide=True):
            size = _display_width(char)
            if used + size > width and used > _display_width(indent):
                lines.append(line)
                line, used = indent, _display_width(indent)
            line += char
            used += size
        lines.append(line)
    return lines


def _help(cols, debug, models):
    a, b, ts = (model in models for model in (0, 1, 2))
    ab = a or b
    stop = '停止全部 / 当前台或本组；'
    if ab:
        stop += 'A/B 同型号组在途时 x 会联停。'
    if ts:
        stop += 'TS5009 在途组固定联停，切台或改选也覆盖原组。'
    stop += '请求停止须核对反馈，不能据此确认机械静止或制动。'
    quit_text = '退出；查看具体阻挡设备。'
    if ab:
        quit_text += 'A/B 承托后 d 失能' + ('或 D 采集。' if b else '。')
    if ts:
        quit_text += 'TS5009 停止；使用过自动抱闸的台退出时不恢复初始释放，其余台尝试恢复初始抱闸。查看核实报告，不自动回起点。'
    basic = [
        ('p / r', '输入绝对目标 / 相对增量；Enter 提交一次，Esc 取消，输入对象锁定。'),
        ('g / j / J', '单台与同型号组切换 / 当前台选入或移出 / 全选或清空。空组不提交动作。'),
        ('l / P / i', '编辑软件范围 / 完整参数 / 诊断。'),
    ]
    if ab:
        basic.insert(1, ('f / b / a', 'A/B 正向点动 / 反向点动 / 设置点动步长。'))
    differences = []
    maintenance = []
    if a:
        differences.append(('PMMP', 's 设 mm/s，t 设加减速度，c 设比例。单位为 mm；l 软件范围不写设备 607D。组目标一次提交，实际发送不保证同步。'))
        maintenance.append(('PMMP', 'e 使能，d 失能；v 清错后保持失能，z 设会话零。m 机械零方式35短暂使能后失能；n 改 ID 须单台接线，关闭后断电重上电再发现。'))
    if b:
        differences.append(('P65MAX-S', ('h 切原生位置与主机步进；步进中 s 设度/s、w 设每帧步幅；k 设 Kp,Kd。切换不运动，步进参数不保存。' if debug else
                                         '原生位置不提供限速；k 设 Kp,Kd,主机扭矩。改 ID 使用厂家上位机。')))
        maintenance.append(('P65MAX-S', 'e 使能，d 失能，D 全部 B 失能采集；D 会断开线圈，先承托。v 清错会重新使能，z 设会话零，m 机械零可先断线圈。'))
    if ab:
        maintenance.append(('! / u', '! 只确认主机提示；不清设备故障。u 仅用于符合条件的 A/B 退出流程，释放通信不证明物理停止。'))
    if ts:
        differences.append(('TS5009', 'p/r 使用 mm；s 设位置速度 mm/s，启用持久设置时按台保存。已保存的速度校验不通过时，须用 s 重设才可运动。选多台且速度相同可同组起动，各台单独确认到位、停稳和抱闸，不保证同时到位。一台故障时组内联停。'))
        differences.append(('TS5009 I', '自动发现且状态受支持的待设置台：单台模式按 I 填写减速比、每圈行程、方向和物理上下限。仅保存主机设置，正常退出重开后重新识别。'))
        differences.append(('TS5009 l', '输入两个有限端点（下限,上限），选中成员一起生效；启用持久设置时保存。物理软件范围以机械零为基准，z 不平移范围。有明确范围时，范围限制绝对和相对目标；未设范围时保留单次相对位移上限。须停稳且反馈新鲜；设置不写电机。'))
        maintenance += [
            ('b', 'TS5009 切换当前台或选中组的抱闸；全部已刹住才释放，否则统一刹住。按一次，等待每台确认；结果未知时停止核对，不重试。'),
            ('v / z', 'TS5009 v 用 0x9B 手动清错并重读 0x9A；z 设会话零。p/r 要求设备报告已使能。仅发现/未配置的地址只可查看。'),
            ('m', 'TS5009 机械零用于单台或选中组；Enter 确认，Esc 或停止取消未提交请求。全组选中成员停稳且抱闸才逐台写一次 0x19；组选成员有原始计数限位时不写，可用 z。现有毫米范围数值保留，人工重新上电后以新零点为基准；收到回包的节点仍须核实。'),
        ]
    groups = [
        ('全局按键', [
            ('空格 / x', stop),
            ('q / Ctrl-C', quit_text),
            ('↑↓ / Tab', '跨型号选台 / 切换型号；光标只决定查看对象。'),
            ('? / F1 / L', '按键帮助 / 会话日志历史；上下逐行、PgUp/PgDn翻页、Esc返回。'),
        ]),
        ('基础操作', basic),
        ('型号差异', differences),
        ('维护与安全', maintenance),
    ]
    lines = []
    for title, entries in groups:
        lines.append(f'-- {title} ' + '-' * (cols - _display_width(title) - 4))
        for key, desc in entries:
            lines.extend(_wrap(desc, cols, '  ' + _cell(key, 15) + ' ', ' ' * 18))
        lines.append('')
    return lines[:-1]


def _history_lines(app):
    if not app.session_history:
        return ['  本会话暂无操作记录']
    return [line for time_text, message in app.session_history
            for line in _wrap(message, app.cols, '  '+time_text+'  ', ' ' * 12)]


def page_room(app):
    return max(1, app.rows - 5 - bool(_warnings(app)))


def page_lines(app):
    if app.view == 'help':
        return _help(app.cols, app.debug_mode, app.display_models())
    if app.view == 'history':
        return _history_lines(app)
    if app.model == 2 and (app.ts_cursor is None or app.ts_rows.get(app.ts_cursor, {}).get('discovery_only')):
        lines = [app.ts_discovery_text()]
        if app.ts_cursor is not None:
            row = app.ts_rows[app.ts_cursor]
            lines = ['TS5009 ID%d' % app.ts_cursor, *_ts_discovered_details(app, row)]
            if 'reason' in row:
                lines.append(app.ts_discovery_text())
        return [line for entry in lines for line in _wrap(entry, app.cols, '  ', '  ')]
    if app.model == 2 and app.view == 'diagnostics':
        row = app.ts_rows.get(app.ts_cursor, {})
        sample = row.get('samples', {}).get('0x9A', {})
        fresh = not ts_stale(app, row, '0x9A')
        receipt = app.ts_snapshot.get('last_action') or {}
        lines = ['TS5009 ID%d 诊断' % app.ts_cursor,
                 '0x9A: %s 采样有效:%s 新鲜:%s' % (sample.get('hex', '未知'), sample.get('valid', False), fresh),
                 '状态:%s %s 错误:%s' % (row.get('motor_state_hex', '未知'), row.get('motor_state_label', '未知'), row.get('error_state_hex', '未知')),
                 '设备故障:%s 抱闸:%s' % (row.get('device_fault', '未知'), row.get('brake', '未知')),
                 '隔离:%s 抱闸未知:%s' % (row.get('isolated', '未知'), row.get('brake_tainted', '未知')),
                 '运动:%s 稳定样本:%s' % (row.get('motion_active', '未知'), row.get('stable_samples', '未知')),
                 '在途组成员:%s' % value_text('managed_group_member', row.get('managed_group_member')),
                 '自动抱闸 待确认:%s 已使用:%s 已确认:%s' % tuple(
                    value_text(key, row.get(key)) for key in ('automatic_brake_pending', 'automatic_brake_used', 'automatic_brake_confirmed')),
                 '每输出轴转行程:%s mm' % _number(row.get('travel_mm_per_output_rev')),
                 '机械零待上电:%s 写入尝试:%s' % (row.get('mechanical_zero_pending', '未知'), row.get('mechanical_zero_attempted', '未知')),
                 '会话起点:%s raw 当前物理:%s raw' % (row.get('origin_raw', '未知'), row.get('multi_angle_raw', '未知')),
                 '0x92 新鲜:%s；会话零不改物理零' % (not ts_stale(app, row, '0x92'))]
        lines += _zero_rx_diagnostic(app.ts_snapshot, app.ts_cursor)
        if hint := _ts_travel_hint(row):
            lines.append(hint)
        if receipt.get('node_id') == app.ts_cursor and type(receipt.get('action_seq')) is int:
            lines += ['本台最近动作 #%s 类型:%s 错误:%s' % (receipt['action_seq'], receipt.get('action', '未知'), (error_text(receipt['error']) if receipt.get('error') else receipt.get('error', '未知')))]
            if receipt.get('action') == BRAKE_TOGGLE:
                brake = receipt.get('brake')
                observed = (receipt.get('error') == 0 and receipt.get('observation_confirmed') is True and
                            brake in ('刹住', '释放'))
                lines += ['抱闸切换回执：'+('已确认'+brake if observed else '未确认')]
            else:
                lines += ['写入:%s 回包:%s 读回:%s 故障:%s' % (receipt.get('write_attempted', '未知'), receipt.get('reply_confirmed', '未知'), receipt.get('readback_confirmed', '未知'), receipt.get('fault_readback_error', '未知'))]
        elif receipt.get('action') == 'group_brake_toggle':
            member = next((r for r in receipt.get('members', ()) if r.get('node_id') == app.ts_cursor), None)
            if member:
                lines += ['组抱闸回执 #%s 目标:%s；本台%s%s' % (
                    receipt.get('action_seq', '未知'), receipt.get('brake', '未知'),
                    '已确认'+member.get('brake', '未知') if member.get('observation_confirmed') is True else '未确认',
                    '，已发送' if member.get('sent') is True else '，未确认发送')]
            else:
                lines += ['本台最近动作回执: 无可归属记录']
        else:
            lines += ['本台最近动作回执: 无可归属记录']
        if app.ts_discovery:
            lines.append(app.ts_discovery_text())
    elif app.model == 2:
        row = app.ts_rows.get(app.ts_cursor, {})
        config = row.get('configuration', row)
        lines = ['TS5009 原生配置/状态；配置值不代表现场核实',
                 '请求物理软件范围: '+_ts_range(row, requested=True),
                 '有效物理范围（原生量化）: '+_ts_range(row),
                 '当前物理位置: '+_ts_physical(app, row),
                 '台架设置：'+app.ts_settings_status+'；z 不平移范围']
        speed = app.ts_position_speed(app.ts_cursor)
        if app.ts_cursor in app.ts_speed_invalid:
            lines += ['位置速度：校验未通过，请按 s 重设；'+app.ts_speed_invalid[app.ts_cursor]]
        elif app.ts_cursor in app.ts_speed_restore:
            lines += ['位置速度：等待校验已保存值']
        elif app.ts_cursor is not None:
            lines += ['位置速度：'+range_endpoint_text(speed)+' mm/s']
        if hint := _ts_travel_hint(row):
            lines.append(hint)
        hidden = _RANGE_PAGE_SUMMARY | {'max_relative_mm', 'range_controls_travel'}
        if row.get('range_controls_travel') is True:
            hidden |= _LEGACY_TRAVEL_CEILINGS
        lines += ['%s: %s' % (FIELD_LABELS.get(key, '未识别配置字段'), value_text(key,value))
                  for key, value in config.items() if key not in hidden]
        lines += ['现场核实标记: '+value_text('field_verified',row.get('field_verified', {}))]
    else:
        from .multi_render import page_rows
        lines = page_rows(app)
    return [line for entry in lines for line in _wrap(entry, app.cols, '  ', '  ')]


def _read_frame(app, grid, put):
    title = {'help': '按键帮助', 'history': '会话日志 / 历史',
             'parameters': '完整参数', 'diagnostics': '设备诊断'}[app.view]
    draw_hsep(grid, 2, 0, app.cols, 'ascii', title)
    lines, room = page_lines(app), page_room(app)
    max_start = max(0, len(lines)-room)
    offset = min(app.page_scroll, max_start)
    start = max_start-offset if app.view == 'history' else offset
    for index, line in enumerate(lines[start:start+room], 3):
        put(index, line)
    warnings = _warnings(app)
    if warnings:
        put(app.rows-3, '持续异常  ' + '；'.join(warnings))
    put(app.rows-2, '  行 %d–%d / %d%s' % (
        start+1, min(start+room,len(lines)), len(lines),
        '   |   最近 %d 条' % len(app.session_history) if app.view == 'history' else ''))
    put(app.rows-1, 'Esc返回 上下/PgUp/PgDn翻页 | 空格全停 x当前停 q退出')
    return grid


def build(app):
    from .multi_render import _table_status, _target_value
    grid = Grid(app.rows, app.cols, strict=False)
    def put(row, text):
        if 0 <= row < app.rows:
            grid.put(row, 0, fit(str(text), app.cols))
    labels = ' | '.join('%s %s' % (REGISTRY[m].label,
                        ('%d台' % len(app.ts_rows) if app.ts_config or app.ts_rows else '未配置') if m == 2 else '%d台' % len(app.working[m]))
                        for m in app.display_models())
    put(0, '统一多电机台架 / '+('组控' if app.group_mode else '单台')+(' / 模拟' if app.mock else ''))
    put(1, labels)
    if app.cols < 60 or app.rows < 20:
        put(2,'终端过小；至少60列20行')
        put(3,identity(app.selected_key))
        put(4,app.exit_message or ('退出中；等待停止和抱闸核实报告' if app.exiting else '扩大终端后操作；尚未提交输入已取消'))
        if app.exiting and app.model in (0,1):
            put(5,'d本台失能 D全部B采集')
            put(6,'上下/Tab切台；承托负载后操作')
        put(app.rows-2,app.ts_error or app.native_error or app.message)
        put(app.rows-1,'空格全停 x当前停 q退出')
        return grid
    if app.view in app.read_pages:
        return _read_frame(app, grid, put)
    # Preserve the proven candidate/probe/transport handoff pages while AB
    # discovery is active; TS selection still exposes its independent cache.
    if app.model in (0,1) and app.discovery_factory and not app.backend and app.view in ('discovery','opening'):
        from .multi_render import build_frame
        return build_frame(app)
    # Native AB parameter/review pages retain their existing detailed receipts.
    if app.model in (0,1) and app.view not in ('main','startup','discovery','opening','exit','edit'):
        from .multi_render import build_frame
        return build_frame(app)
    wide = app.cols >= 80
    keys = app.total_keys()
    details, controls, prompt, warnings = _body_sections(app)
    compact_debug_banner = app.debug_mode and app.rows == 20
    table_top = 4 if app.debug_mode and not compact_debug_banner else 3
    if app.debug_mode:
        from .multi_render import debug_notice
        put(1 if compact_debug_banner else 2, debug_notice(app))
    # The table and dashboard draw from the same row budget. Reserve a
    # selected row (or empty-state row) and both global key lines first.
    dashboard_top = table_top + 1
    dashboard_end = app.rows - 2
    blocks = _dashboard_blocks(app, details, controls, prompt, warnings,
                               _result_lines(app), dashboard_end - dashboard_top - 1)
    minimum = sum(len(required) for required, _ in blocks)
    spacious = app.rows >= 32 and app.cols >= 120
    reserve = len(blocks) + 1 if spacious else 0
    room = max(1, min(8, len(keys) or 1, dashboard_end - dashboard_top - minimum - reserve))
    control_top = table_top + 1 + room
    selected = app.selected_key
    index = keys.index(selected) if selected in keys else 0
    start = max(0, min(app.table_start, max(0,len(keys)-room)))
    if index < start:
        start = index
    elif index >= start+room:
        start = index-room+1
    app.table_start = start
    # Bound the table width on very wide terminals; separators stay visible in
    # plain text and use the same display-cell offsets on every row.
    widths = (12, 11, 12, 23 if app.cols >= 120 else 15, 11) if wide else (12, 10, 11, 11)
    headings = ('型号 / ID', '反馈位置', '反馈实速', '状态', '位置目标') if wide else ('型号 / ID', '反馈位置', '反馈实速', '状态')
    if app.debug_mode:
        widths = (12, 10, 11, 10, 14) if wide else (8, 8, 9, 6, 10)
        headings = ('型号 / ID', '请求目标', '反馈位置', '反馈-请求', 'Kp/Kd 模式') if wide else ('型号/ID', '请求目标', '反馈位置', '误差', 'Kp/Kd模式')
    def table_row(values):
        return '| ' + ' | '.join(_cell(v, w) for v, w in zip(values, widths)) + ' |'
    put(table_top-1, '   ' + table_row(headings))
    put(table_top, '   +' + '+'.join('-' * (w + 2) for w in widths) + '+')
    for line, key in enumerate(keys[start:start+room], table_top+1):
        m, node = key
        if m == 2:
            row = app.ts_rows[node]
            pos = _ts_value(app, row, '0x92','output_position_mm','mm')
            vel = _ts_value(app, row, '0x9C','output_speed_mm_s','mm/s')
            status = ts_status(app, row)
            target = ts_target(row)
            chosen = node in app.ts_selected
        else:
            member = app.members.get(key)
            state = member.state if member else None
            valid = state and (state.feedback_us or state.online and state.fresh)
            old = '' if state and state.fresh and state.online and not app.native_fault else '旧'
            pos = (old+'%.3f%s' % (state.position,REGISTRY[m].unit)) if valid else '-- '+REGISTRY[m].unit
            vel = (old+'%.3f%s/s' % (state.velocity,REGISTRY[m].unit)) if valid else '-- '+REGISTRY[m].unit+'/s'
            status = _table_status(app,key)
            target = _target_value(app,key)
            chosen = node in app.group_members[m]
        marker = ('>' if selected == key else ' ')+('*' if app.group_mode and app.model == m and chosen else ' ')+' '
        values=(identity(key),pos,vel,status)
        if wide and not app.debug_mode:
            values += (target+'mm' if m == 2 else target,)
        if app.debug_mode:
            table_name=identity(key) if app.cols >= 120 else '%s ID%d' % ('TS' if m == 2 else 'AB'[m], node)
            if m == 2:
                values=(table_name,target,pos,'--','-- / TS5009')
            else:
                from .multi_render import precision_values
                requested,quantized,error=precision_values(app,key)
                tuning=app.p65_tunings.get(key)
                mode=app.b_motion_modes.get(key)
                values=(table_name, '%.4f' % requested if requested is not None else '未发目标',
                        pos, '%+.4f' % error if error is not None else '未知',
                        ('%g/%g ' % (tuning.kp,tuning.kd) if tuning else '-- ')+('步进' if mode and mode.mode else '原生' if mode else '未知'))
        put(line, marker+table_row(values))
    if not keys:
        put(table_top+1, '尚未连接电机；型号配置不代表已发现设备')
    if len(keys) > room and not compact_debug_banner:
        # The table count does not take a row from the compact controls.
        put(1, '%s  |  电机 %d–%d/%d' % (labels, start+1, min(start+room, len(keys)), len(keys)))
    _dashboard(put, control_top, dashboard_end, blocks, spacious)
    return grid


def _body_sections(app):
    from .multi_render import _target_value, b_step_summary, parameter_rows, precision_values

    selected = app.selected_key
    position_keys = '位置  [p]绝对 [r]相对 [f]正向 [b]反向'
    prompt = []
    if app.model == 2:
        row = app.ts_rows.get(app.ts_cursor, {})
        details = [
            '当前 '+_ts_value(app, row, '0x92', 'output_position_mm', 'mm')+'   目标 '+ts_target(row)+'mm',
            '物理软件范围 '+_ts_range(row, requested=True),
            '反馈实速 '+_ts_value(app, row, '0x9C', 'output_speed_mm_s', 'mm/s'),
            '起点 %s mm' % _number(row.get('origin_mm')),
            '减速比 %s   方向 %s（%s）' % (
                row.get('reduction_ratio', '未知'), row.get('direction', '未知'),
                '已登记现场核实' if row.get('ratio_field_verified') and row.get('direction_field_verified') else '配置值，未现场核实'),
        ]
        if not row:
            details[0] = app.ts_discovery_text()
        if row.get('discovery_only'):
            details = _ts_discovered_details(app, row)
        cap = _number(row.get('max_relative_mm'))
        if row.get('range_controls_travel') is not True and cap != '--':
            details[1] += '；相对上限 '+cap+' mm'
        if app.group_mode:
            nodes = app._ts_keys()
            members = ','.join(map(str, nodes)) or '无'
            details.insert(0, '组内已选 %d 台：%s' % (len(nodes), members))
        mask = app.ts_snapshot.get('managed_group_mask')
        if type(mask) is int and mask > 0:
            nodes = ','.join(str(node) for node in range(1, 33) if mask & (1 << (node - 1)))
            details.insert(1, '在途组 %s；x 联停' % nodes)
        selected_nodes = app._ts_keys()
        speeds = {app.ts_position_speed(node) for node in selected_nodes}
        if app.ts_speed_restore.keys() & set(selected_nodes):
            speed_text = '待校验'
        elif app.ts_speed_invalid.keys() & set(selected_nodes):
            speed_text = '请重设'
        else:
            speed_text = ('%gmm/s' % next(iter(speeds)) if len(speeds) == 1 else
                          '各台不同' if speeds else '--')
        controls = ['位置  [p]绝对 [r]相对  [s]设速 %s' % speed_text,
                    '设备  [b]切换抱闸 [v]手动清错 [m]机械零 [z]会话零',
                    '参数  [l]设范围 [P]完整参数']
        if not row or row.get('discovery_only'):
            controls = ['查看  [P]完整参数 [i]发现诊断']
            if not app.group_mode and app.ts_setup_available(row):
                controls.insert(0, '设置  [I]填写本台参数')
        if app.ts_edit:
            kind, nodes = app.ts_edit
            node_text = ','.join(map(str, nodes))
            if kind == 'I':
                prompt = ['[I] 节点 %s：%s_' % (node_text, app.editor),
                          '减速比,每圈mm,方向(-1/+1),物理下限mm,物理上限mm',
                          'Enter保存，Esc取消，Ctrl+U清空']
            elif kind == 'm':
                prompt = ['节点 %s：Enter确认 Esc取消' % node_text,
                          '停稳且抱闸才写 0x19；回包后需人工重新上电核实',
                          '毫米范围数值保留；重新上电后以新零点为基准']
            elif kind == 'l':
                details.insert(0, '物理反馈 '+ '；'.join('ID%d %s' % (node, _ts_physical(app, app.ts_rows[node]))
                                                 for node in nodes))
                prompt = ['[l] 节点 %s：%s_' % (node_text, app.editor),
                          '物理下限,上限（mm）；Enter确认，Esc取消']
            else:
                unit = 'mm/s' if kind == 's' else 'mm'
                prompt = ['[%s] 节点 %s：%s_  %s' % (kind, node_text, app.editor, unit),
                          '仅设 p/r 速度；Enter确认，Esc取消' if kind == 's' else
                          '输入对象锁定；Enter提交一次，Esc取消']
    else:
        unit = REGISTRY[app.model].unit
        member = app.members.get(selected)
        state = member.state if member else None
        current = '%g%s' % (state.position, unit) if state and state.fresh and state.online else '未知'
        details = ['当前 '+current+'   目标 '+(_target_value(app, selected) if selected else '无')]
        if selected:
            details += parameter_rows(app, selected)
        speed_keys = '[a]步长 [s]速度' if app.model == 0 or app.debug_mode else '[a]步长'
        controls = [position_keys, '设备  [e]使能 [d]失能 [v]清错 [m]机械零 [z]会话零',
                    '参数  '+speed_keys+' [l]范围 [P]完整参数']
        if app.model == 1 and app.debug_mode:
            requested, quantized, error = precision_values(app, selected)
            details.insert(1, '请求:%s 量化:%s 反馈-请求:%s度' % (requested, quantized, error))
            details.append(b_step_summary(app, selected))
        if app.view == 'edit':
            prompt = ['[%s] %s_；Enter提交一次，Esc取消' % (app.edit_kind, app.editor)]
        if app.exiting:
            prompt = ['承托负载后 d 本台失能，D 全部B采集']
    if app.exiting:
        if not prompt:
            prompt = ['TS5009 原生停止；等待抱闸核实报告']
        prompt.insert(0, app.exit_message or '退出中；等待原生关闭报告')
    return details, controls, prompt, _warnings(app)


def _warnings(app):
    peer_warning = ''
    if app.ts_snapshot.get('peer_control_locked'):
        mask = app.ts_snapshot.get('peer_timeout_node_mask', 0)
        nodes = ','.join('ID%d' % node for node in range(1, 33)
                         if type(mask) is int and mask & (1 << (node - 1)))
        peer_warning = 'TS5009 %s 旁台通信超时；新控制已锁止，在途反馈与停止继续，请人工核对' % (nodes or '未知节点')
    return tuple(dict.fromkeys(w for w in (app.ts_error, app.native_error, app.settings_error,
                                         app.ts_settings_error, app.log_error, peer_warning) if w))


def _result_lines(app):
    result = app.recent_result()
    if result == 'TS5009 等待会话；无 A/B USB 访问' and any(not ts_stale(app, row, '0x92') for row in app.ts_rows.values()):
        result = '已收到位置反馈'
    return _wrap(result or '暂无结果', app.cols, '  ', '  ')


def _dashboard_blocks(app, details, controls, prompt, warnings, result, budget):
    """Each block has required lines followed by optional continuation."""
    def heading(title):
        return '  [ ' + title + ' ]'

    entries = ['  '+stamp+'  '+msg.replace('\n', ' ')
               for stamp, msg in app.session_history]
    if not entries:
        entries = ['  本会话暂无操作记录']
    selection = '%s / %s' % (identity(app.selected_key), '本型号组' if app.group_mode else '本台')
    keys = ['  '+line for line in controls]
    debug_keys = (['  调试  [h]切模式 [w]每帧步幅 [k]Kp,Kd']
                  if app.model == 1 and app.debug_mode else [])
    if app.debug_mode and app.selected_key:
        # The precision table uses this column for error, so keep the
        # selected device's status visible alongside its feedback.
        if app.model == 2:
            status = ts_status(app, app.ts_rows.get(app.ts_cursor, {}))
        else:
            from .multi_render import _table_status
            status = _table_status(app, app.selected_key)
        details = [status+'  '+details[0], *details[1:]]
    detail = ['  '+line for line in details[:5]]
    blocks = [([heading('所选反馈 / '+selection), detail[0]], detail[1:]),
              ([heading('操作按键'), *keys], debug_keys)]

    if warnings:
        # Keep the first source and an overflow count visible even when a
        # prompt leaves room for only one warning line.
        limit = min(len(warnings), 4 if app.rows >= 32 else 2 if app.rows >= 24 else 1)
        warning_lines = []
        for i, warning in enumerate(warnings[:limit]):
            prefix = '持续异常  ' if not i else ' '*10
            remaining = len(warnings) - limit if i == limit - 1 else 0
            suffix = ' 另%d条' % remaining if remaining else ''
            warning_lines.append(fit(prefix+warning, app.cols-_display_width(suffix))+suffix)
        blocks.append((warning_lines, []))

    # The complete result is also available via the history key.
    blocks += [([heading('最近结果'), result[0]], result[1:]),
               ([heading('会话日志  [L]历史'+(' / 暂无记录' if not app.session_history else ''))], entries)]

    if prompt:
        title = heading('退出处理' if app.exiting else '当前输入')
        # Each logical instruction gets one line before allocating wrapped
        # continuations; an unbounded edit value cannot hide the confirm or
        # cancel instructions or take over the other blocks.
        room = budget - sum(len(required) for required, _ in blocks) - 1
        wrapped = [_wrap(text, app.cols, '  ', '  ') for text in prompt]
        prompt_lines = []
        for i, lines in enumerate(wrapped):
            count = min(len(lines), max(1, room - (len(wrapped) - i - 1)))
            if count < len(lines):
                lines = [*lines[:count-1], fit(lines[count-1]+'  ', app.cols-1)+'~']
            prompt_lines.extend(lines[:count])
            room -= count
        compact_zero = (app.model == 2 and app.ts_edit and app.ts_edit[0] == 'm'
                        and budget < sum(len(required) for required, _ in blocks) + len(prompt_lines) + 1)
        blocks.insert(0, (([] if compact_zero else [title]) + prompt_lines, []))
    return blocks


def _dashboard(put, top, bottom, blocks, spacious):
    # On compact screens useful content earns space before blank rows.
    # On tall wide screens leave a blank before every dashboard block and
    # before the global keys whenever the required content fits.
    required = [rows for rows, _ in blocks]
    extras = [lines for _, lines in blocks]
    free = bottom - top - sum(map(len, required))
    gaps = len(blocks) + 1
    separate = spacious and free >= gaps
    free -= gaps if separate else 0

    # Fill the latest receipt first, then show recent timestamps, then
    # expand selected detail and debug keys. Keep one history preview when
    # the receipt and preview compete for more than one spare row.
    result, history = len(blocks)-2, len(blocks)-1
    counts = [0]*len(blocks)
    preview = min(len(extras[history]), 5 if spacious else 2)
    counts[result] = min(len(extras[result]), max(0, free - (free > 1 and preview > 0)))
    free -= counts[result]
    counts[history] = min(preview, free)
    free -= counts[history]
    for i in range(result):
        counts[i] = min(len(extras[i]), free)
        free -= counts[i]
    for i, rows in enumerate(required):
        if separate:
            top += 1
        continuation = extras[i][-counts[i]:] if i == history and counts[i] else extras[i][:counts[i]]
        for line in [*rows, *continuation]:
            put(top, line)
            top += 1
    footer = top + separate
    put(footer, '选择  上下/Tab选台 g组控 j选 J全选  ?/F1帮助')
    put(footer+1, '安全  空格全停  x当前/本组停  q退出')
