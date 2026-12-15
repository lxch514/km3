#pragma once
#include "lift_bench_c.h"
#include "multi_bench_c.h"

/* Additive ABI: discovery retains the live physical owner. resources_closed
 * remains false while retained; ready is independent of resource closure.
 * Transfer consumes readiness exactly once. No SDK reopen, retry, or motor TX.
 * Raw SDK trace remains in the discovery directory until final owner close. */
#define KM3_LIFT_TRANSPORT_HANDOFF_ABI 1u
#ifdef __cplusplus
extern "C" {
#endif
uint32_t km3_lift_transport_handoff_abi_version(void);
void* km3_lift_discovery_create_handoff(const Km3LiftDiscoveryConfig*);
int km3_lift_discovery_handoff_ready(void* discovery);
int km3_lift_discovery_restart(void* discovery);
void* km3_lift_multi_create_from_discovery_native_position(const Km3LiftMultiConfig*,
                                                           uint32_t timeout_ms, void* discovery);
void* km3_lift_bench_create_from_discovery_native_position(const Km3LiftConfig*,
                                                           uint32_t timeout_ms, void* discovery);
#ifdef __cplusplus
}
#endif
