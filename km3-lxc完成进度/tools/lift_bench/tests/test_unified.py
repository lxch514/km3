"""Offline acceptance of one UI, native-unit transparency, and owner ordering."""
import contextlib
import copy
from concurrent.futures import Future
import io
import json
from pathlib import Path
import subprocess
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

from lift_bench.abi import DEFAULTS
from ts5009_bench.abi import BRAKE_TOGGLE, BenchError, COMMAND_REJECTED, GroupMotionUnavailable
from lift_bench.models import parse_models
from lift_bench.state import MemberState, atomic_write
from lift_bench.ts_owner import SubmissionRefused, TsOwner
from lift_bench.unified_app import UnifiedBenchApp
from lift_bench.unified_config import read_config
from lift_bench import __main__ as cli
from hwtui.tui import _display_width
from test_multi_ui import FakeMulti, key

CONFIG = {'schema':1,'bus':'can-2','interface':'can1','nodes':[
    {'node_id':1,'reduction_ratio':36,'direction':-1},
    {'node_id':3,'reduction_ratio':36,'direction':1}]}


def wait(predicate, timeout=2):
    end = time.monotonic()+timeout
    while not predicate():
        if time.monotonic() > end:
            raise AssertionError('bounded wait expired')
        time.sleep(.002)


class FakeTS:
    def __init__(self):
        self.calls = [('create',threading.get_ident())]
        self.rows = {n:dict(node_id=n, motion_active=False, last_error=0,
                    isolated=False, error_state=0, output_position_mm=7.12345,
                    output_speed_mm_s=2.34, motion_target_mm=8.91,
                    origin_output_position_mm=7.12345, brake='释放',motor_state_label='开启',
                    reduction_ratio=36,direction=-1,samples={c:{'valid':True} for c in ('0x92','0x9C')}) for n in (1,3)}
        self.refresh_block = None
        self.refresh_enter = threading.Event()
        self.fail_refresh = False
        self.fail_stop = set()
        self.stop_block = None
        self.stop_enter = threading.Event()
        self.fail_move = False
        self.move_block = None
        self.move_enter = threading.Event()
        self.finish = threading.Event()
        self.brake_confirm = threading.Event()
        self.close_code = 0
        self.managed_group = set()
        self.group_ready = set()
        self.group_aborted = False
    def record(self, name, *args):
        self.calls.append((name,threading.get_ident(),*args))
    def refresh(self,node,full=True):
        self.record('refresh',node,full)
        if self.managed_group and (node not in self.managed_group or full):
            raise RuntimeError('unrelated read during managed group')
        self.refresh_enter.set()
        if self.refresh_block:
            self.refresh_block.wait(2)
        if self.fail_refresh:
            raise RuntimeError('fresh failed')
        if node in self.managed_group and node in self.group_ready:
            self.confirm_brake(node)
            self.finish_group_if_held()
        if self.finish.is_set() and self.rows[node].get('automatic_brake_pending'):
            self.rows[node]['motion_active']=False
            if self.brake_confirm.is_set():
                self.confirm_brake(node)
    def snapshot(self):
        self.record('snapshot')
        return {'nodes':copy.deepcopy(list(self.rows.values())),
                'managed_group_mask':sum(1 << (node-1) for node in self.managed_group),
                'control_quarantined': any(row.get('last_error') == 2004 for row in self.rows.values())}
    def validate_linear_motion(self,*args):
        self.record('validate',*args)
        if args[2] == 999:
            raise ValueError('native budget')
    def set_range_mm(self, nodes, lo, hi):
        self.record('range', nodes, lo, hi)
        if getattr(self, 'range_stale', False):
            raise BenchError(COMMAND_REJECTED, '位置反馈过旧；未修改范围')
        for node in nodes:
            if node != getattr(self, 'range_missing', None):
                self.rows[node].update(range_requested_min_mm=lo, range_requested_max_mm=hi)
    def move_linear(self,node,*args):
        self.record('move',node,*args)
        self.move_enter.set()
        if self.move_block:
            self.move_block.wait(2)
        if self.fail_move:
            raise RuntimeError('unknown motion')
        self.rows[node].update(motion_active=True, brake='释放',
                               automatic_brake_pending=True, automatic_brake_confirmed=False)
    def require_group_motion(self):
        if getattr(self, 'missing_group', False):
            raise GroupMotionUnavailable('原生库缺少同组起动扩展')
    def move_linear_group(self, nodes, *args):
        self.record('move_group',nodes,*args)
        self.move_enter.set()
        if self.move_block:
            self.move_block.wait(2)
        self.managed_group.update(nodes)
        for node in nodes:
            self.rows[node].update(motion_active=True, brake='释放', managed_group_member=True,
                                   automatic_brake_pending=True, automatic_brake_confirmed=False)
    def stop_linear_group(self, nodes):
        self.record('stop_group',tuple(nodes))
        for node in nodes:
            self.confirm_brake(node)
        self.finish_group_if_held()
    def finish_group_if_held(self):
        if self.managed_group and not self.group_aborted and all(
                self.rows[node]['automatic_brake_confirmed'] for node in self.managed_group):
            for node in self.managed_group:
                self.rows[node]['managed_group_member'] = False
            self.managed_group.clear()
    def action(self,node,action,*args):
        self.record('action',node,action,*args)
    def stop_linear(self,node):
        self.record('stop',node)
        if self.stop_block:
            self.stop_enter.set()
            self.stop_block.wait(2)
        if node in self.fail_stop:
            raise RuntimeError('stop unknown')
        self.confirm_brake(node)
    def confirm_brake(self,node):
        self.rows[node].update(motion_active=False, brake='刹住',
                               automatic_brake_pending=False, automatic_brake_confirmed=True)
    def close(self):
        self.record('close')
        self.record('destroy')
        return self.close_code, {'exit':{'origin_error':1.25,'brake_restored':False}, 'nodes':list(self.rows.values())}


class OwnerTests(unittest.TestCase):
    def owner(self, fake=None, **kw):
        box=[]
        def factory():
            value=fake or FakeTS()
            if fake is not None:
                value.calls[0]=('create',threading.get_ident())
            box.append(value)
            return value
        owner=TsOwner(factory,copy.deepcopy(CONFIG),refresh_period=.01,**kw)
        self.addCleanup(lambda:owner.close().result(timeout=3))
        return owner,box
    def test_range_has_one_atomic_call_and_requires_group_readback(self):
        fake=FakeTS();owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        fake.range_stale = True
        with self.assertRaisesRegex(BenchError, '位置反馈过旧'):
            owner.submit('range',(1,3),-10.,10.).result(timeout=2)
        fake.range_stale = False
        fake.range_missing = 3
        with self.assertRaisesRegex(RuntimeError, '回读未确认；未保存'):
            owner.submit('range',(1,3),-10.,10.).result(timeout=2)
        fake.range_missing = None
        self.assertEqual(owner.submit('range',(1,3),-10.,10.).result(timeout=2),
                         {1:(-10.,10.),3:(-10.,10.)})
        self.assertEqual([c[2:] for c in fake.calls if c[0]=='range'], [((1,3),-10.,10.)]*3)
        self.assertFalse(owner.failed)
    def test_range_refused_during_stop(self):
        fake=FakeTS();owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        fake.stop_block = threading.Event()
        self.addCleanup(fake.stop_block.set)
        stopping = owner.stop()
        self.assertTrue(fake.stop_enter.wait(1))
        with self.assertRaisesRegex(SubmissionRefused, '停止待确认'):
            owner.submit('range',(1,),-10.,10.).result(timeout=2)
        fake.stop_block.set()
        stopping.result(timeout=2)
        self.assertFalse(any(c[0]=='range' for c in fake.calls))
    def test_same_owner_thread_lifecycle_and_cached_draw(self):
        owner,box=self.owner()
        owner.start();owner.ready.result(timeout=2)
        fake=box[0]
        owner.submit('validate',(1,),0,.2,1.7).result(timeout=2)
        with self.assertRaisesRegex(RuntimeError, '不提供手动使能'):
            owner.submit('action',(1,),2,0,0,1).result(timeout=2)
        self.assertFalse(any(c[0] == 'action' for c in fake.calls))
        owner.close().result(timeout=2)
        ids={call[1] for call in fake.calls}
        self.assertEqual(len(ids),1)
        self.assertNotIn(threading.get_ident(),ids)
        self.assertEqual([c[0] for c in fake.calls[-2:]],['close','destroy'])
    def test_bounded_queue_stop_cancels_enter_and_stop_each_even_failure(self):
        fake=FakeTS(); fake.refresh_block=threading.Event();fake.fail_stop={1}
        owner,_=self.owner(fake,capacity=2)
        owner.start();self.assertTrue(fake.refresh_enter.wait(1))
        first=owner.submit('move',(1,3),0,.125,2.5)
        other=owner.submit('validate',(1,),0,.2,1.)
        full=owner.submit('validate',(1,),0,.3,1.)
        with self.assertRaisesRegex(RuntimeError,'队列已满'):full.result()
        stopped=owner.stop()
        self.assertTrue(first.cancelled());self.assertTrue(other.cancelled())
        fake.refresh_block.set()
        result=stopped.result(timeout=2)
        self.assertEqual([n for n,_ in result],[1,3]);self.assertTrue(result[0][1]);self.assertIsNone(result[1][1])
        self.assertFalse(any(c[0]=='move' for c in fake.calls))
    def test_stop_spam_coalesces_one_queued_and_one_inflight_receipt(self):
        fake=FakeTS();owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        fake.stop_block=threading.Event();fake.fail_stop={1}
        first=owner.stop()
        self.assertTrue(fake.stop_enter.wait(1))
        futures=[owner.stop((1,) if i%2 else (3,)) for i in range(1000)]
        self.assertEqual(len({id(f) for f in futures}),1)
        self.assertIsNot(first,futures[0])
        self.assertEqual(len(owner.stop_waiters),1)
        self.assertEqual(owner.stop_nodes,{1,3})
        fake.stop_block.set()
        for future in (first,futures[0]):
            result=future.result(timeout=2)
            self.assertEqual([n for n,_ in result],[1,3])
            self.assertTrue(result[0][1]);self.assertIsNone(result[1][1])
        self.assertEqual([c[2] for c in fake.calls if c[0]=='stop'],[1,3,1,3])

    def test_group_starts_once_and_waits_for_independent_holds(self):
        owner,box=self.owner();owner.start();owner.ready.result(timeout=2);fake=box[0]
        owner.submit('move',(1,3),1,9.123,2.345).result(timeout=2)
        self.assertEqual([c[2:] for c in fake.calls if c[0]=='move_group'], [((1,3),1,9.123,2.345)])
        self.assertFalse(any(c[0]=='move' for c in fake.calls))
        fake.group_ready.add(1)
        wait(lambda:'ID1 已确认停稳并抱闸' in ''.join(owner.published()[2]))
        self.assertTrue(fake.rows[3]['motion_active'])
        self.assertTrue(owner.motion_reserved)
        self.assertFalse(any('组运动结束' in e for e in owner.published()[2]))
        polls = len(fake.calls)
        wait(lambda:any(c[0]=='refresh' and c[2:]==(1,False) for c in fake.calls[polls:]))
        self.assertTrue(fake.rows[3]['motion_active'])
        with self.assertRaisesRegex(RuntimeError,'已有运动'):
            owner.submit('move',(3,),0,.1,1).result()
        fake.group_ready.add(3)
        wait(lambda:any('组运动结束；节点 1,3 均已停稳并抱闸' in e for e in owner.published()[2]))
        wait(lambda:not owner.motion_reserved)
        self.assertEqual(owner.published()[0]['managed_group_mask'],0)

    def test_group_fault_preserves_healthier_peer_hold_without_second_motion_or_stop(self):
        owner,box=self.owner();owner.start();owner.ready.result(timeout=2);fake=box[0]
        owner.submit('move',(1,3),0,.2,1).result(timeout=2)
        fake.group_aborted = True
        fake.rows[1].update(isolated=True,last_error=2004,automatic_brake_pending=False)
        fake.rows[3].update(motion_active=False)
        wait(lambda:any('等待组内联停及各台抱闸确认' in e for e in owner.published()[2]))
        fake.group_ready.add(3)
        wait(lambda:any('节点 1 的停稳或抱闸未确认' in e for e in owner.published()[2]))
        self.assertTrue(owner.published()[0]['nodes'][1]['automatic_brake_confirmed'])
        self.assertEqual(owner.published()[0]['owner_group_feedback_nodes'],[1,3])
        self.assertEqual([c[0] for c in fake.calls if c[0] in ('move','move_group','stop','stop_group')],['move_group'])
        self.assertTrue(owner.failed)

    def test_missing_group_extension_refuses_without_single_motion_fallback(self):
        fake=FakeTS();fake.missing_group=True
        owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        with self.assertRaisesRegex(SubmissionRefused,'缺少同组起动扩展'):
            owner.submit('move',(1,3),0,.2,1).result(timeout=2)
        self.assertFalse(any(c[0] in ('move','move_group') for c in fake.calls))
        owner.submit('move',(1,),0,.2,1).result(timeout=2)
        self.assertFalse(owner.failed)

    def test_matching_group_preflight_receipt_refuses_without_locking(self):
        class Rejected(FakeTS):
            last_action = None
            def move_linear_group(self,nodes,*args):
                self.record('move_group',nodes,*args)
                self.last_action = dict(action_seq=1, action='linear_group_motion', error=COMMAND_REJECTED,
                                        node_mask=5, members=[dict(node_id=n,sent=False) for n in nodes])
                raise BenchError(COMMAND_REJECTED, 'ID3 超出范围')
            def snapshot(self):
                return dict(super().snapshot(),last_action=self.last_action)
        fake=Rejected();owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        with self.assertRaisesRegex(SubmissionRefused,'同组起动未准入.*ID3 超出范围'):
            owner.submit('move',(1,3),0,.2,1).result(timeout=2)
        self.assertFalse(owner.failed)
        self.assertFalse(owner.motion_reserved)
        self.assertEqual([c[0] for c in fake.calls if c[0] in ('move','move_group')],['move_group'])

    def test_partial_group_start_never_retries_and_observes_native_linked_stop(self):
        class Partial(FakeTS):
            last_action = None
            def move_linear_group(self,nodes,*args):
                super().move_linear_group(nodes,*args)
                self.group_aborted = True
                self.rows[3].update(isolated=True,last_error=2004,automatic_brake_pending=False)
                self.rows[1]['motion_active'] = False
                self.last_action = dict(action_seq=1,action='linear_group_motion',error=2004,node_mask=5,
                                        members=[dict(node_id=1,sent=True),dict(node_id=3,sent=False)])
                raise BenchError(2004,'部分起动，原生已发联停')
            def snapshot(self):
                return dict(super().snapshot(),last_action=self.last_action)
        fake=Partial();owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        with self.assertRaisesRegex(BenchError,'部分起动'):
            owner.submit('move',(1,3),0,.2,1).result(timeout=2)
        self.assertTrue(owner.failed)
        fake.group_ready.add(1)
        wait(lambda:any('节点 3 的停稳或抱闸未确认' in e for e in owner.published()[2]))
        self.assertTrue(owner.published()[0]['nodes'][0]['automatic_brake_confirmed'])
        self.assertEqual([c[0] for c in fake.calls if c[0] in ('move','move_group','stop','stop_group')],['move_group'])

    def test_stop_during_blocking_group_admission_keeps_frozen_batch(self):
        fake=FakeTS();fake.move_block=threading.Event()
        owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        first=owner.submit('move',(1,3),0,.2,1)
        self.assertTrue(fake.move_enter.wait(1))
        stopped=owner.stop((3,))
        with self.assertRaisesRegex(RuntimeError,'已有运动'):
            owner.submit('move',(3,),0,.1,1).result()
        self.assertTrue(owner.motion_reserved)
        fake.move_block.set();first.result(timeout=2)
        self.assertEqual(stopped.result(timeout=2),[(1,None),(3,None)])
        wait(lambda:not owner.motion_reserved)
        self.assertEqual([c[2] for c in fake.calls if c[0]=='move_group'],[(1,3)])
        self.assertEqual([c[2] for c in fake.calls if c[0]=='stop_group'],[(1,3)])
        self.assertFalse(any(c[0]=='stop' for c in fake.calls))

    def test_stop_with_new_empty_selection_still_links_frozen_batch(self):
        owner,box=self.owner();owner.start();owner.ready.result(timeout=2);fake=box[0]
        owner.submit('move',(1,3),0,.2,1).result(timeout=2)
        self.assertEqual(owner.stop(()).result(timeout=2),[(1,None),(3,None)])
        wait(lambda:any('联停完成；节点 1,3 均已停稳并抱闸' in e for e in owner.published()[2]))
        self.assertEqual([c[2] for c in fake.calls if c[0]=='stop_group'],[(1,3)])

    def test_global_stop_monitors_active_node_before_lower_pending_id(self):
        class DeferredStop(FakeTS):
            def stop_linear(self,node):
                self.record('stop',node)
                self.rows[node].update(automatic_brake_pending=True, automatic_brake_confirmed=False)
            def refresh(self,node,full=True):
                if self.rows[3]['motion_active'] and node != 3:
                    raise RuntimeError('native busy while another node is active')
                super().refresh(node,full)
        fake=DeferredStop();owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        owner.submit('move',(3,),0,.2,1).result(timeout=2)
        self.assertEqual(owner.stop().result(timeout=2), [(1,None),(3,None)])
        stop_index=max(i for i,c in enumerate(fake.calls) if c[0]=='stop')
        wait(lambda:any(c[0]=='refresh' for c in fake.calls[stop_index+1:]))
        self.assertEqual(next(c[2] for c in fake.calls[stop_index+1:] if c[0]=='refresh'),3)
        self.assertTrue(any('停止请求已发送' in e for e in owner.published()[2]))
        self.assertFalse(any('已确认停稳并抱闸' in e for e in owner.published()[2]))
        fake.finish.set();fake.brake_confirm.set()
        wait(lambda:sum('停止完成；已确认停稳并抱闸' in e for e in owner.published()[2])==2)
        self.assertFalse(owner.failed)

    def test_rejected_after_release_monitors_native_stop_without_sibling_read_or_retry(self):
        class RejectedAfterRelease(FakeTS):
            def move_linear(self,node,*args):
                self.record('move',node,*args)
                self.rows[node].update(automatic_brake_pending=True, automatic_brake_confirmed=False)
                raise BenchError(COMMAND_REJECTED)
            def snapshot(self):
                return dict(super().snapshot(), control_quarantined=False)
            def refresh(self,node,full=True):
                if self.rows[3].get('automatic_brake_pending') and node != 3:
                    raise RuntimeError('unrelated read admitted')
                super().refresh(node,full)

        fake=RejectedAfterRelease();owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        with self.assertRaisesRegex(SubmissionRefused,'等待停稳和抱闸确认'):
            owner.submit('move',(3,),0,.2,1).result(timeout=2)
        with self.assertRaisesRegex(RuntimeError,'已有运动'):
            owner.submit('move',(1,),0,.1,1).result(timeout=2)
        fake.finish.set();fake.brake_confirm.set()
        wait(lambda:any('停止完成；已确认停稳并抱闸' in e for e in owner.published()[2]))
        self.assertFalse(owner.failed)
        self.assertEqual([c[2] for c in fake.calls if c[0] in ('move','stop')],[3])

    def test_single_timeout_with_verified_brake_reports_unreached(self):
        owner,box=self.owner();owner.start();owner.ready.result(timeout=2);fake=box[0]
        owner.submit('move',(1,),0,.2,1).result(timeout=2)
        fake.rows[1].update(last_error=2004, abort_reason=1, motion_active=False, brake='刹住',
                            automatic_brake_pending=False, automatic_brake_confirmed=True)
        wait(lambda:any('未到位；已确认停稳并抱闸' in e for e in owner.published()[2]))
        self.assertTrue(owner.failed)
        self.assertEqual([c[2] for c in fake.calls if c[0]=='move'],[1])

    def test_unhealthy_snapshot_locks_without_refresh_exception(self):
        owner,box=self.owner();owner.start();owner.ready.result(timeout=2);fake=box[0]
        owner.submit('move',(1,),0,.2,1).result(timeout=2)
        fake.rows[1]['abort_reason']=27
        wait(lambda:bool(owner.failed))
        refresh_count=sum(c[0]=='refresh' for c in fake.calls)
        time.sleep(.04)
        self.assertEqual(sum(c[0]=='refresh' for c in fake.calls),refresh_count)
        with self.assertRaisesRegex(RuntimeError,'锁止'):
            owner.submit('action',(1,),2,0,0,1).result()
        self.assertEqual(owner.active,1)
        self.assertFalse(owner.batch)
        owner.stop().result(timeout=2)
        owner.close().result(timeout=2)

    def test_unknown_move_fault_locks_and_keeps_close_report(self):
        fake=FakeTS();fake.fail_move=True
        owner,_=self.owner(fake);owner.start();owner.ready.result(timeout=2)
        with self.assertRaisesRegex(RuntimeError,'unknown motion'):
            owner.submit('move',(1,),0,.2,1).result(timeout=2)
        with self.assertRaisesRegex(RuntimeError,'锁止'):
            owner.submit('move',(1,),0,.2,1).result()
        owner.stop().result(timeout=2)
        code,report=owner.close().result(timeout=2)
        self.assertEqual(report['exit']['origin_error'],1.25)
        self.assertFalse(report['exit']['brake_restored'])
        self.assertEqual(sum(c[0]=='move' for c in fake.calls),1)
    def test_initial_refresh_failure_still_stops_all_then_close(self):
        fake=FakeTS();fake.fail_refresh=True;fake.fail_stop={1}
        owner,_=self.owner(fake);owner.start()
        with self.assertRaisesRegex(RuntimeError,'fresh failed'):owner.ready.result(timeout=2)
        result=owner.stop().result(timeout=2)
        self.assertEqual([n for n,_ in result],[1,3])
        self.assertTrue(result[0][1]);self.assertIsNone(result[1][1])
        owner.close().result(timeout=2)
        self.assertEqual(len({c[1] for c in fake.calls}),1)
        self.assertEqual(sum(c[0]=='refresh' for c in fake.calls),1)
    def test_close_cancels_queued_without_retry_and_native_error_retained(self):
        fake=FakeTS();fake.close_code=23;fake.refresh_block=threading.Event()
        owner,_=self.owner(fake);owner.start();fake.refresh_enter.wait(1)
        future=owner.submit('move',(1,3),0,.2,1)
        closing=owner.close();self.assertTrue(future.cancelled())
        fake.refresh_block.set()
        code,report=closing.result(timeout=2)
        self.assertEqual(code,23);self.assertEqual(report['exit']['origin_error'],1.25)
        self.assertFalse(any(c[0]=='move' for c in fake.calls))
    def test_close_cancels_unadmitted_stop_receipt_without_fabricated_error(self):
        fake=FakeTS();fake.refresh_block=threading.Event()
        owner,_=self.owner(fake);owner.start();self.assertTrue(fake.refresh_enter.wait(1))
        stopping=owner.stop();closing=owner.close()
        fake.refresh_block.set();code,report=closing.result(timeout=2)
        self.assertTrue(stopping.cancelled())
        self.assertEqual(code,0)
        self.assertEqual([c[0] for c in fake.calls[-2:]],['close','destroy'])
        self.assertFalse(any(c[0]=='action' for c in fake.calls))
        self.assertEqual(report['exit']['origin_error'],1.25)

    def test_pure_validation_failure_does_not_lock_actor(self):
        owner,box=self.owner();owner.start();owner.ready.result(timeout=2)
        with self.assertRaisesRegex(SubmissionRefused,'budget'):
            owner.submit('move',(1,),0,999,1).result(timeout=2)
        owner.submit('move',(1,),0,.1,1).result(timeout=2)
        self.assertFalse(owner.failed)


class ImmediateOwner:
    def __init__(self):self.calls=[];self.value={'nodes':[]};self.failed=''
    def start(self):self.calls.append(('start',))
    def published(self):return copy.deepcopy(self.value),self.failed,[]
    def submit(self,*args):
        self.calls.append(args);f=Future()
        f.set_result('ID%d 抱闸切换：已确认刹住' % args[1][0]
                     if args[0] == 'action' and args[2] == BRAKE_TOGGLE else None)
        return f
    def stop(self,nodes=None):
        self.calls.append(('stop',nodes));f=Future();f.set_result([]);return f
    def close(self):
        self.calls.append(('close',));f=Future();f.set_result((0,{'exit':{'brake':'unknown'}}));return f


class UiTests(unittest.TestCase):
    def app(self,models=(2,),ab=False,ts_member_state=None):
        owner=ImmediateOwner()
        app=UnifiedBenchApp(dict(DEFAULTS) if ab else {},None,mock=True,models=models,ts_config=copy.deepcopy(CONFIG),ts_owner=owner,ts_member_state=ts_member_state,async_backend=False,rows=32,cols=120)
        self.addCleanup(lambda:app.pool.shutdown() if app.pool else None)
        if ab:
            fake=FakeMulti({0:[7],1:[1]})
            app.backend=fake;app.started_discovery=True;app.view='main'
            app.working={0:{7},1:{1}};app.group_members={0:{7},1:{1}};app.cursor={0:7,1:1}
            app.speeds={(0,7):1,(1,1):1};app.steps={(0,7):.1,(1,1):.2}
            app._refresh_members()
        return app,owner
    def test_range_edit_freezes_selection_and_persists_only_matching_receipt(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'range.json'
            state = MemberState(path)
            app,owner = self.app(ts_member_state=state)
            receipt = Future()
            with patch.object(owner, 'submit', return_value=receipt) as submit:
                key(app,'g'); key(app,'j'); key(app,'l')  # node 3 only; cursor remains node 1
                key(app,'down')
                self.assertEqual(app.selected_key,(2,1))
                for invalid in ('1e999,0','1,1','1,2,3'):
                    app.editor = invalid; key(app,'enter')
                    self.assertIn('两个不同的有限端点', app.message)
                submit.assert_not_called()
                key(app,'esc'); key(app,'l')
                for character in '10,-10': key(app,character)
                key(app,'enter'); key(app,'enter')
                submit.assert_called_once_with('range',(3,),-10.,10.)
                app.poll()
                self.assertFalse(path.exists())
                receipt.set_result({3:(-10.,9.)})
                app.poll()
                self.assertIn('回读未确认', app.message)
                self.assertEqual(state.revision,0)
            confirmed = Future()
            write_entered, write_continue = threading.Event(), threading.Event()
            def delay_write(*args):
                write_entered.set()
                if not write_continue.wait(2):
                    raise RuntimeError('未释放测试写入')
                return atomic_write(*args)
            with patch.object(owner,'submit',return_value=confirmed), \
                    patch('lift_bench.state.atomic_write',side_effect=delay_write):
                key(app,'l'); app.editor='10,-10'; key(app,'enter')
                confirmed.set_result({3:(-10.,10.)})
                key(app,'q')  # Do not lose an accepted receipt at exit.
                try:
                    self.assertTrue(write_entered.wait(1))
                    self.assertFalse(app.exit_ready)
                    self.assertIn('等待 TS5009 设置保存回执',app.message)
                finally:
                    write_continue.set()
                wait(lambda: (app.poll(), app.exit_ready)[1])
            self.assertEqual(MemberState(path).member((2,3)),dict(minimum=-10.,maximum=10.))
            self.assertEqual(MemberState(path).member((2,1)),{})

    def test_range_save_failure_shows_active_value_and_identical_retry(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'range.json'
            state = MemberState(path)
            app,owner = self.app(ts_member_state=state)
            owner.value['nodes'] = [dict(node_id=1, range_min_mm=-10., range_max_mm=10.,
                                         range_requested_min_mm=-10., range_requested_max_mm=10.)]
            app.poll()
            receipt = Future(); receipt.set_result({1:(-10.,10.)})
            with patch.object(owner,'submit',return_value=receipt) as submit:
                with patch('lift_bench.state.atomic_write',side_effect=OSError('磁盘已满')):
                    key(app,'l'); key(app,'enter')
                    wait(lambda: (app.poll(), bool(app.ts_settings_error))[1])
                    self.assertIn('会话生效，未确认保存',app.ts_settings_error)
                    self.assertFalse(path.exists())
                key(app,'l'); key(app,'enter')
                self.assertEqual(submit.call_count,2)
                key(app,'q')
                wait(lambda: (app.poll(), app.exit_ready)[1])
            self.assertFalse(app.ts_settings_error)
            self.assertEqual(MemberState(path).member((2,1)),dict(minimum=-10.,maximum=10.))
    def test_three_classes_one_overview_and_selection(self):
        app,owner=self.app((0,1,2),True)
        text='\n'.join(app.build().to_lines())
        for label in ('PMMP ID7','P65MAX-S ID1','TS5009 ID1','TS5009 ID3'):self.assertIn(label,text)
        key(app,'down');self.assertEqual(app.selected_key,(1,1))
        key(app,'down');self.assertEqual(app.selected_key,(2,1))
        key(app,'down');self.assertEqual(app.selected_key,(2,3))
        key(app,'tab');self.assertEqual(app.model,0)
    def test_position_enter_once_at_default_linear_speed_and_removed_keys_do_nothing(self):
        app,owner=self.app()
        for action,absolute in (('r',0),('p',1)):
            key(app,action);app.editor='1.234567';key(app,'enter');key(app,'enter')
        self.assertEqual(owner.calls, [('move',(1,),0,1.234567,0.3),
                                       ('move',(1,),1,1.234567,0.3)])
        for removed in ('f', 'a', 'B'):
            key(app,removed);key(app,'1');key(app,'enter')
            self.assertEqual(app.view, 'main')
        self.assertEqual(len(owner.calls), 2)
        for removed in ('e', 'd'):
            key(app, removed)
            self.assertIn('未提交动作', app.message)
        self.assertEqual(len(owner.calls), 2)

    def test_speed_is_pure_position_parameter_and_group_requires_common_speed(self):
        app,owner=self.app()
        key(app,'s')
        for invalid in ('1e999', 'nan', '0', '-1'):
            app.editor=invalid
            key(app,'enter')
            self.assertEqual(app.view,'edit')
            self.assertEqual(owner.calls,[])
        app.editor='.45'
        key(app,'enter')
        self.assertEqual(owner.calls,[('validate',(1,),0,0,.45)])
        self.assertEqual(app.ts_position_speed(1),.3)
        app.poll()
        self.assertEqual(app.ts_position_speed(1),.45)
        self.assertEqual(app.ts_position_speed(3),.3)
        key(app,'g'); key(app,'p'); app.editor='1.2'; key(app,'enter')
        self.assertIn('速度不同',app.message)
        self.assertEqual(len(owner.calls),2)  # only pure validation and owner start
        key(app,'esc')
        key(app,'s'); app.editor='.6'; key(app,'enter')
        self.assertEqual(owner.calls[-1],('validate',(1,3),0,0,.6))
        app.poll()
        key(app,'r'); app.editor='-1.2'; key(app,'enter')
        self.assertEqual(owner.calls[-1],('move',(1,3),0,-1.2,.6))

    def test_speed_save_group_is_atomic_and_restores_independently(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'state.json'
            atomic_write(path, {'schema':1,'members':{'TS5009':{'1':{'minimum':-2.,'maximum':2.},
                                                                 '3':{'minimum':-3.,'maximum':3.}}}})
            state = MemberState(path)
            app, owner = self.app(ts_member_state=state)
            validation = Future()
            with patch.object(owner,'submit',return_value=validation) as submit:
                key(app,'g'); key(app,'s'); app.editor='.57'; key(app,'enter')
                submit.assert_called_once_with('validate',(1,3),0,0,.57)
                self.assertEqual(state.revision,0)
                validation.set_result(None)
                key(app,'q')
                wait(lambda: (app.poll(), app.exit_ready)[1])
            self.assertEqual(state.saved_revision,1)
            restored = MemberState(path)
            self.assertEqual(restored.member((2,1)),dict(minimum=-2.,maximum=2.,speed_mm_s=.57))
            self.assertEqual(restored.member((2,3)),dict(minimum=-3.,maximum=3.,speed_mm_s=.57))
            other, fresh_owner = self.app(ts_member_state=restored)
            key(other,'p')  # Even before the first poll, no speed fallback.
            self.assertIn('正在校验',other.message)
            for _ in range(3): other.poll()
            self.assertEqual(fresh_owner.calls,[('start',),('validate',(1,),0,0,.57),('validate',(3,),0,0,.57)])
            self.assertEqual(restored.revision,0)  # No disk rewrite during restore.
            key(other,'g'); key(other,'p'); other.editor='1'; key(other,'enter')
            self.assertEqual(fresh_owner.calls[-1],('move',(1,3),1,1.,.57))
            key(other,'q')

    def test_stale_saved_speed_blocks_only_affected_node_until_reset(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'state.json'
            atomic_write(path, {'schema':1,'members':{'TS5009':{'1':{'speed_mm_s':1.7},
                                                                 '3':{'speed_mm_s':.5}}}})
            state = MemberState(path)
            app, owner = self.app(ts_member_state=state)
            refused, accepted = Future(), Future()
            refused.set_exception(SubmissionRefused('ID1 速度超出当前配置'))
            accepted.set_result(None)
            with patch.object(owner,'submit',side_effect=(refused,accepted)) as submit:
                for _ in range(3): app.poll()
                self.assertEqual([c.args for c in submit.call_args_list],
                                 [('validate',(1,),0,0,1.7),('validate',(3,),0,0,.5)])
            self.assertIsNone(app.ts_position_speed(1))
            self.assertEqual(app.ts_position_speed(3),.5)
            key(app,'g'); key(app,'r')
            self.assertIn('节点 1',app.message)
            self.assertIn('请按 s 重设',app.message)
            self.assertIn('请重设','\n'.join(app.build().to_lines()))
            key(app,'g'); key(app,'down'); key(app,'r'); app.editor='.1'; key(app,'enter')
            self.assertEqual(owner.calls[-1],('move',(3,),0,.1,.5))
            key(app,'up'); key(app,'s'); app.editor='.4'; key(app,'enter')
            app.poll()
            self.assertEqual(app.ts_position_speed(1),.4)
            key(app,'q')
            wait(lambda: (app.poll(), app.exit_ready)[1])
            self.assertEqual(MemberState(path).member((2,1)),dict(speed_mm_s=.4))

    def test_speed_stays_live_on_save_error_and_retries_identical_value(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'state.json'
            state = MemberState(path)
            app, owner = self.app(ts_member_state=state)
            with patch('lift_bench.state.atomic_write',side_effect=OSError('磁盘已满')):
                key(app,'s'); app.editor='.41'; key(app,'enter')
                wait(lambda: (app.poll(), bool(app.ts_settings_error))[1])
                self.assertEqual(app.ts_position_speed(1),.41)
                self.assertIn('未确认保存',app.ts_settings_error)
                self.assertFalse(path.exists())
            key(app,'s'); app.editor='.41'; key(app,'enter')
            key(app,'q')
            wait(lambda: (app.poll(), app.exit_ready)[1])
            self.assertFalse(app.ts_settings_error)
            self.assertEqual(MemberState(path).member((2,1)),dict(speed_mm_s=.41))
            self.assertEqual([call for call in owner.calls if call[0]=='validate'],[('validate',(1,),0,0,.41)]*2)

    def test_brake_direct_and_dedup_until_poll_even_after_immediate_completion(self):
        app,owner=self.app()
        key(app,'b')
        self.assertEqual(owner.calls,[('action',(1,),BRAKE_TOGGLE,0,0,1)])
        self.assertEqual(app.view,'main')
        self.assertIn('待回执',app.message)
        self.assertNotIn('已确认',app.message)
        key(app,'enter');key(app,'b')
        self.assertEqual(len(owner.calls),1)
        self.assertIn('重复按键未提交',app.message)
        app.poll()
        self.assertIn('已确认刹住',app.message)
        key(app,'b')
        self.assertEqual(owner.calls.count(('action',(1,),BRAKE_TOGGLE,0,0,1)),2)
    def test_unsupported_has_no_borrowed_frames_and_input_locked(self):
        app,owner=self.app()
        for action in ('c','k','t','n','D','!'):
            key(app,action);self.assertIn('不支持',app.message)
        self.assertEqual(owner.calls,[])
        key(app,'r');key(app,'down');self.assertEqual(app.selected_key,(2,1));self.assertIn('锁定',app.message)
        key(app,'esc');key(app,'down');self.assertEqual(app.selected_key,(2,3))
    def test_group_brake_freezes_selection_and_single_member_takes_single_path(self):
        app, owner = self.app()
        key(app, 'g'); key(app, 'p'); app.editor='9'; key(app, 'enter')
        self.assertEqual(owner.calls,[('move',(1,3),1,9.,0.3)])
        key(app, 'b')
        self.assertEqual(owner.calls[-1], ('action',(1,3),BRAKE_TOGGLE,0,0,1))
        key(app, 'j'); key(app, 'b')
        self.assertIn('重复按键未提交', app.message)
        self.assertEqual(app.ts_pending[-1][2], (1,3))
        app.poll()
        key(app, 'b')
        self.assertEqual(owner.calls[-1], ('action',(3,),BRAKE_TOGGLE,0,0,1))
        app.poll()
        key(app, 'J')
        self.assertEqual(app._ts_keys(), (1,3))
        key(app, 'J'); key(app, 'b')
        self.assertEqual(app._ts_keys(), ())
        self.assertIn('未选成员', app.message)
    def test_live_discovery_replaces_config_inventory_and_guards_unknown_ids(self):
        entered, release = threading.Event(), threading.Event()
        calls = []
        config = copy.deepcopy(CONFIG)

        def scan(interface):
            calls.append(('scan', threading.get_ident(), interface))
            entered.set()
            release.wait(2)
            return [8, 3]
        def factory(active):
            calls.append(('factory', threading.get_ident(), copy.deepcopy(active)))
            fake = FakeTS()
            del fake.rows[1]
            return fake
        owner = TsOwner(factory, config, discover=scan, refresh_period=.01)
        app = UnifiedBenchApp({}, None, mock=False, models=(2,), ts_config=config,
                              ts_owner=owner, async_backend=False, rows=20, cols=60)
        self.addCleanup(lambda: owner.close().result(timeout=3))
        self.addCleanup(release.set)
        app.poll()
        self.assertTrue(entered.wait(1))
        key(app, 'b')
        self.assertIn('正在发现', app.message)
        self.assertEqual(owner.stop().result(timeout=1), [])
        release.set()
        owner.ready.result(timeout=2)
        app.poll()
        self.assertEqual(set(app.ts_rows), {3, 8})
        self.assertEqual(app.selected_key, (2, 3))
        self.assertEqual(app.ts_selected, {3})
        self.assertEqual(app.ts_discovery['absent_configured'], [1])
        self.assertEqual(calls[0], ('scan', calls[1][1], 'can1'))
        self.assertNotEqual(calls[1][1], threading.get_ident())
        self.assertEqual(calls[1][2]['nodes'], [config['nodes'][1]])
        self.assertEqual([r['node_id'] for r in config['nodes']], [1, 3])
        key(app, 'down')
        self.assertEqual(app.selected_key, (2, 8))
        self.assertIn('仅发现/未配置', '\n'.join(app.build().to_lines()))
        key(app, 'b')
        self.assertIn('未配置', app.message)
        key(app, 'g'); key(app, 'J'); key(app, 'J'); key(app, 'j')
        self.assertEqual(app._ts_keys(), (3,))
        with self.assertRaisesRegex(RuntimeError, '已发现且已配置'):
            owner.submit('action', (3, 8), BRAKE_TOGGLE, 0, 0, 1).result(timeout=1)
        self.assertEqual(owner.stop((8,)).result(timeout=1), [])
        self.assertEqual(owner.stop().result(timeout=1), [(3, None)])
        self.assertFalse(any(c[0] in ('action', 'move', 'move_group') for c in owner.backend.calls))

    def test_global_stop_ts_survives_ab_failure_and_q_closes(self):
        app,owner=self.app((0,1,2),True)
        app.backend.stop_all=lambda:(_ for _ in ()).throw(RuntimeError('AB failed'))
        key(app,' ');self.assertIn(('stop',None),owner.calls);self.assertIn('AB failed',app.message)
        app.model=2
        key(app,'q');self.assertIn(('close',),owner.calls)
    def test_ts_group_global_stop_reaches_ab_even_when_ts_stop_fails(self):
        app,owner=self.app((0,1,2),True);app.model=2;app.group_mode=True
        owner.stop=lambda *args:(_ for _ in ()).throw(RuntimeError('TS stop failed'))
        app.backend.invalidate=lambda *args:(_ for _ in ()).throw(RuntimeError('AB invalidate failed'))
        key(app,' ')
        self.assertEqual(app.backend.stops,1)
        self.assertEqual(app.model,2)
        self.assertIn('TS stop failed',app.message)
    def test_ts_group_global_stop_ts_attempted_when_ab_stop_fails(self):
        app,owner=self.app((0,1,2),True);app.model=2;app.group_mode=True
        app.backend.stop_all=lambda:(_ for _ in ()).throw(RuntimeError('AB stop failed'))
        key(app,' ')
        self.assertIn(('stop',None),owner.calls)
        self.assertIn('AB stop failed',app.message)

    def test_q_uses_native_close_without_fabricated_stop_failure(self):
        app,owner=self.app((0,1,2),True);app.model=2;app.group_mode=True
        key(app,'q');app._consume_ts_close()
        self.assertEqual(owner.calls,[('close',)])
        self.assertFalse(app.failure)
        self.assertEqual(app.backend.stops,1)

    def test_ab_stop_exception_cancels_ts_editor_and_latches_ab_unknown(self):
        for fail_diagnostic in (False,True):
            app,owner=self.app((0,1,2),True);app.model=2
            key(app,'r');app.editor='.2'
            app.backend.stop_all=lambda:(_ for _ in ()).throw(RuntimeError('AB stop failed'))
            if fail_diagnostic:
                app._native_failure=lambda *_:(_ for _ in ()).throw(RuntimeError('diagnostic failed'))
            key(app,' ')
            self.assertIsNone(app.ts_edit)
            self.assertIsNone(app.edit_kind)
            self.assertIsNone(app.edit_key)
            self.assertEqual(app.editor,'')
            self.assertNotEqual(app.view,'edit')
            self.assertTrue(app.native_fault)
            self.assertEqual(app.model,2)
            key(app,'enter')
            self.assertEqual(owner.calls,[('stop',None)])
            self.assertFalse(app.backend.reviews)

    def test_discovered_b_stays_visible_with_a_filter(self):
        app,_=self.app((0,),True)
        self.assertEqual(app.total_keys(),[(0,7),(1,1)])
        key(app,'down');self.assertEqual(app.model,1)
    def test_cache_only_resize_help_dimensions(self):
        app,owner=self.app((0,1,2),True)
        for rows,cols in ((32,120),(24,80),(20,60),(10,39),(1,1),(0,0)):
            app.rows,app.cols=rows,cols
            for model in (0,1,2):
                app.model=model
                for view in ('main','help','parameters','diagnostics'):
                    app.view=view;lines=app.build().to_lines()
                    self.assertEqual(len(lines),rows)
                    self.assertTrue(all(_display_width(line)==cols for line in lines))
        self.assertEqual(owner.calls,[])
    def test_ts_numeric_zero_is_not_a_target_without_native_motion_evidence(self):
        from lift_bench.unified_render import ts_target
        row=dict(cumulative_raw=0,motion_target_mm=0.,motion_active=False)
        self.assertEqual(ts_target(row),'--')
        row.update(cumulative_raw=180,motion_target_mm=27.82777777777778,motion_active=True)
        self.assertEqual(ts_target(row),'27.828')
        row['motion_active']=False
        self.assertEqual(ts_target(row),'27.828')

    def test_ts_parameter_page_uses_shared_chinese_field_labels(self):
        app,_=self.app();app.view='parameters'
        app.ts_rows[1]['configuration']=dict(node_id=1,reduction_ratio=36,direction=-1,jog_speed_dps=3600,brake_ack_contract_verified=False)
        text='\n'.join(app.build().to_lines())
        for label in ('节点ID','减速比','方向','点动速度dps','抱闸ACK'):
            self.assertIn(label,text)
        for raw in ('node_id','reduction_ratio','jog_speed_dps','brake_ack_contract_verified'):
            self.assertNotIn(raw,text)

    def test_native_sample_age_and_collection_error_mark_old_values(self):
        from lift_bench.unified_render import _ts_value, ts_status
        app,_=self.app()
        app.view_clock=lambda:10.
        row=dict(node_id=1,output_position_mm=3.456,output_speed_mm_s=.12,motor_state_label='开启',brake='释放',
                 samples={c:{'valid':True,'received_mono_us':9_900_000} for c in ('0x92','0x9C','0x9A','0x8C')},
                 configuration={'max_preflight_age_ms':200})
        self.assertEqual(_ts_value(app,row,'0x92','output_position_mm','mm'),'3.456mm')
        self.assertIn('开启',ts_status(app,row))
        app.view_clock=lambda:10.2
        self.assertEqual(_ts_value(app,row,'0x92','output_position_mm','mm'),'旧3.456mm')
        self.assertIn('过期',ts_status(app,row))
        app.ts_error='采集失败'
        self.assertIn('采集异常',ts_status(app,row))

    def test_small_floor_cancels_ts_edit_and_blocks_unseen_commands(self):
        app,owner=self.app();key(app,'r');app.editor='.2'
        app.rows,app.cols=10,39
        key(app,'enter');self.assertIsNone(app.ts_edit)
        for action in ('e','f','b','r','p','a','s','B'):
            key(app,action)
        self.assertFalse(owner.calls)
        self.assertIn('终端过小','\n'.join(app.build().to_lines()))
        key(app,' ');self.assertEqual(owner.calls,[('stop',None)])
        key(app,'q');self.assertIn(('close',),owner.calls)
    def test_b_mode_pending_keeps_navigation_locked(self):
        app,_=self.app((0,1,2),True);app.model=1
        app.motion_mode_pending={'keys':((1,1),)}
        key(app,'tab');self.assertEqual(app.model,1)
        key(app,'down');self.assertEqual(app.selected_key,(1,1))
    def test_unified_debug_overview_keeps_comparison_columns(self):
        app,_=self.app((0,1,2),True);app.debug_mode=True
        text='\n'.join(app.build().to_lines())
        for label in ('请求目标','反馈位置','反馈-请求','Kp/Kd','TS5009 ID1'):
            self.assertIn(label,text)
    def test_debug_compact_rows_keep_distinct_ids_at_all_supported_widths(self):
        app,_=self.app((0,1,2),True);app.debug_mode=True
        app.backend=FakeMulti({0:[127],1:[1,4]})
        app.working={0:{127},1:{1,4}};app.cursor={0:127,1:1}
        app.speeds={(0,127):1.,(1,1):1.,(1,4):1.}
        app.steps={(0,127):.1,(1,1):.2,(1,4):.2}
        app._refresh_members()
        for rows,cols in ((32,120),(24,80),(20,60)):
            app.rows,app.cols=rows,cols
            text='\n'.join(app.build().to_lines())
            names=('PMMP ID127','P65MAX-S ID1','P65MAX-S ID4','TS5009 ID1','TS5009 ID3') if cols==120 else ('A ID127','B ID1','B ID4','TS ID1','TS ID3')
            for name in names:self.assertIn(name,text)

    def test_discovery_navigation_uses_candidate_ids_before_open(self):
        app,_=self.app((0,1,2),False)
        app.model=0;app.discovery_factory=lambda:None;app.view='discovery'
        app.candidate_ids={0:[1,7],1:[1,4]};app.cursor={0:1,1:1}
        key(app,'down');self.assertEqual(app.selected_key,(0,7))
        key(app,'tab');key(app,'down');self.assertEqual(app.selected_key,(1,4))
        self.assertIsNone(app.backend)

    def test_unified_ab_discovery_keeps_candidate_and_probe_page(self):
        from test_discovery_ui import discovered
        app,_=self.app((0,1,2),False)
        app.model=0;app.discovery_factory=lambda:None;app.view='discovery'
        app.candidate_ids={0:[1,7],1:[1,4]};app.cursor={0:1,1:1}
        app.discovery_state='scanning'
        app.discovery_snap=discovered((1,7),(1,4),phase=1,closed=False)
        app.discovery_snap.probe_sent=1
        text='\n'.join(app.build().to_lines())
        for label in ('ID1','ID7','一次失能已请求','A 2 台 / B 2 台'):
            self.assertIn(label,text)
        key(app,'tab')
        self.assertIn('ID4','\n'.join(app.build().to_lines()))

    def test_same_batch_b_brake_admitted_once_and_stop_wins(self):
        class Screen:
            def __init__(self, *keys):
                self.keys = iter(keys)
            def timeout(self, _):
                pass
            def getch(self):
                return next(self.keys, -1)
        app, owner = self.app()
        app.input_screen = Screen(ord('b'), ord('b'), 10)
        key(app, 'b')
        self.assertEqual(owner.calls, [('action',(1,),BRAKE_TOGGLE,0,0,1)])
        app.poll()
        app.input_screen = Screen(ord('b'), ord('x'))
        key(app, 'b')
        self.assertEqual(owner.calls[-1], ('stop', (1,)))
        self.assertEqual(owner.calls.count(('action',(1,),BRAKE_TOGGLE,0,0,1)), 1)

    def test_stop_preempts_enter_in_keyboard_batch(self):
        from collections import deque
        class Screen:
            def __init__(self):self.keys=deque([32])
            def getch(self):return self.keys.popleft() if self.keys else -1
            def timeout(self,value):pass
        app,owner=self.app();key(app,'r');app.editor='.2';app.input_screen=Screen()
        key(app,'enter')
        self.assertEqual(owner.calls,[('stop',None)])
        self.assertIsNone(app.ts_edit)


class CliTests(unittest.TestCase):
    def test_models_and_old_config(self):
        self.assertEqual(parse_models('a,b,ts5009'),(0,1,2))
        for value in ('','a,a','c','a, ts5009'):
            with self.assertRaises(ValueError):parse_models(value)
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/'cfg.json';path.write_text(json.dumps({'node_a':7,'ts5009':CONFIG}))
            ab,ts=read_config(path);self.assertEqual(ab['node_a'],7);self.assertEqual(ts,CONFIG)
            path.write_text(json.dumps({'node_a':'invalid','ts5009':CONFIG}))
            with patch('lift_bench.abi.load_config',side_effect=AssertionError('AB parser')):
                self.assertEqual(read_config(path,(2,))[0],{})
            path.write_text(json.dumps(CONFIG));self.assertEqual(read_config(path,(2,),True)[1],CONFIG)
            path.write_text(json.dumps({'ts5009': {'nodes': [{'node_id': n} for n in range(1, 6)]}}))
            with self.assertRaisesRegex(ValueError, '最多支持四个'):
                read_config(path, (2,))
    def test_ts_only_non_tty_and_once_never_load_or_discover(self):
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/'cfg.json';path.write_text(json.dumps({'ts5009':CONFIG,'node_a':'bad'}))
            with contextlib.redirect_stdout(io.StringIO()),patch('ctypes.CDLL',side_effect=AssertionError('DSO load')),patch('lift_bench.ts_discovery.discover_ts5009_details',side_effect=AssertionError('TS discovery')),patch('lift_bench.abi.Config',side_effect=AssertionError('Config')),patch('lift_bench.__main__.Discovery',side_effect=AssertionError('AB discovery')),patch('lift_bench.abi.load_config',side_effect=AssertionError('AB config')),patch('sys.stdin.isatty',return_value=False):
                for args in (['--once'],[]):
                    self.assertEqual(cli.main(['--models','ts5009','--config',str(path),'--library','/missingAB.so',*args]),0)
            with contextlib.redirect_stderr(io.StringIO()),patch('ctypes.CDLL',side_effect=AssertionError('DSO load')),self.assertRaises(SystemExit) as failure:
                cli.main(['--models','ts5009','--once','--config','/missing/config'])
            self.assertEqual(failure.exception.code,2)
    def test_invalid_ts_interface_refused_before_starting_discovery(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root)/'bad.json'
            path.write_text(json.dumps({'ts5009': dict(CONFIG, interface='can0')}))
            with patch('lift_bench.ts_discovery.discover_ts5009_details') as scan, \
                    contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as failure:
                cli.main(['--models', 'ts5009', '--readonly', '--once', '--config', str(path)])
            self.assertEqual(failure.exception.code, 2)
            scan.assert_not_called()

        with patch('lift_bench.ts_discovery.discover_ts5009_details') as scan:
            factory = lambda cfg: self.fail('unexpected backend')
            owner = TsOwner(factory, dict(CONFIG, interface='can0'), discover=scan)
            owner.start()
            try:
                with self.assertRaisesRegex(RuntimeError, '只允许 can-2'):
                    owner.ready.result(timeout=2)
                scan.assert_not_called()
            finally:
                code, report = owner.close().result(timeout=2)
            self.assertEqual(code, 1)
            self.assertTrue(report['exit']['no_native_session'])

    def test_no_config_readonly_inventory_and_unhealthy_scan_are_distinct(self):
        for reply, expected in (([4, 17], 0), ([], 0), (RuntimeError('总线离线'), 1)):
            with self.subTest(reply=reply), tempfile.TemporaryDirectory() as root:
                path = Path(root)/'cfg.json'
                path.write_text('{}')
                output = io.StringIO()
                scanner_args = {'side_effect': reply} if isinstance(reply, Exception) else {'return_value': reply}
                with contextlib.redirect_stdout(output), contextlib.redirect_stderr(io.StringIO()), \
                        patch('lift_bench.ts_discovery.discover_ts5009_details', **scanner_args) as discover, \
                        patch('ts5009_bench.abi.Backend', side_effect=AssertionError('native backend created')):
                    result = cli.main(['--models', 'ts5009', '--readonly', '--once', '--json', '--config', str(path)])
                self.assertEqual(result, expected)
                discover.assert_called_once_with('can1')
                report = json.loads(output.getvalue())
                self.assertEqual(report['nodes'], [])
                self.assertTrue(report['exit']['no_native_session'])
                if expected:
                    self.assertEqual(report['discovery']['status'], 'failed')
                else:
                    self.assertEqual(report['discovery']['unconfigured_responders'], reply)

    def test_readonly_ab_is_rejected_and_interactive_requires_tty(self):
        for args in (['--readonly','--once'],['--interactive','--once'],['--models','x']):
            with contextlib.redirect_stderr(io.StringIO()),self.assertRaises(SystemExit) as error:
                cli.main(args)
            self.assertEqual(error.exception.code,2)
    def test_wrapper_ts_only_skips_usb_preflight(self):
        script=Path(__file__).resolve().parents[1]/'run.sh'
        with tempfile.TemporaryDirectory() as root:
            fake=Path(root)/'python3'
            fake.write_text('#!/bin/sh\ncase "$*" in *usb_preflight*) exit 99;; esac\nprintf "%s\\n" "$*"\n')
            fake.chmod(0o755)
            import os
            env=dict(os.environ,PATH=root+':'+os.environ['PATH'],KM3_LIFT_FIXED_FD2_PORT='bad-port')
            result=subprocess.run(['sh',str(script),'--models','ts5009','--once'],env=env,capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertIn('-m lift_bench',result.stdout)


if __name__=='__main__':unittest.main()
