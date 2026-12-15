"""M28 state -> pinned frames -> native ABI boundaries; no hardware access."""
import copy
import ctypes as C
import os
from pathlib import Path
import sys
import time
import unittest
from unittest.mock import patch
sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from lift_bench.abi import (Backend, DEFAULTS, ProfileConfig, ProfileState, ProfileReview,
    NodeIdRequest, NodeIdOperation, TrajectoryLimitState, Config, Snapshot, SET_PROFILE,
    CONFIGURE_NODE_ID, make_profile, make_node_id, require_m28_abi, STOP, DISABLE)
from lift_bench.multi_abi import MultiBackend, MultiConfig, MemberSnapshot, GroupSnapshot
from lift_bench.app import BenchApp
from lift_bench.errors import error_text
from lift_bench.parameters import node_id_text
from test_app import FakeBackend
from test_multi_ui import fixture as multi_fixture, key
from test_speed_units import capable_library
from tui import _display_width


def features(fake, multi=False):
    fake.profile_cache = {(0, i): ProfileState(size=56, abi_version=1, source=0,
        acceleration_mm_s2=50, deceleration_mm_s2=50, generation=1) for i in (1, 7)}
    fake.node_cache = {(0, i): NodeIdOperation(size=104, abi_version=1, applicable=1) for i in (1, 7)}
    fake.profile_calls, fake.id_calls = [], []
    fake.parameter_code = 0
    fake.limit_cache = TrajectoryLimitState(size=56, abi_version=1, applicable=1)
    def identity(args): return args[:2] if multi else (args[0], 1)
    def profile(*args): return copy.copy(fake.profile_cache[identity(args)])
    def review(*args): return ProfileReview(size=48, abi_version=1, ready=1, token=19,
        acceleration_mm_s2=50, deceleration_mm_s2=50, acceleration_units_s2=100, deceleration_units_s2=100)
    def node(*args): return copy.copy(fake.node_cache[identity(args)])
    def set_profile(*args): fake.profile_calls.append(args); return fake.parameter_code
    def set_id(*args, **kwargs): fake.id_calls.append((args, kwargs)); return fake.parameter_code
    fake.profile, fake.profile_review, fake.node_id_operation = profile, review, node
    fake.set_profile, fake.configure_node_id = set_profile, set_id
    fake.trajectory_limit = lambda *args: copy.copy(fake.limit_cache)
    return fake


def single(size=(80,24)):
    fake = features(FakeBackend())
    app = BenchApp(dict(DEFAULTS, node_a=1, joint_b=1), lambda:fake,
                   mock=True, cols=size[0], rows=size[1])
    key(app, 'enter'); app.poll()
    return app, fake


def fixture(multi=False, size=(80,24)):
    if not multi: return single(size)
    app, fake = multi_fixture(size=size)
    features(fake, True); app.poll()
    return app, fake


def type_text(app, text):
    for ch in text: key(app, ch)


def finish_profile(fake, multi, acceleration, deceleration, result=0):
    if multi: fake.results[(0,1,18)] = (1,result)
    else: fake.action_results[0][18] = (1,result)
    if not result:
        fake.profile_cache[(0,1)] = ProfileState(size=56, abi_version=1, source=1,
            acceleration_mm_s2=acceleration, deceleration_mm_s2=deceleration, generation=2)


class ParameterStateTests(unittest.TestCase):
    def test_profile_default_from_native_and_pending_does_not_optimistically_change(self):
        for multi in (False, True):
            with self.subTest(multi=multi):
                app, fake = fixture(multi)
                self.assertIn('50/50', app.profile_summary((0,1)))
                self.assertIn('默认', app.profile_summary((0,1)))
                key(app,'t'); type_text(app,'120,240'); key(app,'enter')
                self.assertEqual(fake.profile_calls, [(0,1,120.,240.)] if multi else [(0,120.,240.)])
                self.assertIn('配置中', app.profile_summary((0,1)))
                self.assertIn('50/50', app.profile_summary((0,1)))
                self.assertEqual(app.model if multi else app.axis,0)
                finish_profile(fake,multi,120,240); app.poll()
                self.assertIn('120/240', app.profile_summary((0,1)))
                self.assertIn('下一次运动时应用',app.message)
                self.assertNotIn((0,1),app.parameter_pending)
                self.assertEqual(fake.requests,[])

    def test_invalid_profile_cancel_switch_and_unrelated_keys_do_not_submit(self):
        for multi in (False,True):
            for text in ('', '1', '0,1', '-1,2', '1,0', '1e999,2', '1,2,3'):
                with self.subTest(multi=multi,text=text):
                    app,fake=fixture(multi);key(app,'t');type_text(app,text);key(app,'enter')
                    self.assertEqual(fake.profile_calls,[])
                    self.assertEqual(app.view,'edit')
                    self.assertIn('正有限',app.message)
            app,fake=fixture(multi);key(app,'t');type_text(app,'12,21');key(app,'esc')
            self.assertFalse(fake.profile_calls)
            key(app,'t');type_text(app,'12,21');key(app,'tab');key(app,'enter')
            self.assertFalse(fake.profile_calls)
            self.assertEqual(app.model if multi else app.axis,1)

    def test_profile_native_busy_rejection_and_async_error_keep_cache(self):
        for multi in (False,True):
            app,fake=fixture(multi);fake.parameter_code=2002
            key(app,'t');type_text(app,'100,200');key(app,'enter')
            self.assertIn('未入队',app.message);self.assertFalse(app.parameter_pending)
            self.assertIn('50/50',app.profile_summary((0,1)))
            fake.parameter_code=0
            key(app,'t');type_text(app,'100,200');key(app,'enter')
            finish_profile(fake,multi,100,200,2005);app.poll()
            self.assertIn('配置失败',app.message)
            self.assertIn('50/50',app.profile_summary((0,1)))

    def test_duplicate_enter_id_confirm_once_and_sequence_stage_receipt(self):
        for multi in (False,True):
            app,fake=fixture(multi);old_binding=app.settings['node_a'];key(app,'n');type_text(app,'12');key(app,'enter')
            self.assertEqual(app.model if multi else app.axis,0)
            self.assertEqual(app.view,'main')
            self.assertEqual(len(fake.id_calls),1)
            key(app,'enter'); key(app,'y'); key(app,'enter')
            self.assertEqual(len(fake.id_calls),1)
            args,kwargs=fake.id_calls[0]
            self.assertEqual(args,(0,1,12) if multi else (0,1,12))
            self.assertEqual(kwargs,dict(confirmations=2,single_motor_confirmed=1))
            op=fake.node_cache[(0,1)]
            op.operation_seq=1;op.active=1;op.stage=4;op.id_write_attempted=1;op.id_write_ack=1;op.controls_frozen=1
            app.poll();self.assertIn('旧地址读回ID',app.message)
            self.assertTrue(app.address_fenced)
            op.active=0;op.stage=6;op.phase=2;op.id_readback_confirmed=1;op.save_attempted=op.save_ack=1
            op.reboot_required=1;app.poll()
            self.assertIn('持久化未验证',app.message)
            self.assertIn('保存ACK',app.message)
            self.assertEqual(app.settings['node_a'],old_binding)
            self.assertNotIn((0,1),app.parameter_pending)

    def test_unknown_id_partial_write_fences_a_but_stop_disable_exit_still_reachable(self):
        for multi in (False,True):
            app,fake=fixture(multi);key(app,'n');type_text(app,'2');key(app,'enter');key(app,'y')
            op=fake.node_cache[(0,1)]
            op.operation_seq=1;op.id_write_attempted=1;op.controls_frozen=1;op.stage=6;op.phase=4;op.error=2004
            app.poll();self.assertIn('结果未知',app.message)
            before=len(fake.requests)
            for action in ('e','r','t','n','z'):
                key(app,action)
                if app.view=='edit': type_text(app,'1');key(app,'enter')
                self.assertEqual(len(fake.requests),before)
            key(app,'x');self.assertEqual(fake.requests[-1][2] if multi else fake.requests[-1][1],STOP)
            key(app,'d');key(app,'y')
            self.assertEqual(fake.requests[-1][2] if multi else fake.requests[-1][1],DISABLE)
            key(app,'q');self.assertTrue(app.exiting)

    def test_id_preflight_failure_and_missing_api_do_not_claim_persistence(self):
        app,fake=fixture();key(app,'n');type_text(app,'2');key(app,'enter');key(app,'y')
        op=fake.node_cache[(0,1)];op.operation_seq=1;op.stage=6;op.phase=3;op.error=2002
        app.poll();self.assertIn('本次未写ID',app.message);self.assertFalse(app.address_fenced)
        self.assertNotIn('持久化已',app.message)
        del fake.configure_node_id
        key(app,'n');self.assertIn('更新同套完整交付包',app.message)
        self.assertEqual(len(fake.id_calls),1)

    def test_id_validation_cancel_and_no_b_fake_implementation(self):
        for multi in (False,True):
            for text in ('0','128','1','1.5','1e1')+ (('7',) if multi else ()):
                app,fake=fixture(multi);key(app,'n');type_text(app,text);key(app,'enter')
                self.assertEqual(fake.id_calls,[]);self.assertEqual(app.view,'edit')
            app,fake=fixture(multi);key(app,'n');type_text(app,'2');key(app,'esc');key(app,'y')
            self.assertFalse(fake.id_calls)
            key(app,'tab');key(app,'n')
            self.assertIn('现有协议未提供改ID命令',app.message)
            self.assertFalse(fake.id_calls)

    def test_id_mutator_exception_fences_conservatively_before_recovery(self):
        for error in (RuntimeError('写入调用异常'), ValueError('写入后返回异常')):
            app,fake=fixture()
            def throwing(*args,**kwargs): raise error
            fake.configure_node_id=throwing
            key(app,'n');type_text(app,'2');key(app,'enter');key(app,'y')
            self.assertTrue(app.address_fenced);self.assertTrue(app.native_fault)
            self.assertFalse(app.confirm_stage)
            self.assertNotIn('请输入1..127',app.message)
            self.assertIn('结果未知',app.message)

    def test_profile_reviews_are_native_frozen_and_b_torque_limit_is_not_fault(self):
        app,fake=fixture(True)
        key(app,'r');app.editor='2';key(app,'enter');fake.finish_review(0);app.poll()
        item=app.executions[0]['frozen'][0]
        self.assertEqual(item['profile']['acceleration_mm_s2'],50)
        self.assertEqual(item['profile']['token'],19)
        key(app,'esc');key(app,'tab')
        fake.limit_cache.trajectory_torque_limited=1;fake.limit_cache.torque_limit_count=2
        fake.limit_cache.requested_predicted_nm=3;fake.limit_cache.applied_predicted_nm=2
        app.poll();frame='\n'.join(app.build().to_lines())
        self.assertNotIn('轨迹受扭矩限值约束',frame)
        self.assertIn('原生位置',frame)
        self.assertEqual(app.members[(1,1)].state.fault,0)
        key(app,'i');rows='\n'.join(app.parameter_detail_rows((1,1)))
        self.assertIn('不缩步、不重试',rows);self.assertIn('到位不等于机械制动',rows)

    def test_A_origin_event_completes_with_six_count_drift_and_keeps_actual_feedback(self):
        # Replay the field sample: 6064 exact-zero/HM evidence belongs to native;
        # this independent completion is followed by a six-count PP drift sample.
        displacement = 6 / 32768
        for multi in (False, True):
            with self.subTest(multi=multi):
                app, fake = fixture(multi)
                key(app, 'm'); key(app, 'y')
                state = fake.snapshots[(0,1)].state if multi else fake.snapshots[0]
                state.position, state.enabled, state.fresh, state.busy = displacement, 0, 1, 1
                if multi:
                    fake.results[(0,1,10)] = (1,0)
                else:
                    fake.action_results[0][10] = (1,0)
                request_count = len(fake.requests)
                app.poll()
                self.assertIn('机械原点已确认', app.message)
                self.assertIn('当前位移0.00018310546875 mm', app.message)
                self.assertIn('当前反馈新鲜，当前失能', app.message)
                self.assertIsNone(app.pending_actions.get((0,1)) if multi else app.mechanical_pending[0])
                self.assertEqual(state.position, displacement)
                # Feedback and enable can change after the already-completed event.
                state.fresh, state.enabled = 0, 1
                app.poll()
                self.assertIn('机械原点已确认', app.message)
                self.assertIn('当前反馈过期/未知', app.message)
                self.assertIn('上次使能', app.message)
                self.assertIsNone(app.pending_actions.get((0,1)) if multi else app.mechanical_pending[0])
                state.fresh = 1
                app.poll()
                self.assertIn('当前反馈新鲜，当前使能', app.message)
                self.assertEqual(len(fake.requests), request_count)
                self.assertEqual(state.position, displacement)

    def test_A_origin_nonzero_result_or_old_completion_never_confirms_drift_sample(self):
        for multi in (False, True):
            for result in (2002,2003,2004,2005):
                with self.subTest(multi=multi, result=result):
                    app, fake = fixture(multi)
                    if multi: fake.results[(0,1,10)] = (9,0)
                    else: fake.action_results[0][10] = (9,0)
                    key(app,'m');key(app,'y')
                    state = fake.snapshots[(0,1)].state if multi else fake.snapshots[0]
                    state.position, state.enabled, state.fresh, state.busy = 6/32768, 0, 0, 0
                    app.poll()
                    self.assertNotIn('机械原点已确认', app.message)
                    self.assertFalse(app.a_zero_completions)
                    if multi: fake.results[(0,1,10)] = (10,result)
                    else: fake.action_results[0][10] = (10,result)
                    app.poll()
                    self.assertNotIn('机械原点已确认', app.message)
                    self.assertFalse(app.a_zero_completions)
                    self.assertIsNone(app.pending_actions.get((0,1)) if multi else app.mechanical_pending[0])
                    self.assertEqual(state.position, 6/32768)

    def test_A_zero_2002_does_not_guess_phase_or_busy(self):
        text=error_text(2002,'mechanical_zero')
        self.assertIn('机械设零未完成',text);self.assertIn('核验零点状态',text)
        self.assertNotIn('忙',text);self.assertNotIn('未发送',text)


class ParameterFrameTests(unittest.TestCase):
    def test_pinned_sizes_NO_COLOR_and_confirm_constraints_visible(self):
        root=Path('/home/zakiu/km3-artifacts/M29/ui/parameters');root.mkdir(parents=True,exist_ok=True)
        for multi in (False,True):
            for size in ((60,24),(80,24),(120,30)):
                app,fake=fixture(multi,size)
                for page in ('main','profile','id','confirm'):
                    if page=='profile':key(app,'t')
                    elif page=='id':key(app,'esc');key(app,'n')
                    elif page=='confirm':type_text(app,'12')
                    with patch.dict(os.environ,{'NO_COLOR':'1'}):
                        lines=app.build().to_lines();text='\n'.join(lines)
                        self.assertEqual([_display_width(line) for line in lines],[size[0]]*size[1])
                        self.assertNotRegex(''.join(app.render_frame(None,lines)),r'\x1b\[[0-9;]*m')
                    for required in ('空格 全部停止','q'):
                        self.assertIn(required,text)
                    if page=='main':
                        self.assertIn('50/50',text)
                        self.assertIn('[t]加/减' if multi else 't设置',text)
                    if page=='confirm':
                        for required in ('修改设备ID','新ID：12','仅本台接A总线','保存全部参数','断电重上电','Enter直接提交'):
                            self.assertIn(required,text)
                    (root/('%s-%dx%d-%s.txt'%('multi' if multi else 'single',*size,page))).write_text(text+'\n')

    def test_floor_cannot_admit_id_confirmation_and_stop_is_universal(self):
        for multi in (False,True):
            app,fake=fixture(multi);old_binding=app.settings['node_a'];key(app,'n');type_text(app,'12')
            app.cols=39;app.rows=10;key(app,'enter');key(app,'y');self.assertFalse(fake.id_calls)
            key(app,' ');self.assertEqual(fake.stops,1)


class ParameterAbiTests(unittest.TestCase):
    def test_layouts_and_frozen_old_layouts(self):
        for cls,size in ((ProfileConfig,32),(ProfileState,56),(ProfileReview,48),(NodeIdRequest,32),
                         (NodeIdOperation,104),(TrajectoryLimitState,56),(Config,1704),(Snapshot,200),
                         (MultiConfig,2176),(MemberSnapshot,568),(GroupSnapshot,96)):
            self.assertEqual(C.sizeof(cls),size)
        self.assertEqual(ProfileState.generation.offset,48)
        self.assertEqual(NodeIdOperation.operation_seq.offset,80)
        self.assertEqual(TrajectoryLimitState.requested_predicted_nm.offset,40)

    def test_missing_or_wrong_each_capability_never_creates_handle(self):
        for feature,symbols in (('profile',('set_profile','profile','profile_review')),
                                ('node_id',('configure_node_id','node_id_operation')),
                                ('trajectory_limit',('trajectory_limit',))):
            for absent in ('wrong_version',*[prefix+symbol for prefix in ('km3_lift_bench_','km3_lift_multi_') for symbol in symbols]):
                for cls in (Backend,MultiBackend):
                    lib=capable_library()
                    if absent=='wrong_version':getattr(lib,'km3_lift_bench_'+feature+'_abi_version').return_value=2
                    else:delattr(lib,absent)
                    with self.subTest(feature=feature,absent=absent,cls=cls.__name__),patch('lift_bench.abi.C.CDLL',return_value=lib):
                        with self.assertRaisesRegex(RuntimeError,'更新同套完整交付包'):
                            if cls is Backend:cls('/mock/lib.so',dict(DEFAULTS),'/tmp',mock=True)
                            else:cls('/mock/lib.so',dict(DEFAULTS),{0:[dict(id=1,scale=4,minimum=-50,maximum=50)]},'/tmp',mock=True)
                    lib.km3_lift_bench_create.assert_not_called();lib.km3_lift_multi_create.assert_not_called()

    def test_typed_requests_no_generic_action_fallback(self):
        for cls,multi in ((Backend,False),(MultiBackend,True)):
            backend=cls.__new__(cls);backend.handle=123;backend.library=capable_library()
            prefix='km3_lift_multi_' if multi else 'km3_lift_bench_'
            seen=[]
            def profile(*args):
                cfg=C.cast(args[-1],C.POINTER(ProfileConfig)).contents
                seen.append((cfg.size,cfg.abi_version,cfg.acceleration_mm_s2,cfg.deceleration_mm_s2,cfg.profile_type));return 2002
            def node(*args):
                req=C.cast(args[-1],C.POINTER(NodeIdRequest)).contents
                seen.append((req.size,req.abi_version,req.old_id,req.new_id,req.confirmations,req.single_motor_confirmed));return 2005
            getattr(backend.library,prefix+'set_profile').side_effect=profile
            getattr(backend.library,prefix+'configure_node_id').side_effect=node
            self.assertEqual(backend.set_profile(*((0,1) if multi else (0,)),50,75),2002)
            self.assertEqual(backend.configure_node_id(0,1,12,2,1),2005)
            self.assertEqual(seen,[(32,1,50.,75.,0),(32,1,1,12,2,1)])
            getattr(backend.library,prefix+'request').assert_not_called()
            for action in (18,19):
                with self.assertRaises(ValueError):
                    backend.request(*((0,1,action) if multi else (0,action)))
            getattr(backend.library,prefix+'request').assert_not_called()
        for values in ((0,50),(-1,50),(float('nan'),50),(True,50)):
            with self.assertRaises(ValueError):make_profile(*values)
        for values in ((1,1,2,1),(1,128,2,1),(1,2,1,1),(1,2,2,0)):
            with self.assertRaises(ValueError):make_node_id(*values)

    def test_all_cache_queries_initialize_exact_header_without_io(self):
        for cls,multi in ((Backend,False),(MultiBackend,True)):
            backend=cls.__new__(cls);backend.handle=123;backend.library=capable_library()
            prefix='km3_lift_multi_' if multi else 'km3_lift_bench_'
            for name,struct in (('profile',ProfileState),('profile_review',ProfileReview),('node_id_operation',NodeIdOperation),('trajectory_limit',TrajectoryLimitState)):
                def query(*args):
                    out=C.cast(args[-1],C.POINTER(struct)).contents
                    self.assertEqual((out.size,out.abi_version),(C.sizeof(struct),1));return 0
                getattr(backend.library,prefix+name).side_effect=query
                getattr(backend,name)(*((0,1) if multi else (0,)))
            getattr(backend.library,prefix+'request').assert_not_called()


if __name__=='__main__':unittest.main()
