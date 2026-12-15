"""Multi UI state matrix, stable identities, exact native tickets and pure Grid."""
import copy
import ctypes as C
import json
import os
from pathlib import Path
import sys
import time
import unittest
from types import SimpleNamespace
from unittest.mock import MagicMock, patch
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import DEFAULTS, Snapshot, FaultStatus, NativePositionState
from lift_bench.multi_abi import (MultiBackend, MultiConfig, MemberConfig, Target, ReviewRequest,
    MemberSnapshot, GroupSnapshot, EffectiveConfig)
from lift_bench.multi_app import MultiBenchApp
from lift_bench.multi_render import page_rows
from tui import _display_width


def key(app, name):
    return app.dispatch_key(name, {"enter":10,"tab":9,"esc":27,"up":-2,"down":-3,
        "pgup":-4,"pgdn":-5}.get(name, ord(name) if len(name)==1 else -1))


class MultiDiscoveryTests(unittest.TestCase):
    def test_auto_discovery_has_no_manual_request(self):
        from test_discovery_ui import FakeDiscovery, discovered
        native = FakeDiscovery(discovered((1,), (), 1, False))
        native.snap.probe_sent = 1
        app = MultiBenchApp(dict(DEFAULTS), None, mock=True,
                            discovery_factory=lambda: native, cols=80, rows=24)
        self.addCleanup(lambda: app.pool.shutdown() if app.pool else None)
        app.poll()
        for _ in range(100):
            app.poll()
            if app.discovery:
                break
            time.sleep(.002)
        for _ in range(3):
            key(app, "d"); key(app, "y"); app.poll()
            text = "\n".join(page_rows(app))
            self.assertIn("一次失能已请求", text)
            self.assertNotIn("scanning", text)
        native.confirm_p65.assert_not_called()
        self.assertEqual(app.view, "discovery")


class FakeMulti:
    def __init__(self, members=None):
        self.ids = members or {0:[1,7],1:[1,4]}
        self.snapshots, self.configs, self.results = {}, {}, {}
        self.fault_statuses = {}
        self.position_cache = {}
        for model, ids in self.ids.items():
            for identity in ids:
                k = (model, identity)
                s = self.snapshots[k] = MemberSnapshot(model=model,id=identity)
                self.fault_statuses[k] = FaultStatus(valid=1, fresh=1)
                s.state = Snapshot(online=1, fresh=1, enabled=1, position=identity)
                self.position_cache[k] = NativePositionState(applicable=model, valid=model, kp=500, kd=.2, arrival_timeout_us=30000000)
                s.motion.applicable = model
                s.diagnostics.applicable = model
                self.configs[k] = EffectiveConfig(model=model, id=identity, scale=4 if model==0 else 1, minimum=-50 if model==0 else -30, maximum=50 if model==0 else 30)
        self.groups = {m:GroupSnapshot(model=m,member_count=len(self.ids.get(m,[]))) for m in (0,1)}
        self.requests, self.ranges, self.reviews, self.executes, self.invalidations = [],[],[],[],[]
        self.stops = self.closes = self.destroys = self.releases = 0
        self.request_code = self.review_code = self.execute_code = self.range_code = 0
        self.close_code = self.release_code = 2002

    def member_snapshot(self,*k): return copy.copy(self.snapshots[k])
    def native_position(self,*k): return copy.copy(self.position_cache[k])
    def fault_status(self,*k): return copy.copy(self.fault_statuses[k])
    def effective_config(self,*k): return copy.copy(self.configs[k])
    def group_snapshot(self,m): return copy.copy(self.groups[m])
    def action_result(self,m,i,a): return self.results.get((m,i,a),(0,0))
    def request(self,*args): self.requests.append(args); return self.request_code
    def set_range(self,*args): self.ranges.append(args); return self.range_code
    def review(self,m,t,targets):
        self.reviews.append((m,t,copy.deepcopy(targets)))
        if not self.review_code:
            g=self.groups[m]; g.review_ready=0; g.completed_ticket=0; g.review_ticket=t; g.error=0
        return self.review_code
    def finish_review(self,m,rc=0):
        _,ticket,targets=next(row for row in reversed(self.reviews) if row[0]==m)
        g=self.groups[m]; g.completed_ticket=ticket; g.error=rc; g.review_ready=int(rc==0)
        for t in targets:
            s=self.snapshots[(m,t['id'])].state
            s.review_ready=int(rc==0); s.review_target=t['value']+(s.position if t['relative'] else 0)
            s.review_speed=t['speed']; s.review_input_speed=t['speed']
    def execute(self,m,t):
        self.executes.append((m,t))
        if not self.execute_code:
            self.groups[m].review_ready=0; self.groups[m].execute_active=1
        return self.execute_code
    def invalidate(self,m):
        self.invalidations.append(m)
        g=self.groups[m]
        if g.review_ticket:
            g.completed_ticket=g.review_ticket; g.error=2005
        g.review_ready=0
        return 0
    def acquire_p65_disabled(self,t,c):
        self.requests.append(('acquire',t,c)); return self.request_code
    def stop_all(self): self.stops+=1; return 0
    def close(self): self.closes+=1; return self.close_code
    def destroy(self): self.destroys+=1
    def release_unknown(self,c): self.releases+=1; return self.release_code


def fixture(ids=None, size=(80,24)):
    fake=FakeMulti(ids)
    app=MultiBenchApp(dict(DEFAULTS),lambda *_:fake,mock=True,async_backend=False,cols=size[0],rows=size[1])
    app.backend=fake; app.started_discovery=True; app.view='main'
    app.working={m:set(fake.ids.get(m,[])) for m in (0,1)}
    app.group_members={m:set(v) for m,v in app.working.items()}
    app.cursor={m:min(v) if v else None for m,v in app.working.items()}
    for m,ids_ in app.working.items():
        for i in ids_:
            app.speeds[(m,i)]=1.  # A mm/s; B 度/s.
            app.steps[(m,i)]=.1 if m==0 else .2
            app.receipts[(m,i)]='尚无本台结果'
    app.poll()
    return app,fake


class MultiUiTests(unittest.TestCase):
    def setUp(self): self.app,self.fake=fixture()
    def edit(self,k,text):
        key(self.app,k); self.app.editor=str(text); key(self.app,'enter')
    def ready(self):
        self.edit('r',2); self.fake.finish_review(self.app.model); self.app.poll()

    def test_identity_stays_stable_and_per_member_speed_target_range(self):
        self.edit('s',0.8)
        key(self.app,'down'); self.assertEqual(self.app.selected_key,(0,7))
        self.assertEqual(self.app.speeds[(0,7)],1)
        self.edit('s',1.2)
        for _ in range(20): self.app.poll()
        self.assertEqual(self.app.selected_key,(0,7))
        self.assertEqual((self.app.speeds[(0,1)],self.app.speeds[(0,7)]),(0.8,1.2))
        self.edit('l','-10,20')
        self.assertEqual(self.fake.ranges,[(0,7,-10,20)])
        self.assertEqual(self.app.effective[(0,7)].minimum,-50)
        self.fake.configs[(0,7)].minimum=-10
        self.fake.configs[(0,7)].maximum=20
        self.fake.results[(0,7,16)]=(1,0)
        self.app.poll()
        self.assertIn('有效读回 [-10,20]',self.app.message)
        self.assertEqual(self.app.effective[(0,1)].minimum,-50)

    def test_range_outside_current_or_invalid_finite_is_rejected_without_io(self):
        self.fake.snapshots[(0,1)].state.position = 0
        self.app.poll()
        for text in ('2,4','3,1','nan,8','-1,inf','1','a,b'):
            with self.subTest(text=text):
                self.edit('l',text)
                self.assertEqual(self.fake.ranges,[])
                self.assertEqual(self.app.view,'edit')
                key(self.app,'esc')

    def test_b_range_waits_for_cached_stable_observation_without_auto_submit(self):
        key(self.app,'tab');self.edit('l','-10,20')
        self.assertEqual(self.fake.ranges,[])
        self.assertEqual(self.app.view,'edit')
        self.assertIn('位置稳定观测尚未建立',self.app.message)
        self.fake.snapshots[(1,1)].motion.stationary_observed=1
        self.app.poll();self.assertEqual(self.fake.ranges,[])
        key(self.app,'enter')
        self.assertEqual(self.fake.ranges,[(1,1,-10,20)])

    def test_calibration_reads_effective_cache_not_mutable_settings(self):
        self.edit('c',6)
        self.fake.configs[(0,1)].scale=5.75
        self.fake.results[(0,1,9)]=(1,0)
        self.app.poll()
        self.assertEqual(self.app.settings['mm_per_rev'],4)
        self.assertIn('5.75 mm/转',self.app.message)
        self.assertIn('5.75 mm/转','\n'.join(page_rows(self.app,plain=True)))

    def test_count_one_review_unique_ticket_and_execute_once(self):
        self.ready()
        self.assertEqual(self.fake.reviews[-1][0:2],(0,1))
        self.assertEqual(self.app.executions[0]['frozen'][0]['absolute'],3)
        self.assertEqual(self.app.view,'main')
        key(self.app,'enter'); key(self.app,'y'); key(self.app,'y')
        self.assertEqual(self.fake.executes,[(0,1)])
        self.app.poll()
        self.assertIn(0,self.app.executions)
        self.fake.groups[0].execute_active=0
        self.fake.snapshots[(0,1)].phase=4
        self.app.poll()
        self.assertNotIn(0,self.app.executions)
        self.assertIn('未知',self.app.message)

    def test_explicit_execute_busy_keeps_ticket_without_automatic_retry(self):
        # Enter consumed this intent; a rejected execute cannot be revived by y.
        self.fake.execute_code=2002
        self.ready()
        self.assertEqual(self.app.view,'main')
        self.assertIsNone(self.app.review_state)
        self.assertIn('本次未入队',self.app.message)
        for _ in range(10):self.app.poll()
        self.assertEqual(self.fake.executes,[(0,1)])
        self.fake.execute_code=0;key(self.app,'y');key(self.app,'enter')
        self.assertEqual(self.fake.executes,[(0,1)])
        self.assertIsNone(self.app.review_state)

    def test_ramp_done_waits_for_actual_target_and_logs_error_without_confirmation(self):
        from lift_bench.multi_render import member_rows
        key(self.app,'tab');self.edit('p',1.5)
        self.fake.finish_review(1);self.app.poll();key(self.app,'y')
        member=self.fake.snapshots[(1,1)]
        member.admitted=1;member.first_start_tx_us=int(time.monotonic()*1e6)
        member.motion.trajectory_active=0;member.motion.stationary_observed=1
        member.state.position=1.0;member.phase=1
        self.fake.groups[1].first_start_tx_us=member.first_start_tx_us
        logger=MagicMock();logger.record.return_value=True;logger.status.return_value={};self.app.logger=logger
        self.app.poll()
        text='\n'.join(member_rows(self.app,(1,1)))
        self.assertIn('等待实际目标反馈/稳定观测',text)
        self.assertIn('误差-0.5000度',text)
        self.assertIn(1,self.app.executions)
        logged=[c for c in logger.record.call_args_list if c.args[0]=='execute_waiting_actual_feedback']
        self.assertEqual(logged[-1].kwargs['members'][0]['error'],-.5)
        self.assertFalse(any(c.args[0]=='execute_finished' for c in logger.record.call_args_list))

    def test_native_user_transaction_tail_is_busy_even_without_ui_pending(self):
        self.fake.snapshots[(0,1)].state.busy=1
        key(self.app,'s')
        self.assertEqual(self.app.view,'main')
        self.assertIn('在途请求',self.app.message)
        self.fake.snapshots[(0,1)].state.busy=0
        key(self.app,'s');self.assertEqual(self.app.view,'edit')

    def test_group_targets_freeze_each_absolute_speed_and_range(self):
        self.app.speeds[(0,1)] = .8
        self.app.speeds[(0,7)] = 1.2
        key(self.app,'g')
        self.edit('r',2)
        self.assertEqual(len(self.fake.reviews),1)
        key(self.app,'R')
        self.assertEqual(self.fake.reviews[-1][2],[dict(id=1,relative=True,value=2.,speed=0.8,speed_unit="mm/s"),dict(id=7,relative=True,value=2.,speed=1.2,speed_unit="mm/s")])
        self.fake.finish_review(0); self.app.poll()
        frozen=copy.deepcopy(self.app.executions[0]['frozen'])
        self.assertEqual([x['absolute'] for x in frozen],[3,9])
        key(self.app,'down')  # Selection no longer changes an already submitted execution.
        self.assertIn(0,self.app.executions)
        self.assertEqual(self.app.selected_key,(0,7))
        key(self.app,'y'); self.assertEqual(self.fake.executes,[(0,1)])

    def test_review_failed_raw_code_cancel_timeout_late_result_no_authority(self):
        for code in (2003,2004,2005):
            self.app,self.fake=fixture()
            self.edit('p',3); self.fake.finish_review(0,code); self.app.poll()
            self.assertIsNone(self.app.review_state)
            self.assertIn(str(code),self.app.message)
            self.assertEqual(self.app.view,'edit')
            self.assertEqual(float(self.app.editor),3)
        self.app,self.fake=fixture()
        self.edit('r',2)
        self.app.review_watch[0]['started']-=31
        self.app.poll()
        self.assertIn('超时',self.app.message)
        self.assertIsNone(self.app.review_state)
        self.fake.finish_review(0)
        self.app.poll(); key(self.app,'y')
        self.assertEqual(self.fake.executes,[])
        self.assertEqual(self.app.view,'main')

    def test_stale_ticket_rejected_and_speed_selection_help_cancel_authority(self):
        for action in ('esc','tab','?',' ','s'):
            self.app,self.fake=fixture()
            self.edit('r',2)
            key(self.app,action)
            self.fake.finish_review(0);self.app.poll();key(self.app,'y')
            self.assertEqual(self.fake.executes,[])
            self.assertIsNone(self.app.review_state)
        self.app,self.fake=fixture();self.edit('r',2)
        self.fake.finish_review(0);self.fake.groups[0].review_ticket=999
        self.app.poll();key(self.app,'y')
        self.assertEqual(self.fake.executes,[])

    def test_mechanical_direct_action_keeps_original_member_result(self):
        key(self.app,'tab'); key(self.app,'m')
        self.assertEqual(self.fake.requests,[(1,1,15,0,1.,2)])
        key(self.app,'down'); self.assertEqual(self.app.selected_key,(1,4))
        for _ in range(3): self.app.poll(); key(self.app,'enter'); key(self.app,'y')
        self.assertEqual(len(self.fake.requests),1)
        op=self.fake.snapshots[(1,1)].zero_operation
        self.fake.results[(1,1,15)]=(99,0)
        self.app.poll(); self.assertIn((1,1),self.app.pending_actions)
        op.operation_seq=1; op.active=1; op.stage=3; op.fd_admitted=1
        self.app.poll(); key(self.app,'esc')
        self.assertIn((1,1),self.app.pending_actions)
        op.active=0; op.stage=6; op.phase=4; op.error=2004
        self.app.poll(); self.assertNotIn((1,1),self.app.pending_actions)
        self.assertIn('本次未发送EF',self.app.receipts[(1,1)])
        self.assertFalse(any(isinstance(x[0],int) and x[2] in (1,3,11) for x in self.fake.requests))

    def test_zero_unknown_never_success_and_confirmed_is_not_persistence(self):
        for phase,admitted,readback in ((4,1,0),(2,1,1)):
            self.app,self.fake=fixture(); key(self.app,'tab')
            for k in ('m','enter','y'): key(self.app,k)
            op=self.fake.snapshots[(1,1)].zero_operation
            op.operation_seq=1; op.stage=6; op.ef_admitted=admitted; op.phase=phase; op.ef_phase=phase; op.zero_readback_confirmed=readback
            self.app.poll()
            text=self.app.receipts[(1,1)]
            self.assertEqual('已读回' in text,phase==2)
            self.assertIn('掉电保持待验证',text) if phase==2 else self.assertIn('EF结果未知，不重发',text)

    def test_all_p65_acquire_is_explicit_double_confirm_only(self):
        key(self.app,'D')
        self.assertEqual(self.fake.requests,[('acquire',1,2)])
        self.app.poll(); key(self.app,'enter'); key(self.app,'y')
        self.assertEqual(self.fake.requests,[('acquire',1,2)])
        self.assertEqual(set(self.app.pending_actions),{(1,1),(1,4)})
        for i in (1,4): self.fake.results[(1,i,17)]=(1,0)
        self.app.poll(); self.assertFalse(self.app.pending_actions)
        self.assertIn('新鲜失能状态已观测',self.app.receipts[(1,1)])

    def test_stop_quit_available_all_views_and_release_serializes(self):
        for view in ('main','edit','confirm','help','review','review_wait','exit'):
            self.app.view=view
            before=self.fake.stops
            key(self.app,' '); self.assertEqual(self.fake.stops,before+1)
            key(self.app,'x'); self.assertEqual(self.fake.requests[-1][2],2)
        key(self.app,'q'); self.assertTrue(self.app.exiting)
        before=len(self.fake.requests)
        for name in ('e','m','r','p','z','R'): key(self.app,name)
        self.assertEqual(len(self.fake.requests),before)
        self.app.release_started=True
        before=self.fake.stops
        for name in (' ','x','q'): key(self.app,name)
        self.assertEqual(self.fake.stops,before)

    def test_silent_b_direct_quit_keeps_D_and_per_member_disable_then_unknown_release(self):
        self.app,self.fake=fixture({0:[],1:[1,4]})
        self.app.model=1
        for s in self.fake.snapshots.values():
            s.state.fresh=s.state.online=s.state.enabled=0
        self.app.poll();key(self.app,'q')
        self.assertTrue(self.app.exiting)
        self.assertFalse(self.app.exit_ready)
        self.assertEqual(self.fake.requests,[])
        key(self.app,'D')
        self.assertEqual(self.app.view,'exit')
        key(self.app,'enter');self.app.poll();key(self.app,'y')
        self.assertEqual(self.fake.requests,[('acquire',1,2)])
        for i in (1,4):
            self.fake.results[(1,i,17)]=(1,2004)
            self.fake.snapshots[(1,i)].motion.resource_release_eligible=1
        self.app.poll()
        self.assertIn('2004',self.app.receipts[(1,1)])
        self.assertTrue(self.app.release_eligible())
        key(self.app,'d');key(self.app,'enter');key(self.app,'y')
        self.assertEqual(self.fake.requests[-1][0:3],(1,1,3))
        self.fake.results[(1,1,3)]=(1,2004);self.app.poll()
        key(self.app,'u');key(self.app,'enter');key(self.app,'y')
        self.assertTrue(self.app.release_started)
        before=self.fake.stops;key(self.app,' ')
        self.assertEqual(self.fake.stops,before)
        if self.app.pool:self.app.pool.shutdown(wait=True)

    def test_discovery_selects_real_ids_caps_and_requires_all_observed_b(self):
        app=MultiBenchApp(dict(DEFAULTS),lambda *_:self.fake,mock=True,cols=80,rows=24)
        app.started_discovery=app.discovery_complete=True
        app.discovery_state='results'
        app.candidate_ids={0:list(range(1,11)),1:[1,4]}
        app.cursor={0:1,1:1}
        for _ in range(9):
            key(app,'j');key(app,'down')
        self.assertEqual(len(app.working[0]),8)
        key(app,'enter');self.assertIsNone(app.task)
        self.assertIn('超过上限',app.message)
        # The operator cannot hide additional discovered devices by truncating
        # the workset; rescan a supported physical set before opening.
        app.candidate_ids[0] = list(range(1,9))
        self.assertTrue(app.discovery_open_rejected)
        app.discovery_open_rejected = False  # Explicitly simulate a fresh scan.
        key(app,'tab');key(app,'j');key(app,'down');key(app,'j')
        self.assertEqual(app.working[1],{1,4})
        cursor=app.cursor[1]
        app._open_multi()
        deadline=time.monotonic()+1
        while not app.backend and time.monotonic()<deadline:
            app._collect_multi_task();time.sleep(.001)
        self.assertIs(app.backend,self.fake)
        self.assertEqual(app.cursor[1],cursor)
        if app.pool:app.pool.shutdown(wait=True)

    def test_logger_nonblocking_state_changes_only_and_visible_failure(self):
        logger=MagicMock();logger.record.return_value=True;logger.status.return_value={}
        self.app.logger=logger
        self.app.last_log_states={}
        self.app.poll()
        initial=logger.record.call_count
        for _ in range(20):self.app.poll()
        self.assertEqual(logger.record.call_count,initial)
        self.fake.snapshots[(0,1)].state.alarm=1;self.app.poll()
        self.assertEqual(logger.record.call_count,initial+1)
        logger.status.return_value=dict(errors=1,dropped=2)
        self.app.poll();self.assertIn('错误1/丢弃2',self.app.log_error)

    def test_p65_periodic_hold_is_not_host_busy_but_user_pending_is(self):
        from lift_bench.multi_render import member_rows
        key(self.app,'tab')
        s=self.fake.snapshots[(1,1)]
        s.motion.host_action_active=1
        s.state.busy=0
        for _ in range(30):
            self.app.poll()
            self.assertNotIn('主机忙','\n'.join(member_rows(self.app,(1,1))))
        s.state.busy=1;self.app.poll()
        self.assertIn('主机忙','\n'.join(member_rows(self.app,(1,1))))

    def test_enable_reages_native_cache_before_choosing_capture_confirmation(self):
        key(self.app,'tab')
        self.assertTrue(self.app.members[(1,1)].state.fresh)
        self.fake.snapshots[(1,1)].state.fresh=0
        key(self.app,'e')
        self.assertEqual(self.app.view,'main')
        self.assertEqual(self.fake.requests,[(1,1,14,0,1.,2)])

    def test_single_model_worksets_empty_other_side(self):
        for ids in ({0:[1,2],1:[]},{0:[],1:[1,4]}):
            app,fake=fixture(ids)
            app.model=0 if ids[0] else 1
            key(app,'m'); self.assertEqual(app.view,'main')
            self.assertEqual(fake.requests,[(app.model,1,15 if app.model else 10,0,1.,2)])

    def test_quarantined_a_release_uses_native_boundary_not_alarm_guess(self):
        app,fake=fixture({0:[1,7],1:[]}); key(app,'q')
        for s in fake.snapshots.values():
            s.state.alarm=s.state.fault=1; s.state.fresh=0; s.state.enabled=s.state.moving=1
        app.poll(); self.assertFalse(app.release_eligible())
        key(app,'u'); self.assertEqual(fake.releases,0)
        for s in fake.snapshots.values():
            s.transport_uncertain=1; s.motion.resource_release_eligible=1
        app.poll(); self.assertTrue(app.release_eligible())
        key(app,'u'); self.assertTrue(app.release_started)
        self.assertEqual(fake.releases,1)
        self.assertIn('物理结果仍未知',app.message)
        key(app,'enter'); key(app,'y'); self.assertEqual(fake.releases,1)

    def test_layout_floor_hazards_review_scroll_and_too_small(self):
        output=os.environ.get('KM3_LIFT_MULTI_UI_EVIDENCE')
        for size in ((80,24),(60,20),(120,36)):
            for view in ('main','confirm','review','help','edit'):
                app,fake=fixture(size=size)
                if view=='confirm': key(app,'tab'); key(app,'m')
                elif view=='edit': key(app,'l')
                elif view=='review':
                    app.drafts[(0,1)]=dict(relative=False,value=3)
                    app._start_review([(0,1)]); fake.finish_review(0); app.poll()
                else: app.view=view
                lines=app.build().to_lines()
                self.assertEqual([_display_width(x) for x in lines],[size[0]]*size[1])
                with patch.dict(os.environ,{'NO_COLOR':'1'}):
                    self.assertNotRegex(''.join(app.render_frame(None,lines)),r'\x1b\[[0-9;]*m')
                linear=''.join(x.strip() for x in lines)
                if view=='confirm':
                    self.assertEqual(fake.requests,[(1,1,15,0,1.,2)])
                    self.assertEqual(app.view,'main')
                    self.assertNotIn('y 确认执行',linear)
                if output:
                    p=Path(output);p.mkdir(parents=True,exist_ok=True)
                    (p/('%s-%dx%d.txt'%(view,*size))).write_text('\n'.join(lines)+'\n')
        app,fake=fixture(size=(40,12)); key(app,'m'); self.assertNotEqual(app.view,'confirm')
        key(app,' ');self.assertEqual(fake.stops,1)
        self.assertIn('终端过小','\n'.join(app.build().to_lines()))


class MultiAbiTests(unittest.TestCase):
    def test_layout_frozen(self):
        self.assertEqual([C.sizeof(t) for t in (MemberConfig,MultiConfig,Target,ReviewRequest,MemberSnapshot,GroupSnapshot,EffectiveConfig)],
            [32,2176,24,216,568,96,48])
        self.assertEqual(MemberSnapshot.state.offset,40)
        self.assertEqual(MemberSnapshot.zero_operation.offset,456)
    def test_queries_validate_before_call_and_initialize_exact_version(self):
        backend=MultiBackend.__new__(MultiBackend);backend.library=MagicMock();backend.handle=123
        for m,i in ((-1,1),(1,7),(0,128),(True,1),(0,True)):
            with self.assertRaises(ValueError): backend.member_snapshot(m,i)
        def query(handle,m,i,ptr):
            s=C.cast(ptr,C.POINTER(EffectiveConfig)).contents
            self.assertEqual((handle,m,i,s.size,s.abi_version),(123,0,7,48,1));s.scale=8
            return 0
        backend.library.km3_lift_multi_effective_config.side_effect=query
        self.assertEqual(backend.effective_config(0,7).scale,8)
        backend.library.km3_lift_multi_effective_config.side_effect=None
        backend.library.km3_lift_multi_effective_config.return_value=1001
        with self.assertRaisesRegex(RuntimeError,'1001'): backend.effective_config(0,7)
    def test_premature_destroy_keeps_handle_until_resources_closed(self):
        backend=MultiBackend.__new__(MultiBackend);backend.library=MagicMock();backend.handle=123
        closed=False
        def query(handle,m,ptr):
            s=C.cast(ptr,C.POINTER(GroupSnapshot)).contents;s.resources_closed=int(closed);return 0
        backend.library.km3_lift_multi_group_snapshot.side_effect=query
        with self.assertRaisesRegex(RuntimeError,'保留句柄'):backend.destroy()
        self.assertEqual(backend.handle,123)
        backend.library.km3_lift_multi_destroy.assert_not_called()
        closed=True;backend.destroy()
        self.assertIsNone(backend.handle)
        backend.library.km3_lift_multi_destroy.assert_called_once_with(123)


if __name__=='__main__': unittest.main()
