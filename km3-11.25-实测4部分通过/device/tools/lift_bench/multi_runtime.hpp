#pragma once
#include "debug_policy_c.h"
#include "b_motion_mode_c.h"
#include "isolated_can.hpp"
#include "multi_bench_c.h"
#include <functional>
namespace km3::lift_bench {
// Offline dependency injection only. No socket, SDK or helper is constructed.
// Ownership transfers to the runtime; returned handle uses the public C ABI.
struct MultiRuntimeTestHooks {
    std::function<void(unsigned)> before_owner_open;
    // Owner-boundary barrier only; never used by the public production factory.
    std::function<void(unsigned)> before_stop_clear;
    std::function<void(unsigned, unsigned)> before_member_stop;
    std::function<void(const CanFrame&)> before_b_admission;
    std::function<void()> before_b_motion_mode;
    std::function<void(unsigned, unsigned, unsigned)> after_action_publication;
    // Offline owner barrier before Current()/Perform(), for cancellation proofs.
    std::function<void(unsigned, unsigned, unsigned)> before_member_action;
    // Offline barrier after the cache snapshot, before lock-free data logging.
    std::function<void(unsigned, unsigned, std::uint64_t)> before_data_logging;
};
void* CreateMultiRuntimeForTest(const Km3LiftMultiConfig& config, SharedIsolatedChannels channels,
                                std::shared_ptr<MultiRuntimeTestHooks> hooks = {},
                                uint32_t arrival_timeout_ms = 30000);
void* CreateMultiRuntimeForTestWithInitial(const Km3LiftMultiConfig& config,
                                           SharedIsolatedChannels channels,
                                           std::shared_ptr<MultiRuntimeTestHooks> hooks,
                                           uint32_t arrival_timeout_ms,
                                           const Km3LiftMultiInitialOptions* initial,
                                           bool b_debug = false);
// For an intentionally unreleasable offline fault fixture only. Never accepts a
// production factory handle; no physical-state/resource-success claim is made.
bool DestroyMultiRuntimeForTest(void* handle);
}  // namespace km3::lift_bench
