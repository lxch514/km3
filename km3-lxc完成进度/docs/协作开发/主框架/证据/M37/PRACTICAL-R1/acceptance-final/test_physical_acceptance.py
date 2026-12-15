#!/usr/bin/env python3
"""Offline only. A deterministic peer/ABI double, never loads a CAN backend."""
import contextlib
import copy
import importlib.util
import io
import json
import os
from pathlib import Path
import signal
import tempfile
import unittest
from unittest import mock

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('physical_acceptance', HERE/'physical_acceptance.py')
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)


class FakeClock:
    def __init__(self):
        self.ns = 10000000000
        self.sleeps = []

    def monotonic_ns(self):
        return self.ns

    def time_ns(self):
        return 1800000000000000000+self.ns

    def tick(self, ms=1):
        self.ns += int(ms*1000000)

    def sleep(self, seconds):
        self.sleeps.append(seconds)
        self.ns += int(seconds*1000000000)


class FakeBackend:
    """Separate physical state model: accepted moves settle after two read cycles.

    J6 motion advances to 10,000raw on the first fresh Safety cycle, remains
    active until a STOP freezes it, and requires two later cycles to settle.
    This is simulated evidence only, not mechanical or physical RX evidence.
    """
    def __init__(self, world, cfg, readonly):
        self.world, self.cfg, self.readonly = world, cfg, readonly
        self.closed = False
        self.audit = []
        self.sequence = 0
        self.last_action = {}
        self.tx = 0
        self.exit = {}
        self.motion = {}
        self.jog_number = {1: 0, 3: 0}
        self.long_jog_number = {1: 0, 3: 0}
        self.rows = {}
        self.world.log.append(('create', readonly))
        for ident in (1, 3):
            base = world.physical[ident]
            self.rows[ident] = dict(node_id=ident, samples={}, isolated=False, last_error=0,
                abort_reason=0, error_state=0, brake_tainted=False, motor_state_known=True,
                motor_enabled=True, motor_state=0 if ident == 1 else 0x30,
                brake=base['brake'], speed_dps=0,
                multi_angle_raw=base['position']+(4 if world.fault=='control_origin_shift' and not readonly else 0),
                origin_raw=None, return_delta_raw=None, cumulative_raw=0, session_cumulative_raw=0,
                motion_target_raw=0, motion_active=False, temperature_c=25, status2_temperature_c=25)
            if world.fault == 'initial_unknown' and ident == 3:
                self.rows[ident]['motor_state_known'] = False
            if world.fault == 'disabled' and ident == 3:
                self.rows[ident]['motor_enabled'] = False
                self.rows[ident]['motor_state'] = 0x20
            for opcode in (0x9A,0x9C,0x8C,0x92,0x90,0x94,0x30,0x33,0x37):
                self.rows[ident]['samples'][hex(opcode).upper().replace('0X','0x')] = self.sample(ident, opcode, valid=False)

    def sample(self, ident, opcode, valid=True):
        row = self.rows.get(ident, {})
        payload = bytearray(8)
        payload[0] = opcode
        if opcode == 0x8C:
            payload[1] = 0 if row.get('brake', p.APPLIED) == p.APPLIED else 1
        if opcode == 0x92:
            payload[1:] = row.get('multi_angle_raw', 0).to_bytes(7, 'little', signed=True)
        return dict(valid=valid, retained_raw_is_current=valid, id=0x140+ident,
                    id_hex=hex(0x140+ident), dlc=8, extended=False, remote=False, fd=False,
                    hex=' '.join('%02X' % x for x in payload),
                    received_mono_us=self.world.clock.ns//1000 if valid else 0)

    def reset(self):
        self.sequence += 1
        self.audit = []

    def frame(self, ident, opcode, value=0, speed=0, target=0):
        data = bytearray(8)
        data[0] = opcode
        if opcode == 0x8C:
            data[1] = value
        elif opcode == 0xA4:
            data[2:4] = speed.to_bytes(2, 'little')
            data[4:8] = target.to_bytes(4, 'little', signed=True)
        self.audit.append(dict(id=0x140+ident, dlc=8, extended=False, remote=False, fd=False,
                               hex=' '.join('%02X' % x for x in data), mono_us=self.world.clock.ns//1000,
                               send_attempted=True, hal_accepted=True, hal_error=0))
        self.tx += 1

    def snapshot(self):
        self.world.log.append(('snapshot', self.readonly))
        for row in self.rows.values():
            if row['origin_raw'] is not None:
                row['return_delta_raw'] = row['origin_raw']-row['multi_angle_raw']
        return copy.deepcopy(dict(readonly=self.readonly, mock=False, nodes=list(self.rows.values()),
            last_action=self.last_action, tx_count=self.tx, closed=self.closed, exit=self.exit,
            tx_audit=dict(call_sequence=self.sequence, overflow=False, records=self.audit)))

    def refresh(self, ident, full=True):
        self.world.log.append(('refresh', self.readonly, ident, full))
        self.reset()
        self.read(ident, full)

    def read(self, ident, full):
        self.world.clock.tick()
        row = self.rows[ident]
        fault = self.world.fault
        moving = self.motion.get(ident)
        if self.readonly and fault == 'initial_timeout':
            raise RuntimeError('initial Full response timeout')
        if moving:
            moving['cycles'] += 1
            if not self.readonly and self.jog_number[ident] == 1:
                if fault in ('refresh_failure', 'stop_failure'):
                    raise RuntimeError('injected one response timeout')
                if fault == 'signal':
                    p.signal_failure(signal.SIGTERM, None)
                if fault == 'deadline':
                    self.world.clock.tick(5100)
            if moving['stopped']:
                row['speed_dps'] = 0
                if fault == 'j6_coast_to_target' and moving['j6']:
                    # STOP was sent after a fresh intermediate observation,
                    # but the independent stable result is at the target.
                    row['multi_angle_raw'] = moving['target']
            elif moving['j6']:
                row['multi_angle_raw'] = moving['start'] + (18020 if fault == 'j6_past' else 18000 if fault == 'j6_late' else 10000)
                row['speed_dps'] = 3600
            else:
                row['multi_angle_raw'] = moving['target']
                if fault == 'return_remaining3601' and self.jog_number[ident] == 1:
                    row['multi_angle_raw'] -= 1
                row['speed_dps'] = 0
            if abs(row['speed_dps']) <= 20 and moving['cycles'] >= 2:
                row['motion_active'] = False
                del self.motion[ident]
            if fault == 'overspeed' and self.jog_number[ident] == 1 and moving['cycles'] == 1:
                row['speed_dps'] = 3938
            if fault == 'cpp_fault' and self.jog_number[ident] == 1:
                row.update(isolated=True, last_error=1, abort_reason=1)
            if fault == 'position_outside_envelope' and self.jog_number[ident] == 1:
                row['multi_angle_raw'] = row['origin_raw']+36001
            if fault == 'j4_observed_overshoot2747' and self.long_jog_number[ident] == 1 and moving['cycles'] == 1:
                row['multi_angle_raw'] = moving['target']+2747
                row['speed_dps'] = 4927
            if fault == 'position_overshoot' and self.jog_number[ident] == 1 and moving['cycles'] == 1:
                row['multi_angle_raw'] = moving['target']+101
            if fault == 'tolerance_jitter' and not moving['j6']:
                row['multi_angle_raw'] = moving['target'] + (-50 if moving['cycles'] % 2 else 50)
                row['speed_dps'] = -20 if moving['cycles'] % 2 else 20
            if fault == 'overtemperature' and self.jog_number[ident] == 1:
                row['temperature_c'] = 80
            if fault == 'temperature_jump' and self.jog_number[ident] == 3:
                row['status2_temperature_c'] = 36
        if fault == 'initial_fault' and self.readonly:
            row['error_state'] = 1
        if fault == 'initial_moving' and self.readonly:
            row['speed_dps'] = 21
        if fault == 'drift' and not self.readonly and row['brake'] == p.RELEASED and self.jog_number[ident] == 0:
            row['multi_angle_raw'] += 101
        if fault == 'stable11' and (not moving or moving['stopped'] or not moving['j6']):
            row['speed_dps'] = 11
        release_sample = None
        if (self.world.release_samples is not None and not self.readonly and
                row['brake'] == p.RELEASED and self.jog_number[ident] == 0):
            index = self.world.release_reads[ident]
            self.world.release_reads[ident] += 1
            release_sample = self.world.release_samples[min(index, len(self.world.release_samples)-1)]
            self.world.clock.tick(release_sample.get('delay_ms', 0))
            if release_sample.get('timeout'):
                raise RuntimeError('injected release Safety response timeout')
            row.update(speed_dps=release_sample['speed'],
                       multi_angle_raw=(row['origin_raw'] if row['origin_raw'] is not None else row['multi_angle_raw'])+release_sample['offset'])
            row.update(release_sample.get('fields', {}))
        for opcode in (0x9A,0x9C,0x8C,0x92) + ((0x90,0x94) if full else ()):
            self.frame(ident, opcode, 0x10 if opcode == 0x8C else 0)
            key = hex(opcode).upper().replace('0X','0x')
            old = row['samples'][key]
            row['samples'][key] = self.sample(ident, opcode)
            if release_sample is not None and opcode == 0x9C:
                row['samples'][key]['received_mono_us'] -= int(release_sample.get('speed_age_ms', 0)*1000)
            if release_sample is not None and release_sample.get('stale') and opcode == 0x9C:
                # Freeze at a sample older than Runner's last consumed sample,
                # rather than the newer internal brake preflight observation.
                row['samples'][key]['received_mono_us'] = self.world.start_mono_us
            if fault == 'stale_sample' and moving and opcode == 0x92:
                row['samples'][key]['received_mono_us'] = old['received_mono_us']
        if row['origin_raw'] is None:
            row['origin_raw'] = row['multi_angle_raw']
        row['return_delta_raw'] = row['origin_raw']-row['multi_angle_raw']
        self.world.physical[ident] = dict(position=row['multi_angle_raw'], brake=row['brake'])

    def action(self, ident, action, delta=0, speed=0, confirmation=0):
        self.world.log.append(('action', self.readonly, ident, action, delta, speed, confirmation))
        if self.readonly:
            raise AssertionError('readonly action')
        self.reset()
        self.world.clock.tick()
        row = self.rows[ident]
        if action == p.STOP:
            self.frame(ident, 0x81)
            if self.world.fault == 'stop_failure' and ident == 1:
                raise RuntimeError('first STOP failed')
            if ident in self.motion:
                self.motion[ident]['stopped'] = True
                self.motion[ident]['cycles'] = 0
                row['speed_dps'] = 0
        elif action in (p.BRAKE_APPLY, p.BRAKE_RELEASE):
            if confirmation != 1:
                raise AssertionError('missing brake confirmation')
            self.read(ident, False)
            value = 0 if action == p.BRAKE_APPLY else 1
            self.frame(ident, 0x8C, value)
            if self.world.fault == 'brake_write_failure' or (self.world.fault == 'apply_failure' and action == p.BRAKE_APPLY):
                raise RuntimeError('injected brake ACK timeout')
            row['brake'] = p.APPLIED if value == 0 else p.RELEASED
            self.frame(ident, 0x8C, 0x10)
            self.world.clock.tick()
            row['samples']['0x8C'] = self.sample(ident, 0x8C)
            self.world.physical[ident]['brake'] = row['brake']
        elif action in (p.JOG, p.RETURN_ORIGIN):
            if action == p.RETURN_ORIGIN:
                self.read(ident, False)
                delta = row['origin_raw']-row['multi_angle_raw']
            self.read(ident, False)
            if self.world.fault == 'internal_drift' and self.jog_number[ident] == 0:
                row['multi_angle_raw'] += 1
            target = row['multi_angle_raw']+delta
            self.frame(ident, 0xA4, speed=speed, target=target)
            self.jog_number[ident] += 1
            if action == p.JOG and delta == 18000:
                self.long_jog_number[ident] += 1
            self.motion[ident] = dict(start=row['multi_angle_raw'], target=target, stopped=False,
                                     cycles=0, j6=(action == p.JOG and delta == 18000 and self.long_jog_number[ident] == 2))
            row.update(motion_active=True, motion_target_raw=target,
                       cumulative_raw=row['cumulative_raw']+abs(delta),
                       session_cumulative_raw=row['session_cumulative_raw']+abs(delta))
        else:
            raise AssertionError('unexpected action')
        self.last_action = dict(node_id=ident, action=action, error=0, sent=True,
                                requested_delta_raw=delta, speed_dps=speed,
                                observation_confirmed=self.world.fault != 'ack_unconfirmed',
                                target_raw=row['motion_target_raw'])

    def close(self):
        self.world.log.append(('close', self.readonly))
        self.reset()
        if not self.readonly:
            for ident in (1,3):
                self.frame(ident, 0x81)
            for ident in (1,3):
                self.read(ident, False)
                self.read(ident, False)
        self.closed = True
        self.exit = dict(result=0, bus_close_error=0, readonly_zero_control_writes=self.readonly,
            nodes=[] if self.readonly else [dict(node_id=i, physical_stop_observed=True,
            brake_restored=True, position_restored=True, motor_state_restored=True,
            brake_write_needed=False) for i in (1,3)])
        result = self.snapshot()
        if self.world.fault == 'bad_close' and not self.readonly:
            result['exit']['nodes'][0]['brake_restored'] = False
        self.world.log.append(('destroy', self.readonly))
        return 0, result


class World:
    def __init__(self, fault=None, release_samples=None, initial_brakes=None):
        self.clock, self.fault = FakeClock(), fault
        self.start_mono_us = self.clock.monotonic_ns()//1000
        self.release_samples = release_samples
        self.release_reads = {1: 0, 3: 0}
        self.log, self.sessions = [], []
        self.physical = {1:dict(position=100000, brake=p.APPLIED), 3:dict(position=-200000, brake=p.APPLIED)}
        for ident, brake in (initial_brakes or {}).items():
            self.physical[ident]['brake'] = brake

    def factory(self, cfg, readonly):
        backend = FakeBackend(self, cfg, readonly)
        self.sessions.append(backend)
        return backend


class AcceptanceTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='physical-offline-')
        self.addCleanup(self.tmp.cleanup)
        self.handlers = {sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)}
        self.addCleanup(lambda: [signal.signal(sig, handler) for sig, handler in self.handlers.items()])
        self.config = json.loads((HERE/'offline-fixtures'/'base-config.json').read_text())
        self.output = io.StringIO()
        self.capture = contextlib.redirect_stdout(self.output)
        self.capture.__enter__()
        self.addCleanup(self.capture.__exit__, None, None, None)

    def run_case(self, fault=None, tables=None, release_samples=None, initial_brakes=None):
        world = World(fault, release_samples, initial_brakes)
        evidence_parent = Path(os.environ.get('PHYSICAL_OFFLINE_EVIDENCE', self.tmp.name))
        ev = p.Evidence(evidence_parent/self._testMethodName)
        self.addCleanup(ev.stream.close)
        runner = p.Runner(world.factory, self.config, ev, world.clock, tables)
        summary = runner.execute()
        ev.save('fake-summary.json',summary)
        ev.save('fake-call-trace.json',world.log)
        ev.sync()
        return summary, world, ev, runner

    def assert_stop_only(self, summary, world):
        self.assertFalse(summary['success'])
        self.assertTrue(summary['stop_only'])
        # Find the FIRST recorded failure, then assert the entire subsequent
        # command trace is exactly two STOP actions (snapshots are pure).
        stops = [i for i, row in enumerate(world.log) if row[0] == 'action' and row[3] == p.STOP]
        self.assertGreaterEqual(len(stops), 2)
        tail = [row for row in world.log[stops[-2]:] if row[0] != 'snapshot']
        self.assertEqual(tail, [('action',False,1,p.STOP,0,0,0),('action',False,3,p.STOP,0,0,0)])
        self.assertNotIn(('close',False), world.log)
        self.assertNotIn(('destroy',False), world.log)
        self.assertFalse(any(row[0]=='action' and row[2]==3 and row[3] != p.STOP for row in world.log))
        self.assertEqual(sum(row[0]=='create' for row in world.log), 2)

    def test_complete_two_nodes_order_midway_stop_and_exact_restoration(self):
        summary, world, ev, runner = self.run_case()
        self.assertTrue(summary['success'], summary.get('failure'))
        actions = [row[2:] for row in world.log if row[0]=='action']
        expected = []
        for ident in (1,3):
            expected += [(ident,p.BRAKE_RELEASE,0,0,1),(ident,p.JOG,3600,3600,0),
                         (ident,p.RETURN_ORIGIN,-3600,3600,0),(ident,p.JOG,18000,3600,0),
                         (ident,p.JOG,-17900,3600,0),(ident,p.JOG,18000,3600,0),
                         (ident,p.STOP,0,0,0),(ident,p.RETURN_ORIGIN,-10100,3600,0),
                         (ident,p.STOP,0,0,0),(ident,p.BRAKE_APPLY,0,0,1)]
        self.assertEqual(actions, expected)
        self.assertEqual([row for row in world.log if row[0] in ('create','close','destroy')],
                         [('create',True),('close',True),('destroy',True),
                          ('create',False),('close',False),('destroy',False)])
        self.assertEqual(world.physical, {1:dict(position=100000,brake=p.APPLIED),3:dict(position=-200000,brake=p.APPLIED)})
        self.assertEqual(summary['cumulative_raw'], dict(per_node={1:71200,3:71200},total=142400))
        j6 = [row for row in summary['checks'] if row['check']=='J6']
        self.assertEqual(len(j6), 2)
        for row in j6:
            self.assertEqual(row['stop']['progress_raw'], 10000)
            self.assertLess(row['final_raw'],row['target_raw'])
            self.assertLess(row['stop']['request_before']['monotonic_ns'], row['stop']['request_after']['monotonic_ns'])
        cfg = json.loads((ev.root/'control-config.json').read_text())
        self.assertEqual(cfg['log_dir'],str(ev.root/'session-control'))
        for row in cfg['nodes']:
            self.assertEqual((row['jog_speed_dps'],row['jog_max_raw'],row['cumulative_max_raw']),(18000,18000,100000))
            self.assertTrue(row['field_verified']['brake_ack_contract_verified'])
        self.assertEqual(runner.config, self.config)
        self.assertIn('unknown',summary['mechanical']['acoustic'])
        # Each node has fresh preflight immediately before brake release/apply.
        for i, row in enumerate(world.log):
            if row[0]=='action' and row[3] in (p.BRAKE_APPLY,p.BRAKE_RELEASE):
                previous = [item for item in world.log[:i] if item[0] != 'snapshot'][-1]
                self.assertEqual(previous[:3], ('refresh',False,row[2]))

    def release_report(self, summary):
        report = summary['release_settle'][0]
        self.assertEqual(report['node_id'], 1)
        self.assertEqual(report['deadline_mono_ns']-report['begin_mono_ns'], 1000000000)
        self.assertEqual(report['speed_limit_dps'], 50)
        self.assertEqual(report['drift_limit_raw'], 100)
        return report

    def assert_no_A4(self, world):
        self.assertFalse(any(row[0] == 'action' and row[3] in (p.JOG, p.RETURN_ORIGIN)
                             for row in world.log))
        self.assertFalse(any(bytes.fromhex(frame['hex'])[0] == 0xA4
                             for session in world.sessions for frame in session.audit))

    def test_release_11dps_plus4_then_two_zero_samples_proceeds(self):
        summary, world, ev, _ = self.run_case(release_samples=[
            dict(speed=11, offset=4), dict(speed=0, offset=4), dict(speed=0, offset=4)])
        self.assertTrue(summary['success'], summary['failure'])
        report = self.release_report(summary)
        self.assertTrue(report['passed'])
        self.assertFalse(report['timeout'])
        self.assertEqual([row['speed_dps'] for row in report['samples']], [11, 0])
        self.assertEqual([row['origin_delta_raw'] for row in report['samples']], [4, 4])
        self.assertGreaterEqual(report['stable_pair_interval_ns'], 50000000)
        self.assertGreaterEqual(report['elapsed_ns'], 50000000)
        observations = [event for event in ev.events if event['label'] == 'release settle node1']
        self.assertEqual(len(observations), 2)
        first_jog = next(event for event in ev.events if event['label'] == 'J2 A4')
        self.assertLess(ev.events.index(observations[-1]), ev.events.index(first_jog))
        self.assertTrue(all(seconds == .05 for seconds in world.clock.sleeps))

    def test_release_small_positive_negative_transients_keep_observing(self):
        summary, _, _, _ = self.run_case(release_samples=[
            dict(speed=11, offset=4), dict(speed=-13, offset=-3),
            dict(speed=1, offset=2), dict(speed=0, offset=2), dict(speed=0, offset=2)])
        self.assertTrue(summary['success'], summary['failure'])
        self.assertEqual([row['speed_dps'] for row in self.release_report(summary)['samples']],
                         [11, -13])

    def test_release_persistent11_two_fresh_samples_pass_tolerance(self):
        summary, world, _, _ = self.run_case(release_samples=[dict(speed=11, offset=4)])
        self.assertTrue(summary['success'], summary['failure'])
        report = self.release_report(summary)
        self.assertTrue(report['passed'])
        self.assertFalse(report['timeout'])
        self.assertEqual([row['speed_dps'] for row in report['samples']], [11, 11])
        self.assertGreaterEqual(report['stable_pair_interval_ns'], 50000000)
        self.assertTrue(any(row[0]=='action' and row[3]==p.JOG for row in world.log))

    def test_release_exact50_and_negative50_can_settle(self):
        summary, _, _, _ = self.run_case(release_samples=[
            dict(speed=50, offset=4), dict(speed=-50, offset=4),
            dict(speed=0, offset=4), dict(speed=0, offset=4)])
        self.assertTrue(summary['success'], summary['failure'])
        self.assertEqual([row['speed_dps'] for row in self.release_report(summary)['samples']],
                         [50, -50, 0, 0])

    def test_release51_immediately_STOP_only_without_A4(self):
        summary, world, _, _ = self.run_case(release_samples=[dict(speed=51, offset=4)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('speed exceeds50dps', summary['failure'])
        self.assertEqual(len(self.release_report(summary)['samples']), 1)
        self.assertEqual(world.clock.sleeps, [])

    def test_release_negative51_immediately_STOP_only_without_A4(self):
        summary, world, _, _ = self.run_case(release_samples=[dict(speed=-51, offset=4)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('speed exceeds50dps', summary['failure'])
        self.assertEqual(len(self.release_report(summary)['samples']), 1)
        self.assertEqual(world.clock.sleeps, [])

    def test_release_origin_drift100_boundary_can_settle(self):
        summary, _, _, _ = self.run_case(release_samples=[
            dict(speed=11, offset=100), dict(speed=0, offset=100), dict(speed=0, offset=100)])
        self.assertTrue(summary['success'], summary['failure'])
        self.assertTrue(self.release_report(summary)['passed'])

    def test_release_negative100_and_pair_drift100_boundary_can_settle(self):
        summary, _, _, _ = self.run_case(release_samples=[
            dict(speed=0, offset=-100), dict(speed=0, offset=0)])
        self.assertTrue(summary['success'], summary['failure'])
        report = self.release_report(summary)
        self.assertEqual([row['origin_delta_raw'] for row in report['samples']], [-100, 0])
        self.assertTrue(report['passed'])

    def test_release101_immediately_STOP_only_without_A4(self):
        summary, world, _, _ = self.run_case(release_samples=[dict(speed=0, offset=101)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('drift exceeds100raw', summary['failure'])
        self.assertEqual(len(self.release_report(summary)['samples']), 1)
        self.assertEqual(world.clock.sleeps, [])

    def test_release_negative101_immediately_STOP_only_without_A4(self):
        summary, world, _, _ = self.run_case(release_samples=[dict(speed=0, offset=-101)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('drift exceeds100raw', summary['failure'])
        self.assertEqual(len(self.release_report(summary)['samples']), 1)
        self.assertEqual(world.clock.sleeps, [])

    def test_release_two_zeros_more_than100_apart_need_another_pair(self):
        summary, _, _, _ = self.run_case(release_samples=[
            dict(speed=0, offset=-100), dict(speed=0, offset=100), dict(speed=0, offset=100)])
        self.assertTrue(summary['success'], summary['failure'])
        self.assertEqual(len(self.release_report(summary)['samples']), 3)

    def test_release_zero_pair_must_be_adjacent(self):
        summary, _, _, _ = self.run_case(release_samples=[
            dict(speed=0, offset=0), dict(speed=21, offset=4),
            dict(speed=0, offset=4), dict(speed=0, offset=4)])
        self.assertTrue(summary['success'], summary['failure'])
        self.assertEqual(len(self.release_report(summary)['samples']), 4)

    def test_release_zero_pair_uses_fresh_speed_sample_interval(self):
        summary, _, _, _ = self.run_case(release_samples=[
            dict(speed=0, offset=0), dict(speed=0, offset=0, speed_age_ms=50),
            dict(speed=0, offset=0, speed_age_ms=50)])
        self.assertTrue(summary['success'], summary['failure'])
        report = self.release_report(summary)
        self.assertEqual(len(report['samples']), 3)
        first, second, third = report['samples']
        self.assertLess((second['speed_received_mono_us']-first['speed_received_mono_us'])*1000,
                        50000000)
        self.assertGreaterEqual((third['speed_received_mono_us']-second['speed_received_mono_us'])*1000,
                                50000000)

    def test_release_late_second_zero_cannot_pass(self):
        summary, world, _, _ = self.run_case(release_samples=[
            dict(speed=0, offset=0), dict(speed=0, offset=0, delay_ms=1000)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('release settle timeout', summary['failure'])
        report = self.release_report(summary)
        self.assertEqual([row['speed_dps'] for row in report['samples']], [0, 0])
        self.assertFalse(report['passed'])
        self.assertTrue(report['timeout'])
        self.assertGreater(report['samples'][-1]['observed_mono_ns'], report['deadline_mono_ns'])

    def test_release_sleep_deadline_prevents_another_refresh(self):
        original_sleep = FakeClock.sleep
        def oversleep(clock, seconds):
            original_sleep(clock, 1.001)
        with mock.patch.object(FakeClock, 'sleep', oversleep):
            summary, world, _, _ = self.run_case(release_samples=[dict(speed=0, offset=0)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        report = self.release_report(summary)
        self.assertTrue(report['timeout'])
        self.assertFalse(report['passed'])
        self.assertEqual(len(report['samples']), 1)
        self.assertEqual(world.release_reads[1], 1)

    def test_release_error_state_immediate_STOP_only(self):
        summary, world, _, _ = self.run_case(release_samples=[
            dict(speed=11, offset=4, fields=dict(error_state=1))])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('node fault/isolation', summary['failure'])
        self.assertEqual(world.clock.sleeps, [])

    def test_release_isolation_immediate_STOP_only(self):
        summary, world, _, _ = self.run_case(release_samples=[
            dict(speed=11, offset=4, fields=dict(isolated=True))])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('node fault/isolation', summary['failure'])
        self.assertEqual(world.clock.sleeps, [])

    def test_release_temperature80_immediate_STOP_only(self):
        summary, world, _, _ = self.run_case(release_samples=[
            dict(speed=11, offset=4, fields=dict(temperature_c=80))])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('temperature', summary['failure'])
        self.assertEqual(world.clock.sleeps, [])

    def test_release_Safety_timeout_immediate_STOP_only(self):
        summary, world, _, _ = self.run_case(release_samples=[dict(speed=11, offset=4, timeout=True)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('release Safety response timeout', summary['failure'])
        self.assertEqual(world.clock.sleeps, [])

    def test_release_brake_applied_immediate_STOP_only(self):
        summary, world, _, _ = self.run_case(release_samples=[
            dict(speed=11, offset=4, fields=dict(brake=p.APPLIED))])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('brake mismatch', summary['failure'])
        self.assertEqual(world.clock.sleeps, [])

    def test_release_stale_speed_sample_immediate_STOP_only(self):
        summary, world, _, _ = self.run_case(release_samples=[dict(speed=11, offset=4, stale=True)])
        self.assert_stop_only(summary, world)
        self.assert_no_A4(world)
        self.assertIn('sample not fresh', summary['failure'])
        self.assertEqual(world.clock.sleeps, [])

    def test_j6_first_fresh_at_target_unverified_continues_both_nodes(self):
        summary, world, ev, _ = self.run_case('j6_late')
        self.assertFalse(summary['success'])
        self.assertTrue(summary['electrical_success'])
        self.assertFalse(summary['j6_stop_performance_verified'])
        self.assertEqual(summary['status'], 'electrical_pass_j6_unverified')
        self.assertIsNone(summary['failure'])
        self.assertFalse(summary['stop_only'])
        self.assertEqual({row['node_id'] for row in summary['unverified']}, {1,3})
        self.assertTrue(all('未捕获途中' in row['reason'] for row in summary['unverified']))
        self.assertTrue(all(not row['passed'] and row['status']=='unverified'
                            for row in summary['checks'] if row['check']=='J6'))
        self.assertEqual(len([row for row in world.log if row[0]=='action' and
                              row[3]==p.JOG and row[4:6]==(18000,3600)]), 4)
        self.assertEqual(len([row for row in world.log if row[0]=='action' and row[3]==p.BRAKE_APPLY]), 2)
        self.assertIn(('close',False),world.log)
        self.assertEqual(set(summary['nodes']), {'1','3'})
        self.assertEqual(world.physical[1]['position'],100000)
        self.assertEqual(world.physical[3]['position'],-200000)
        self.assertTrue(any(event['label']=='J7 Full includes9A node3' for event in ev.events))

    def test_j6_first_fresh20_past_target_unverified_continues(self):
        summary, world, _, _ = self.run_case('j6_past')
        self.assertFalse(summary['success'])
        self.assertTrue(summary['electrical_success'])
        self.assertEqual(len(summary['unverified']),2)
        self.assertTrue(all(row['stop']['observed_raw']==row['stop']['target_raw']+20
                            for row in summary['unverified']))
        self.assertIn(('close',False),world.log)
        self.assertEqual(set(summary['nodes']),{'1','3'})

    def test_j6_midway_captured_coasts_to_target_unverified_continues(self):
        summary, world, ev, _ = self.run_case('j6_coast_to_target')
        self.assertFalse(summary['success'])
        self.assertTrue(summary['electrical_success'])
        self.assertFalse(summary['j6_stop_performance_verified'])
        self.assertEqual(summary['status'],'electrical_pass_j6_unverified')
        self.assertIsNone(summary['failure'])
        self.assertFalse(summary['stop_only'])
        self.assertEqual({row['node_id'] for row in summary['unverified']},{1,3})
        for row in summary['unverified']:
            self.assertTrue(row['stop']['intermediate_captured'])
            self.assertEqual(row['stop']['progress_raw'],10000)
            self.assertLess(row['stop']['observed_raw'],row['target_raw'])
            self.assertEqual(row['final_raw'],row['target_raw'])
            self.assertIn('停止后未停在目标前',row['reason'])
        j6=[row for row in summary['checks'] if row['check']=='J6']
        self.assertEqual(len(j6),2)
        self.assertTrue(all(not row['passed'] and row['status']=='unverified' for row in j6))
        self.assertEqual(set(summary['nodes']),{'1','3'})
        self.assertEqual(len([row for row in world.log if row[0]=='action' and row[3]==p.BRAKE_APPLY]),2)
        self.assertTrue(any(event['label']=='J7 Full includes9A node3' for event in ev.events))
        self.assertIn(('close',False),world.log)
        self.assertEqual(world.physical,{1:dict(position=100000,brake=p.APPLIED),
                                        3:dict(position=-200000,brake=p.APPLIED)})

    def test_single_refresh_timeout_stops_both_no_close_no_second_node(self):
        summary, world, ev, _ = self.run_case('refresh_failure')
        self.assert_stop_only(summary,world)
        failed = [e for e in ev.events if e['error']]
        self.assertEqual(len(failed),1)
        self.assertEqual(failed[0]['method'],'refresh')
        self.assertEqual([e['method'] for e in ev.events[ev.events.index(failed[0])+1:]],['action','action'])

    def test_brake_ack_not_confirmed_stop_only(self):
        summary, world, _, _ = self.run_case('ack_unconfirmed')
        self.assertIn('ACK/independent',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_brake_write_failure_no_restore(self):
        summary, world, _, _ = self.run_case('brake_write_failure')
        self.assertIn('brake ACK timeout',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_release_drift_stop_only(self):
        summary, world, _, _ = self.run_case('drift')
        self.assertIn('drift',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_temperature80_stop_only(self):
        summary, world, _, _ = self.run_case('overtemperature')
        self.assertIn('temperature',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_temperature_jump11_stop_only(self):
        summary, world, _, _ = self.run_case('temperature_jump')
        self.assertIn('temperature',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_3938_transient_is_recorded_without_python_ratio_abort(self):
        summary, world, _, _ = self.run_case('overspeed')
        self.assertTrue(summary['success'], summary['failure'])
        samples=[row for row in summary['fresh_trend'] if row['sample']=='0x9C']
        self.assertTrue(any(row['value']==3938 for row in samples))
        self.assertIn(('close',False),world.log)

    def test_true_cpp_fault_STOP_only_without_followup_IO_or_Close(self):
        summary, world, ev, _ = self.run_case('cpp_fault')
        self.assertIn('node fault/isolation',summary['failure'])
        self.assert_stop_only(summary,world)
        failed=next(index for index,event in enumerate(ev.events)
                    if event.get('after') and p.node(event['after'],1)['isolated'])
        self.assertEqual([event['label'] for event in ev.events[failed+1:]],
                         ['FAILURE STOP node1','FAILURE STOP node3'])


    def test_stale_sample_stop_only(self):
        summary, world, _, _ = self.run_case('stale_sample')
        self.assertIn('fresh',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_signal_stop_only(self):
        summary, world, _, _ = self.run_case('signal')
        self.assertIn('signal',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_external_deadline_stop_only(self):
        summary, world, _, _ = self.run_case('deadline')
        self.assertIn('5s deadline',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_single_limit_rejected_before_A4(self):
        summary, world, _, _ = self.run_case(tables={**p.DEFAULT_TABLES,'J2':(18001,3600)})
        self.assertIn('single motion budget',summary['failure'])
        self.assert_stop_only(summary,world)
        self.assertFalse(any(row[0]=='action' and row[3]==p.JOG for row in world.log))

    def test_speed_limit_rejected_before_A4(self):
        summary, world, _, _ = self.run_case(tables={**p.DEFAULT_TABLES,'J2':(3600,18001)})
        self.assertIn('speed budget',summary['failure'])
        self.assert_stop_only(summary,world)
        self.assertFalse(any(row[0]=='action' and row[3]==p.JOG for row in world.log))

    def prepared_return(self, delta):
        world = World()
        ev = p.Evidence(Path(self.tmp.name)/'return-evidence')
        self.addCleanup(ev.stream.close)
        runner = p.Runner(world.factory,self.config,ev,world.clock)
        runner.mode = 'control'
        runner.backend = world.factory(self.config, False)
        row = runner.backend.rows[1]
        runner.initial[1] = dict(multi_angle_raw=100000)
        row.update(brake=p.RELEASED, origin_raw=100000, multi_angle_raw=100000-delta)
        return runner, world

    def test_cumulative_node_budget_before_A4(self):
        runner,world = self.prepared_return(3600)
        runner.budgets[1]=99999
        with self.assertRaisesRegex(p.AcceptanceError,'cumulative'):
            runner.return_origin(1,'test return')
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_total_budget_before_A4(self):
        runner,world = self.prepared_return(3600)
        runner.total_raw=199999
        with self.assertRaisesRegex(p.AcceptanceError,'cumulative'):
            runner.return_origin(1,'test return')
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_cpp_node_budget_before_A4(self):
        runner,world = self.prepared_return(3600)
        runner.backend.rows[1]['cumulative_raw']=100000
        with self.assertRaisesRegex(p.AcceptanceError,'C\+\+'):
            runner.return_origin(1,'test return')
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_two_segment_return_max_first_second_under3600(self):
        runner,world = self.prepared_return(20000)
        row = runner.return_origin(1,'bounded return')
        actions=[item[2:] for item in world.log if item[0]=='action']
        self.assertEqual(actions,[(1,p.JOG,17900,3600,0),(1,p.RETURN_ORIGIN,2100,3600,0)])
        self.assertEqual(row['multi_angle_raw'],100000)

    def test_return18000_uses_planned17900_margin_no_extra_within100(self):
        runner,world = self.prepared_return(18000)
        runner.return_origin(1,'bounded return')
        self.assertEqual([row[3] for row in world.log if row[0]=='action'],[p.JOG])

    def test_return_tolerance100_has_no_extra_movement(self):
        runner,world = self.prepared_return(100)
        runner.return_origin(1,'bounded return')
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_return_outside36000_envelope_rejected_no_move(self):
        runner,world = self.prepared_return(36001)
        with self.assertRaisesRegex(p.AcceptanceError,'temporary soft envelope'):
            runner.return_origin(1,'bounded return')
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_initial_error_whole_round_zero_writes_no_control_session(self):
        summary,world,_,_=self.run_case('initial_fault')
        self.assertFalse(summary['success'])
        self.assertEqual(len(world.sessions),1)
        self.assertFalse(any(row[0]=='action' for row in world.log))
        self.assertIn(('close',True),world.log)

    def test_initial_nonzero_speed_whole_round_zero_writes(self):
        summary,world,_,_=self.run_case('initial_moving')
        self.assertFalse(summary['success'])
        self.assertEqual(len(world.sessions),1)
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_disabled_skip_readonly_end_no88_no_control_session(self):
        summary,world,_,_=self.run_case('disabled')
        self.assertFalse(summary['success'])
        self.assertEqual(summary['skipped'][0]['node_id'],3)
        self.assertEqual(len(world.sessions),1)
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_emergency_stop_even_when_pure_snapshot_fails(self):
        runner,world=self.prepared_return(0)
        backend=runner.backend
        backend.snapshot=lambda: (_ for _ in ()).throw(RuntimeError('snapshot unavailable'))
        runner.stop_only('external failure')
        self.assertEqual([row[2:4] for row in world.log if row[0]=='action'],[(1,p.STOP),(3,p.STOP)])
        self.assertNotIn(('close',False),world.log)


    def test_second_return_segment_exact3600(self):
        runner,world = self.prepared_return(21500)
        row=runner.return_origin(1,'bounded return')
        self.assertEqual([item[2:] for item in world.log if item[0]=='action'],
                         [(1,p.JOG,17900,3600,0),(1,p.RETURN_ORIGIN,3600,3600,0)])
        self.assertEqual(row['multi_angle_raw'],100000)

    def test_second_return_segment3601_now_within_single_budget(self):
        runner,world = self.prepared_return(21500)
        world.fault='return_remaining3601'
        row=runner.return_origin(1,'bounded return')
        self.assertEqual([item[2:] for item in world.log if item[0]=='action'],
                         [(1,p.JOG,17900,3600,0),(1,p.RETURN_ORIGIN,3601,3600,0)])
        self.assertEqual(row['multi_angle_raw'],100000)

    def test_negative_two_segment_return(self):
        runner,world = self.prepared_return(-20000)
        runner.return_origin(1,'bounded return')
        self.assertEqual([item[2:] for item in world.log if item[0]=='action'],
                         [(1,p.JOG,-17900,3600,0),(1,p.RETURN_ORIGIN,-2100,3600,0)])

    def test_first_emergency_STOP_failure_still_attempts_second_node(self):
        summary,world,ev,_=self.run_case('stop_failure')
        self.assert_stop_only(summary,world)
        self.assertEqual(len(summary['stop_errors']),1)
        self.assertEqual([event['label'] for event in ev.events[-2:]],
                         ['FAILURE STOP node1','FAILURE STOP node3'])
        self.assertIsNotNone(ev.events[-2]['error'])
        self.assertIsNone(ev.events[-1]['error'])

    def test_sampling_requires_distinct_two_observations_and_cpp_inactive(self):
        summary,world,ev,_=self.run_case()
        self.assertTrue(summary['success'])
        monitors=[event for event in ev.events if event['label']=='J2 monitor node1']
        self.assertEqual(len(monitors),2)
        a,b=[p.node(event['after'],1) for event in monitors]
        self.assertTrue(a['motion_active'])
        self.assertFalse(b['motion_active'])
        self.assertGreater(b['samples']['0x92']['received_mono_us'],a['samples']['0x92']['received_mono_us'])
        self.assertGreater(b['samples']['0x9C']['received_mono_us'],a['samples']['0x9C']['received_mono_us'])
        self.assertEqual(a['multi_angle_raw'],b['multi_angle_raw'])


    def rx_text(self, event, omit_ack=False, ack_direction='RX'):
        samples = p.node(event['after'],event['args'][0])['samples']
        raw = [(sample['id'],sample['hex'],'RX') for key,sample in samples.items()
               if sample['valid'] and key != '0x8C']
        brake=samples['0x8C']
        if event['method']=='action':
            previous_raw='8C '+('00' if brake['hex'].startswith('8C 01') else '01')+' 00 00 00 00 00 00'
            raw.append((brake['id'],previous_raw,'RX'))
        if event['method']=='action' and not omit_ack:
            raw.append((brake['id'],brake['hex'],ack_direction))
        raw.append((brake['id'],brake['hex'],'RX'))
        rows=[]
        for index,(ident,payload,direction) in enumerate(raw):
            key='0x%02X' % int(payload.split()[0],16)
            ns=(event['begin']['realtime_ns']-event['begin']['monotonic_ns']+
                samples[key]['received_mono_us']*1000-1000)
            if event['method']=='action' and key=='0x8C':
                if payload != brake['hex']:
                    ns-=2000
                elif index != len(raw)-1:
                    ns-=1000
            rows.append('(%d.%09d) can1 %s - - %03X [8] %s' %
                        (ns//1000000000,ns%1000000000,direction,ident,payload))
        return '\n'.join(rows)

    def test_direction_capture_matches_six_distinct_readonly_samples(self):
        summary,world,ev,_=self.run_case()
        event=next(row for row in ev.events if row['label']=='initial Full node1')
        matched=p.capture_matches([event],self.rx_text(event))
        self.assertEqual({row['sample'] for row in matched},set(p.FULL))
        self.assertEqual(len({row['capture_line'] for row in matched}),6)

    def test_direction_capture_requires_separate_brake_ACK_and_read(self):
        _,_,ev,_=self.run_case()
        event=next(row for row in ev.events if row['label']=='release')
        matched=p.capture_matches([event],self.rx_text(event))
        self.assertEqual(sum(row.get('kind')=='brake ACK under serial response contract' for row in matched),1)
        with self.assertRaisesRegex(p.AcceptanceError,'exactly two target-state physical brake ACK/read'):
            p.capture_matches([event],self.rx_text(event,omit_ack=True))
        with self.assertRaisesRegex(p.AcceptanceError,'exactly two target-state physical brake ACK/read'):
            p.capture_matches([event],self.rx_text(event,ack_direction='TX'))

    def test_TX_echo_never_substitutes_physical_RX(self):
        _,_,ev,_=self.run_case()
        event=next(row for row in ev.events if row['label']=='initial Full node1')
        with self.assertRaisesRegex(p.AcceptanceError,'no time-bound physical RX'):
            p.capture_matches([event],self.rx_text(event).replace(' RX ',' TX '))


    def test_initial_refresh_timeout_zero_write_close_and_no_reopen(self):
        summary,world,ev,_=self.run_case('initial_timeout')
        self.assertFalse(summary['success'])
        self.assertEqual(len(world.sessions),1)
        self.assertEqual([row for row in world.log if row[0]=='refresh'],[('refresh',True,1,True)])
        self.assertFalse(any(row[0]=='action' for row in world.log))
        self.assertIn(('close',True),world.log)
        self.assertTrue(summary['readonly_failure_exit']['exit']['readonly_zero_control_writes'])

    def test_initial_unknown_without_other_fault_skips_whole_control(self):
        summary,world,_,_=self.run_case('initial_unknown')
        self.assertFalse(summary['success'])
        self.assertEqual(summary['skipped'][0]['node_id'],3)
        self.assertEqual(len(world.sessions),1)
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_B1_apply_failure_no_second_node_no_automatic_release(self):
        summary,world,_,_=self.run_case('apply_failure')
        self.assert_stop_only(summary,world)
        actions=[row[3] for row in world.log if row[0]=='action']
        self.assertEqual(actions.count(p.BRAKE_RELEASE),1)
        self.assertEqual(actions.count(p.BRAKE_APPLY),1)


    def test_cpp_internal_preflight_one_raw_drift_uses_native_start(self):
        summary,world,_,_=self.run_case('internal_drift')
        self.assertTrue(summary['success'],summary.get('failure'))
        j2=[row for row in summary['checks'] if row['check']=='J2']
        self.assertEqual(len(j2),2)
        self.assertTrue(all(row['start_raw']==row['preflight_start_raw']+1 for row in j2))

    def test_emergency_STOPs_precede_any_snapshot_clock_or_evidence(self):
        runner,world=self.prepared_return(0)
        runner.active_node=3
        trace=[]
        original=runner.backend.action
        def action(*args):
            trace.append(('STOP',args[0]))
            return original(*args)
        runner.backend.action=action
        runner.backend.snapshot=lambda: trace.append(('snapshot',)) or (_ for _ in ()).throw(OSError('snapshot failure'))
        runner.stamp=lambda: trace.append(('clock',)) or (_ for _ in ()).throw(OSError('clock failure'))
        runner.ev.event=lambda row: trace.append(('evidence',)) or (_ for _ in ()).throw(OSError('disk failure'))
        with mock.patch('builtins.print',side_effect=BrokenPipeError('stdout closed')):
            runner.stop_only('injected external failure')
        stops=[row for row in trace if row[0]=='STOP']
        self.assertEqual(stops,[('STOP',3),('STOP',1)])
        first=trace.index(('STOP',3))
        self.assertEqual(trace[first:first+2],[('STOP',3),('STOP',1)])
        self.assertFalse(any(row[0] in ('close','destroy') for row in world.log))

    def test_outer_exit_reached_even_when_cleanup_save_sync_and_stdout_fail(self):
        runner,world=self.prepared_return(0)
        exits=[]
        def failing_real(holder):
            holder['runner']=runner
            holder['evidence']=runner.ev
            runner.ev.save=lambda *args: (_ for _ in ()).throw(OSError('save failed'))
            runner.ev.sync=lambda: (_ for _ in ()).throw(OSError('fsync failed'))
            raise OSError('out.close failed')
        fake_pins=dict(SOURCE_SHA='a'*40, LIB_SHA='b'*64, MANIFEST_SHA='c'*64,
                       CONFIG_SHA='d'*64, INSTALL=Path('/data/km3/hwtools/ts5009-bench-'+'a'*12))
        with mock.patch.multiple(p,**fake_pins), mock.patch.object(p,'_execute_real',failing_real), mock.patch.object(p.sys.stdout,'flush',side_effect=BrokenPipeError('flush failed')):
            result=p.main(['--source-sha',p.SOURCE_SHA,'--execute-real'],exit_fn=exits.append)
        self.assertEqual(result,1)
        self.assertEqual(exits,[1])
        self.assertEqual([row[2:4] for row in world.log if row[0]=='action'],[(1,p.STOP),(3,p.STOP)])
        self.assertFalse(any(row[0] in ('close','destroy') for row in world.log))

    def test_capture_guard_dead_before_release_forbids_motion_and_STOPs_only(self):
        world=World()
        ev=p.Evidence(Path(self.tmp.name)/'capture-failure')
        self.addCleanup(ev.stream.close)
        class Guard:
            def before(self):
                if len(world.sessions)==2 and world.sessions[-1].rows[1]['origin_raw'] is not None:
                    raise p.AcceptanceError('capture exited before ordinary ABI call')
            def after(self,event):
                self.before()
        runner=p.Runner(world.factory,self.config,ev,world.clock,capture_guard=Guard())
        summary=runner.execute()
        self.assert_stop_only(summary,world)
        self.assertFalse(any(row[0]=='action' and row[3] in (p.JOG,p.RETURN_ORIGIN) for row in world.log))

    def test_capture_guard_dead_after_release_STOPS_before_any_jog(self):
        world=World()
        ev=p.Evidence(Path(self.tmp.name)/'capture-failure')
        self.addCleanup(ev.stream.close)
        class Guard:
            def before(self):
                pass
            def after(self,event):
                if event['method']=='action' and event['args'][1]==p.BRAKE_RELEASE:
                    raise p.AcceptanceError('capture exited after release')
        runner=p.Runner(world.factory,self.config,ev,world.clock,capture_guard=Guard())
        summary=runner.execute()
        self.assert_stop_only(summary,world)
        self.assertFalse(any(row[0]=='action' and row[3] in (p.JOG,p.RETURN_ORIGIN) for row in world.log))

    def test_extra_brake_RX_rejected_not_pick_last_two(self):
        _,_,ev,_=self.run_case()
        event=next(row for row in ev.events if row['label']=='release')
        text=self.rx_text(event)
        extra=text.splitlines()[-1]
        with self.assertRaisesRegex(p.AcceptanceError,'exactly two'):
            p.capture_matches([event],text+'\n'+extra)

    def test_brake_sample_timestamp_not_bound_rejects_capture(self):
        _,_,ev,_=self.run_case()
        event=copy.deepcopy(next(row for row in ev.events if row['label']=='release'))
        text=self.rx_text(event)
        p.node(event['after'],1)['samples']['0x8C']['received_mono_us']+=5000
        with self.assertRaisesRegex(p.AcceptanceError,'timestamp not bound'):
            p.capture_matches([event],text)


    def test_close_fresh_samples_bind_both_nodes_with_empty_args(self):
        _,_,ev,_=self.run_case()
        event=next(row for row in ev.events if row['label']=='normal Close/Destroy')
        self.assertEqual(event['args'],[])
        lines=[]
        for ident in (1,3):
            for code in p.SAFETY:
                sample=p.node(event['after'],ident)['samples'][code]
                ns=sample['received_mono_us']*1000+event['begin']['realtime_ns']-event['begin']['monotonic_ns']-1000
                lines.append('(%d.%09d) can1 RX - - %03X [8] %s' %
                    (ns//1000000000,ns%1000000000,sample['id'],sample['hex']))
        matches=p.capture_matches([event],'\n'.join(lines))
        self.assertEqual(len(matches),8)
        self.assertEqual({row['node_id'] for row in matches},{1,3})

    def test_incremental_brake_extra_or_missing_RX_STOPS_before_motion(self):
        for mode in ('missing','extra'):
            with self.subTest(mode=mode):
                world=World()
                ev=p.Evidence(Path(self.tmp.name)/('capture-'+mode))
                self.addCleanup(ev.stream.close)
                outer=self
                class Guard:
                    def before(self):
                        pass
                    def after(self,event):
                        if event['method']=='action' and event['args'][1]==p.BRAKE_RELEASE:
                            text=outer.rx_text(event,omit_ack=mode=='missing')
                            if mode=='extra':
                                text+='\n'+text.splitlines()[-1]
                            p.capture_matches([event],text)
                runner=p.Runner(world.factory,self.config,ev,world.clock,capture_guard=Guard())
                summary=runner.execute()
                self.assert_stop_only(summary,world)
                self.assertFalse(any(row[0]=='action' and row[3] in (p.JOG,p.RETURN_ORIGIN) for row in world.log))

    def test_forbidden_tx_audit_rejected(self):
        runner,world=self.prepared_return(0)
        backend=runner.backend
        backend.frame(1,0x88)
        with self.assertRaisesRegex(p.AcceptanceError,'forbidden TX'):
            p.audit(backend.snapshot(),{0x81:()})

    def test_stable11_through_all_phases_needs_no_zero_frame(self):
        summary, world, _, _ = self.run_case('stable11')
        self.assertTrue(summary['success'], summary['failure'])
        self.assertTrue(all(row['speed_dps']==11 for row in summary['initial'].values()))
        self.assertTrue(all(row['before_close']['speed_dps']==11 for row in summary['nodes'].values()))
        self.assertIn(('close',False),world.log)

    def test_movement_plus_minus20_speed_and100_raw_pair_can_finish(self):
        summary, _, ev, _ = self.run_case('tolerance_jitter')
        self.assertTrue(summary['success'], summary['failure'])
        monitors=[p.node(event['after'],1) for event in ev.events if event['label']=='J2 monitor node1']
        self.assertEqual([row['speed_dps'] for row in monitors],[-20,20])
        self.assertEqual(abs(monitors[1]['multi_angle_raw']-monitors[0]['multi_angle_raw']),100)

    def test_position_transient101_overshoot_inside_soft_envelope_continues(self):
        summary, _, _, _ = self.run_case('position_overshoot')
        self.assertTrue(summary['success'], summary['failure'])

    def test_position_outside_soft_envelope_STOP_only(self):
        summary, world, _, _ = self.run_case('position_outside_envelope')
        self.assertIn('temporary soft envelope',summary['failure'])
        self.assert_stop_only(summary,world)

    def test_initial_released_no_redundant_release_B1_both_directions_restore(self):
        summary, world, ev, _ = self.run_case(initial_brakes={1:p.RELEASED,3:p.RELEASED})
        self.assertTrue(summary['success'],summary['failure'])
        self.assertEqual(summary['initial_brakes'],{'1':p.RELEASED,'3':p.RELEASED})
        for ident in (1,3):
            brakes=[row[3] for row in world.log if row[0]=='action' and row[2]==ident and row[3] in (p.BRAKE_APPLY,p.BRAKE_RELEASE)]
            self.assertEqual(brakes,[p.BRAKE_APPLY,p.BRAKE_RELEASE])
            self.assertEqual(world.physical[ident]['brake'],p.RELEASED)
            self.assertEqual(summary['nodes'][str(ident)]['j1']['brake'],p.RELEASED)
        self.assertFalse(any(event['label']=='release' for event in ev.events))
        self.assertEqual(len(summary['release_settle']),4)

    def test_mixed_initial_brakes_restore_original_each(self):
        summary, world, _, _ = self.run_case(initial_brakes={3:p.RELEASED})
        self.assertTrue(summary['success'],summary['failure'])
        self.assertEqual(summary['initial_brakes'],{'1':p.APPLIED,'3':p.RELEASED})
        self.assertEqual(world.physical[1]['brake'],p.APPLIED)
        self.assertEqual(world.physical[3]['brake'],p.RELEASED)

    def test_readonly_to_control_four_raw_shift_uses_cpp_captured_origin(self):
        summary, world, _, _ = self.run_case('control_origin_shift',initial_brakes={1:p.RELEASED})
        self.assertTrue(summary['success'],summary['failure'])
        for ident in (1,3):
            origin=summary['control_origins'][str(ident)]
            self.assertEqual(origin['delta_raw'],4)
            self.assertEqual(world.physical[ident]['position'],origin['control_origin_raw'])
            self.assertEqual(summary['initial'][ident]['multi_angle_raw'],origin['readonly_initial_raw'])
            self.assertEqual(summary['nodes'][str(ident)]['j1']['multi_angle_raw'],origin['control_origin_raw'])

    def test_brake_apply_with_active_motion_even_at11_forbids_write(self):
        runner, world = self.prepared_return(0)
        runner.backend.rows[1]['motion_active']=True
        runner.backend.rows[1]['speed_dps']=11
        with self.assertRaisesRegex(p.AcceptanceError,'brake write forbidden'):
            runner.brake(1,p.BRAKE_APPLY,p.APPLIED,'forbidden moving apply')
        self.assertFalse(any(row[0]=='action' for row in world.log))

    def test_explicit_strict_zero_stationary_config_is_retained(self):
        for row in self.config['nodes']:
            row['stationary_speed_dps']=0
        summary, world, _, _ = self.run_case('stable11')
        self.assertFalse(summary['success'])
        self.assertIn('stationary tolerance',summary['failure'])
        self.assertEqual(len(world.sessions),1)
        self.assert_no_A4(world)

    def frozen_fake_package(self):
        root=Path(self.tmp.name)/'frozen-package'
        root.mkdir()
        source='a'*40
        files={'libkm3_ts5009_bench.so':b'offline fixture, never loaded',
               'ts5009_bench/abi.py':b'# offline fixture, never imported\n'}
        for name,data in files.items():
            path=root/name
            path.parent.mkdir(parents=True,exist_ok=True)
            path.write_bytes(data)
        manifest=dict(source_sha=source,architecture='aarch64',files=[
            dict(path=name,size=len(data),sha256=p.digest(root/name)) for name,data in files.items()])
        (root/'MANIFEST.json').write_text(json.dumps(manifest))
        (root/'SHA256SUMS').write_text(''.join(p.digest(root/name)+'  '+name+'\n'
                                              for name in (*files,'MANIFEST.json')))
        (root/'config.json').write_text(json.dumps(self.config))
        receipt=dict(source_sha=source,generated_config_sha256=p.digest(root/'config.json'))
        (root/'INSTALL-RECEIPT.json').write_text(json.dumps(receipt))
        (root/'INSTALL-SHA256SUMS').write_text(''.join(p.digest(root/name)+'  '+name+'\n'
                                      for name in ('config.json','INSTALL-RECEIPT.json')))
        pins=dict(SOURCE_SHA=source,LIB_SHA=p.digest(root/'libkm3_ts5009_bench.so'),
                  CONFIG_SHA=p.digest(root/'config.json'),MANIFEST_SHA=p.digest(root/'MANIFEST.json'))
        return root,pins

    def test_followon_J4_same18000_raw_at3600_speed_and_observed2747_overshoot(self):
        self.assertEqual(p.DEFAULT_TABLES['J4'],(18000,3600))
        summary, world, ev, _ = self.run_case('j4_observed_overshoot2747')
        self.assertTrue(summary['success'],summary['failure'])
        j4=[event for event in ev.events if event['label']=='J4 A4']
        self.assertEqual(len(j4),2)
        self.assertTrue(all(event['args'][2:4]==[18000,3600] for event in j4))
        first=next(event for event in ev.events if event['label']=='J4 monitor node1')
        observed=p.node(first['after'],1)
        self.assertEqual(observed['multi_angle_raw']-observed['motion_target_raw'],2747)
        self.assertEqual(observed['speed_dps'],4927)
        self.assertGreater(observed['multi_angle_raw'],summary['initial'][1]['multi_angle_raw']+20000)
        self.assertLess(observed['multi_angle_raw'],summary['initial'][1]['multi_angle_raw']+36000)
        cfg=json.loads((ev.root/'control-config.json').read_text())
        for row in cfg['nodes']:
            origin=summary['initial'][row['node_id']]['multi_angle_raw']
            self.assertEqual((row['soft_min_raw'],row['soft_max_raw']),(origin-36000,origin+36000))
        self.assertIn(('close',False),world.log)

    def test_return_positive36000_exact_boundary_three_settled_segments(self):
        runner,world=self.prepared_return(36000)
        row=runner.return_origin(1,'bounded return')
        actions=[item[2:] for item in world.log if item[0]=='action']
        self.assertEqual(actions,[(1,p.JOG,17900,3600,0),
                                 (1,p.JOG,17900,3600,0),(1,p.RETURN_ORIGIN,200,3600,0)])
        self.assertEqual(row['multi_angle_raw'],100000)
        self.assertEqual(runner.budgets[1],36000)
        self.assertTrue(all(abs(item[2])<=18000 for item in actions))
        monitors=[event for event in runner.ev.events if 'monitor node1' in event['label']]
        self.assertEqual(len(monitors),6)
        self.assertTrue(all(not p.node(event['after'],1)['motion_active']
                            for event in monitors[1::2]))
        self.assertEqual(runner.backend.last_action['target_raw'],100000)

    def test_return_negative36000_exact_boundary_three_segments(self):
        runner,world=self.prepared_return(-36000)
        row=runner.return_origin(1,'bounded return')
        self.assertEqual([item[2:] for item in world.log if item[0]=='action'],
                         [(1,p.JOG,-17900,3600,0),(1,p.JOG,-17900,3600,0),
                          (1,p.RETURN_ORIGIN,-200,3600,0)])
        self.assertEqual(row['multi_angle_raw'],100000)

    def test_return_whole_distance_exceeds_remaining_budget_rejected_before_move(self):
        runner,world=self.prepared_return(36000)
        runner.budgets[1]=64001
        with self.assertRaisesRegex(p.AcceptanceError,'planned return cumulative'):
            runner.return_origin(1,'budgeted return')
        self.assertFalse(any(item[0]=='action' for item in world.log))

    def test_return_active_motion_with_small_feedback_forbids_recovery(self):
        runner,world=self.prepared_return(3600)
        runner.backend.rows[1].update(motion_active=True,speed_dps=11)
        with self.assertRaisesRegex(p.AcceptanceError,'drift/activity'):
            runner.return_origin(1,'active return')
        self.assertFalse(any(item[0]=='action' for item in world.log))

    def test_all_four_package_pins_are_hard_checked(self):
        root,pins=self.frozen_fake_package()
        with mock.patch.multiple(p,**pins):
            cfg,lib,adapter=p.package(root)
        self.assertEqual(cfg,self.config)
        self.assertEqual(lib.name,'libkm3_ts5009_bench.so')
        self.assertEqual(adapter.name,'abi.py')
        for key in pins:
            with self.subTest(pin=key), mock.patch.multiple(p,**{**pins,key:'0'*len(pins[key])}):
                with self.assertRaises(p.AcceptanceError):
                    p.package(root)

    def test_pending_pins_never_authorize_real_execution(self):
        with mock.patch.object(p,'SOURCE_SHA','PENDING_SOURCE_SHA'), mock.patch.object(p,'_execute_real') as real:
            with self.assertRaisesRegex(p.AcceptanceError,'explicit frozen'):
                p.main(['--source-sha',p.SOURCE_SHA,'--execute-real'])
            real.assert_not_called()

    def test_explicit_real_gate_before_any_OS_command(self):
        for argv in (['--source-sha',p.SOURCE_SHA],['--source-sha','0'*40,'--execute-real']):
            with self.assertRaisesRegex(p.AcceptanceError,'explicit frozen'):
                p.main(argv)


if __name__ == '__main__':
    unittest.main(verbosity=2)
