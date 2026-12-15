#pragma once
#include "km3/config.hpp"
#include "km3/core/command_processor.hpp"
#include <atomic>
namespace km3::core {
// Non-RT event loop; this function owns all TCP/WSS/ZeroMQ handles on its calling thread.
int RunCore(const DeviceConfig& config, std::atomic<bool>& running);
struct RuntimeHooks {
    StateStore* replay_store = nullptr;
    Result<DeviceKey> (*load_fixture_device_key)(const std::string&) = nullptr;
    void (*before_safety_persist)(void*) = nullptr;
    void* context = nullptr;
};
// Construction-only dependency injection. No production CLI/config/network route calls this
// with user-supplied keys; only the test-only km3-core-fixture main injects offline fixtures.
int RunCoreWithTrustedKeys(const DeviceConfig& config, std::atomic<bool>& running,
                           TrustedKeys keys, RuntimeHooks hooks = {});
}  // namespace km3::core
