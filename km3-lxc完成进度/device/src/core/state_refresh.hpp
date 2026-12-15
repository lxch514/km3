#pragma once

// Core's non-RT owner only. This policy does not modify the external status
// interval, RT PUB interval, target timestamps, or any command deadline.
#include "km3/config.hpp"
#include "km3.pb.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

namespace km3::core::detail {

inline constexpr std::uint64_t kCoreTickUs = 10000;
inline constexpr char kRefreshPrefix[] = "core-state-refresh-";

inline std::uint64_t RefreshIntervalUs(const DeviceConfig& cfg) {
    const auto fallback = std::uint64_t{cfg.status_interval_ms} * 1000U;
    auto interval = fallback;
    // Use the validated configuration even before the first Missing/cold report.
    // A tiny legal target age cannot override the existing 10ms Tick resolution;
    // its feedback may remain stale, and serialization must still say so.
    for (const auto& instance : cfg.instances) {
        if (!instance.max_age_ms) return fallback;
        interval = std::min(interval, std::uint64_t{instance.max_age_ms} * 1000U / 4U);
    }
    return std::min(fallback, std::max(kCoreTickUs, interval));
}

class StateRefresh {
public:
    explicit StateRefresh(const DeviceConfig& cfg)
        : interval_(RefreshIntervalUs(cfg)),
          fallback_(std::uint64_t{cfg.status_interval_ms} * 1000U) {}

    bool Due(std::uint64_t now) {
        // A lost request has no persistence job. Retire its token and back off;
        // a late reply no longer owns a refresh token. Its safety State must
        // still use the transport owner's original bounded consumption path.
        if (phase_ == Phase::Reply && now >= deadline_) {
            token_.clear();
            phase_ = Phase::Idle;
            next_ = acknowledgment_pending_ ? now : After(now, fallback_);
        }
        // Once received, the token stays owned THROUGH completion. In particular
        // a blocked worker must not cause one new refresh job every timeout.
        return phase_ == Phase::Idle && now >= next_;
    }

    bool Begin(std::string token, std::uint64_t now) {
        if (token.empty() || !Due(now)) return false;
        token_ = std::move(token);
        // This request carries the owner's current durable safety ACK. Consume
        // its one-shot priority only when a request actually begins.
        acknowledgment_pending_ = false;
        phase_ = Phase::Reply;
        deadline_ = After(now, fallback_);
        return true;
    }

    bool Receive(const std::string& token, std::uint64_t now) {
        (void)Due(now);
        if (phase_ != Phase::Reply || token != token_) return false;
        phase_ = Phase::Completion;
        return true;
    }

    void SendFailed(const std::string& token, std::uint64_t now) {
        if (phase_ != Phase::Reply || token != token_) return;
        Retire(now, fallback_);
    }

    void Complete(const std::string& token, std::uint64_t now, bool accepted) {
        if (phase_ != Phase::Completion || token != token_) return;
        // A late or failed completion must recover at the original query period,
        // not turn a slow disk into an adaptive-rate job producer.
        const bool timely = accepted && now < deadline_;
        Retire(now, timely ? interval_ : fallback_);
    }

    void SafetyAcknowledgmentAdvanced() {
        // Preserve the existing prompt durable-safety acknowledgment query. This
        // cannot retire an active refresh or enqueue a second persistence job.
        acknowledgment_pending_ = true;
        if (phase_ == Phase::Idle) next_ = 0;
    }

    static bool IsRefresh(const std::string& token) {
        return token.compare(0, sizeof(kRefreshPrefix) - 1, kRefreshPrefix) == 0;
    }

private:
    enum class Phase { Idle, Reply, Completion };
    static std::uint64_t After(std::uint64_t now, std::uint64_t duration) {
        const auto maximum = std::numeric_limits<std::uint64_t>::max();
        return duration > maximum - now ? maximum : now + duration;
    }
    void Retire(std::uint64_t now, std::uint64_t duration) {
        token_.clear();
        phase_ = Phase::Idle;
        next_ = acknowledgment_pending_ ? now : After(now, duration);
    }
    std::uint64_t interval_, fallback_, next_ = 0, deadline_ = 0;
    Phase phase_ = Phase::Idle;
    bool acknowledgment_pending_ = false;
    std::string token_;
};

inline void ExpirePublishedTargets(protocol::StatusReport& report, std::uint64_t now) {
    for (auto& target : *report.mutable_targets()) {
        // Never upgrade or reinterpret Missing/Fault, and never manufacture a
        // feedback target for a capability-only / ACK-only device.
        if (target.validity() != protocol::VALIDITY_VALID &&
            target.validity() != protocol::VALIDITY_STALE) continue;
        const auto sample = target.sample_mono_us();
        const auto received = target.received_mono_us();
        const auto age = std::uint64_t{target.max_age_ms()} * 1000U;
        const bool fresh = age && sample && received >= sample && received <= now &&
                           now - sample <= age && now - received <= age;
        if (target.validity() == protocol::VALIDITY_VALID && fresh) continue;
        target.set_validity(protocol::VALIDITY_STALE);
        for (auto& capability : *report.mutable_capabilities()->mutable_targets()) {
            // Preserve an existing latch/fault/stale reason and its priority.
            if (capability.target_id() == target.target_id() && capability.available()) {
                capability.set_available(false);
                capability.set_reason("target_state_stale");
            }
        }
    }
}

}  // namespace km3::core::detail
