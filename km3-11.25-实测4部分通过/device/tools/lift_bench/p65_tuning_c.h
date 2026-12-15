#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Additive interface: existing Config/Snapshot/multi ABI layouts are unchanged. */
#define KM3_LIFT_P65_TUNING_ABI 1u
typedef struct {
    uint32_t size, abi_version;
    double kp, kd, torque_limit_nm;
} Km3LiftP65Tuning;
typedef struct {
    uint32_t size, abi_version;
    /* Current owner configuration; a queued proposal does not replace these. */
    double kp, kd, torque_limit_nm;
    /* Gains after the protocol's uint16 encode/decode, used for prediction. */
    double effective_kp, effective_kd;
    uint64_t completion;
    int32_t result;
    uint32_t pending;
} Km3LiftP65TuningState;
#ifdef __cplusplus
static_assert(sizeof(Km3LiftP65Tuning) == 32, "P65 tuning ABI1");
static_assert(sizeof(Km3LiftP65TuningState) == 64, "P65 tuning state ABI1");
#endif
/* Owner-queued host configuration only; terminal result uses action20. Never
 * sends a target, enables, resets or reopens. Retained healthy own-FD disabled
 * Idle permits host edits without renewing freshness; future Enable still needs
 * fresh feedback. Healthy stationary HOLD is allowed;
 * an already admitted normal HOLD retains its original wire bytes. Later normal
 * control uses the new gains after all usual admission guards. The torque limit
 * is a host prediction/feedback guard, not a hardware torque-limit register. */
int km3_lift_multi_set_p65_tuning(void*, uint32_t model, uint32_t id, const Km3LiftP65Tuning*);
int km3_lift_multi_p65_tuning(void*, uint32_t model, uint32_t id, Km3LiftP65TuningState*);
#ifdef __cplusplus
}
#endif
