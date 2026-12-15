"""Range endpoint normalization at the multi UI boundary."""
import unittest
from unittest.mock import MagicMock, patch

from test_multi_ui import fixture, key
from lift_bench.multi_render import page_rows
from lift_bench.multi_abi import A_POSITION_TOLERANCE_MM


class RangeInputTests(unittest.TestCase):
    def test_A_fixed_native_arrival_tolerance_closed_boundaries_and_negative_limits(self):
        self.assertEqual(A_POSITION_TOLERANCE_MM, .01)
        cases = [('-200,0', .0039, True), ('-200,0', .01, True),
                 ('-200,0', .0100000001, False), ('-200,0', -200.01, True),
                 ('-200,0', -200.0100000001, False), ('-1,-0.5', -.49, True),
                 ('-1,-0.5', -.4899999999, False), ('-1,-0.5', -1.01, True),
                 ('-1,-0.5', -1.0100000001, False), ('-200,0', float('nan'), False),
                 ('-200,0', float('inf'), False), ('-200,0', -float('inf'), False)]
        for text, position, accepted in cases:
            with self.subTest(text=text, position=position):
                app, fake = fixture({0: [1], 1: []}, size=(60, 20))
                fake.snapshots[(0, 1)].state.position = position
                app.poll(); key(app, 'l'); app.editor = text
                self.assertIn('A范围边界容差0.01mm', '\n'.join(app.build().to_lines()))
                key(app, 'enter')
                self.assertEqual(bool(fake.ranges), accepted)
                if not accepted:
                    frame = '\n'.join(app.build().to_lines())
                    self.assertIn('全部未提交', frame)
                    self.assertIn('ID1', frame)
                    self.assertIn('边界容差0.01mm', frame)
                    self.assertIn('坐标超出请求区间', frame)

    def test_A4_small_raw_offsets_all_apply_one_outside_blocks_all_B_stays_strict(self):
        for model in (0, 1):
            for outside in (False, True):
                with self.subTest(model=model, outside=outside):
                    app, fake = fixture({model: [1, 2, 3, 4]}, size=(60, 20))
                    app.model = model; app.group_mode = True
                    positions = (.000091552734375, .0039, -.00189208984375, .0101 if outside else .000213623046875)
                    for identity, position in enumerate(positions, 1):
                        fake.snapshots[(model, identity)].state.position = position
                        fake.snapshots[(model, identity)].motion.stationary_observed = 1
                    app.poll(); key(app, 'l'); app.editor = '-200,0'; key(app, 'enter')
                    if model == 0 and not outside:
                        self.assertEqual(fake.ranges, [(0, 1, -200, 0)])
                        for identity in range(1, 5):
                            fake.results[(0, identity, 16)] = (1, 0)
                            fake.configs[(0, identity)].minimum = -200
                            fake.configs[(0, identity)].maximum = 0
                            app.poll()
                        self.assertIsNone(app.bulk)
                        self.assertEqual([row[1] for row in fake.ranges], [1, 2, 3, 4])
                        self.assertEqual([app.members[(0, i)].state.position for i in range(1, 5)], list(positions))
                        self.assertTrue(all(app.effective[(0, i)].maximum == 0 for i in range(1, 5)))
                    else:
                        self.assertEqual(fake.ranges, [])
                        frame = '\n'.join(app.build().to_lines())
                        self.assertIn('全部未提交', frame)
                        self.assertIn('本次请求 [-200,0]', frame)
                        self.assertIn('ID4', frame)
                        self.assertIn('缓存+0.0101' if outside else '缓存+0.0039', frame)
                        self.assertIn('边界容差0.01mm' if model == 0 else '边界容差0度', frame)

    def test_numeric_and_parameter_parser_errors_are_visible_and_do_not_replay(self):
        from test_parameters import fixture as parameter_fixture
        for size in ((60, 20), (60, 24), (80, 24), (128, 36)):
            for kind, text, expected in (('s', 'nan', '请输入有限数值'), ('a', '-1', '须大于零'),
                                         ('c', 'nan', '请输入有限数值'),
                                         ('t', '0,2', '请输入正有限加速度'), ('n', '128', '请输入1..127')):
                with self.subTest(size=size, kind=kind):
                    app, fake = parameter_fixture(multi=True, size=size)
                    key(app, kind); app.editor = text; key(app, 'enter')
                    frame = '\n'.join(app.build().to_lines())
                    self.assertEqual(app.view, 'edit')
                    self.assertEqual(app.editor, text)
                    self.assertIn('全部未提交', frame)
                    self.assertIn(expected, frame)
                    for _ in range(3):
                        key(app, 'enter')
                    self.assertEqual(fake.requests, [])
                    self.assertEqual(fake.ranges, [])
                    self.assertEqual(fake.reviews, [])
                    self.assertEqual(fake.profile_calls, [])
                    self.assertEqual(fake.id_calls, [])

    def test_rejections_are_visible_on_final_grid_at_all_supported_sizes(self):
        for size in ((60, 20), (60, 24), (80, 24), (128, 36)):
            for reason in ('coordinate', 'busy', 'transport', 'parse'):
                with self.subTest(size=size, reason=reason):
                    app, fake = fixture({0: [1, 2, 3, 4], 1: []}, size=size)
                    app.group_mode = True
                    for member in fake.snapshots.values():
                        member.state.position = 0
                    app.poll(); key(app, 'l'); app.editor = '-200,0'
                    if reason == 'coordinate':
                        for identity, position in enumerate((.010091552734375, .013875732421875, .01189208984375, .010213623046875), 1):
                            fake.snapshots[(0, identity)].state.position = position
                        expected = '坐标超出请求区间'
                    elif reason == 'busy':
                        fake.snapshots[(0, 4)].state.busy = 1
                        expected = '仍有在途操作或轨迹'
                    elif reason == 'transport':
                        fake.fault_statuses[(0, 4)].transport_quarantined = 1
                        expected = '通信不可用/状态未知'
                    else:
                        app.editor = '0,0'
                        expected = '请输入两个不同的有限端点'
                    app.poll(); key(app, 'enter')
                    text = '\n'.join(app.build().to_lines())
                    self.assertEqual(app.view, 'edit')
                    self.assertEqual(fake.ranges, [])
                    self.assertIn('全部未提交', text)
                    self.assertIn('输入：'+app.editor, text)
                    self.assertIn(expected, text)
                    if reason != 'parse':
                        self.assertIn('本次请求 [-200,0] mm', text)
                        self.assertIn('ID4', text)
                    if reason == 'coordinate':
                        for identity, position in enumerate((.010091552734375, .013875732421875, .01189208984375, .010213623046875), 1):
                            self.assertIn('ID%d 缓存%+.12gmm' % (identity, position), text)

    def test_rejection_log_and_frame_freeze_exact_validation_cache_and_limits(self):
        app, fake = fixture({0: [1, 2, 3, 4], 1: []}, size=(60, 20))
        app.group_mode = True
        app.logger = MagicMock()
        for member in fake.snapshots.values():
            member.state.position = 0
        fake.snapshots[(0, 4)].state.position = .013875732421875
        app.poll(); key(app, 'l'); app.editor = '0,-200'; key(app, 'enter')
        event = [call.kwargs for call in app.logger.record.call_args_list if call.args[0] == 'bulk_preflight_rejected'][-1]
        self.assertEqual((event['minimum'], event['maximum'], event['input_text']), (-200, 0, '0,-200'))
        observations = event['observations']
        self.assertEqual([r['id'] for r in observations], [1, 2, 3, 4])
        self.assertEqual(observations[-1]['cache_position'], .013875732421875)
        self.assertEqual(observations[-1]['range_boundary_tolerance'], .01)
        self.assertEqual((observations[-1]['effective_minimum'], observations[-1]['effective_maximum']), (-50, 50))
        for field in ('cache_fresh', 'cache_busy', 'cache_online', 'cache_feedback_us', 'cache_velocity',
                      'cache_error', 'cache_trajectory_active', 'cache_stationary_observed', 'cache_transport_quarantined'):
            self.assertIn(field, observations[-1])
        self.assertEqual(event['observation_source'], 'ui_cache_used_for_preflight')
        fake.snapshots[(0, 4)].state.position = -.001
        app.poll()
        frozen = '\n'.join(app.build().to_lines())
        self.assertIn('ID4 缓存+0.0138757324219mm', frozen)
        self.assertEqual(fake.ranges, [])
        # Rendering must consume only the frozen receipt and normal caches.
        with patch.object(fake, 'member_snapshot', side_effect=AssertionError('render IO')):
            self.assertIn('ID4', '\n'.join(app.build().to_lines()))
        key(app, 'backspace')
        self.assertIsNone(app.edit_feedback)
        self.assertNotIn('全部未提交', '\n'.join(app.build().to_lines()))
        key(app, 'esc'); key(app, 'l')
        self.assertIsNone(app.edit_feedback)

    def test_model_busy_outside_selected_subset_retains_editor_and_visible_reason(self):
        app, fake = fixture({0: [1, 4], 1: []}, size=(60, 20))
        app.group_mode = True; app.group_members[0] = {1}
        fake.snapshots[(0, 1)].state.position = 0
        app.poll(); key(app, 'l'); app.editor = '-200,0'
        fake.snapshots[(0, 4)].state.busy = 1
        app.poll(); key(app, 'enter')
        self.assertEqual(app.view, 'edit')
        self.assertEqual(fake.ranges, [])
        self.assertIn('有在途操作', '\n'.join(app.build().to_lines()))
        self.assertIn('全部未提交', '\n'.join(app.build().to_lines()))

    def test_both_orders_and_closed_boundaries_apply_only_selected_member(self):
        for text in ('0,-200', '-200,0'):
            for position in (0, -200):
                with self.subTest(text=text, position=position):
                    app, fake = fixture({0: [1, 4], 1: []})
                    fake.snapshots[(0, 4)].state.position = position
                    app.poll()
                    key(app, 'down')
                    key(app, 'l')
                    app.editor = text
                    rows = '\n'.join(page_rows(app))
                    self.assertIn('端点1,端点2', rows)
                    self.assertIn('排序后范围 [-200, 0] mm；仅本台', rows)
                    key(app, 'enter')
                    self.assertEqual(fake.ranges, [(0, 4, -200, 0)])
                    self.assertEqual(app.effective[(0, 1)].minimum, -50)

    def test_invalid_inputs_and_outside_position_are_rejected(self):
        for text in ('0,0', 'nan,0', '0,inf', '-inf,0', '0,', ',0', '0', '0,1,2'):
            with self.subTest(text=text):
                app, fake = fixture()
                key(app, 'l'); app.editor = text; key(app, 'enter')
                self.assertEqual(fake.ranges, [])
                self.assertEqual(app.view, 'edit')
                self.assertIn('两个不同的有限端点', app.message)
        app, fake = fixture()
        key(app, 'l'); app.editor = '0,-200'; key(app, 'enter')
        self.assertEqual(fake.ranges, [])
        self.assertIn('当前坐标不在新区间', app.message)

    def test_b_requires_fresh_and_stationary_feedback(self):
        app, fake = fixture()
        key(app, 'tab')
        fake.snapshots[(1, 1)].state.position = 0
        fake.snapshots[(1, 1)].state.fresh = 0
        fake.snapshots[(1, 1)].motion.stationary_observed = 1
        app.poll()
        key(app, 'l'); app.editor = '0,-200'; key(app, 'enter')
        self.assertEqual(fake.ranges, [])
        fake.snapshots[(1, 1)].state.fresh = 1
        fake.snapshots[(1, 1)].motion.stationary_observed = 0
        app.poll(); key(app, 'enter')
        self.assertEqual(fake.ranges, [])
        fake.snapshots[(1, 1)].motion.stationary_observed = 1
        app.poll(); key(app, 'enter')
        self.assertEqual(fake.ranges, [(1, 1, -200, 0)])


if __name__ == '__main__':
    unittest.main()
