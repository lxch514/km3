#pragma once
// Owner-only publication helpers. Public queries copy these PODs under the
// existing cache lock; they never consult a live controller or perform IO.
#include "lift_bench_c.h"
#include "b_motion_mode_c.h"
#include "pmp4010_linear.hpp"
#include <cmath>
#include <ostream>
#include <type_traits>
namespace km3::lift_bench {
struct ParameterCache {
    Km3LiftProfileState profile{};
    Km3LiftProfileReview review{};
    Km3LiftNodeIdOperation node{};
    Km3LiftTrajectoryLimitState limit{};
    Km3LiftNativePositionState native{};
    Km3LiftBMotionModeState motion_mode{};
    bool quick_stop_diagnostics_valid = false;
    std::uint32_t quick_stop_option_raw = 0, quick_stop_deceleration_units_s2 = 0;
    bool zero_origin_confirmed = false, zero_final_readback_valid = false;
    bool zero_disabled_pp_restored = false, zero_final_within_tolerance = false;
    std::int32_t zero_post_origin_counts = 0, zero_final_counts = 0;
    double zero_final_error_mm = 0, zero_final_tolerance_mm = 0;
    ParameterCache() {
        motion_mode.size = sizeof(motion_mode);
        motion_mode.abi_version = KM3_LIFT_B_MOTION_MODE_ABI;
        profile.size = sizeof(profile);
        profile.abi_version = KM3_LIFT_PROFILE_ABI;
        review.size = sizeof(review);
        review.abi_version = KM3_LIFT_PROFILE_ABI;
        node.size = sizeof(node);
        node.abi_version = KM3_LIFT_NODE_ID_ABI;
        native.size = sizeof(native);
        native.abi_version = KM3_LIFT_NATIVE_POSITION_ABI;
        limit.size = sizeof(limit);
        limit.abi_version = KM3_LIFT_TRAJECTORY_LIMIT_ABI;
    }
};
inline bool ValidProfile(const Km3LiftProfileConfig* p) {
    return p && p->size == sizeof(*p) && p->abi_version == KM3_LIFT_PROFILE_ABI &&
           !p->profile_type && !p->reserved && std::isfinite(p->acceleration_mm_s2) &&
           p->acceleration_mm_s2 > 0 && std::isfinite(p->deceleration_mm_s2) &&
           p->deceleration_mm_s2 > 0;
}
inline bool ValidNodeRequest(const Km3LiftNodeIdRequest* p, unsigned old_id) {
    return p && p->size == sizeof(*p) && p->abi_version == KM3_LIFT_NODE_ID_ABI &&
           p->old_id == old_id && p->new_id >= 1 && p->new_id <= 127 && p->new_id != old_id &&
           p->confirmations == 2 && p->single_motor_confirmed == 1 && !p->reserved[0] &&
           !p->reserved[1];
}
inline void QueueNodeId(ParameterCache& c, const Km3LiftNodeIdRequest& r) {
    const auto seq = c.node.operation_seq + 1;
    c.node = {};
    c.node.size = sizeof(c.node);
    c.node.abi_version = KM3_LIFT_NODE_ID_ABI;
    c.node.operation_seq = seq;
    c.node.old_id = r.old_id;
    c.node.new_id = r.new_id;
    c.node.applicable = c.node.active = 1;
    c.node.stage = 1;
    c.node.started_us = MonotonicUs();
}
inline void CancelNodeId(ParameterCache& c, int error) {
    if (!c.node.active)
        return;
    c.node.active = 0;
    c.node.stage = 6;
    c.node.phase = c.node.id_write_attempted ? 4u : 3u;
    c.node.error = error;
    c.node.completed_us = MonotonicUs();
}
inline void PublishLinearParameters(ParameterCache& c, const pmp4010::LinearSession& s,
                                    const pmp4010::LinearReview& review, bool ready,
                                    unsigned action, int result) {
    const auto p = s.Profile();
    const auto& snapshot = s.Snapshot();
    c.quick_stop_diagnostics_valid = snapshot.quick_stop_diagnostics_valid;
    c.quick_stop_option_raw = snapshot.quick_stop_option_raw;
    c.quick_stop_deceleration_units_s2 = snapshot.quick_stop_deceleration_units_s2;
    c.zero_origin_confirmed = snapshot.zero_origin_confirmed;
    c.zero_final_readback_valid = snapshot.zero_final_readback_valid;
    c.zero_disabled_pp_restored = snapshot.zero_disabled_pp_restored;
    c.zero_final_within_tolerance = snapshot.zero_final_within_tolerance;
    c.zero_post_origin_counts = snapshot.zero_post_origin_counts;
    c.zero_final_counts = snapshot.zero_final_counts;
    c.zero_final_error_mm = snapshot.zero_final_error_mm;
    c.zero_final_tolerance_mm = snapshot.zero_final_tolerance_mm;
    c.profile.source = p.explicit_source;
    c.profile.profile_type = 0;
    c.profile.acceleration_mm_s2 = p.acceleration_mm_s2;
    c.profile.deceleration_mm_s2 = p.deceleration_mm_s2;
    c.profile.acceleration_units_s2 = p.acceleration_units_s2;
    c.profile.deceleration_units_s2 = p.deceleration_units_s2;
    c.profile.calibration_valid = p.calibration_valid;
    c.profile.generation = p.generation;
    c.review.ready = ready;
    c.review.profile_type = 0;
    c.review.token = review.token;
    c.review.acceleration_mm_s2 = review.acceleration_mm_s2;
    c.review.deceleration_mm_s2 = review.deceleration_mm_s2;
    c.review.acceleration_units_s2 = review.acceleration_units_s2;
    c.review.deceleration_units_s2 = review.deceleration_units_s2;
    const auto& n = s.NodeIdOperation();
    c.node.applicable = 1;
    if (n.started_us && n.started_us >= c.node.started_us) {
        c.node.active = n.active;
        c.node.stage = n.stage;
        c.node.phase = n.phase;
        c.node.error = static_cast<int>(n.error);
        c.node.old_id = n.old_id;
        c.node.new_id = n.new_id;
        c.node.id_write_attempted = n.id_write_attempted;
        c.node.id_write_ack = n.id_write_ack;
        c.node.id_readback_confirmed = n.id_readback_confirmed;
        c.node.save_attempted = n.save_attempted;
        c.node.save_ack = n.save_ack;
        c.node.save_readback_value = n.save_readback_value;
        c.node.save_readback_valid = n.save_readback_valid;
        c.node.controls_frozen = n.controls_frozen;
        c.node.reboot_required = n.controls_frozen;
        c.node.started_us = n.started_us;
        c.node.completed_us = n.completed_us;
    } else if (action == 19)
        CancelNodeId(c, result);
}
template <class State>
inline void PublishTrajectoryLimit(ParameterCache& c, const State& s, unsigned axis) {
    auto& out = c.limit;
    out.axis = axis;
    out.applicable = 1;
    out.trajectory_torque_limited = s.trajectory_torque_limited;
    out.torque_limit_count = s.torque_limit_count;
    out.last_limit_mono_us = s.last_limit_mono_us;
    out.requested_predicted_nm = s.requested_predicted_nm;
    out.applied_predicted_nm = s.applied_predicted_nm;
}
template <class Controller, class State>
inline void PublishNativePosition(ParameterCache& c, const Controller& controller, const State& s) {
    auto& out = c.native;
    const auto& cfg = controller.Configuration();
    out.applicable = 1;
    out.valid = controller.IsConfigured();
    out.arrival_timeout_us = cfg.native_arrival_timeout_us;
    out.kp = cfg.kp;
    out.kd = cfg.kd;
    out.feedforward_nm = cfg.feedforward_nm;
    out.torque_limit_nm = cfg.torque_limit_nm;
    out.requested_target_deg = s.requested_target_deg;
    out.quantized_final_deg = s.quantized_final_deg;
    out.predicted_nm = s.final_predicted_nm;
    out.target_sent = s.native_target_sent;
    out.arrival_observed = s.native_arrival_observed;
    out.rejection_reason = s.native_rejection_reason;
    out.arrival_deadline_us = s.native_arrival_deadline_us;
    auto& motion = c.motion_mode;
    motion.mode = static_cast<unsigned>(controller.CurrentMotionMode());
    motion.speed_deg_s = controller.StepSpeedDegS();
    motion.max_step_deg = controller.MaxStepDeg();
    motion.reference_deg = s.target_deg;
    motion.final_goal_deg = s.goal_deg;
    motion.reference_sent = s.reference_sent;
    motion.reference_complete = s.reference_complete;
    motion.arrival_observed = s.native_arrival_observed;
    motion.arrival_deadline_us = s.native_arrival_deadline_us;
    motion.final_reference_tx_us = s.final_reference_tx_us;
}
inline void LogParameterFields(std::ostream& out, const ParameterCache& c) {
    if (c.native.applicable) {
        const auto& p = c.native;
        const auto& m = c.motion_mode;
        out << ",\"control_mode\":\"" << (m.mode ? "host_step" : "native_position")
            << "\",\"motion_mode_generation\":" << m.generation
            << ",\"motion_mode_result\":" << m.result
            << ",\"motion_mode_completion\":" << m.completion
            << ",\"motion_mode_pending\":" << m.pending
            << ",\"step_speed_deg_s\":" << m.speed_deg_s
            << ",\"max_step_deg\":" << m.max_step_deg
            << ",\"reference_deg\":" << m.reference_deg
            << ",\"reference_sent\":" << m.reference_sent
            << ",\"reference_complete\":" << m.reference_complete
            << ",\"final_reference_tx_us\":" << m.final_reference_tx_us
            << ",\"requested_target_deg\":"
            << p.requested_target_deg << ",\"quantized_final_deg\":" << p.quantized_final_deg
            << ",\"Vcmd\":0"
            << ",\"native_kp\":" << p.kp << ",\"native_kd\":" << p.kd
            << ",\"native_feedforward_nm\":" << p.feedforward_nm
            << ",\"native_predicted_nm\":" << p.predicted_nm
            << ",\"native_torque_limit_nm\":" << p.torque_limit_nm
            << ",\"native_rejection_reason\":" << p.rejection_reason
            << ",\"native_target_sent\":" << p.target_sent
            << ",\"native_arrival_observed\":" << p.arrival_observed
            << ",\"native_arrival_timeout_us\":" << p.arrival_timeout_us
            << ",\"native_arrival_deadline_us\":" << p.arrival_deadline_us;
    }
    out << ",\"quick_stop_diagnostics_valid\":" << c.quick_stop_diagnostics_valid
        << ",\"zero_origin_confirmed\":" << c.zero_origin_confirmed
        << ",\"zero_post_origin_counts\":" << c.zero_post_origin_counts
        << ",\"zero_final_readback_valid\":" << c.zero_final_readback_valid
        << ",\"zero_final_counts\":" << c.zero_final_counts
        << ",\"zero_final_error_mm\":" << c.zero_final_error_mm
        << ",\"zero_final_tolerance_mm\":" << c.zero_final_tolerance_mm
        << ",\"zero_disabled_pp_restored\":" << c.zero_disabled_pp_restored
        << ",\"zero_final_within_tolerance\":" << c.zero_final_within_tolerance
        << ",\"quick_stop_option_raw\":" << c.quick_stop_option_raw
        << ",\"quick_stop_deceleration_units_s2\":" << c.quick_stop_deceleration_units_s2
        << ",\"trajectory_torque_limited\":" << c.limit.trajectory_torque_limited
        << ",\"torque_limit_count\":" << c.limit.torque_limit_count
        << ",\"last_limit_mono_us\":" << c.limit.last_limit_mono_us
        << ",\"requested_predicted_nm\":" << c.limit.requested_predicted_nm
        << ",\"applied_predicted_nm\":" << c.limit.applied_predicted_nm
        << ",\"profile_acceleration_mm_s2\":" << c.profile.acceleration_mm_s2
        << ",\"profile_deceleration_mm_s2\":" << c.profile.deceleration_mm_s2
        << ",\"profile_acceleration_units_s2\":" << c.profile.acceleration_units_s2
        << ",\"profile_deceleration_units_s2\":" << c.profile.deceleration_units_s2
        << ",\"profile_type\":" << c.profile.profile_type
        << ",\"node_id_operation_seq\":" << c.node.operation_seq
        << ",\"node_id_stage\":" << c.node.stage << ",\"node_id_phase\":" << c.node.phase
        << ",\"node_id_write_attempted\":" << c.node.id_write_attempted
        << ",\"node_id_write_ack\":" << c.node.id_write_ack
        << ",\"node_id_readback_confirmed\":" << c.node.id_readback_confirmed
        << ",\"node_id_save_ack\":" << c.node.save_ack
        << ",\"node_id_save_readback_value\":" << c.node.save_readback_value
        << ",\"node_id_controls_frozen\":" << c.node.controls_frozen
        << ",\"node_id_reboot_verified\":" << c.node.reboot_verified;
}
}  // namespace km3::lift_bench
