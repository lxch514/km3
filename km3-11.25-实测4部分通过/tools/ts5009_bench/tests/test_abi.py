import ctypes
import os
import unittest
from unittest import mock
from types import SimpleNamespace

from ts5009_bench.abi import Backend, BenchError, BUFFER, GroupBrakeUnavailable, GroupMotionUnavailable, MaintenanceUnavailable


class AdapterTests(unittest.TestCase):
    def setUp(self):
        self.backend = Backend.__new__(Backend)
        self.backend.handle = ctypes.c_void_p(42)
        self.backend.closed = False
        self.calls = []
        def record(name, result=0):
            def call(*args):
                self.calls.append((name, args))
                return result
            return call
        self.backend.fn = {name: record(name) for name in ('action', 'refresh', 'close', 'destroy')}

    def extension_library(self, version=1, missing=(), linear_version=None, range_version=None, group_version=None, brake_version=None, peer_version=None):
        library = SimpleNamespace()
        calls = []
        def add(name, result=0):
            def function(*args):
                calls.append((name, args))
                return result
            setattr(library, 'km3_ts5009_bench_' + name, function)
        for name in ('create', 'refresh', 'snapshot_json', 'action', 'close', 'destroy', 'last_error'):
            add(name)
        add('abi_version', 1)
        for name in ('output_motion_abi_version', 'validate_output_motion', 'move_output'):
            if name not in missing:
                add(name, version if name == 'output_motion_abi_version' else 0)
        if linear_version is not None:
            for name in ('linear_motion_abi_version', 'validate_linear_motion', 'move_linear', 'stop_linear'):
                if name not in missing:
                    add(name, linear_version if name == 'linear_motion_abi_version' else 0)
        if range_version is not None:
            for name in ('range_abi_version', 'set_range_mm'):
                if name not in missing:
                    add(name, range_version if name == 'range_abi_version' else 0)
        if group_version is not None:
            for name in ('group_motion_abi_version', 'move_linear_group', 'stop_linear_group'):
                if name not in missing:
                    add(name, group_version if name == 'group_motion_abi_version' else 0)
        if brake_version is not None:
            for name in ('group_brake_abi_version', 'toggle_group_brake'):
                if name not in missing:
                    add(name, brake_version if name == 'group_brake_abi_version' else 0)
        if peer_version is not None:
            for name in ('peer_sample_abi_version', 'refresh_peer_sample'):
                if name not in missing:
                    add(name, peer_version if name == 'peer_sample_abi_version' else 0)
        return library, calls

    def test_peer_capability_missing_wrong_or_partial_refuses_before_native_create(self):
        for version, missing in ((None, ()), (2, ()), (1, ('refresh_peer_sample',)),
                                 (1, ('peer_sample_abi_version',))):
            with self.subTest(version=version, missing=missing):
                library, calls = self.extension_library(peer_version=version, missing=missing)
                with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
                    with self.assertRaisesRegex(MaintenanceUnavailable, '旁台采集扩展'):
                        Backend('/frozen/libts.so', {}, readonly=False, require_peer_sampling=True)
                self.assertNotIn('create', [name for name, _ in calls])
                self.assertFalse(any(name.startswith(('move_', 'stop_', 'refresh')) or name == 'action'
                                     for name, _ in calls))

    def test_complete_peer_capability_is_checked_once_before_create(self):
        library, calls = self.extension_library(peer_version=1)
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            backend = Backend('unused', {}, readonly=False, require_peer_sampling=True)
        backend.refresh_peer_sample(3, 0)
        backend.refresh_peer_sample(4, 3)
        self.assertEqual([name for name, _ in calls],
                         ['abi_version', 'peer_sample_abi_version', 'create',
                          'refresh_peer_sample', 'refresh_peer_sample'])
        self.assertEqual(calls[-1][1][1:], (4, 3))

    def test_peer_capability_remains_optional_for_readonly_or_single_node_legacy_callers(self):
        for readonly in (True, False):
            with self.subTest(readonly=readonly):
                library, calls = self.extension_library()
                with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
                    Backend('unused', {}, readonly=readonly)
                self.assertIn('create', [name for name, _ in calls])

    def test_group_extension_probes_once_and_passes_mask_and_mm(self):
        library, calls = self.extension_library(group_version=1)
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            backend = Backend('unused', {}, readonly=False)
        backend.move_linear_group((3,32), 1, -1.25, .3)
        backend.stop_linear_group((3,32))
        self.assertEqual([name for name, _ in calls],
                         ['abi_version', 'create', 'group_motion_abi_version', 'move_linear_group', 'stop_linear_group'])
        self.assertEqual(calls[-2][1][1:], (0x80000004, 1, -1.25, .3))
        self.assertEqual(calls[-1][1][1:], (0x80000004,))

    def test_incomplete_or_old_group_lib_does_not_silently_use_single_motion(self):
        for version, missing in ((None, ()), (2, ()), (1, ('stop_linear_group',))):
            with self.subTest(version=version, missing=missing):
                library, calls = self.extension_library(linear_version=1, group_version=version, missing=missing)
                with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
                    backend = Backend('unused', {}, readonly=False, require_linear_motion=True)
                with self.assertRaisesRegex(GroupMotionUnavailable, '同组起动扩展'):
                    backend.move_linear_group((1,3), 0, .25, .3)
                self.assertFalse(any(name.startswith(('move_','stop_')) for name, _ in calls))
                backend.move_linear(1, 0, .25, .3)
                self.assertEqual(calls[-1][0], 'move_linear')

    def test_group_brake_extension_probes_once_and_only_submits_the_mask(self):
        library, calls = self.extension_library(brake_version=1)
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            backend = Backend('unused', {}, readonly=False)
        for nodes in ((), (4,), (4, 4), (4, 33), (True, 4)):
            with self.assertRaises(ValueError):
                backend.toggle_group_brake(nodes)
        backend.toggle_group_brake((1, 3, 32))
        backend.toggle_group_brake((3, 32))
        self.assertEqual([name for name, _ in calls],
                         ['abi_version', 'create', 'group_brake_abi_version', 'toggle_group_brake', 'toggle_group_brake'])
        self.assertEqual([args[1:] for _, args in calls[-2:]], [(0x80000005,), (0x80000004,)])

    def test_old_or_incomplete_brake_extension_never_falls_back_to_single_writes(self):
        for version, missing in ((None, ()), (2, ()), (1, ('toggle_group_brake',))):
            with self.subTest(version=version, missing=missing):
                library, calls = self.extension_library(brake_version=version, missing=missing)
                with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
                    backend = Backend('unused', {}, readonly=False)
                with self.assertRaises(GroupBrakeUnavailable):
                    backend.toggle_group_brake((1, 3))
                self.assertFalse(any(name in ('action', 'toggle_group_brake') for name, _ in calls))

    def test_range_extension_precedes_create_and_sends_one_uint32_mask(self):
        library, calls = self.extension_library(range_version=1)
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            backend = Backend('unused', {}, readonly=False, require_range=True)
        for nodes in ((), (0,), (33,), (True,)):
            with self.assertRaises(ValueError):
                backend.set_range_mm(nodes, -.25, 1.125)
        backend.set_range_mm((1,3,32), -.25, 1.125)
        self.assertEqual([name for name, _ in calls],
                         ['abi_version', 'range_abi_version', 'create', 'set_range_mm'])
        self.assertEqual(calls[-1][1][1:], (0x80000005, -.25, 1.125))

    def test_range_extension_missing_or_wrong_version_refuses_before_create(self):
        for version, missing in ((None, ()), (2, ()), (1, ('set_range_mm',))):
            with self.subTest(version=version, missing=missing):
                library, calls = self.extension_library(range_version=version, missing=missing)
                with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
                    with self.assertRaisesRegex(BenchError, '物理软件范围扩展'):
                        Backend('unused', {}, readonly=False, require_range=True)
                self.assertNotIn('create', [name for name, _ in calls])

    def test_extension_handshake_precedes_create_and_methods_pass_units_unchanged(self):
        library, calls = self.extension_library()
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            backend = Backend('unused', {}, require_output_motion=True)
        self.assertEqual([name for name, _ in calls],
                         ['abi_version', 'output_motion_abi_version', 'create'])
        backend.validate_output_motion(3, False, -0.4, 2.5)
        backend.move_output(3, True, -132, 4)
        self.assertEqual(calls[-2][0], 'validate_output_motion')
        self.assertEqual(calls[-2][1][1:], (3, 0, -0.4, 2.5))
        self.assertEqual(calls[-1][0], 'move_output')
        self.assertEqual(calls[-1][1][1:], (3, 1, -132, 4))
        self.assertEqual([name for name, _ in calls].count('output_motion_abi_version'), 1)

    def test_extension_missing_or_wrong_version_refuses_before_create(self):
        for missing in (('output_motion_abi_version',), ('validate_output_motion',), ('move_output',)):
            library, calls = self.extension_library(missing=missing)
            with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
                with self.assertRaisesRegex(BenchError, '扩展'):
                    Backend('unused', {}, require_output_motion=True)
            self.assertNotIn('create', [name for name, _ in calls])
        library, calls = self.extension_library(version=2)
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            with self.assertRaisesRegex(BenchError, '版本'):
                Backend('unused', {}, require_output_motion=True)
        self.assertNotIn('create', [name for name, _ in calls])

    def test_interactive_linear_extension_passes_mm_and_uses_managed_stop(self):
        library, calls = self.extension_library(linear_version=1)
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            backend = Backend('unused', {}, readonly=False, require_linear_motion=True)
        backend.validate_linear_motion(3, False, 0, .7)
        backend.move_linear(3, True, -1.2, .7)
        backend.stop_linear(3)
        self.assertEqual([name for name, _ in calls],
                         ['abi_version', 'linear_motion_abi_version', 'create',
                          'validate_linear_motion', 'move_linear', 'stop_linear'])
        self.assertEqual([args[1:] for _, args in calls[-3:]],
                         [(3, 0, 0, .7), (3, 1, -1.2, .7), (3,)])

    def test_interactive_linear_extension_missing_incompatible_or_incomplete_no_create(self):
        for version, missing in ((None, ()), (2, ()), (1, ('stop_linear',)),
                                 (1, ('validate_linear_motion',)), (1, ('move_linear',))):
            with self.subTest(version=version, missing=missing):
                library, calls = self.extension_library(linear_version=version, missing=missing)
                with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
                    with self.assertRaisesRegex(BenchError, '线性运动扩展'):
                        Backend('unused', {}, readonly=False, require_linear_motion=True)
                self.assertNotIn('create', [name for name, _ in calls])
                self.assertNotIn('action', [name for name, _ in calls])

    def test_original_eight_exports_remain_usable_without_extension(self):
        library, calls = self.extension_library(missing=(
            'output_motion_abi_version', 'validate_output_motion', 'move_output'))
        with mock.patch('ts5009_bench.abi.C.CDLL', return_value=library):
            backend = Backend('old-eight', {})
        backend.refresh(1)
        backend.action(1, 1)
        self.assertEqual([name for name, _ in calls], ['abi_version', 'create', 'refresh', 'action'])
        with self.assertRaisesRegex(BenchError, '扩展'):
            backend.move_output(1, False, 1, 2)
        self.assertEqual([name for name, _ in calls], ['abi_version', 'create', 'refresh', 'action'])

    def test_output_motion_validates_ctypes_types_but_leaves_finite_and_units_to_native(self):
        library, calls = self.extension_library()
        self.backend.lib = library
        for method in (self.backend.move_output, self.backend.validate_output_motion):
            for args in ((True, False, 1, 2), (1, 2, 1, 2), (1, '0', 1, 2),
                         (1, 1.0, 1, 2), (1, 0, '1', 2), (1, 0, 1, True)):
                with self.assertRaises(ValueError):
                    method(*args)
            method(1, 0, float('nan'), float('inf'))
            self.assertEqual(calls[-1][1][1:3], (1, 0))
            self.assertNotEqual(calls[-1][1][3], calls[-1][1][3])  # NaN passed unchanged.

    def test_action_boundaries(self):
        for index, bounds in enumerate(((0, 2**32-1), (0, 2**32-1),
                                        (-(2**63), 2**63-1), (0, 2**32-1),
                                        (0, 2**32-1))):
            for value in bounds:
                args = [1, 1, 0, 0, 0]
                args[index] = value
                self.backend.action(*args)
                self.assertEqual(self.calls[-1][1][1:], tuple(args))

    def test_action_rejects_invalid_without_native_call(self):
        for index, invalid in enumerate(((-1, 2**32, 2**32+3600),
                                         (-1, 2**32, 2**32+3600),
                                         (-(2**63)-1, 2**63, 2**64+3600),
                                         (-1, 2**32, 2**32+3600),
                                         (-1, 2**32, 2**32+3600))):
            for value in (*invalid, True, False, '1', 1.0):
                args = [1, 1, 0, 0, 0]
                args[index] = value
                with self.subTest(index=index, value=value), self.assertRaisesRegex(ValueError, '整数'):
                    self.backend.action(*args)
                self.assertEqual(self.calls, [])

    def test_refresh_validation(self):
        for node in (0, 2**32-1):
            for full in (False, True, 0, 1):
                self.backend.refresh(node, full)
                self.assertEqual(self.calls[-1][1][1:], (node, int(full)))
        self.calls.clear()
        for node in (-1, 2**32, True, False, '1', 1.0):
            with self.subTest(node=node), self.assertRaises(ValueError):
                self.backend.refresh(node)
        for full in (-1, 2, '1', 1.0, None):
            with self.subTest(full=full), self.assertRaises(ValueError):
                self.backend.refresh(1, full)
        self.assertEqual(self.calls, [])

    def scripted_output(self, responses, suffix='snapshot_json'):
        calls = []
        def call(*args):
            output, capacity, required = args[-3:]
            calls.append(capacity)
            code, length, payload = responses[len(calls) - 1]
            ctypes.cast(required, ctypes.POINTER(ctypes.c_size_t))[0] = length
            if payload is not None:
                ctypes.memmove(output, payload, len(payload))
            return code
        self.backend.fn[suffix] = call
        return calls

    def test_snapshot_growth_after_action_reads_again_without_repeating_action(self):
        payload = b'{"fresh":false}\0'
        calls = self.scripted_output([(BUFFER, 4, None), (BUFFER, len(payload), None),
                                      (0, len(payload), payload)])
        self.backend.action(1, 1)
        self.assertEqual(self.backend.snapshot(), {'fresh': False})
        self.assertEqual(calls, [0, 4, len(payload)])
        self.assertEqual([name for name, _ in self.calls], ['action'])

    def test_output_growth_is_bounded(self):
        calls = []
        def growing(handle, output, capacity, required):
            calls.append(capacity)
            ctypes.cast(required, ctypes.POINTER(ctypes.c_size_t))[0] = capacity + 1
            return BUFFER
        self.backend.fn['snapshot_json'] = growing
        with self.assertRaises(BenchError) as raised:
            self.backend.snapshot()
        self.assertEqual(raised.exception.code, BUFFER)
        self.assertGreater(len(calls), 2)
        self.assertLessEqual(len(calls), 10)

    def test_invalid_reported_lengths_fail_without_further_reads(self):
        for initial, growth in ((0, None), (4 * 1024 * 1024 + 1, None),
                                (4, 0), (4, 4), (4, 3), (4, 4 * 1024 * 1024 + 1)):
            responses = [(BUFFER, initial, None)]
            if growth is not None:
                responses.append((BUFFER, growth, None))
            with self.subTest(initial=initial, growth=growth):
                calls = self.scripted_output(responses)
                with self.assertRaises(BenchError):
                    self.backend.snapshot()
                self.assertEqual(len(calls), len(responses))

    def test_non_buffer_failure_is_not_retried(self):
        for responses in ([(42, 10, None)], [(BUFFER, 4, None), (42, 9, None)]):
            calls = self.scripted_output(responses)
            with self.assertRaises(BenchError) as raised:
                self.backend.snapshot()
            self.assertEqual(raised.exception.code, 42)
            self.assertEqual(len(calls), len(responses))

    def test_normal_output_and_last_error(self):
        payload = b'{"ok":true}\0'
        calls = self.scripted_output([(BUFFER, len(payload), None), (0, len(payload), payload)])
        self.assertEqual(self.backend.snapshot(), {'ok': True})
        self.assertEqual(calls, [0, len(payload)])
        detail = b'error detail\0'
        calls = self.scripted_output([(BUFFER, len(detail), None), (0, len(detail), detail)], 'last_error')
        with self.assertRaises(BenchError) as raised:
            self.backend._check(77)
        self.assertEqual(raised.exception.code, 77)
        self.assertIn('error detail', str(raised.exception))
        self.assertEqual(calls, [0, len(detail)])

    def test_success_must_report_complete_terminated_output(self):
        for reported, payload in ((0, b'{}\0'), (5, b'{}\0'), (3, b'{}X')):
            calls = self.scripted_output([(BUFFER, 4, None), (0, reported, payload)])
            with self.subTest(reported=reported, payload=payload), self.assertRaises(BenchError):
                self.backend.snapshot()
            self.assertEqual(calls, [0, 4])

    def test_snapshot_failure_retained_and_destroy_once(self):
        failure = RuntimeError('snapshot failed')
        def snapshot():
            raise failure
        self.backend.snapshot = snapshot
        for _ in range(2):
            with self.assertRaises(RuntimeError) as raised:
                self.backend.close()
            self.assertIs(raised.exception, failure)
        self.assertEqual([name for name, _ in self.calls], ['close', 'destroy'])
        self.assertIsNone(self.backend.exit_report)

    def test_close_idempotent_and_failure_code_retained(self):
        self.backend.fn['close'] = lambda handle: 17
        self.backend.snapshot = lambda: {'exit': 'failed'}
        self.assertEqual(self.backend.close(), (17, {'exit': 'failed'}))
        self.assertEqual(self.backend.close(), (17, {'exit': 'failed'}))
        self.assertEqual([name for name, _ in self.calls], ['destroy'])

    def test_close_success_and_destroy_failure_code(self):
        self.backend.snapshot = lambda: {'exit': 'ok'}
        self.assertEqual(self.backend.close(), (0, {'exit': 'ok'}))
        self.assertEqual(self.backend.close(), (0, {'exit': 'ok'}))
        self.assertEqual([name for name, _ in self.calls], ['close', 'destroy'])
        self.setUp()
        self.backend.snapshot = lambda: {'exit': 'failed'}
        self.backend.fn['destroy'] = lambda handle: 23
        self.assertEqual(self.backend.close(), (23, {'exit': 'failed'}))
        self.assertEqual(self.backend.close(), (23, {'exit': 'failed'}))

    def test_destroy_failure_does_not_replace_snapshot_failure(self):
        failure = RuntimeError('snapshot failed')
        def snapshot():
            raise failure
        def destroy(handle):
            self.calls.append(('destroy', (handle,)))
            raise RuntimeError('destroy failed')
        self.backend.snapshot = snapshot
        self.backend.fn['destroy'] = destroy
        with self.assertRaises(RuntimeError) as raised:
            self.backend.close()
        self.assertIs(raised.exception, failure)
        with self.assertRaises(RuntimeError) as raised:
            self.backend.close()
        self.assertIs(raised.exception, failure)
        self.assertEqual([name for name, _ in self.calls], ['close', 'destroy'])


@unittest.skipUnless(os.environ.get('KM3_TS5009_TEST_LIBRARY'), '需要真实 mock C ABI库')
class NativeOutputAdapterTests(unittest.TestCase):
    def test_real_extension_roundtrip_and_zero_frame_validation(self):
        backend = Backend(os.environ['KM3_TS5009_TEST_LIBRARY'],
                          {'nodes': [{'node_id': 1, 'reduction_ratio': 10, 'direction': -1}]},
                          mock=True, readonly=False, require_output_motion=True)
        try:
            initial = backend.snapshot()['tx_count']
            backend.validate_output_motion(1, False, 0, 2.5)
            with self.assertRaises(BenchError):
                backend.validate_output_motion(1, False, 0.0001, 2.5)
            self.assertEqual(backend.snapshot()['tx_count'], initial)
            backend.refresh(1, False)
            backend.move_output(1, False, 0.25, 2.5)
            state = backend.snapshot()
            self.assertEqual(state['tx_audit']['records'][-1]['hex'],
                             'A4 00 19 00 A6 85 01 00')
            self.assertEqual(state['nodes'][0]['motion_target_output_degrees'], -99.75)
            self.assertEqual(state['nodes'][0]['origin_output_degrees'], -100)
            backend.refresh(1, False)
            backend.refresh(1, False)
            self.assertFalse(backend.snapshot()['nodes'][0]['motion_active'])
            backend.move_output(1, True, -100, 2.5)
            self.assertEqual(backend.snapshot()['tx_audit']['records'][-1]['hex'],
                             'A4 00 19 00 A0 86 01 00')
            backend.refresh(1, False)
            backend.refresh(1, False)
            code, state = backend.close()
            self.assertEqual(code, 0, state['exit'])
        finally:
            backend.close()


class ErrorTextTests(unittest.TestCase):
    def test_ts_codes_and_native_detail(self):
        from ts5009_bench.abi import error_text
        self.assertIn('缓冲区', error_text(1005))
        self.assertIn('（代码 9876）', error_text(9876))
        error = BenchError(2004, 'native detail')
        self.assertIn('CAN 应答（代码 2004）', str(error))
        self.assertIn('native detail', str(error))
        refresh = BenchError(2004, '', 'ID1 状态采集')
        self.assertEqual(str(refresh), 'ID1 状态采集：超时：未在时限内收到有效 CAN 应答（代码 2004）')
        rejected = BenchError(2005, '', 'ID1 使能', True)
        self.assertNotIn('结果未知', str(rejected))
        action = BenchError(2004, '', 'ID1 使能', True)
        self.assertIn('结果未知', str(action))



if __name__ == '__main__':
    unittest.main()
