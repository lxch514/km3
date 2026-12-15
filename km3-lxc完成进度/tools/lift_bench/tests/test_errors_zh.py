"""真实拒绝/完成/异常入口的中文展示，不改变控制动作和原始诊断。"""
import contextlib
import errno
import io
import json
from pathlib import Path
import re
import tempfile
import unittest
from unittest.mock import MagicMock, patch

from lift_bench.errors import (ERRORS, error_text, explain_message, exception_text, device_error_text,
    sdo_abort_text, action_name)
from lift_bench.app import BenchApp
from lift_bench.abi import DEFAULTS, ENABLE, CALIBRATE, REVIEW_REL
from lift_bench import __main__ as cli
from lift_bench.log_summary import summarize
from test_app import FakeBackend
from test_multi_ui import fixture, key


class ErrorVocabularyTests(unittest.TestCase):
    def test_all_actual_common_codes_have_chinese_explanations(self):
        source = (Path(__file__).resolve().parents[3]/'common/include/km3/error_code.hpp').read_text()
        actual = {int(value) for value in re.findall(r'=\s*(\d+)\s*,', source)}
        self.assertEqual(set(ERRORS), actual)
        for code in actual:
            text = error_text(code)
            self.assertIn(str(code), text)
            self.assertRegex(text, '[\u4e00-\u9fff]')
        self.assertIn('请求参数', error_text(1001))
        self.assertIn('配置无效', error_text(4001))
        self.assertIn('控制权', error_text(2006))
        self.assertIn('未知错误（代码2999）', error_text(2999))
        self.assertNotIn('堵转', error_text(2004))
        self.assertNotIn('2312', error_text(2004))

    def test_exception_numbers_require_explicit_error_context(self):
        for raw in ('No such file /tmp/session-2026/file', 'connection to port 4001 failed', 'pid 2004'):
            text = exception_text(RuntimeError(raw))
            self.assertNotIn('错误码', text)
            self.assertNotIn(raw, text)
        self.assertIn('2004', exception_text(RuntimeError('native error code: 2004')))
        self.assertIn('等待超时', exception_text(RuntimeError('rc=2004')))
        self.assertIn('错误码 2004', exception_text(RuntimeError('读取快照失败，错误码 2004')))
        mixed = exception_text(RuntimeError('打开失败：No such file or directory /tmp/motor.so'))
        self.assertIn('打开失败', mixed)
        self.assertIn('/tmp/motor.so', mixed)
        self.assertNotIn('No such file', mixed)
        self.assertIn('同套完整交付包', exception_text(RuntimeError('undefined symbol: missing_export')))

    def test_actual_device_and_sdo_codes_keep_hex_object_and_source(self):
        text = device_error_text(0x2312)
        for part in ('603F', '0x2312', '电机堵转', '暂停并锁轴', '当前状态'):
            self.assertIn(part, text)
        self.assertIn('未知', device_error_text(0xDEAD))
        received = sdo_abort_text(0x06090031, 0x607A, 0, 'RX')
        for part in ('收到设备', '0x06090031', '607A:00', '写入值过大'):
            self.assertIn(part, received)
        sent = sdo_abort_text(0x05040000, 0x6041, 0, 'TX')
        self.assertIn('超时清理', sent)
        self.assertIn('不证明电机拒绝', sent)
        self.assertNotIn('收到设备', sent)


class ErrorEntryTests(unittest.TestCase):
    def test_review_2002_context_does_not_override_admission_or_generic_busy(self):
        for text in ('组审阅失败，错误码2002', '目标检查失败，错误码2002', '目标校验失败，错误码2002'):
            self.assertIn('目标检查未通过；核对静止观测和在途状态，未执行运动', explain_message(text))
        self.assertIn('本次未入队', explain_message('审阅失败但未入队，错误码2002'))
        self.assertIn('通信隔离状态', error_text(2002))

    def test_single_review_completed_busy_reports_check_without_execute(self):
        fake = FakeBackend()
        app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: fake, cols=80, rows=24)
        key(app, 'enter'); app.poll()
        key(app, 'r'); app.editor = '.2'; key(app, 'enter')
        fake.action_results[0][REVIEW_REL] = (1, 2002)
        app.poll()
        self.assertIn('目标检查未通过；核对静止观测和在途状态，未执行运动', app.message)
        self.assertEqual([r[1] for r in fake.requests], [REVIEW_REL])

    def test_multi_review_completed_busy_reports_check_without_execute(self):
        app, fake = fixture()
        key(app, 'r'); app.editor = '.2'; key(app, 'enter')
        fake.finish_review(0, rc=2002)
        app.poll()
        self.assertIn('目标检查未通过；核对静止观测和在途状态，未执行运动', app.message)
        self.assertEqual(fake.executes, [])

    def test_single_busy_rejection_has_action_code_and_no_followup_control(self):
        fake = FakeBackend()
        app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda: fake, cols=80, rows=24)
        key(app, 'enter'); app.poll()
        fake.request_code = 2002
        key(app, 'e')
        for part in ('使能', 'ID1', '2002', '主机事务处理中', '本次未入队'):
            self.assertIn(part, app.message)
        self.assertEqual([r[1] for r in fake.requests], [ENABLE])
        app.poll()
        self.assertEqual(len(fake.requests), 1)
        self.assertEqual(fake.stops, 0)

    def test_multi_unknown_and_timeout_receipts_have_chinese_action_and_original_code(self):
        for result, expected in ((2999, '未知错误'), (2004, '等待超时')):
            app, fake = fixture()
            key(app, 'c'); app.editor = '8'; key(app, 'enter')
            fake.results[(0,1,CALIBRATE)] = (1, result)
            app.poll()
            for part in ('比例标定', str(result), expected):
                self.assertIn(part, app.message)
            self.assertEqual(len(fake.requests), 1)
            self.assertEqual(fake.requests[0][2], CALIBRATE)
            app.poll()
            self.assertEqual(len(fake.requests), 1)

    def test_motion_timeout_not_device_alarm_and_floor_preserves_stop_keys(self):
        app, fake = fixture()
        key(app, 'r'); app.editor = '.2'; key(app, 'enter')
        fake.finish_review(0); app.poll(); key(app, 'y')
        group = fake.groups[0]
        group.completed_ticket = group.review_ticket
        group.execute_active = group.review_ready = 0
        group.error = 2004
        fake.snapshots[(0,1)].phase = 3
        fake.snapshots[(0,1)].state.error = 2004
        fake.configs[(0,1)].motion_timed_out = 1
        app.poll()
        for part in ('2004', '到位超时或完成未确认', '检查电机报警及行程', '!仅确认主机提示'):
            self.assertIn(part, app.message)
        self.assertNotIn('2312', app.message)
        for cols, rows in ((80,24), (60,20), (39,10)):
            app.cols, app.rows = cols, rows
            text = '\n'.join(app.build().to_lines())
            for part in ('2004', '空格', 'q'):
                self.assertIn(part, text)
        self.assertEqual(len(fake.executes), 1)
        self.assertEqual(fake.requests, [])

    def test_english_cleanup_exception_retains_owner_and_structured_detail(self):
        app, fake = fixture()
        fake.destroy = MagicMock(side_effect=OSError(errno.ENOENT, 'No such file or directory', '/tmp/missing.so'))
        app.exiting = True
        app._finish_multi_close(); app.pool.shutdown(wait=True); app._collect_multi_task()
        self.assertIs(app.backend, fake)
        self.assertTrue(app.cleanup_failed)
        self.assertFalse(app.exit_ready)
        self.assertIn('文件或依赖不存在', app.message)
        self.assertIn('q 重试清理', app.message)
        self.assertNotIn('No such file', app.message)
        self.assertIn('No such file', app.diagnostic_records[-1]['raw_detail'])
        self.assertEqual(fake.requests, [])
        self.assertEqual(fake.stops, 0)

    def test_cli_missing_library_is_chinese_and_raw_cause_is_logged(self):
        with tempfile.TemporaryDirectory() as directory:
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = cli.main(['--mock', '--demo', '--library', '/missing/library.so', '--log-root', directory])
            self.assertEqual(code, 1)
            self.assertIn('同套完整交付包', err.getvalue())
            self.assertNotIn('cannot open shared object', err.getvalue())
            record = json.loads(next(Path(directory).glob('*/startup-diagnostic.json')).read_text())
            self.assertIn('cannot open shared object', record['cause_raw_detail'])

    def test_cli_argparse_errors_are_chinese_and_never_load(self):
        for flags in (['--rows'], ['--rows', 'word'], ['--mock-discovery', 'invalid'], ['--unknown']):
            out = io.StringIO()
            with contextlib.redirect_stderr(out), patch('lift_bench.abi.C.CDLL') as lib, self.assertRaises(SystemExit) as raised:
                cli.main(flags)
            self.assertEqual(raised.exception.code, 2)
            self.assertIn('错误：', out.getvalue())
            self.assertNotRegex(out.getvalue(), r'expected|invalid|unrecognized|usage:')
            lib.assert_not_called()

    def test_summary_explains_actual_codes_without_guessing_603f(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'ui-events.jsonl'
            path.write_text(json.dumps(dict(event='execute_finished', result=2004, model=0, id=7, action=8))+'\n')
            text = summarize(directory)
            for part in ('2004', '执行目标', '到位超时', '"model": 0', '"id": 7'):
                self.assertIn(part, text)
            self.assertNotIn('2312', text)

    def test_summary_latest_uses_native_and_ui_monotonic_time_across_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/'ui-events.jsonl').write_text(json.dumps(dict(event='zero_finished', mono_ns=9000000, result=0, message='最新UI终态'))+'\n')
            for model, rows in (('A', [dict(event='操作完成', mono_us=8000, result=2004, action=10, message='较新A终态')]),
                                ('B', [dict(event='操作完成', mono_us=1000, result=2001, action=15, message='旧B终态'),
                                       dict(event='zero_finished', result=2999, message='无时间旧终态')])):
                path = root/model/'operations.jsonl'; path.parent.mkdir(); path.write_text('\n'.join(json.dumps(r) for r in rows)+'\n')
            text = summarize(directory)
            last = next(line for line in text.splitlines() if line.startswith('最近结果:'))
            zero = next(line for line in text.splitlines() if line.startswith('机械零最近事件:'))
            self.assertIn('最新UI终态', last)
            self.assertIn('最新UI终态', zero)
            (root/'ui-events.jsonl').unlink()
            text = summarize(directory)
            self.assertIn('较新A终态', next(line for line in text.splitlines() if line.startswith('最近结果:')))


if __name__ == '__main__':
    unittest.main()
