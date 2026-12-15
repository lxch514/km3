"""Deterministic owner regressions: actual received times, no freshness reset."""
from copy import deepcopy
from concurrent.futures import Future
import importlib.util
import os
import unittest
import threading
from types import SimpleNamespace
from unittest.mock import patch

from lift_bench.ts_owner import TsOwner

# Retained old source can run the same observable regression without changing
# the checkout or requiring an optional symbol absent from the old version.
if os.environ.get('TS_PEER_OLD_OWNER'):
    spec = importlib.util.spec_from_file_location(
        'lift_bench._peer_old_owner', os.environ['TS_PEER_OLD_OWNER'])
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    TsOwner = module.TsOwner


FIELDS = ('0x9A', '0x9C', '0x8C', '0x92')


class PeerBus:
    """One transaction advances one genuine simulated receive timestamp."""
    def __init__(self, ids):
        self.now = 1_000_000
        self.calls = []
        self.lost = set()
        self.after_active = None
        self.rows = {node: dict(node_id=node, motion_active=False, brake='刹住',
            automatic_brake_pending=False, automatic_brake_confirmed=True,
            isolated=False, last_error=0, abort_reason=0,
            samples={field: dict(valid=True, received_mono_us=self.now) for field in FIELDS})
            for node in ids}

    def receive(self, node, field):
        self.now += 100
        self.rows[node]['samples'][field] = dict(valid=True, received_mono_us=self.now)

    def refresh(self, node, full):
        self.calls.append(('safety', node, full))
        for field in FIELDS:
            self.receive(node, field)
        if self.after_active:
            self.after_active()

    def refresh_peer_sample(self, node, field):
        self.calls.append(('peer', node, field))
        if node in self.lost:
            self.rows[node].update(isolated=True, last_error=2004)
            for sample in self.rows[node]['samples'].values():
                sample['valid'] = False
            raise RuntimeError('peer reply timeout')
        self.receive(node, FIELDS[field])

    def snapshot(self):
        rows = deepcopy(list(self.rows.values()))
        for row in rows:
            for sample in row['samples'].values():
                sample['valid'] &= self.now - sample['received_mono_us'] <= 1_000_000
        return dict(nodes=rows, control_quarantined=False,
                    managed_group_mask=sum(1 << (row['node_id'] - 1) for row in rows
                                           if row.get('managed_group_member')))


class PeerFeedbackTests(unittest.TestCase):
    def setup_motion(self, ids=(1, 3, 4), moving=(1,)):
        bus = PeerBus(ids)
        owner = TsOwner(lambda: bus, {'nodes': [{'node_id': n} for n in ids]})
        owner.backend = bus
        owner.motion_reserved = True
        if len(moving) == 1:
            owner.active = moving[0]
        else:
            owner.batch = frozenset(moving)
        for node in moving:
            bus.rows[node].update(motion_active=True, brake='释放',
                automatic_brake_pending=True, automatic_brake_confirmed=False,
                managed_group_member=len(moving) > 1)
        owner._publish()
        return owner, bus

    def cycles(self, owner, bus, count=300):
        # 6 seconds exceed default 1s freshness and run without wall sleeps.
        with patch('lift_bench.ts_owner.time.monotonic', side_effect=lambda: bus.now / 1e6):
            for _ in range(count):
                bus.now += 20_000
                owner._refresh()

    def test_long_single_keeps_idle_ids_3_4_four_safety_readbacks_fresh(self):
        owner, bus = self.setup_motion()
        initial = bus.now
        self.cycles(owner, bus)
        snapshot, failed, _ = owner.published()
        self.assertFalse(failed)
        for row in snapshot['nodes']:
            for field in FIELDS:
                sample = row['samples'][field]
                self.assertTrue(sample['valid'],
                    'ID%d %s is stale during long ID1 motion; last actual RX=%d' %
                    (row['node_id'], field, sample['received_mono_us']))
                self.assertGreater(sample['received_mono_us'], initial)
                self.assertLessEqual(bus.now - sample['received_mono_us'], 1_000_000)
        peers = [call for call in bus.calls if call[0] == 'peer']
        self.assertLessEqual(len(peers), 300, 'at most one optional read per active cycle')
        self.assertEqual({(c[1], c[2]) for c in peers}, {(n, f) for n in (3, 4) for f in range(4)})
        self.assertTrue(all(call[1] == 1 and call[2] is False
                            for call in bus.calls if call[0] == 'safety'))
        self.assertEqual(owner.active, 1)

    def test_lost_peer_isolated_once_healthy_peer_and_active_continue(self):
        owner, bus = self.setup_motion()
        bus.lost.add(3)
        self.cycles(owner, bus)
        rows = {row['node_id']: row for row in owner.published()[0]['nodes']}
        self.assertTrue(rows[3]['isolated'])
        self.assertEqual(sum(c[0] == 'peer' and c[1] == 3 for c in bus.calls), 1)
        self.assertFalse(owner.failed)
        self.assertTrue(all(s['valid'] for s in rows[4]['samples'].values()))
        self.assertEqual(owner.active, 1)
        self.assertTrue(any('3' in event for event in owner.published()[2]))
        owner.stop_nodes.add(1)
        count = len(bus.calls)
        owner._refresh()
        self.assertEqual(len(bus.calls), count, 'pending STOP takes priority over any read')

    def test_peer_timeout_lock_rejects_new_and_already_queued_control_without_io(self):
        from lift_bench.ts_owner import SubmissionRefused
        owner, bus = self.setup_motion()
        owner.active = None
        owner.motion_reserved = False
        pending = owner.submit('action', (4,), 3, 0, 0, 1)
        queued = owner.queue.popleft()
        original = bus.snapshot
        bus.snapshot = lambda: dict(original(), peer_control_locked=True,
                                    peer_timeout_node_mask=1 << 2)
        owner._publish()
        owner._ordinary(queued)
        with self.assertRaises(SubmissionRefused):
            pending.result()
        with self.assertRaises(SubmissionRefused):
            owner.submit('action', (4,), 3, 0, 0, 1).result()
        self.assertEqual(bus.calls, [])

    def test_known_peer_device_fault_remains_observable_and_manual_clear_resumes_fresh_idle_reads(self):
        from ts5009_bench.abi import BenchError, CLEAR_FAULT
        owner, bus = self.setup_motion()
        native_peer = bus.refresh_peer_sample
        native_snapshot = bus.snapshot
        receipt = {}

        def peer(node, field):
            native_peer(node, field)
            if node == 3 and field == 0:
                bus.rows[3].update(device_fault=True, error_state=1, last_error=2003)
                bus.rows[3]['samples']['0x9A']['hex'] = '9A 14 60 09 7D 00 00 01'
                raise BenchError(2003, '已观察到设备故障位0x01，通信仍可信')

        def clear(node, action, delta, speed, confirmation):
            self.assertEqual((node, action, delta, speed, confirmation), (3, CLEAR_FAULT, 0, 0, 1))
            bus.calls.append(('manual_clear', node))
            bus.rows[node].update(device_fault=False, error_state=0, last_error=0)
            bus.receive(node, '0x9A')
            receipt.update(action_seq=1, node_id=node, action=action, error=0,
                           sent=True, readback_confirmed=True)

        bus.refresh_peer_sample = peer
        bus.action = clear
        bus.snapshot = lambda: dict(native_snapshot(), last_action=dict(receipt))
        self.cycles(owner, bus, 12)
        row = bus.rows[3]
        self.assertTrue(row['device_fault'])
        self.assertFalse(row['isolated'])
        self.assertEqual(row['error_state'], 1)
        fault_stamp = row['samples']['0x9A']['received_mono_us']
        self.assertEqual(sum(c[0] == 'peer' and c[1] == 3 for c in bus.calls), 1,
                         'known fault is not optionally retried during managed motion')
        self.assertFalse(any(c[0] == 'manual_clear' for c in bus.calls))
        bus.rows[1].update(motion_active=False, automatic_brake_pending=False,
                           automatic_brake_confirmed=True, brake='刹住')
        owner._observe_motion(owner._publish())
        self.assertIsNone(owner.active)
        bus.calls.clear()
        self.cycles(owner, bus, 1)
        self.assertIn(('safety', 3, True), bus.calls,
                      'known device fault must remain observable by idle Full; it is not a timeout quarantine')
        self.assertGreater(bus.rows[3]['samples']['0x9A']['received_mono_us'], fault_stamp)
        self.assertTrue(bus.rows[3]['device_fault'])
        self.assertFalse(any(c[0] == 'manual_clear' for c in bus.calls), 'polling never auto-clears fault')
        intent = owner.submit('action', (3,), CLEAR_FAULT, 0, 0, 1)
        owner._ordinary(owner.queue.popleft())
        intent.result()
        cleared_stamp = bus.rows[3]['samples']['0x9A']['received_mono_us']
        self.cycles(owner, bus, 60)
        observed = next(r for r in owner.published()[0]['nodes'] if r['node_id'] == 3)
        self.assertFalse(owner.failed)
        self.assertFalse(observed['device_fault'])
        self.assertEqual(sum(c[0] == 'manual_clear' for c in bus.calls), 1)
        for field in FIELDS:
            self.assertTrue(observed['samples'][field]['valid'])
            self.assertGreater(observed['samples'][field]['received_mono_us'], cleared_stamp)

    def test_missing_or_wrong_version_peer_extension_warns_without_fallback_or_tx(self):
        from ts5009_bench.abi import Backend, MaintenanceUnavailable
        from unittest.mock import Mock
        for version in (None, 0, 2):
            with self.subTest(version=version):
                adapter = Backend.__new__(Backend)
                sampler = Mock()
                marker = Mock(return_value=version)
                adapter.lib = (SimpleNamespace() if version is None else SimpleNamespace(
                    km3_ts5009_bench_peer_sample_abi_version=marker,
                    km3_ts5009_bench_refresh_peer_sample=sampler))
                adapter.fn = {}
                adapter.handle = object()
                with self.assertRaises(MaintenanceUnavailable):
                    adapter.refresh_peer_sample(3, 0)
                sampler.assert_not_called()
                self.assertEqual(adapter.fn, {})
                owner, bus = self.setup_motion()
                bus.refresh_peer_sample = adapter.refresh_peer_sample
                self.cycles(owner, bus, 4)
                self.assertTrue(owner.peer_extension_missing)
                self.assertFalse(owner.failed)
                self.assertTrue(any('扩展' in event for event in owner.published()[2]))
                self.assertTrue(all(c == ('safety', 1, False) for c in bus.calls),
                                'extension failure must not fall back to peer Full or any control IO')
                sampler.assert_not_called()

    def test_completed_motion_does_not_resume_full_reads_on_lost_peer(self):
        owner, bus = self.setup_motion()
        bus.lost.add(3)
        self.cycles(owner, bus, 10)
        self.assertTrue(bus.rows[3]['isolated'])
        bus.rows[1].update(motion_active=False, automatic_brake_pending=False,
                           automatic_brake_confirmed=True, brake='刹住')
        owner._observe_motion(owner._publish())
        self.assertIsNone(owner.active)
        bus.calls.clear()
        self.cycles(owner, bus, 3)
        self.assertFalse(owner.failed)
        self.assertEqual({c[1] for c in bus.calls if c[0] == 'safety'}, {1, 4})
        self.assertFalse(any(c[1] == 3 for c in bus.calls))

    def test_stop_arriving_after_active_read_cancels_optional_peer(self):
        owner, bus = self.setup_motion()
        queued = Future()
        owner.queue.append((queued, 'validate', (3,), (0, .2, 1), owner.generation))
        bus.after_active = lambda: owner.stop_nodes.add(1)
        owner._refresh()
        self.assertEqual(bus.calls, [('safety', 1, False)])
        self.assertFalse(queued.done(), 'pending STOP must be rechecked before ordinary queue drain')

    def test_stopping_rejected_quarantined_and_brake_pending_skip_peers(self):
        for state in ('stopping', 'failed', 'quarantined', 'brake_pending',
                      'close', 'batch_stopping'):
            with self.subTest(state=state):
                owner, bus = self.setup_motion()
                if state == 'stopping':
                    owner.active = None
                    owner.stopping.add(1)
                elif state == 'failed':
                    owner.failed = 'unknown control result'
                elif state == 'quarantined':
                    original = bus.snapshot
                    bus.snapshot = lambda: dict(original(), control_quarantined=True)
                    owner._publish()
                elif state == 'close':
                    owner.close_future = object()
                elif state == 'batch_stopping':
                    owner.batch_stopping = True
                else:
                    owner.brake_pending[3] = object()
                try:
                    owner._refresh()
                except RuntimeError:
                    pass
                self.assertFalse(any(call[0] == 'peer' for call in bus.calls))

    def test_long_motion_render_uses_actual_peer_samples_and_keeps_lost_peer_unknown(self):
        from lift_bench.unified_render import _ts_value, ts_status
        owner, bus = self.setup_motion()
        self.cycles(owner, bus)
        snapshot = owner.published()[0]
        app = SimpleNamespace(ts_config=owner.config, ts_snapshot=snapshot,
            ts_error='', view_clock=lambda: bus.now / 1e6,
            ts_brake_pending=lambda node: False)
        for row in snapshot['nodes']:
            row.update(output_position_mm=3.456, output_speed_mm_s=0,
                       motor_state_label='开启')
            self.assertEqual(_ts_value(app, row, '0x92', 'output_position_mm', 'mm'), '3.456mm')
            self.assertNotIn('过期', ts_status(app, row))
            self.assertNotIn('未知', ts_status(app, row))
        bus.lost.add(3)
        self.cycles(owner, bus, 10)
        rows = {row['node_id']: row for row in owner.published()[0]['nodes']}
        self.assertIn('隔离', ts_status(app, rows[3]))
        self.assertNotIn('过期', ts_status(app, rows[4]))

    def test_slow_safety_rejects_ordinary_promptly_without_starving_peers_or_stop(self):
        owner, bus = self.setup_motion()
        armed = threading.Event()
        counters = {'active_cycles': 0, 'peers': 0}
        pending = []
        stop_receipts = []
        original_peer = bus.refresh_peer_sample

        def active_latency():
            # Four serialized CAN replies take35ms each:140ms exceeds both
            # the historical20ms peer target and original100ms UI period.
            bus.now += 140_000
            if armed.is_set():
                counters['active_cycles'] += 1
                if counters['active_cycles'] == 1:
                    pending.append(owner.submit('validate', (3,), 0, .2, 1))
                    # Reproduce an item admitted just before motion reservation,
                    # still queued when this slow safety cycle becomes due.
                    already_queued = Future()
                    pending.append(already_queued)
                    with owner.cv:
                        owner.queue.append((already_queued, 'validate', (3,),
                                            (0, .2, 1), owner.generation))
                if counters['active_cycles'] >= 8:
                    owner.close()  # bounded failure instead of an infinite actor

        def sample(node, field):
            original_peer(node, field)
            if armed.is_set():
                counters['peers'] += 1
                if counters['peers'] == 2:
                    receipt = owner.stop((1,))
                    stop_receipts.append(receipt)
                    receipt.add_done_callback(lambda done: owner.close())

        def validate(*args):
            bus.calls.append(('validate', *args))

        def stop(node):
            bus.calls.append(('stop', node))
            bus.rows[node].update(motion_active=False, automatic_brake_pending=False,
                                  automatic_brake_confirmed=True, brake='刹住')

        bus.after_active = active_latency
        bus.refresh_peer_sample = sample
        bus.validate_linear_motion = validate
        bus.stop_linear = stop
        bus.close = lambda: (0, bus.snapshot())
        with patch('lift_bench.ts_owner.time.monotonic', side_effect=lambda: bus.now / 1e6):
            owner.start()
            try:
                owner.ready.result(timeout=2)
                bus.calls.clear()
                armed.set()
                with owner.cv:
                    bus.now += 200_000
                    owner.cv.notify()
                owner.thread.join(timeout=2)
                self.assertFalse(owner.thread.is_alive(), 'slow-cycle scheduler failed to finish bounded scenario')
            finally:
                owner.close().result(timeout=2)
        self.assertEqual(len(pending), 2)
        for future in pending:
            self.assertTrue(future.done())
            self.assertFalse(future.cancelled(), 'queued validate starved until safety-test shutdown')
            self.assertIsInstance(future.exception(), RuntimeError)
        self.assertFalse(any(c[0] == 'validate' for c in bus.calls))
        self.assertGreaterEqual(counters['peers'], 2, 'ordinary queue permanently suppressed peers')
        self.assertTrue(stop_receipts and stop_receipts[0].done())
        stop_index = next(i for i, c in enumerate(bus.calls) if c[0] == 'stop')
        self.assertFalse(any(c[0] in ('peer', 'safety') for c in bus.calls[stop_index+1:]),
                         'STOP completion/close must precede another optional read')
        self.assertLess(counters['active_cycles'], 8)
        self.scheduler_evidence = dict(
            modeled_safety_cycle_ms=140, original_refresh_ms=100,
            active_cycles=counters['active_cycles'], optional_peer_reads=counters['peers'],
            ordinary_futures=[dict(done=f.done(), cancelled=f.cancelled(),
                                   exception_type=type(f.exception()).__name__) for f in pending],
            calls=bus.calls, stop_receipt_done=stop_receipts[0].done())

    def test_partial_group_samples_only_nonmembers(self):
        owner, bus = self.setup_motion(ids=(1, 2, 3, 4), moving=(1, 2))
        self.cycles(owner, bus)
        peers = [call for call in bus.calls if call[0] == 'peer']
        self.assertEqual({call[1] for call in peers}, {3, 4})
        self.assertTrue(all(call[1] in (1, 2) for call in bus.calls if call[0] == 'safety'))
        for row in owner.published()[0]['nodes']:
            self.assertTrue(all(sample['valid'] for sample in row['samples'].values()))


if __name__ == '__main__':
    unittest.main()
