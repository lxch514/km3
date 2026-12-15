"""Narrow historical-pose recovery, injected into the frozen acceptance runner.

Only raw quantities observed by the backend are used. No origin rewrite,
RETURN_ORIGIN, parameter write, enable, fault reset, or autonomous retry exists.
The control session deliberately remains alive until the real entry os._exit:
normal Close would restore this new session's initial brake, not this target.
"""
import copy
import signal
import traceback

TARGETS = {1: (-40053, '释放'), 3: (204274, '刹住')}
MAX_SEGMENT_RAW = 17900
MAX_SEGMENTS = 3
MAX_NODE_NS = 20000000000


def make_runner(p):
    class RecoveryRunner(p.Runner):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, **kwargs)
            self.node_deadline = None
            self.summary.update(preparation=True, historical_targets=copy.deepcopy(TARGETS),
                                normal_control_close_called=False,
                                intentional_control_session_exit=False)

        def call(self, label, method, *args, emergency=False):
            if not emergency and self.node_deadline is not None:
                p.require(self.clock.monotonic_ns() < self.node_deadline,
                          'historical recovery per-node20s deadline')
            result = super().call(label, method, *args, emergency=emergency)
            if not emergency and self.node_deadline is not None:
                p.require(self.clock.monotonic_ns() <= self.node_deadline,
                          'historical recovery per-node20s deadline')
            return result

        def refresh(self, ident, *args, **kwargs):
            row = super().refresh(ident, *args, **kwargs)
            if kwargs.get('stationary'):
                p.require(not row['motion_active'], 'recovery requires inactive stationary motion')
            if self.mode == 'control':
                initial = self.initial[ident]
                origin = initial['multi_angle_raw']
                p.require(origin-36000 <= row['multi_angle_raw'] <= origin+36000,
                          'recovery fresh position outside temporary soft envelope')
                p.require(row['motor_state'] == initial['motor_state'], 'recovery motor state changed')
            return row

        def remaining_plan(self, ident, row, remaining_segments):
            target = TARGETS[ident][0]
            delta = target-row['multi_angle_raw']
            p.require(type(delta) is int, 'historical raw distance unavailable')
            origin = self.initial[ident]['multi_angle_raw']
            p.require(origin-36000 <= target <= origin+36000,
                      'historical target outside temporary target envelope')
            p.require(abs(delta) <= remaining_segments*MAX_SEGMENT_RAW+100,
                      'historical target exceeds three bounded segments')
            if abs(delta) > 100:
                p.require(self.budgets[ident]+abs(delta) <= 100000 and
                          self.total_raw+abs(delta) <= 200000,
                          'historical planned cumulative motion budget')
                p.require(row['cumulative_raw']+abs(delta) <= 100000 and
                          row['session_cumulative_raw']+abs(delta) <= 4608000,
                          'historical C++ planned cumulative motion budget')
            return delta

        def recover_node(self, ident):
            self.active_node = ident
            self.node_deadline = self.clock.monotonic_ns()+MAX_NODE_NS
            initial = self.initial[ident]
            target, desired_brake = TARGETS[ident]
            row = self.refresh(ident, full=True, label='recovery control initial Full',
                               brake=initial['brake'], stationary=True)
            p.require(abs(row['multi_angle_raw']-initial['multi_angle_raw']) <= 100,
                      'recovery state changed between readonly/control')
            p.require(type(row['origin_raw']) is int and
                      abs(row['origin_raw']-row['multi_angle_raw']) <= 100 and
                      abs(row['origin_raw']-initial['multi_angle_raw']) <= 100,
                      'recovery C++ control origin not freshly captured')
            self.control_origin[ident] = row['origin_raw']
            row = self.stable(ident, row['brake'], label='recovery initial stable')
            delta = self.remaining_plan(ident, row, MAX_SEGMENTS)
            if abs(delta) > 100:
                if row['brake'] == p.APPLIED:
                    release_origin = row['multi_angle_raw']
                    self.brake(ident, p.BRAKE_RELEASE, p.RELEASED, 'recovery release for displacement')
                    self.release_settle(ident, release_origin)
                for index in range(MAX_SEGMENTS):
                    self.stable(ident, p.RELEASED, label='recovery segment%d stable' % (index+1))
                    row = self.refresh(ident, label='recovery segment%d fresh plan' % (index+1),
                                       brake=p.RELEASED, stationary=True)
                    delta = self.remaining_plan(ident, row, MAX_SEGMENTS-index)
                    if abs(delta) <= 100:
                        break
                    segment = max(-MAX_SEGMENT_RAW, min(MAX_SEGMENT_RAW, delta))
                    # Always JOG toward this historical physical target. The
                    # native return_delta_raw points at a different session.
                    self.move(ident, segment, 3600, 'recovery segment%d' % (index+1))
                row = self.stable(ident, p.RELEASED, origin=target,
                                  label='historical target stable before STOP')
            else:
                self.check(True, 'historical target already within100; no displacement',
                           node_id=ident, delta_raw=delta)
            self.call('recovery explicit STOP', 'action', ident, p.STOP, 0, 0, 0)
            row = self.stable(ident, row['brake'], origin=target,
                              label='historical target fresh stable after STOP')
            if row['brake'] != desired_brake:
                action = p.BRAKE_APPLY if desired_brake == p.APPLIED else p.BRAKE_RELEASE
                self.brake(ident, action, desired_brake, 'restore historical brake')
                if desired_brake == p.RELEASED:
                    self.release_settle(ident, target)
            else:
                self.check(True, 'historical brake already correct; no redundant write', node_id=ident)
            final = self.stable(ident, desired_brake, origin=target, separated=True,
                                label='historical brake separated stable')
            self.summary['nodes'][str(ident)] = dict(initial=initial, historical_target_raw=target,
                final=copy.deepcopy(final), new_control_origin_raw=row['origin_raw'])
            self.node_deadline = None
            self.active_node = None

        def execute(self):
            self.ev.save('recipe.json', dict(source_sha=p.SOURCE_SHA, nodes=p.NODES,
                historical_targets=TARGETS, sequence='readonly Full both/zero-write Close; bounded historical JOG; explicit STOP; historical brake restore; both final proof; OS exit without control Close',
                max_step_seconds=5, max_node_seconds=20, max_segments=3,
                max_segment_raw=17900, speed_dps=3600, arrival_tolerance_raw=100,
                observation_envelope_raw=36000, per_node_raw=100000, total_raw=200000,
                restoration_reference='fixed historical physical raw targets; never native RETURN_ORIGIN',
                session_exit='intentional no control Close/Destroy; OS closes descriptor only',
                failure='STOP both before diagnostics; pure snapshots; no control Close/Destroy'))
            try:
                cfg = copy.deepcopy(self.config)
                cfg['log_dir'] = str(self.ev.root/'session-readonly')
                self.ev.save('readonly-config.json', cfg)
                self.create(cfg, True)
                for ident in p.NODES:
                    row = self.refresh(ident, full=True, label='recovery readonly initial Full',
                                       initial=True, stationary=True)
                    p.require(row['motor_state_known'] and row['motor_enabled'],
                              'recovery requires enabled known motor; RUN forbidden')
                    self.initial[ident] = copy.deepcopy(row)
                code, report = self.call('recovery readonly zero-write Close', 'close')
                p.require(code == 0 and report['exit']['result'] == 0 and
                          report['exit']['bus_close_error'] == 0 and
                          report['exit']['readonly_zero_control_writes'] is True,
                          'recovery readonly zero-write Close failed')
                self.summary['readonly_exit'] = report
                self.backend = None
                # Check BOTH targets before creating a control session or any
                # control write, including conditional release and STOP.
                for ident in p.NODES:
                    self.remaining_plan(ident, self.initial[ident], MAX_SEGMENTS)
                self.create(self.config_control(), False)
                for ident in p.NODES:
                    self.recover_node(ident)
                for ident in p.NODES:
                    target, brake = TARGETS[ident]
                    self.stable(ident, brake, origin=target, separated=True,
                                label='both final historical target/brake stable')
                    row = self.refresh(ident, full=True, label='both final historical Full',
                                       brake=brake, stationary=True)
                    p.require(abs(row['multi_angle_raw']-target) <= 100 and
                              row['motor_state'] == self.initial[ident]['motor_state'],
                              'both final historical state mismatch')
                    self.summary['nodes'][str(ident)]['final_full'] = copy.deepcopy(row)
                self.summary.update(success=True, electrical_success=True,
                    status='historical_preparation_complete_pending_OS_descriptor_exit',
                    intentional_control_session_exit=True,
                    no_close_reason='Close restores the new recovery session brake/origin and would undo historical restoration',
                    initial=self.initial, post_exit_zero_receivers='pending Root independent OS-only check')
            except BaseException as exc:
                for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
                    signal.signal(sig, signal.SIG_IGN)
                self.summary['traceback'] = traceback.format_exc()
                self.stop_only('%s: %s' % (type(exc).__name__, exc))
            return self.summary

    return RecoveryRunner
