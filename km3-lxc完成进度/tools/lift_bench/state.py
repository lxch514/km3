"""Versioned per-model/ID settings, independent of release folders and transport.

Only confirmed host configuration is stored. A replacement motor reusing the same
model and ID inherits these settings; this file deliberately has no serial claim.
Disk work runs in one writer; revision receipts never acknowledge a newer edit.
"""
from __future__ import annotations
from concurrent.futures import ThreadPoolExecutor
import copy
from fractions import Fraction
import hashlib
import json
import math
import os
from pathlib import Path
import tempfile

SCHEMA = 1
DEFAULT_STATE_FILE = '/data/km3/hwtools/lift-bench-state.json'
TS_GEOMETRY_FIELDS = ('reduction_ratio', 'travel_mm_per_output_rev', 'direction', 'minimum', 'maximum')
TS_GEOMETRY = frozenset(TS_GEOMETRY_FIELDS)
FIELDS = ({'scale', 'minimum', 'maximum', 'speed_mm_s', 'step', 'acceleration_mm_s2', 'deceleration_mm_s2'},
          {'minimum', 'maximum', 'step', 'kp', 'kd', 'torque_limit_nm'},
          TS_GEOMETRY | {'speed_mm_s'})
LABELS = ('A', 'B', 'TS5009')


def validate_member(model, values):
    if not isinstance(values, dict) or set(values)-FIELDS[model]:
        raise ValueError('成员设置包含未知字段')
    for name, value in values.items():
        try:
            finite = type(value) in (int, float) and math.isfinite(value)
        except OverflowError:
            finite = False
        if not finite:
            raise ValueError('成员设置必须是有限数值：'+name)
        if name not in ('minimum', 'maximum', 'direction') and value <= 0:
            raise ValueError('成员设置必须大于零：'+name)
        if name in ('kp', 'kd', 'torque_limit_nm') and value > {'kp':500, 'kd':5, 'torque_limit_nm':100}[name]:
            raise ValueError('B参数超过协议范围：'+name)
        if name in ('kp', 'kd') and math.floor(value / {'kp':500., 'kd':5.}[name] * 65535. + .5) == 0:
            raise ValueError('B增益量化后为零：'+name)
    for pair in (('minimum', 'maximum'), ('acceleration_mm_s2', 'deceleration_mm_s2'), ('kp', 'kd', 'torque_limit_nm')):
        if any(n in values for n in pair) and not all(n in values for n in pair):
            raise ValueError('成员设置缺少成对字段：'+','.join(pair))
    if 'minimum' in values and values['minimum'] >= values['maximum']:
        raise ValueError('成员软件范围无效：下限必须小于上限')
    if model == 2 and (TS_GEOMETRY - {'minimum', 'maximum'}) & values.keys():
        if not TS_GEOMETRY <= values.keys():
            raise ValueError('TS5009 须同时填写减速比、每圈行程、方向和物理上下限')
        ratio, travel, direction, lo, hi = (values[name] for name in TS_GEOMETRY_FIELDS)
        if not 0 < ratio <= 1_000_000 or not math.isfinite((1 << 55) / ratio):
            raise ValueError('TS5009 减速比超出原生范围')
        if not 0.01 <= travel <= 10_000:
            raise ValueError('TS5009 每圈行程须为 0.01 至 10000 mm')
        if type(direction) is not int or direction not in (-1, 1):
            raise ValueError('TS5009 方向必须为 -1 或 +1')
        # The interval must contain two distinct signed position counts after
        # the native inward quantization. Keep full precision at the boundary.
        counts_per_mm = 36000 * Fraction(ratio) * direction / Fraction(travel)
        low, high = sorted((Fraction(lo) * counts_per_mm, Fraction(hi) * counts_per_mm))
        if low < -(1 << 31) or high > (1 << 31)-1 or math.ceil(low) >= math.floor(high):
            raise ValueError('TS5009 物理范围超出可表示位置，或量化后过窄')


def _unique_pairs(pairs):
    obj = {}
    for name, value in pairs:
        if name in obj:
            raise ValueError('设置文件包含重复字段：'+name)
        obj[name] = value
    return obj


def validate_document(data):
    if not isinstance(data, dict) or set(data) != {'schema', 'members'} or type(data['schema']) is not int or data['schema'] != SCHEMA:
        raise ValueError('设置文件版本不受支持（需要schema 1）；请保留原文件并指定有效路径')
    members = data['members']
    if not isinstance(members, dict) or set(members)-set(LABELS):
        raise ValueError('设置文件型号无效')
    for model, label in enumerate(LABELS):
        rows = members.get(label, {})
        if not isinstance(rows, dict):
            raise ValueError('设置文件成员表无效')
        for identity, values in rows.items():
            if not isinstance(identity, str) or not identity.isascii() or not identity.isdigit() or str(int(identity)) != identity or not 1 <= int(identity) <= (127, 6, 32)[model]:
                raise ValueError('设置文件ID无效')
            validate_member(model, values)
    return data


def atomic_write(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=path.parent,
                                         prefix='.'+path.name+'.', delete=False) as stream:
            temporary = stream.name
            json.dump(data, stream, ensure_ascii=False, sort_keys=True, indent=2, allow_nan=False)
            stream.write('\n')
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        temporary = None
        descriptor = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(descriptor)
        finally:
            os.close(descriptor)
    finally:
        if temporary:
            try:
                os.unlink(temporary)
            except FileNotFoundError:
                pass


class MemberState:
    def __init__(self, path):
        self.path = Path(path).expanduser().absolute()
        self.data = dict(schema=SCHEMA, members={})
        self.sha256 = 'missing'
        try:
            raw = self.path.read_bytes()
        except FileNotFoundError:
            pass
        else:
            self.sha256 = hashlib.sha256(raw).hexdigest()
            self.data = validate_document(json.loads(raw, object_pairs_hook=_unique_pairs))
        self.revision = self.saved_revision = 0
        self.pending = []
        self.pool = None
        self.error = ''
        self.closed = False

    def member(self, key):
        return dict(self.data['members'].get(LABELS[key[0]], {}).get(str(key[1]), {}))

    def update(self, key, values):
        self.update_many({key: values})

    def update_many(self, mapping):
        if self.closed:
            raise RuntimeError('设置写入器已关闭')
        if not mapping:
            return
        changes = {}
        for key, values in mapping.items():
            model, identity = key
            if type(model) is not int or model not in (0, 1, 2) or type(identity) is not int or not 1 <= identity <= (127, 6, 32)[model]:
                raise ValueError('设置文件ID无效')
            merged = dict(self.member(key), **values)
            validate_member(model, merged)
            changes[key] = merged
        changed = any(self.member(key) != values for key, values in changes.items())
        if not changed and (self.pending or self.saved_revision == self.revision):
            return
        for (model, identity), values in changes.items():
            self.data['members'].setdefault(LABELS[model], {})[str(identity)] = values
        self.revision += 1
        if self.pool is None:
            self.pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix='lift-settings')
        self.pending.append((self.revision, self.pool.submit(atomic_write, self.path, copy.deepcopy(self.data))))

    def poll(self):
        receipts = []
        while self.pending and self.pending[0][1].done():
            revision, future = self.pending.pop(0)
            try:
                future.result()
                self.saved_revision = revision
                self.error = ''
                receipts.append((revision, None))
            except Exception as exc:
                self.error = '设置保存失败：%s；本次修改未确认落盘' % exc
                receipts.append((revision, self.error))
        return receipts

    def finish(self):
        """Nonblocking fence; caller keeps polling until every write is complete."""
        if self.pending:
            return False
        if self.pool and not self.closed:
            self.pool.shutdown(wait=False)
        self.closed = True
        return True


def _profile_matches(profile, values):
    # ProfileState exposes quantized physical values. Do not mistake one wire
    # acceleration unit for a discarded initial request after live calibration.
    for physical, units in (('acceleration_mm_s2', 'acceleration_units_s2'), ('deceleration_mm_s2', 'deceleration_units_s2')):
        actual = getattr(profile, physical)
        count = getattr(profile, units)
        if not math.isfinite(actual) or actual <= 0:
            return False
        tolerance = abs(actual / count) if count else 0.
        tolerance = max(tolerance, 1e-12 * max(abs(actual), abs(values[physical])))
        if abs(actual - values[physical]) > tolerance:
            return False
    return True


class PersistentSettingsWorkflow:
    """UI cache coordination; file IO is confined to MemberState's writer."""
    def _settings_init(self, member_state):
        self.member_state = member_state
        self.settings_error = ''
        self.settings_status = '设置仅本会话' if member_state is None else '设置文件已读取：'+str(member_state.path)
        self.restore_queue = []
        self.restore_active = None
        self.restore_failed = {}
        self.settings_closing = False
        self.p65_tunings = {}

    def _settings_saved(self, key, values):
        if self.member_state is None:
            return
        self.member_state.update(key, values)
        self.settings_status = '设置写入中（代次%d）' % self.member_state.revision
        self._record('member_settings_queued', model=key[0], id=key[1], values=values,
                     revision=self.member_state.revision, path=str(self.member_state.path))

    def _settings_poll(self):
        if not self.member_state:
            return
        receipts = self.member_state.poll()
        self.settings_error = self.member_state.error
        if self.settings_error:
            self.settings_status = self.settings_error
        for revision, error in receipts:
            self.settings_error = error or ''
            if error:
                self.settings_status = error
                self._say(error, 'member_settings_write_failed', revision=revision)
            elif revision == self.member_state.revision:
                self.settings_status = '设置已保存（代次%d）' % revision
            self._record('member_settings_write_finished', revision=revision,
                         current_revision=self.member_state.revision, error=error,
                         path=str(self.member_state.path))

    def _settings_opened(self):
        self.restore_queue = []
        self.restore_failed = {}
        for model, ids in self.working.items():
            for identity in sorted(ids):
                key = model, identity
                values = self.member_state.member(key) if self.member_state else {}
                self.speeds[key] = values.get('speed_mm_s', 1.)
                self.steps[key] = values.get('step', .1 if model == 0 else .2)
                if getattr(self.backend, 'initial_settings_applied', False) is not True and model == 0 and 'acceleration_mm_s2' in values:
                    self.restore_queue.append((key, 'profile', (values['acceleration_mm_s2'], values['deceleration_mm_s2'])))
                if getattr(self.backend, 'initial_settings_applied', False) is not True and model == 1 and 'kp' in values:
                    self.restore_queue.append((key, 'tuning', (values['kp'], values['kd'], values['torque_limit_nm'])))
                self._record('member_settings_loaded', model=model, id=identity, values=values,
                             settings_schema=SCHEMA, path=str(self.member_state.path) if self.member_state else None,
                             sha256=self.member_state.sha256 if self.member_state else None)
        # Scale/range enter native's member config before the owner is created.
        # Effective readback below, never Python values, establishes application.
        for key in [(m, i) for m, ids in self.working.items() for i in sorted(ids)]:
            cfg = self.backend.effective_config(*key)
            values = self.member_state.member(key) if self.member_state else {}
            for name in ('scale', 'minimum', 'maximum'):
                if name in values and getattr(cfg, name) != values[name]:
                    self.restore_failed.setdefault(key, {})[name] = '持久%s未生效' % name
            if getattr(self.backend, 'initial_settings_applied', False) is True:
                names = ('acceleration_mm_s2', 'deceleration_mm_s2') if key[0] == 0 else ('kp', 'kd', 'torque_limit_nm')
                if names[0] in values:
                    effective = self.backend.profile(*key) if key[0] == 0 else self.backend.p65_tuning(*key)
                    kind = 'profile' if key[0] == 0 else 'tuning'
                    actual = {name:getattr(effective,name) for name in names}
                    mismatch = (not _profile_matches(effective, values) if key[0] == 0 else
                                any(actual[name] != values[name] for name in names))
                    if mismatch:
                        self.restore_failed.setdefault(key, {})[kind] = '持久初始参数读回不符；本台运动已阻止'
                    self._record('member_settings_initial_parameter_effective', model=key[0], id=key[1],
                                 kind=kind, expected={name:values[name] for name in names}, effective=actual,
                                 error=self.restore_failed.get(key, {}).get(kind))
            self._record('member_settings_initial_effective', model=key[0], id=key[1],
                         scale=cfg.scale, minimum=cfg.minimum, maximum=cfg.maximum,
                         error=self.restore_failed.get(key))

    def _settings_restore_poll(self):
        if self.exiting or not self.backend:
            return
        if self.restore_active:
            key, kind = self.restore_active
            if key in self.parameter_pending:
                return
            self.restore_active = None
        if not self.restore_queue:
            return
        # Startup capture remains exactly the existing one attempt. Restoration
        # itself never sends FD, FC, zero or a target and never retries admission.
        if self.startup_acquisition_state not in ('satisfied', 'failed', 'cancelled'):
            return
        if self.pending_actions or self.parameter_pending or self.bulk:
            return
        key, kind, values = self.restore_queue.pop(0)
        if self._model_busy(key[0]):
            self.restore_queue.insert(0, (key, kind, values))
            return
        import time
        from .abi import SET_PROFILE
        action = SET_PROFILE if kind == 'profile' else 20
        baseline = self.backend.action_result(*key, action)[0]
        result = (self.backend.set_profile(*key, *values) if kind == 'profile' else
                  self.backend.set_p65_tuning(*key, *values))
        self._record('member_settings_restore_submitted', model=key[0], id=key[1],
                     kind=kind, values=values, admission_rc=result)
        if result:
            message = '持久参数恢复未受理：错误码%d；本台运动已阻止，t/k手动重设' % result
            self.restore_failed.setdefault(key, {})[kind] = message
            self._say(message)
            return
        self.parameter_pending[key] = dict(action=action, baseline=baseline,
            started=time.monotonic(), source='restore', kind=kind, expected=values)
        self.restore_active = key, kind

    def _settings_blocked(self, keys):
        if self.restore_queue or self.restore_active:
            self._say('持久参数恢复中；等待逐台真实结果，空格/x停止、q退出')
            return True
        failed = [key for key in keys if key in self.restore_failed]
        if failed:
            self._say('持久参数未生效，运动未提交：'+ ' / '.join('[%s]ID%d %s' % ('AB'[k[0]], k[1], '；'.join(self.restore_failed[k].values())) for k in failed))
            return True
        return False

    def _settings_clear_failures(self, key, kinds):
        failures = self.restore_failed.get(key)
        if failures:
            for kind in kinds:
                failures.pop(kind, None)
            if not failures:
                del self.restore_failed[key]

    def _settings_parameter_finished(self, key, pending, result, values):
        if pending.get('source') == 'restore':
            expected = pending['expected']
            actual = tuple(values[n] for n in (('acceleration_mm_s2', 'deceleration_mm_s2') if key[0] == 0 else ('kp', 'kd', 'torque_limit_nm')))
            expected_values = dict(zip(('acceleration_mm_s2', 'deceleration_mm_s2'), expected)) if key[0] == 0 else None
            if not result and ((not _profile_matches(self.profiles[key], expected_values)) if key[0] == 0 else actual != expected):
                result = 2005
            self._record('member_settings_restore_finished', model=key[0], id=key[1],
                         result=result, expected=expected, effective=values)
        if result:
            if pending.get('source') == 'restore':
                message = '持久参数恢复失败；本台运动已阻止，t/k手动重设'
                self.restore_failed.setdefault(key, {})[pending['kind']] = message
                self._say(message)
        else:
            self._settings_clear_failures(key, ('profile',) if key[0] == 0 else ('tuning',))
            self._settings_saved(key, values)

    def _parameters_poll(self):
        previous = dict(self.parameter_pending)
        super()._parameters_poll()
        for key, pending in previous.items():
            if key[0] == 0 and pending['action'] == 18 and key not in self.parameter_pending:
                _, result = self.backend.action_result(*key, 18)
                profile = self.profiles[key]
                self._settings_parameter_finished(key, pending, result,
                    dict(acceleration_mm_s2=profile.acceleration_mm_s2, deceleration_mm_s2=profile.deceleration_mm_s2))
        query = getattr(self.backend, 'p65_tuning', None)
        if not callable(query):
            return
        for identity in sorted(self.working[1]):
            key = 1, identity
            tuning = self.p65_tunings[key] = query(*key)
            pending = self.parameter_pending.get(key)
            if not pending or pending['action'] != 20:
                continue
            sequence, result = self.backend.action_result(*key, 20)
            if sequence <= pending['baseline']:
                continue
            values = dict(kp=tuning.kp, kd=tuning.kd, torque_limit_nm=tuning.torque_limit_nm)
            text = 'B主机参数已确认，后续控制生效；原保持帧不变' if not result else 'B参数失败，保留原值；错误码%d' % result
            self._record('p65_tuning_finished', model=1, id=identity, result=result,
                         completion=sequence, **values, effective_kp=tuning.effective_kp,
                         effective_kd=tuning.effective_kd)
            self._parameter_message(key, text)
            self._settings_parameter_finished(key, pending, result, values)
            self._bulk_member_finished(key, result, text)
            del self.parameter_pending[key]

    def _submit_tuning(self, key, values):
        import time
        baseline = self.backend.action_result(*key, 20)[0]
        # Keep authority consumed if an exceptional call has an unknown outcome.
        self.parameter_pending[key] = dict(action=20, baseline=baseline, started=time.monotonic())
        result = self.backend.set_p65_tuning(*key, *values)
        self._record('p65_tuning_submitted', model=key[0], id=key[1], kp=values[0], kd=values[1],
                     torque_limit_nm=values[2], admission_rc=result)
        if result:
            del self.parameter_pending[key]
        self._say('B参数已入队，等待本台真实结果' if not result else 'B参数未受理：错误码%d；保留原值' % result)
        return result
