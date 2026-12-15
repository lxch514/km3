"""Compatibility entry: TS5009 uses the shared live motor working-set UI."""
import json
import sys
from pathlib import Path

def read_config(path=None):
    source = Path(path) if path else Path(__file__).with_name("config.example.json")
    value = json.loads(source.read_text(encoding="utf-8"),
                       parse_constant=lambda text: (_ for _ in ()).throw(ValueError("非有限JSON数字")))
    if not isinstance(value, dict):
        raise ValueError("配置根必须是对象")
    return value


def preview(config):
    # Only configuration labels are shown. No IDs, measurements, unit conversions
    # or simulated motor states are invented in Python.
    return {"nodes": [{"node_id": row.get("node_id"), "role": {"brush":"毛刷","scraper":"刮条","unassigned":"未分配（毛刷/刮条待定）"}.get(row.get("role","unassigned"),"配置角色无效，待C++验证"),
        "configuration":row,"field_verified":row.get("field_verified",{}),
        "brake": "未知", "reduction_ratio":row.get("reduction_ratio"),
        "direction":row.get("direction"), "jog_max_raw":row.get("jog_max_raw"),
        "jog_speed_dps":row.get("jog_speed_dps"), "soft_min_raw":row.get("soft_min_raw"),
        "soft_max_raw":row.get("soft_max_raw"), "configuration_only":True,
        "samples":{}} for row in config.get("nodes", [])]}


def main(argv=None):
    from lift_bench.__main__ import main as unified_main
    args = list(sys.argv[1:] if argv is None else argv)
    forwarded = []
    for argument in args:
        if argument == '--library':
            forwarded.append('--ts5009-library')
        elif argument.startswith('--library='):
            forwarded.append('--ts5009-library='+argument.split('=', 1)[1])
        else:
            forwarded.append(argument)
    return unified_main(['--models', 'ts5009', '--legacy-ts-config', *forwarded])


if __name__ == '__main__':
    raise SystemExit(main())
