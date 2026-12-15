"""Model capabilities are UI facts; protocol and unit conversion stay native."""
from dataclasses import dataclass


@dataclass(frozen=True)
class Model:
    code: int
    token: str
    label: str
    unit: str
    capabilities: frozenset
    group_policy: str


MODELS = (
    Model(0, 'a', 'PMMP', 'mm', frozenset('rpfba sedvzmclktn!'.replace(' ', '')), 'native'),
    Model(1, 'b', 'P65MAX-S', '度', frozenset('rpfbaedvzmlk!'), 'native'),
    Model(2, 'ts5009', 'TS5009', 'mm', frozenset('rspbvmzl'), 'native'),
)
REGISTRY = {m.code: m for m in MODELS}
BY_TOKEN = {m.token: m for m in MODELS}


def parse_models(text):
    tokens = text.lower().split(',')
    if not tokens or any(t not in BY_TOKEN for t in tokens) or len(set(tokens)) != len(tokens):
        raise ValueError('--models 必须为 a,b,ts5009 的非重复逗号列表')
    return tuple(BY_TOKEN[t].code for t in tokens)


def identity(key):
    return '%s ID%s' % (REGISTRY[key[0]].label, key[1]) if key else '尚未选择电机'
