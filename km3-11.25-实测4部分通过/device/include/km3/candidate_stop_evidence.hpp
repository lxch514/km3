#pragma once

// HARDWAREOWNERDECISION: offline candidate only. No production owner, RT clear,
// EmergencyClearReady, configuration approval switch, or DriverSnapshot conversion.
#include "km3/driver_api.hpp"

namespace km3::driver {

enum class CandidateStopKind : std::uint8_t {
    Unsupported = 0, LiftHold = 1, RelaySafeOutputs = 2,
};
enum class CandidateStopSource : std::uint8_t {
    Unknown = 0, IndependentFeedback = 1, WriteAck = 2, CommandTarget = 3,
};
enum class CandidateStopField : std::uint32_t {
    Velocity = 1U << 0U, Position = 1U << 1U, MotionInactive = 1U << 2U,
    BrakeEngaged = 1U << 3U, RelayOutputs = 1U << 4U,
};
constexpr std::uint32_t CandidateStopFieldMask(CandidateStopField field) noexcept {
    return static_cast<std::uint32_t>(field);
}
inline constexpr std::uint32_t kAllCandidateStopFields = (1U << 5U) - 1U;

// Value-initialize every record. Defaults are deliberately unsupported/unapproved.
// No serialization, packed layout, or v2 binary compatibility is implied.
struct CandidateStopPolicy {
    CandidateStopKind kind = CandidateStopKind::Unsupported;
    bool approved = false;
    std::uint32_t policy_revision = 0;
    std::uint64_t dwell_us = 0;
    float max_abs_velocity = 0;
    float position_tolerance = 0;
    bool require_brake = false;
    std::uint64_t relay_declared_mask[4]{};  // approved wiring; channel 0 forbidden
    std::uint64_t relay_required_mask[4]{};  // nonempty subset of declared
};
struct CandidateStopBinding {
    BootId expected_boot_id{};  // caller's trusted identity, never learned from evidence
    InstanceId expected_instance_id = 0;
};
struct CandidateStopEvidence {
    CandidateStopSource source = CandidateStopSource::Unknown;
    BootId boot_id{};
    InstanceId instance_id = 0;
    std::uint64_t sample_seq = 0;
    std::uint64_t sample_mono_us = 0;
    std::uint64_t received_mono_us = 0;
    std::uint32_t max_age_ms = 0;
    std::uint32_t policy_revision = 0;
    Validity validity = Validity::Unknown;
    ErrorCode error = ErrorCode::Ok;
    std::uint32_t evidence_fields = 0;
    float velocity = 0;  // units and independent source require owner decision
    float position = 0;
    bool motion_inactive = false;
    bool brake_engaged = false;
    std::uint64_t relay_required_mask[4]{};  // must exactly match approved policy
    std::uint64_t relay_measured_safe_mask[4]{};
};

// Same owner, serialized calls; fixed work, no allocation/IO/lock/physical action.
// true describes only this candidate's dwell evidence, never whole-machine stop.
class CandidateStopEvaluator {
public:
    void Reset() noexcept { *this = CandidateStopEvaluator{}; }

    bool Evaluate(const CandidateStopPolicy& policy, const CandidateStopBinding& binding,
                  const CandidateStopEvidence& evidence, std::uint64_t now_mono_us) noexcept {
        // Identity changes are explicit caller actions. Policy changes cannot carry
        // a window across revisions or silently loosen a threshold mid-window.
        if (!has_context_ || !SameBinding(binding_, binding)) {
            Reset(); binding_ = binding; policy_ = policy; has_context_ = true;
        } else if (!SamePolicy(policy_, policy)) {
            ClearWindow(); policy_ = policy;
        }
        if (now_mono_us < last_now_us_) { ClearWindow(); return false; }
        last_now_us_ = now_mono_us;
        if (!IsPolicyValid(policy) || binding.expected_instance_id == 0 ||
            !IsValidBootId(binding.expected_boot_id) ||
            !SameBoot(binding.expected_boot_id, evidence.boot_id) ||
            binding.expected_instance_id != evidence.instance_id ||
            evidence.source != CandidateStopSource::IndependentFeedback ||
            evidence.validity != Validity::Valid || evidence.error != ErrorCode::Ok ||
            evidence.policy_revision != policy.policy_revision ||
            evidence.sample_seq == 0 || evidence.sample_mono_us == 0 ||
            evidence.max_age_ms == 0 ||
            evidence.sample_mono_us > evidence.received_mono_us ||
            evidence.received_mono_us > now_mono_us ||
            (evidence.evidence_fields & ~kAllCandidateStopFields) != 0) {
            ClearWindow(); return false;
        }
        const auto age_us = static_cast<std::uint64_t>(evidence.max_age_ms) * 1000U;
        if (now_mono_us - evidence.sample_mono_us > age_us ||
            evidence.sample_seq <= last_seq_ || evidence.sample_mono_us <= last_sample_us_ ||
            evidence.received_mono_us < last_received_us_) {
            ClearWindow(); return false;
        }
        // Preserve accepted high-water marks on failure: rejected duplicates cannot
        // start a second window using the same sample. No uint64 addition/wrap.
        last_seq_ = evidence.sample_seq;
        last_sample_us_ = evidence.sample_mono_us;
        last_received_us_ = evidence.received_mono_us;
        const auto fields = evidence.evidence_fields;
        if (((fields & CandidateStopFieldMask(CandidateStopField::Velocity)) &&
             !std::isfinite(evidence.velocity)) ||
            ((fields & CandidateStopFieldMask(CandidateStopField::Position)) &&
             !std::isfinite(evidence.position))) { ClearWindow(); return false; }
        if (fields & CandidateStopFieldMask(CandidateStopField::RelayOutputs)) {
            for (std::size_t i = 0; i < 4; ++i) {
                if (evidence.relay_required_mask[i] != policy.relay_required_mask[i] ||
                    (evidence.relay_measured_safe_mask[i] & ~policy.relay_declared_mask[i])) {
                    ClearWindow(); return false;
                }
            }
        }
        if (policy.kind == CandidateStopKind::LiftHold) {
            auto required = CandidateStopFieldMask(CandidateStopField::Velocity) |
                CandidateStopFieldMask(CandidateStopField::Position) |
                CandidateStopFieldMask(CandidateStopField::MotionInactive);
            if (policy.require_brake) {
                required |= CandidateStopFieldMask(CandidateStopField::BrakeEngaged);
            }
            if ((fields & required) != required ||
                std::fabs(evidence.velocity) > policy.max_abs_velocity ||
                !evidence.motion_inactive || (policy.require_brake && !evidence.brake_engaged)) {
                ClearWindow(); return false;
            }
        } else {
            if (!(fields & CandidateStopFieldMask(CandidateStopField::RelayOutputs))) {
                ClearWindow(); return false;
            }
            for (std::size_t i = 0; i < 4; ++i) {
                if (evidence.relay_required_mask[i] != policy.relay_required_mask[i] ||
                    (evidence.relay_measured_safe_mask[i] & ~policy.relay_declared_mask[i]) ||
                    (evidence.relay_measured_safe_mask[i] & policy.relay_required_mask[i]) !=
                        policy.relay_required_mask[i]) { ClearWindow(); return false; }
            }
        }
        if (window_active_) {
            const auto continuous_us = last_age_us_ < age_us ? last_age_us_ : age_us;
            if (evidence.sample_mono_us - previous_sample_us_ > continuous_us ||
                evidence.received_mono_us < previous_received_us_ ||
                evidence.received_mono_us - previous_received_us_ > continuous_us ||
                now_mono_us - previous_now_us_ > continuous_us) {
                ClearWindow();  // this good sample may begin a fresh window
            } else if (policy.kind == CandidateStopKind::LiftHold &&
                       std::fabs(static_cast<double>(evidence.position) - start_position_) >
                           static_cast<double>(policy.position_tolerance)) {
                ClearWindow(); return false;  // anchor, never per-step drift comparison
            }
        }
        const bool already_active = window_active_;
        if (!window_active_) {
            window_active_ = true;
            start_sample_us_ = evidence.sample_mono_us;
            if (policy.kind == CandidateStopKind::LiftHold) { start_position_ = evidence.position; }
        }
        previous_sample_us_ = evidence.sample_mono_us;
        previous_received_us_ = evidence.received_mono_us;
        previous_now_us_ = now_mono_us;
        last_age_us_ = age_us;
        return already_active && evidence.sample_mono_us - start_sample_us_ >= policy.dwell_us;
    }

private:
    static bool SameBoot(const BootId& a, const BootId& b) noexcept {
        for (std::size_t i = 0; i < 16; ++i) { if (a.bytes[i] != b.bytes[i]) { return false; } }
        return true;
    }
    static bool SameBinding(const CandidateStopBinding& a, const CandidateStopBinding& b) noexcept {
        return a.expected_instance_id == b.expected_instance_id &&
            SameBoot(a.expected_boot_id, b.expected_boot_id);
    }
    static bool SamePolicy(const CandidateStopPolicy& a, const CandidateStopPolicy& b) noexcept {
        if (a.kind != b.kind || a.approved != b.approved ||
            a.policy_revision != b.policy_revision || a.dwell_us != b.dwell_us ||
            a.max_abs_velocity != b.max_abs_velocity ||
            a.position_tolerance != b.position_tolerance || a.require_brake != b.require_brake) {
            return false;
        }
        for (std::size_t i = 0; i < 4; ++i) {
            if (a.relay_declared_mask[i] != b.relay_declared_mask[i] ||
                a.relay_required_mask[i] != b.relay_required_mask[i]) { return false; }
        }
        return true;
    }
    static bool IsPolicyValid(const CandidateStopPolicy& policy) noexcept {
        if (!policy.approved || policy.policy_revision == 0 || policy.dwell_us == 0 ||
            !std::isfinite(policy.max_abs_velocity) || policy.max_abs_velocity < 0 ||
            !std::isfinite(policy.position_tolerance) || policy.position_tolerance < 0) {
            return false;
        }
        if (policy.kind == CandidateStopKind::LiftHold) {
            for (std::size_t i = 0; i < 4; ++i) {
                if (policy.relay_declared_mask[i] || policy.relay_required_mask[i]) { return false; }
            }
            return true;
        }
        if (policy.kind != CandidateStopKind::RelaySafeOutputs || policy.require_brake ||
            (policy.relay_declared_mask[0] & 1U) || (policy.relay_required_mask[0] & 1U)) {
            return false;
        }
        bool any_required = false;
        for (std::size_t i = 0; i < 4; ++i) {
            if (policy.relay_required_mask[i] & ~policy.relay_declared_mask[i]) { return false; }
            any_required = any_required || policy.relay_required_mask[i] != 0;
        }
        return any_required;
    }
    void ClearWindow() noexcept { window_active_ = false; }

    CandidateStopPolicy policy_{};
    CandidateStopBinding binding_{};
    bool has_context_ = false;
    bool window_active_ = false;
    std::uint64_t last_now_us_ = 0;
    std::uint64_t last_seq_ = 0;
    std::uint64_t last_sample_us_ = 0;
    std::uint64_t last_received_us_ = 0;
    std::uint64_t start_sample_us_ = 0;
    std::uint64_t previous_sample_us_ = 0;
    std::uint64_t previous_received_us_ = 0;
    std::uint64_t previous_now_us_ = 0;
    std::uint64_t last_age_us_ = 0;
    double start_position_ = 0;
};

#define KM3_CANDIDATE_FIXED(Type) \
    static_assert(std::is_trivially_copyable_v<Type> && std::is_standard_layout_v<Type>, \
                  #Type " must remain fixed-layout and trivially copyable")
KM3_CANDIDATE_FIXED(CandidateStopPolicy);
KM3_CANDIDATE_FIXED(CandidateStopBinding);
KM3_CANDIDATE_FIXED(CandidateStopEvidence);
KM3_CANDIDATE_FIXED(CandidateStopEvaluator);
#undef KM3_CANDIDATE_FIXED

}  // namespace km3::driver
