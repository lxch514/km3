"""Split optional model config before the legacy AB strict parser sees it."""
import json
from pathlib import Path


def read_config(path=None, models=(0, 1, 2), legacy_ts=False):
    data = {}
    if path:
        data = json.loads(Path(path).read_text(encoding='utf-8'),
                          parse_constant=lambda _: (_ for _ in ()).throw(ValueError('非有限JSON数字')))
    if not isinstance(data, dict):
        raise ValueError('配置根必须为对象')
    if legacy_ts and 'nodes' in data and 'ts5009' not in data:
        data = {'ts5009': data}
    ts = data.pop('ts5009', None)
    if ts is not None and 2 in models:
        if not isinstance(ts, dict) or not isinstance(ts.get('nodes'), list) or not ts['nodes']:
            raise ValueError('ts5009 必须包含显式非空 nodes；完整schema继续由原生验证')
        if ts.get('interface', 'can1') != 'can1' or ts.get('bus', 'can-2') != 'can-2':
            raise ValueError('TS5009 只允许 can-2（can1）')
        if len(ts['nodes']) > 4:
            raise ValueError('ts5009 配置最多支持四个节点')
        ids = [row.get('node_id') if isinstance(row, dict) else None for row in ts['nodes']]
        if any(type(node) is not int or not 1 <= node <= 32 for node in ids) or len(set(ids)) != len(ids):
            raise ValueError('TS5009 节点必须为显式不重复的1..32整数')
    if set(models) & {0, 1}:
        from .abi import load_config
        ab = load_config(data=data)
    else:
        # Do not construct/validate the AB config or access a USB library on a
        # TS-only route. Existing AB keys in a combined config are left inert.
        ab = {}
    return ab, ts if 2 in models else None


def ts_state_path(base):
    path = Path(base).expanduser()
    return path.with_name(path.stem + '-ts5009' + path.suffix)


def overlay_ts_ranges(config, state):
    if config is None:
        return None
    result = dict(config)
    result['nodes'] = []
    for node in config['nodes']:
        row = dict(node)
        saved = state.member((2, row['node_id'])) if state else {}
        if 'minimum' in saved:
            row['bench_min_mm'] = saved['minimum']
            row['bench_max_mm'] = saved['maximum']
        result['nodes'].append(row)
    return result

def snapshot_ts_member_settings(state):
    """Copy the validated startup settings for the owner without sharing UI state."""
    saved = {}
    if state is not None:
        for node in range(1, 33):
            row = state.member((2, node))
            if row:
                saved[node] = row
    return saved
