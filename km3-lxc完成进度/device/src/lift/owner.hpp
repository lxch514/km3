#pragma once
// Private production owner. All native/transport calls are serialized by one
// SCHED_OTHER thread per physical channel. No public driver boundary waits here.
#include "binding.hpp"
#include "km3/lift/ipc.hpp"
#include "km3/lift/runtime_config.hpp"
#include <thread>

namespace km3::lift {
struct OwnerAxis {
    InstanceRuntimeConfig configuration;
    MailboxBinding* binding = nullptr;  // runtime retains through final drain/join
};
// Parent-only seam. Production forwards to ModuleIpc; fixtures inject C++ RX/TX,
// never SDK/env/config switches. Arguments are paired IPC slots, not channels.
class OwnerTransport {
public:
    virtual ~OwnerTransport() = default;
    virtual Status Send(unsigned slot, const CanFrame&) noexcept = 0;
    virtual Result<CanFrame> Receive(unsigned slot) = 0;
    virtual ErrorCode Failure() const noexcept = 0;
    virtual IsolatedTraceHealth Trace(unsigned slot) const noexcept = 0;
};
class IpcOwnerTransport final : public OwnerTransport {
public:
    explicit IpcOwnerTransport(ModuleIpc& ipc) : ipc_(ipc) {}
    Status Send(unsigned s, const CanFrame& f) noexcept override { return ipc_.SendOnOwner(s, f); }
    Result<CanFrame> Receive(unsigned s) override { return ipc_.ReceiveOnOwner(s); }
    ErrorCode Failure() const noexcept override { return ipc_.Failure(); }
    IsolatedTraceHealth Trace(unsigned s) const noexcept override { return ipc_.TraceHealth(s); }
private:
    ModuleIpc& ipc_;
};
BindingConfiguration MakeBindingConfiguration(const InstanceRuntimeConfig&, IpcGeneration);
class ChannelOwner final {
public:
    ChannelOwner(unsigned physical_channel, ChannelRuntimeConfig, std::vector<OwnerAxis>,
                 ModuleSignals&, OwnerTransport&);
    ~ChannelOwner();  // management only, joins; native destructors emit no actions
    ChannelOwner(const ChannelOwner&) = delete;
    ChannelOwner& operator=(const ChannelOwner&) = delete;
    void StartOnManagement();
    void JoinOnManagement();
    bool Ready() const noexcept;
    IsolatedTraceHealth TraceHealth() const noexcept;
    // Owner-thread-only explicit fixture seam: same native objects, real clock,
    // real production Step. Never call concurrently with StartOnManagement.
    void StepForTesting();
    struct TestHooks {
        void (*before_common_admission)(void*) = nullptr;
        void (*before_physical_admission)(void*) = nullptr;
        void* context = nullptr;
    };
    void SetTestHooks(TestHooks) noexcept;
    std::uint64_t PhysicalActionAttemptsForTesting() const noexcept;
    std::uint64_t PhysicalReadAttemptsForTesting() const noexcept;
    bool TombstonedForTesting() const noexcept;
    pmp4010::LinearStopAdvice NativeStopAdviceForTesting() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::thread thread_;
};
}  // namespace km3::lift
