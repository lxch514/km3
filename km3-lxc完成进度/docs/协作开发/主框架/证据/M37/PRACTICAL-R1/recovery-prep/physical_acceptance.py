#!/usr/bin/env python3
"""M37 bounded physical acceptance. Real execution requires Root-reviewed SHA.

Only abi.Backend owns CAN. This file never creates a CAN socket, encodes a
request, converts motor units, retries a failed transaction, or clears faults.
External failure MUST NOT call Backend.close(): Close can perform ordinary IO.
The real entry point persists evidence then os._exit() so OS closes the fd.
"""
import argparse
import copy
import datetime
import hashlib
import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import re
import shlex
import signal
import subprocess
import sys
import time
import traceback

SOURCE_SHA = '1aa68eb7b2ff4d994a900a1520e705a067215fd9'
LIB_SHA = '8c43979b42afc5a0a87f870c3845d2b4d626faeca1e9f8f742792dce81f2f9cd'
MANIFEST_SHA = '0e05245ab95be3c8f4bc3e833411960592eae9a8da237c144402b8af09a49212'
CONFIG_SHA = '6f778b97f4aafbe6725adf597ab267cdf4a1126c4eebb7ae28ae05128ef1ee27'
DEVICE_SHA = '44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6'
BOOT = '44c7e872-7254-494c-af3e-4f8b8bdc6eb1'
BASE = Path('/data/km3/ts5009-lift')
INSTALL = Path('/data/km3/hwtools/ts5009-bench-1aa68eb7b2ff')
STOP, RUN, BRAKE_APPLY, BRAKE_RELEASE, JOG, RETURN_ORIGIN = range(1, 7)
APPLIED, RELEASED = '刹住', '释放'
NODES = (1, 3)
SAFETY = ('0x9A', '0x9C', '0x8C', '0x92')
FULL = SAFETY + ('0x90', '0x94')
DEFAULT_TABLES = {'J2': (3600, 3600), 'J4': (18000, 3600), 'J6': (18000, 3600)}
CONTRACT = ('原厂协议PDF p8/p9每请求一帧回复；独占、串行、单owner；'
            '冻结SocketCanDevice HAL关闭本地TX回灌/自身接收。此key仅标契约适用，'
            '首次物理8C写/ACK/独立读取行为由本轮逐项验证，非已实物验证或额定制动力验证。')


class AcceptanceError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise AcceptanceError(message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def safe_file(root, name):
    path = PurePosixPath(name)
    require(name and path.as_posix() == name and not path.is_absolute() and
            all(p not in ('.', '..') for p in path.parts), 'unsafe package path')
    target = root
    for part in path.parts:
        target = target / part
        require(not target.is_symlink(), 'package symlink: '+str(target))
    require(target.is_file(), 'package file missing: '+str(target))
    return target


def checksum_file(root, name):
    result = {}
    for line in safe_file(root, name).read_text().splitlines():
        match = re.fullmatch(r'([0-9a-f]{64})  (.+)', line)
        require(match is not None, 'invalid checksum entry')
        sha, entry = match.groups()
        require(entry not in result and digest(safe_file(root, entry)) == sha,
                'checksum duplicate/mismatch: '+entry)
        result[entry] = sha
    require(result, 'empty checksums')
    return result


def package(root):
    require(root.is_dir() and not root.is_symlink(), 'installation directory mismatch')
    require(digest(safe_file(root, 'MANIFEST.json')) == MANIFEST_SHA, 'frozen manifest mismatch')
    manifest = json.loads(safe_file(root, 'MANIFEST.json').read_text())
    require(manifest['source_sha'] == SOURCE_SHA and manifest['architecture'] == 'aarch64',
            'package source/architecture mismatch')
    names = set()
    for entry in manifest['files']:
        name = entry['path']
        require(name not in names, 'duplicate manifest path')
        names.add(name)
        path = safe_file(root, name)
        require(path.stat().st_size == entry['size'] and digest(path) == entry['sha256'],
                'manifest mismatch: '+name)
    sums = checksum_file(root, 'SHA256SUMS')
    require(set(sums) == names | {'MANIFEST.json'}, 'manifest checksum coverage')
    ins = checksum_file(root, 'INSTALL-SHA256SUMS')
    require(set(ins) == {'config.json', 'INSTALL-RECEIPT.json'}, 'installation coverage')
    receipt = json.loads(safe_file(root, 'INSTALL-RECEIPT.json').read_text())
    require(receipt['source_sha'] == SOURCE_SHA and
            receipt['generated_config_sha256'] == ins['config.json'] == CONFIG_SHA,
            'receipt/config SHA mismatch')
    cfg = json.loads(safe_file(root, 'config.json').read_text())
    require(cfg['schema'] == 1 and cfg['interface'] == 'can1' and cfg['bus'] == 'can-2' and
            cfg['bitrate'] == 1000000 and str(cfg['bitrate_source']).strip(), 'bus config')
    require(len(cfg['nodes']) == 2 and {n['node_id'] for n in cfg['nodes']} == set(NODES), 'nodes')
    for row in cfg['nodes']:
        require(row['response_policy'] == 'verified_same_id' and row['response_evidence'] and
                row['allow_identical_read_responses'] is True and row['rx_origin_evidence'] and
                row['field_verified']['allow_identical_read_responses'] is True,
                'response origin evidence missing')
        profile = 'pdf_00_10' if row['node_id'] == 1 else 'firmware_20_30'
        require(row['motor_state_profile'] == profile and row['state_profile_evidence'], 'state profile')
    libraries = [root / name for name in names if Path(name).name == 'libkm3_ts5009_bench.so']
    require(len(libraries) == 1 and digest(libraries[0]) == LIB_SHA, 'frozen ARM library mismatch')
    adapters = [root / name for name in names if name.endswith('ts5009_bench/abi.py')]
    require(len(adapters) == 1, 'ABI adapter missing or ambiguous')
    return cfg, libraries[0], adapters[0]


class Evidence:
    """Own directory only; no recursive discovery/copying of previous bench logs."""
    def __init__(self, root=None):
        if root is None:
            stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
            root = BASE / (stamp+'-physical-accept')
        self.root = Path(root)
        self.root.mkdir(parents=True, exist_ok=False)
        self.events = []
        self.commands = []
        self.stream = (self.root/'api.jsonl').open('w', encoding='utf-8')
        print('EVIDENCE '+str(self.root), flush=True)

    def event(self, row):
        self.events.append(copy.deepcopy(row))
        self.stream.write(json.dumps(row, ensure_ascii=False, separators=(',', ':'))+'\n')

    def save(self, name, value):
        (self.root/name).write_text(json.dumps(value, ensure_ascii=False, indent=2)+'\n')

    def command(self, args, check=True, timeout=15):
        print('COMMAND '+shlex.join(args), flush=True)
        begin = dict(monotonic_ns=time.monotonic_ns(), realtime_ns=time.time_ns())
        try:
            proc = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
            out, err, rc = proc.stdout, proc.stderr, proc.returncode
        except subprocess.TimeoutExpired as exc:
            out, err, rc = exc.stdout or b'', exc.stderr or b'', 124
        except OSError as exc:
            out, err, rc = b'', str(exc).encode(), 127
        index = '%04d' % (len(self.commands)+1)
        (self.root/(index+'.stdout.raw')).write_bytes(out)
        (self.root/(index+'.stderr.raw')).write_bytes(err)
        self.commands.append(dict(command=args, begin=begin,
                                  end=dict(monotonic_ns=time.monotonic_ns(), realtime_ns=time.time_ns()),
                                  rc=rc, stdout=index+'.stdout.raw', stderr=index+'.stderr.raw'))
        if check:
            require(rc == 0, 'command failed rc=%d: %s' % (rc, shlex.join(args)))
        return out, err, rc

    def sync(self):
        self.stream.flush()
        os.fsync(self.stream.fileno())
        for path in self.root.rglob('*'):
            # This root is exclusively this run, never BASE or historical logs.
            if path.is_file() and not path.is_symlink():
                with path.open('rb') as stream:
                    os.fsync(stream.fileno())
        fd = os.open(self.root, os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


class Clock:
    monotonic_ns = staticmethod(time.monotonic_ns)
    time_ns = staticmethod(time.time_ns)
    sleep = staticmethod(time.sleep)


def node(snapshot, ident):
    rows = [r for r in snapshot['nodes'] if r['node_id'] == ident]
    require(len(rows) == 1, 'missing/duplicate snapshot node')
    return rows[0]


def frame_bytes(frame):
    require(frame['dlc'] == 8 and not frame['extended'] and not frame['remote'] and not frame['fd'],
            'unexpected frame flags')
    require(re.fullmatch(r'(?:[0-9A-Fa-f]{2} ){7}[0-9A-Fa-f]{2}', frame['hex']) is not None,
            'malformed frame hex')
    return bytes.fromhex(frame['hex'])


def audit(snapshot, allowed, success=True):
    trace = snapshot['tx_audit']
    require(trace['overflow'] is False, 'TX audit overflow')
    for frame in trace['records']:
        data = frame_bytes(frame)
        require(frame['id'] in (0x141, 0x143) and data[0] in allowed, 'forbidden TX')
        if data[0] == 0x8C:
            require(data[1] in allowed[0x8C] and data[2:] == bytes(6), 'forbidden brake TX')
        elif data[0] == 0xA4:
            # Audit decoding only. Never construct requests or translate motor units.
            require(data[1] == 0 and 0 < int.from_bytes(data[2:4], 'little') <= 18000,
                    'A4 speed exceeds physical recipe')
        else:
            require(data[1:] == bytes(7), 'forbidden nonzero read/STOP payload')
        require(frame['send_attempted'] is True, 'TX not attempted')
        if success:
            require(frame['hal_accepted'] is True and frame['hal_error'] == 0, 'HAL TX failed')


class Runner:
    """Dependency-injected runner; execute() never exits the test process."""
    def __init__(self, factory, config, evidence, clock=None, tables=None, capture_guard=None):
        self.factory, self.config, self.ev = factory, copy.deepcopy(config), evidence
        self.clock = clock or Clock()
        self.tables = dict(DEFAULT_TABLES if tables is None else tables)
        self.backend = None
        self.active_node = None
        self.capture_guard = capture_guard
        self.snapshot_timing = None
        self.mode = None
        self.failed = False
        self.initial = {}
        self.control_origin = {}
        self.temperature = {}
        self.total_raw = 0
        self.budgets = {n: 0 for n in NODES}
        self.previous_fresh = {}
        self.trend_fresh = {}
        self.summary = dict(success=False, electrical_success=False, j6_stop_performance_verified=False,
                            fresh_trend=[], source_sha=SOURCE_SHA, nodes={}, checks=[],
                            skipped=[], failure=None, stop_only=False, control_created=False,
                            mechanical=dict(acoustic='unknown: no acoustic observation channel',
                                            rated_brake_force='unknown', peak_speed='unknown',
                                            physical_emergency_stop='not exercised',
                                            reduction_ratio='configuration only, not calibrated',
                                            node_roles='unassigned'))

    def stamp(self):
        return dict(monotonic_ns=self.clock.monotonic_ns(), realtime_ns=self.clock.time_ns())

    def check(self, condition, label, **details):
        self.summary['checks'].append(dict(check=label, passed=bool(condition), **details))
        require(condition, label)

    def pure_snapshot(self):
        begin = self.stamp()
        try:
            return self.backend.snapshot()
        finally:
            self.snapshot_timing = dict(begin=begin, end=self.stamp())

    def capture_before(self):
        if self.capture_guard is not None:
            self.capture_guard.before()

    def capture_after(self, event):
        if self.capture_guard is not None:
            self.capture_guard.after(event)


    def call(self, label, method, *args, emergency=False):
        require(not self.failed or emergency, 'ordinary IO forbidden after external failure')
        if not emergency:
            self.capture_before()
        if method != 'refresh':
            print('API '+label, flush=True)
        try:
            before = self.pure_snapshot()
        except BaseException:
            if not emergency:
                raise
            before = None
        snapshot_before_timing = self.snapshot_timing
        begin = self.stamp()
        error = None
        result = None
        try:
            result = getattr(self.backend, method)(*args)
        except BaseException as exc:
            error = exc
        end = self.stamp()
        try:
            after = result[1] if method == 'close' and result is not None else self.pure_snapshot()
        except BaseException as exc:
            after = None
            if error is None:
                error = exc
        event = dict(label=label, mode=self.mode, method=method, args=list(args), begin=begin,
                     end=end, before=before, after=after,
                     snapshot_before_timing=snapshot_before_timing,
                     snapshot_after_timing=self.snapshot_timing if method != 'close' else None,
                     error=None if error is None else '%s: %s' % (type(error).__name__, error))
        self.ev.event(event)
        if after is not None:
            self.trend(after, label)
        if not emergency:
            try:
                self.capture_after(event)
            except BaseException as capture_error:
                if error is None:
                    raise
                self.summary.setdefault('secondary_failures', []).append('capture after API failure: '+str(capture_error))
            if event.get('contract_conditional_rx_correspondence'):
                self.summary.setdefault('incremental_brake_rx_gates', []).append(
                    dict(label=label, correspondence=event['contract_conditional_rx_correspondence']))
        if error is not None:
            raise error
        require(after is not None, 'missing after snapshot')
        if not emergency:
            allowed = {0x9A: (), 0x9C: (), 0x8C: (0x10,), 0x92: (), 0x90: (), 0x94: ()}
            if method == 'action':
                action = args[1]
                if action == STOP:
                    allowed = {0x81: ()}
                elif action in (BRAKE_APPLY, BRAKE_RELEASE):
                    allowed[0x8C] += (0 if action == BRAKE_APPLY else 1,)
                else:
                    require(action in (JOG, RETURN_ORIGIN), 'forbidden action')
                    allowed[0xA4] = ()
            elif method == 'close' and self.mode == 'control':
                allowed[0x81] = ()
                # Both nodes must already be restored; no implicit brake write.
            audit(after, allowed)
        return after if method != 'close' else result

    def create(self, cfg, readonly):
        require(not self.failed and self.backend is None, 'session reuse forbidden')
        self.mode = 'readonly' if readonly else 'control'
        self.capture_before()
        print('API create '+self.mode, flush=True)
        begin = self.stamp()
        error = None
        try:
            self.backend = self.factory(cfg, readonly)
        except BaseException as exc:
            error = exc
        create_end = self.stamp()
        created_snapshot = self.pure_snapshot() if self.backend is not None else None
        self.ev.event(dict(label='create '+self.mode, mode=self.mode, method='create', args=[],
                           begin=begin, end=create_end, before=None, after=created_snapshot,
                           snapshot_after_timing=self.snapshot_timing,
                           error=None if error is None else str(error)))
        if error:
            raise error
        snapshot = created_snapshot
        if self.capture_guard is not None:
            self.capture_guard.before()
        require(snapshot['readonly'] is readonly and snapshot['mock'] is False, 'session identity')
        require(snapshot['tx_count'] == 0 and not snapshot['tx_audit']['records'], 'create wrote CAN')
        if not readonly:
            self.summary['control_created'] = True

    def restoration_origin(self, ident):
        if ident in self.control_origin:
            return self.control_origin[ident]
        return self.initial[ident]['multi_angle_raw']

    def stationary_limit(self, ident):
        return next(row for row in self.config['nodes'] if row['node_id'] == ident).get('stationary_speed_dps', 20)

    def trend(self, snapshot, label):
        # Every distinct fresh speed/position visible through the ABI is retained;
        # cached snapshots never manufacture additional observations.
        for row in snapshot['nodes']:
            for code, field in (('0x9C', 'speed_dps'), ('0x92', 'multi_angle_raw')):
                sample = row['samples'][code]
                key = (self.mode, row['node_id'], code)
                received = sample['received_mono_us']
                if sample['valid'] and received > self.trend_fresh.get(key, 0):
                    self.trend_fresh[key] = received
                    self.summary['fresh_trend'].append(dict(label=label, mode=self.mode,
                        node_id=row['node_id'], sample=code, received_mono_us=received,
                        value=row[field], position_raw=row['multi_angle_raw'], speed_dps=row['speed_dps']))

    def refresh(self, ident, full=False, label='Safety', brake=None, stationary=False, initial=False):
        snapshot = self.call('%s node%d' % (label, ident), 'refresh', ident, full)
        row = node(snapshot, ident)
        codes = FULL if full else SAFETY
        previous = self.previous_fresh.get((self.mode, ident), {})
        fresh = {}
        for code in codes:
            sample = row['samples'][code]
            require(sample['valid'] is True and sample['retained_raw_is_current'] is True,
                    'invalid safety sample '+code)
            data = frame_bytes(sample)
            require(sample['id'] == 0x140+ident and data[0] == int(code, 16), 'sample identity')
            received = sample['received_mono_us']
            require(type(received) is int and received > previous.get(code, 0), 'sample not fresh '+code)
            now = self.clock.monotonic_ns() // 1000
            require(0 <= now-received <= 1000000, 'sample too old '+code)
            fresh[code] = received
        self.previous_fresh[(self.mode, ident)] = {**previous, **fresh}
        require(not row['isolated'] and row['last_error'] == 0 and row['abort_reason'] == 0 and
                row['error_state'] == 0 and not row['brake_tainted'], 'node fault/isolation')
        require(row['brake'] in (APPLIED, RELEASED), 'unknown brake')
        if not initial:
            require(row['motor_state_known'] and row['motor_enabled'], 'motor not enabled/known')
        temps = (row['temperature_c'], row['status2_temperature_c'])
        baseline = self.temperature.setdefault(ident, max(temps))
        require(max(temps) < 80 and all(abs(t-baseline) <= 10 for t in temps), 'temperature limit/jump')
        if stationary:
            require(abs(row['speed_dps']) <= self.stationary_limit(ident), 'speed outside stationary tolerance')
        if brake is not None:
            require(row['brake'] == brake, 'brake mismatch')
        return row

    def stable(self, ident, brake, origin=None, drift=100, separated=False, label='stable'):
        begin = self.clock.monotonic_ns()
        first = self.refresh(ident, label=label+' first', brake=brake, stationary=True)
        if separated:
            self.clock.sleep(.05)
        second = self.refresh(ident, label=label+' second', brake=brake, stationary=True)
        require(abs(first['multi_angle_raw']-second['multi_angle_raw']) <= drift and
                not second['motion_active'], label+' drift/activity')
        if separated:
            require(self.clock.monotonic_ns()-begin <= 200000000, 'brake observation >200ms')
        if origin is not None:
            require(abs(second['multi_angle_raw']-origin) <= 100, label+' origin not restored')
        self.check(True, label, node_id=ident, first_raw=first['multi_angle_raw'],
                   second_raw=second['multi_angle_raw'], drift_limit_raw=drift)
        return second

    def release_settle(self, ident, origin):
        """Bound Released settling and require two adjacent tolerance-stable samples.

        Limits below are this acceptance recipe, not a manufacturer's normal
        jitter specification. For an actual release write, brake() checks ACK/independent Released
        before entry; an already Released initial state has no release write. A nonzero sample inside these exact limits is observed
        again, never treated as permission to start a move.
        """
        begin = self.clock.monotonic_ns()
        deadline = begin + 1000000000
        report = dict(node_id=ident, begin_mono_ns=begin, deadline_mono_ns=deadline,
                      origin_raw=origin, speed_limit_dps=50, stationary_speed_dps=self.stationary_limit(ident), drift_limit_raw=100,
                      minimum_interval_ns=50000000, samples=[], passed=False,
                      timeout=False)
        self.summary.setdefault('release_settle', []).append(report)

        def within_deadline():
            now = self.clock.monotonic_ns()
            report.update(end_mono_ns=now, elapsed_ns=now-begin)
            if now > deadline:
                report['timeout'] = True
                raise AcceptanceError('release settle timeout')

        previous = None
        try:
            while True:
                within_deadline()
                # At the deadline there is no remaining time for another API.
                if self.clock.monotonic_ns() >= deadline:
                    report['timeout'] = True
                    raise AcceptanceError('release settle timeout')
                row = self.refresh(ident, label='release settle', brake=RELEASED, stationary=False)
                # API/snapshot/capture time counts; a late tolerance-stable pair cannot pass.
                observed = self.clock.monotonic_ns()
                sample = dict(observed_mono_ns=observed, elapsed_ns=observed-begin,
                              speed_received_mono_us=row['samples']['0x9C']['received_mono_us'],
                              speed_dps=row['speed_dps'], position_raw=row['multi_angle_raw'],
                              origin_delta_raw=row['multi_angle_raw']-origin,
                              motion_active=row['motion_active'])
                report['samples'].append(sample)
                within_deadline()
                require(abs(sample['speed_dps']) <= 50, 'release settle speed exceeds50dps')
                require(abs(sample['origin_delta_raw']) <= 100, 'release settle drift exceeds100raw')
                interval_ns = None if previous is None else (
                    sample['speed_received_mono_us']-previous['speed_received_mono_us'])*1000
                if (previous is not None and
                        abs(previous['speed_dps']) <= self.stationary_limit(ident) and
                        abs(sample['speed_dps']) <= self.stationary_limit(ident) and
                        interval_ns >= 50000000 and
                        abs(sample['position_raw']-previous['position_raw']) <= 100 and
                        not sample['motion_active']):
                    within_deadline()
                    report.update(passed=True, stable_pair_interval_ns=interval_ns)
                    self.check(True, 'release settle', node_id=ident,
                               observations=len(report['samples']), elapsed_ns=report['elapsed_ns'],
                               first_raw=previous['position_raw'], second_raw=sample['position_raw'],
                               stable_pair_interval_ns=interval_ns)
                    return row
                previous = sample
                # Every further read is separated by at least 50ms. Check the
                # sleep too, so oversleep cannot be followed by ordinary IO.
                within_deadline()
                self.clock.sleep(.05)
                within_deadline()
        except BaseException as exc:
            report['failure'] = '%s: %s' % (type(exc).__name__, exc)
            raise
        finally:
            end = self.clock.monotonic_ns()
            report.update(end_mono_ns=end, elapsed_ns=end-begin)

    def brake(self, ident, action, expected, label):
        # SetBrake requires a fresh pre-observation before its internal preflight.
        before = self.refresh(ident, label=label+' preflight', brake=APPLIED if action == BRAKE_RELEASE else RELEASED,
                              stationary=True)
        require(not before['motion_active'], 'brake write forbidden during active motion')
        snapshot = self.call(label, 'action', ident, action, 0, 0, 1)
        row, result = node(snapshot, ident), snapshot['last_action']
        require(result['node_id'] == ident and result['action'] == action and result['error'] == 0 and
                result['sent'] is True and result['observation_confirmed'] is True,
                'brake ACK/independent observation unconfirmed')
        require(row['brake'] == expected and not row['brake_tainted'] and
                row['samples']['0x8C']['valid'], 'brake not independently confirmed')
        data = [bytes.fromhex(f['hex']) for f in snapshot['tx_audit']['records']]
        value = 0 if action == BRAKE_APPLY else 1
        require(len(data) >= 2 and data[-2] == bytes([0x8C, value])+bytes(6) and
                data[-1] == bytes([0x8C, 0x10])+bytes(6), 'brake write/read sequence')
        self.check(True, label, node_id=ident, ack_and_independent_read=True)
        return row

    def reserve(self, ident, delta, speed, row):
        require(type(delta) is int and 0 < abs(delta) <= 18000, 'single motion budget')
        require(type(speed) is int and 0 < speed <= 18000, 'motion speed budget')
        require(self.budgets[ident]+abs(delta) <= 100000 and
                self.total_raw+abs(delta) <= 200000, 'cumulative motion budget')
        origin = self.initial[ident]['multi_angle_raw']
        require(origin-36000 <= row['multi_angle_raw']+delta <= origin+36000, 'temporary target envelope')
        require(row['cumulative_raw']+abs(delta) <= 100000 and
                row['session_cumulative_raw']+abs(delta) <= 4608000, 'C++ cumulative budget')

    def move(self, ident, delta, speed, label, returning=False, interrupt=False):
        row = self.refresh(ident, label=label+' preflight', brake=RELEASED, stationary=True)
        # Return quantity is supplied by C++; Python never converts motor units.
        if returning:
            delta = row['return_delta_raw']
        self.reserve(ident, delta, speed, row)
        preflight_start = row['multi_angle_raw']
        begin = self.clock.monotonic_ns()
        self.active_node = ident
        snapshot = self.call(label+' A4', 'action', ident, RETURN_ORIGIN if returning else JOG,
                             delta, speed, 0)
        result = snapshot['last_action']
        require(result['sent'] is True and result['error'] == 0, 'motion not accepted')
        actual_delta = result['requested_delta_raw']
        require(type(actual_delta) is int and abs(actual_delta) <= 18000 and
                (not returning or abs(actual_delta-delta) <= 100), 'C++ return delta changed unsafely')
        target = result['target_raw']
        start = target-actual_delta
        origin = self.initial[ident]['multi_angle_raw']
        require(abs(start-preflight_start) <= 100 and origin-36000 <= target <= origin+36000,
                'C++ submission start/target outside observed envelope')
        require(returning or actual_delta == delta, 'C++ submitted delta mismatch')
        self.budgets[ident] += abs(actual_delta)
        self.total_raw += abs(actual_delta)
        self.summary['cumulative_raw'] = dict(per_node=self.budgets.copy(), total=self.total_raw)
        deadline = begin+5000000000
        last_candidate = None
        stopped = False
        observation = 0
        stop_info = None
        intermediate_captured = False
        while True:
            require(self.clock.monotonic_ns() < deadline, label+' external 5s deadline')
            row = self.refresh(ident, label=label+' monitor', brake=RELEASED)
            observation += 1
            require(self.clock.monotonic_ns() <= deadline, label+' external 5s deadline')
            position = row['multi_angle_raw']
            require(row['motion_target_raw'] == target, 'motion target changed')
            require(origin-36000 <= position <= origin+36000, 'fresh position outside temporary soft envelope')
            if interrupt and not stopped:
                # A fresh 92 is required; the A4 ACK is never progress evidence.
                intermediate_captured = position < target
                if position-start >= 9000:
                    stop_begin, stop_end, stop_results = self.fast_stop((ident,), label+' intermediate STOP')
                    require(not stop_results[0]['error'] and not stop_results[0].get('diagnostic_errors'),
                            'intermediate STOP/evidence failed')
                    self.capture_before()
                    stop_info = dict(request_before=stop_begin, request_after=stop_end,
                                     progress_raw=position-start, observation=observation,
                                     observed_raw=position, target_raw=target,
                                     intermediate_captured=intermediate_captured)
                    stopped = True
                    # No pre-STOP sample counts as post-STOP stable confirmation.
                    last_candidate = None
                    continue
            candidate = abs(row['speed_dps']) <= self.stationary_limit(ident) and (stopped or abs(position-target) <= 100)
            if candidate and last_candidate is not None and abs(last_candidate-position) <= 100 and not row['motion_active']:
                verified = not interrupt or (stopped and intermediate_captured and start < position < target)
                if interrupt and not verified:
                    reason = ('未捕获途中，停止性能未验证' if not intermediate_captured else
                              '停止后未停在目标前，停止距离/目标前停止性能未验证')
                    self.summary.setdefault('unverified', []).append(dict(node_id=ident, check='J6',
                        reason=reason, final_raw=position, target_raw=target, stop=stop_info))
                self.summary['checks'].append(dict(check=label, passed=verified,
                           status='passed' if verified else 'unverified', node_id=ident, preflight_start_raw=preflight_start, start_raw=start, target_raw=target,
                           final_raw=position, target_error_raw=abs(position-target),
                           observations=observation, stopped=stopped, stop=stop_info,
                           acoustic='unknown: no acoustic channel' if label == 'J4' else 'not applicable'))
                self.active_node = None
                return row
            last_candidate = position if candidate else None

    def return_origin(self, ident, label):
        # At most three individually settled segments cover the temporary
        # +/-36000raw observation envelope. This never expands the 18000raw
        # single-command or unchanged cumulative budgets. Read the native
        # remaining distance again after each settled segment; never extrapolate
        # its outcome or rewrite the C++ captured origin.
        for index in range(1, 4):
            self.stable(ident, RELEASED, label=label+' segment%d preplan stable' % index)
            row = self.refresh(ident, label=label+' segment%d plan' % index,
                               brake=RELEASED, stationary=True)
            require(not row['motion_active'], 'return requires tolerance-stable inactive motion')
            origin = self.initial[ident]['multi_angle_raw']
            require(origin-36000 <= row['multi_angle_raw'] <= origin+36000,
                    'return fresh position outside temporary soft envelope')
            delta = row['return_delta_raw']
            require(type(delta) is int, 'C++ origin delta unavailable')
            if abs(delta) <= 100:
                self.check(True, label+' within tolerance; no extra movement', node_id=ident, delta_raw=delta)
                return row
            require(self.budgets[ident]+abs(delta) <= 100000 and
                    self.total_raw+abs(delta) <= 200000, 'planned return cumulative motion budget')
            require(row['cumulative_raw']+abs(delta) <= 100000 and
                    row['session_cumulative_raw']+abs(delta) <= 4608000, 'C++ planned return cumulative budget')
            if abs(delta) >= 17900:
                segment = 17900 if delta > 0 else -17900
                row = self.move(ident, segment, 3600, label+' segment%d' % index)
            else:
                # RETURN_ORIGIN re-reads and targets the native origin. It is
                # permitted only within this unchanged single-motion budget.
                row = self.move(ident, delta, 3600, label+' segment%d' % index, returning=True)
                return row
        row = self.refresh(ident, label=label+' final plan', brake=RELEASED, stationary=True)
        require(not row['motion_active'] and type(row['return_delta_raw']) is int and
                abs(row['return_delta_raw']) <= 100, 'return exceeds three bounded segments')
        return row

    def config_control(self):
        cfg = copy.deepcopy(self.config)
        cfg['log_dir'] = str(self.ev.root/'session-control')
        for row in cfg['nodes']:
            ident = row['node_id']
            origin = self.initial[ident]['multi_angle_raw']
            row.update(jog_max_raw=18000, jog_speed_dps=18000, cumulative_max_raw=100000,
                       soft_min_raw=origin-36000, soft_max_raw=origin+36000,
                       arrival_tolerance_raw=100,
                       stationary_speed_dps=row.get('stationary_speed_dps', 20),
                       overspeed_instant_percent=row.get('overspeed_instant_percent', 200),
                       overspeed_sustained_percent=row.get('overspeed_sustained_percent', 120),
                       overspeed_sustain_ms=row.get('overspeed_sustain_ms', 200),
                       brake_ack_contract_verified=True,
                       brake_ack_evidence=CONTRACT)
            row.setdefault('field_verified', {})['brake_ack_contract_verified'] = True
        self.ev.save('control-config.json', cfg)
        self.ev.save('control-config-notice.json', dict(brake_contract=CONTRACT,
                     field_verified_key_means='contract applicability only; first physical write unverified before this run',
                     soft_bounds='本轮临时目标及实际观察包络：readonly origin±36000raw；两倍最大指令行程，是保守测试观察幅度，不是已测物理限位',
                     global_cpp_limit_retained_raw=4608000))
        return cfg

    @staticmethod
    def best_effort(function, fallback=None):
        try:
            return function()
        except BaseException:
            return fallback

    def fast_stop(self, order, label):
        """STOP first. No snapshots/printing/clocks/evidence between two STOPs.

        The shared batch bounds are honest interval bounds, not invented exact
        per-STOP timestamps. The native own log retains each action's audit.
        A diagnostic failure can never suppress the remaining STOP attempts.
        """
        begin = self.best_effort(self.stamp)
        results = []
        for ident in order:
            error = None
            try:
                self.backend.action(ident, STOP, 0, 0, 0)
            except BaseException as exc:
                error = '%s: %s' % (type(exc).__name__, exc)
            results.append(dict(node_id=ident, error=error))
        end = self.best_effort(self.stamp)
        snapshot = self.best_effort(self.pure_snapshot)
        if snapshot is not None:
            self.best_effort(lambda: self.trend(snapshot, label))
        native = []
        # Read only this session's known log after all STOP attempts. Never
        # enumerate historical logs or perform any ordinary ABI operation.
        try:
            path = self.ev.root/'session-control'/'bench.jsonl'
            if path.is_file():
                rows = [json.loads(line) for line in path.read_text().splitlines()]
                native = [row for row in rows if row.get('event') == 'action' and
                          row.get('result', {}).get('action') == STOP][-len(order):]
        except BaseException:
            pass
        for result in results:
            result['diagnostic_errors'] = []
            if begin is None or end is None or snapshot is None:
                result['diagnostic_errors'].append('STOP clock/snapshot unavailable')
            record = dict(label=label+' node%d' % result['node_id'], mode=self.mode,
                          method='action', args=[result['node_id'], STOP, 0, 0, 0],
                          begin=begin, end=end, before=None, after=snapshot, error=result['error'],
                          timing_scope='shared STOP batch bounds; exact per-STOP timing unknown',
                          snapshot_after_timing=self.snapshot_timing,
                          native_stop_action_records=native,
                          native_audit_status='available' if native else 'unknown: native log unavailable')
            try:
                self.ev.event(record)
            except BaseException as exc:
                result['diagnostic_errors'].append('STOP evidence: '+str(exc))
        return begin, end, results

    def stop_only(self, reason):
        self.failed = True
        self.summary.update(failure=reason, stop_only=self.mode == 'control', success=False)
        if self.backend is None:
            return
        if self.mode == 'control':
            order = tuple([self.active_node] + [n for n in NODES if n != self.active_node]) if self.active_node in NODES else NODES
            _, _, results = self.fast_stop(order, 'FAILURE STOP')
            self.summary['stop_order'] = order
            self.summary['stop_errors'] = [row['error'] for row in results if row['error']]
            self.summary['failure_snapshot'] = self.best_effort(self.pure_snapshot)
        else:
            try:
                result, report = self.call('readonly failure close', 'close', emergency=True)
                self.summary['readonly_failure_exit'] = report
                require(result == 0 and report['exit']['readonly_zero_control_writes'], 'readonly close failed')
            except BaseException as exc:
                self.summary['readonly_close_error'] = str(exc)

    def execute(self):
        self.ev.save('recipe.json', dict(source_sha=SOURCE_SHA, nodes=NODES, tables=self.tables,
                     authorization='允许打开抱闸，实现实物点动、停止和制动行为验收',
                     sequence='readonly Full both/zero-write Close; per-node conditional initial release,settle,J1,J2,J3,J4,J5,J6,return,J7,B1 apply and optional restore Released; Close',
                     max_step_seconds=5, arrival_tolerance_raw=100, observation_envelope_raw=36000,
                     envelope_meaning='本轮保守测试观察幅度，不是物理限位', per_node_raw=100000,
                     total_raw=200000, return_plan='at most3 settled segments: abs(native delta)>=17900 uses JOG17900, otherwise RETURN_ORIGIN to native origin; re-read fresh remaining distance after each; every command<=18000; unchanged cumulative budgets; never after failure', restoration_reference='C++ control-session origin; readonly-to-control difference <=100raw recorded separately',
                     stationary_speed_dps={str(n): self.stationary_limit(n) for n in NODES},
                     stability='容差内稳定，不声称机械绝对静止',
                     j6_insufficient_observation='未捕获途中，停止性能未验证；独立动作继续，整轮success保持false',
                     failure='STOP both + pure snapshots, no Close/Destroy; real os._exit'))
        try:
            cfg = copy.deepcopy(self.config)
            cfg['log_dir'] = str(self.ev.root/'session-readonly')
            self.ev.save('readonly-config.json', cfg)
            self.create(cfg, True)
            for ident in NODES:
                row = self.refresh(ident, full=True, label='initial Full', initial=True, stationary=True)
                self.initial[ident] = copy.deepcopy(row)
                if not row['motor_state_known'] or not row['motor_enabled']:
                    self.summary['skipped'].append(dict(node_id=ident, reason='disabled or unknown; no RUN authorized'))
                self.summary.setdefault('initial_brakes', {})[str(ident)] = row['brake']
            readonly_code, closed = self.call('readonly close', 'close')
            require(readonly_code == 0 and closed['exit']['result'] == 0 and closed['exit']['bus_close_error'] == 0 and
                    closed['exit']['readonly_zero_control_writes'] is True, 'readonly exit failed')
            self.summary['readonly_exit'] = closed
            self.backend = None
            if self.summary['skipped']:
                self.summary['failure'] = 'eligible-node gate: readonly completed, control not created'
                return self.summary
            self.create(self.config_control(), False)
            for ident in NODES:
                self.active_node = ident
                initial = self.initial[ident]
                row = self.refresh(ident, full=True, label='before release Full', brake=initial['brake'], stationary=True)
                require(abs(row['multi_angle_raw']-initial['multi_angle_raw']) <= 100 and
                        row['motor_state'] == initial['motor_state'], 'control session initial state changed')
                require(type(row['origin_raw']) is int and
                        abs(row['origin_raw']-row['multi_angle_raw']) <= 100, 'C++ origin was not captured within tolerance')
                require(abs(row['origin_raw']-initial['multi_angle_raw']) <= 100, 'origin changed between sessions')
                self.control_origin[ident] = row['origin_raw']
                self.summary.setdefault('control_origins', {})[str(ident)] = dict(
                    readonly_initial_raw=initial['multi_angle_raw'], control_origin_raw=row['origin_raw'],
                    delta_raw=row['origin_raw']-initial['multi_angle_raw'],
                    restoration_reference='C++ captured control origin; no software origin write')
                if initial['brake'] == APPLIED:
                    self.brake(ident, BRAKE_RELEASE, RELEASED, 'release')
                else:
                    self.check(True, 'initial Released; no redundant release', node_id=ident)
                self.release_settle(ident, self.restoration_origin(ident))
                self.stable(ident, RELEASED, origin=self.restoration_origin(ident), label='J1 tolerance stable')
                j1 = self.refresh(ident, full=True, label='J1 Full', brake=RELEASED, stationary=True)
                self.summary['nodes'][str(ident)] = dict(initial=initial, control_origin_raw=self.restoration_origin(ident), j1=copy.deepcopy(j1))
                self.move(ident, *self.tables['J2'], 'J2')
                self.return_origin(ident, 'J3')
                self.move(ident, *self.tables['J4'], 'J4')
                self.return_origin(ident, 'J5')
                self.move(ident, *self.tables['J6'], 'J6', interrupt=True)
                self.return_origin(ident, 'J6 return')
                self.call('J7 STOP', 'action', ident, STOP, 0, 0, 0)
                self.stable(ident, RELEASED, origin=self.restoration_origin(ident), label='J7 stable')
                row = self.refresh(ident, full=True, label='J7 Full includes9A', brake=j1['brake'], stationary=True)
                require(row['motor_state'] == j1['motor_state'] and
                        abs(row['multi_angle_raw']-j1['multi_angle_raw']) <= 100, 'J7 restoration')
                self.brake(ident, BRAKE_APPLY, APPLIED, 'B1 apply')
                final = self.stable(ident, APPLIED, origin=self.restoration_origin(ident), separated=True,
                                    label='B1 separated tolerance stable')
                if initial['brake'] == RELEASED:
                    self.brake(ident, BRAKE_RELEASE, RELEASED, 'B1 release original Released')
                    self.release_settle(ident, self.restoration_origin(ident))
                    final = self.stable(ident, RELEASED, origin=self.restoration_origin(ident),
                                        label='B1 original Released tolerance stable')
                self.summary['nodes'][str(ident)]['before_close'] = copy.deepcopy(final)
                self.active_node = None
            code, report = self.call('normal Close/Destroy', 'close')
            require(code == 0 and report['exit']['result'] == 0 and report['exit']['bus_close_error'] == 0,
                    'normal Close failed')
            reports = report['exit']['nodes']
            require(len(reports) == 2 and {r['node_id'] for r in reports} == set(NODES), 'exit nodes')
            for row in reports:
                require(all(row[key] is True for key in ('physical_stop_observed', 'brake_restored',
                        'position_restored', 'motor_state_restored')) and row['brake_write_needed'] is False,
                        'Close restoration not fully confirmed')
                final = node(report, row['node_id'])
                original = self.initial[row['node_id']]
                require(final['brake'] == original['brake'] and final['motor_state'] == original['motor_state'] and
                        abs(final['multi_angle_raw']-self.restoration_origin(row['node_id'])) <= 100 and
                        abs(final['speed_dps']) <= self.stationary_limit(row['node_id']) and not final['motion_active'], 'final state mismatch')
            j6_verified = not self.summary.get('unverified')
            self.summary.update(success=j6_verified, electrical_success=True,
                                j6_stop_performance_verified=j6_verified,
                                status='passed' if j6_verified else 'electrical_pass_j6_unverified',
                                exit=report, initial=self.initial)
        except BaseException as exc:
            # Ignore further signals during bounded best-effort STOP and evidence.
            for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
                signal.signal(sig, signal.SIG_IGN)
            self.summary['traceback'] = traceback.format_exc()
            self.stop_only('%s: %s' % (type(exc).__name__, exc))
        return self.summary



# This adjacent source is owned and frozen with this helper. Import only its
# exact bytes, before any real entry point can execute an OS command.
RECOVERY_SEQUENCE_SHA = 'caa47acff8508bac2d17e5303e1b771bcc62650ded36394c2ef4fd650d049eda'
_recovery_path = Path(__file__).resolve().with_name('recovery_sequence.py')
require(not _recovery_path.is_symlink() and digest(_recovery_path) == RECOVERY_SEQUENCE_SHA,
        'frozen recovery sequence mismatch')
_recovery_spec = importlib.util.spec_from_file_location('historical_recovery_sequence', _recovery_path)
_recovery_module = importlib.util.module_from_spec(_recovery_spec)
_recovery_spec.loader.exec_module(_recovery_module)
import types as _types
Runner = _recovery_module.make_runner(_types.SimpleNamespace(**globals()))

def link_config(rows):
    return {k: v for k, v in rows[0].items() if k not in ('stats', 'stats64')}


def os_metadata(ev):
    def text(args, **kwargs):
        return ev.command(args, **kwargs)[0].decode(errors='replace').strip().strip('\0')
    result = dict(hostname=text(['hostname']), arch=text(['uname', '-m']),
                  serial=text(['cat', '/sys/firmware/devicetree/base/serial-number']),
                  boot=text(['cat', '/proc/sys/kernel/random/boot_id']))
    for name in ('can0', 'can1'):
        result[name] = json.loads(text(['ip', '-j', '-details', '-statistics', 'link', 'show', name]))
    result['listeners'] = {}
    for suffix in ('all', 'fil', 'inv', 'sff', 'eff', 'err'):
        raw = text(['cat', '/proc/net/can/rcvlist_'+suffix])
        result['listeners'][suffix] = [line for line in raw.splitlines()
                                       if line.split() and line.split()[0] in ('can1', 'any')]
    result['services'] = text(['systemctl', 'is-active', 'km3-core', 'km3-rt-controller', 'km3-video'], check=False)
    result['protected'] = {}
    for path in (Path('/etc/km3/device.json'), Path('/etc/km3/can.env')):
        result['protected'][str(path)] = dict(exists=path.exists(), sha256=digest(path) if path.is_file() else None)
    stable = INSTALL.parent/'ts5009-bench'
    result['stable'] = dict(is_symlink=stable.is_symlink(), target=os.readlink(stable) if stable.is_symlink() else None)
    return result


def verify_os(data, require_no_listeners=True):
    require((data['hostname'], data['arch'], data['serial'], data['boot']) ==
            ('SBC3588', 'aarch64', 'f0f4bb9470d87104', BOOT), 'exact board identity mismatch')
    require(data['services'] == 'failed\nactive\nactive', 'service state changed')
    require(data['protected'] == {'/etc/km3/device.json': dict(exists=True, sha256=DEVICE_SHA),
                                  '/etc/km3/can.env': dict(exists=False, sha256=None)}, 'protected files mismatch')
    require(data['stable'] == dict(is_symlink=True, target=INSTALL.name), 'stable installation link')
    if require_no_listeners:
        require(not any(data['listeners'].values()), 'unknown can1/any receiver')
    row = data['can1'][0]
    info = row['linkinfo']['info_data']
    require('UP' in row['flags'] and info['state'] == 'ERROR-ACTIVE' and
            info['bittiming']['bitrate'] == 1000000 and info['bittiming']['sample_point'] == .75 and
            info['berr_counter'] == dict(tx=0, rx=0), 'can1 state/bitrate/errors')


def capture_frames(text):
    pattern = re.compile(r'\s*\(\s*(\d+\.\d+)\)\s+can1\s+(RX|TX)\s+-\s+-\s+([0-9A-Fa-f]{3})\s+\[8\]\s+([0-9A-Fa-f]{2}(?:\s+[0-9A-Fa-f]{2}){7})\s*')
    frames = []
    for line_no, line in enumerate(text.splitlines(), 1):
        match = pattern.fullmatch(line)
        if match and match[2] == 'RX':
            sec, fract = match[1].split('.')
            frames.append(dict(ns=int(sec)*1000000000+int(fract.ljust(9, '0')[:9]),
                               id=int(match[3], 16), hex=' '.join(match[4].upper().split()), line=line_no))
    return frames


def capture_matches(events, text):
    """Contract-conditional RX correspondence, never a sequence-ID proof.

    The HAL disables local TX echo, so candump supplies no wire-TX timing.
    Identical duplicate ACKs cannot be distinguished from read replies by this
    protocol. Exactly two target-state RX frames plus the audited serial
    request contract and a bounded latest sample timestamp are the gate.
    """
    frames = capture_frames(text)
    used, samples_seen, matches = set(), set(), []
    for event in events:
        if event.get('error') or not event.get('after') or event['method'] == 'create' or not event.get('begin'):
            continue
        if event['label'].startswith('FAILURE STOP'):
            continue
        begin, end = event['begin'], event['end']
        offsets = (begin['realtime_ns']-begin['monotonic_ns'], end['realtime_ns']-end['monotonic_ns'])
        require(abs(offsets[0]-offsets[1]) <= 1000000, 'clock calibration changed: RX attribution unknown')
        available = [frame for frame in frames if begin['realtime_ns']-1000 <= frame['ns'] <= end['realtime_ns']+1000 and frame['line'] not in used]
        args = event['args']
        targets = NODES if event['method'] == 'close' else (args[0],)
        pinned = {}
        if event['method'] == 'action' and args[1] in (BRAKE_APPLY, BRAKE_RELEASE):
            ident = args[0]
            value = '00' if args[1] == BRAKE_APPLY else '01'
            raw = '8C '+value+' 00 00 00 00 00 00'
            expected = ['9A 00 00 00 00 00 00 00','9C 00 00 00 00 00 00 00',
                        '8C 10 00 00 00 00 00 00','92 00 00 00 00 00 00 00',raw,
                        '8C 10 00 00 00 00 00 00']
            trace = event['after']['tx_audit']
            require(not trace['overflow'] and [frame['hex'] for frame in trace['records']] == expected and
                    all(frame['id'] == 0x140+ident for frame in trace['records']), 'brake serial contract TX sequence mismatch')
            brake_rx = [frame for frame in available if frame['id'] == 0x140+ident and frame['hex'].startswith('8C ')]
            both = [frame for frame in brake_rx if frame['hex'] == raw]
            previous_raw = '8C '+('01' if value == '00' else '00')+' 00 00 00 00 00 00'
            previous = [frame for frame in brake_rx if frame['hex'] == previous_raw]
            require(len(both) == 2 and len(brake_rx) == 3 and len(previous) == 1,
                    'expected exactly two target-state physical brake ACK/read RX plus one prior-state Safety RX')
            ack, observation = both
            require(previous[0]['line'] < ack['line'], 'preflight brake RX not before write ACK')
            require(ack['line'] < observation['line'] and ack['ns'] <= observation['ns'], 'brake RX ordering')
            used.add(ack['line'])
            pinned[(ident, '0x8C')] = observation
            matches.append(dict(label=event['label'], kind='brake ACK under serial response contract',
                                contract_conditional_rx_correspondence=True, capture_line=ack['line'],
                                indistinguishable_duplicate_ack='unknown at protocol level; no sequence IDs'))
        for ident in targets:
            row = node(event['after'], ident)
            for code, sample in row['samples'].items():
                key = (event['mode'], ident, code, sample['received_mono_us'])
                if not sample['valid'] or key in samples_seen:
                    continue
                sample_mono = sample['received_mono_us']*1000
                if sample_mono < begin['monotonic_ns']-1000:
                    continue
                raw = ' '.join(sample['hex'].upper().split())
                # Kernel timestamp precedes userspace Accept sample. Allow only
                # 2ms scheduling delay and 10us calibration/quantization error;
                # inability to bind this strictly is unknown and blocks motion.
                lower = sample_mono+min(offsets)-2000000
                upper = sample_mono+max(offsets)+10000
                candidates = [frame for frame in available if frame['line'] not in used and
                              frame['id'] == sample['id'] and frame['hex'] == raw and lower <= frame['ns'] <= upper]
                chosen = pinned.get((ident, code))
                if chosen is not None:
                    require(chosen in candidates, 'fresh independent brake sample timestamp not bound to last RX')
                else:
                    chosen = max(candidates, key=lambda frame: (frame['ns'], frame['line'])) if candidates else None
                require(chosen is not None, 'no time-bound physical RX for '+event['label']+' '+code)
                used.add(chosen['line'])
                samples_seen.add(key)
                matches.append(dict(label=event['label'], node_id=ident, sample=code,
                                    capture_line=chosen['line'], hex=raw,
                                    received_mono_us=sample['received_mono_us'],
                                    calibrated_realtime_bounds_ns=[lower,upper],
                                    contract_conditional_rx_correspondence=True))
    require(matches, 'no physical RX matches')
    return matches


class CaptureGuard:
    def __init__(self, child, path):
        self.child, self.path = child, path
        self.offset = 0
        self.brake_matches = []

    def before(self):
        require(self.child.poll() is None, 'capture exited before ordinary ABI call')
        self.offset = self.path.stat().st_size

    def after(self, event):
        require(self.child.poll() is None, 'capture exited after ordinary ABI call')
        if event.get('error') or event['method'] != 'action' or event['args'][1] not in (BRAKE_APPLY,BRAKE_RELEASE):
            return
        # Passive capture collection only; no transaction retry and no motion.
        # J6 uses no wait/parse path. A missing capture fails closed after100ms.
        deadline = time.monotonic_ns()+100000000
        while True:
            require(self.child.poll() is None, 'capture exited during brake RX gate')
            with self.path.open('rb') as stream:
                stream.seek(self.offset)
                text = stream.read().decode(errors='replace')
            brake_frames = [frame for frame in capture_frames(text)
                            if frame['id'] == 0x140+event['args'][0] and frame['hex'].startswith('8C ')]
            expected_prefix = '8C '+('00' if event['args'][1] == BRAKE_APPLY else '01')+' '
            target_count = sum(frame['hex'].startswith(expected_prefix) for frame in brake_frames)
            if target_count >= 2 or len(brake_frames) > 3 or time.monotonic_ns() >= deadline:
                matched = capture_matches([event], text)
                self.brake_matches.extend(matched)
                event['contract_conditional_rx_correspondence'] = matched
                return
            time.sleep(.001)


def signal_failure(number, frame):
    raise InterruptedError('signal %d' % number)


def _execute_real(holder):
    # Print and capture mountpoint before creating evidence on /data.
    print('COMMAND mountpoint -q /data', flush=True)
    mounted = subprocess.run(['mountpoint', '-q', '/data'], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    require(mounted.returncode == 0, '/data is not mounted')
    ev = Evidence()
    holder['evidence'] = ev
    (ev.root/'mountpoint.stdout.raw').write_bytes(mounted.stdout)
    (ev.root/'mountpoint.stderr.raw').write_bytes(mounted.stderr)
    ev.commands.append(dict(command=['mountpoint', '-q', '/data'], rc=mounted.returncode,
                            stdout='mountpoint.stdout.raw', stderr='mountpoint.stderr.raw'))
    ev.save('script-identity.json', dict(path=str(Path(__file__).resolve()), sha256=digest(__file__), source_sha=SOURCE_SHA, recovery_sequence_sha256=RECOVERY_SEQUENCE_SHA))
    summary = dict(success=False, source_sha=SOURCE_SHA)
    runner = None
    before = None
    child = None
    out = err = None
    for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, signal_failure)
    try:
        before = os_metadata(ev)
        ev.save('os-before.json', before)
        verify_os(before)
        cfg, library, adapter = package(INSTALL)
        before_install_sums = digest(INSTALL/'INSTALL-SHA256SUMS')
        ev.save('package-before.json', dict(library=str(library), library_sha256=digest(library),
                                           config_sha256=digest(INSTALL/'config.json'),
                                           install_checksums_sha256=digest(INSTALL/'INSTALL-SHA256SUMS')))
        sys.dont_write_bytecode = True
        spec = importlib.util.spec_from_file_location('physical_frozen_abi', adapter)
        abi = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(abi)
        cmd = ['candump', '-t', 'a', '-x', 'can1']
        print('COMMAND '+shlex.join(cmd), flush=True)
        out, err = (ev.root/'candump.stdout.raw').open('wb'), (ev.root/'candump.stderr.raw').open('wb')
        child = subprocess.Popen(cmd, stdout=out, stderr=err)
        holder['capture_child'] = child
        time.sleep(.1)
        require(child.poll() is None, 'candump failed before first session')
        guard = CaptureGuard(child, ev.root/'candump.stdout.raw')
        runner = Runner(lambda conf, readonly: abi.Backend(library, conf, mock=False, readonly=readonly), cfg, ev, capture_guard=guard)
        holder['runner'] = runner
        summary = runner.execute()
        require(child.poll() is None, 'candump exited during acceptance')
    except BaseException as exc:
        reason = '%s: %s' % (type(exc).__name__, exc)
        if runner is not None and not runner.failed:
            runner.stop_only(reason)
            summary = runner.summary
        summary.update(success=False, failure=summary.get('failure') or reason,
                       top_failure=reason, top_traceback=traceback.format_exc())
    finally:
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            signal.signal(sig, signal.SIG_IGN)
        if child is not None:
            print('COMMAND terminate own candump pid=%d' % child.pid, flush=True)
            try:
                if child.poll() is None:
                    child.terminate()
                try:
                    child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    print('COMMAND kill own candump pid=%d' % child.pid, flush=True)
                    child.kill()
                    child.wait(timeout=3)
                ev.commands.append(dict(command=['candump', '-t', 'a', '-x', 'can1'], pid=child.pid,
                                        rc=child.returncode, stdout='candump.stdout.raw', stderr='candump.stderr.raw'))
            except BaseException as exc:
                if runner is not None and not runner.failed:
                    runner.stop_only('capture cleanup failure: '+str(exc))
                    summary = runner.summary
                summary.update(success=False, capture_cleanup_failure=str(exc))
        if out:
            out.close()
        if err:
            err.close()
        try:
            after = os_metadata(ev)
            ev.save('os-after.json', after)
            # On failure the ABI is intentionally still alive until os._exit;
            # its own receive subscription is recorded, not called unknown.
            failed_open = runner is not None and runner.backend is not None and runner.mode == 'control'
            if failed_open:
                summary['control_receivers_before_os_exit'] = dict(raw=after['listeners'],
                    intentional_preparation_exit=bool(summary.get('intentional_control_session_exit')),
                    attribution='recorded while this process owns its deliberately unclosed control CAN fd; final OS-only zero-receiver check belongs to Root',
                    post_exit_zero_receivers='pending Root independent OS-only check')
            verify_os(after, require_no_listeners=not failed_open)
            require(before is not None and before['can0'] == after['can0'], 'can0 full JSON changed')
            require(link_config(before['can1']) == link_config(after['can1']), 'can1 non-statistics attributes changed')
            require(before['protected'] == after['protected'] and before['services'] == after['services'], 'protected/service change')
            package(INSTALL)
            require(digest(INSTALL/'INSTALL-SHA256SUMS') == before_install_sums, 'installation checksum file changed')
            if summary.get('electrical_success'):
                summary['physical_rx_matches'] = capture_matches(ev.events, (ev.root/'candump.stdout.raw').read_text(errors='replace'))
        except BaseException as exc:
            if runner is not None and not runner.failed:
                runner.stop_only('postcheck failure: '+str(exc))
                summary = runner.summary
            summary.update(success=False, postcheck_failure=str(exc))
        summary['commands'] = ev.commands
        ev.save('summary.json', summary)
        ev.sync()
        print(json.dumps(dict(success=summary['success'], evidence=str(ev.root),
                              failure=summary.get('failure'), postcheck_failure=summary.get('postcheck_failure'))), flush=True)
        sys.stdout.flush()
        sys.stderr.flush()
    # Never unwind to a normal library destructor after external failure. This
    # is not power-off and does not claim physical stopping on failed feedback.
    return 0 if summary['success'] else 1


def main(argv=None, exit_fn=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-sha', required=True)
    parser.add_argument('--execute-real', action='store_true')
    args = parser.parse_args(argv)
    require(args.execute_real and args.source_sha == SOURCE_SHA and
            re.fullmatch(r'[0-9a-f]{40}', args.source_sha), 'explicit frozen full SHA + --execute-real required')
    require(all(re.fullmatch(r'[0-9a-f]{64}', value) for value in (LIB_SHA, MANIFEST_SHA, CONFIG_SHA)) and
            INSTALL.parent == Path('/data/km3/hwtools') and
            INSTALL.name == 'ts5009-bench-'+SOURCE_SHA[:12], 'pending or mismatched frozen package/install pins')
    # The outer finally has no IO dependency. Even evidence/disk/stdout/OS
    # failures must reach os._exit without unwinding the live ABI owner.
    holder = {}
    status = 1
    if exit_fn is None:
        exit_fn = os._exit
    try:
        status = _execute_real(holder)
    except BaseException as exc:
        runner = holder.get('runner')
        if runner is not None and not runner.failed:
            try:
                runner.stop_only('outer failure: %s: %s' % (type(exc).__name__, exc))
            except BaseException:
                pass
        ev = holder.get('evidence')
        if ev is not None:
            for operation in (lambda: ev.save('outer-failure.json', dict(error=str(exc))), ev.sync):
                try:
                    operation()
                except BaseException:
                    pass
    finally:
        # Final capture cleanup is independent of evidence/out.close failures.
        child = holder.get('capture_child')
        if child is not None:
            try:
                if child.poll() is None:
                    child.terminate()
                    try:
                        child.wait(timeout=1)
                    except BaseException:
                        child.kill()
                        child.wait(timeout=1)
            except BaseException:
                pass
        for stream in (sys.stdout, sys.stderr):
            try:
                stream.flush()
            except BaseException:
                pass
        exit_fn(status)
    return status


if __name__ == '__main__':
    main()
