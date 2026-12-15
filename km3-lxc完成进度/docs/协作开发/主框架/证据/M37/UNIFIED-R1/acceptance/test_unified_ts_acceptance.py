"""Offline-only lifecycle fakes. No CDLL, sockets, SSH, subprocess or hardware."""
import ast
import copy
import importlib.util
import json
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[6]
sys.path.insert(0, str(ROOT / 'tools'))
from lift_bench.ts_owner import TsOwner

spec = importlib.util.spec_from_file_location('unified_ts_acceptance', HERE / 'unified_ts_acceptance.py')
helper = importlib.util.module_from_spec(spec)
spec.loader.exec_module(helper)


class NativeError(RuntimeError):
    code = 2004


class FakeNative:
    def __init__(self, mode='', disabled=None):
        self.calls = []
        self.mode = mode
        self.owner_thread = threading.get_ident()
        self.closed = False
        self.motion = None
        self.cycles = 0
        self.refresh_count = {1: 0, 3: 0}
        self.failed_once = False
        self.rows = {}
        self.trace = {'overflow': False, 'records': []}
        for node, output, brake in ((1, 1.25, helper.RELEASED), (3, -0.25, helper.APPLIED)):
            self.rows[node] = dict(node_id=node, isolated=False, brake_tainted=False, last_error=0,
                                  abort_reason=0, error_state=0, motor_state_known=True,
                                  motor_enabled=node != disabled, motor_state=0 if node == 1 else 48,
                                  motor_state_profile='pdf_00_10' if node == 1 else 'firmware_20_30',
                                  brake=brake, origin_output_degrees=output, output_degrees=output,
                                  origin_raw=12345 if node == 1 else 76543,
                                  multi_angle_raw=12345 if node == 1 else 76543,
                                  speed_dps=0, stationary_speed_dps=20, arrival_tolerance_raw=100,
                                  motion_active=False, samples={})
        if mode == 'initial_unknown':
            self.rows[1]['motor_state_known'] = False

    def record(self, method, *args):
        assert threading.get_ident() == self.owner_thread
        self.calls.append((method, *args))
        self.trace = {'overflow': False, 'records': [{'fake_method': method, 'args': args}]}

    def snapshot(self):
        assert threading.get_ident() == self.owner_thread
        assert not self.closed, 'snapshot after destroyed handle'
        return copy.deepcopy(dict(nodes=list(self.rows.values()), tx_audit=self.trace,
                                  exception_error=0, emergency_invoked=False, closed=self.closed))

    def refresh(self, node, full=True):
        self.record('refresh', node, full)
        self.refresh_count[node] += 1
        if self.motion == node:
            self.cycles += 1
            if self.mode == 'motion_fault' and self.cycles == 1:
                self.rows[node]['isolated'] = True
                self.rows[node]['last_error'] = 2004
                raise NativeError('fake refresh unknown')
            if self.mode != 'never_settles':
                if self.cycles == 1:
                    # Deliberate limited crossing, still active and healthy.
                    self.rows[node]['output_degrees'] = self.target + .1
                    self.rows[node]['speed_dps'] = 40
                else:
                    self.rows[node]['output_degrees'] = self.target
                    self.rows[node]['speed_dps'] = 0
                if self.cycles >= 3:
                    self.rows[node]['motion_active'] = False
                    self.motion = None
        time.sleep(.001)
        stamp = time.monotonic_ns() // 1000
        for key in helper.FULL if full else helper.SAFETY:
            self.rows[node]['samples'][key] = dict(valid=True, retained_raw_is_current=True,
                                                   received_mono_us=stamp)

    def validate_output_motion(self, *args):
        self.record('validate_output_motion', *args)

    def move_output(self, node, absolute, angle, speed):
        self.record('move_output', node, absolute, angle, speed)
        if self.mode == 'move_unknown':
            raise NativeError('fake move unknown')
        self.motion, self.cycles = node, 0
        self.target = angle if absolute else self.rows[node]['output_degrees'] + angle
        self.rows[node]['motion_active'] = True

    def action(self, node, action, delta=0, speed=0, confirmation=0):
        self.record('action', node, action, delta, speed, confirmation)
        if action == 4:
            assert self.refresh_count[node] >= 3, 'release before known stop'
            assert confirmation == 1
            self.rows[node]['brake'] = helper.RELEASED
        elif action == 1:
            if self.mode == 'stop_unknown' and not self.failed_once:
                self.failed_once = True
                raise NativeError('fake stop unknown')
            self.motion = None
            self.rows[node]['motion_active'] = False
        else:
            raise AssertionError('forbidden control')

    def close(self):
        self.record('close')
        report = self.snapshot()
        self.closed = True
        report['closed'] = True
        report['exit'] = json.loads((HERE / 'native-close-shape.reference.json').read_text())['report']['exit']
        return 0, report


class AcceptanceTests(unittest.TestCase):
    def run_recipe(self, mode='', disabled=None, motion_seconds=1):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        evidence = helper.Evidence(Path(temp.name) / 'evidence')
        self.addCleanup(evidence.stream.close)
        if mode == 'logging_fault':
            original_event = evidence.event
            def failing_event(kind, **data):
                if data.get('method') == 'move_output' or getattr(evidence, 'disk_failed', False):
                    evidence.disk_failed = True
                    raise OSError('fake disk full')
                return original_event(kind, **data)
            evidence.event = failing_event
        created = []
        config = {'nodes': [dict(node_id=node, max_preflight_age_ms=1000) for node in helper.NODES]}

        def factory():
            backend = FakeNative(mode, disabled)
            created.append(backend)
            return helper.RecordingBackend(backend, evidence)

        owner = helper.acceptance_owner_class(TsOwner)(factory, config, refresh_period=3600)
        runner = helper.Runner(owner, config, evidence,
                               {'initial_brakes': {'1': helper.RELEASED, '3': helper.APPLIED}},
                               overall_seconds=30, motion_seconds=motion_seconds)
        result = runner.execute()
        events = [json.loads(line) for line in (evidence.root / 'events.jsonl').read_text().splitlines()]
        # Faulted owners intentionally stay alive as daemon threads with fake-only
        # state. Never call close as test cleanup: that would hide the invariant.
        return result, created[0], events, owner

    def test_success_single_owner_exact_output_api_and_successful_close(self):
        result, backend, events, owner = self.run_recipe()
        self.assertTrue(result['success'])
        self.assertEqual(result['exit_code'], 0)
        self.assertEqual([c for c in backend.calls if c[0] == 'move_output'],
                         [('move_output', 1, False, 1.0, 100.0),
                          ('move_output', 1, True, 1.25, 100.0),
                          ('move_output', 3, False, 1.0, 100.0),
                          ('move_output', 3, True, -.25, 100.0)])
        self.assertEqual(sum(c[0] == 'close' for c in backend.calls), 1)
        self.assertTrue(owner.closed)
        self.assertTrue(any(e['kind'] == 'native_close_destroy_receipt' for e in events))

    def test_brake_release_only_after_independent_stop_and_once(self):
        _, backend, events, _ = self.run_recipe()
        releases = [c for c in backend.calls if c[0] == 'action' and c[2] == 4]
        self.assertEqual(releases, [('action', 3, 4, 0, 0, 1)])
        self.assertEqual(len([e for e in events if e['kind'] == 'independent_stopped']), 6)
        self.assertTrue(all(not e['target_tested'] for e in events if e['kind'] == 'independent_stopped'))

    def test_limited_crossing_is_not_fault_and_native_completion_requires_cycles(self):
        result, _, events, _ = self.run_recipe()
        self.assertTrue(result['success'])
        completed = [e for e in events if e['kind'] == 'native_motion_completed']
        self.assertEqual(len(completed), 4)
        self.assertTrue(all(e['cycles'] == 3 for e in completed))
        self.assertTrue(any(e['kind'] == 'native_snapshot' and
                            any(r['motion_active'] and r['speed_dps'] == 40 for r in e['snapshot']['nodes'])
                            for e in events))

    def test_move_unknown_stops_all_no_close_refresh_or_return(self):
        result, backend, events, owner = self.run_recipe('move_unknown')
        self.assertFalse(result['success'])
        self.assertFalse(result['close_called'])
        moves = [c for c in backend.calls if c[0] == 'move_output']
        self.assertEqual(len(moves), 1)
        after = backend.calls[backend.calls.index(moves[0]) + 1:]
        self.assertEqual([c[:3] for c in after], [('action', 1, 1), ('action', 3, 1)])
        self.assertFalse(owner.closed)
        error = next(e for e in events if e.get('method') == 'move_output')
        self.assertEqual(error['raw_rc'], 2004)
        self.assertIn('tx_audit', error['snapshot'])

    def test_motion_refresh_fault_freezes_before_stop_all(self):
        result, backend, events, _ = self.run_recipe('motion_fault')
        self.assertFalse(result['success'])
        self.assertFalse(any(c[0] == 'close' for c in backend.calls))
        error = next(e for e in events if e.get('method') == 'refresh' and e['error'])
        self.assertEqual(error['raw_rc'], 2004)
        last = backend.calls[-2:]
        self.assertEqual([c[:3] for c in last], [('action', 1, 1), ('action', 3, 1)])

    def test_failed_stop_still_attempts_other_node_and_no_close(self):
        result, backend, events, _ = self.run_recipe('stop_unknown')
        self.assertFalse(result['success'])
        self.assertEqual([c[:3] for c in backend.calls[-2:]], [('action', 1, 1), ('action', 3, 1)])
        self.assertFalse(any(c[0] == 'close' for c in backend.calls))
        self.assertTrue(any(e.get('raw_rc') == 2004 for e in events))

    def test_initial_unknown_is_stop_only(self):
        result, backend, _, _ = self.run_recipe('initial_unknown')
        self.assertFalse(result['success'])
        self.assertFalse(any(c[0] == 'move_output' or c[0] == 'close' for c in backend.calls))
        self.assertEqual([c[:3] for c in backend.calls[-2:]], [('action', 1, 1), ('action', 3, 1)])

    def test_initial_disabled_skips_node_never_run(self):
        result, backend, _, _ = self.run_recipe(disabled=3)
        self.assertFalse(result['success'])
        self.assertEqual(result['exit_code'], 2)
        self.assertEqual(result['skipped'][0]['node'], 3)
        self.assertTrue(result['close_called'])
        self.assertFalse(any(c[0] == 'move_output' and c[1] == 3 for c in backend.calls))
        self.assertFalse(any(c[0] == 'action' and c[2] == 2 for c in backend.calls))

    def test_motion_deadline_is_finite_and_no_close(self):
        result, backend, _, _ = self.run_recipe('never_settles', motion_seconds=.01)
        self.assertFalse(result['success'])
        self.assertIn('deadline', result['failure'])
        self.assertFalse(any(c[0] == 'close' for c in backend.calls))

    def test_evidence_failure_after_move_cannot_suppress_stop_all(self):
        result, backend, _, _ = self.run_recipe('logging_fault')
        self.assertFalse(result['success'])
        self.assertTrue(result['evidence_errors'])
        self.assertEqual([c[:3] for c in backend.calls[-2:]], [('action', 1, 1), ('action', 3, 1)])
        self.assertFalse(any(c[0] == 'close' for c in backend.calls))

    def test_pin_template_rejects_pending_and_fixed_identity_changes(self):
        pins = dict(source_sha='a' * 40, manifest_sha256='b' * 64, config_sha256='c' * 64,
                    ts_dso_sha256='d' * 64, version_name='lift-bench-' + 'a' * 12,
                    helper_sha256=helper.digest(HERE / 'unified_ts_acceptance.py'),
                    serial=helper.SERIAL, boot=helper.BOOT, device_sha256=helper.DEVICE_SHA,
                    initial_brakes={'1': helper.RELEASED, '3': helper.APPLIED})
        helper.check_pins(pins)
        for key in ('source_sha', 'manifest_sha256', 'config_sha256', 'ts_dso_sha256', 'helper_sha256', 'boot'):
            bad = dict(pins, **{key: 'PENDING_ROOT_REVIEW'})
            with self.assertRaises(helper.AcceptanceError):
                helper.check_pins(bad)

    def test_real_native_close_shape_and_false_restoration_are_checked(self):
        report = json.loads((HERE / 'native-close-shape.reference.json').read_text())['report']
        initial = {'1': {'brake': helper.RELEASED}, '3': {'brake': helper.APPLIED}}
        helper.verify_close_report(0, report, initial)
        for key in ('brake_restored', 'position_restored', 'stop_sent', 'physical_stop_observed'):
            bad = copy.deepcopy(report)
            bad['exit']['nodes'][1][key] = False
            with self.assertRaises(helper.AcceptanceError):
                helper.verify_close_report(0, bad, initial)

    def test_all_can1_error_drop_and_state_counters_match_actual_baseline(self):
        row = json.loads((HERE / 'can1-baseline.reference.json').read_text())['can1']
        baseline = dict(stats64=copy.deepcopy(row['stats64']),
                        info_xstats=copy.deepcopy(row['linkinfo']['info_xstats']))
        helper.verify_can1(row, baseline)
        for direction in ('rx', 'tx'):
            for key in row['stats64'][direction]:
                if key in ('bytes', 'packets'):
                    continue
                bad = copy.deepcopy(row)
                bad['stats64'][direction][key] += 1
                with self.assertRaises(helper.AcceptanceError):
                    helper.verify_can1(bad, baseline)
        for key in row['linkinfo']['info_xstats']:
            bad = copy.deepcopy(row)
            bad['linkinfo']['info_xstats'][key] += 1
            with self.assertRaises(helper.AcceptanceError):
                helper.verify_can1(bad, baseline)

    def test_soname_symlink_to_manifest_receipted_real_file(self):
        with tempfile.TemporaryDirectory() as temp:
            source = 'a' * 40
            root = Path(temp) / ('lift-bench-' + source[:12])
            root.mkdir()
            files = {'libkm3_ts5009_bench.so.1.0.0': b'FAKE ELF NEVER LOADED',
                     'tools/lift_bench/ts_owner.py': b'# owner fixture',
                     'tools/lift_bench/unified_config.py': b'# config fixture',
                     'tools/ts5009_bench/abi.py': b'# adapter fixture'}
            entries = []
            for name, data in files.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
                entries.append(dict(path=name, type='file', size=len(data), sha256=helper.digest(path)))
            for name, target in (('libkm3_ts5009_bench.so.1', 'libkm3_ts5009_bench.so.1.0.0'),
                                 ('libkm3_ts5009_bench.so', 'libkm3_ts5009_bench.so.1')):
                (root / name).symlink_to(target)
                entries.append(dict(path=name, type='symlink', target=target))
            manifest = dict(schema=2, source_sha=source, architecture='aarch64',
                            ts5009_output_motion_api_version=1, files=entries)
            (root / 'MANIFEST.json').write_text(json.dumps(manifest))
            checksums = [helper.digest(root / n) + '  ' + n for n in list(files) + ['MANIFEST.json']]
            (root / 'SHA256SUMS').write_text('\n'.join(checksums) + '\n')
            (root / 'config.json').write_text('{}')
            pins = dict(source_sha=source, version_name=root.name,
                        manifest_sha256=helper.digest(root / 'MANIFEST.json'),
                        config_sha256=helper.digest(root / 'config.json'),
                        ts_dso_sha256=helper.digest(root / 'libkm3_ts5009_bench.so'),
                        helper_sha256=helper.digest(HERE / 'unified_ts_acceptance.py'),
                        serial=helper.SERIAL, boot=helper.BOOT, device_sha256=helper.DEVICE_SHA,
                        initial_brakes={'1': helper.RELEASED, '3': helper.APPLIED})
            _, _, library = helper.verify_package(root, pins)
            self.assertTrue(library.is_symlink())
            (root / 'libkm3_ts5009_bench.so.1.0.0').write_bytes(b'tampered')
            with self.assertRaises(helper.AcceptanceError):
                helper.verify_package(root, pins)

    def test_capture_barrier_waits_before_create_and_is_bounded(self):
        with tempfile.TemporaryDirectory() as temp:
            ev = helper.Evidence(Path(temp) / 'evidence')
            self.addCleanup(ev.stream.close)
            ready, continuation = ev.root / 'ready', ev.root / 'continue'
            def outer_capture():
                deadline = time.monotonic() + 1
                while not ready.exists() and time.monotonic() < deadline:
                    time.sleep(.001)
                self.assertFalse(json.loads(ready.read_text())['native_create_started'])
                continuation.touch()
            thread = threading.Thread(target=outer_capture)
            thread.start()
            helper.orchestration_barrier(ev, ready, continuation, .5)
            thread.join()
            with self.assertRaises(helper.AcceptanceError):
                helper.orchestration_barrier(ev, ev.root / 'ready2', ev.root / 'continue2', .01)

    def test_no_protocol_or_unit_conversions_in_motion_recipe(self):
        tree = ast.parse((HERE / 'unified_ts_acceptance.py').read_text())
        runner = next(n for n in tree.body if isinstance(n, ast.ClassDef) and n.name == 'Runner')
        motion = next(n for n in runner.body if isinstance(n, ast.FunctionDef) and n.name == 'motion')
        self.assertFalse(any(isinstance(n, ast.BinOp) and isinstance(n.op, (ast.Mult, ast.Div))
                             for n in ast.walk(motion)))
        source = (HERE / 'unified_ts_acceptance.py').read_text()
        self.assertNotIn('import socket', source)
        self.assertNotIn('ctypes', source)
        self.assertNotIn('bytes.fromhex', source)


if __name__ == '__main__':
    unittest.main()
