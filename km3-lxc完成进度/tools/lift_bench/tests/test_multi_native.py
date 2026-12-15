"""Explicit host DSO mock acceptance; no SDK, board or physical motion evidence."""
import json
import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import DEFAULTS
from lift_bench.multi_abi import MultiBackend
from lift_bench.multi_app import MultiBenchApp
from test_multi_ui import key


@unittest.skipUnless(os.environ.get('KM3_LIFT_MULTI_TEST_LIBRARY'),'explicit multi host DSO mock required')
class NativeMultiUiTests(unittest.TestCase):
    def make(self,root,ids,start_poll=True):
        settings=dict(DEFAULTS)
        members={m:[dict(id=i,scale=4. if m==0 else 1.,minimum=-50. if m==0 else -30.,maximum=50. if m==0 else 30.) for i in ids.get(m,[])] for m in (0,1)}
        backend=MultiBackend(os.environ['KM3_LIFT_MULTI_TEST_LIBRARY'],settings,members,root,mock=True,
                             powered_b_mask=sum(1<<(i-1) for i in ids.get(1,[])))
        app=MultiBenchApp(settings,lambda *_:backend,mock=True,cols=80,rows=24)
        app.backend=backend;app.started_discovery=True;app.view='main'
        app.working={m:set(ids.get(m,[])) for m in (0,1)}
        app.group_members={m:set(v) for m,v in app.working.items()}
        app.cursor={m:min(v) if v else None for m,v in app.working.items()}
        app.model=0 if app.working[0] else 1
        for m,rows in app.working.items():
            for i in rows:
                app.speeds[(m,i)]=1.  # A mm/s; B 度/s.
                app.steps[(m,i)]=.1 if m==0 else .2
                app.receipts[(m,i)]='尚无'
        if start_poll:
            app.poll()
        app._test_root=Path(root)
        return app,backend
    def wait(self,app,predicate,label,seconds=8):
        deadline=time.monotonic()+seconds
        while time.monotonic()<deadline:
            app.poll()
            if predicate():return
            time.sleep(.01)
        target=os.environ.get('KM3_LIFT_MULTI_UI_EVIDENCE')
        if target:
            import shutil
            path=Path(target)/('failure-'+app._test_root.name)
            shutil.copytree(app._test_root,path,dirs_exist_ok=True)
            (path/'failure.txt').write_text(label+': '+app.message+'\n'+repr(app.pending_actions)+'\n')
        self.fail(label+': '+app.message)
    def edit(self,app,k,value):
        key(app,k)
        if app.view!='edit':
            self.assertIn('在途请求',app.message)
            self.wait(app,lambda:app.model not in app.executions and not any(app.backend.member_snapshot(app.model,i).state.busy for i in app.working[app.model]),'visible transaction tail finishes')
            key(app,k) # A second explicit operator key, never a product retry.
        self.assertEqual(app.view,'edit',app.message)
        app.editor=str(value);key(app,'enter')
    def execute_ready(self,app,label):
        model=app.model
        self.wait(app,lambda:app.view!='review_wait',label+' admission',30)
        self.assertIn(model,app.executions,app.message)
        execution=app.executions[model]
        ticket,keys=execution['ticket'],execution['keys']
        self.wait(app,lambda:model not in app.executions,label,30)
        group=app.backend.group_snapshot(model)
        self.assertEqual((group.completed_ticket,group.execute_active,group.review_ready,group.error),(ticket,0,0,0))
        for member_key in keys:
            member=app.backend.member_snapshot(*member_key)
            self.assertEqual((member.admitted,member.phase),(1,2))
    def action(self,app,name,double=False):
        selected=app.selected_key
        key(app,name)
        if app.view!='confirm' and ('在途' in app.message or '收尾' in app.message):
            model=1 if name=='D' else selected[0]
            self.wait(app,lambda:model not in app.executions and not any(app.backend.member_snapshot(model,i).state.busy for i in app.working[model]),'visible action transaction tail finishes')
            key(app,name) # Explicit operator resubmission after visible Busy.
        self.assertNotIn(app.view, ('confirm', 'mechanical'))
        self.assertNotIn('未入队',app.message)
        self.wait(app,lambda:not app.pending_actions,'action '+name)
        affected=[(1,i) for i in app.working[1]] if name=='D' else [selected]
        for k in affected:
            self.assertNotIn('失败',app.receipts[k])
        if name=='m':
            if selected[0]==0:
                self.assertIn('机械原点已确认',app.receipts[selected])
                self.assertIn('当前位移',app.receipts[selected])
            else:
                self.assertIn('机械零反馈已读回',app.receipts[selected])
    def finish(self,app,backend):
        error=None
        try:
            self._finish(app,backend)
        except Exception as exc:
            error=str(exc)
            target=os.environ.get('KM3_LIFT_MULTI_UI_EVIDENCE')
            if target:
                import shutil
                shutil.copytree(app._test_root,Path(target)/('cleanup-failure-'+app._test_root.name),dirs_exist_ok=True)
            raise
        finally:
            target=os.environ.get('KM3_LIFT_MULTI_UI_EVIDENCE')
            if target:
                p=Path(target);p.mkdir(parents=True,exist_ok=True)
                (p/('cleanup-'+app._test_root.name+'.json')).write_text(json.dumps(dict(mock=True,handle_released=not bool(backend.handle),error=error))+'\n')
    def _finish(self,app,backend):
        if backend.handle:
            baselines={(m,i):backend.action_result(m,i,2)[0] for m,ids in app.working.items() for i in ids}
            backend.stop_all()
            deadline=time.monotonic()+4
            while not all(backend.action_result(*k,2)[0]>v for k,v in baselines.items()) and time.monotonic()<deadline:
                time.sleep(.01)
            for m,ids in app.working.items():
                for i in ids:
                    baseline=backend.action_result(m,i,3)[0]
                    deadline=time.monotonic()+4
                    while True:
                        code=backend.request(m,i,3,confirmations=2)
                        if code==0:break
                        if code!=2002 or time.monotonic()>=deadline:
                            raise AssertionError('mock cleanup DISABLE admission failed '+str((m,i,code)))
                        time.sleep(.01) # Admission-only Busy: no FD was admitted.
                    while backend.action_result(m,i,3)[0]<=baseline and time.monotonic()<deadline:time.sleep(.01)
                    if backend.action_result(m,i,3)[0]<=baseline:
                        raise AssertionError('mock cleanup missing retained DISABLE terminal '+str((m,i)))
            deadline=time.monotonic()+1
            code=backend.close()
            while code and time.monotonic()<deadline:
                time.sleep(.01);code=backend.close()
            if code:
                deadline=time.monotonic()+4
                code=backend.release_unknown(2)
                while code==2002 and time.monotonic()<deadline:
                    time.sleep(.01);code=backend.release_unknown(2)
                if code:
                    raise AssertionError('mock cleanup release failed; handle retained '+str(code))
            backend.destroy()
        if app.pool:app.pool.shutdown(wait=True)
    def evidence(self,root,label,app):
        target=os.environ.get('KM3_LIFT_MULTI_UI_EVIDENCE')
        if target:
            import shutil
            path=Path(target)/label
            shutil.copytree(root,path,dirs_exist_ok=True)
            (path/'ui-final.txt').write_text('\n'.join(app.build().to_lines())+'\n')
    def test_pmmp_scale_4_to_8_keeps_one_mm_s_setting_and_frozen_review(self):
        with tempfile.TemporaryDirectory() as root:
            app,backend=self.make(root,{0:[1]})
            try:
                self.wait(app,lambda:app.members[(0,1)].state.fresh,'A feedback for mm/s')
                self.assertEqual(backend.library.km3_lift_bench_linear_speed_abi_version(),1)
                self.assertEqual(app.speeds[(0,1)],1)
                for scale in (4,8):
                    # Calibration remains a disabled native action. The UI
                    # changes no speed value when its native scale changes.
                    self.action(app,'m',True)
                    self.edit(app,'c',scale)
                    self.wait(app,lambda:not app.pending_actions,'A scale readback for mm/s')
                    self.assertEqual(app.effective[(0,1)].scale,scale)
                    self.assertEqual(app.speeds[(0,1)],1)
                    self.assertIn('[s]1mm/s','\n'.join(app.build().to_lines()).replace(' ',''))
                    self.action(app,'e')
                    self.edit(app,'r',.2)
                    self.wait(app,lambda:app.view!='review_wait','A mm/s review at scale '+str(scale),30)
                    self.assertEqual(app.view,'main',app.message)
                    state=backend.member_snapshot(0,1).state
                    self.assertEqual((state.review_input_speed,state.review_speed),(1,1))
                    frozen=app.executions[app.model]['frozen'][0]
                    self.assertEqual((frozen['speed'],frozen['speed_unit']),(1,'mm/s'))
                    self.assertEqual(app.motion_targets[(0,1)]['speed'],1)
                    self.execute_ready(app,'A mm/s execution scale '+str(scale))
                    key(app,'esc')
                    self.wait(app,lambda:not backend.member_snapshot(0,1).state.busy,'A review cancellation tail')
                self.evidence(root,'native-A-mm-s-scale',app)
            finally:
                self.evidence(root,'native-A-mm-s-scale',app)
                self.finish(app,backend)
    def test_pmmp_two_members_scale_range_absolute_relative_and_group(self):
        with tempfile.TemporaryDirectory() as root:
            app,backend=self.make(root,{0:[1,7]})
            try:
                self.wait(app,lambda:all(s.state.fresh for s in app.members.values()),'A feedback')
                self.action(app,'m',True)
                self.assertIn('机械原点已确认',app.receipts[(0,1)])
                self.assertFalse(backend.member_snapshot(0,1).state.enabled)
                self.edit(app,'c',5)
                self.wait(app,lambda:not app.pending_actions,'A calibration')
                self.assertAlmostEqual(app.effective[(0,1)].scale,5)
                self.assertAlmostEqual(app.effective[(0,7)].scale,4)
                self.edit(app,'l','-20,20')
                self.wait(app,lambda:not app.pending_actions,'A range')
                self.assertAlmostEqual(app.effective[(0,1)].minimum,-20)
                for i in (1,7):
                    app.cursor[0]=i;self.action(app,'e')
                self.edit(app,'s',.8)  # 0.8 mm/s preserves the former 12 rpm at 4 mm/rev; below native limits.
                self.edit(app,'r',.2)
                self.wait(app,lambda:app.view!='review_wait','A relative review',30)
                self.assertEqual(app.view,'main',app.message)
                self.execute_ready(app,'A single execution')
                key(app,'g')
                self.edit(app,'s',1)  # Explicit mm/s, independent of this member's scale.
                self.edit(app,'p',.1)
                self.wait(app,lambda:app.view!='review_wait','A group review',30)
                self.assertEqual(app.view,'main',app.message)
                self.assertEqual(len(app.executions[app.model]['frozen']),2)
                self.execute_ready(app,'A group execution')
                group=backend.group_snapshot(0)
                self.assertFalse(group.execute_active)
                self.assertEqual(group.selected_count,2)
                self.evidence(root,'native-A',app)
            finally:
                self.evidence(root,'native-A',app)
                self.finish(app,backend)
    def test_p65_silent_open_q_then_explicit_all_fd_zero_and_group(self):
        with tempfile.TemporaryDirectory() as root:
            app,backend=self.make(root,{1:[1,4]},start_poll=False)
            try:
                initial = [backend.member_snapshot(1, i).state for i in (1, 4)]
                self.assertTrue(all(not s.fresh for s in initial))
                self.assertTrue(all(not s.online for s in initial))
                self.assertEqual(app.startup_acquisition_state, 'idle')
                handle=backend.handle
                with self.assertRaisesRegex(RuntimeError,'保留句柄'):backend.destroy()
                self.assertEqual(backend.handle,handle)
                # q can close an observation-only owner as Unknown without FD.
                # Native completion remains the cleanup fence.
                key(app,'q');app.poll()
                frames=Path(root)/'B'/'frames.jsonl'
                before=frames.read_text() if frames.exists() else ''
                self.assertNotIn('"direction":"TX"',before)
                self.wait(app,lambda:app.exit_ready,'observation-only q completes Unknown cleanup')
                self.assertIn('结果仍未知',app.exit_receipt)
                self.assertNotIn('"direction":"TX"',frames.read_text() if frames.exists() else '')
                self.evidence(root,'native-B-observation-only-exit',app)
            finally:
                self.evidence(root,'native-B-observation-only-exit',app)
                self.finish(app,backend)
        with tempfile.TemporaryDirectory() as root:
            app,backend=self.make(root,{1:[1,4]},start_poll=False)
            try:
                # Establish an actual enabled HOLD so q has a native blocker;
                # a zero-TX observation-only owner may already be closing.
                app.poll()
                self.wait(app,lambda:app.startup_acquisition_state=='satisfied' and not app.pending_actions,'startup disabled capture')
                self.action(app,'e')
                key(app,'q')
                self.assertFalse(app.release_started)
                self.action(app,'D',True)
                self.wait(app,lambda:app.exit_ready or all(s.state.fresh and not s.state.enabled for s in app.members.values()),'D confirmed or completed close')
                for identity in app.working[1]:
                    self.assertIn('新鲜失能状态已观测',app.receipts[(1,identity)])
                self.wait(app,lambda:app.exit_ready or app.release_eligible(),'silent direct q then D reaches exit boundary')
                if not app.exit_ready:
                    key(app,'u');key(app,'enter');key(app,'y')
                    self.wait(app,lambda:app.exit_ready,'explicit unknown release after silent direct q')
                    self.assertIn('结果仍未知',app.exit_receipt)
                self.evidence(root,'native-B-silent-exit',app)
            finally:
                self.evidence(root,'native-B-silent-exit',app)
                self.finish(app,backend)
        # A fresh session covers control; closing is deliberately irreversible.
        with tempfile.TemporaryDirectory() as root:
            app,backend=self.make(root,{1:[1,4]})
            try:
                self.wait(app,lambda:app.startup_acquisition_state == 'satisfied' and not app.pending_actions,
                          'automatic startup all-B acquisition finishes')
                for identity in (1, 4):
                    sequence, result = backend.action_result(1, identity, 17)
                    self.assertGreater(sequence, 0)
                    self.assertEqual(result, 0)
                    self.assertFalse(backend.member_snapshot(1, identity).state.enabled)
                baseline=backend.action_result(1,1,11)[0]
                self.action(app,'!')
                self.assertGreater(backend.action_result(1,1,11)[0],baseline)
                self.assertFalse(app.pending_actions)
                for i in (1,4):
                    app.cursor[1]=i;self.action(app,'e')
                    self.action(app,'!')
                other_stop=backend.action_result(1,1,2)[0]
                current_stop=backend.action_result(1,4,2)[0]
                key(app,'x')
                self.wait(app,lambda:backend.action_result(1,4,2)[0]>current_stop,'current-member Stop')
                self.assertEqual(backend.action_result(1,1,2)[0],other_stop)
                self.assertTrue(backend.member_snapshot(1,1).state.enabled)
                self.action(app,'m',True)
                op=backend.member_snapshot(1,4).zero_operation
                self.assertEqual((op.phase,op.zero_readback_confirmed,op.persistence_verified),(2,1,0))
                self.assertFalse(backend.member_snapshot(1,4).state.enabled)
                self.action(app,'e')
                self.action(app,'!')
                from lift_bench.multi_render import member_rows
                for _ in range(30):
                    app.poll()
                    for i in (1,4):
                        self.assertNotIn('主机忙','\n'.join(member_rows(app,(1,i))))
                    time.sleep(.005)
                self.wait(app,lambda:app.members[(1,4)].motion.stationary_observed,'B native stable observation')
                self.edit(app,'l','-20,20');self.wait(app,lambda:not app.pending_actions,'B range')
                self.assertEqual((app.effective[(1,4)].minimum,app.effective[(1,4)].maximum),(-20,20))
                key(app,'g');key(app,'s');self.assertIn('不提供限速',app.message);self.edit(app,'p',.1)
                self.wait(app,lambda:app.view!='review_wait','B group review',30)
                self.assertEqual(app.view,'main',app.message)
                self.execute_ready(app,'B group execute')
                group=backend.group_snapshot(1)
                self.assertFalse(group.execute_active)
                self.assertEqual(group.selected_count,2)
                self.evidence(root,'native-B',app)
            finally:
                self.evidence(root,'native-B',app)
                self.finish(app,backend)

if __name__=='__main__':unittest.main()
