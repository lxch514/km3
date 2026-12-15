#pragma once
/* Independent multi-motor ABI. Existing lift_bench_c.h POD layouts are unchanged.
 * ABI declarations alone are not evidence of runtime or hardware acceptance;
 * validation results are recorded separately. All handles have one mutating caller;
 * read-only cache queries may run concurrently while the handle remains alive. */
#include "lift_bench_c.h"
#include "p65_tuning_c.h"
#ifdef __cplusplus
extern "C" {
#endif

#define KM3_LIFT_MULTI_ABI 1u
#define KM3_LIFT_MULTI_MAX_A 8u
#define KM3_LIFT_MULTI_MAX_B 6u
enum Km3LiftMultiModel { KM3_LIFT_MULTI_PMMP = 0, KM3_LIFT_MULTI_P65 = 1 };
typedef struct {
    uint32_t id, reserved;
    double scale, minimum, maximum;
} Km3LiftMultiMemberConfig;
typedef struct {
    uint32_t size, abi_version, a_count, b_count;
    /* Every powered joint must be in b[]. Bits 0..5 correspond to IDs1..6.
     * Never derives missing IDs from count or quietly adopts an enabled motor. */
    uint32_t powered_b_mask, reserved;
    Km3LiftConfig transport;
    Km3LiftMultiMemberConfig a[KM3_LIFT_MULTI_MAX_A];
    Km3LiftMultiMemberConfig b[KM3_LIFT_MULTI_MAX_B];
} Km3LiftMultiConfig;
typedef struct {
    uint32_t id, relative;
    /* Legacy multi_review: PMMP value mm/speed motor rpm; P65 value deg, speed ignored.
     * Explicit multi_review_linear_mm_s: PMMP only, value mm/speed mm/s. */
    double value, speed;
} Km3LiftMultiTarget;
typedef struct {
    uint32_t size, abi_version, model, count;
    uint64_t ticket;
    Km3LiftMultiTarget targets[KM3_LIFT_MULTI_MAX_A];
} Km3LiftMultiReviewRequest;
typedef struct {
    uint32_t size, abi_version, model, id;
    /* start_observed/first_start_tx_us record host HAL attempt/admission only,
     * never physical motion, drive receipt or mechanical synchrony.
     * transport_uncertain is true only for native PMMP transport quarantine or
     * shared-helper failure; an ordinary alarm/stale sample is insufficient. */
    uint32_t phase, admitted, start_observed, transport_uncertain;
    uint64_t first_start_tx_us;
    Km3LiftSnapshot state;
    Km3LiftDiagnostics diagnostics;
    Km3LiftMotionState motion;
    Km3LiftZeroOperation zero_operation;
} Km3LiftMultiMemberSnapshot;
typedef struct {
    uint32_t size, abi_version, model, member_count;
    uint32_t review_ready, selected_count, execute_active, resources_closed;
    int32_t error;
    uint32_t working_set_invalid, reserved[2];
    uint64_t review_ticket, completed_ticket, first_start_tx_us, last_start_tx_us;
    /* Host HAL admission timestamps, NOT motor arrival or mechanical synchrony. */
    uint64_t start_send_skew_us, max_feedback_age_us;
} Km3LiftMultiGroupSnapshot;
typedef struct {
    uint32_t size, abi_version, model, id;
    double scale, minimum, maximum;
    uint32_t motion_timed_out;
    int32_t motion_stop_error;
} Km3LiftMultiEffectiveConfig;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftMultiMemberConfig) == 32, "multi member config ABI1");
static_assert(sizeof(Km3LiftMultiConfig) == 2176, "multi config ABI1");
static_assert(sizeof(Km3LiftMultiTarget) == 24, "multi target ABI1");
static_assert(sizeof(Km3LiftMultiReviewRequest) == 216, "multi review ABI1");
static_assert(sizeof(Km3LiftMultiMemberSnapshot) == 568, "multi member snapshot ABI1");
static_assert(sizeof(Km3LiftMultiGroupSnapshot) == 96, "multi group snapshot ABI1");
static_assert(sizeof(Km3LiftMultiEffectiveConfig) == 48, "multi effective config ABI1");
#endif

/* Additive retained execution evidence. ABI1 snapshots above stay unchanged.
 * phase: 0 queued, 1 admitted, 2 independently arrived, 3 not started, 4 unknown/failed.
 * An arrived member retains phase2/result0 after a peer fails; group_error and
 * trigger_id report that peer failure. stop_attempted is a host attempt only. */
#define KM3_LIFT_MULTI_EXECUTION_ABI 1u
enum Km3LiftMultiExecutionCause {
    KM3_LIFT_EXEC_NONE = 0,
    KM3_LIFT_EXEC_STALE = 1,
    KM3_LIFT_EXEC_ARRIVAL_TIMEOUT = 2,
    KM3_LIFT_EXEC_ACTIVE_ALARM = 3,
    KM3_LIFT_EXEC_DEVICE_FAULT = 4,
    KM3_LIFT_EXEC_TRANSPORT = 5,
    KM3_LIFT_EXEC_CANCELLED = 6,
    KM3_LIFT_EXEC_START_FAILED = 7
};
typedef struct {
    uint32_t size, abi_version, model, id;
    uint64_t ticket;
    uint32_t phase;
    int32_t result, group_error;
    uint32_t cause, trigger_id, stop_attempted;
    int32_t stop_result;
    uint32_t reserved;
    uint64_t completed_us;
} Km3LiftMultiMemberExecution;
#define KM3_LIFT_MULTI_CLOSE_STATUS_ABI 1u
enum Km3LiftMultiCloseGuard {
    KM3_LIFT_CLOSE_NONE = 0,
    KM3_LIFT_CLOSE_QUEUED_WORK = 1,
    KM3_LIFT_CLOSE_HOST_WORK = 2,
    KM3_LIFT_CLOSE_ENABLED_B = 3,
    KM3_LIFT_CLOSE_STALE = 4,
    KM3_LIFT_CLOSE_MOVING = 5,
    KM3_LIFT_CLOSE_RELEASE_INELIGIBLE = 6,
    KM3_LIFT_CLOSE_CLEANUP = 7
};
typedef struct {
    uint32_t size, abi_version, closing, cleanup_active, resources_closed, release_unknown;
    int32_t result;
    uint32_t guard, model, id;
} Km3LiftMultiCloseStatus;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftMultiMemberExecution) == 64, "multi execution ABI1");
static_assert(sizeof(Km3LiftMultiCloseStatus) == 40, "multi close status ABI1");
#endif
int km3_lift_multi_member_execution(void*, uint32_t model, uint32_t id,
                                    Km3LiftMultiMemberExecution*);
/* Pure cache/state inspection. Does not initiate STOP, Close, release or IO. */
int km3_lift_multi_close_status(void*, Km3LiftMultiCloseStatus*);

/* Host initial configuration, installed before owner threads start. Missing
 * members use existing defaults. A rows contain positive physical profile a/d;
 * B rows contain positive bounded gains/torque. Unrelated fields must be zero.
 * No drive write, FD, enable, reset or target is added by these factories. */
#define KM3_LIFT_MULTI_INITIAL_ABI 1u
typedef struct {
    uint32_t model, id;
    double acceleration_mm_s2, deceleration_mm_s2, kp, kd, torque_limit_nm;
} Km3LiftMultiInitialMember;
typedef struct {
    uint32_t size, abi_version, count, reserved;
    Km3LiftMultiInitialMember members[KM3_LIFT_MULTI_MAX_A + KM3_LIFT_MULTI_MAX_B];
} Km3LiftMultiInitialOptions;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftMultiInitialMember) == 48, "multi initial member ABI1");
static_assert(sizeof(Km3LiftMultiInitialOptions) == 688, "multi initial options ABI1");
#endif
void* km3_lift_multi_create_native_position_with_initial(const Km3LiftMultiConfig*, uint32_t,
                                                         const Km3LiftMultiInitialOptions*);
void* km3_lift_multi_create_from_discovery_native_position_with_initial(
    const Km3LiftMultiConfig*, uint32_t, void*, const Km3LiftMultiInitialOptions*);

uint32_t km3_lift_multi_abi_version(void);
void* km3_lift_multi_create(const Km3LiftMultiConfig* config);
/* Same native P65 contract/timeout as the single factory; POD defined in the
 * included lift_bench_c.h. Query copies owner-published native cache only. */
void* km3_lift_multi_create_native_position(const Km3LiftMultiConfig*, uint32_t arrival_timeout_ms);
int km3_lift_multi_native_position(void*, uint32_t model, uint32_t id, Km3LiftNativePositionState*);
/* Single member actions retain original confirmation rules. Mechanical zero is
 * deliberately per-member. STOP is asynchronous priority admission, not a
 * physical standstill acknowledgement. Group review/execute use calls below. */
int km3_lift_multi_request(void* session, uint32_t model, uint32_t id, uint32_t action,
                           double value, double speed, uint32_t confirmations);
/* Queued host-only range change. A requires fresh stationary samples; B requires
 * fresh stationary observation. Never writes drive 607D or enables an axis.
 * action_result action16 attributes its terminal result. */
int km3_lift_multi_set_range(void* session, uint32_t model, uint32_t id, double minimum,
                             double maximum);
int km3_lift_multi_effective_config(void* session, uint32_t model, uint32_t id,
                                    Km3LiftMultiEffectiveConfig* config);
/* PMMP-only additive profile/node-ID APIs; same rules and PODs as single bench.
 * Node-ID rejects every new_id already in this session's A working set. This
 * does not establish absence on the physical bus: operator confirmation required.
 * Profile action18 and ID action19 have retained action_result slots. */
int km3_lift_multi_set_profile(void*, uint32_t model, uint32_t id, const Km3LiftProfileConfig*);
int km3_lift_multi_profile(void*, uint32_t model, uint32_t id, Km3LiftProfileState*);
int km3_lift_multi_profile_review(void*, uint32_t model, uint32_t id, Km3LiftProfileReview*);
int km3_lift_multi_configure_node_id(void*, uint32_t model, uint32_t id,
                                     const Km3LiftNodeIdRequest*);
int km3_lift_multi_node_id_operation(void*, uint32_t model, uint32_t id, Km3LiftNodeIdOperation*);
int km3_lift_multi_trajectory_limit(void*, uint32_t model, uint32_t id,
                                    Km3LiftTrajectoryLimitState*);
/* Retained per-action terminal result, completion==0 means none. Capture baseline
 * before request; only a strictly newer completion attributes this operation.
 * Action15 admission is never EF confirmation: inspect zero_operation ABI112. */
int km3_lift_multi_action_result(void* session, uint32_t model, uint32_t id, uint32_t action,
                                 uint64_t* completion, int32_t* result);
/* Caller supplies a nonzero session-unique ticket. Queues ONE group review;
 * review_ready is published only after every member review succeeds unchanged.
 * Execute consumes exactly that ready ticket once and atomically queues all
 * selected members or none. Wire sends are sequential for A, shared-frame for B;
 * partial transmission can occur and remains per-member Failed/Unknown. */
int km3_lift_multi_review(void* session, const Km3LiftMultiReviewRequest* request);
/* Explicit PMMP-only mm/s group review, using the SAME ABI1 request layout.
 * Requires model=PMMP and linear_speed_abi_version()==1; every target speed is
 * finite positive mm/s. P65, invalid versions/sizes/targets are rejected before
 * admission. Native live calibration resolves wire units; no rpm conversion.
 * Existing multi_review and its PMMP rpm contract are unchanged. */
int km3_lift_multi_review_linear_mm_s(void* session, const Km3LiftMultiReviewRequest* request);
int km3_lift_multi_execute(void* session, uint32_t model, uint64_t ticket);
/* Pure software review invalidation. Revokes unconsumed review authority; does
 * not cancel a consumed group execute, stop a trajectory or send any frame. */
int km3_lift_multi_invalidate(void* session, uint32_t model);
int km3_lift_multi_stop_all(void* session);
/* Explicit ALL-powered-P65 load-support acquisition. Exactly one aggregate FD
 * covers every configured powered joint, even when no initial feedback exists.
 * Requires two operator confirmations; never called automatically on creation,
 * single-member enable/zero, failure or retry. Fresh newly received disabled
 * observations from ALL members finish this ticket; MSGID0 does not causally
 * confirm FD. Missing observations leave Unknown and never authorize FC/EF.
 * Uses group snapshot ticket/active completion and member action_result action17. */
int km3_lift_multi_acquire_p65_disabled(void* session, uint64_t ticket, uint32_t confirmations);
int km3_lift_multi_member_snapshot(void* session, uint32_t model, uint32_t id,
                                   Km3LiftMultiMemberSnapshot* snapshot);
int km3_lift_multi_fault_status(void* session, uint32_t model, uint32_t id,
                                Km3LiftFaultStatus* status);
int km3_lift_multi_group_snapshot(void* session, uint32_t model,
                                  Km3LiftMultiGroupSnapshot* snapshot);
/* Normal Close is asynchronous: after its existing state guards pass it latches
 * cleanup, returns 2002 while owner HAL Close/log cleanup is running, and joins
 * only finished workers. Cache queries remain available; mutators are fenced.
 * Enabled P65 HOLD is never silently released by normal Close.
 * release_unknown requires closing + two confirmations and no queued/host work.
 * Healthy A must be disabled/stationary; only transport_uncertain (native PMMP
 * quarantine or SharedFailure) permits retained enabled/moving A communication
 * release. B requires actual FD admission, OR this entire B channel has made
 * ZERO HAL Send attempts in this session and has no producer/capture/host work.
 * A failed HAL Send counts as an attempt regardless of successful Stats; an
 * Unknown FC barrier is not actual FD. The zero-attempt case releases pure
 * observation only and never asserts that an external motor stopped.
 * An exceptional owner whose one HAL Close attempt has returned and whose
 * worker has finished with no queued/host work may also be explicitly released
 * as Unknown. Close errors and last enabled/moving/FD evidence remain intact;
 * no additional Close or frame is attempted. Every healthy other owner must
 * still meet its original guards. Pending or blocked cleanup is not eligible.
 * Unknown release is asynchronous: returns 2002 during HAL/log cleanup; poll
 * release_unknown or Close until resources_closed. No caller waits on HAL Close.
 * All Unknown releases retain last physical observations/Unknown and only join
 * communication resources. No implicit FD/retry/reset or physical-stop claim.
 * Destroy requires resources_closed and all concurrent readers to have ended.
 */
int km3_lift_multi_close(void* session);
int km3_lift_multi_release_unknown(void* session, uint32_t confirmations);
void km3_lift_multi_destroy(void* session);
#ifdef __cplusplus
}
#endif
