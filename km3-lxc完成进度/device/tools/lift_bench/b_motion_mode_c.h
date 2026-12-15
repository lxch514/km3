#pragma once
#include "multi_bench_c.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Additive debug-only session ABI. No persistence, no frozen POD changes.
 * Set queues one atomic owner operation; poll every requested member until its
 * completion advances. Failure/Unknown is terminal and never auto-retried.
 * mode: 0 native final position, 1 earliest fixed-period host stepping.
 * Speed and per-frame step are joint degrees, NOT the legacy review.speed slot.
 * Reference time is not physical arrival time. Vcmd remains zero in both modes. */
#define KM3_LIFT_B_MOTION_MODE_ABI 1u
typedef struct {
    uint32_t id, mode;
    double speed_deg_s, max_step_deg;
} Km3LiftBMotionModeMember;
typedef struct {
    uint32_t size, abi_version, count, reserved;
    Km3LiftBMotionModeMember members[6];
} Km3LiftBMotionModeRequest;
typedef struct {
    uint32_t size, abi_version, mode, pending;
    int32_t result;
    uint32_t reserved;
    uint64_t generation, completion;
    double speed_deg_s, max_step_deg, reference_deg, final_goal_deg;
    uint32_t reference_sent, reference_complete, arrival_observed, reserved2;
    uint64_t arrival_deadline_us;
    /* First final-reference admission for the current target, not an ACK.
     * Zero when invalidated; repeated final HOLD never refreshes this time. */
    uint64_t final_reference_tx_us;
} Km3LiftBMotionModeState;
uint32_t km3_lift_b_motion_mode_abi_version(void);
int km3_lift_multi_set_b_motion_mode(void*, const Km3LiftBMotionModeRequest*);
int km3_lift_multi_b_motion_mode(void*, uint32_t id, Km3LiftBMotionModeState*);
#ifdef __cplusplus
}
static_assert(sizeof(Km3LiftBMotionModeMember) == 24, "B motion member ABI1");
static_assert(sizeof(Km3LiftBMotionModeRequest) == 160, "B motion request ABI1");
static_assert(sizeof(Km3LiftBMotionModeState) == 104, "B motion state ABI1");
#endif
