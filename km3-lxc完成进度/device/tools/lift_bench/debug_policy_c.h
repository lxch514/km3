#pragma once
#include "multi_bench_c.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Independent additive ABI: no frozen Config, Snapshot or multi POD changes.
 * Only explicit manual bench sessions opt in. No runtime setter or persistence. */
#define KM3_LIFT_B_DEBUG_POLICY_ABI 1u
typedef struct {
    uint32_t size, abi_version, b_debug, reserved;
} Km3LiftBDebugPolicy;
typedef struct {
    uint32_t size, abi_version, software_position_limits_enabled, host_torque_limit_enabled;
} Km3LiftBDebugPolicyState;
uint32_t km3_lift_b_debug_policy_abi_version(void);
void* km3_lift_multi_create_with_b_debug_policy(const Km3LiftMultiConfig* config,
                                                uint32_t arrival_timeout_ms, void* discovery,
                                                const Km3LiftMultiInitialOptions* initial,
                                                const Km3LiftBDebugPolicy* policy);
int km3_lift_multi_b_debug_policy(void* session, Km3LiftBDebugPolicyState* state);
#ifdef __cplusplus
}
static_assert(sizeof(Km3LiftBDebugPolicy) == 16, "B debug policy ABI1");
static_assert(sizeof(Km3LiftBDebugPolicyState) == 16, "B debug state ABI1");
#endif
