"""Read a lift-bench session locally; malformed or incomplete records are reported."""
import argparse
import json
from pathlib import Path
from .errors import ChineseParser, error_text, device_error_text, sdo_abort_text, action_name, exception_text, p65_fault_text


def explained_record(row):
    """补中文解释，不改原日志；机器字段、数字及对象地址原样保留。"""
    view = dict(row)
    action = row.get('action')
    if type(action) is int:
        view['action_text'] = action_name(action)
    context = ('admission' if row.get('admission_rc') else 'special' if action in (3,10,14,15,17)
               else 'motion' if row.get('motion_timed_out') or 'execute' in str(row.get('event', '')) else None)
    for key in ('result', 'error', 'admission_rc', 'motion_stop_error'):
        code = row.get(key)
        if type(code) is int:
            view[key+'_text'] = error_text(code, context)
    for key in ('603F', '603f', 'error_603f', 'last_error_603f'):
        if key in row:
            try:
                code = int(row[key], 0) if isinstance(row[key], str) else row[key]
                view[key+'_text'] = device_error_text(code)
            except (ValueError, TypeError):
                view[key+'_text'] = '设备原码格式无法识别，请核对原始日志'
    if row.get('model') == 0 and type(row.get('last_device_error')) is int:
        view['last_device_error_text'] = '历史'+device_error_text(row['last_device_error'])
    if row.get('model') == 1 and type(row.get('fault_bits')) is int:
        view['fault_bits_text'] = p65_fault_text(row['fault_bits'])
    if type(row.get('abort_code')) is int and row['abort_code']:
        view['abort_text'] = sdo_abort_text(row['abort_code'], row.get('index'), row.get('subindex'), row.get('direction'))
    if isinstance(row.get('message'), str) and row['message'].isascii():
        view['message'] = '原始消息见日志诊断字段'
    for key in ('diagnostic', 'error'):
        if key in view and isinstance(view[key], (dict, str)):
            view[key] = '原始诊断见日志文件'
    return view


def record_time_us(row):
    if type(row.get('mono_ns')) is int:
        return row['mono_ns'] // 1000
    if type(row.get('mono_us')) is int:
        return row['mono_us']
    return None


def newer_record(timestamp, previous):
    return previous is None or (timestamp is not None and timestamp >= previous)


def summarize(directory):
    root = Path(directory)
    lines = ["会话目录: " + str(root)]
    bad = missing = 0
    metadata = {}
    for name in ("ui-session.json", "session.json"):
        path = root / name
        if not path.is_file():
            missing += 1
            continue
        try:
            obj = json.loads(path.read_text(encoding="utf-8"))
            if isinstance(obj, dict):
                metadata.update(obj.get("metadata", obj))
            else:
                bad += 1
        except (OSError, UnicodeError, ValueError, TypeError):
            bad += 1
    for key, label in (("source_sha", "源码 SHA"), ("config_sha", "配置 SHA"),
                       ("abi", "ABI"), ("mock", "模拟"), ("members", "成员"),
                       ("working_set", "工作集"), ("units", "单位"), ("paths", "路径")):
        lines.append("%s: %s" % (label, metadata.get(key, "未知")))
    paths = sorted(root.rglob("*.jsonl")) if root.is_dir() else []
    # Rotated records are older at higher suffixes; active file comes last.
    ui = sorted(root.glob("ui-events.jsonl.*"), key=lambda p: int(p.suffix[1:]) if p.suffix[1:].isdigit() else -1, reverse=True)
    if (root / "ui-events.jsonl").is_file():
        ui.append(root / "ui-events.jsonl")
    else:
        missing += 1
    last_zero = last_result = None
    last_zero_time = last_result_time = None
    rejects, unknowns, skews = [], [], []
    for path in list(dict.fromkeys(ui + sorted(root.rglob('operations.jsonl')))):
        try:
            # Decode each physical line strictly: a corrupt UTF-8 byte inside
            # valid JSON is a bad record, not a replacement-character success.
            with path.open("rb") as stream:
                for raw in stream:
                    try:
                        row = json.loads(raw.decode("utf-8", errors="strict"))
                        if not isinstance(row, dict):
                            raise ValueError("not an object")
                        event = str(row.get("event", ""))
                        text = json.dumps(explained_record(row), ensure_ascii=False)
                        timestamp = record_time_us(row)
                        if ("zero" in event.lower() or "机械零" in event or row.get('action') in (10,15)) and newer_record(timestamp, last_zero_time):
                            last_zero = text
                            last_zero_time = timestamp
                        if (any(x in event.lower() for x in ("completion", "result", "finished")) or type(row.get('result')) is int) and newer_record(timestamp, last_result_time):
                            last_result = text
                            last_result_time = timestamp
                        if any(x in event.lower() for x in ("reject", "denied", "refus")) or row.get("admission_rc") not in (None, 0):
                            rejects.append(text)
                        if event != "session_metadata" and ("unknown" in text.lower() or "未知" in text):
                            unknowns.append(text)
                        if "skew" in text.lower():
                            skews.append(text)
                    except (UnicodeError, ValueError, TypeError):
                        bad += 1
        except OSError:
            missing += 1
    for label, value in (("机械零最近事件", last_zero), ("最近结果", last_result),
                         ("拒绝", "\n".join(rejects)), ("未知", "\n".join(unknowns)),
                         ("组发送时间差", "\n".join(skews))):
        lines.append("%s: %s" % (label, value or "无记录"))
    lines.append("日志路径: " + (", ".join(str(p) for p in sorted(set(paths + ui)) if p.exists()) or "无"))
    lines.append("缺失文件: %d；坏行或坏文件: %d" % (missing, bad))
    return "\n".join(lines)


def main():
    parser = ChineseParser(description="只读汇总抬降会话日志")
    parser.add_argument("session", help='会话日志目录')
    args = parser.parse_args()
    try:
        print(summarize(args.session))
    except OSError as exc:
        parser.exit(1, '日志汇总失败：'+exception_text(exc)+'\n')


if __name__ == "__main__":
    main()
