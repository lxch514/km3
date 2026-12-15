#!/usr/bin/env python3
"""Root-review candidate. Never execute real hardware until exact pins are reviewed.

One packaged TsOwner owns one packaged TsBackend. No A/B adapter/library, USB
discovery, raw CAN API, wire encoding, or motor/output conversion exists here.
On fault: freeze ordinary work, STOP every configured node, preserve cache and
native audit, NEVER Close/destroy/return automatically, then os._exit(nonzero).
"""
import argparse
import copy
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import re
import signal
import subprocess
import sys
import threading
import time
import traceback

sys.dont_write_bytecode = True

NODES = (1, 3)
SAFETY = ('0x9A', '0x9C', '0x8C', '0x92')
FULL = SAFETY + ('0x90', '0x94')
DEVICE_SHA = '44aaeaa2d7c7f3728cb2d93d18ce4f888dcaace73a0ebebfc89da4360f1f50c6'
SERIAL = 'f0f4bb9470d87104'
BOOT = '44c7e872-7254-494c-af3e-4f8b8bdc6eb1'
RELEASED, APPLIED = '释放', '刹住'


class AcceptanceError(RuntimeError):
    pass


def require(value, message):
    if not value:
        raise AcceptanceError(message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


class Evidence:
    def __init__(self, root):
        self.root = Path(root)
        self.root.mkdir(parents=True, exist_ok=False)
        self.stream = (self.root / 'events.jsonl').open('w', encoding='utf-8')
        self.lock = threading.Lock()
        self.count = 0

    def event(self, kind, **data):
        with self.lock:
            self.count += 1
            row = dict(sequence=self.count, mono_us=time.monotonic_ns() // 1000,
                       realtime_ns=time.time_ns(), kind=kind, **copy.deepcopy(data))
            self.stream.write(json.dumps(row, ensure_ascii=False, allow_nan=False) + '\n')
            self.stream.flush()
            return row

    def save(self, name, value):
        (self.root / name).write_text(json.dumps(value, ensure_ascii=False, indent=2,
                                               allow_nan=False) + '\n')

    def sync(self):
        self.stream.flush()
        os.fsync(self.stream.fileno())
        for path in self.root.iterdir():
            if path.is_file() and not path.is_symlink():
                with path.open('rb') as stream:
                    os.fsync(stream.fileno())


def package_path(root, name, allow_leaf_symlink=False):
    relative = PurePosixPath(name)
    require(name and relative.as_posix() == name and not relative.is_absolute() and
            all(part not in ('.', '..') for part in relative.parts), 'unsafe package member')
    path = root
    for index, part in enumerate(relative.parts):
        path = path / part
        require(not path.is_symlink() or
                (allow_leaf_symlink and index == len(relative.parts) - 1), 'package symlink')
    require(path.is_file(), 'package member missing: ' + name)
    return path


def check_pins(pins):
    for key, length in (('source_sha', 40), ('manifest_sha256', 64),
                        ('config_sha256', 64), ('ts_dso_sha256', 64), ('helper_sha256', 64)):
        require(isinstance(pins.get(key), str) and
                re.fullmatch('[0-9a-f]{%d}' % length, pins[key]), 'unreviewed pin: ' + key)
    require(pins.get('version_name') == 'lift-bench-' + pins['source_sha'][:12], 'version name')
    require(pins.get('serial') == SERIAL and pins.get('boot') == BOOT and
            pins.get('device_sha256') == DEVICE_SHA, 'identity/protected pin mismatch')
    require(pins.get('initial_brakes') == {'1': RELEASED, '3': APPLIED}, 'initial brake pins')
    require(pins['helper_sha256'] == digest(__file__), 'reviewed helper hash mismatch')


def verify_package(root, pins):
    check_pins(pins)
    root = Path(root)
    require(root.is_absolute() and root.name == pins['version_name'] and root.is_dir() and
            not root.is_symlink() and root.resolve() == root, 'exact immutable install path')
    manifest_path = package_path(root, 'MANIFEST.json')
    require(digest(manifest_path) == pins['manifest_sha256'], 'manifest pin mismatch')
    manifest = json.loads(manifest_path.read_text())
    require(manifest['source_sha'] == pins['source_sha'] and
            manifest['architecture'] == 'aarch64' and manifest['schema'] == 2 and
            manifest['ts5009_output_motion_api_version'] == 1, 'manifest identity/API mismatch')
    entries = {}
    for item in manifest['files']:
        name = item['path']
        require(name not in entries, 'duplicate manifest member')
        entries[name] = item
        path = package_path(root, name, item['type'] == 'symlink')
        if item['type'] == 'symlink':
            require(path.is_symlink() and os.readlink(path) == item['target'] and
                    path.resolve().is_relative_to(root), 'manifest symlink mismatch')
        else:
            require(item['type'] == 'file' and not path.is_symlink() and
                    path.stat().st_size == item['size'] and digest(path) == item['sha256'],
                    'manifest member mismatch: ' + name)
    sums = {}
    for line in package_path(root, 'SHA256SUMS').read_text().splitlines():
        match = re.fullmatch(r'([0-9a-f]{64})  (.+)', line)
        require(match is not None, 'malformed checksum file')
        sha, name = match.groups()
        require(name not in sums and digest(package_path(root, name)) == sha, 'checksum mismatch')
        sums[name] = sha
    require(set(sums) == {n for n, e in entries.items() if e['type'] == 'file'} |
            {'MANIFEST.json'}, 'checksum coverage mismatch')
    config_path = package_path(root, 'config.json')
    require(digest(config_path) == pins['config_sha256'], 'config pin mismatch')
    library_name = 'libkm3_ts5009_bench.so'
    library = package_path(root, library_name, allow_leaf_symlink=True)
    require(library_name in entries, 'TS library alias missing from manifest')
    if library.is_symlink():
        real_name = library.resolve().relative_to(root).as_posix()
        require(entries[library_name]['type'] == 'symlink' and real_name in entries and
                entries[real_name]['type'] == 'file', 'TS alias target not receipted')
    require(digest(library) == pins['ts_dso_sha256'], 'TS DSO pin mismatch')
    for name in ('tools/lift_bench/ts_owner.py', 'tools/lift_bench/unified_config.py',
                 'tools/ts5009_bench/abi.py'):
        require(name in entries, 'packaged owner/adapter/config module missing')
    return root, config_path, library


def orchestration_barrier(ev, ready_file, continue_file, wait_seconds=10):
    if ready_file is None and continue_file is None:
        return
    require(ready_file is not None and continue_file is not None, 'both barrier files required')
    require(math.isfinite(wait_seconds) and 0 < wait_seconds <= 10, 'finite barrier bound')
    ready_file, continue_file = Path(ready_file), Path(continue_file)
    require(ready_file != continue_file and ready_file.parent == ev.root and
            continue_file.parent == ev.root and not ready_file.exists() and
            not ready_file.is_symlink() and not continue_file.exists() and
            not continue_file.is_symlink(), 'barrier files must be new direct evidence children')
    staging = ready_file.with_name(ready_file.name + '.writing')
    with staging.open('x') as stream:
        json.dump(dict(phase='pins_and_os_preflight_complete', native_create_started=False,
                       helper_pid=os.getpid(), continue_file=str(continue_file)), stream)
        stream.flush()
        os.fsync(stream.fileno())
    # Publish complete JSON atomically, refusing an existing readiness path.
    os.link(staging, ready_file)
    staging.unlink()
    ev.event('orchestration_ready', ready_file=str(ready_file), native_create_started=False)
    deadline = time.monotonic() + wait_seconds
    while time.monotonic() < deadline:
        if continue_file.exists() or continue_file.is_symlink():
            require(continue_file.is_file() and not continue_file.is_symlink() and
                    continue_file.stat().st_size == 0, 'continue token must be an empty regular file')
            ev.event('orchestration_continue', native_create_started=False)
            return
        time.sleep(.01)
    raise AcceptanceError('capture orchestration barrier deadline; native owner not created')


def command(args, ev):
    try:
        process = subprocess.run(args, capture_output=True, timeout=5)
        rc, out, err = process.returncode, process.stdout, process.stderr
    except subprocess.TimeoutExpired as exc:
        rc, out, err = 124, exc.stdout or b'', exc.stderr or b''
    ev.event('os_command', argv=args, rc=rc, stdout=out.decode(errors='replace'),
             stderr=err.decode(errors='replace'))
    require(rc == 0, 'OS command failed: ' + repr(args))
    return out.decode(errors='strict').strip().strip('\0')


def verify_can1(row, baseline):
    info = row['linkinfo']['info_data']
    require('UP' in row['flags'] and info['state'] == 'ERROR-ACTIVE' and
            info['bittiming']['bitrate'] == 1000000 and
            info['bittiming']['sample_point'] == .75 and
            info['berr_counter'] == {'tx': 0, 'rx': 0}, 'can1 state/bitrate/errors')
    require(row['linkinfo']['info_xstats'] == baseline['info_xstats'], 'can1 error-state counters changed')
    for direction in ('rx', 'tx'):
        actual, expected = row['stats64'][direction], baseline['stats64'][direction]
        require(set(actual) == set(expected), 'can1 statistics schema changed')
        require(actual['packets'] >= expected['packets'] and actual['bytes'] >= expected['bytes'],
                'can1 packet/byte counter regressed')
        for key, value in expected.items():
            if key not in ('bytes', 'packets'):
                require(actual[key] == value, 'can1 %s %s counter changed' % (direction, key))


def preflight(root, pins, ev):
    require(command(['mountpoint', '-q', '/data'], ev) == '', '/data mount')
    require(command(['hostname'], ev) == 'SBC3588' and
            command(['uname', '-m'], ev) == 'aarch64', 'SBC/aarch64 mismatch')
    require(Path('/sys/firmware/devicetree/base/serial-number').read_text().strip('\0\n') ==
            pins['serial'], 'serial mismatch')
    require(Path('/proc/sys/kernel/random/boot_id').read_text().strip() == pins['boot'], 'boot mismatch')
    require(digest('/etc/km3/device.json') == pins['device_sha256'] and
            not Path('/etc/km3/can.env').exists(), 'protected config mismatch')
    stable = root.parent / 'lift-bench'
    require(stable.is_symlink() and os.readlink(stable) == root.name, 'stable link mismatch')
    listeners = {}
    for suffix in ('all', 'fil', 'inv', 'sff', 'eff', 'err'):
        text = Path('/proc/net/can/rcvlist_' + suffix).read_text()
        listeners[suffix] = text
        require(not any(line.split() and line.split()[0] in ('can1', 'any')
                        for line in text.splitlines()), 'can1/any listener exists')
    links = {}
    for name in ('can0', 'can1'):
        links[name] = json.loads(command(['ip', '-j', '-details', '-statistics', 'link', 'show', name], ev))
    verify_can1(links['can1'][0], pins['can1_baseline'])
    ev.save('preflight.json', dict(links=links, listeners=listeners, pins=pins,
                                 maps=Path('/proc/self/maps').read_text()))


def check_config(config):
    require(config['schema'] == 1 and config['interface'] == 'can1' and config['bus'] == 'can-2'
            and config['bitrate'] == 1000000, 'TS interface config')
    require(len(config['nodes']) == 2 and {r['node_id'] for r in config['nodes']} == set(NODES),
            'explicit configured nodes 1,3 required')
    for row in config['nodes']:
        profile = 'pdf_00_10' if row['node_id'] == 1 else 'firmware_20_30'
        require(row['reduction_ratio'] == 36 and row['direction'] == 1 and
                row['motor_state_profile'] == profile and row['state_profile_evidence'] and
                row['brake_ack_contract_verified'] is True and row['brake_ack_evidence'] and
                1 <= row['reply_timeout_ms'] <= 200 and
                200 <= row['max_preflight_age_ms'] <= 1000, 'TS node contract/bounds')


def row_of(snapshot, node):
    rows = [row for row in snapshot['nodes'] if row['node_id'] == node]
    require(len(rows) == 1, 'missing/duplicate snapshot node')
    return rows[0]


def unhealthy(row):
    return bool(row.get('isolated') or row.get('brake_tainted') or row.get('last_error') or
                row.get('abort_reason') or row.get('error_state') or
                not row.get('motor_state_known', False))


def verify_close_report(code, report, initial):
    # Actual shape verified from C++ Session::Close and the physical PRACTICAL-R1
    # receipt: Backend.close returns (raw_rc, full_snapshot); full_snapshot.exit
    # contains result/bus_close_error/nodes. Never synthesize restoration fields.
    require(code == 0 and report['closed'] is True and report['exit']['result'] == 0 and
            report['exit']['bus_close_error'] == 0, 'native Close failed')
    reports = report['exit']['nodes']
    require(len(reports) == 2 and {r['node_id'] for r in reports} == set(NODES), 'Close node reports')
    for row in reports:
        require(all(row.get(key) is True for key in
                    ('physical_stop_observed', 'brake_restored', 'position_restored',
                     'motor_state_restored', 'stop_sent')) and row['stop_error'] == 0 and
                row['observation_error'] == 0, 'native restoration unconfirmed')
        require(row['initial_brake'] == initial[str(row['node_id'])]['brake'],
                'native original brake differs')


class RecordingBackend:
    """Every method executes only on the single TsOwner thread; cache reads are pure."""
    def __init__(self, backend, evidence):
        self.backend, self.ev = backend, evidence
        self.thread_id = threading.get_ident()

    def _call(self, name, *args):
        require(threading.get_ident() == self.thread_id, 'ABI crossed owner thread')
        result, error, rc = None, None, 0
        try:
            result = getattr(self.backend, name)(*args)
            if name == 'close':
                rc = result[0]
            return result
        except BaseException as exc:
            error, rc = repr(exc), getattr(exc, 'code', None)
            raise
        finally:
            snapshot, snapshot_error = None, None
            try:
                # Backend.close() already destroys its handle and retains the
                # exact native exit snapshot; never query that destroyed handle.
                snapshot = result[1] if name == 'close' and result is not None else self.backend.snapshot()
            except BaseException as exc:
                snapshot_error = repr(exc)
            self.ev.event('native_call', method=name, args=list(args), raw_rc=rc, error=error,
                          snapshot=snapshot, snapshot_error=snapshot_error)

    def snapshot(self):
        require(threading.get_ident() == self.thread_id, 'snapshot crossed owner thread')
        result = self.backend.snapshot()
        self.ev.event('native_snapshot', snapshot=result)
        return result

    def refresh(self, *args):
        return self._call('refresh', *args)

    def action(self, *args):
        return self._call('action', *args)

    def validate_output_motion(self, *args):
        return self._call('validate_output_motion', *args)

    def move_output(self, *args):
        return self._call('move_output', *args)

    def close(self):
        return self._call('close')


def acceptance_owner_class(base):
    class AcceptanceOwner(base):
        """Finite explicit sampling on the packaged owner, no background ordinary IO."""
        initial_acquired = False

        def _refresh(self):
            if self.initial_acquired:
                return
            self.initial_acquired = True
            for node in NODES:
                self.backend.refresh(node, True)
                snapshot = self._publish()
                require(not any(unhealthy(row) for row in snapshot['nodes']
                                if row['node_id'] == node), 'unsafe initial refresh')

        def _ordinary(self, item):
            future, kind, nodes, args, generation = item
            if kind != 'refresh':
                return super()._ordinary(item)
            try:
                with self.cv:
                    if generation != self.generation or self.failed or self.stop_nodes or self.close_future:
                        future.cancel()
                        return
                for node in nodes:
                    self.backend.refresh(node, *args)
                    snapshot = self._publish()
                    require(not any(unhealthy(row) for row in snapshot['nodes']), 'unsafe refresh')
                    self._observe_motion(snapshot)
                future.set_result(None)
            except BaseException as exc:
                with self.cv:
                    self.failed = str(exc)
                    self._cancel()
                future.set_exception(exc)
    return AcceptanceOwner


class Runner:
    def __init__(self, owner, config, evidence, pins, overall_seconds=150, motion_seconds=20,
                 map_guard=lambda: None):
        require(math.isfinite(overall_seconds) and 1 <= overall_seconds <= 180 and
                math.isfinite(motion_seconds) and 0 < motion_seconds <= 20, 'finite deadlines')
        self.owner, self.config, self.ev, self.pins = owner, config, evidence, pins
        self.end = time.monotonic() + overall_seconds
        self.motion_seconds, self.map_guard = motion_seconds, map_guard
        self.initial, self.operations = {}, []
        self.failed = False
        self.close_attempted = False
        self.close_receipt = None
        self.evidence_errors = []

    def safe_event(self, kind, **data):
        try:
            self.ev.event(kind, **data)
        except BaseException as exc:
            self.evidence_errors.append(repr(exc))

    def remaining(self, maximum=5):
        left = min(maximum, self.end - time.monotonic())
        require(left > 0, 'overall deadline expired')
        return left

    def await_future(self, future, maximum=5):
        return future.result(timeout=self.remaining(maximum))

    def snapshot(self):
        snapshot, failed, events = self.owner.published()
        self.ev.event('owner_cache', snapshot=snapshot, failed=failed, events=events)
        require(not failed, 'owner fault: ' + failed)
        require(not snapshot.get('exception_error') and not snapshot.get('emergency_invoked'),
                'native emergency/exception')
        require(not any(unhealthy(row) for row in snapshot['nodes']), 'unsafe node cache')
        self.map_guard()
        return snapshot

    def refresh(self, node, full=False):
        self.await_future(self.owner.submit('refresh', (node,), full))
        return self.snapshot()

    def fresh(self, row, since=0, full=False):
        now = time.monotonic_ns() // 1000
        cfg = next(r for r in self.config['nodes'] if r['node_id'] == row['node_id'])
        stamps = []
        for key in FULL if full else SAFETY:
            sample = row['samples'][key]
            stamp = sample['received_mono_us']
            require(sample['valid'] is True and sample['retained_raw_is_current'] is True and
                    since < stamp <= now and now - stamp <= cfg['max_preflight_age_ms'] * 1000,
                    'not independent fresh feedback: ' + key)
            if key in SAFETY:
                stamps.append(stamp)
        require(stamps == sorted(stamps), 'Safety sample causal ordering')
        return max(stamps)

    def stopped(self, node, since):
        """Independent two-cycle observation; intentionally NEVER tests old target."""
        previous = None
        cycles = 0
        deadline = min(self.end, time.monotonic() + 5)
        while time.monotonic() < deadline:
            cycles += 1
            require(cycles <= 100, 'independent stop sampling bound')
            row = row_of(self.refresh(node), node)
            stamp = self.fresh(row, since)
            stationary = (row['motion_active'] is False and
                          abs(row['speed_dps']) <= row['stationary_speed_dps'])
            if stationary and previous is not None:
                # Compare published native raw observations only; no command/unit conversion.
                require(abs(row['multi_angle_raw'] - previous['multi_angle_raw']) <=
                        row['arrival_tolerance_raw'], 'post-STOP positions not stable')
                self.ev.event('independent_stopped', node=node, first=previous, second=row,
                              since_mono_us=since, target_tested=False)
                return row
            previous = copy.deepcopy(row) if stationary else None
            since = stamp
            time.sleep(.02)
        raise AcceptanceError('independent stop observation deadline')

    def stop_and_observe(self, node):
        results = self.await_future(self.owner.stop((node,)))
        self.ev.event('explicit_stop_result', results=results)
        require(results == [(node, None)], 'STOP failed/unknown')
        # All confirming samples must postdate completion of explicit STOP.
        return self.stopped(node, time.monotonic_ns() // 1000)

    def motion(self, node, absolute, angle):
        require(sum(op['node'] == node and op['absolute'] == absolute for op in self.operations) == 0,
                'one relative + one absolute only')
        require(isinstance(angle, (int, float)) and not isinstance(angle, bool) and math.isfinite(angle),
                'finite output angle')
        speed = 100.0
        self.operations.append(dict(node=node, absolute=absolute, output_degrees=angle,
                                    output_speed_degrees_s=speed))
        begin = time.monotonic_ns() // 1000
        self.await_future(self.owner.submit('move', (node,), absolute, angle, speed))
        submitted = row_of(self.snapshot(), node)
        require(submitted['motion_active'] is True, 'native motion was not activated')
        deadline = min(self.end, time.monotonic() + self.motion_seconds)
        count = 0
        since = begin
        while time.monotonic() < deadline:
            row = row_of(self.refresh(node), node)
            since = self.fresh(row, since)
            count += 1
            require(count <= 400, 'motion sampling bound')
            # Native owns target tolerance, two-sample settled state, speed,
            # raw delta and budgets. A limited target crossing is not a fault.
            if row['motion_active'] is False:
                require(count >= 2, 'native completion lacked two explicit fresh cycles')
                self.ev.event('native_motion_completed', node=node, absolute=absolute,
                              begin_mono_us=begin, cycles=count, row=row)
                return self.stop_and_observe(node)
            time.sleep(.03)
        raise AcceptanceError('native motion completion deadline')

    def abort(self, reason):
        self.failed = True
        # Freeze before queuing STOP. STOP priority cancels every ordinary item.
        with self.owner.cv:
            self.owner.failed = str(reason)
            self.owner._cancel()
        # STOP admission precedes best-effort logging: disk-full or serialization
        # failure must never suppress attempts on configured sibling nodes.
        try:
            results = self.owner.stop(NODES).result(timeout=5)
            self.safe_event('abort_stop_all', results=results)
        except BaseException as exc:
            self.safe_event('abort_stop_all_unknown', error=repr(exc), raw_rc=getattr(exc, 'code', None))
        self.safe_event('abort_freeze', reason=str(reason))
        snapshot, failed, events = self.owner.published()
        self.safe_event('abort_cache_only', snapshot=snapshot, failed=failed, events=events)
        return dict(success=False, exit_code=1, failure=str(reason), stop_only=True,
                    close_called=self.close_attempted, native_close_receipt=self.close_receipt,
                    restoration='unknown; no automatic return or brake write',
                    initial=self.initial, operations=self.operations, evidence_errors=self.evidence_errors)

    def execute(self):
        try:
            self.owner.start()
            self.await_future(self.owner.ready)
            self.map_guard()
            snapshot = self.snapshot()
            # Capture every original position/brake before any movement/release.
            for node in NODES:
                row = row_of(snapshot, node)
                self.fresh(row, full=True)
                require(row['brake'] == self.pins['initial_brakes'][str(node)], 'initial brake differs')
                require(row['motor_state_profile'] == ('pdf_00_10' if node == 1 else 'firmware_20_30'),
                        'native state profile differs')
                require(row['origin_output_degrees'] == row['output_degrees'] and
                        math.isfinite(row['origin_output_degrees']), 'native initial origin missing')
                self.initial[str(node)] = copy.deepcopy(row)
            self.ev.save('initial.json', self.initial)
            skipped = []
            for node in NODES:
                initial = self.initial[str(node)]
                if initial['motor_enabled'] is False:
                    skipped.append(dict(node=node, reason='initially disabled; Run forbidden'))
                    continue
                require(initial['motor_enabled'] is True and initial['motor_state'] ==
                        (0 if node == 1 else 0x30), 'initial enabled profile mismatch')
                observed = self.stopped(node, 0)
                if observed['brake'] == APPLIED:
                    self.await_future(self.owner.submit('action', (node,), 4, 0, 0, 1))
                    require(row_of(self.snapshot(), node)['brake'] == RELEASED, 'brake release unknown')
                # Exactly two explicit acceptance motions, sequential per node.
                self.motion(node, False, 1.0)
                self.motion(node, True, initial['origin_output_degrees'])
            # Close is allowed only after the entire successful normal recipe.
            require(self.end - time.monotonic() >= 10, 'insufficient bounded Close reserve')
            self.close_attempted = True
            code, report = self.await_future(self.owner.close(), maximum=10)
            self.close_receipt = dict(raw_rc=code, report=report)
            self.ev.event('native_close_destroy_receipt', raw_rc=code, report=report)
            verify_close_report(code, report, self.initial)
            self.map_guard()
            return dict(success=not skipped, exit_code=0 if not skipped else 2, initial=self.initial,
                        operations=self.operations, skipped=skipped, close_called=True,
                        native_close_result=code, exit=report['exit'])
        except BaseException as exc:
            # Close may already have happened but no second Close is ever attempted.
            detail = traceback.format_exc()
            result = self.abort(exc)
            self.safe_event('exception', error=repr(exc), traceback=detail)
            return result


def main():
    parser = argparse.ArgumentParser(description='待 Root 审核的统一 TS 输出角度有限验收')
    parser.add_argument('--install', type=Path, required=True)
    parser.add_argument('--pins', type=Path, required=True)
    parser.add_argument('--evidence', type=Path, required=True)
    parser.add_argument('--ready-file', type=Path)
    parser.add_argument('--continue-file', type=Path)
    args = parser.parse_args()
    require(args.evidence.is_absolute() and
            args.evidence.as_posix().startswith('/data/km3/ts5009-lift/'), 'evidence outside /data')
    ev = Evidence(args.evidence)
    summary = dict(success=False, exit_code=1, control_created=False)
    try:
        pins = json.loads(args.pins.read_text())
        root, config_path, library = verify_package(args.install, pins)
        preflight(root, pins, ev)
        initial_maps = Path('/proc/self/maps').read_text()

        def maps_guard():
            current = Path('/proc/self/maps').read_text()
            for name in ('libkm3_lift_bench', 'liblyscan', 'libusb'):
                if name not in initial_maps:
                    require(name not in current, 'TS-only process loaded forbidden DSO: ' + name)
            ev.event('maps_guard', maps=current)

        # Only these package paths are imported; __main__, AB ABI and discovery
        # are never imported. No runtime fallback to an unpinned checkout.
        sys.path.insert(0, str(root / 'tools'))
        import lift_bench.ts_owner as owner_module
        from lift_bench.unified_config import read_config
        from ts5009_bench.abi import Backend as TsBackend
        for module in (owner_module, sys.modules['lift_bench.unified_config'],
                       sys.modules['ts5009_bench.abi']):
            require(Path(module.__file__).resolve().is_relative_to(root), 'foreign Python module')
        _, config = read_config(config_path, models=(2,))
        check_config(config)
        config['log_dir'] = str(ev.root / 'native')
        orchestration_barrier(ev, args.ready_file, args.continue_file)

        def factory():
            ev.event('native_create_begin', require_output_motion=True, readonly=False, mock=False)
            try:
                backend = TsBackend(library, config, mock=False, readonly=False,
                                    require_output_motion=True)
            except BaseException as exc:
                ev.event('native_create_failed', raw_rc=getattr(exc, 'code', None), error=repr(exc))
                raise
            ev.event('native_create_completed', raw_rc=0)
            return RecordingBackend(backend, ev)

        owner = acceptance_owner_class(owner_module.TsOwner)(factory, config, refresh_period=3600)
        def interrupt(signum, frame):
            signal.alarm(0)
            for pending in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGALRM):
                signal.signal(pending, signal.SIG_IGN)
            raise AcceptanceError('signal ' + str(signum))
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP, signal.SIGALRM):
            signal.signal(sig, interrupt)
        signal.alarm(155)
        summary = Runner(owner, config, ev, pins, map_guard=maps_guard).execute()
        signal.alarm(0)
    except BaseException as exc:
        summary.update(failure=repr(exc), traceback=traceback.format_exc())
    ev.save('exit-receipt.json', summary)
    ev.sync()
    print(json.dumps(summary, ensure_ascii=False, allow_nan=False), flush=True)
    # Faults retain no automatic destructor/Close path. The process ends so the
    # OS releases its fd; the receipt explicitly keeps physical outcome unknown.
    os._exit(summary['exit_code'])


if __name__ == '__main__':
    main()
