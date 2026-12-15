"""M34 restart/effective native settings, durable writes and truthful quit fences."""
import copy
import contextlib
import io
import json
import os
from pathlib import Path
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

from lift_bench.state import MemberState, atomic_write, validate_member
from lift_bench.multi_abi import P65TuningState, CloseStatus, MemberExecution, InitialOptions, InitialMember, make_initial_options
import ctypes as C
from lift_bench import __main__ as cli
from lift_bench.abi import SET_PROFILE, CALIBRATE, DISABLE
from test_multi_ui import fixture, key
from test_parameters import features
from tui import _display_width


def drain(store):
    deadline = time.monotonic()+3
    while True:
        store.poll()
        if store.finish():
            return
        if time.monotonic() > deadline:
            raise AssertionError('writer did not finish')
        time.sleep(.001)


def tuning_features(fake):
    fake.tuning_calls = []
    fake.tuning_code = 0
    fake.tunings = {(1, i): P65TuningState(size=64, abi_version=1, kp=10, kd=.2,
        torque_limit_nm=2.1, effective_kp=9.99466, effective_kd=.199969) for i in fake.ids.get(1, [])}
    fake.p65_tuning = lambda *k: copy.copy(fake.tunings[k])
    def set_tuning(*args):
        fake.tuning_calls.append(args)
        return fake.tuning_code
    fake.set_p65_tuning = set_tuning
    return fake


class MemberStateTests(unittest.TestCase):
    def test_invalid_schema_duplicates_and_unknown_fields_never_overwrite(self):
        documents = ['{"schema":2,"members":{}}', '{broken',
            '{"schema":1,"schema":1,"members":{}}',
            '{"schema":1,"members":{"A":{"01":{"step":1}}}}',
            '{"schema":1,"members":{"B":{"1":{"speed_mm_s":1}}}}',
            '{"schema":1,"members":{"A":{"1":{"minimum":0}}}}',
            '{"schema":1,"members":{"B":{"1":{"kp":10,"kd":0.2,"torque_limit_nm":101}}}}',
            '{"schema":1,"members":{"A":{"1":{"step":true}}}}']
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'state.json'
            for raw in documents:
                path.write_text(raw)
                with self.subTest(raw=raw), self.assertRaises(ValueError):
                    MemberState(path)
                self.assertEqual(path.read_text(), raw)

    def test_gain_protocol_rounding_boundary_and_initial_options_complete_fourteen(self):
        for name, maximum in (('kp',500.),('kd',5.)):
            threshold = maximum*.5/65535
            values = dict(kp=10.,kd=.2,torque_limit_nm=2.1)
            values[name]=threshold*.999
            with self.assertRaises(ValueError):validate_member(1,values)
            values[name]=threshold
            validate_member(1,values)
        members={0:[dict(id=i) for i in range(1,9)],1:[dict(id=i) for i in range(1,7)]}
        values={(m,row['id']):(dict(acceleration_mm_s2=80+row['id'],deceleration_mm_s2=90+row['id']) if m==0 else dict(kp=10+row['id'],kd=.2,torque_limit_nm=2.1)) for m,rows in members.items() for row in rows}
        initial=make_initial_options(values,members)
        self.assertEqual((C.sizeof(InitialMember),C.sizeof(InitialOptions),initial.count),(48,688,14))
        self.assertEqual([(r.model,r.id) for r in initial.members],sorted(values))
        self.assertEqual(initial.members[7].acceleration_mm_s2,88)
        self.assertEqual(initial.members[8].kp,11)
        self.assertEqual(initial.members[0].kp,0)
        self.assertEqual(initial.members[13].acceleration_mm_s2,0)

    def test_atomic_failure_retains_previous_file_and_cleanup(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'state.json'
            path.write_text('{"schema":1,"members":{}}\n')
            original = path.read_bytes()
            store = MemberState(path)
            with patch('lift_bench.state.os.replace', side_effect=PermissionError('只读路径')):
                store.update((0, 7), dict(speed_mm_s=2))
                drain(store)
            self.assertEqual(path.read_bytes(), original)
            self.assertEqual(len(list(path.parent.iterdir())), 1)
            self.assertIn('保存失败', store.error)
            self.assertEqual(store.saved_revision, 0)

    def test_serial_writer_revision_fence_and_restart(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'state.json'
            store = MemberState(path)
            first = threading.Event(); release_first = threading.Event(); second = threading.Event(); release_second = threading.Event()
            threads = []
            def blocked_write(target, data):
                threads.append(threading.current_thread().name)
                if len(threads) == 1:
                    first.set(); self.assertTrue(release_first.wait(3))
                else:
                    second.set(); self.assertTrue(release_second.wait(3))
                atomic_write(target, data)
            with patch('lift_bench.state.atomic_write', side_effect=blocked_write):
                store.update((0, 7), dict(speed_mm_s=2))
                self.assertTrue(first.wait(1))
                store.update((1, 4), dict(kp=10, kd=.2, torque_limit_nm=2.1, step=.4))
                self.assertFalse(store.finish())
                release_first.set(); self.assertTrue(second.wait(1))
                receipts = store.poll()
                self.assertEqual(receipts, [(1, None)])
                self.assertEqual((store.saved_revision, store.revision), (1, 2))
                release_second.set(); drain(store)
            self.assertTrue(all(name.startswith('lift-settings') for name in threads))
            reloaded = MemberState(path)
            self.assertEqual(reloaded.member((0, 7)), dict(speed_mm_s=2))
            self.assertEqual(reloaded.member((1, 4)), dict(kp=10,kd=.2,torque_limit_nm=2.1,step=.4))
            self.assertEqual(reloaded.member((0, 1)), {})
            self.assertNotEqual(reloaded.sha256, 'missing')


class PersistentUiTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name)/'state.json'
        self.app, self.fake = fixture()
        features(self.fake, True); tuning_features(self.fake)
        for snap in self.fake.snapshots.values():
            snap.motion.stationary_observed = 1
        self.app._settings_init(MemberState(self.path))
        self.addCleanup(lambda: drain(self.app.member_state))
        self.app.poll()

    def edit(self, name, text):
        key(self.app, name); self.app.editor = text; key(self.app, 'enter')

    def test_actual_session_log_accepts_loaded_applied_write_and_tuning_receipts(self):
        from lift_bench.session_log import SessionLog
        directory=Path(self.directory.name)/'logs'
        logger=SessionLog(directory,dict(test='M34 persistence integration'))
        self.app.logger=logger
        try:
            self.app._settings_opened()
            self.edit('s','2')
            key(self.app,'tab');self.edit('k','12,.3,3')
            self.fake.tunings[(1,1)].kp=12;self.fake.tunings[(1,1)].kd=.3
            self.fake.tunings[(1,1)].torque_limit_nm=3
            self.fake.results[(1,1,20)]=(1,0);self.app.poll()
            deadline=time.monotonic()+2
            while self.app.member_state.pending and time.monotonic()<deadline:
                self.app._settings_poll();time.sleep(.001)
            self.assertFalse(self.app.member_state.pending)
        finally:
            status=logger.close();self.app.logger=None
        self.assertEqual((status['errors'],status['dropped'],status['pending']),(0,0,0))
        self.assertEqual(status['accepted'],status['written'])
        events=[json.loads(line) for line in (directory/'ui-events.jsonl').read_text().splitlines()]
        loaded=[row for row in events if row['event']=='member_settings_loaded']
        self.assertEqual(len(loaded),4)
        self.assertTrue(all(row['settings_schema']==1 for row in loaded))
        for name in ('member_settings_initial_effective','member_settings_write_finished','p65_tuning_finished'):
            self.assertTrue(any(row['event']==name for row in events),name)
        self.assertTrue(all(row['schema']==1 for row in events))

    def test_speed_step_and_confirmed_range_scale_profile_restart_per_identity(self):
        self.edit('s', '2.5'); self.edit('a', '.3')
        key(self.app, 'down'); self.edit('s', '4')
        self.edit('l', '-20,30')
        self.fake.configs[(0,7)].minimum=-20; self.fake.configs[(0,7)].maximum=30
        self.fake.results[(0,7,16)] = (1,0); self.app.poll()
        self.edit('c', '6')
        # Requested 6 is not assumed to be the native effective value.
        self.fake.configs[(0,7)].scale=5.75; self.fake.results[(0,7,CALIBRATE)] = (1,0); self.app.poll()
        self.edit('t', '120,240')
        self.fake.profile_cache[(0,7)].acceleration_mm_s2=120
        self.fake.profile_cache[(0,7)].deceleration_mm_s2=240
        self.fake.results[(0,7,SET_PROFILE)] = (1,0); self.app.poll()
        drain(self.app.member_state)
        reloaded = MemberState(self.path)
        self.assertEqual(reloaded.member((0,1)), dict(speed_mm_s=2.5, step=.3))
        self.assertEqual(reloaded.member((0,7)), dict(speed_mm_s=4, minimum=-20, maximum=30,
            scale=5.75, acceleration_mm_s2=120, deceleration_mm_s2=240))
        self.assertEqual(reloaded.member((1,1)), {})
        self.assertNotIn('target', self.path.read_text())

    def test_native_initial_member_configs_and_profile_really_receive_saved_values(self):
        store=self.app.member_state
        store.update((0,7),dict(scale=5.5,minimum=-200,maximum=0,speed_mm_s=3,step=.5,
                                    acceleration_mm_s2=80,deceleration_mm_s2=90))
        drain(store)
        self.app._settings_init(MemberState(self.path))
        self.fake.configs[(0,7)].scale=5.5
        self.fake.configs[(0,7)].minimum=-200;self.fake.configs[(0,7)].maximum=0
        self.app._settings_opened()
        self.app.startup_acquisition_state='satisfied'
        self.app._settings_restore_poll()
        self.assertEqual(self.fake.profile_calls[-1],(0,7,80,90))
        self.assertEqual(self.app.speeds[(0,7)],3)
        self.assertEqual(self.app.steps[(0,7)],.5)
        self.assertEqual(self.app.speeds[(0,1)],1)
        key(self.app,'r');self.assertEqual(self.fake.reviews,[])
        self.fake.profile_cache[(0,7)].acceleration_mm_s2=80
        self.fake.profile_cache[(0,7)].deceleration_mm_s2=90
        self.fake.results[(0,7,18)]=(1,0);self.app.poll()
        self.assertFalse(self.app.restore_queue);self.assertIsNone(self.app.restore_active)
        self.assertFalse(self.app.restore_failed)
        self.assertEqual(self.fake.requests,[]);self.assertEqual(self.fake.executes,[])

    def test_successful_profile_edit_does_not_clear_unrelated_initial_range_failure(self):
        self.app.member_state.update((0,7), dict(minimum=-200,maximum=0))
        drain(self.app.member_state)
        self.app._settings_init(MemberState(self.path));self.app._settings_opened()
        self.assertIn('minimum',self.app.restore_failed[(0,7)])
        key(self.app,'down');self.edit('t','120,240')
        self.fake.profile_cache[(0,7)].acceleration_mm_s2=120
        self.fake.profile_cache[(0,7)].deceleration_mm_s2=240
        self.fake.results[(0,7,18)]=(1,0);self.app.poll()
        self.assertIn('minimum',self.app.restore_failed[(0,7)])
        key(self.app,'f');self.assertEqual(self.fake.reviews,[])

    def test_initial_native_quantized_profile_readback_and_no_restore_replay(self):
        self.app.member_state.update((0,7),dict(acceleration_mm_s2=80.01,deceleration_mm_s2=90.01))
        drain(self.app.member_state)
        self.app._settings_init(MemberState(self.path))
        self.fake.initial_settings_applied=True
        profile=self.fake.profile_cache[(0,7)]
        profile.acceleration_mm_s2=80;profile.deceleration_mm_s2=90
        profile.acceleration_units_s2=800;profile.deceleration_units_s2=900
        self.app._settings_opened()
        self.assertFalse(self.app.restore_failed)
        self.assertFalse(self.app.restore_queue)
        for _ in range(5):self.app.poll()
        self.assertFalse(self.fake.profile_calls)
        self.assertFalse(self.fake.tuning_calls)
        self.assertFalse(self.fake.requests)

    def test_open_factory_receives_saved_ranges_and_scale_without_cursor_copy(self):
        self.app.member_state.update((0,7),dict(scale=5.5,minimum=-200,maximum=0))
        drain(self.app.member_state)
        self.app._settings_init(MemberState(self.path))
        self.app.backend=None;self.app.discovery_complete=True
        self.app.discovery_open_attempted=False;self.app.discovery_open_rejected=False
        self.app.candidate_ids={0:[1,7],1:[1,4]}
        captured=[]
        self.app.backend_factory=lambda members,mask:captured.append(copy.deepcopy(members)) or self.fake
        self.app._open_multi()
        self.app.task.result(timeout=2)
        self.assertEqual(captured[0][0],[dict(id=1,scale=4,minimum=-50,maximum=50),dict(id=7,scale=5.5,minimum=-200,maximum=0)])
        self.assertEqual(captured[0][1][0]['minimum'],-30)
        self.app.pool.shutdown()

    def test_b_editor_uses_effective_backend_values_and_persists_only_terminal(self):
        key(self.app,'tab');key(self.app,'k')
        self.assertEqual(self.app.editor,'10,0.2,2.1')
        self.app.dispatch_key('ctrl-u',21);self.assertEqual(self.app.editor,'')
        self.app.editor='12,.3,3';key(self.app,'enter')
        self.assertEqual(self.fake.tuning_calls,[(1,1,12.,.3,3.)])
        self.assertEqual(self.app.member_state.member((1,1)),{})
        self.fake.tunings[(1,1)].kp=12;self.fake.tunings[(1,1)].kd=.3
        self.fake.tunings[(1,1)].torque_limit_nm=3
        self.fake.results[(1,1,20)]=(1,0);self.app.poll()
        self.assertEqual(self.app.member_state.member((1,1)),dict(kp=12,kd=.3,torque_limit_nm=3))
        self.assertEqual(self.fake.requests,[]);self.assertEqual(self.fake.executes,[])
        self.assertIn('[k]','\n'.join(self.app.build().to_lines()))

    def test_b_parameter_hotkey_is_direct_from_full_parameters_at_floor(self):
        self.app.cols,self.app.rows=60,20
        key(self.app,'tab');key(self.app,'P')
        self.assertIn('[k]','\n'.join(self.app.build().to_lines()))
        key(self.app,'k')
        self.assertEqual((self.app.view,self.app.edit_kind),('edit','k'))
        self.assertIn('Ctrl+U','\n'.join(self.app.build().to_lines()))
        self.app.editor='12,.3,3';key(self.app,'enter')
        self.assertEqual(self.fake.tuning_calls,[(1,1,12.,.3,3.)])

    def test_invalid_busy_and_failed_tuning_never_persist_or_retry(self):
        key(self.app,'tab')
        for value in ('0,1,2','501,1,2','10,6,2','10,1,101','nan,1,2','1,2','1e-6,.2,2','10,1e-6,2'):
            self.edit('k',value)
            self.assertEqual(self.fake.tuning_calls,[]);key(self.app,'esc')
        self.fake.snapshots[(1,1)].state.busy=1;self.app.poll();key(self.app,'k')
        self.assertNotEqual(self.app.view,'edit')
        self.fake.snapshots[(1,1)].state.busy=0;self.app.poll()
        self.edit('k','12,.3,3');self.fake.results[(1,1,20)]=(1,2005)
        for _ in range(5):self.app.poll()
        self.assertEqual(len(self.fake.tuning_calls),1)
        self.assertEqual(self.app.member_state.member((1,1)),{})

    def test_group_tuning_partial_failure_saves_only_confirmed_member(self):
        key(self.app,'tab');key(self.app,'g')
        self.edit('k','12,.3,3')
        self.fake.tunings[(1,1)].kp=12;self.fake.tunings[(1,1)].kd=.3;self.fake.tunings[(1,1)].torque_limit_nm=3
        self.fake.results[(1,1,20)]=(1,0);self.app.poll()
        self.assertEqual(self.fake.tuning_calls,[(1,1,12.,.3,3.),(1,4,12.,.3,3.)])
        self.fake.results[(1,4,20)]=(1,2005);self.app.poll()
        self.assertEqual(self.app.member_state.member((1,1)),dict(kp=12,kd=.3,torque_limit_nm=3))
        self.assertEqual(self.app.member_state.member((1,4)),{})
        self.assertIn('混合','\n'.join(self.app.build().to_lines()))

    def test_restore_b_failure_blocks_motion_without_reacquisition_retry(self):
        self.app.member_state.update((1,4),dict(kp=11,kd=.3,torque_limit_nm=2.1));drain(self.app.member_state)
        self.app._settings_init(MemberState(self.path));self.app._settings_opened()
        self.fake.tuning_code=2005;self.app.startup_acquisition_state='satisfied'
        for _ in range(5):self.app._settings_restore_poll()
        self.assertEqual(self.fake.tuning_calls,[(1,4,11,.3,2.1)])
        self.app.model=1;self.app.cursor[1]=4
        for name in ('p','r','f','e'):key(self.app,name)
        self.assertFalse(self.fake.reviews);self.assertFalse(self.fake.requests)
        self.assertIn('持久参数未生效',self.app.message)

    def test_write_failure_is_visible_on_all_frame_sizes_and_never_claims_saved(self):
        with patch('lift_bench.state.atomic_write',side_effect=OSError('空间不足')):
            self.edit('s','2');drain(self.app.member_state);self.app._settings_poll()
        for cols,rows in ((120,32),(80,24),(60,24),(60,20)):
            self.app.cols,self.app.rows=cols,rows
            lines=self.app.build().to_lines()
            self.assertEqual([_display_width(line) for line in lines],[cols]*rows)
            self.assertIn('设置保存失败','\n'.join(lines))
        self.assertNotIn('已保存',self.app.settings_status)


class PersistentExitTests(unittest.TestCase):
    def test_q_from_every_modal_remains_reachable_and_native_closed_unknown_ledger_finishes(self):
        for page in ('main','edit','confirm','parameters','help','diagnostics','review_wait'):
            with self.subTest(page=page):
                app,fake=fixture();app.view=page
                fake.close_code=0
                app.pending_actions[(0,1)]=dict(action=1,baseline=99,started=time.monotonic(),cancelled=False)
                app.parameter_pending[(0,7)]=dict(action=18,baseline=99,started=time.monotonic())
                key(app,'q')
                self.assertTrue(app.exiting)
                self.assertTrue(app.backend_closed)
                self.assertIn('仍未知',app.exit_receipt)
                app.task.result(timeout=2);app.poll()
                self.assertTrue(app.exit_ready)
                app.pool.shutdown()

    def test_exit_keeps_writer_completion_fence_and_failure_receipt(self):
        with tempfile.TemporaryDirectory() as directory:
            app,fake=fixture();store=MemberState(Path(directory)/'state.json');app._settings_init(store)
            entered=threading.Event();released=threading.Event()
            def fail_after_release(*args):
                entered.set()
                if not released.wait(3):raise AssertionError('writer release timeout')
                raise OSError('空间不足')
            with patch('lift_bench.state.atomic_write',side_effect=fail_after_release):
                key(app,'s');app.editor='2';key(app,'enter');self.assertTrue(entered.wait(1))
                fake.close_code=0;key(app,'q');app.task.result(timeout=2);app.poll()
                self.assertTrue(app.settings_closing);self.assertFalse(app.exit_ready)
                start=time.monotonic();app.poll();self.assertLess(time.monotonic()-start,.1)
                released.set()
                deadline=time.monotonic()+2
                while not app.exit_ready and time.monotonic()<deadline:
                    app.poll();time.sleep(.001)
            self.assertTrue(app.exit_ready);self.assertTrue(store.closed)
            self.assertIn('保存失败',app.exit_receipt)
            self.assertEqual(store.saved_revision,0)
            self.assertFalse(Path(directory,'state.json').exists())
            app.pool.shutdown()

    def test_normal_close_error_with_closed_resources_finishes_once_and_keeps_unknown(self):
        from lift_bench.session_log import SessionLog
        with tempfile.TemporaryDirectory() as directory:
            app,fake=fixture()
            logger=SessionLog(Path(directory)/'logs',dict(test='HAL Close failure finalization'))
            app.logger=logger
            fake.close_code=2004
            fake.close_status=lambda:CloseStatus(size=40,abi_version=1,closing=1,resources_closed=1,
                release_unknown=1,result=2004,guard=0)
            app.pending_actions[(0,1)]=dict(action=1,baseline=99,started=time.monotonic(),cancelled=False)
            app.parameter_pending[(0,7)]=dict(action=18,baseline=99,started=time.monotonic())
            key(app,'q')
            self.assertTrue(app.backend_closed);self.assertFalse(app.release_started)
            self.assertIn('关闭失败（错误码2004）',app.exit_receipt)
            self.assertIn('仍未知',app.exit_receipt)
            deadline=time.monotonic()+2
            while not app.exit_ready and time.monotonic()<deadline:
                key(app,'q');app.poll();time.sleep(.001)
            self.assertTrue(app.exit_ready)
            for _ in range(5):key(app,'q');app.poll()
            self.assertEqual(fake.destroys,1);self.assertEqual(fake.releases,0)
            self.assertEqual(fake.requests,[])
            self.assertIn((0,1),app.pending_actions)
            self.assertIn((0,7),app.parameter_pending)
            app.pool.shutdown()
            events=[json.loads(line) for line in (Path(directory)/'logs/ui-events.jsonl').read_text().splitlines()]
            terminal=[row for row in events if row['event']=='session_close_terminal']
            self.assertEqual(len(terminal),1)
            self.assertEqual((terminal[0]['close_result'],terminal[0]['resources_closed'],terminal[0]['physical_state']),(2004,True,'unknown'))
            self.assertTrue(any(row['event']=='session_closed_with_unknown_results' for row in events))
            status=logger.status();self.assertEqual((status['errors'],status['dropped'],status['pending']),(0,0,0))

    def test_native_cleanup_finishes_between_busy_close_return_and_status_read(self):
        app,fake=fixture()
        fake.close_code=2002
        fake.close_status=lambda:CloseStatus(size=40,abi_version=1,closing=1,resources_closed=1,
            release_unknown=1,result=2004,guard=0)
        key(app,'q')
        self.assertTrue(app.backend_closed)
        self.assertIn('关闭失败（错误码2004）',app.exit_receipt)
        self.assertNotIn('错误码2002',app.exit_receipt)
        app.task.result(timeout=2);app.poll();self.assertTrue(app.exit_ready)
        self.assertEqual(fake.destroys,1);app.pool.shutdown()

    def test_exit_navigation_is_authoritative_across_busy_and_different_native_blocker(self):
        app,fake=fixture()
        current=CloseStatus(size=40,abi_version=1,closing=1,guard=3,model=1,id=1)
        fake.close_status=lambda:copy.copy(current)
        key(app,'q');self.assertEqual(app.selected_key,(1,1))
        key(app,'tab');self.assertEqual(app.selected_key,(0,1))
        current.guard=1;app.poll()
        current.guard=3;current.id=4;app.poll()
        self.assertEqual(app.selected_key,(0,1))
        self.assertIn('[B]ID4',app.exit_message)
        key(app,'d');self.assertEqual(fake.requests[-1][0:3],(0,1,DISABLE))

    def test_manual_navigation_before_first_guard_prevents_late_auto_focus(self):
        app,fake=fixture()
        current=CloseStatus(size=40,abi_version=1,closing=1,guard=1)
        fake.close_status=lambda:copy.copy(current)
        key(app,'q');key(app,'down');self.assertEqual(app.selected_key,(0,7))
        current.guard=3;current.model=1;current.id=1;app.poll()
        self.assertEqual(app.selected_key,(0,7))

    def test_native_stale_a_and_enabled_b_guard_leaves_direct_disable_reachable(self):
        app,fake=fixture()
        fake.close_status=lambda:CloseStatus(size=40,abi_version=1,closing=1,guard=3,model=1,id=1)
        key(app,'q');self.assertFalse(app.release_started)
        self.assertIn('[B]ID1',app.exit_message)
        text='\n'.join(app.build().to_lines())
        self.assertIn('[D]全部B失能采集',text);self.assertNotIn('[p]绝对',text)
        self.assertEqual(fake.releases,0)
        self.assertEqual(app.selected_key,(1,1))
        key(app,'down');app.poll();self.assertEqual(app.selected_key,(1,4))
        key(app,'up');key(app,'d')
        self.assertEqual(fake.requests[-1][0:3],(1,1,DISABLE))

    def test_busy_release_is_not_admitted_and_d_remains_reachable(self):
        app,fake=fixture()
        fake.close_status=lambda:CloseStatus(size=40,abi_version=1,closing=1,guard=4,model=0,id=1)
        for snap in fake.snapshots.values():snap.motion.resource_release_eligible=1
        app.poll();key(app,'q')
        self.assertEqual(fake.releases,1)
        self.assertFalse(app.release_started)
        key(app,'tab');key(app,'d')
        self.assertEqual(fake.requests[-1][0:3],(1,1,DISABLE))

    def test_native_retained_arrived_peers_and_timeout_cause_reach_ui(self):
        app,fake=fixture(ids={0:[1,2],1:[]})
        fake.member_execution=lambda m,i:MemberExecution(size=64,abi_version=1,model=m,id=i,ticket=1,
            phase=2 if i==1 else 4,result=0 if i==1 else 2004,group_error=2004,cause=2,trigger_id=2)
        key(app,'g');key(app,'r');app.editor='2';key(app,'enter');fake.finish_review(0);app.poll()
        fake.groups[0].execute_active=0;fake.groups[0].error=2004
        # Old snapshot phase can be Unknown for every member; retained execution
        # independently establishes which peer actually arrived.
        for snap in fake.snapshots.values():snap.phase=4
        app.poll()
        self.assertEqual(app.motion_targets[(0,1)]['state'],'完成已确认')
        self.assertEqual(app.motion_targets[(0,2)]['state'],'结果未知')
        self.assertIn('ID2到位超时',app.message)

    def test_once_state_file_is_read_only_and_invalid_version_reports_chinese(self):
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'settings.json'
            out=io.StringIO()
            with contextlib.redirect_stdout(out),patch('lift_bench.multi_abi.C.CDLL') as lib:
                self.assertEqual(cli.main(['--multi','--mock','--once','--state-file',str(path)]),0)
                lib.assert_not_called()
            self.assertFalse(path.exists())
            path.write_text('{"schema":99,"members":{}}')
            err=io.StringIO()
            with contextlib.redirect_stderr(err),self.assertRaises(SystemExit):
                cli.main(['--multi','--mock','--once','--state-file',str(path)])
            self.assertIn('原文件未改写',err.getvalue())
            self.assertEqual(json.loads(path.read_text())['schema'],99)


class PauseLockWarningMovementTests(unittest.TestCase):
    def make(self, warning=1, code=0x2312, group=False):
        app,fake=fixture(ids={0:[1,4],1:[]})
        app.cursor[0]=4;app.group_mode=group
        fault=fake.fault_statuses[(0,4)]
        fault.valid=fault.fresh=1;fault.warning=warning;fault.last_device_error=code
        fault.device_fault=fault.active_alarm=fault.motion_blocked=0
        fault.statusword=0x06B7 if warning else 0x0637
        fault.error_register=0
        app.poll()
        return app,fake

    def move(self, app, fake):
        key(app,'p');app.editor='20';key(app,'enter')
        if fake.reviews:
            fake.finish_review(0);app.poll()

    def test_current_warning_with_2312_blocks_single_and_entire_group_before_review(self):
        from lift_bench.errors import fault_summary
        from lift_bench.session_log import SessionLog
        for group in (False,True):
            with self.subTest(group=group),tempfile.TemporaryDirectory() as directory:
                app,fake=self.make(group=group)
                logger=SessionLog(directory,dict(test='current Warning with historical pause/lock record'))
                app.logger=logger
                self.move(app,fake)
                self.assertEqual(fake.reviews,[]);self.assertEqual(fake.executes,[]);self.assertEqual(fake.requests,[])
                self.assertIn('[A]ID4 暂停锁轴警告记录0x2312；先v手动清错，核对后重试',app.message)
                for cols in (80,60):
                    app.cols,app.rows=cols,24
                    self.assertIn('先v手动清错','\n'.join(app.build().to_lines()))
                summary=fault_summary(app.fault_statuses[(0,4)],0)
                for text in ('当前Warning=1','历史603F=0x2312','暂停锁轴记录'):
                    self.assertIn(text,summary)
                self.assertNotIn('活动报警',summary)
                status=logger.close();app.logger=None
                self.assertEqual((status['errors'],status['dropped'],status['pending']),(0,0,0))
                events=[json.loads(line) for line in (Path(directory)/'ui-events.jsonl').read_text().splitlines()]
                rejection=next(row for row in events if row['event']=='bulk_preflight_rejected')
                observed=next(row for row in rejection['observations'] if row['id']==4)
                self.assertTrue(rejection['movement']);self.assertTrue(observed['cache_warning'])
                self.assertEqual(observed['cache_last_device_error'],0x2312)
                self.assertEqual(observed['cache_error_register'],0)
                self.assertIn('暂停锁轴警告记录',observed['reason'])
                self.assertEqual(rejection['members'],[[0,1],[0,4]] if group else [[0,4]])

    def test_historical_2312_without_current_warning_does_not_block_movement(self):
        from lift_bench.errors import fault_summary
        for group in (False,True):
            app,fake=self.make(warning=0,group=group);self.move(app,fake)
            self.assertEqual(len(fake.reviews),1);self.assertEqual(len(fake.executes),1)
            self.assertEqual(fake.fault_statuses[(0,4)].last_device_error,0x2312)
            self.assertNotIn('暂停锁轴记录',fault_summary(app.fault_statuses[(0,4)],0))

    def test_warning_with_other_historical_code_preserves_existing_motion_policy(self):
        from lift_bench.errors import fault_summary
        for code in (0,0x2311,0x8613):
            app,fake=self.make(code=code,group=True);self.move(app,fake)
            self.assertEqual(len(fake.reviews),1);self.assertEqual(len(fake.executes),1)
            self.assertNotIn('暂停锁轴记录',fault_summary(app.fault_statuses[(0,4)],0))

    def test_range_profile_and_manual_clear_remain_available_then_explicit_move_allowed(self):
        from lift_bench.abi import RESET, ENABLE
        app,fake=self.make()
        features(fake,True)
        fake.profile_cache[(0,4)]=copy.copy(fake.profile_cache[(0,1)])
        fake.node_cache[(0,4)]=copy.copy(fake.node_cache[(0,1)])
        app.poll()
        key(app,'l');app.editor='-30,30';key(app,'enter')
        self.assertEqual(fake.ranges,[(0,4,-30.,30.)])
        fake.configs[(0,4)].minimum=-30;fake.configs[(0,4)].maximum=30
        fake.results[(0,4,16)]=(1,0);app.poll()
        key(app,'t');app.editor='50,50';key(app,'enter')
        self.assertEqual(fake.profile_calls,[(0,4,50.,50.)])
        fake.results[(0,4,18)]=(1,0);app.poll()
        self.move(app,fake);self.assertEqual(fake.reviews,[])
        key(app,'v');self.assertEqual(fake.requests[-1][0:3],(0,4,RESET))
        fake.fault_statuses[(0,4)].warning=0
        fake.snapshots[(0,4)].state.enabled=0
        fake.results[(0,4,RESET)]=(1,0);app.poll()
        self.assertEqual(fake.fault_statuses[(0,4)].last_device_error,0x2312)
        self.assertIn('保持失能',app.message)
        key(app,'e');self.assertEqual(fake.requests[-1][0:3],(0,4,ENABLE))
        fake.snapshots[(0,4)].state.enabled=1
        fake.results[(0,4,ENABLE)]=(1,0);app.poll()
        self.move(app,fake)
        self.assertEqual(len(fake.reviews),1);self.assertEqual(len(fake.executes),1)



@unittest.skipUnless(os.environ.get('KM3_LIFT_MULTI_TEST_LIBRARY'), 'explicit host DSO mock required')
class NativeInitialPersistenceTests(unittest.TestCase):
    def test_all_fourteen_per_id_initial_values_survive_slow_ui_restart_without_b_frames(self):
        from lift_bench.abi import DEFAULTS
        from lift_bench.multi_abi import MultiBackend
        from lift_bench.multi_app import MultiBenchApp
        import test_multi_native
        with tempfile.TemporaryDirectory() as directory:
            path=Path(directory)/'settings.json'
            state=MemberState(path)
            members={0:[],1:[]}
            for model, count in ((0,8),(1,6)):
                for identity in range(1,count+1):
                    values=(dict(scale=4+identity/10,minimum=-100-identity,maximum=100+identity,
                                 acceleration_mm_s2=80+identity,deceleration_mm_s2=90+identity,
                                 speed_mm_s=1+identity/10,step=.1+identity/100) if model==0 else
                            dict(minimum=-20-identity,maximum=20+identity,kp=10+identity,
                                 kd=.2+identity/100,torque_limit_nm=2.1+identity/10,step=.2+identity/100))
                    state.update((model,identity),values)
                    members[model].append(dict(id=identity,scale=values.get('scale',1.),minimum=values['minimum'],maximum=values['maximum']))
            drain(state)
            state=MemberState(path)
            expected={(m,row['id']):state.member((m,row['id'])) for m,rows in members.items() for row in rows}
            root=Path(directory)/'native';root.mkdir()
            backend=MultiBackend(os.environ['KM3_LIFT_MULTI_TEST_LIBRARY'],dict(DEFAULTS),members,root,
                                 mock=True,powered_b_mask=63,member_settings=expected)
            app=MultiBenchApp(dict(DEFAULTS),lambda *_:backend,mock=True,member_state=state,cols=80,rows=24)
            app.backend=backend;app.started_discovery=True;app.view='main'
            app.working={m:{row['id'] for row in rows} for m,rows in members.items()}
            app.group_members={m:set(ids) for m,ids in app.working.items()};app.cursor={0:1,1:1}
            app._test_root=root
            try:
                # Greater than the B freshness budget: initialization cannot be
                # a sequence of post-FD UI action20 calls or need more FD frames.
                time.sleep(.35)
                app._settings_opened()
                self.assertFalse(app.restore_queue);self.assertFalse(app.restore_failed)
                for key_, values in expected.items():
                    cfg=backend.effective_config(*key_)
                    self.assertEqual((cfg.minimum,cfg.maximum),(values['minimum'],values['maximum']))
                    if key_[0]==0:
                        from lift_bench.state import _profile_matches
                        self.assertEqual(cfg.scale,values['scale'])
                        self.assertTrue(_profile_matches(backend.profile(*key_),values))
                        self.assertEqual(app.speeds[key_],values['speed_mm_s'])
                    else:
                        tuning=backend.p65_tuning(*key_)
                        self.assertEqual((tuning.kp,tuning.kd,tuning.torque_limit_nm),(values['kp'],values['kd'],values['torque_limit_nm']))
                        snapshot=backend.member_snapshot(*key_)
                        self.assertEqual(snapshot.state.tx_count,0)
                        self.assertFalse(snapshot.state.enabled)
                    self.assertEqual(app.steps[key_],values['step'])
                app.poll()
                deadline=time.monotonic()+8
                while app.pending_actions and time.monotonic()<deadline:
                    app.poll();time.sleep(.01)
                self.assertFalse(app.pending_actions)
                self.assertFalse(app.restore_failed)
            finally:
                test_multi_native.NativeMultiUiTests()._finish(app,backend)
                drain(state)

    def test_closed_native_owner_with_injected_close_error_exits_and_destroys_once(self):
        # The C++ native suite injects an actual HAL Close error. Here a real
        # mock owner completes cleanup, then an adapter injects that retained
        # ABI error/Unknown status to exercise Python finalization and Destroy.
        import test_multi_native
        helper=test_multi_native.NativeMultiUiTests()
        with tempfile.TemporaryDirectory() as root:
            app,backend=helper.make(root,{0:[1]})
            actual_close,actual_status,actual_destroy=backend.close,backend.close_status,backend.destroy
            destroys=[];closed_frames=[]
            frames=Path(root)/'A/frames.jsonl'
            def close_error():
                code=actual_close()
                if actual_status().resources_closed:
                    closed_frames.append(frames.read_bytes() if frames.exists() else b'')
                    return 2004
                return code
            def status_error():
                status=actual_status()
                if status.resources_closed:
                    status.result=2004;status.release_unknown=1
                return status
            def destroy():
                destroys.append(True)
                return actual_destroy()
            backend.close,backend.close_status,backend.destroy=close_error,status_error,destroy
            try:
                helper.wait(app,lambda:app.members[(0,1)].state.fresh and not app.members[(0,1)].state.busy,'native A initialized')
                key(app,'q')
                helper.wait(app,lambda:app.exit_ready,'closed owner Close error still restores UI')
                self.assertFalse(app.release_started);self.assertFalse(backend.handle)
                self.assertEqual(len(destroys),1)
                self.assertIn('关闭失败（错误码2004）',app.exit_receipt)
                self.assertIn('仍未知',app.exit_receipt)
                for _ in range(5):key(app,'q');app.poll()
                self.assertEqual(len(destroys),1)
                self.assertTrue(closed_frames)
                self.assertEqual(frames.read_bytes() if frames.exists() else b'',closed_frames[-1])
            finally:
                backend.close,backend.close_status,backend.destroy=actual_close,actual_status,actual_destroy
                helper._finish(app,backend)



if __name__=='__main__':unittest.main()

class TsRangePersistenceTests(unittest.TestCase):
    def test_group_and_overlay(self):
        from lift_bench.unified_config import overlay_ts_ranges, ts_state_path
        with tempfile.TemporaryDirectory() as directory:
            path = ts_state_path(Path(directory) / 'state.json')
            self.assertEqual(path.name, 'state-ts5009.json')
            state = MemberState(path)
            state.update_many({(2, 1): {'minimum': -1, 'maximum': 2},
                               (2, 32): {'minimum': 0, 'maximum': 3}})
            while state.pending:
                state.pending[0][1].result()
                state.poll()
            self.assertEqual(state.saved_revision, 1)
            loaded = MemberState(path)
            original = {'nodes': [{'node_id': 1, 'soft_min_mm': -5}]}
            result = overlay_ts_ranges(original, loaded)
            self.assertEqual(result['nodes'][0]['bench_min_mm'], -1)
            self.assertNotIn('bench_min_mm', original['nodes'][0])
            self.assertEqual(result['nodes'][0]['soft_min_mm'], -5)
            with self.assertRaises(ValueError):
                loaded.update_many({(2, 1): {'minimum': 5, 'maximum': 2},
                                    (2, 32): {'minimum': 1, 'maximum': 4}})
            self.assertEqual(loaded.member((2, 32))['minimum'], 0)


class TsSpeedPersistenceTests(unittest.TestCase):
    def test_compatibility_group_merge_and_invalid(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'state.json'
            path.write_text(json.dumps({'schema': 1, 'members': {
                'TS5009': {'1': {'minimum': -2, 'maximum': 3}},
                'A': {'1': {'speed_mm_s': 4}}}}))
            state = MemberState(path)
            self.assertEqual(state.member((2, 1)), {'minimum': -2, 'maximum': 3})
            state.update_many({(2, 1): {'speed_mm_s': 1.5},
                               (2, 2): {'speed_mm_s': 2}})
            while state.pending:
                state.pending[0][1].result()
                state.poll()
            loaded = MemberState(path)
            self.assertEqual(loaded.member((2, 1)), {'minimum': -2, 'maximum': 3, 'speed_mm_s': 1.5})
            self.assertEqual(loaded.member((2, 2)), {'speed_mm_s': 2})
            self.assertEqual(loaded.member((0, 1)), {'speed_mm_s': 4})
            for value in (0, -1, float('nan'), float('inf'), True):
                with self.subTest(value=value), self.assertRaises(ValueError):
                    loaded.update_many({(2, 1): {'speed_mm_s': value},
                                        (2, 2): {'speed_mm_s': 3}})
                self.assertEqual(loaded.member((2, 2)), {'speed_mm_s': 2})
