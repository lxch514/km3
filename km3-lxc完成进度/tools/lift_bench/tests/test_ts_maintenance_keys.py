"""Maintenance key admission and serial native receipts, using no real bus."""
import copy
from types import SimpleNamespace
import threading
import unittest

import test_unified as shared
from lift_bench.ts_owner import TsOwner
from lift_bench.unified_app import UnifiedBenchApp
from ts5009_bench.abi import (BRAKE_TOGGLE, Backend, BenchError, CLEAR_FAULT, COMMAND_REJECTED,
                              GroupMechanicalZeroUnavailable, MaintenanceUnavailable,
                              SET_MECHANICAL_ZERO, SET_SESSION_ZERO)


class MaintenanceFake(shared.FakeTS):
    def __init__(self):
        super().__init__()
        self.last = None
        self.seq = 0
        self.quarantined = False
        self.outcomes = {}
        self.group_outcome = None
        self.group_zero_outcome = None
        self.action_enter = threading.Event()
        self.action_block = None

    def snapshot(self):
        state = super().snapshot()
        return dict(state, last_action=copy.deepcopy(self.last), control_quarantined=self.quarantined)

    def action(self, node, action, *args):
        super().action(node, action, *args)
        if action < CLEAR_FAULT:
            return
        self.action_enter.set()
        if self.action_block is not None:
            self.action_block.wait(2)
        outcome = self.outcomes.get((node, action), {})
        if outcome == 'missing':
            raise MaintenanceUnavailable('扩展缺失；未提交')
        if outcome == 'stale':
            return
        self.seq += 1
        self.last = dict(action_seq=self.seq, node_id=node, action=action, error=0,
                         sent=False, write_attempted=False, reply_confirmed=False,
                         readback_confirmed=action == CLEAR_FAULT,
                         observation_confirmed=action == SET_SESSION_ZERO,
                         pending_repower=False)
        self.last.update(outcome)
        if self.last.get('pending_repower'):
            self.rows[node].update(mechanical_zero_attempted=True, mechanical_zero_pending=True)
        elif action == SET_MECHANICAL_ZERO and self.last['write_attempted']:
            self.rows[node].update(mechanical_zero_attempted=True, mechanical_zero_pending=False)
        if self.last['error']:
            raise BenchError(self.last['error'])

    def toggle_group_brake(self, nodes):
        self.calls.append(('group_brake', threading.get_ident(), tuple(nodes)))
        self.action_enter.set()
        if self.action_block is not None:
            self.action_block.wait(2)
        self.seq += 1
        self.last = dict(action_seq=self.seq, node_mask=sum(1 << (n-1) for n in nodes),
                         action='group_brake_toggle', error=0, brake='刹住',
                         members=[dict(node_id=n, sent=n != nodes[0],
                                       observation_confirmed=True, brake='刹住') for n in nodes])
        if self.group_outcome is not None:
            self.last.update(self.group_outcome)
        if self.last['error']:
            raise BenchError(self.last['error'])


    def set_group_mechanical_zero(self, nodes, confirmation):
        self.record('group_mechanical_zero', tuple(nodes), confirmation)
        self.seq += 1
        self.last = dict(action_seq=self.seq, node_mask=sum(1 << (n-1) for n in nodes),
                         action='group_mechanical_zero', error=0,
                         members=[zero_member(n, confirmed=True) for n in nodes])
        if self.group_zero_outcome:
            self.last.update(self.group_zero_outcome)
        if self.last['error']:
            raise BenchError(self.last['error'])


def zero_member(node, confirmed=False, attempted=False, error=0):
    return dict(node_id=node, sent=attempted or confirmed, write_attempted=attempted or confirmed,
                reply_confirmed=confirmed, pending_repower=confirmed, error=error,
                encoder_offset=7 if confirmed else None)


class MaintenanceKeys(unittest.TestCase):
    def setUp(self):
        self.owner = shared.ImmediateOwner()
        self.app = UnifiedBenchApp({}, None, mock=True, models=(2,),
                                   ts_config=copy.deepcopy(shared.CONFIG), ts_owner=self.owner,
                                   async_backend=False, rows=32, cols=120)

    def key(self, *names):
        for name in names:
            shared.key(self.app, name)

    def test_v_z_submit_selected_members_and_no_other_actions(self):
        self.key('v', 'z', 'g', 'v', 'j', 'z', 'j', 'J', 'v')
        self.assertEqual(self.owner.calls, [
            ('action', (1,), CLEAR_FAULT, 0, 0, 1),
            ('action', (1,), SET_SESSION_ZERO, 0, 0, 0),
            ('action', (1, 3), CLEAR_FAULT, 0, 0, 1),
            ('action', (3,), SET_SESSION_ZERO, 0, 0, 0),
        ])
        self.assertIn('未选成员', self.app.message)

    def test_m_edit_locks_node_cancels_and_admits_only_once(self):
        self.key('m', 'down')
        self.assertEqual(self.app.ts_edit, ('m', (1,)))
        self.key('esc', 'enter', 'down', 'm', 'enter', 'enter')
        self.assertEqual(self.owner.calls, [('action', (3,), SET_MECHANICAL_ZERO, 0, 0, 1)])

    def test_m_group_confirms_captured_selection_once_and_stop_cancels(self):
        self.key('g', 'm', 'down', 'J', 'j')
        self.assertEqual(self.app.ts_edit, ('m', (1, 3)))
        self.assertIn('1,3', '\n'.join(self.app.build().to_lines()))
        # Even an asynchronous selection update must not change captured nodes.
        self.app.ts_selected = {3}
        self.key('enter', 'enter', 'm')
        self.assertEqual(self.owner.calls, [('action', (1, 3), SET_MECHANICAL_ZERO, 0, 0, 1)])
        self.assertIn('待回执', self.app.message)
        self.app._consume_ts_pending()
        self.key('m', 'esc', 'enter', 'm', 'x', 'enter')
        self.assertEqual(self.owner.calls, [('action', (1, 3), SET_MECHANICAL_ZERO, 0, 0, 1),
                                            ('stop', (3,))])

    def test_m_group_refuses_empty_and_readonly(self):
        self.key('g', 'J', 'm', 'enter')
        self.assertIn('未选成员', self.app.message)
        self.key('J')
        self.owner.readonly = True
        self.key('m', 'enter')
        self.assertIn('只读', self.app.message)
        self.owner.readonly = False
    def test_stop_quit_and_parameter_views_never_write(self):
        self.key('l')
        self.assertEqual(self.app.view, 'edit')
        self.key('esc', 'P')
        self.assertEqual(self.app.view, 'parameters')
        self.key('esc', 'e', 'd')
        self.assertIn('未提交动作', self.app.message)
        self.key('m', 'x', 'enter', 'm', 'q', 'enter')
        self.assertEqual(self.owner.calls, [('stop', (1,)), ('close',)])


class MaintenanceOwner(unittest.TestCase):
    def setUp(self):
        self.fake = MaintenanceFake()
        self.fake.rows[1].update(device_fault=True, last_error=2003, error_state=4)
        self.owner = TsOwner(lambda: self.fake, copy.deepcopy(shared.CONFIG), refresh_period=.01)
        self.owner.start()
        self.addCleanup(lambda: self.owner.close().result(timeout=3))
        self.owner.ready.result(timeout=2)

    def submit(self, action, nodes=(1,), confirmation=1):
        return self.owner.submit('action', nodes, action, 0, 0, confirmation)

    def test_idle_fault_keeps_refresh_and_failed_group_skips_remaining(self):
        self.fake.outcomes[(1, CLEAR_FAULT)] = dict(error=COMMAND_REJECTED, sent=True,
                                                   write_attempted=True, reply_confirmed=True,
                                                   readback_confirmed=False, fault_readback_error=4)
        with self.assertRaisesRegex(RuntimeError, '仍报故障'):
            self.submit(CLEAR_FAULT, (1, 3)).result(timeout=2)
        state, failed, _ = self.owner.published()
        self.assertFalse(failed)
        self.assertEqual(state['last_action']['fault_readback_error'], 4)
        self.assertEqual([c[2:4] for c in self.fake.calls if c[0] == 'action'], [(1, CLEAR_FAULT)])
        shared.wait(lambda: sum(c[0] == 'refresh' for c in self.fake.calls) > 2)
        del self.fake.outcomes[(1, CLEAR_FAULT)]
        self.submit(CLEAR_FAULT, (1, 3)).result(timeout=2)
        state, failed, events = self.owner.published()
        self.assertFalse(failed)
        self.assertEqual(state['last_action']['node_id'], 3)
        self.assertEqual(state['last_action']['action_seq'], 3)
        self.assertIn('未发送清错', events[-1])

    def test_native_rejection_and_absent_extension_keep_ordinary_controls(self):
        self.fake.outcomes[(1, SET_MECHANICAL_ZERO)] = dict(error=COMMAND_REJECTED)
        with self.assertRaisesRegex(RuntimeError, '未写入'):
            self.submit(SET_MECHANICAL_ZERO).result(timeout=2)
        self.fake.outcomes[(1, SET_MECHANICAL_ZERO)] = 'missing'
        with self.assertRaises(MaintenanceUnavailable):
            self.submit(SET_MECHANICAL_ZERO).result(timeout=2)
        self.submit(SET_SESSION_ZERO, confirmation=0).result(timeout=2)
        self.assertFalse(self.owner.published()[1])

    def test_unknown_rom_attempt_is_published_and_locks_but_stop_works(self):
        self.fake.outcomes[(1, SET_MECHANICAL_ZERO)] = dict(error=2004, write_attempted=True, sent=True)
        with self.assertRaisesRegex(RuntimeError, '机械零写入结果未知'):
            self.submit(SET_MECHANICAL_ZERO).result(timeout=2)
        state, failed, _ = self.owner.published()
        self.assertTrue(failed)
        self.assertTrue(state['nodes'][0]['mechanical_zero_attempted'])
        self.assertFalse(state['nodes'][0]['mechanical_zero_pending'])
        with self.assertRaisesRegex(RuntimeError, '锁止'):
            self.submit(CLEAR_FAULT).result(timeout=2)
        self.assertEqual(self.owner.stop().result(timeout=2), [(1, None), (3, None)])

    def test_known_rom_reply_retained_pending_repower(self):
        self.fake.outcomes[(1, SET_MECHANICAL_ZERO)] = dict(
            sent=True, write_attempted=True, reply_confirmed=True, pending_repower=True, encoder_offset=7)
        self.submit(SET_MECHANICAL_ZERO).result(timeout=2)
        state, failed, events = self.owner.published()
        self.assertFalse(failed)
        self.assertTrue(state['nodes'][0]['mechanical_zero_pending'])
        self.assertIn('人工重新上电后核实', events[-1])

    def test_m_group_rejection_and_partial_receipt_never_fall_back_to_single(self):
        nodes = (1, 3, 32)
        self.fake.group_zero_outcome = dict(error=COMMAND_REJECTED, failed_node=3,
                                           members=[zero_member(n) for n in nodes])
        with self.assertRaisesRegex(RuntimeError, 'ID3 前置检查未通过'):
            self.submit(SET_MECHANICAL_ZERO, nodes).result(timeout=2)
        self.assertFalse(self.owner.published()[1])
        self.fake.group_zero_outcome = dict(error=2004, failed_node=3, members=[
            zero_member(1, confirmed=True), zero_member(3, attempted=True, error=2004),
            zero_member(32)])
        with self.assertRaisesRegex(RuntimeError, 'ID1 收到回包.*待重新上电.*ID3 写入结果未知.*ID32 未尝试写入.*不重试'):
            self.submit(SET_MECHANICAL_ZERO, nodes).result(timeout=2)
        state, failure, _ = self.owner.published()
        self.assertTrue(failure)
        self.assertEqual(state['last_action']['node_mask'], 0x80000005)
        with self.assertRaisesRegex(RuntimeError, '锁止'):
            self.submit(SET_MECHANICAL_ZERO, nodes).result(timeout=2)
        self.assertEqual([c[2:] for c in self.fake.calls if c[0] == 'group_mechanical_zero'],
                         [(nodes, 1)] * 2)
        self.assertFalse(any(c[0] == 'action' for c in self.fake.calls))
        self.assertEqual(self.owner.stop().result(timeout=2), [(1, None), (3, None)])

    def test_m_group_mixed_reply_layouts(self):
        numeric = dict(zero_member(1, confirmed=True), reply_layout='v2_35')
        variant = dict(zero_member(3, confirmed=True), reply_layout='field_variant', encoder_offset=None)
        self.fake.group_zero_outcome = dict(members=[numeric, variant])
        result = self.submit(SET_MECHANICAL_ZERO, (1, 3)).result(timeout=2)
        self.assertIn('ID1 收到回包（偏移 7）', result)
        self.assertIn('ID3 收到兼容格式回包（不解析零偏）', result)
        self.assertIn('保持停止', result)
        self.assertFalse(self.owner.published()[1])

    def test_m_group_bus_identical(self):
        member = dict(zero_member(1, confirmed=True), reply_layout='bus_identical', encoder_offset=None)
        self.fake.group_zero_outcome = dict(members=[member, zero_member(3, confirmed=True)])
        result = self.submit(SET_MECHANICAL_ZERO, (1, 3)).result(timeout=2)
        self.assertIn('总线同形回包', result)
        self.assertFalse(self.owner.published()[1])

    def test_m_group_success_ui_reports_every_node(self):
        app = UnifiedBenchApp({}, None, mock=True, models=(2,), ts_config=shared.CONFIG,
                              ts_owner=self.owner, async_backend=False, rows=32, cols=120)
        for name in ('g', 'm', 'enter'):
            shared.key(app, name)
        shared.wait(app.ts_pending[0][0].done)
        app.poll()
        self.assertIn('ID1 收到回包', app.message)
        self.assertIn('ID3 收到回包', app.message)
        self.assertIn('待重新上电核实', app.message)
        self.assertFalse(self.owner.published()[1])

    def test_m_group_with_one_member_uses_legacy_abi(self):
        self.fake.outcomes[(3, SET_MECHANICAL_ZERO)] = dict(
            sent=True, write_attempted=True, reply_confirmed=True, pending_repower=True, encoder_offset=8)
        self.submit(SET_MECHANICAL_ZERO, (3,)).result(timeout=2)
        self.assertEqual([c[2:4] for c in self.fake.calls if c[0] == 'action'], [(3, SET_MECHANICAL_ZERO)])
        self.assertFalse(any(c[0] == 'group_mechanical_zero' for c in self.fake.calls))

    def test_m_with_mm_range_keyboard_admission(self):
        self.fake.rows[3].update(range_requested_min_mm=0, range_requested_max_mm=12)
        shared.wait(lambda: self.owner.published()[0]['nodes'][1].get('range_requested_min_mm') == 0)
        app = UnifiedBenchApp({}, None, mock=True, models=(2,), ts_config=shared.CONFIG,
                              ts_owner=self.owner, async_backend=False, rows=32, cols=120)
        for group in (False, True):
            if group:
                shared.key(app, 'g')
            shared.key(app, 'm')
            self.assertEqual(app.ts_edit[0], 'm')
            self.assertIn('现有毫米范围数值保留', app.message)
            shared.key(app, 'esc')
        self.assertEqual(self.fake.rows[3]['range_requested_min_mm'], 0)
        self.assertEqual(self.fake.rows[3]['range_requested_max_mm'], 12)
        self.assertFalse(any(c[0] in ('group_mechanical_zero', 'action') for c in self.fake.calls))

    def test_previous_same_receipt_never_confirms_new_action(self):
        self.submit(SET_SESSION_ZERO, confirmation=0).result(timeout=2)
        self.fake.outcomes[(1, SET_SESSION_ZERO)] = 'stale'
        with self.assertRaisesRegex(RuntimeError, '无本次原生回执'):
            self.submit(SET_SESSION_ZERO, confirmation=0).result(timeout=2)
        self.assertTrue(self.owner.published()[1])

    def test_toggle_uses_receipt_not_cached_ui_and_rejects_previous_receipt(self):
        app = UnifiedBenchApp({}, None, mock=True, models=(2,), ts_config=shared.CONFIG,
                              ts_owner=self.owner, async_backend=False, rows=32, cols=120)
        self.fake.outcomes[(1, BRAKE_TOGGLE)] = dict(observation_confirmed=True, brake='刹住')
        self.assertEqual(self.fake.rows[1]['brake'], '释放')
        shared.key(app, 'b')
        self.assertIn('待回执', app.message)
        shared.wait(app.ts_pending[0][0].done)
        app.poll()
        self.assertIn('已确认刹住', app.message)

        self.fake.outcomes[(1, BRAKE_TOGGLE)] = 'stale'
        shared.key(app, 'b')
        shared.wait(app.ts_pending[0][0].done)
        app.poll()
        self.assertIn('结果未知', app.message)
        self.assertNotIn('已确认', app.message)
        shared.key(app, 'b')
        app.poll()
        self.assertIn('锁止', app.message)
        self.assertEqual([c[2:4] for c in self.fake.calls if c[0] == 'action'],
                         [(1, BRAKE_TOGGLE), (1, BRAKE_TOGGLE)])

    def test_toggle_rejects_unconfirmed_release_and_locks(self):
        self.fake.outcomes[(1, BRAKE_TOGGLE)] = dict(observation_confirmed=False, brake='释放')
        with self.assertRaisesRegex(RuntimeError, '结果未知'):
            self.submit(BRAKE_TOGGLE).result(timeout=2)
        self.assertTrue(self.owner.published()[1])

    def test_timeout_toggle_locks_and_refusal_does_not_send(self):
        self.fake.outcomes[(1, BRAKE_TOGGLE)] = dict(error=2004, write_attempted=True)
        with self.assertRaisesRegex(RuntimeError, 'CAN 应答'):
            self.submit(BRAKE_TOGGLE).result(timeout=2)
        original = self.owner.published()[1]
        before = list(self.fake.calls)
        with self.assertRaisesRegex(RuntimeError, '本次未提交'):
            self.submit(BRAKE_TOGGLE).result(timeout=2)
        self.assertEqual(before, self.fake.calls)
        self.assertEqual(original, self.owner.published()[1])

    def test_single_toggle_dedup_queued_inflight(self):
        self.fake.rows[1].update(device_fault=False, last_error=0, error_state=0)
        self.fake.stop_block = threading.Event()
        self.addCleanup(self.fake.stop_block.set)
        stopped = self.owner.stop((1,))
        self.assertTrue(self.fake.stop_enter.wait(1))
        self.fake.outcomes[(1, BRAKE_TOGGLE)] = dict(observation_confirmed=True, brake='释放')
        pending = self.submit(BRAKE_TOGGLE)
        with self.assertRaisesRegex(RuntimeError, '重复请求未提交'):
            self.submit(BRAKE_TOGGLE).result(timeout=2)
        self.fake.action_block = threading.Event()
        self.addCleanup(self.fake.action_block.set)
        self.fake.stop_block.set()
        stopped.result(timeout=2)
        self.assertTrue(self.fake.action_enter.wait(1))
        with self.assertRaisesRegex(RuntimeError, '重复请求未提交'):
            self.submit(BRAKE_TOGGLE).result(timeout=2)
        self.fake.action_block.set()
        self.assertIn('已确认释放', pending.result(timeout=2))
        self.assertEqual([c[2:4] for c in self.fake.calls if c[0] == 'action'],
                         [(1, BRAKE_TOGGLE)])
        self.assertEqual([c[2] for c in self.fake.calls if c[0] == 'stop'], [1])

    def test_group_brake_reports_each_member_and_overlap_is_not_readmitted(self):
        self.fake.action_block = threading.Event()
        self.addCleanup(self.fake.action_block.set)
        pending = self.submit(BRAKE_TOGGLE, (1, 3))
        self.assertTrue(self.fake.action_enter.wait(1))
        with self.assertRaisesRegex(RuntimeError, '重复请求'):
            self.submit(BRAKE_TOGGLE, (3,)).result(timeout=1)
        self.fake.action_block.set()
        self.assertEqual(pending.result(timeout=2), '组抱闸节点 1,3：各台已确认刹住')
        self.assertEqual([c[2] for c in self.fake.calls if c[0] == 'group_brake'], [(1, 3)])
        self.assertFalse(any(c[0] == 'action' for c in self.fake.calls))

    def test_group_brake_rejection_then_partial_observation_locks_without_retry(self):
        refused = [dict(node_id=n, sent=False, observation_confirmed=False, brake='未知') for n in (1, 3)]
        self.fake.group_outcome = dict(error=COMMAND_REJECTED, members=refused)
        with self.assertRaisesRegex(RuntimeError, '未写入'):
            self.submit(BRAKE_TOGGLE, (1, 3)).result(timeout=2)
        self.assertFalse(self.owner.published()[1])
        self.fake.group_outcome = dict(error=2004, members=[
            dict(node_id=1, sent=True, observation_confirmed=True, brake='刹住'),
            dict(node_id=3, sent=True, observation_confirmed=False, brake='未知')])
        with self.assertRaisesRegex(RuntimeError, 'ID1 刹住；ID3 未确认.*不重试'):
            self.submit(BRAKE_TOGGLE, (1, 3)).result(timeout=2)
        self.assertTrue(self.owner.published()[1])
        with self.assertRaisesRegex(RuntimeError, '锁止'):
            self.submit(BRAKE_TOGGLE, (1, 3)).result(timeout=2)
        self.assertEqual([c[2] for c in self.fake.calls if c[0] == 'group_brake'], [(1, 3)]*2)

    def test_toggle_maintains_motion_and_native_rejection_gates(self):
        self.fake.rows[1].update(device_fault=False, last_error=0, error_state=0)
        self.owner.submit('move', (1,), 0, 1.0, 1.0).result(timeout=2)
        with self.assertRaisesRegex(RuntimeError, '运动中拒绝'):
            self.submit(BRAKE_TOGGLE).result(timeout=2)
        self.assertEqual([c for c in self.fake.calls if c[0] == 'action'], [])
        self.owner.stop().result(timeout=2)
        self.fake.outcomes[(1, BRAKE_TOGGLE)] = dict(error=COMMAND_REJECTED)
        with self.assertRaisesRegex(RuntimeError, '未准入'):
            self.submit(BRAKE_TOGGLE).result(timeout=2)
        self.assertFalse(self.owner.published()[1])

    def test_stop_during_group_cancels_unadmitted_members(self):
        self.fake.action_block = threading.Event()
        future = self.submit(CLEAR_FAULT, (1, 3))
        self.assertTrue(self.fake.action_enter.wait(1))
        stopped = self.owner.stop()
        self.fake.action_block.set()
        self.assertEqual(stopped.result(timeout=2), [(1, None), (3, None)])
        self.assertTrue(future.cancelled())
        self.assertEqual([c[2:4] for c in self.fake.calls if c[0] == 'action'],
                         [(1, CLEAR_FAULT)])
        self.assertEqual([c[2] for c in self.fake.calls if c[0] == 'stop'], [1, 3])


class MaintenanceAbi(unittest.TestCase):
    def test_old_library_supports_ordinary_action_and_refuses_maintenance(self):
        backend = Backend.__new__(Backend)
        backend.handle = None
        calls = []
        backend.fn = {'action': lambda *args: calls.append(args[1:]) or 0}
        backend.action(1, 2, 0, 0, 1)
        with self.assertRaises(MaintenanceUnavailable):
            backend.action(1, CLEAR_FAULT, 0, 0, 1)
        self.assertEqual(calls, [(1, 2, 0, 0, 1)])

    def test_group_mechanical_zero_requires_both_exports_and_passes_mask_once(self):
        backend = Backend.__new__(Backend)
        backend.handle = None
        calls = []
        backend.fn = {'action': lambda *args: self.fail('unexpected single-node fallback')}
        backend.lib = SimpleNamespace()
        with self.assertRaises(GroupMechanicalZeroUnavailable):
            backend.set_group_mechanical_zero((1, 32), 1)
        backend.lib.km3_ts5009_bench_group_mechanical_zero_abi_version = lambda: 2
        backend.lib.km3_ts5009_bench_set_group_mechanical_zero = lambda *args: calls.append(args) or 0
        with self.assertRaisesRegex(GroupMechanicalZeroUnavailable, '版本不匹配'):
            backend.set_group_mechanical_zero((1, 32), 1)
        backend.lib.km3_ts5009_bench_group_mechanical_zero_abi_version = lambda: 1
        with self.assertRaises(ValueError):
            backend.set_group_mechanical_zero((1, 32), 0)
        backend.set_group_mechanical_zero((1, 32), 1)
        self.assertEqual(calls, [(None, 0x80000001, 1)])


class ZeroReplyLayoutValidation(unittest.TestCase):
    def test_layout_and_offset_must_agree(self):
        from lift_bench.ts_owner import _zero_reply_text
        for receipt in ({'encoder_offset': 7}, {'reply_layout': 'v2_35', 'encoder_offset': 0},
                        {'reply_layout': 'field_variant', 'encoder_offset': None},
                        {'reply_layout': 'bus_identical', 'encoder_offset': None}):
            self.assertIsNotNone(_zero_reply_text(receipt))
        for receipt in ({}, {'reply_layout': 'bus_identical'},
                        {'reply_layout': 'bus_identical', 'encoder_offset': 0}, {'reply_layout': 'field_variant'},
                        {'reply_layout': 'field_variant', 'encoder_offset': 7},
                        {'reply_layout': 'v2_35', 'encoder_offset': None},
                        {'reply_layout': 'unknown', 'encoder_offset': 7},
                        {'encoder_offset': True}):
            self.assertIsNone(_zero_reply_text(receipt))
