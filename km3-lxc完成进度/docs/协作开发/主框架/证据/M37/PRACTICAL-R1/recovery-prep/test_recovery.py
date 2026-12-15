#!/usr/bin/env python3
"""Offline only; reuses the frozen deterministic ABI peer, never loads CAN."""
import contextlib
import copy
import importlib.util
import io
import json
import signal
from pathlib import Path
import tempfile
import unittest
from unittest import mock

HERE = Path(__file__).resolve().parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


p = load('recovery_test_helper', HERE/'physical_acceptance.py')
peer = load('recovery_test_peer', HERE/'fake_peer_reference.py')
peer.p = p


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='historical-recovery-offline-')
        self.addCleanup(self.tmp.cleanup)
        self.handlers = {sig: signal.getsignal(sig) for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)}
        self.addCleanup(lambda: [signal.signal(sig, handler) for sig, handler in self.handlers.items()])
        self.stdout = contextlib.redirect_stdout(io.StringIO())
        self.stdout.__enter__()
        self.addCleanup(self.stdout.__exit__, None, None, None)
        self.config = json.loads((HERE/'offline-fixtures/base-config.json').read_text())

    def case(self, fault=None, positions=None, brakes=None, factory_transform=None):
        world = peer.World(fault, initial_brakes=brakes or {1:p.RELEASED, 3:p.RELEASED})
        for ident, position in (positions or {1:-29694,3:205291}).items():
            world.physical[ident]['position'] = position
        ev = p.Evidence(Path(self.tmp.name)/'evidence')
        self.addCleanup(ev.stream.close)

        def factory(config, readonly):
            backend = world.factory(config, readonly)
            if factory_transform:
                factory_transform(backend)
            return backend

        runner = p.Runner(factory, self.config, ev, world.clock)
        return runner, world, ev

    def actions(self, world):
        return [row[2:] for row in world.log if row[0]=='action']

    def assert_no_control_close(self, world):
        self.assertNotIn(('close',False), world.log)
        self.assertNotIn(('destroy',False), world.log)

    def assert_failed_STOP_only(self, result, world):
        self.assertFalse(result['success'], result.get('failure'))
        self.assertTrue(result['stop_only'])
        actions = self.actions(world)
        self.assertEqual(actions[-2:], [(1,p.STOP,0,0,0),(3,p.STOP,0,0,0)])
        index = next(i for i,row in enumerate(world.log) if row[0]=='action' and row[3]==p.STOP)
        tail = [row for row in world.log[index:] if row[0]!='snapshot']
        self.assertEqual(tail, [('action',False,1,p.STOP,0,0,0),('action',False,3,p.STOP,0,0,0)])
        self.assert_no_control_close(world)

    def test_fresh_known_pose_one_JOG_each_final_brake_and_noClose(self):
        runner,world,ev = self.case()
        result = runner.execute()
        self.assertTrue(result['success'], result.get('failure'))
        self.assertEqual(world.physical, {1:dict(position=-40053,brake=p.RELEASED),
                                          3:dict(position=204274,brake=p.APPLIED)})
        self.assertEqual(self.actions(world), [(1,p.JOG,-10359,3600,0),(1,p.STOP,0,0,0),
            (3,p.JOG,-1017,3600,0),(3,p.STOP,0,0,0),(3,p.BRAKE_APPLY,0,0,1)])
        self.assertTrue(result['intentional_control_session_exit'])
        self.assertFalse(result['normal_control_close_called'])
        self.assertEqual(result['cumulative_raw'],dict(per_node={1:10359,3:1017},total=11376))
        self.assert_no_control_close(world)
        self.assertIn(('close',True),world.log)
        self.assertEqual(len([e for e in ev.events if e['label']=='both final historical Full node1']),1)
        self.assertFalse(any(a[1]==p.RETURN_ORIGIN for a in self.actions(world)))

    def test_already_correct_pose_and_brakes_no_redundant_writes(self):
        runner,world,_ = self.case(positions={1:-40053,3:204274},
                                  brakes={1:p.RELEASED,3:p.APPLIED})
        result = runner.execute()
        self.assertTrue(result['success'],result.get('failure'))
        self.assertEqual(self.actions(world),[(1,p.STOP,0,0,0),(3,p.STOP,0,0,0)])

    def test_release_only_when_needed_and_final_applied_restored(self):
        runner,world,_ = self.case(brakes={1:p.APPLIED,3:p.APPLIED})
        result = runner.execute()
        self.assertTrue(result['success'],result.get('failure'))
        self.assertEqual([a[:2] for a in self.actions(world) if a[1] in (p.BRAKE_RELEASE,p.BRAKE_APPLY)],
                         [(1,p.BRAKE_RELEASE),(3,p.BRAKE_RELEASE),(3,p.BRAKE_APPLY)])

    def test_current_applied_without_displacement_released_only_for_desired_state(self):
        runner,world,_ = self.case(positions={1:-40053,3:204274},brakes={1:p.APPLIED,3:p.APPLIED})
        result = runner.execute()
        self.assertTrue(result['success'],result.get('failure'))
        self.assertEqual(self.actions(world),[(1,p.STOP,0,0,0),(1,p.BRAKE_RELEASE,0,0,1),(3,p.STOP,0,0,0)])

    def test_36000_distance_uses_three_settled_segments_and_unchanged_budgets(self):
        runner,world,_ = self.case(positions={1:-76053,3:204274},brakes={1:p.RELEASED,3:p.APPLIED})
        result = runner.execute()
        self.assertTrue(result['success'],result.get('failure'))
        jogs=[a for a in self.actions(world) if a[1]==p.JOG]
        self.assertEqual(jogs,[(1,p.JOG,17900,3600,0),(1,p.JOG,17900,3600,0),(1,p.JOG,200,3600,0)])
        self.assertEqual(runner.budgets,{1:36000,3:0})
        self.assertTrue(all(not p.node(e['after'],1)['motion_active']
            for e in runner.ev.events if 'segment' in e['label'] and 'fresh plan' in e['label']))

    def test_negative36000_distance_also_JOG_only(self):
        runner,world,_ = self.case(positions={1:-4053,3:204274},brakes={1:p.RELEASED,3:p.APPLIED})
        result=runner.execute()
        self.assertTrue(result['success'],result.get('failure'))
        self.assertEqual([a[2] for a in self.actions(world) if a[1]==p.JOG],[-17900,-17900,-200])

    def test_outside_observation_envelope_refuses_before_any_control_frame(self):
        runner,world,_ = self.case(positions={1:-40053,3:240275})
        result=runner.execute()
        self.assertFalse(result['success'])
        self.assertIn('outside temporary target envelope',result['failure'])
        self.assertEqual(len(world.sessions),1)
        self.assertEqual(self.actions(world),[])
        self.assertIn(('close',True),world.log)

    def test_more_than_three_segments_refuses_without_action(self):
        runner,world,_ = self.case()
        runner.initial={1:dict(multi_angle_raw=-40053),3:dict(multi_angle_raw=204274)}
        with self.assertRaisesRegex(p.AcceptanceError,'three bounded segments'):
            runner.remaining_plan(1,dict(multi_angle_raw=-94054),3)
        self.assertEqual(self.actions(world),[])

    def test_initial_moving_fault_unknown_or_disabled_zero_control_writes(self):
        for fault in ('initial_moving','initial_fault','initial_unknown','disabled'):
            with self.subTest(fault=fault):
                # Separate owned run directory for each subcase.
                with tempfile.TemporaryDirectory() as tmp:
                    old=self.tmp.name
                    self.tmp.name=tmp
                    try: runner,world,_=self.case(fault)
                    finally: self.tmp.name=old
                    result=runner.execute()
                    self.assertFalse(result['success'])
                    self.assertEqual(len(world.sessions),1)
                    self.assertEqual(self.actions(world),[])
                    self.assertIn(('close',True),world.log)

    def test_stale_fresh_monitor_stops_both_without_Close(self):
        runner,world,_=self.case('stale_sample')
        self.assert_failed_STOP_only(runner.execute(),world)

    def test_blocking_brake_ACK_failure_stops_without_JOG(self):
        runner,world,_=self.case('ack_unconfirmed',brakes={1:p.APPLIED,3:p.RELEASED})
        result=runner.execute()
        self.assert_failed_STOP_only(result,world)
        self.assertFalse(any(a[1]==p.JOG for a in self.actions(world)))

    def test_monitor_fault_and_timeout_STOP_before_any_ordinary_IO(self):
        for fault in ('cpp_fault','refresh_failure','deadline'):
            with self.subTest(fault=fault),tempfile.TemporaryDirectory() as tmp:
                old=self.tmp.name
                self.tmp.name=tmp
                try: runner,world,_=self.case(fault)
                finally: self.tmp.name=old
                self.assert_failed_STOP_only(runner.execute(),world)

    def test_control_stationary_but_active_preflight_forbids_action(self):
        def modify(backend):
            if not backend.readonly:
                backend.rows[1].update(motion_active=True,speed_dps=0)
        runner,world,_=self.case(factory_transform=modify)
        result=runner.execute()
        self.assertIn('inactive stationary',result['failure'])
        self.assert_failed_STOP_only(result,world)
        self.assertFalse(any(a[1]==p.JOG for a in self.actions(world)))

    def test_planned_remaining_budget_refuses_before_first_JOG(self):
        runner,world,_=self.case()
        runner.budgets[1]=90000
        result=runner.execute()
        self.assertFalse(result['success'])
        self.assertIn('planned cumulative',result['failure'])
        self.assertEqual(self.actions(world),[])
        self.assertEqual(len(world.sessions),1)

    def test_global_and_cpp_remaining_budget_no_action(self):
        runner,world,_=self.case()
        runner.initial={1:dict(multi_angle_raw=-29694),3:dict(multi_angle_raw=205291)}
        row=dict(multi_angle_raw=-29694,cumulative_raw=0,session_cumulative_raw=0)
        runner.total_raw=190000
        with self.assertRaisesRegex(p.AcceptanceError,'planned cumulative'):
            runner.remaining_plan(1,row,3)
        runner.total_raw=0
        for field,limit in (('cumulative_raw',100000),('session_cumulative_raw',4608000)):
            with self.subTest(field=field),self.assertRaisesRegex(p.AcceptanceError,r'C\+\+ planned'):
                runner.remaining_plan(1,{**row,field:limit-100},3)
        self.assertEqual(self.actions(world),[])

    def test_no_success_if_other_node_changes_before_final_proof(self):
        def modify(backend):
            if backend.readonly: return
            original=backend.refresh
            def refresh(ident,full=True):
                if ident==1 and backend.rows[3]['brake']==p.APPLIED:
                    backend.rows[1]['motor_state']=0x10
                original(ident,full)
            backend.refresh=refresh
        runner,world,_=self.case(factory_transform=modify)
        result=runner.execute()
        self.assertFalse(result['success'])
        self.assertIn('motor state changed',result['failure'])
        self.assert_no_control_close(world)

    def test_node20s_deadline_even_between_settled_segments(self):
        runner,world,_=self.case()
        original=runner.stable
        def slow(*args,**kwargs):
            result=original(*args,**kwargs)
            if kwargs.get('label')=='recovery segment1 stable':
                world.clock.tick(20001)
            return result
        runner.stable=slow
        result=runner.execute()
        self.assertIn('per-node20s deadline',result['failure'])
        self.assert_failed_STOP_only(result,world)

    def test_failure_STOPs_before_clock_snapshot_print_evidence(self):
        runner,world,_=self.case()
        runner.initial={1:dict(multi_angle_raw=-29694),3:dict(multi_angle_raw=205291)}
        runner.create(runner.config_control(),False)
        start=len(world.log)
        def record(name,func):
            def wrapper(*args,**kwargs):
                world.log.append((name,))
                return func(*args,**kwargs)
            return wrapper
        runner.stamp=record('diagnostic clock',runner.stamp)
        runner.ev.event=record('diagnostic evidence',runner.ev.event)
        runner.stop_only('injected external failure')
        tail=world.log[start:]
        actions=[i for i,row in enumerate(tail) if row[0]=='action']
        # One best-effort timestamp precedes the batch, as in the frozen
        # helper. No diagnostic operation occurs between either STOP.
        self.assertEqual(tail[actions[0]:actions[1]+1],
                         [('action',False,1,p.STOP,0,0,0),('action',False,3,p.STOP,0,0,0)])
        self.assertTrue(all(i>actions[1] for i,row in enumerate(tail)
                            if row[0] in ('snapshot','diagnostic evidence')))

    def test_all_pending_pin_forms_refuse_before_real_OS_work(self):
        valid=dict(SOURCE_SHA='a'*40,LIB_SHA='b'*64,MANIFEST_SHA='c'*64,CONFIG_SHA='d'*64,
                   INSTALL=Path('/data/km3/hwtools/ts5009-bench-'+'a'*12))
        for name in valid:
            invalid={**valid,name:Path('/data/km3/hwtools/PENDING_INSTALL') if name=='INSTALL' else 'PENDING_'+name}
            with self.subTest(pin=name),mock.patch.multiple(p,**invalid),mock.patch.object(p,'_execute_real') as real:
                with self.assertRaises(p.AcceptanceError):
                    p.main(['--source-sha',p.SOURCE_SHA,'--execute-real'])
                real.assert_not_called()

    def test_real_success_and_failure_both_reach_explicit_OS_exit(self):
        valid=dict(SOURCE_SHA='a'*40,LIB_SHA='b'*64,MANIFEST_SHA='c'*64,CONFIG_SHA='d'*64,
                   INSTALL=Path('/data/km3/hwtools/ts5009-bench-'+'a'*12))
        for status in (0,1):
            with self.subTest(status=status),mock.patch.multiple(p,**valid),mock.patch.object(p,'_execute_real',return_value=status):
                exit_fn=mock.Mock()
                self.assertEqual(p.main(['--source-sha',p.SOURCE_SHA,'--execute-real'],exit_fn),status)
                exit_fn.assert_called_once_with(status)

    def test_outer_failure_STOPs_then_OS_exit_even_if_all_evidence_IO_fails(self):
        runner,world,_=self.case()
        runner.initial={1:dict(multi_angle_raw=-29694),3:dict(multi_angle_raw=205291)}
        runner.create(runner.config_control(),False)
        valid=dict(SOURCE_SHA='a'*40,LIB_SHA='b'*64,MANIFEST_SHA='c'*64,CONFIG_SHA='d'*64,
                   INSTALL=Path('/data/km3/hwtools/ts5009-bench-'+'a'*12))
        def failing_real(holder):
            holder.update(runner=runner,evidence=runner.ev)
            runner.ev.save=lambda *args: (_ for _ in ()).throw(OSError('save failed'))
            runner.ev.sync=lambda: (_ for _ in ()).throw(OSError('sync failed'))
            raise OSError('outer unexpected failure')
        exits=[]
        with mock.patch.multiple(p,**valid),mock.patch.object(p,'_execute_real',failing_real),mock.patch.object(p.sys.stdout,'flush',side_effect=BrokenPipeError('stdout failed')):
            self.assertEqual(p.main(['--source-sha',p.SOURCE_SHA,'--execute-real'],exits.append),1)
        self.assertEqual(exits,[1])
        self.assert_failed_STOP_only(runner.summary,world)

    def test_capture_loss_before_first_control_action_STOPs_and_forbids_JOG(self):
        runner,world,_=self.case()
        class Guard:
            def before(self):
                if runner.mode=='control' and runner.backend is not None:
                    raise p.AcceptanceError('capture process died')
            def after(self,event):
                return None
        runner.capture_guard=Guard()
        result=runner.execute()
        self.assertIn('capture process died',result['failure'])
        self.assert_failed_STOP_only(result,world)
        self.assertFalse(any(a[1]==p.JOG for a in self.actions(world)))


if __name__=='__main__':
    unittest.main(verbosity=2)
