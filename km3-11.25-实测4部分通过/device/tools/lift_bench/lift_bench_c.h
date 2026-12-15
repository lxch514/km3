#pragma once
/* Versioned POD ABI. All calls are non-RT, exception contained; no protocol in Python.
 * The caller serializes ALL mutating calls, including close/release_unknown/destroy.
 * Cache queries (snapshot/diagnostics/motion_state) may run concurrently with one
 * mutator, while the handle remains alive. Never destroy until readers finish. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define KM3_LIFT_BENCH_ABI 2u
typedef struct {
    uint32_t size, abi_version, mock;
    uint32_t node_a, joint_b, device_type, channel_a, channel_b;
    double mm_per_rev, min_mm, max_mm, min_deg, max_deg;
    double kp, kd, max_speed_rad_s, torque_limit_nm;
    char serial[64], log_dir[512], helper_path[512], ownership_directory[512];
} Km3LiftConfig;
typedef struct {
    uint32_t size, online, enabled, moving, fresh, fault, alarm, busy, review_ready;
    int32_t error;
    uint64_t feedback_us, commands_completed, tx_count, rx_count, max_tx_gap_us;
    double position, velocity, review_target, review_motor_units, review_speed, review_input_speed,
        review_seconds;
    char serial[64];
} Km3LiftSnapshot;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftConfig) == 1704, "ABI 2 config layout");
static_assert(sizeof(Km3LiftSnapshot) == 200, "ABI 2 snapshot layout");
#endif
enum Km3LiftAction {
    KM3_LIFT_ENABLE = 1,
    KM3_LIFT_STOP = 2,
    KM3_LIFT_DISABLE = 3,
    KM3_LIFT_ZERO = 4,
    KM3_LIFT_RESET = 5,
    KM3_LIFT_REVIEW_ABSOLUTE = 6,
    KM3_LIFT_REVIEW_RELATIVE = 7,
    KM3_LIFT_EXECUTE = 8,
    KM3_LIFT_CALIBRATE = 9,
    KM3_LIFT_MECHANICAL_ZERO = 10,
    KM3_LIFT_ACK_ALARM = 11,
    KM3_LIFT_MOCK_FAULT = 12,
    KM3_LIFT_MOCK_SDO_DELAY = 13,
    KM3_LIFT_ENABLE_WITH_CAPTURE = 14,
    KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE = 15
};
uint32_t km3_lift_bench_abi_version(void);
/* Native P65 position: final Pcmd from the first Control, Vcmd=0. No native
 * profile speed/ETA exists. Legacy speed inputs are ignored by B review.
 * Existing PODs remain frozen. Creation timeout is an observation upper bound,
 * 1000..600000ms (default 30000 through the original factory), not a promised ETA. */
#define KM3_LIFT_NATIVE_POSITION_ABI 1u
typedef struct {
    uint32_t size, abi_version, applicable, valid;
    uint64_t arrival_timeout_us;
    double kp, kd, feedforward_nm, torque_limit_nm;
    double requested_target_deg, quantized_final_deg, predicted_nm;
    /* target_sent = HAL admission/attempt, not receipt or physical arrival.
     * arrival_observed = new matched feedback within tolerance and near zero.
     * rejection_reason: 0 none, 1 final predicted torque, 2 measured protection,
     * 3 finite arrival deadline. This is not an exhaustive generic error decoder. */
    uint32_t target_sent, arrival_observed, rejection_reason, reserved;
    uint64_t arrival_deadline_us;
} Km3LiftNativePositionState;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftNativePositionState) == 104, "native position ABI1");
#endif
uint32_t km3_lift_bench_native_position_abi_version(void);
void* km3_lift_bench_create_native_position(const Km3LiftConfig*, uint32_t arrival_timeout_ms);
int km3_lift_bench_native_position(void*, uint32_t axis, Km3LiftNativePositionState*);
/* Additive cache only: no bus IO. Existing ABI2/Multi1 layouts stay frozen.
 * 603F last_device_error is history, not the current device-fault predicate.
 * action_result(RESET=5) supplies retained completion/result separately. */
#define KM3_LIFT_FAULT_STATUS_ABI 1u
typedef struct {
    uint32_t size, abi_version, valid, fresh;
    uint32_t device_fault, warning, active_alarm, motion_blocked, transport_quarantined;
    uint32_t statusword, error_register, last_device_error, fault_bits;
    uint64_t feedback_us;
} Km3LiftFaultStatus;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftFaultStatus) == 64, "fault status ABI1 layout");
#endif
uint32_t km3_lift_bench_fault_status_abi_version(void);
int km3_lift_bench_fault_status(void* session, uint32_t axis, Km3LiftFaultStatus* status);
/* Additive units capability; existing ABI 2 PODs and legacy rpm entry stay frozen. */
#define KM3_LIFT_LINEAR_SPEED_ABI 1u
uint32_t km3_lift_bench_linear_speed_abi_version(void);
/* Additive PMMP-only parameters. Existing ABI2/Multi1 POD layouts are frozen.
 * Profile changes are host-only queued actions (18), invalidate old reviews and
 * take effect on a subsequent reviewed Execute. Defaults: 50 mm/s2 each, type0
 * trapezoid. No parameter is downloaded by set_profile. Query is cache-only.
 * Quantized values use the latest observed calibration; calibration_valid=0
 * means no such observation yet. source:0 default,1 explicitly configured. */
#define KM3_LIFT_PROFILE_ABI 1u
typedef struct {
    uint32_t size, abi_version;
    double acceleration_mm_s2, deceleration_mm_s2;
    uint32_t profile_type, reserved;
} Km3LiftProfileConfig;
typedef struct {
    uint32_t size, abi_version, source, profile_type;
    double acceleration_mm_s2, deceleration_mm_s2;
    uint32_t acceleration_units_s2, deceleration_units_s2, calibration_valid, reserved;
    uint64_t generation;
} Km3LiftProfileState;
typedef struct {
    uint32_t size, abi_version, ready, profile_type;
    uint64_t token;
    double acceleration_mm_s2, deceleration_mm_s2;
    uint32_t acceleration_units_s2, deceleration_units_s2;
} Km3LiftProfileReview;
uint32_t km3_lift_bench_profile_abi_version(void);
int km3_lift_bench_set_profile(void*, uint32_t axis, const Km3LiftProfileConfig*);
int km3_lift_bench_profile(void*, uint32_t axis, Km3LiftProfileState*);
int km3_lift_bench_profile_review(void*, uint32_t axis, Km3LiftProfileReview*);
/* Explicit A node-ID transaction (retained action19 result). The operator must
 * confirm that ONLY this motor is connected; silence never proves a free ID.
 * confirmations=2 and single_motor_confirmed=1 are required. 200C:02 is written
 * once at old_id, read back there, then 1010:01 save-ALL is written once.
 * Save ACK/capability readback is NOT persistence/completion proof. A successful
 * terminal phase2 means RAM ID readback + save ACK only; reboot_verified remains0.
 * Any possibly attempted ID write freezes later A control/configuration writes,
 * revokes reviews, and prohibits retry. Observation, stop, disable and resource
 * release remain available. Close, manually power-cycle, then rediscover.
 * stage:0 Idle,1 Queued,2 Preflight,3 IDWrite,4 IDReadback,5 Save,6 Finished.
 * phase:0 Accepted,1 Sent,2 ACKAndRAMReadback,3 Failed,4 Unknown.
 * A terminal cache requires newer operation_seq, active=0,stage=6. */
#define KM3_LIFT_NODE_ID_ABI 1u
typedef struct {
    uint32_t size, abi_version, old_id, new_id;
    uint32_t confirmations, single_motor_confirmed, reserved[2];
} Km3LiftNodeIdRequest;
typedef struct {
    uint32_t size, abi_version, applicable, active;
    uint32_t stage, phase;
    int32_t error;
    uint32_t old_id, new_id, id_write_attempted, id_write_ack, id_readback_confirmed;
    uint32_t save_attempted, save_ack, save_readback_value, controls_frozen;
    uint32_t reboot_required, reboot_verified, save_readback_valid, reserved;
    uint64_t operation_seq, started_us, completed_us;
} Km3LiftNodeIdOperation;
uint32_t km3_lift_bench_node_id_abi_version(void);
int km3_lift_bench_configure_node_id(void*, uint32_t axis, const Km3LiftNodeIdRequest*);
int km3_lift_bench_node_id_operation(void*, uint32_t axis, Km3LiftNodeIdOperation*);
#ifdef __cplusplus
static_assert(sizeof(Km3LiftProfileConfig) == 32, "profile config ABI1");
static_assert(sizeof(Km3LiftProfileState) == 56, "profile state ABI1");
static_assert(sizeof(Km3LiftProfileReview) == 48, "profile review ABI1");
static_assert(sizeof(Km3LiftNodeIdRequest) == 32, "node ID request ABI1");
static_assert(sizeof(Km3LiftNodeIdOperation) == 104, "node ID operation ABI1");
#endif
/* Cache-only predicted torque diagnostic, NOT measured motor torque. Nm fields
 * describe the latest admitted ordinary control candidate against its latest
 * feedback. applicable=0 for A. Count/time survive target/stop/anchor changes. */
#define KM3_LIFT_TRAJECTORY_LIMIT_ABI 1u
typedef struct {
    uint32_t size, abi_version, axis, applicable, trajectory_torque_limited, reserved;
    uint64_t torque_limit_count, last_limit_mono_us;
    double requested_predicted_nm, applied_predicted_nm;
} Km3LiftTrajectoryLimitState;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftTrajectoryLimitState) == 56, "trajectory limit ABI1");
#endif
uint32_t km3_lift_bench_trajectory_limit_abi_version(void);
int km3_lift_bench_trajectory_limit(void*, uint32_t axis, Km3LiftTrajectoryLimitState*);
void* km3_lift_bench_create(const Km3LiftConfig* config);
/* Review speed: axis A motor rpm (converted by C++ with current mm/rev).
 * Axis B legacy speed is ignored; B review_speed/review_seconds are zero, no ETA.
 * review_input_speed retains the supplied legacy value for provenance only.
 * ENABLE_WITH_CAPTURE: axis B only, confirmations==2; operator confirms support
 * before one FD disable/state capture followed by guarded FC enable.
 * STOP returning 0 accepts an asynchronous stop request. It does not establish
 * physical standstill or retract frames already admitted to transmission. */
int km3_lift_bench_request(void* session, uint32_t axis, uint32_t action, double value,
                           double speed, uint32_t confirmations);
/* Explicit linear review contract: axis A (0), REVIEW_ABSOLUTE/RELATIVE only.
 * value is mm and speed is mm/s, passed directly to native linear review using
 * live calibration. Nonfinite value/speed and nonpositive speed return 1001 before
 * queue admission. B and all other actions are rejected; no legacy rpm fallback.
 * Snapshot review_input_speed and review_speed are both mm/s for this entry.
 * Callers must require linear_speed_abi_version()==1 before using this capability. */
int km3_lift_bench_request_linear_mm_s(void* session, uint32_t axis, uint32_t action, double value,
                                       double speed, uint32_t confirmations);
/* Atomic admission only: either BOTH reviewed commands queued or neither queued.
 * Physical transmission cannot be transactional across independent actuators. */
int km3_lift_bench_execute_both(void* session);
/* Synchronous software-only invalidation; never sends frames or clears quarantine.
 * axis=0/1 invalidates one axis, axis=2 invalidates BOTH atomically. Cancels queued
 * review/execute and prevents an in-flight review from publishing stale authority.
 * A native execution already started cannot retract frames already admitted.
 * MECHANICAL_ZERO action10: A is E06 method35, B is EF; both require confirmations=2.
 * A success requires new homing completion + post-trigger6064 exactly0 and
 * disabled PP restored. With explicit bench zero tolerance, final disabled
 * position may have a bounded actual offset; snapshot.position preserves it.
 * power-cycle persistence is explicitly UNVERIFIED. No save/NMT/reset is issued. */
int km3_lift_bench_invalidate_review(void* session, uint32_t axis);
int km3_lift_bench_stop_all(void* session);
int km3_lift_bench_snapshot(void* session, uint32_t axis, Km3LiftSnapshot* snapshot);
/* Independent read-only diagnostics; ABI 2 Config/Snapshot layouts stay unchanged.
 * Initialize size and abi_version exactly. Invalid/null inputs return 1001 without
 * modifying output. Copies the worker-published cache, never calls Controller or IO.
 * applicable=0 for A: all P65-specific fields are zero. Counters are session-local.
 * policy: 0 Strict, 1 StateObservation; phase: 0 Accepted,1 Sent,2 Confirmed,3 Failed,
 * 4 Unknown. source: 0 None,1 ZeroMsgid,2 MatchedReply,3 SpecialReply.
 * special_command: 0 None,1 Enable,2 Disable,3 CaptureDisable,4 MechanicalZero.
 * special_* survives ordinary replies; observation_source describes latest accepted
 * RX while special_observation_source describes the retained special observation.
 * matched_reply_* counts ONLY successful expected ordinary Control replies.
 * disable_admitted is the FD barrier, not a claim of physical disable/standstill.
 * Return 0 means a cache copy only, never a physical command acknowledgement. */
#define KM3_LIFT_DIAGNOSTICS_ABI 1u
typedef struct {
    uint32_t size, abi_version, axis, applicable, special_reply_policy, phase;
    uint32_t special_command, special_phase, capture_disable_phase;
    uint32_t observation_source, special_observation_source, pending_msgid;
    uint32_t special_observation_msgid, disable_admitted;
    uint64_t sample_seq, feedback_mono_us, tx_count, unmatched_count;
    uint64_t matched_reply_count, matched_reply_mono_us;
    uint64_t special_observation_count, special_observation_mono_us;
} Km3LiftDiagnostics;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftDiagnostics) == 120, "diagnostics ABI 1 layout");
#endif
int km3_lift_bench_diagnostics(void* session, uint32_t axis, Km3LiftDiagnostics* diagnostics);
/* Independent software observation/lifecycle cache; existing three PODs are frozen.
 * Strict size/version validation, no IO. P65 fields are zero for A (applicable=0).
 * feedback_motion preserves raw nonzero speed; stationary_observed means unchanged
 * position codes over a quantization-derived window, NOT physical standstill.
 * A resource release says nothing about mechanical safety or command causality. */
#define KM3_LIFT_MOTION_ABI 1u
typedef struct {
    uint32_t size, abi_version, axis, applicable;
    uint32_t trajectory_active, feedback_motion, stationary_observed, feedback_near_zero;
    uint32_t stable_samples, host_action_active, disabled_exit_observed;
    uint32_t resource_release_eligible, resources_closed, resource_release_unknown;
    uint64_t stable_since_us, stable_last_us, stable_window_us;
    uint64_t disabled_exit_mono_us, disabled_exit_expires_us;
} Km3LiftMotionState;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftMotionState) == 96, "motion ABI 1 layout");
#endif
int km3_lift_bench_motion_state(void* session, uint32_t axis, Km3LiftMotionState* state);
/* Independent retained result of explicit B action15. Return 0 is a cache copy.
 * A: applicable=0 and all operation fields zero. Existing four PODs stay frozen.
 * stage: 0 Idle,1 Requested,2 QueuedDisable,3 AwaitDisabled,4 QueuedZero,
 * 5 AwaitZero,6 Finished. phase and fd/ef_phase: Accepted0/Sent1/Confirmed2/
 * Failed3/Unknown4. action_result15=0 means queue admission ONLY.
 * operation_seq increments on each accepted action15, including queued cancellation.
 * Only newer operation_seq + active=0/stage=6 is terminal. Confirmed additionally
 * requires zero_readback_confirmed=1; EF must match strictly, healthy/disabled,
 * |speed|<=.01 rad/s, torque within limit, |position|<=one maximum position LSB.
 * FD state observation may remain Unknown independently of confirmed EF.
 * persistence_verified is always 0: power-cycle retention has not been tested.
 * Stop/close cancel future admissions, never retract admitted FD/EF or retry them.
 * Query validates size/version exactly; bad input leaves output untouched. */
#define KM3_LIFT_ZERO_OPERATION_ABI 1u
typedef struct {
    uint32_t size, abi_version, axis, applicable;
    uint32_t active, stage, phase;
    int32_t error;
    uint32_t used_capture, fd_admitted, fd_phase, fd_msgid;
    uint32_t ef_admitted, ef_phase, ef_msgid, zero_readback_confirmed;
    uint32_t persistence_verified, reserved;
    uint64_t operation_seq, started_us, completed_us, fd_mono_us, ef_mono_us;
} Km3LiftZeroOperation;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftZeroOperation) == 112, "zero operation ABI 1 layout");
#endif
int km3_lift_bench_zero_operation(void* session, uint32_t axis, Km3LiftZeroOperation* operation);
/* Only after close has latched, with confirmations==2: explicitly release communication
 * with unknown physical result. A must be disabled with no host motion, B must have
 * admitted FD and no remaining host action. 2002 means owner cleanup still pending;
 * 0 means resources joined/released ONLY. No implicit FD, retry or Close success.
 * Once selected no new requests are accepted. Destroy only after resources_closed. */
int km3_lift_bench_release_unknown(void* session, uint32_t confirmations);
/* Read-only, last completion for this action. completion=0 means never completed;
 * otherwise it is commands_completed at that action's publication. Other actions,
 * polling and automatic fault-stop never overwrite this slot. Capture a baseline
 * before request and wait for a strictly newer completion to attribute the result.
 * B mechanical-zero success here means EF queued, not its later acknowledgement. */
int km3_lift_bench_action_result(void* session, uint32_t axis, uint32_t action,
                                 uint64_t* completion, int32_t* result);
/* Requests both stops. Close succeeds with fresh zero observations, or B's bounded
 * retained stable-position/disabled observation (default 400ms after explicit FD);
 * P65 enabled HOLD is retained and returns 2002 until an explicit reviewed disable.
 * Unknown feedback returns 2004: operator intervention is required, never silent exit. */
int km3_lift_bench_close(void* session);
void km3_lift_bench_destroy(void* session);
/* Independent discovery: never constructs a motor controller or sends NMT,
 * enable, motion, reset, or parameter writes. Existing ABI 2 stays unchanged. */
#define KM3_LIFT_DISCOVERY_ABI 1u
enum Km3LiftDiscoveryPhase {
    KM3_LIFT_DISCOVERY_RUNNING = 1,
    KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION = 2,
    KM3_LIFT_DISCOVERY_COMPLETE = 3,
    KM3_LIFT_DISCOVERY_CANCELLED = 4,
    KM3_LIFT_DISCOVERY_ERROR = 5
};
enum Km3LiftDiscoveryNodeState {
    KM3_LIFT_DISCOVERY_UNSCANNED = 0,
    KM3_LIFT_DISCOVERY_PENDING = 1,
    KM3_LIFT_DISCOVERY_PROFILE402 = 2,
    KM3_LIFT_DISCOVERY_OTHER_PROFILE = 3,
    KM3_LIFT_DISCOVERY_SDO_ABORT = 4,
    KM3_LIFT_DISCOVERY_NO_RESPONSE = 5,
    KM3_LIFT_DISCOVERY_QUARANTINED = 6,
    KM3_LIFT_DISCOVERY_INTERRUPTED = 7
};
typedef struct {
    uint32_t size, abi_version;
    Km3LiftConfig transport;   /* node_a/joint_b ignored; no guessed motor IDs */
    uint32_t preferred_node_a; /* 0 -> 1, otherwise 1..127; never probes node 0 */
    uint32_t node_timeout_ms, passive_ms, probe_ms; /* 0 -> 50/500/500 */
    /* mock only: 0=one A1/B1; 1=empty; 2=A1,A7/B1,B4; 3=A1/B silent;
     * 4=A1 abort/B1. No mock scenario is accepted as hardware evidence. */
    uint32_t mock_scenario;
} Km3LiftDiscoveryConfig;
typedef struct {
    uint32_t node_id, state, device_type, abort_code;
    uint8_t raw[8]; /* exact matched 1000:00 response; identity is CANopen only */
} Km3LiftDiscoveryNode;
typedef struct {
    uint32_t joint_id, observed, source, disable_confirmed;
    /* source: 1=valid status observed, 2=nonzero probe MSGID matched.
     * MSGID 0 is observation only, never a disable acknowledgement. */
    uint32_t msgid, status;
    uint8_t raw[12];
} Km3LiftDiscoveryJoint;
typedef struct {
    uint32_t size, abi_version, phase;
    int32_t error;
    uint32_t a_complete, b_complete, resources_closed, active_node_a;
    uint32_t a_candidates, b_candidates, probe_sent, probe_msgid;
    uint64_t elapsed_ms, tx_a, tx_b, rx_a, rx_b;
    Km3LiftDiscoveryNode nodes[127]; /* node_id = array index + 1 */
    Km3LiftDiscoveryJoint joints[6]; /* joint_id = array index + 1 */
} Km3LiftDiscoverySnapshot;
/* create/poll/confirm/cancel/close do no USB IO on the caller thread.
 * Software scan budgets (not manufacturer timing guarantees): <=50ms/node,
 * A scan cutoff min(8s from open, 9s from creation);
 * unopened/unscanned nodes stay unknown. */
void* km3_lift_discovery_create(const Km3LiftDiscoveryConfig* config);
/* Explicit auto-FD opt-in: after both channels open, immediately admits ONE
 * all-joint (1..6) disable FD on B, even if status traffic is already present.
 * Caller must already ensure load support and stationary joints. No phase-2
 * confirmation, enable, motion, EF or retries. Check this symbol's presence;
 * config/snapshot ABI 1 and legacy create/manual-confirm semantics are unchanged.
 * probe_sent/tx_b count attempts, not delivery or mechanical-disable success. */
void* km3_lift_discovery_create_auto_fd(const Km3LiftDiscoveryConfig* config);
int km3_lift_discovery_poll(void* discovery, Km3LiftDiscoverySnapshot* snapshot);
/* Operator must explicitly confirm twice: P65 is supported; this ONE FD frame
 * disables ALL joints 1..6 on channel B, opening their motor coils (§3.3.1.2).
 * confirmations != 2 is rejected BEFORE any TX. No retries or fallback. */
int km3_lift_discovery_confirm_p65(void* discovery, uint32_t confirmations);
/* Cancellation admission is immediate. 2002 means one previously admitted TX
 * is still in flight; poll resources_closed before opening another session.
 * Return 0 guarantees no in-flight TX and no later discovery TX admission. */
int km3_lift_discovery_cancel(void* discovery);
/* Requests cancellation; 2002 while cleanup pending, 0 once resources closed. */
int km3_lift_discovery_close(void* discovery);
/* Joins worker cleanup; invoke off the render thread. Kernel waitpid may block,
 * so keep cleanup pending visible until it actually completes. */
void km3_lift_discovery_destroy(void* discovery);
#ifdef __cplusplus
}
#endif
