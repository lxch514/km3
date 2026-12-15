#pragma once
// Private production mailbox. Native objects and IPC never enter these APIs.
#include "km3/lift/host_extensions.hpp"
#include "km3/spsc_ring.hpp"
#include <atomic>

namespace km3::lift {
struct ModuleSignals {
    static constexpr std::uint64_t kSealed = std::uint64_t{1} << 63;
    std::atomic<std::uint64_t> producers{0};
    std::atomic<bool> closing{false}, final_drain_requested{false};
    std::atomic<int> failure{static_cast<int>(ErrorCode::Ok)};
    // Management seals, waits ActiveProducers()==0, THEN requests final drain.
    // A Close/API caller only seals; it must never wait here.
    void Seal() noexcept;
    std::uint64_t ActiveProducers() const noexcept;
};
struct BindingConfiguration {
    driver::InstanceId instance = 0;
    IpcGeneration generation;
    driver::Operation position_operation = driver::Operation::Invalid;
    double minimum = 0, maximum = 0;
    std::uint32_t max_age_ms = 0;
    bool on_position = false, stop_policy_approved = false;
    driver::Operation stop_operation = driver::Operation::StopLift;
};
struct MailCommand {
    driver::DriverCommand command{};
    driver::CommandTicket ticket = 0;
    IpcGeneration generation;
    std::uint64_t boundary_epoch = 0, owner_epoch = 0;
    std::uint8_t record_slot = 0;
};
struct MailStop {
    driver::StopRequest request{};
    driver::CommandTicket ticket = 0;
    std::uint64_t published_sequence = 0;
};
struct AxisHealth {
    driver::Validity validity = driver::Validity::Missing;
    ErrorCode error = ErrorCode::EDeviceOffline;
    bool ready = false, has_manufacturer_error = false;
    std::uint32_t manufacturer_error = 0;
    std::uint64_t invalidation_epoch = 0, recovery_sample_floor = 0;
    std::uint64_t sample_seq = 0, sample_mono_us = 0;
};
struct MailResult { driver::ResultEvent event{}; CommandDetail detail{}; };
struct MailSnapshot { driver::DriverSnapshot snapshot{}; std::uint64_t epoch = 0; };
class MailboxBinding final : public Binding {
public:
    MailboxBinding(BindingConfiguration, std::shared_ptr<ModuleSignals>);
    driver::InstanceId Instance() const noexcept override;
    IpcGeneration Generation() const noexcept override;
    bool Ready() const noexcept override;
    Result<driver::CommandTicket> Submit(const driver::DriverCommand&) override;
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest&) override;
    Status ReadSnapshot(driver::InstanceId, driver::DriverSnapshot&) const override;
    Result<driver::ResultEvent> PollResult() override;
    bool ReadCommandDetail(driver::CommandTicket, CommandDetail&) const noexcept override;

    // Exactly one native owner uses this side. Outputs are private copies.
    bool OwnerTakeCommand(MailCommand&) noexcept;
    bool OwnerTakeStop(MailStop&) noexcept;
    bool OwnerEvent(driver::CommandTicket, driver::Phase, ErrorCode,
                    driver::CompletionBasis, const char* detail = nullptr,
                    bool has_manufacturer_error = false, std::uint32_t manufacturer_error = 0);
    // Invalid health publication advances the recovery barrier. A later healthy
    // publication requires an actual sample above that floor; target-only updates
    // cannot recover it. All consistency and payload atomics are seq_cst.
    void OwnerHealth(const AxisHealth&) noexcept;
    bool OwnerSnapshot(const driver::DriverSnapshot&) noexcept;
    void OwnerRevoke() noexcept;
    std::uint64_t BoundaryEpoch() const noexcept;
    std::uint64_t OwnerEpoch() const noexcept;
    std::uint64_t SafetyEpoch() const noexcept;
    bool Authorized(const MailCommand&, std::uint64_t now) const noexcept;
    const BindingConfiguration& Configuration() const noexcept { return config_; }
    std::uint64_t SnapshotDrops() const noexcept { return snapshots_.Dropped(); }

    // Explicit C++ fixture hooks, never config/environment/production actions.
    struct TestHooks {
        void (*before_command_publish)(void*) = nullptr;
        void (*after_command_publish)(void*) = nullptr;
        void (*during_stop_copy)(void*) = nullptr;
        void* context = nullptr;
    };
    void SetTestHooks(TestHooks hooks) noexcept { hooks_ = hooks; }

private:
    struct ProducerGuard;
    using EventEnvelope = MailResult;
    using SnapshotEnvelope = MailSnapshot;
    struct TicketRecord { driver::CommandTicket ticket = 0; bool occupied = false;
                          CommandDetail detail{}; };
    struct OwnerTicket { driver::CommandTicket ticket = 0; unsigned events = 0;
                         bool terminal = false; };
    bool ReadHealth(AxisHealth&) const noexcept;
    ErrorCode Failure() const noexcept;
    Result<driver::CommandTicket> PublishStop(const driver::StopRequest&);
    driver::CommandTicket NextTicket() noexcept;
    void Fence(ErrorCode) noexcept;
    static bool Terminal(driver::Phase) noexcept;
    driver::DriverSnapshot Missing() const noexcept;
    const BindingConfiguration config_;
    const std::shared_ptr<ModuleSignals> module_;
    SpscRing<MailCommand, 8> ordinary_;
    SpscRing<EventEnvelope, 32> results_;
    mutable SpscRing<SnapshotEnvelope, 4> snapshots_;
    std::array<TicketRecord, 9> tickets_{};  // boundary only, last slot reserved Stop
    std::array<OwnerTicket, 9> owner_tickets_{};
    unsigned ordinary_credits_ = 8;
    std::atomic<bool> axis_inflight_{false};
    std::atomic<bool> stop_pending_{false};
    std::atomic<std::uint64_t> boundary_epoch_{0}, owner_epoch_{0}, safety_epoch_{0};
    MailStop stop_payload_{};
    std::atomic<std::uint64_t> stop_published_{0}, stop_copied_{0};
    std::uint64_t stop_sequence_ = 0;  // boundary only
    std::atomic<int> channel_failure_{static_cast<int>(ErrorCode::Ok)};
    mutable driver::DriverSnapshot cache_{};  // boundary private
    mutable std::uint64_t cache_epoch_ = 0;
    // Owner-only health state. Never read directly by the boundary.
    AxisHealth owner_health_{};
    bool owner_invalid_ = true;
    std::atomic<std::uint64_t> health_sequence_{0}, health_status_{0}, health_raw_{0};
    std::atomic<std::uint64_t> health_epoch_{0}, health_floor_{0}, health_sample_{0},
        health_sample_time_{0};
    TestHooks hooks_{};  // installed before either thread starts
};
}  // namespace km3::lift
