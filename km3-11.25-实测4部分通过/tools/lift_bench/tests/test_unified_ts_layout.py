"""Offline checks for TS display cell spacing and compact layout."""
import unittest
from unittest.mock import patch

from hwtui.tui import _display_width
from lift_bench.unified_render import _number, page_lines, ts_status
import test_unified as fixtures


class TsLayoutTests(unittest.TestCase):
    def setUp(self):
        self.fixture = fixtures.UiTests('runTest')
        self.app, self.owner = self.fixture.app()
        self.addCleanup(self.fixture.doCleanups)
        self.app.view = 'main'
        row = self.app.ts_rows[1]
        row.update(configuration_only=False, output_position_mm=-11.122222222222224, output_speed_mm_s=-11.122222222222224,
                   cumulative_raw=1, motion_target_mm=0.0)
        row['samples'] = {c: {'valid': True, 'received_mono_us': 10_000_000}
                          for c in ('0x92', '0x9C', '0x9A', '0x8C')}
        self.app.view_clock = lambda: 10.

    def test_sizes_and_columns(self):
        for rows, cols in ((20, 60), (24, 80), (32, 120), (40, 120), (32, 140), (40, 140)):
            with self.subTest(rows=rows, cols=cols):
                self.app.rows, self.app.cols = rows, cols
                lines = self.app.build().to_lines()
                self.assertEqual(len(lines), rows)
                self.assertTrue(all(_display_width(line) == cols for line in lines))
                line = next(line for line in lines if 'TS5009 ID1' in line and '-11.122' in line)
                self.assertIn('-11.122mm', line)
                self.assertIn('-11.122mm/s', line)
                self.assertRegex(line, r'mm\s+\| -11\.122mm/s\s+\|')
                header = next(x for x in lines if '型号 / ID' in x)
                rule = next(x for x in lines if x.lstrip().startswith('+--'))
                self.assertEqual([_display_width(header[:i]) for i, c in enumerate(header) if c == '|'],
                                 [_display_width(line[:i]) for i, c in enumerate(line) if c == '|'])
                self.assertEqual([_display_width(rule[:i]) for i, c in enumerate(rule) if c == '+'],
                                 [_display_width(line[:i]) for i, c in enumerate(line) if c == '|'])
                text = '\n'.join(lines)
                if cols >= 120:
                    self.assertIn('位置目标', text)
                    self.assertRegex(line, r'抱闸:未知\s+\| 0mm\s+\|')
                for label in ('目标 0mm', '[v]手动清错', '[m]机械零', '[z]会话零', '[b]切换抱闸', '空格全停'):
                    self.assertIn(label, text)
                self.assertNotIn('停止等待当前原生调用返回', text)

    def test_ts_only_controls_and_help_do_not_advertise_other_models(self):
        self.app.rows, self.app.cols = 20, 60
        text = '\n'.join(self.app.build().to_lines())
        for removed in ('[a]步长', '[f]正向', '[b]反向', '[B]抱闸', '[e]使能', '[d]失能'):
            self.assertNotIn(removed, text)
        fixtures.key(self.app, 'g')
        self.assertIn('组内已选 2 台：1,3', '\n'.join(self.app.build().to_lines()))
        fixtures.key(self.app, '?')
        help_text = ''.join(page_lines(self.app)).replace(' ', '')
        for label in ('s设位置速度mm/s', '切换当前台或选中组的抱闸', '全部已刹住才释放', '0x9B', '0x19'):
            self.assertIn(label, help_text)
        for absent in ('PMMP', 'P65MAX-S', '点动', '步长', 'Kp', 'D采集'):
            self.assertNotIn(absent, help_text)

    def test_explicit_range_shows_exact_request_and_hides_legacy_caps(self):
        self.app.rows, self.app.cols = 20, 60
        self.app.ts_rows[1].update(range_min_mm=-99.99992888888889, range_max_mm=99.99992888888889,
                                   range_requested_min_mm=-100., range_requested_max_mm=100.,
                                   range_controls_travel=True, origin_mm=2., physical_position_mm=1.5,
                                   max_relative_mm=1.57, configuration=dict(jog_max_raw=18000,
                                                                            cumulative_max_raw=36000))
        main = '\n'.join(self.app.build().to_lines())
        self.assertIn('[l]设范围',main)
        self.assertIn('物理软件范围 -100 至 100 mm',main)
        self.assertNotIn('相对上限',main)
        self.assertNotIn('99.999928',main)
        fixtures.key(self.app,'l')
        prompt = '\n'.join(self.app.build().to_lines())
        self.assertEqual(self.app.editor,'-100,100')
        self.assertIn('-100,100',prompt)
        self.assertIn('物理反馈 ID1 1.5 mm',prompt)
        self.assertIn('Esc取消',prompt)
        fixtures.key(self.app,'esc'); fixtures.key(self.app,'P')
        params = '\n'.join(page_lines(self.app))
        self.assertIn('请求物理软件范围: -100 至 100 mm',params)
        self.assertIn('有效物理范围（原生量化）: 约 -99.999929 至 99.999929 mm',params)
        self.assertIn('绝对/相对目标：受物理范围限制',params)
        self.assertIn('z 不平移范围',params)
        self.assertIn('当前物理位置: 1.5 mm',params)
        for cap in ('1.57', '单次上限raw', '累计上限raw', '99.99992888888889'):
            self.assertNotIn(cap,params)
        fixtures.key(self.app,'esc'); fixtures.key(self.app,'i')
        self.assertNotIn('1.57','\n'.join(page_lines(self.app)))

    def test_no_explicit_range_reports_fallback_and_fine_requests_remain_exact(self):
        self.app.rows, self.app.cols = 20, 60
        row = self.app.ts_rows[1]
        row.update(range_requested_min_mm=None, range_requested_max_mm=None, range_controls_travel=False,
                   max_relative_mm=1.57, configuration=dict(jog_max_raw=18000, cumulative_max_raw=36000))
        main = '\n'.join(self.app.build().to_lines())
        self.assertIn('未设范围；相对上限 1.57 mm',main)
        fixtures.key(self.app,'P')
        params = '\n'.join(page_lines(self.app))
        self.assertIn('单次相对位移上限: 1.57 mm',params)
        self.assertIn('单次上限raw: 18000',params)
        self.assertIn('累计上限raw: 36000',params)
        fixtures.key(self.app,'esc')
        row.update(range_requested_min_mm=-1.0000000000000002, range_requested_max_mm=2.1250000005,
                   range_controls_travel=True)
        self.assertIn('-1.0000000000000002 至 2.1250000005 mm','\n'.join(self.app.build().to_lines()))
        fixtures.key(self.app,'l')
        self.assertEqual(self.app.editor,'-1.0000000000000002,2.1250000005')

    def test_startup_message_only_replaced_after_fresh_feedback(self):
        self.app.message = 'TS5009 等待会话；无 A/B USB 访问'
        self.assertIn('已收到位置反馈', '\n'.join(self.app.build().to_lines()))
        self.app.message = '动作结果：失败'
        self.assertIn('动作结果：失败', '\n'.join(self.app.build().to_lines()))
        self.app.message = 'TS5009 等待会话；无 A/B USB 访问'
        self.app.view_clock = lambda: 20.
        self.assertIn('等待会话', '\n'.join(self.app.build().to_lines()))

    def test_debug_headings_and_compact_columns(self):
        self.app.debug_mode = True
        for cols in (60, 120):
            self.app.cols, self.app.rows = cols, 40
            lines = self.app.build().to_lines()
            header = next(line for line in lines if '请求目标' in line)
            for label in ('请求目标', '反馈位置', 'Kp/Kd'):
                self.assertIn(label, header)
            self.assertNotIn('~', header)
            self.assertIn('误差' if cols == 60 else '反馈-请求', header)

    def test_dashboard_regions_hold_wrapped_result_alert_and_recent_events(self):
        first = 'ID1 已请求使能；仍需反馈确认'
        result = 'ID1 动作结果：' + '混合文字 can1/0x19 ' * 6 + '请确认末行'
        with patch('lift_bench.unified_app.time.strftime', side_effect=('10:22:01', '10:22:07')):
            self.app._say(first)
            self.app._say(result)
            self.app._say(result)  # same polled notice is not a third event
        self.app.ts_error = '采集失败；仍显示最近操作结果'
        self.app.message = self.app.ts_error  # persistent alert assignment must not mask the last receipt
        for rows, cols in ((20, 60), (24, 80), (32, 120), (40, 120), (32, 140), (40, 140)):
            with self.subTest(rows=rows, cols=cols):
                self.app.rows, self.app.cols = rows, cols
                lines = self.app.build().to_lines()
                field, keys, alert, recent, history, select, stop = [
                    next(i for i, line in enumerate(lines) if label in line) for label in
                    ('所选反馈', '操作按键', '持续异常', '最近结果', '会话日志', '选择  上下', '安全  空格')
                ]
                self.assertLess(field, keys)
                self.assertLess(keys, alert)
                self.assertLess(alert, recent)
                self.assertLess(recent+2, history)
                self.assertLess(history, select)
                self.assertEqual(select+1, stop)
                self.assertTrue(all(lines[i].startswith('  [ ') for i in (field, keys, recent, history)))
                self.assertFalse(any('|' in line or line.lstrip().startswith(('+', '--'))
                                     for line in lines[field:stop+1]))
                if cols >= 120:
                    for index in (field, keys, alert, recent, history, select):
                        self.assertEqual(lines[index-1].strip(), '')
                result_lines = [line[2:].rstrip() for line in lines[recent+1:history] if line.strip()]
                if cols >= 80:
                    self.assertEqual(''.join(result_lines).replace(' ', ''), result.replace(' ', ''))
                    self.assertEqual([line.strip()[:8] for line in lines[history+1:select] if line.strip()],
                                     ['10:22:01', '10:22:07'])
                else:
                    self.assertTrue(result_lines[0].startswith('ID1 动作结果：'))
                    self.assertIn('[L]', lines[history])

    def test_history_wraps_and_scrolls_without_submitting_keys(self):
        self.app.rows, self.app.cols = 20, 60
        for i in range(25):
            self.app._say('ID1 操作%d；%s' % (i, 'XY中间' * 9))
        fixtures.key(self.app, 'L')
        newest = self.app.build().to_lines()
        history_text = '\n'.join(newest[3:-2])
        self.assertNotIn('操作0；', history_text)
        self.assertRegex(history_text, r'\d{2}:\d{2}:\d{2}  ID1 操作24；')
        self.assertTrue(any(line.startswith(' '*12+'XY') or line.startswith(' '*12+'中')
                            for line in newest[3:-2]))
        fixtures.key(self.app, 'home')
        oldest = self.app.build().to_lines()
        self.assertIn('操作0；', oldest[3])
        fixtures.key(self.app, 'pgdn')
        self.assertNotEqual(oldest[3:-2], self.app.build().to_lines()[3:-2])
        fixtures.key(self.app, 'end')
        self.assertEqual(newest, self.app.build().to_lines())
        before = list(self.owner.calls)
        for name in ('e', 'm', 'B', 'enter'):
            fixtures.key(self.app, name)
        self.assertEqual(self.owner.calls, before)
        fixtures.key(self.app, ' ')
        self.assertEqual(self.owner.calls[-1], ('stop', None))
        self.assertEqual(self.app.view, 'main')
        fixtures.key(self.app, 'f1')
        self.assertEqual(self.app.view, 'help')
        self.assertIn('全局按键', self.app.build().to_lines()[3])
        fixtures.key(self.app, 'pgdn')
        self.assertGreater(self.app.page_scroll, 0)
        fixtures.key(self.app, 'q')
        self.assertEqual(self.owner.calls[-1], ('close',))

    def test_actor_burst_enters_history_once(self):
        self.owner.published = lambda: ({'nodes': []}, '', ['收到回执 A', '收到回执 B'])
        self.app.poll()
        self.app.poll()
        self.assertEqual([message for _, message in self.app.session_history], ['收到回执 A', '收到回执 B'])
        self.owner.published = lambda: ({'nodes': []}, '', ['收到回执 B', '收到回执 C'])
        self.app.poll()
        fixtures.key(self.app, 'down')
        self.assertEqual([message for _, message in self.app.session_history],
                         ['收到回执 A', '收到回执 B', '收到回执 C'])

    def test_ab_history_invalidates_review_and_leaves_confirm_intact(self):
        app, owner = self.fixture.app((0, 1, 2), True)
        backend = app.backend
        fixtures.key(app, 'r')
        app.editor = '1'
        fixtures.key(app, 'enter')
        self.assertEqual(app.view, 'review_wait')
        self.assertIsNotNone(app.review_state)
        fixtures.key(app, 'L')
        self.assertEqual(app.view, 'history')
        self.assertIsNone(app.review_state)
        self.assertEqual(backend.invalidations[-2:], [0, 1])
        self.assertEqual(backend.requests, [])
        self.assertEqual(backend.executes, [])
        fixtures.key(app, 'esc')
        self.assertEqual(app.view, 'main')
        app.view = 'confirm'
        fixtures.key(app, 'L')
        self.assertEqual(app.view, 'confirm')

    def test_80_columns_show_target_and_state(self):
        self.app.cols, self.app.rows = 80, 24
        self.app.ts_rows[1].update(motor_state_label='开启', brake='释放')
        text = '\n'.join(self.app.build().to_lines())
        self.assertIn('位置目标', text)
        self.assertIn('开启/闸:释放', text)

    def test_mechanical_confirmation_and_unknown_state(self):
        self.app.rows, self.app.cols = 20, 60
        self.app.ts_edit = ('m', (1,))
        self.app.view = 'edit'
        self.app.debug_mode = True
        self.app.ts_error = '采集失败；状态未知'
        self.app._say('ID1 上一次动作：' + '等待反馈 can1 ' * 9)
        text = '\n'.join(self.app.build().to_lines())
        for label in ('节点 1', 'Enter确认 Esc取消', '停稳且抱闸', '人工重新上电',
                      '毫米范围数值保留', '重新上电后以新零点为基准',
                      '持续异常', '最近结果', '会话日志', '空格全停'):
            self.assertIn(label, text)
        self.assertEqual(ts_status(self.app, {'mechanical_zero_attempted': True}), '零点写入待核实')
        self.assertEqual(ts_status(self.app, {'mechanical_zero_pending': True}), '待重新上电')

    def test_diagnostics_and_fresh_fault(self):
        row = self.app.ts_rows[1]
        row.update(device_fault=True, error_state=4, error_state_hex='0x04',
                   motor_state_hex='0x10', brake='刹住')
        self.assertIn('0x04 [v]', ts_status(self.app, row))
        self.app.view_clock = lambda: 20.
        self.assertNotIn('[v]', ts_status(self.app, row))
        self.app.view_clock = lambda: 10.
        self.app.model = 2
        self.app.ts_cursor = 1
        self.app.view = 'diagnostics'
        self.app.ts_snapshot['last_action'] = {'node_id': 2, 'action_seq': 7, 'error': 99}
        text = '\n'.join(self.app.build().to_lines())
        self.assertIn('0x04', text)
        self.assertIn('无可归属记录', text)
        self.assertNotIn('错误:99', text)
        self.app.ts_snapshot['last_action']['node_id'] = 1
        text = '\n'.join(self.app.build().to_lines())
        self.assertIn('错误:原生操作错误（代码 99）', text)

    def test_invalid_numbers_do_not_render_nonfinite(self):
        for value in (float('nan'), float('inf'), float('-inf'), None, '1'):
            self.assertEqual(_number(value), '--')


if __name__ == '__main__':
    unittest.main()


class ZeroRxDiagnosticTests(unittest.TestCase):
    def test_uncertain_frames_and_no_candidate(self):
        from lift_bench.unified_render import _zero_rx_diagnostic
        receipt = {'action': 4, 'node_id': 1, 'write_attempted': True, 'reply_confirmed': False}
        context = {'owner_zero_diagnostic': {'receipt': receipt, 'tx_audit': {'mechanical_zero_rx': {'records': []}}}}
        self.assertIn('未捕获', ' '.join(_zero_rx_diagnostic(context, 1)))
        records = context['owner_zero_diagnostic']['tx_audit']['mechanical_zero_rx']['records']
        records.append({'request_id': 321, 'id': 321, 'id_hex': '0x141', 'hex': '19 00 00 00 00 00 00 00'})
        self.assertIn('来源未知', ' '.join(_zero_rx_diagnostic(context, 1)))
        records[0]['rx_origin'] = 'local_host'
        self.assertIn('已确认本机回显', ' '.join(_zero_rx_diagnostic(context, 1)))
        records[0]['rx_origin'] = 'bus'
        self.assertIn('接收来源: 总线', ' '.join(_zero_rx_diagnostic(context, 1)))
        receipt.update(reply_confirmed=True, reply_layout='bus_identical')
        self.assertIn('总线同形回包', ' '.join(_zero_rx_diagnostic(context, 1)))
        receipt['reply_confirmed'] = False
        records[0]['hex'] = '19 00 00 01 1D B2 00 00'
        result = ' '.join(_zero_rx_diagnostic(context, 1))
        self.assertIn('布局异常', result)
        self.assertIn('0x141', result)
        self.assertIn('19 00 00 01 1D B2 00 00', result)
        self.assertEqual(_zero_rx_diagnostic(context, 3), [])
