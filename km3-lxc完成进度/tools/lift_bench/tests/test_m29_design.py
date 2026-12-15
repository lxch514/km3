"""Approved M29 v2: cache truth, stable objects, floor and user authority."""
import ctypes as C
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from lift_bench.abi import Backend, DEFAULTS, NativePositionState, Config, arrival_timeout_ms
from lift_bench.multi_abi import MultiBackend, MultiConfig
from test_multi_ui import fixture, key
from test_speed_units import capable_library
import test_direct_motion
from tui import _display_width


class M29DesignTests(unittest.TestCase):
    def frame(self, app):
        with patch.dict(os.environ, {'NO_COLOR':'1'}):
            lines = app.build().to_lines()
            self.assertEqual([_display_width(line) for line in lines], [app.cols]*app.rows)
            self.assertNotRegex(''.join(app.render_frame(None,lines)), r'\x1b\[[0-9;]*m')
            return lines

    def test_all_sizes_keep_eight_motors_object_target_actions_and_result(self):
        for size in ((120,32),(80,24),(60,24),(60,20)):
            app,fake=fixture(ids={0:[1,2,3,4],1:[1,2,3,4]},size=size)
            key(app,'tab');key(app,'down')
            app.motion_targets[(1,2)]=dict(absolute=20.5,value=20.5,relative=False,state='执行已提交')
            app.message='B / ID2 目标已受理；尚未确认到位'
            lines=self.frame(app);text='\n'.join(lines)
            for model in 'AB':
                for ident in range(1,5):
                    self.assertIn('%s / ID%d' % (model,ident),text)
            for required in ('原生位置','目标','20.5','[p]','[r]','[f]','[b]','[e]','[d]','[v]','[m]'):
                self.assertIn(required,text)
            self.assertIn(app.message,lines[-2]);self.assertIn('空格',lines[-1]);self.assertIn('q',lines[-1])
            self.assertNotIn('主机忙',text);self.assertNotIn('[n]',text)
            self.assertIn('度/s  执行中',text)
            self.assertIn('mm/s  保持',text)
            first=5 if size==(120,32) else 2
            self.assertNotIn('未确认', '\n'.join(lines[first:first+8]))
            if size!=(120,32):self.assertEqual(text.count('[P]'),1)
            if size==(120,32):
                self.assertIn('B / ID2',lines[15])
                for col,label in ((0,'位置'),(40,'参数'),(86,'设备操作')):
                    self.assertIn(label,lines[17])
                self.assertIn('[l]',lines[19]);self.assertIn('[a]',lines[20])
                self.assertIn('500',lines[21]);self.assertIn('0.2',lines[22])
            key(app,'P');params='\n'.join(self.frame(app))
            for required in ('Kp','500','Kd','0.2','范围','步长'):
                self.assertIn(required,params)
            key(app,'esc');self.assertEqual(app.view,'main')

    def test_native_cache_and_missing_or_old_values_never_use_ui_examples(self):
        app,fake=fixture(size=(120,32));key(app,'tab')
        app.settings['kp']=3;app.settings['kd']=1
        text='\n'.join(self.frame(app))
        self.assertIn('Kp        500',text);self.assertIn('Kd        0.2',text)
        fake.position_cache[(1,1)].valid=0;app.poll()
        self.assertIn('缓存未知','\n'.join(self.frame(app)))
        state=fake.snapshots[(1,1)].state
        state.feedback_us=1;state.online=state.fresh=0;state.position=20.25
        app.poll();text='\n'.join(self.frame(app))
        self.assertIn('旧20.25',text);self.assertIn('上次 20.2500',text)
        state.feedback_us=0;app.poll()
        self.assertIn('-- 度','\n'.join(self.frame(app)))

    def test_selection_crosses_models_and_capacity_uses_viewport(self):
        app,fake=fixture(ids={0:list(range(1,9)),1:list(range(1,7))},size=(60,20))
        for _ in range(13):key(app,'down')
        self.assertEqual(app.selected_key,(1,6))
        lines=self.frame(app);self.assertIn('B / ID6','\n'.join(lines));self.assertGreater(app.table_start,0)
        self.assertIn('14',lines[10])
        for _ in range(50):app.poll()
        self.assertEqual(app.selected_key,(1,6))
        key(app,'down');self.assertEqual(app.selected_key,(0,1))

    def test_input_digits_and_switch_keys_keep_frozen_identity_and_single_enter(self):
        app,fake=fixture(ids={0:[1,2],1:[1,2]},size=(60,20))
        key(app,'p')
        for char in '12':key(app,char)
        self.assertEqual((app.selected_key,app.edit_key,app.editor),((0,1),(0,1),'12'))
        for char in ('tab','up','down','i','?'):key(app,char)
        self.assertEqual((app.edit_key,app.selected_key,app.view),((0,1),(0,1),'edit'))
        self.assertIn('A / ID2','\n'.join(self.frame(app)))
        key(app,'enter');self.assertEqual(len(fake.reviews),1)
        fake.finish_review(0);app.poll()
        self.assertEqual(fake.executes,[(0,1)])
        for _ in range(5):key(app,'enter');key(app,'y');app.poll()
        self.assertEqual(fake.executes,[(0,1)])

    def test_b_speed_has_no_command_or_mutation_in_multi_and_legacy(self):
        app,fake=fixture();key(app,'tab')
        before=dict(app.speeds);key(app,'s')
        self.assertEqual(app.view,'main');self.assertEqual(app.speeds,before)
        self.assertIn('不提供限速',app.message);self.assertFalse(fake.requests)
        single,backend=test_direct_motion.DirectSingleTests().make();single.axis=1
        key(single,'s');self.assertNotEqual(single.view,'edit')
        single._set_speed(12)
        self.assertEqual(single.speed[1],1);self.assertFalse(backend.requests)
        self.assertIn('不提供限速',single.message)

    def test_resize_revokes_unexecuted_motion_but_never_sends_disable(self):
        app,fake=fixture();key(app,'r');app.editor='2';key(app,'enter')
        app.cols,app.rows=59,19;fake.finish_review(0);app.poll()
        self.assertFalse(fake.executes);self.assertFalse(fake.requests)
        for char in ('e','m','p','y'):key(app,char)
        self.assertFalse(fake.requests)
        app.cols,app.rows=60,20
        self.assertIn('q','\n'.join(self.frame(app)))
        key(app,'m');app.cols=38;key(app,'y')
        self.assertEqual(fake.requests,[(0,1,10,0,1.,2)])
        key(app,' ');self.assertEqual(fake.stops,1)

    def test_native_rejection_keeps_number_and_chinese_reason_without_retry(self):
        app,fake=fixture();key(app,'tab');key(app,'p');app.editor='30';key(app,'enter')
        cache=fake.position_cache[(1,1)]
        cache.rejection_reason=1;cache.predicted_nm=25;cache.torque_limit_nm=2.1
        fake.finish_review(1,2005);app.poll()
        self.assertEqual(app.view,'edit');self.assertEqual(float(app.editor),30)
        self.assertIn('预测扭矩',app.message);self.assertIn('2.1',app.message)
        self.assertIn('B / ID1',app.message)
        for _ in range(5):app.poll()
        self.assertFalse(fake.executes);self.assertEqual(len(fake.reviews),1)

    def test_group_enter_each_member_result_and_poll_does_not_erase_last_action(self):
        app,fake=fixture();key(app,'g')
        key(app,'p');app.editor='2';key(app,'enter')
        self.assertEqual(len(fake.reviews),1)
        key(app,'R');fake.finish_review(0);app.poll()
        self.assertEqual(fake.executes,[(0,1)])
        fake.groups[0].execute_active=0
        fake.snapshots[(0,1)].phase=2;fake.snapshots[(0,7)].phase=4
        app.poll()
        self.assertIn('完成已确认',app.receipts[(0,1)])
        self.assertIn('结果未知',app.receipts[(0,7)])
        app.message='用户动作结果保持'
        for _ in range(20):app.poll()
        self.assertEqual(app.message,'用户动作结果保持')

    def test_execute_exception_consumes_authority_and_preserves_native_owner(self):
        app,fake=fixture();key(app,'p');app.editor='2';key(app,'enter')
        def raising(*args):raise RuntimeError('测试调用异常')
        fake.execute=raising;fake.finish_review(0);app.poll()
        self.assertIs(app.backend,fake);self.assertTrue(app.native_fault)
        self.assertIsNone(app.review_state);self.assertEqual(fake.destroys,0)
        for _ in range(3):key(app,'enter');key(app,'y');app.poll()
        self.assertEqual(fake.destroys,0)


class NativePositionBindingTests(unittest.TestCase):
    def test_marker_and_all_functions_checked_before_any_create(self):
        names=('km3_lift_bench_native_position_abi_version','km3_lift_bench_create_native_position',
               'km3_lift_multi_create_native_position','km3_lift_bench_native_position','km3_lift_multi_native_position')
        for absent in (*names,'wrong_version'):
            for multi in (False,True):
                lib=capable_library()
                if absent=='wrong_version':lib.km3_lift_bench_native_position_abi_version.return_value=2
                else:delattr(lib,absent)
                with self.subTest(absent=absent,multi=multi),patch('lift_bench.abi.C.CDLL',return_value=lib):
                    with self.assertRaisesRegex(RuntimeError,'原生位置'):
                        if multi:
                            MultiBackend('/mock/lib.so',dict(DEFAULTS),{0:[dict(id=1,scale=4,minimum=-50,maximum=50)]},'/tmp',mock=True)
                        else:Backend('/mock/lib.so',dict(DEFAULTS),'/tmp',mock=True)
                    lib.km3_lift_bench_create.assert_not_called();lib.km3_lift_multi_create.assert_not_called()
                    for name in names[1:3]:
                        if name!=absent:getattr(lib,name).assert_not_called()

    def test_timeout_and_pod_contract(self):
        self.assertEqual((C.sizeof(NativePositionState),C.sizeof(Config),C.sizeof(MultiConfig)),(104,1704,2176))
        for value in (-1,0,999,600001,True,30000.0):
            with self.assertRaises(ValueError):arrival_timeout_ms(dict(b_arrival_timeout_ms=value))
        self.assertEqual(arrival_timeout_ms({}),30000)
        for value in (1000,600000):self.assertEqual(arrival_timeout_ms({'b_arrival_timeout_ms':value}),value)


if __name__=='__main__':unittest.main()
