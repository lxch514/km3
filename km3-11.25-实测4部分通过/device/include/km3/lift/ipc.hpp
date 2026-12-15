#pragma once
#include "km3/hal/can_device.hpp"
#include "km3/lift/host_extensions.hpp"
#include "km3/hal/lys_can_device.hpp"
#include <array>
#include <atomic>
#include <memory>
#include <string>
namespace km3::lift {
// Two logical sockets, one helper and one physical SDK owner. Driver SDO waits
// never hold a parent transport mutex. A wedged SDK call invalidates BOTH axes;
// killing the helper is not evidence that either motor stopped or disabled.
// Advisory atomic cache: no IPC, SDK, file IO, or frame emission. While the
// helper is running fields can advance independently; only a final summary
// proves a completely drained trace. Counters describe the shared module.
struct IsolatedTraceHealth {
    std::uint64_t offered = 0, enqueued = 0, written = 0, dropped = 0,
                  queue_overflows = 0, io_failures = 0;
};
struct SharedIsolatedChannels {
    std::array<std::unique_ptr<ICanDevice>, 2> channels;
    std::shared_ptr<std::atomic<int>> failure;
};
SharedIsolatedChannels MakeSharedIsolatedCan(std::array<LysConfig, 2> configs,
                                             std::string executable, std::string fake_mode = {},
                                             std::array<std::string, 2> raw_log_paths = {});
Result<LysSdkTiming> ReadIsolatedSdkTiming(ICanDevice& channel);
Result<IsolatedTraceHealth> ReadIsolatedTraceHealth(const ICanDevice& channel) noexcept;
}

namespace km3::lift {
// Only explicit C++ fixture injection; never populated from JSON/environment.
struct IpcTestLaunch {
    std::string executable;
    std::string scenario;
    std::string evidence_path;
    std::atomic<unsigned>* owner_barrier = nullptr;  // explicit parent-only fixture barrier
    std::atomic<unsigned>* publication_barrier = nullptr;  // before manager admission publication
};
class ModuleIpc final {
public:
    ModuleIpc(std::array<LysConfig, 2>, IpcGeneration, const IpcTestLaunch* = nullptr);
    ~ModuleIpc();
    ModuleIpc(const ModuleIpc&) = delete;
    ModuleIpc& operator=(const ModuleIpc&) = delete;
    // Management side only, including destruction after all owner calls stop.
    Status OpenOnManager();
    Status CloseOnManager();
    void CheckOnManager() noexcept;
    // A single owner per slot; manager teardown first fences and waits for the
    // in-flight owner guard. Owner never closes/reaps/logs or waits on a mutex.
    Status SendOnOwner(unsigned slot, const CanFrame&) noexcept;
    Result<CanFrame> ReceiveOnOwner(unsigned slot);
    void Fence(ErrorCode) noexcept;
    // Permanent for this module generation. Calls newly starting after return
    // cannot be admitted, even if an in-flight manager Open publishes afterward.
    void Withdraw() noexcept;
    ErrorCode Failure() const noexcept;
    IsolatedTraceHealth TraceHealth(unsigned slot) const noexcept;
    const IpcGeneration& Generation() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace km3::lift
