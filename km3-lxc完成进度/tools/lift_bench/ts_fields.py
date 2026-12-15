"""Shared TS5009 presentation labels; contains no sessions or protocol IO."""
FIELD_LABELS = {'node_id': '节点ID',
 'role': '角色',
 'side': '侧别',
 'reduction_ratio': '减速比',
 'direction': '方向',
 'travel_mm_per_output_rev': '每输出轴转行程mm',
 'max_relative_mm': '单次相对位移上限mm',
 'range_min_mm': '有效物理软件下限mm',
 'range_max_mm': '有效物理软件上限mm',
 'range_requested_min_mm': '请求物理软件下限mm',
 'range_requested_max_mm': '请求物理软件上限mm',
 'range_controls_travel': '物理范围限制位置行程',
 'physical_position_mm': '物理位置mm',
 'automatic_brake_pending': '自动抱闸待确认',
 'automatic_brake_used': '已使用自动抱闸',
 'automatic_brake_confirmed': '自动抱闸已确认',
 'managed_group_member': '在途组成员',
 'jog_max_raw': '单次上限raw',
 'cumulative_max_raw': '累计上限raw',
 'jog_speed_dps': '点动速度dps',
 'soft_min_raw': '软件下限raw',
 'soft_max_raw': '软件上限raw',
 'reply_timeout_ms': '应答超时ms',
 'max_preflight_age_ms': '安全快照有效ms',
 'arrival_tolerance_raw': '到位容差raw',
 'stationary_speed_dps': '稳定速度容差dps',
 'overspeed_instant_percent': '瞬时速度阈值%',
 'overspeed_sustained_percent': '持续速度阈值%',
 'overspeed_sustain_ms': '持续偏差时限ms',
 'brake_ack_contract_verified': '抱闸ACK单响应契约已核实',
 'brake_ack_evidence': '抱闸ACK契约证据',
 'response_policy': '应答ID策略',
 'response_evidence': '应答证据',
 'motor_state_profile': '运行态配置',
 'state_profile_evidence': '运行态证据',
 'allow_identical_read_responses': '允许同形只读应答',
 'rx_origin_evidence': '接收来源证据',
 'schema': '配置版本',
 'bus': '总线',
 'interface': '接口',
 'bitrate': '位速率',
 'bitrate_source': '位速率来源',
 'field_verified': '现场核实标记',
 'nodes': '节点配置',
 'log_dir': '日志目录'}


def range_endpoint_text(value):
    """Shortest round-tripping text, also used as the editable request."""
    text = repr(value)
    return text[:-2] if text.endswith('.0') else text


def value_text(key, value):
    if type(value) is bool:
        return '是' if value else '否'
    if value is None:
        return '未设限' if key.startswith(('soft_', 'range_')) else '未知'
    if key == 'role' and isinstance(value,str):
        return {'unassigned':'未分配','brush':'毛刷','scraper':'刮条'}.get(value,value)
    if key == 'side' and isinstance(value,str):
        return {'unspecified':'未分配','left':'左','right':'右'}.get(value,value)
    if key == 'field_verified' and isinstance(value,dict):
        return '、'.join(FIELD_LABELS.get(name,name)+('已登记现场核实' if flag is True else '未现场核实')
                        for name,flag in value.items()) or '未登记'
    return str(value)
