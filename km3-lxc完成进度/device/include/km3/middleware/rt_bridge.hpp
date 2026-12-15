#pragma once
// Every RT message crosses a preallocated, single-producer/single-consumer ring.
// Accessors and control producers belong exclusively to the boundary thread.
#include "km3/driver_host.hpp"
#include "km3/rt_control/safety_monitor.hpp"
#include "km3/spsc_ring.hpp"
#include <algorithm>
#include <array>

namespace km3::middleware {
struct RtWork {
    std::uint64_t token;
    std::uint64_t stop_epoch;
    driver::DriverCommand command;
    driver::CommandLimits limits;
    bool require_feedback;
    bool allow_watchdog_recovery;
    std::uint64_t candidate_lease_us;
};
struct RtDecision {
    std::uint64_t token;
    ErrorCode error;
    std::uint64_t stop_epoch;
    std::uint64_t authorized_until_mono_us;
};
struct RtControl {
    enum class Kind : std::uint8_t { Intent, Emergency } kind;
    control::CommandChannel channel;
    bool active;
    std::uint64_t now, stop_epoch;
};
struct RtHealth {
    std::uint64_t stop_epoch, watchdog_epoch, snapshot_count;
    bool watchdog_tripped, emergency;
};
struct RtClearTarget { driver::InstanceId instance; std::uint32_t fields; };
struct RtClearWork {
    std::uint64_t token, stop_epoch, deadline;
    bool commit;
    std::uint16_t count;
    std::array<RtClearTarget, 256> targets;
};
struct RtClearDecision { std::uint64_t token, stop_epoch; bool commit, accepted; };
static_assert(std::is_trivial_v<RtClearWork> && std::is_trivial_v<RtClearDecision>);
static_assert(std::is_trivial_v<RtWork> && std::is_trivial_v<RtDecision> &&
              std::is_trivial_v<RtControl> && std::is_trivial_v<RtHealth>);
class RtBridge {
public:
    static constexpr std::size_t kCapacity = 64;
    explicit RtBridge(control::SafetyThresholds thresholds) noexcept : safety_(thresholds) {}
    bool Enqueue(const RtWork& work) noexcept { return commands_.Push(work); }
    bool PopDecision(RtDecision& decision) noexcept { return decisions_.Pop(decision); }
    bool PushSnapshot(const driver::DriverSnapshot& snapshot) noexcept {
        return snapshots_.Push(snapshot);
    }
    bool ControlIntent(control::CommandChannel channel, bool active, std::uint64_t now) noexcept {
        if (boundary_emergency_)
            return false;
        return controls_.Push({RtControl::Kind::Intent, channel, active, now, 0});
    }
    bool EnqueueClear(const RtClearWork& work) noexcept { return clear_work_.Push(work); }
    bool PopClearDecision(RtClearDecision& result) noexcept { return clear_decisions_.Pop(result); }
    bool ConfirmClear(std::uint64_t epoch) noexcept {
        if (boundary_epoch_ != epoch || boundary_health_.stop_epoch != epoch ||
            boundary_health_.emergency || pending_emergency_) return false;
        boundary_emergency_ = false;
        return true;
    }
    // The caller MUST stop/latch Host first when this is an emergency/overflow.
    // This local latch rejects old decisions immediately, even while RT is paused.
    void LatchEmergency() noexcept {
        // Every new STOP fences a pending clear, including an already latched STOP.
        boundary_emergency_ = true;
        ++boundary_epoch_;
        pending_emergency_ = true;
        FlushControl();
    }
    void FlushControl() noexcept {
        if (pending_emergency_ &&
            controls_.Push({RtControl::Kind::Emergency, control::CommandChannel::Direct, false, 0,
                            boundary_epoch_}))
            pending_emergency_ = false;
    }
    void RefreshHealth() noexcept {
        RtHealth next{};
        while (health_.Pop(next)) {
            boundary_health_ = next;
            boundary_epoch_ = std::max(boundary_epoch_, next.stop_epoch);
        }
        FlushControl();
    }
    std::uint64_t StopEpoch() const noexcept { return boundary_epoch_; }
    std::uint64_t WatchdogEpoch() const noexcept { return boundary_health_.watchdog_epoch; }
    bool WatchdogTripped() const noexcept { return boundary_health_.watchdog_tripped; }
    bool EmergencyLatched() const noexcept {
        return boundary_emergency_ || boundary_health_.emergency;
    }
    std::uint64_t SnapshotCount() const noexcept { return boundary_health_.snapshot_count; }
    std::uint64_t ControlOverflows() const noexcept { return controls_.Dropped(); }
    std::uint64_t SnapshotOverflows() const noexcept { return snapshots_.Dropped(); }
    std::uint64_t HealthOverflows() const noexcept { return health_.Dropped(); }
    std::size_t QueuedCommands() const noexcept { return commands_.Size(); }
    // RT thread only. Bounded POD computation, including safety notifications.
    void Step(std::uint64_t now) noexcept {
        RtControl notification{};
        for (std::size_t n = 0; n < kCapacity && controls_.Pop(notification); ++n) {
            if (notification.kind == RtControl::Kind::Emergency) {
                rt_emergency_ = true;
                rt_epoch_ = std::max(rt_epoch_, notification.stop_epoch);
            } else if (!rt_emergency_ && notification.now <= now &&
                       now - notification.now <= 500000) {
                const bool switched = notification.channel != rt_channel_;
                safety_.SetChannel(notification.channel, notification.now);
                rt_channel_ = notification.channel;
                if (switched || notification.active)
                    rt_lease_deadline_ = notification.now + safety_.WatchdogUs();
                if (notification.active) {
                    safety_.ArmCommandWatchdog(notification.now);
                    active_ = true;
                    watchdog_latched_ = false;
                }
            }
        }
        if (active_ && !watchdog_latched_ && safety_.WatchdogExpired(now)) {
            watchdog_latched_ = true;
            ++rt_epoch_;
            ++rt_watchdog_epoch_;
        }
        driver::DriverSnapshot snapshot{};
        for (std::size_t n = 0; n < 256 && snapshots_.Pop(snapshot); ++n) {
            for (auto& last : last_snapshots_) {
                if (last.instance_id == 0 || last.instance_id == snapshot.instance_id) {
                    last = snapshot;
                    break;
                }
            }
            ++rt_snapshot_count_;
        }
        RtClearWork clear{};
        for (std::size_t n = 0; n < kCapacity && !pending_clear_commit_ &&
             clear_decisions_.Size() < kCapacity &&
             clear_work_.Pop(clear); ++n) {
            bool accepted = rt_emergency_ && clear.stop_epoch == rt_epoch_ &&
                            now < clear.deadline && clear.count > 0 &&
                            clear.count <= last_snapshots_.size();
            for (std::size_t i = 0; accepted && i < clear.count; ++i) {
                bool stopped = false;
                for (const auto& sample : last_snapshots_)
                    if (sample.instance_id == clear.targets[i].instance)
                        stopped = driver::IsStoppedSnapshot(sample, now, clear.targets[i].fields);
                accepted = stopped;
            }
            if (clear.commit) {
                accepted = accepted && prepared_clear_token_ == clear.token &&
                           prepared_clear_epoch_ == rt_epoch_;
                if (accepted) {
                    // Retire every queued old setpoint before releasing RT authority.
                    RtWork discarded{};
                    for (std::size_t i = 0; i < kCapacity && commands_.Pop(discarded); ++i) {}
                    rt_emergency_ = false;
                    active_ = watchdog_latched_ = false;
                    rt_lease_deadline_ = 0;
                }
                prepared_clear_token_ = 0;
            } else if (accepted) {
                prepared_clear_token_ = clear.token;
                prepared_clear_epoch_ = rt_epoch_;
            }
            if (clear.commit && accepted) {
                pending_clear_commit_ = true;
                pending_clear_decision_ = {clear.token, rt_epoch_, true, true};
                pending_clear_deadline_ = clear.deadline;
            } else clear_decisions_.Push({clear.token, rt_epoch_, clear.commit, accepted});
        }
        RtWork work{};
        for (std::size_t n = 0;
             n < kCapacity && decisions_.Size() < kCapacity && commands_.Pop(work); ++n) {
            ErrorCode error = driver::ValidateCommand(work.command, work.limits, now).code();
            if (rt_emergency_ || (watchdog_latched_ && !work.allow_watchdog_recovery) ||
                work.stop_epoch != rt_epoch_)
                error = ErrorCode::ECommandRejected;
            if (error == ErrorCode::Ok && work.require_feedback) {
                bool fresh = false;
                for (const auto& last : last_snapshots_) {
                    if (last.instance_id == work.command.instance_id) {
                        fresh = driver::IsSnapshotFresh(last, now);
                        break;
                    }
                }
                if (!fresh)
                    error = ErrorCode::EDeviceOffline;
            }
            // Approval is a lease, never a timeless permission. Host must
            // reject/expire it at this deadline even if RT expires in the gap
            // between a boundary health read and physical dispatch.
            const auto lease =
                work.candidate_lease_us ? work.candidate_lease_us : safety_.WatchdogUs();
            const auto authorized_until =
                (!active_ || work.allow_watchdog_recovery)
                    ? std::min(work.command.deadline_mono_us, now + lease)
                    : std::min(work.command.deadline_mono_us, rt_lease_deadline_);
            decisions_.Push({work.token, error, rt_epoch_, authorized_until});
        }
        // Cumulative health is retried every cycle, so a full telemetry ring
        // cannot erase a watchdog epoch. Its overflow counter is also exposed.
        const bool health_published = health_.Push(
            {rt_epoch_, rt_watchdog_epoch_, rt_snapshot_count_, watchdog_latched_, rt_emergency_});
        // Publication order is part of the transaction: a boundary that acquires
        // commit must be able to observe its cleared health. Saturation retains
        // one POD decision; it never forces a false abort or opens the Host gate.
        if (pending_clear_commit_ && health_published) {
            pending_clear_decision_.accepted =
                pending_clear_decision_.stop_epoch == rt_epoch_ && !rt_emergency_ &&
                now < pending_clear_deadline_;
            if (clear_decisions_.Push(pending_clear_decision_)) pending_clear_commit_ = false;
        }
    }

private:
    SpscRing<RtClearWork, kCapacity> clear_work_;
    SpscRing<RtClearDecision, kCapacity> clear_decisions_;
    SpscRing<RtWork, kCapacity> commands_;
    SpscRing<RtDecision, kCapacity> decisions_;
    SpscRing<RtControl, kCapacity> controls_;
    SpscRing<RtHealth, kCapacity> health_;
    SpscRing<driver::DriverSnapshot, 256> snapshots_;
    // Boundary-owned state. RT never reads or writes these fields.
    RtHealth boundary_health_{};
    std::uint64_t boundary_epoch_ = 0;
    bool boundary_emergency_ = false, pending_emergency_ = false;
    // RT-owned state. Boundary observes it solely through health_/decisions_.
    std::array<driver::DriverSnapshot, 256> last_snapshots_{};
    control::SafetyMonitor safety_;
    RtClearDecision pending_clear_decision_{};
    bool pending_clear_commit_ = false;
    std::uint64_t pending_clear_deadline_ = 0;
    std::uint64_t prepared_clear_token_ = 0, prepared_clear_epoch_ = 0;
    std::uint64_t rt_epoch_ = 0, rt_watchdog_epoch_ = 0, rt_snapshot_count_ = 0,
                  rt_lease_deadline_ = 0;
    control::CommandChannel rt_channel_ = control::CommandChannel::Direct;
    bool rt_emergency_ = false, active_ = false, watchdog_latched_ = false;
};
}  // namespace km3::middleware
