"""M26设备活动报错、动作5专属清错回执及通信owner与连接状态。"""
import ctypes as C
import json
import os
from concurrent.futures import Future
from pathlib import Path
import shutil
import tempfile
import time
import unittest
from unittest.mock import MagicMock, patch

from lift_bench.abi import Backend, DEFAULTS, FaultStatus, RESET, ENABLE, MOCK_FAULT, EXECUTE, REVIEW_REL
from lift_bench.multi_abi import MultiBackend
from lift_bench.app import BenchApp
from lift_bench.errors import fault_summary, p65_fault_text
from lift_bench.render_views import detail, action_rows
from lift_bench.multi_render import confirmation_rows, member_rows
from test_app import FakeBackend
from test_multi_ui import fixture, key
from test_speed_units import capable_library


class FaultCacheAbiTests(unittest.TestCase):
    def test_frozen_layout_and_cache_queries_do_not_submit_commands(self):
        self.assertEqual(C.sizeof(FaultStatus), 64)
        self.assertEqual(FaultStatus.feedback_us.offset, 56)
        for cls in (Backend, MultiBackend):
            backend = cls.__new__(cls)
            backend.library, backend.handle = capable_library(), 123
            name = 'km3_lift_multi_fault_status' if cls is MultiBackend else 'km3_lift_bench_fault_status'
            def query(*args):
                status = C.cast(args[-1], C.POINTER(FaultStatus)).contents
                self.assertEqual((status.size, status.abi_version), (64, 1))
                status.valid, status.fresh, status.warning = 1,1,1
                status.last_device_error, status.active_alarm = 0x2312,1
                return 0
            getattr(backend.library, name).side_effect = query
            result = backend.fault_status(0,7) if cls is MultiBackend else backend.fault_status(0)
            self.assertEqual((result.warning,result.last_device_error,result.active_alarm),(1,0x2312,1))
            backend.library.km3_lift_bench_request.assert_not_called()
            backend.library.km3_lift_multi_request.assert_not_called()

    def test_missing_fault_marker_or_queries_rejects_before_create(self):
        for cls in (Backend, MultiBackend):
            for missing in ('km3_lift_bench_fault_status_abi_version','km3_lift_bench_fault_status','km3_lift_multi_fault_status','wrong_version'):
                with self.subTest(cls=cls.__name__,missing=missing):
                    library = capable_library()
                    if missing == 'wrong_version': library.km3_lift_bench_fault_status_abi_version.return_value = 2
                    else: delattr(library, missing)
                    backend = cls.__new__(cls); backend.handle=789
                    with patch('lift_bench.abi.C.CDLL',return_value=library), self.assertRaisesRegex(RuntimeError,'同套完整交付包'):
                        if cls is Backend: cls.__init__(backend,'/mock/lib.so',dict(DEFAULTS),'/tmp',mock=True)
                        else: cls.__init__(backend,'/mock/lib.so',dict(DEFAULTS),{0:[dict(id=1,scale=4,minimum=-50,maximum=50)]},'/tmp',mock=True)
                    self.assertEqual(backend.handle,789)
                    library.km3_lift_bench_create.assert_not_called()
                    library.km3_lift_multi_create.assert_not_called()


class ManualClearTests(unittest.TestCase):
    def single(self):
        fake = FakeBackend()
        app = BenchApp(dict(DEFAULTS,node_a=1,joint_b=1),lambda:fake,cols=60,rows=20)
        key(app,'enter');app.poll()
        return app,fake

    def alarm_a(self,fault):
        fault.valid=fault.fresh=fault.warning=fault.active_alarm=fault.motion_blocked=1
        fault.device_fault=0;fault.statusword=0x02B7
        fault.error_register=4;fault.last_device_error=0x2312

    def test_warning_without_fault_is_visible_and_normal_enable_does_not_clear(self):
        app,fake=self.single();self.alarm_a(fake.fault_statuses[0]);app.poll()
        self.assertEqual(fake.snapshots[0].fault,0)
        frame='\n'.join(app.build().to_lines())
        for text in ('活动报警','0x2312','v 手动清错'):
            self.assertIn(text,frame)
        text='\n'.join(detail(app))
        self.assertIn('Fault0 warning1 活动报警1',text)
        self.assertIn('历史设备603F=0x2312',text)
        key(app,'e')
        self.assertEqual(fake.requests,[])
        self.assertIn('v 手动清错',app.message)

    def test_a_clear_uses_own_sequence_and_history_does_not_mean_active_failure(self):
        app,fake=self.single();self.alarm_a(fake.fault_statuses[0]);app.poll()
        fake.action_results[0][RESET]=(9,0)
        key(app,'v')
        self.assertEqual(fake.requests,[(0,RESET,0,1.,2)])
        for _ in range(3): key(app,'enter'); key(app,'y')
        self.assertEqual(len(fake.requests),1)
        fake.action_results[0][ENABLE]=(100,0);app.poll()
        self.assertIsNotNone(app.clear_pending[0])
        fault=fake.fault_statuses[0]
        fault.warning=fault.active_alarm=fault.motion_blocked=0
        fake.snapshots[0].enabled=0
        fake.action_results[0][RESET]=(10,0);app.poll()
        self.assertIsNone(app.clear_pending[0])
        self.assertIn('已清除，保持失能',app.message)
        self.assertEqual(fault.last_device_error,0x2312)
        self.assertNotIn('活动报警',fault_summary(fault,0))
        self.assertIn('历史设备603F=0x2312','\n'.join(detail(app)))
        self.assertEqual(len(fake.requests),1)

    def test_b_clear_declares_enable_effect_and_normal_e_cannot_bypass(self):
        app,fake=fixture();key(app,'tab')
        k=(1,1);fault=fake.fault_statuses[k]
        fault.active_alarm=fault.motion_blocked=fault.device_fault=1;fault.fault_bits=4
        fake.snapshots[k].state.enabled=0;app.poll()
        key(app,'e');self.assertEqual(fake.requests,[])
        key(app,'v')
        self.assertEqual(app.view,'main')
        self.assertEqual(fake.requests,[(1,1,RESET,0,1.,2)])
        for _ in range(3): key(app,'enter'); key(app,'y')
        self.assertEqual(len(fake.requests),1)
        fault.active_alarm=fault.motion_blocked=fault.device_fault=fault.fault_bits=0
        fake.snapshots[k].state.enabled=1
        fake.snapshots[k].diagnostics.special_phase=4
        fake.results[(1,1,ENABLE)]=(50,0);app.poll()
        self.assertIn(k,app.pending_actions)
        fake.results[(1,1,RESET)]=(1,0);app.poll()
        self.assertNotIn(k,app.pending_actions)
        self.assertIn('已重新使能',app.message)
        self.assertIn('FC确认未知',app.message)
        self.assertEqual(len(fake.requests),1)

    def test_known_b_fault_with_expired_feedback_cannot_enter_fd_capture_via_e(self):
        for multi in (False,True):
            if multi:
                app,fake=fixture();key(app,'tab');k=(1,1)
                fault=fake.fault_statuses[k];state=fake.snapshots[k].state
            else:
                app,fake=self.single();app.axis=1
                fault=fake.fault_statuses[1];state=fake.snapshots[1]
            fault.valid=1;fault.fresh=0;fault.active_alarm=fault.motion_blocked=fault.device_fault=1;fault.fault_bits=2
            state.fresh=0;state.enabled=0
            app.poll();key(app,'e')
            self.assertNotEqual(app.view,'confirm')
            self.assertEqual(fake.requests,[])
            self.assertIn('过期/未知',app.message)
            self.assertIn('v 手动清错',app.message)
            for _ in range(3):key(app,'enter');key(app,'y');app.poll()
            self.assertEqual(fake.requests,[])

    def test_timeout_unknown_and_stale_success_never_claim_cleared_or_retry(self):
        for code in (2004,2003):
            app,fake=self.single();key(app,'v');key(app,'y')
            fake.action_results[0][RESET]=(1,code);app.poll()
            self.assertIn(str(code),app.message)
            self.assertIn('结果未知',app.message)
            self.assertNotIn('已清除',app.message)
            for _ in range(3):app.poll();key(app,'enter');key(app,'y')
            self.assertEqual(len(fake.requests),1)
        app,fake=self.single();key(app,'v');key(app,'y')
        fake.action_results[0][RESET]=(1,0)
        fake.fault_statuses[0].fresh=0;app.poll()
        self.assertIsNotNone(app.clear_pending[0])
        self.assertIn('等待新鲜',app.message)
        self.assertNotIn('已清除',app.message)

    def test_usb_open_failure_keeps_owner_but_never_reports_connected_or_submits(self):
        app,fake=fixture()
        app.backend=None;app.connection_state='connecting';app.logger=MagicMock()
        app.task=Future();app.task_kind='multi_backend';app.task.set_result(fake)
        app._collect_multi_task()
        self.assertEqual(app.connection_state,'connecting')
        for k,member in fake.snapshots.items():
            member.state.online=member.state.fresh=0;member.state.error=2003;member.state.busy=1
            fake.fault_statuses[k].valid=0;fake.fault_statuses[k].transport_quarantined=1
        app.poll()
        self.assertEqual(app.connection_state,'failed')
        self.assertIs(app.backend,fake)
        frame='\n'.join(app.build().to_lines())
        self.assertIn('USB/CAN通信不可用',frame)
        self.assertNotIn('反馈已连接',frame)
        key(app,'e');key(app,'v')
        self.assertEqual(fake.requests,[])
        self.assertEqual(fake.stops,0)
        events=[c.args[0] for c in app.logger.record.call_args_list]
        self.assertIn('session_owner_created',events)
        self.assertNotIn('session_opened',events)
        self.assertFalse(any(c.args[0]=='connection_state_changed' and c.kwargs.get('state')=='ready' for c in app.logger.record.call_args_list))
        self.assertIn('USB/CAN通信不可用',fault_summary(fake.fault_statuses[(0,1)],0))

    def test_b_fault_names_preserve_mask_and_unknown_bits(self):
        for mask,name in ((2,'过压'),(4,'过流'),(8,'过温'),(16,'过速'),(32,'编码器'),(64,'欠压/预驱')):
            self.assertIn(name,p65_fault_text(mask))
            self.assertIn('0x%X'%mask,p65_fault_text(mask))
        self.assertIn('未收录位0x80',p65_fault_text(0x84))
        self.assertIn('过流',p65_fault_text(0x84))

    def test_b_failed_clear_receipt_is_not_washed_by_later_healthy_cache(self):
        app,fake=fixture();key(app,'tab')
        key(app,'v');key(app,'y')
        k=(1,1)
        fake.results[(1,1,RESET)]=(1,2003)
        # A later healthy observation cannot override the actual action receipt.
        fake.fault_statuses[k]=FaultStatus(valid=1,fresh=1)
        fake.snapshots[k].state.fault=fake.snapshots[k].state.alarm=0
        fake.snapshots[k].state.enabled=1
        app.poll()
        self.assertNotIn(k,app.pending_actions)
        self.assertIn('2003',app.message)
        self.assertIn('失败',app.message)
        self.assertNotIn('已重新使能',app.message)
        for _ in range(3):app.poll();key(app,'enter');key(app,'y')
        self.assertEqual(fake.requests,[(1,1,RESET,0,1.,2)])

    def test_unknown_registered_peer_is_explained_without_automatic_acquire(self):
        app,fake=fixture();key(app,'tab')
        fake.fault_statuses[(1,4)].valid=0
        fake.snapshots[(1,4)].state.online=fake.snapshots[(1,4)].state.fresh=0
        app.poll()
        key(app,'v');key(app,'y')
        fake.results[(1,1,RESET)]=(1,2004);app.poll()
        self.assertIn('2004',app.message)
        text='\n'.join(member_rows(app,(1,1)))
        self.assertIn('其他登记B尚无有效设备缓存：ID4',text)
        self.assertIn('显式D失能采集',text)
        self.assertIn('v不会自动代办',text)
        for _ in range(3):app.poll();key(app,'enter');key(app,'y')
        self.assertEqual(fake.requests,[(1,1,RESET,0,1.,2)])


@unittest.skipUnless(os.environ.get('KM3_LIFT_TEST_LIBRARY'), 'explicit M26 host DSO mock required')
class NativeManualClearTests(unittest.TestCase):
    def run_case(self,model):
        with tempfile.TemporaryDirectory() as directory:
            class RecordingBackend(Backend):
                def request(self,*args,**kwargs):
                    calls.append((args,kwargs))
                    return super().request(*args,**kwargs)
            calls=[]
            settings=dict(DEFAULTS,node_a=1,joint_b=1)
            backend=RecordingBackend(os.environ['KM3_LIFT_TEST_LIBRARY'],settings,directory,mock=True)
            app=BenchApp(settings,lambda:backend,mock=True,cols=80,rows=24)
            receipt={}
            def wait(predicate,label,seconds=8):
                deadline=time.monotonic()+seconds
                while time.monotonic()<deadline:
                    app.poll()
                    if predicate():return
                    time.sleep(.01)
                self.fail(label+': '+app.message)
            def specials():
                path=Path(directory)/'B/frames.jsonl'
                result=dict(FC=0,FD=0,EF=0)
                for line in path.read_text().splitlines() if path.exists() else []:
                    try:row=json.loads(line)
                    except ValueError:continue
                    if row.get('direction')!='TX':continue
                    slot=bytes.fromhex(row['bytes'])[2:12]
                    if len(slot)==10 and slot[:9]==b'\xff'*9 and slot[9] in (0xFC,0xFD,0xEF):
                        result[{0xFC:'FC',0xFD:'FD',0xEF:'EF'}[slot[9]]]+=1
                return result
            try:
                key(app,'enter')
                wait(lambda:app.fault_statuses[0] and app.fault_statuses[0].valid,'A native initialization')
                app.axis=model
                self.assertEqual(backend.request(model,MOCK_FAULT,1 if model==0 else 0),0)
                wait(lambda:app.fault_statuses[model].valid and app.fault_statuses[model].active_alarm,'native device alarm injection')
                fault=app.fault_statuses[model]
                if model==0:
                    self.assertEqual((fault.device_fault,fault.warning,fault.last_device_error),(0,1,0x2312))
                else:self.assertEqual(fault.fault_bits,2)
                start=len(calls);before=specials();key(app,'e');app.poll()
                self.assertEqual(len(calls),start,'ordinary e must not invoke native Enable over device alarm')
                key(app,'v')
                for _ in range(3):key(app,'enter')
                self.assertEqual(len(calls),start+1)
                key(app,'y');key(app,'y')
                self.assertEqual(len(calls),start+1)
                self.assertEqual(calls[-1][0][0:2],(model,RESET))
                wait(lambda:app.clear_pending[model] is None,'native manual clear terminal')
                fault=app.fault_statuses[model]
                self.assertEqual((fault.active_alarm,fault.motion_blocked),(0,0))
                self.assertEqual(app.snaps[model].enabled,model)
                self.assertEqual(app.snaps[model].alarm,0)
                self.assertIn('已清除' if model==0 else '已重新使能',app.message)
                after=specials()
                if model:
                    self.assertEqual({k:after[k]-before[k] for k in before},dict(FC=1,FD=0,EF=0))
                receipt=dict(model=model,action=RESET,result_message=app.message,
                    active_alarm=fault.active_alarm,warning=fault.warning,last_device_error=fault.last_device_error,
                    fault_bits=fault.fault_bits,enabled=app.snaps[model].enabled,host_alarm=app.snaps[model].alarm,
                    special_counts_before=before,special_counts_after_clear=after,ui_native_calls=calls)
                if model==0:
                    # This existing native mock resets its 603F register to 0.
                    # Retained 0x2312 history is independently covered above;
                    # the UI must preserve the actual value in either case.
                    self.assertEqual(fault.last_device_error,0)
                    key(app,'e');wait(lambda:app.snaps[0].enabled and not app.snaps[0].busy,'A reenable after explicit clear')
                    before_position=app.snaps[0].position
                    key(app,'r');app.editor='.1';key(app,'enter')
                    wait(lambda:app.move_intent is None and app.view=='main','A direct Enter execute admission')
                    wait(lambda:app.snaps[0].position-before_position>.05,'A actually moves after clear')
                    self.assertEqual(sum(args[1]==EXECUTE for args,_ in calls),1)
                    self.assertEqual(sum(args[1]==REVIEW_REL for args,_ in calls),1)
                    receipt.update(a_motion_before=before_position,a_motion_after=app.snaps[0].position)
            finally:
                backend.destroy()  # Forced final destruction is mock-only, not a hardware close receipt.
                target=os.environ.get('KM3_LIFT_M26_UI_EVIDENCE')
                if target:
                    path=Path(target)/('native-clear-'+str(model));shutil.copytree(directory,path,dirs_exist_ok=True)
                    (path/'ui-receipt.json').write_text(json.dumps(dict(mock=True,hardware=False,
                        mock_forced_destroy=True,**receipt),ensure_ascii=False,indent=2)+'\n')

    def test_native_a_warning_clear_disabled_then_direct_enter_moves(self):self.run_case(0)
    def test_native_b_fault_clear_reenables_with_only_one_fc(self):self.run_case(1)


if __name__=='__main__':unittest.main()
