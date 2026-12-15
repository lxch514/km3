"""Exercise TS discovery cards and host-only onboarding through the unified UI."""
import json
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import patch

from lift_bench.state import MemberState, atomic_write
from lift_bench.ts_onboarding import plan_ts_onboarding
from lift_bench.unified_app import UnifiedBenchApp
from test_unified import ImmediateOwner, key, wait


def reply(status):
    return bytes((0x9A, 30, 0, 0, 0, 0, status, 0))


def fixture(state, found, explicit=()):
    config = {'nodes': list(explicit)}
    saved = {node: state.member((2, node)) for node in found}
    active, pending = plan_ts_onboarding(config, found, saved)
    explicit_ids = {row['node_id'] for row in explicit}
    active_ids = {row['node_id'] for row in active}
    owner = ImmediateOwner()
    owner.value = {'nodes': active, 'discovery': {
        'status': 'complete', 'configured_responders': sorted(active_ids & explicit_ids),
        'auto_activated': sorted(active_ids - explicit_ids),
        'unconfigured_responders': sorted(pending), 'auto_pending': pending,
    }}
    app = UnifiedBenchApp({}, None, mock=True, models=(2,), ts_config=config,
                          ts_owner=owner, ts_member_state=state, async_backend=False,
                          rows=32, cols=120)
    app.poll()
    return app, owner


class TsOnboardUiTests(unittest.TestCase):
    def test_native_row_replaces_placeholder_only_after_activation(self):
        with tempfile.TemporaryDirectory() as temp:
            state = MemberState(Path(temp) / 'ts.json')
            app, owner = fixture(state, {4: reply(0x30)})
            native = {'node_id': 4, 'position_mm': 28.262, 'motor_state_raw': 0x30}
            owner.value['nodes'] = [native]
            app.poll()
            self.assertTrue(app.ts_rows[4]['discovery_only'])
            key(app, 'b')
            self.assertEqual(owner.calls, [('start',)])
            owner.value['discovery'] = dict(owner.value['discovery'],
                                            auto_activated=[4], unconfigured_responders=[], auto_pending={})
            app.poll()
            self.assertEqual(app.ts_rows[4], native)
            self.assertEqual(app._ts_keys(), (4,))
            key(app, 'b')
            self.assertEqual(owner.calls[-1][1], (4,))
            key(app, 'g'); key(app, 'j')
            self.assertEqual(app._ts_keys(), ())
            key(app, 'J')
            self.assertEqual(app._ts_keys(), (4,))
            self.assertTrue(state.finish())

    def test_save_only_after_fsync_then_reopen_requires_fresh_profile(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'ts.json'
            legacy = {'minimum': -5, 'maximum': 6, 'speed_mm_s': .4}
            atomic_write(path, {'schema': 1, 'members': {'TS5009': {'2': legacy}}})
            state = MemberState(path)
            app, owner = fixture(state, {4: reply(0x20)})
            self.assertEqual(app.selected_key, (2, 4))
            self.assertEqual(app._ts_keys(), ())
            text = '\n'.join(app.build().to_lines())
            for label in ('已初始化/待设置', '0x144', '0x9A:0x20', 'firmware_20_30', '[I]填写本台参数'):
                self.assertIn(label, text)
            for label in ('[p]绝对', '[b]切换抱闸', '[l]设范围'):
                self.assertNotIn(label, text)
            for name in ('b', 'r', 'v', 'l', 's'):
                key(app, name)
            key(app, 'g'); key(app, 'j'); key(app, 'J'); key(app, 'I')
            self.assertFalse(app.ts_selected)
            self.assertIsNone(app.ts_edit)
            key(app, 'g'); key(app, 'I')
            self.assertEqual(app.editor, '36,113.04,1,')
            for bad, message in (
                ('36,113.04,2,-8,9', '方向必须'),
                ('36,113.04,-1,9,-8', '下限必须'),
                ('36,113.04,-1,-1e100,9', '超出可表示'),
                ('36,113.04,-1,0,0.00001', '量化后过窄'),
                ('1e100,113.04,-1,-8,9', '减速比超出'),
                ('36,1e-4,-1,-8,9', '每圈行程'),
                ('36,113.04,-1,-8,1e999', '有限数值'),
            ):
                app.editor = bad
                key(app, 'enter')
                self.assertIn(message, app.message)
                self.assertEqual(state.revision, 0)
            self.assertIn('Ctrl+U清空', '\n'.join(app.build().to_lines()))
            app.dispatch_key('ctrl-u', 21)
            self.assertEqual(app.editor, '')
            for char in '36,113.04,-1,-8,9':
                key(app, char)
            entered, release = threading.Event(), threading.Event()

            def delayed_write(*args):
                entered.set()
                if not release.wait(2):
                    raise TimeoutError('test gate timeout')
                atomic_write(*args)

            with patch('lift_bench.state.atomic_write', delayed_write):
                try:
                    key(app, 'enter')
                    self.assertTrue(entered.wait(1))
                    app.poll()
                    self.assertIn('正在保存', app.message)
                    self.assertNotIn('正常退出重开后生效', '\n'.join(app.build().to_lines()))
                    self.assertNotIn('4', json.loads(path.read_text())['members']['TS5009'])
                finally:
                    release.set()
                wait(lambda: state.pending[0][1].done())
                app.poll()
            self.assertIn('已保存，正常退出重开后生效', app.message)
            self.assertEqual(owner.calls, [('start',)])
            self.assertTrue(app.ts_rows[4]['discovery_only'])
            self.assertEqual(app._ts_keys(), ())
            key(app, 'q')
            app.poll()
            self.assertTrue(state.closed)
            saved = MemberState(path)
            self.assertEqual(saved.member((2, 2)), legacy)
            self.assertEqual(saved.member((2, 4)), dict(reduction_ratio=36, travel_mm_per_output_rev=113.04,
                                                       direction=-1, minimum=-8, maximum=9))
            unknown, _ = fixture(saved, {4: reply(0xA1)})
            self.assertEqual(unknown._ts_keys(), ())
            replacement, _ = fixture(saved, {4: reply(0x10), 2: reply(0x20)})
            self.assertEqual(replacement._ts_keys(), (4,))
            self.assertEqual(replacement.ts_rows[4]['motor_state_profile'], 'pdf_00_10')
            self.assertEqual(replacement.ts_rows[4]['direction'], -1)
            self.assertTrue(replacement.ts_rows[2]['configurable'])
            key(replacement, 'down')
            self.assertEqual(replacement.selected_key, (2, 2))
            key(replacement, 'I')
            self.assertEqual(replacement.editor, '36,113.04,1,-5,6')
            key(replacement, 'esc')
            self.assertTrue(saved.finish())

    def test_failed_save_can_retry_and_old_range_speed_edits_preserve_geometry(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'ts.json'
            state = MemberState(path)
            app, owner = fixture(state, {4: reply(0x30)})
            with patch('lift_bench.state.atomic_write', side_effect=OSError('fsync failed')):
                key(app, 'I')
                for char in '-8,9':
                    key(app, char)
                key(app, 'enter')
                wait(lambda: state.pending[0][1].done())
                app.poll()
            self.assertIn('未确认保存', app.message)
            self.assertNotIn('正常退出重开后生效', app.message)
            self.assertEqual(owner.calls, [('start',)])
            self.assertFalse(path.exists())
            key(app, 'I')
            for char in '-8,9':
                key(app, char)
            key(app, 'enter')
            wait(lambda: state.pending[0][1].done())
            app.poll()
            self.assertIn('已保存，正常退出重开后生效', app.message)
            state.update((2, 4), {'minimum': -10, 'maximum': 10})
            state.update((2, 4), {'speed_mm_s': .5})
            wait(lambda: all(future.done() for _, future in state.pending))
            app.poll()
            self.assertTrue(state.finish())
            self.assertEqual(MemberState(path).member((2, 4)), dict(reduction_ratio=36, travel_mm_per_output_rev=113.04,
                                                                    direction=1, minimum=-10, maximum=10, speed_mm_s=.5))

    def test_malformed_unsupported_and_capacity_cards_are_display_only(self):
        with tempfile.TemporaryDirectory() as temp:
            state = MemberState(Path(temp) / 'ts.json')
            found = {**{node: reply(0x20) for node in (1, 2, 3, 4, 5)},
                     6: reply(0xAA), 7: b'\x9a\x20'}
            app, owner = fixture(state, found, explicit=({'node_id': node} for node in (1, 2, 3, 4)))
            for node, diagnostic in ((5, '超过会话节点上限'), (6, '0x9A 状态不支持'), (7, '0x9A 回包无效')):
                app.ts_cursor = node
                text = '\n'.join(app.build().to_lines())
                self.assertIn(diagnostic, text)
                self.assertNotIn('[I]填写本台参数', text)
                self.assertNotIn('[p]绝对', text)
                key(app, 'I'); key(app, 'b')
                self.assertIsNone(app.ts_edit)
                self.assertEqual(app._ts_keys(), ())
            self.assertEqual(state.revision, 0)
            self.assertEqual(owner.calls, [('start',)])
            self.assertTrue(state.finish())

    def test_schema_1_rejects_partial_geometry_without_discarding_original_document(self):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'ts.json'
            values = dict(minimum=-1, maximum=1, speed_mm_s=.25)
            atomic_write(path, {'schema': 1, 'members': {'TS5009': {'4': values}}})
            state = MemberState(path)
            with self.assertRaisesRegex(ValueError, '同时填写'):
                state.update((2, 4), {'direction': -1})
            with self.assertRaisesRegex(ValueError, '方向必须'):
                state.update((2, 4), {'direction': 1., 'reduction_ratio': 36, 'travel_mm_per_output_rev': 113.04})
            self.assertEqual(state.revision, 0)
            self.assertEqual(state.member((2, 4)), values)
            self.assertEqual(MemberState(path).member((2, 4)), values)
