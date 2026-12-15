#include "p65max_s_driver.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace km3::drivers::p65max_s {
namespace {
bool Positive(double x) {
    return std::isfinite(x) && x > 0;
}
bool Between(double x, double lo, double hi) {
    return std::isfinite(x) && x >= lo && x <= hi;
}
bool NearZero(double velocity) {
    return velocity >= -kVelocityMaxRadS / 32768 && velocity <= kVelocityMaxRadS / 32767;
}
}  // namespace
bool PositiveControlGains(double kp, double kd) {
    const auto encoded = Encode(1, 1, {0, 0, kp, kd, 0});
    if (!encoded)
        return false;
    const auto& bytes = encoded.value().data;
    return (bytes[6] || bytes[7]) && (bytes[8] || bytes[9]);
}
Controller::Controller(ICanDevice& can, Config config) : can_(can), config_(config) {
    active_speed_rad_s_ = config_.max_speed_rad_s;
    host_max_step_rad_ = config_.max_step_rad;
    const auto& l = config_.lift;
    configured_ =
        can_.Capabilities().supports_fd && config_.joint_id >= 1 && config_.joint_id <= 6 &&
        l.present && l.deg.present && Positive(l.reduction_ratio) &&
        (l.direction == 1 || l.direction == -1) && std::isfinite(l.deg.range_min) &&
        std::isfinite(l.deg.range_max) && l.deg.range_min < l.deg.range_max &&
        Positive(l.deg.tolerance) && PositiveControlGains(config_.kp, config_.kd) &&
        Positive(config_.max_speed_rad_s) && config_.max_speed_rad_s <= kVelocityMaxRadS &&
        Positive(config_.max_step_rad) &&
        // Signed position encoding has 32768 negative and 32767 positive
        // intervals. Budget capped below the larger quantum can never advance.
        config_.max_step_rad >= kPositionMaxRad / 32767 &&
        config_.max_step_rad <= kPositionMaxRad && Positive(config_.torque_limit_nm) &&
        config_.torque_limit_nm <= kTorqueMaxNm &&
        Between(config_.feedforward_nm, -kTorqueMaxNm, kTorqueMaxNm) &&
        TorqueAllowed(config_.feedforward_nm) && config_.native_arrival_timeout_us >= 1000000 &&
        config_.native_arrival_timeout_us <= 600000000 && config_.period_us >= 1000 &&
        config_.period_us <= 1000000 && config_.reply_timeout_us >= config_.period_us &&
        config_.reply_timeout_us <= 1000000 &&
        config_.feedback_max_age_us >= config_.reply_timeout_us &&
        config_.feedback_max_age_us <= 10000000 &&
        (config_.special_reply_policy == SpecialReplyPolicy::Strict ||
         config_.special_reply_policy == SpecialReplyPolicy::StateObservation);
    if (!configured_)
        state_.error = ErrorCode::EInvalidConfig;
    // Two maximum position quanta at the smallest nonzero velocity quantum.
    // Round upward to host periods, plus one interval for sampling phase:
    // default 384628us -> 390000us + 10000us = 400000us.
    const auto window = static_cast<std::uint64_t>(
        std::ceil(2 * (kPositionMaxRad / 32767) / (kVelocityMaxRadS / 32768) * 1000000));
    if (config_.period_us)
        state_.stable_window_us =
            ((window + config_.period_us - 1) / config_.period_us + 1) * config_.period_us;
}
bool Controller::Fresh(std::uint64_t now) const {
    return state_.has_feedback && now >= state_.feedback_mono_us &&
           now - state_.feedback_mono_us <= config_.feedback_max_age_us;
}
bool Controller::Ready(std::uint64_t now) const {
    return configured_ && Fresh(now) && state_.feedback.Enabled() && !state_.feedback.FaultBits();
}
bool Controller::FeedbackSpeedAllowed(double velocity_rad_s) const {
    return !config_.feedback_speed_guard_enabled ||
           std::abs(velocity_rad_s) <= config_.max_speed_rad_s;
}
double Controller::ToMotor(double deg) const {
    return zero_rad_ + DegToRad(deg) * config_.lift.direction;
}
double Controller::FromMotor(double rad) const {
    return RadToDeg(rad - zero_rad_) * config_.lift.direction;
}
bool Controller::TorqueAllowed(double torque) const {
    return TorqueAllowed(torque, config_.torque_limit_nm);
}
bool Controller::TorqueAllowed(double torque, double limit) const {
    // Debug skips only the host budget comparison, never numeric validity.
    return std::isfinite(torque) &&
           (!config_.host_torque_limit_enabled || std::abs(torque) <= limit);
}
double Controller::PredictedTorque(double position) const {
    const auto frame =
        Encode(config_.joint_id, 1, {position, 0, config_.kp, config_.kd, config_.feedforward_nm})
            .value();
    const auto* slot = frame.data.data() + 2 + 10 * (config_.joint_id - 1);
    const auto word = [](const std::uint8_t* p) { return p[0] | (unsigned(p[1]) << 8); };
    const double kp = word(slot + 4) / 65535.0 * kKpMax;
    const double kd = word(slot + 6) / 65535.0 * kKdMax;
    const auto torque_code = word(slot + 8);
    const double ff =
        (double(torque_code) - 32768) / (torque_code < 32768 ? 32768 : 32767) * kTorqueMaxNm;
    return kp * (QuantizePositionRad(position).value() - state_.feedback.position_rad) -
           kd * state_.feedback.velocity_rad_s + ff;
}
void Controller::Anchor() {
    goal_rad_ = setpoint_rad_ = state_.feedback.position_rad;
    ramp_budget_rad_ = 0;
    state_.reference_sent = state_.reference_complete = false;
    state_.final_reference_tx_us = 0;
    state_.native_target_sent = state_.native_arrival_observed = false;
    state_.native_arrival_deadline_us = 0;
    mode_ = Mode::Hold;
    state_.trajectory_torque_limited = false;
    state_.requested_predicted_nm = state_.applied_predicted_nm = 0;
}
Status Controller::QueueSpecial(Special special, std::uint64_t now) {
    if (!configured_)
        return Status(ErrorCode::EInvalidConfig);
    if (now == 0)
        return Status(ErrorCode::EInvalidRequest);
    if (special_queued_ || pending_ != Pending::None)
        return Status(ErrorCode::EDeviceBusy);
    special_ = special;
    special_queued_ = true;
    state_.final_reference_tx_us = 0;
    return Status::Ok();
}
Status Controller::Enable(std::uint64_t now) {
    if (state_.recovery_active)
        return Status(ErrorCode::EDeviceBusy);
    if (!Fresh(now) || state_.feedback.FaultBits())
        return Status(ErrorCode::ECommandRejected);
    if (!FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
        !TorqueAllowed(state_.feedback.torque_nm))
        return Status(ErrorCode::ECommandRejected);
    auto status = QueueSpecial(Special::Enable, now);
    if (status) {
        mode_ = Mode::AwaitEnable;
        if (!disable_admitted_) {
            state_.safety_latched = false;
            state_.error = ErrorCode::Ok;
        }
    }
    return status;
}
Status Controller::EnableWithCapture(std::uint64_t now, bool reviewed, bool confirmed,
                                     const std::atomic<bool>* cancel) {
    if (!reviewed || !confirmed || (cancel && cancel->load()))
        return Status(ErrorCode::ECommandRejected);
    auto status = Disable(now, true, true);
    if (status) {
        capture_target_ = CaptureTarget::Enable;
        capture_ = Capture::QueuedDisable;
        capture_cancel_ = cancel;
        capture_since_us_ = now;
        state_.capture_disable_phase = driver::Phase::Accepted;
        // A new, explicitly reviewed acquisition may start from stale feedback.
        // Actual fault bits and both post-FD safety checks remain authoritative.
        state_.safety_latched = false;
        state_.error = ErrorCode::Ok;
    }
    return status;
}
Status Controller::RecoverFault(std::uint64_t now, bool reviewed, bool confirmed,
                                const std::atomic<bool>* cancel) {
    if (!configured_ || !now || !reviewed || !confirmed || (cancel && cancel->load()))
        return Status(ErrorCode::ECommandRejected);
    if (state_.recovery_active || prepared_.token || special_queued_ || pending_ != Pending::None ||
        capture_ != Capture::None || mode_ == Mode::Move)
        return Status(ErrorCode::EDeviceBusy);
    if (Fresh(now) &&
        (state_.feedback.temperature_c >= 85 || std::abs(state_.feedback.velocity_rad_s) > 0.01 ||
         !TorqueAllowed(state_.feedback.torque_nm)))
        return Status(ErrorCode::ECommandRejected);
    const auto status = QueueSpecial(Special::Enable, now);
    if (status) {
        state_.recovery_active = true;
        state_.recovery_phase = driver::Phase::Accepted;
        state_.recovery_error = ErrorCode::Ok;
        recovery_cancel_ = cancel;
        recovery_since_us_ = now;
        mode_ = Mode::AwaitEnable;
        // Old fault/host error remains visible until THIS explicit FC admission.
    }
    return status;
}
void Controller::FinishRecovery(driver::Phase phase, ErrorCode error) {
    if (!state_.recovery_active)
        return;
    state_.recovery_phase = phase;
    state_.recovery_error = phase == driver::Phase::Confirmed ? ErrorCode::Ok
                            : error != ErrorCode::Ok          ? error
                                                              : ErrorCode::ECommandRejected;
    state_.recovery_active = false;
    recovery_cancel_ = nullptr;
}
bool Controller::CaptureCancelled() const {
    return (capture_ != Capture::None && capture_cancel_ && capture_cancel_->load()) ||
           (state_.recovery_active && recovery_cancel_ && recovery_cancel_->load());
}
bool Controller::ZeroCapture() const {
    return capture_ != Capture::None && capture_target_ == CaptureTarget::MechanicalZero;
}
bool Controller::ZeroSafe(const Feedback& feedback) const {
    return !feedback.Enabled() && (feedback.FaultBits() == 0U) &&
           std::abs(feedback.velocity_rad_s) <= 0.01 && TorqueAllowed(feedback.torque_nm);
}
void Controller::FinishZero(driver::Phase phase, ErrorCode error) {
    auto& op = state_.zero_operation;
    if (!op.active) {
        return;
    }
    op.active = false;
    op.stage = ZeroStage::Finished;
    op.phase = phase;
    op.error = error;
    op.completed_us = now_us_;
}
void Controller::CancelEnableCapture() {
    if (capture_target_ == CaptureTarget::Enable) {
        CancelCapture();
    }
}
void Controller::CancelMechanicalZeroCapture() {
    if (capture_target_ == CaptureTarget::MechanicalZero) {
        CancelCapture();
    }
}
void Controller::CancelCapture() {
    if (capture_ == Capture::None)
        return;
    if (ZeroCapture()) {
        if (pending_ == Pending::Zero || pending_ == Pending::CaptureDisable) {
            RetireSpecial(driver::Phase::Unknown);
            state_.phase = driver::Phase::Unknown;
        }
        FinishZero(driver::Phase::Unknown, ErrorCode::ECommandRejected);
    }
    if (capture_ == Capture::AwaitEnabled) {
        // FC may have executed (and even replied) while the first HOLD is still
        // waiting for admission. Cancelling must not authorize it from cached state.
        disable_admitted_ = true;
        mode_ = Mode::Suspended;
        state_.safety_latched = true;
        if (state_.error == ErrorCode::Ok)
            state_.error = ErrorCode::ECommandRejected;
    }
    if (pending_ == Pending::CaptureDisable || pending_ == Pending::Enable) {
        if (pending_ == Pending::Enable)
            disable_admitted_ = true;  // An admitted FC cannot be retracted or prove safe HOLD.
        RetireSpecial(driver::Phase::Unknown);
        state_.phase = driver::Phase::Unknown;
        state_.safety_latched = true;
        if (state_.error == ErrorCode::Ok)
            state_.error = ErrorCode::ECommandRejected;
    }
    capture_ = Capture::None;
    capture_cancel_ = nullptr;
    special_queued_ = false;
    if (mode_ == Mode::AwaitEnable)
        mode_ = Mode::Idle;
}
Status Controller::FailCapture(ErrorCode error) {
    const bool zero = ZeroCapture();
    const auto phase =
        error == ErrorCode::ECommandRejected ? driver::Phase::Failed : driver::Phase::Unknown;
    if (zero) {
        if (pending_ == Pending::Zero) {
            RetireSpecial(phase);
        }
        FinishZero(phase, error);
    }
    if (pending_ == Pending::CaptureDisable || pending_ == Pending::Enable) {
        if (pending_ == Pending::Enable)
            disable_admitted_ = true;
        RetireSpecial(pending_sample_matches_ && pending_sample_unsafe_ ? driver::Phase::Failed
                                                                        : driver::Phase::Unknown);
    }
    CancelCapture();
    special_queued_ = false;
    mode_ = Mode::Suspended;
    state_.phase =
        error == ErrorCode::ECommandTimeout ? driver::Phase::Unknown : driver::Phase::Failed;
    state_.safety_latched = true;
    state_.error = error;
    return Status(error);
}
Status Controller::Disable(std::uint64_t now, bool reviewed, bool confirmed) {
    if (!reviewed || !confirmed)
        return Status(ErrorCode::ECommandRejected);
    auto status = QueueSpecial(Special::Disable, now);
    if (status) {
        mode_ = Mode::Idle;
    }
    return status;
}
Result<Review> Controller::ReviewTargetDeg(double goal, std::uint64_t now) {
    state_.requested_target_deg = goal;
    state_.native_rejection_reason = 0;
    if (!configured_)
        return Result<Review>::Err(ErrorCode::EInvalidConfig);
    if ((config_.software_position_limits_enabled &&
         !Between(goal, config_.lift.deg.range_min, config_.lift.deg.range_max)) ||
        !Between(ToMotor(goal), -kPositionMaxRad, kPositionMaxRad))
        return Result<Review>::Err(ErrorCode::EInvalidRequest);
    if (!Ready(now) || state_.safety_latched || (mode_ != Mode::Hold && mode_ != Mode::Move) ||
        special_queued_)
        return Result<Review>::Err(ErrorCode::ECommandRejected);
    if (!FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
        !TorqueAllowed(state_.feedback.torque_nm))
        return Result<Review>::Err(ErrorCode::ECommandRejected);
    const double final = QuantizePositionRad(ToMotor(goal)).value();
    state_.quantized_final_deg = FromMotor(final);
    state_.final_predicted_nm = PredictedTorque(final);
    if (!TorqueAllowed(state_.final_predicted_nm)) {
        state_.native_rejection_reason = 1;
        return Result<Review>::Err(ErrorCode::ECommandRejected);
    }
    // This is reference travel time only, never physical arrival time. Fractional
    // credit is bounded by max_step and late ticks earn just one period.
    double reference_seconds = 0;
    if (motion_mode_ == MotionMode::HostStep) {
        const double step = std::min(host_max_step_rad_,
                                    active_speed_rad_s_ * config_.period_us / 1000000.0);
        const double q_max = kPositionMaxRad / 32767, q_min = kPositionMaxRad / 32768;
        const double quanta_per_tick = std::floor(step / q_max);
        const double distance = std::abs(final - setpoint_rad_);
        // Credit saturates at max_step BEFORE the next quantization. Distance /
        // nominal speed can therefore UNDERESTIMATE travel (e.g. .001 rad per
        // frame admits only two wire quanta). Bound the actual historical ramp:
        // integer quanta per tick, or one quantum per ceil(q_max/step) ticks.
        const double ticks = quanta_per_tick >= 1
            ? std::ceil(distance / (quanta_per_tick * q_min)) + 2
            : std::ceil(distance / q_min) * std::ceil(q_max / step) + 2;
        reference_seconds = ticks * config_.period_us / 1000000.0;
        if (!std::isfinite(reference_seconds) ||
            reference_seconds * std::max(config_.period_us, config_.reply_timeout_us) /
                config_.period_us + config_.native_arrival_timeout_us / 1000000.0 > 3600) {
            state_.native_rejection_reason = 4;  // exceeds finite session budget
            return Result<Review>::Err(ErrorCode::EInvalidRequest);
        }
    }
    return Result<Review>::Ok({goal, final, reference_seconds, zero_rad_});
}
Status Controller::SetSpeedDegS(double, std::uint64_t) {
    // Legacy source/ABI compatibility only. Vcmd is a damping target, never a limit.
    return Status(ErrorCode::ECommandRejected);
}
Status Controller::SetTargetDeg(double goal, std::uint64_t now) {
    auto review = ReviewTargetDeg(goal, now);
    if (!review)
        return Status(review.code());
    goal_rad_ = QuantizePositionRad(review.value().motor_rad).value();
    mode_ = Mode::Move;
    state_.native_target_sent = state_.native_arrival_observed = false;
    state_.reference_sent = state_.reference_complete = false;
    state_.final_reference_tx_us = 0;
    ramp_budget_rad_ = 0;
    state_.native_arrival_deadline_us = now + ArrivalBudgetUs(review.value());
    ResetStability();
    state_.phase = driver::Phase::Accepted;
    state_.error = ErrorCode::Ok;
    state_.trajectory_torque_limited = false;
    state_.requested_predicted_nm = state_.applied_predicted_nm = 0;
    return Status::Ok();
}
Status Controller::Stop(std::uint64_t now) {
    state_.trajectory_torque_limited = false;
    state_.requested_predicted_nm = state_.applied_predicted_nm = 0;
    if (state_.recovery_active && state_.recovery_phase == driver::Phase::Sent)
        disable_admitted_ = true;  // FC may have executed, no cancelled first HOLD.
    FinishRecovery(driver::Phase::Unknown);
    now_us_ = now;
    if (prepared_.token) {
        if (prepared_admitted_)
            return Status(ErrorCode::EDeviceBusy);
        (void)CancelPrepared(prepared_.token);
    }
    state_.final_reference_tx_us = 0;
    // Cancels all unsent special/motion work. An already sent command remains in-flight;
    // the next HOLD waits at most its reply deadline. FD is never used for Stop.
    special_queued_ = false;
    CancelCapture();
    if (pending_ == Pending::Enable) {
        // Stop cancels host HOLD permission even though the admitted FC may still execute.
        // Neither cached enabled state nor a late FC reply can revive this cancelled action.
        RetireSpecial(driver::Phase::Unknown);
        state_.phase = driver::Phase::Unknown;
        disable_admitted_ = true;
    }
    if (disable_admitted_) {
        // A confirmed, fresh disabled axis already satisfies this software Stop
        // without a wire operation. This does not confirm any Unknown FD.
        if (Fresh(now) && !state_.feedback.Enabled() && !state_.feedback.FaultBits() &&
            !state_.safety_latched && state_.error == ErrorCode::Ok)
            return Status::Ok();
        // A no-op Stop cannot turn existing, healthy own-FD disabled-neutral
        // authority into a fault merely because its observation aged. Freshness
        // still cannot confirm this Stop, so return rejection and keep the old
        // physical evidence unchanged. Revoking this permit would strand every
        // other enabled HOLD sharing the aggregate frame. No new permit is made;
        // pending/uncertain/faulted or enabled states fail CarryAuthorization.
        if (!Fresh(now) && mode_ == Mode::Idle && CarryAuthorization(now).allowed)
            return Status(ErrorCode::ECommandRejected);
        mode_ = Mode::Suspended;
        state_.safety_latched = true;
        // Preserve the original Unknown/timeout or transport error. Stop is not
        // a recovery or a fresh enable decision, even while cached enabled=1.
        if (state_.error == ErrorCode::Ok)
            state_.error = ErrorCode::ECommandRejected;
        return Status(ErrorCode::ECommandRejected);
    }
    if (!Ready(now)) {
        mode_ = Mode::Suspended;
        state_.safety_latched = true;
        state_.error = ErrorCode::ECommandRejected;
        return Status(state_.error);
    }
    Anchor();
    state_.safety_latched = false;
    state_.error = ErrorCode::Ok;
    return Status::Ok();
}
Status Controller::SetSoftwareZero(std::uint64_t now) {
    if (!configured_ || !Fresh(now) || state_.feedback.FaultBits() ||
        std::abs(state_.feedback.velocity_rad_s) > 0.01 || mode_ == Mode::Move)
        return Status(ErrorCode::ECommandRejected);
    zero_rad_ = state_.feedback.position_rad;
    state_.final_reference_tx_us = 0;
    return Status::Ok();
}
Status Controller::MechanicalZero(std::uint64_t now, bool reviewed, bool confirmed) {
    if (!reviewed || !confirmed || !Fresh(now) || state_.feedback.Enabled() ||
        state_.feedback.FaultBits() || std::abs(state_.feedback.velocity_rad_s) > 0.01)
        return Status(ErrorCode::ECommandRejected);
    auto status = QueueSpecial(Special::MechanicalZero, now);
    if (status)
        mode_ = Mode::Idle;
    return status;
}
Status Controller::MechanicalZeroWithCapture(std::uint64_t now, bool reviewed, bool confirmed,
                                             const std::atomic<bool>* cancel) {
    if (!reviewed || !confirmed || ((cancel != nullptr) && cancel->load())) {
        return Status(ErrorCode::ECommandRejected);
    }
    if (capture_ != Capture::None || state_.zero_operation.active) {
        return Status(ErrorCode::EDeviceBusy);
    }
    // A known hardware fault is never a stale-host-state exception.
    if (state_.has_feedback && (state_.feedback.FaultBits() != 0U)) {
        return Status(ErrorCode::ECommandRejected);
    }
    const bool direct = Fresh(now) && ZeroSafe(state_.feedback);
    const auto status = direct ? MechanicalZero(now, true, true) : Disable(now, true, true);
    if (!status) {
        return status;
    }
    now_us_ = now;
    const auto sequence = state_.zero_operation.sequence + 1;
    state_.zero_operation = {};
    auto& op = state_.zero_operation;
    op.sequence = sequence;
    op.started_us = now;
    op.active = true;
    op.used_capture = !direct;
    op.stage = direct ? ZeroStage::QueuedZero : ZeroStage::QueuedDisable;
    capture_target_ = CaptureTarget::MechanicalZero;
    capture_ = direct ? Capture::QueuedZero : Capture::QueuedDisable;
    capture_cancel_ = cancel;
    capture_since_us_ = now;
    if (!direct) {
        state_.capture_disable_phase = driver::Phase::Accepted;
    }
    // Historical host latch/alarm is retained. This explicit acquisition is
    // governed by its own fresh hardware observations and fixed deadlines.
    return Status::Ok();
}
Status Controller::SendFrame(CanFrame frame, Pending kind, std::uint64_t now) {
    // Preparation is purely local. In particular FD has NOT crossed admission.
    if (prepared_.token)
        return Status(ErrorCode::EDeviceBusy);
    if (++next_prepared_token_ == 0)
        ++next_prepared_token_;
    prepared_ = {next_prepared_token_, frame, config_.joint_id};
    prepared_.valid_until_us = kind == Pending::Disable || kind == Pending::CaptureDisable
                                   ? std::numeric_limits<std::uint64_t>::max()
                                   : state_.feedback_mono_us + config_.feedback_max_age_us;
    if (state_.recovery_active && kind == Pending::Enable)
        prepared_.valid_until_us = recovery_since_us_ + config_.reply_timeout_us;
    prepared_kind_ = kind;
    prepared_us_ = now;
    prepared_admitted_ = false;
    return Status::Ok();
}
Status Controller::ValidatePrepared(std::uint64_t token, std::uint64_t now) const {
    if (!token || token != prepared_.token || prepared_admitted_ || now < prepared_us_ ||
        now > prepared_.valid_until_us)
        return Status(ErrorCode::ECommandRejected);
    const auto kind = prepared_kind_;
    if (kind == Pending::Control) {
        const auto offset = 2 + 10 * (config_.joint_id - 1);
        CanFrame feedback_frame;
        feedback_frame.id = config_.joint_id;
        feedback_frame.fd = true;
        feedback_frame.dlc = 12;
        feedback_frame.data[2] = prepared_.frame.data[offset];
        feedback_frame.data[3] = prepared_.frame.data[offset + 1];
        const double final = Decode(config_.joint_id, feedback_frame).value().position_rad;
        if (!Ready(now) || !FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
            !TorqueAllowed(state_.feedback.torque_nm) || !TorqueAllowed(PredictedTorque(final)) ||
            (mode_ == Mode::Move && now >= state_.native_arrival_deadline_us))
            return Status(ErrorCode::ECommandRejected);
    }
    return Status::Ok();
}
Status Controller::AdmitPrepared(std::uint64_t token, std::uint64_t now) {
    const auto validation = ValidatePrepared(token, now);
    if (!validation)
        return validation;
    const auto kind = prepared_kind_;
    now_us_ = prepared_us_ = now;
    prepared_admitted_ = true;
    if (kind == Pending::Control && mode_ == Mode::Move &&
        !state_.final_reference_tx_us && std::abs(setpoint_rad_ - goal_rad_) < 1e-12)
        state_.final_reference_tx_us = now;
    // This is the wire admission boundary, after Tick's cancellation checks.
    // A failed HAL call may already have delivered FD/FC. An unsent queue item
    // cancelled by Stop never reaches this point and cannot wash an old barrier.
    state_.disabled_exit_mono_us = state_.disabled_exit_expires_us = 0;
    if (kind == Pending::Disable || kind == Pending::CaptureDisable)
        disable_admitted_ = true;
    else if (kind == Pending::Enable) {
        disable_admitted_ = false;
        state_.safety_latched = false;
        state_.error = ErrorCode::Ok;
    }
    if (kind != Pending::Control) {
        disabled_carry_authorized_ = false;  // Every new FD/FC/EF needs new evidence.
        state_.special_command = kind == Pending::Enable           ? SpecialCommand::Enable
                                 : kind == Pending::Disable        ? SpecialCommand::Disable
                                 : kind == Pending::CaptureDisable ? SpecialCommand::CaptureDisable
                                                                   : SpecialCommand::MechanicalZero;
        state_.special_phase = driver::Phase::Sent;
    }
    if (ZeroCapture()) {
        auto& op = state_.zero_operation;
        op.phase = driver::Phase::Sent;
        if (kind == Pending::CaptureDisable) {
            op.fd_admitted = true;
            op.fd_phase = driver::Phase::Sent;
            op.fd_msgid = std::uint16_t(prepared_.frame.data[0] |
                                        (std::uint16_t{prepared_.frame.data[1]} << 8));
            op.fd_mono_us = now;
        } else if (kind == Pending::Zero) {
            op.ef_admitted = true;
            op.ef_phase = driver::Phase::Sent;
            op.ef_msgid = std::uint16_t(prepared_.frame.data[0] |
                                        (std::uint16_t{prepared_.frame.data[1]} << 8));
            op.ef_mono_us = now;
            ResetStability();  // A coordinate change invalidates all old position evidence.
        }
    }
    if (kind == Pending::Control && capture_ == Capture::AwaitEnabled) {
        capture_ = Capture::None;
        capture_cancel_ = nullptr;
    }
    if (state_.recovery_active && kind == Pending::Enable)
        state_.recovery_phase = driver::Phase::Sent;
    state_.phase = driver::Phase::Sent;
    return Status::Ok();
}
Status Controller::CompletePrepared(std::uint64_t token, Status status) {
    if (!token || token != prepared_.token || !prepared_admitted_)
        return Status(ErrorCode::ECommandRejected);
    const auto kind = prepared_kind_;
    const auto now = prepared_us_;
    if (kind == Pending::Control) {
        // Admission is irreversible even if the HAL later reports uncertainty.
        // Cancellation of an unadmitted proposal never commits these values.
        if (mode_ == Mode::Move) {
            state_.reference_sent = true;
            state_.reference_complete = std::abs(setpoint_rad_ - goal_rad_) < 1e-12;
            // Frozen ABI field still means FINAL target actually admitted.
            state_.native_target_sent = state_.reference_complete;
        }
        state_.trajectory_torque_limited = prepared_torque_limited_;
        state_.requested_predicted_nm = prepared_requested_predicted_nm_;
        state_.applied_predicted_nm = prepared_applied_predicted_nm_;
        if (prepared_torque_limited_) {
            ++state_.torque_limit_count;
            state_.last_limit_mono_us = now;
        }
    } else {
        state_.trajectory_torque_limited = false;
        state_.requested_predicted_nm = state_.applied_predicted_nm = 0;
    }
    const auto id =
        std::uint16_t(prepared_.frame.data[0] | (std::uint16_t{prepared_.frame.data[1]} << 8));
    prepared_ = {};
    prepared_kind_ = Pending::None;
    prepared_admitted_ = prepared_restore_target_ = false;
    ++state_.tx_count;
    last_tx_us_ = now;
    next_msgid_ = id == std::numeric_limits<std::uint16_t>::max() ? 1 : id + 1;
    if (!status) {
        FinishRecovery(driver::Phase::Unknown, status.code());
        disabled_carry_authorized_ = false;
        ResetStability();
        state_.phase = driver::Phase::Unknown;
        if (kind != Pending::Control)
            state_.special_phase = driver::Phase::Unknown;
        if (kind == Pending::Enable)
            disable_admitted_ = true;
        state_.error = status.code();
        state_.safety_latched = true;
        mode_ = Mode::Suspended;
        if (ZeroCapture()) {
            if (kind == Pending::CaptureDisable) {
                state_.zero_operation.fd_phase = driver::Phase::Unknown;
            } else if (kind == Pending::Zero) {
                state_.zero_operation.ef_phase = driver::Phase::Unknown;
            }
            FinishZero(driver::Phase::Unknown, status.code());
        }
        if (kind == Pending::CaptureDisable)
            state_.capture_disable_phase = driver::Phase::Unknown;
        if (kind != Pending::Control && capture_ != Capture::None) {
            capture_ = Capture::None;
            capture_cancel_ = nullptr;
        }
        return status;
    }
    pending_ = kind;
    state_.pending_msgid = id;
    pending_since_us_ = now;
    pending_sample_seen_ = pending_sample_matches_ = pending_sample_unsafe_ = false;
    state_.phase = driver::Phase::Sent;
    if (kind == Pending::CaptureDisable)
        state_.capture_disable_phase = driver::Phase::Sent;
    if (kind != Pending::Control) {
        if (capture_ == Capture::QueuedDisable) {
            capture_ = Capture::AwaitDisabled;
            if (ZeroCapture())
                state_.zero_operation.stage = ZeroStage::AwaitDisabled;
            capture_since_us_ = now;
            capture_sample_seq_ = state_.sample_seq;
        } else if (capture_ == Capture::QueuedEnable) {
            capture_ = Capture::AwaitEnabled;
            capture_since_us_ = now;
        } else if (capture_ == Capture::QueuedZero) {
            capture_ = Capture::AwaitZero;
            state_.zero_operation.stage = ZeroStage::AwaitZero;
            capture_since_us_ = now;
        } else if (capture_ != Capture::None) {
            capture_ = Capture::None;
            capture_cancel_ = nullptr;
        }
    }
    return status;
}
Status Controller::CancelPrepared(std::uint64_t token) {
    if (!token || token != prepared_.token || prepared_admitted_)
        return Status(ErrorCode::ECommandRejected);
    if (prepared_kind_ != Pending::Control)
        special_queued_ = true;
    else if (prepared_restore_target_ && !state_.safety_latched) {
        setpoint_rad_ = prepared_old_setpoint_;
        ramp_budget_rad_ = prepared_old_budget_;
        mode_ = prepared_old_mode_;
    }
    prepared_ = {};
    prepared_kind_ = Pending::None;
    prepared_restore_target_ = false;
    return Status::Ok();
}
Status Controller::SetRange(double minimum, double maximum, std::uint64_t now) {
    const auto observed = Snapshot(now);
    if (!configured_ || prepared_.token || !Fresh(now) || state_.feedback.FaultBits() ||
        !observed.stationary_observed || observed.trajectory_active || special_queued_ ||
        capture_ != Capture::None || (pending_ != Pending::None && pending_ != Pending::Control) ||
        !std::isfinite(minimum) || !std::isfinite(maximum) || minimum >= maximum ||
        !Between(FromMotor(state_.feedback.position_rad), minimum, maximum) ||
        !Between(ToMotor(minimum), -kPositionMaxRad, kPositionMaxRad) ||
        !Between(ToMotor(maximum), -kPositionMaxRad, kPositionMaxRad))
        return Status(ErrorCode::ECommandRejected);
    config_.lift.deg.range_min = minimum;
    config_.lift.deg.range_max = maximum;
    return Status::Ok();
}
Status Controller::SetTuning(double kp, double kd, double torque_limit, std::uint64_t now) {
    if (!configured_)
        return Status(ErrorCode::EInvalidConfig);
    // Preserve the existing positive HOLD-gain contract and the manufacturer
    // encoding bounds. This changes neither a hardware register nor the target.
    if (!PositiveControlGains(kp, kd) || !Positive(torque_limit) || torque_limit > kTorqueMaxNm ||
        !TorqueAllowed(config_.feedforward_nm, torque_limit))
        return Status(ErrorCode::EInvalidRequest);
    const auto observed = Snapshot(now);
    // Existing healthy own-FD Idle authority already permits only neutral bytes,
    // even when its observation ages. Editing future gains changes none of those
    // bytes, refreshes no observation and authorizes no frame. Do not impose a
    // human-entry deadline on this pure host edit. Future explicit Enable still
    // requires fresh safe feedback; enabled HOLD keeps its full stability gate.
    const bool disabled_idle =
        mode_ == Mode::Idle && !observed.enabled && CarryAuthorization(now).allowed;
    if ((!observed.stationary_observed && !disabled_idle) || prepared_.token || special_queued_ ||
        capture_ != Capture::None || state_.recovery_active ||
        (pending_ != Pending::None && pending_ != Pending::Control) ||
        (mode_ != Mode::Idle && mode_ != Mode::Hold) ||
        !FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
        !TorqueAllowed(state_.feedback.torque_nm, torque_limit))
        return Status(ErrorCode::ECommandRejected);
    const auto previous = config_;
    config_.kp = kp;
    config_.kd = kd;
    config_.torque_limit_nm = torque_limit;
    if (mode_ == Mode::Hold && !TorqueAllowed(PredictedTorque(setpoint_rad_), torque_limit)) {
        config_ = previous;
        return Status(ErrorCode::ECommandRejected);
    }
    return Status::Ok();
}
std::uint64_t Controller::ArrivalBudgetUs(const Review& review) const {
    return config_.native_arrival_timeout_us +
           static_cast<std::uint64_t>(std::ceil(review.estimated_seconds * 1000000 *
               std::max(config_.period_us, config_.reply_timeout_us) / config_.period_us));
}
bool Controller::MotionModeHoldOnly() const {
    return !prepared_.token && !special_queued_ && capture_ == Capture::None &&
           !state_.recovery_active && (mode_ == Mode::Idle || mode_ == Mode::Hold) &&
           (pending_ == Pending::None || pending_ == Pending::Control);
}
Status Controller::ValidateMotionMode(MotionMode mode, double speed, double step,
                                      std::uint64_t now) const {
    if (config_.software_position_limits_enabled || config_.host_torque_limit_enabled)
        return Status(ErrorCode::ECommandRejected);
    if ((mode != MotionMode::NativePosition && mode != MotionMode::HostStep) ||
        !Positive(DegToRad(speed)) || DegToRad(speed) > config_.max_speed_rad_s || !Positive(step) ||
        DegToRad(step) < kPositionMaxRad / 32767 || DegToRad(step) > kPositionMaxRad)
        return Status(ErrorCode::EInvalidRequest);
    // Unlike gain edits, mode changes never cross an outstanding normal frame.
    // The owner drains and cancels unsent HOLD proposals before this boundary.
    const auto observed = Snapshot(now);
    if (!configured_ || !observed.fresh || observed.fault || state_.safety_latched ||
        state_.error != ErrorCode::Ok || prepared_.token || pending_ != Pending::None ||
        special_queued_ || capture_ != Capture::None || state_.recovery_active ||
        (mode_ != Mode::Idle && mode_ != Mode::Hold) ||
        (observed.enabled && !observed.stationary_observed))
        return Status(ErrorCode::ECommandRejected);
    return Status::Ok();
}
Status Controller::SetMotionMode(MotionMode mode, double speed, double step, std::uint64_t now) {
    const auto status = ValidateMotionMode(mode, speed, step, now);
    if (!status)
        return status;
    motion_mode_ = mode;
    active_speed_rad_s_ = DegToRad(speed);
    host_max_step_rad_ = DegToRad(step);
    ramp_budget_rad_ = 0;
    return Status::Ok();
}
void Controller::RetireSpecial(driver::Phase phase) {
    state_.special_phase = phase;
    if (pending_ == Pending::CaptureDisable)
        state_.capture_disable_phase = phase;
    if (ZeroCapture()) {
        if (pending_ == Pending::CaptureDisable) {
            state_.zero_operation.fd_phase = phase;
        } else if (pending_ == Pending::Zero) {
            state_.zero_operation.ef_phase = phase;
        }
    }
    pending_ = Pending::None;
    state_.pending_msgid = 0;
    pending_sample_seen_ = pending_sample_matches_ = pending_sample_unsafe_ = false;
}
void Controller::ResetStability() {
    state_.stable_samples = 0;
    state_.stable_since_us = state_.stable_last_us = 0;
    state_.disabled_exit_mono_us = state_.disabled_exit_expires_us = 0;
}
void Controller::ObserveStability(const Feedback& feedback, std::uint64_t now, bool normal_match,
                                  bool disable_observation) {
    const bool healthy = !feedback.FaultBits() && NearZero(feedback.velocity_rad_s) &&
                         TorqueAllowed(feedback.torque_nm) && !state_.safety_latched &&
                         state_.error == ErrorCode::Ok && mode_ != Mode::Move;
    if (!healthy ||
        (state_.stable_last_us && (now < state_.stable_last_us ||
                                   now - state_.stable_last_us > config_.feedback_max_age_us)) ||
        (state_.stable_samples && feedback.position_rad != stable_position_rad_))
        ResetStability();
    if (!healthy)
        return;
    // MID0 and special observations cannot build a stability window. A final FD
    // sample may only seal an already established ordinary matched window.
    if (normal_match) {
        if (!state_.stable_samples) {
            stable_position_rad_ = feedback.position_rad;
            state_.stable_since_us = now;
        }
        if (now != state_.stable_last_us) {
            if (state_.stable_samples != std::numeric_limits<std::uint32_t>::max())
                ++state_.stable_samples;
            state_.stable_last_us = now;
        }
    } else if (disable_observation && disable_admitted_ && !feedback.Enabled() &&
               state_.stable_samples >= 3 &&
               state_.stable_last_us - state_.stable_since_us >= state_.stable_window_us) {
        state_.disabled_exit_mono_us = now;
        state_.disabled_exit_expires_us = now + state_.stable_window_us;
    }
}
void Controller::Observe(const Feedback& feedback, std::uint64_t now) {
    const bool healthy_disabled = !feedback.Enabled() && !feedback.FaultBits() &&
                                  FeedbackSpeedAllowed(feedback.velocity_rad_s) &&
                                  TorqueAllowed(feedback.torque_nm);
    // Even a nonmatching frame can revoke neutral carry; it cannot establish it.
    if (!healthy_disabled)
        disabled_carry_authorized_ = false;
    const bool observable_special = pending_ == Pending::Enable || pending_ == Pending::Disable ||
                                    pending_ == Pending::CaptureDisable;
    const bool current_window = pending_ != Pending::None && now > pending_since_us_ &&
                                now - pending_since_us_ < config_.reply_timeout_us;
    const bool matches =
        pending_ != Pending::None && feedback.msgid == state_.pending_msgid && current_window;
    const bool special_observation =
        !matches && observable_special && current_window &&
        config_.special_reply_policy == SpecialReplyPolicy::StateObservation;
    // MSGID=0 is valid state observation only, never a causal acknowledgment.
    if (!matches && feedback.msgid != 0 && !special_observation) {
        ++state_.unmatched_count;
        return;
    }
    if (disable_admitted_ && current_window && healthy_disabled &&
        (pending_ == Pending::Disable || pending_ == Pending::CaptureDisable))
        disabled_carry_authorized_ = true;
    const bool normal_match = matches && pending_ == Pending::Control && feedback.Enabled();
    const bool disable_observation =
        pending_ == Pending::Disable && current_window && (matches || special_observation);
    if (mode_ == Mode::Move && state_.native_target_sent && normal_match && !feedback.FaultBits() &&
        NearZero(feedback.velocity_rad_s) && TorqueAllowed(feedback.torque_nm) &&
        std::abs(FromMotor(feedback.position_rad) - FromMotor(goal_rad_)) <=
            config_.lift.deg.tolerance) {
        mode_ = Mode::Hold;
        state_.native_arrival_observed = true;
    }
    ObserveStability(feedback, now, normal_match, disable_observation);
    state_.feedback = feedback;
    state_.has_feedback = true;
    state_.feedback_mono_us = now;
    ++state_.sample_seq;
    state_.observation_source = matches               ? ObservationSource::MatchedReply
                                : special_observation ? ObservationSource::SpecialReply
                                                      : ObservationSource::ZeroMsgid;
    if (special_observation) {
        ++state_.special_observation_count;
        state_.special_observation_source = ObservationSource::SpecialReply;
        state_.special_observation_msgid = feedback.msgid;
        state_.special_observation_mono_us = now;
    }
    if (state_.recovery_active && pending_ == Pending::Control &&
        (feedback.FaultBits() || !feedback.Enabled() || feedback.temperature_c >= 85 ||
         std::abs(feedback.velocity_rad_s) > 0.01 || !TorqueAllowed(feedback.torque_nm))) {
        // A new dangerous MID0 observation before the first HOLD match is
        // terminal too. A later healthy reply cannot wash it into reset success.
        pending_ = Pending::None;
        state_.pending_msgid = 0;
        state_.phase = driver::Phase::Failed;
        state_.error = ErrorCode::ECommandRejected;
        state_.safety_latched = true;
        mode_ = Mode::Suspended;
        FinishRecovery(driver::Phase::Failed);
        return;
    }
    const bool tracked_zero = pending_ == Pending::Zero && ZeroCapture();
    if ((observable_special || tracked_zero) && (matches || special_observation)) {
        pending_sample_seen_ = true;
        pending_sample_matches_ = pending_sample_matches_ || matches;
        pending_sample_unsafe_ =
            feedback.FaultBits() || !FeedbackSpeedAllowed(feedback.velocity_rad_s) ||
            (state_.recovery_active &&
             (feedback.temperature_c >= 85 || std::abs(feedback.velocity_rad_s) > 0.01)) ||
            !TorqueAllowed(feedback.torque_nm) ||
            (pending_ == Pending::Enable ? !feedback.Enabled() : feedback.Enabled()) ||
            (ZeroCapture() && !ZeroSafe(feedback)) ||
            (tracked_zero && std::abs(feedback.position_rad) > kPositionMaxRad / 32767);
        // Resolve after bounded RX draining and the final cancellation check. Every
        // accepted sample is checked first, so later healthy data cannot erase danger.
    } else if (matches) {
        const auto kind = pending_;
        pending_ = Pending::None;
        state_.pending_msgid = 0;
        const bool expected =
            (feedback.FaultBits() == 0U) &&
            ((kind != Pending::Enable || feedback.Enabled()) &&
             ((kind != Pending::Disable && kind != Pending::CaptureDisable) ||
              !feedback.Enabled())) &&
            (kind != Pending::Zero ||
             (ZeroSafe(feedback) && std::abs(feedback.position_rad) <= kPositionMaxRad / 32767));
        state_.phase = expected ? driver::Phase::Confirmed : driver::Phase::Failed;
        if (kind == Pending::Control && expected && feedback.Enabled() &&
            FeedbackSpeedAllowed(feedback.velocity_rad_s) && TorqueAllowed(feedback.torque_nm)) {
            ++state_.matched_reply_count;
            state_.matched_reply_mono_us = now;
            FinishRecovery(driver::Phase::Confirmed);
        }
        if (kind != Pending::Control)
            state_.special_phase = state_.phase;
        state_.error = expected ? ErrorCode::Ok : ErrorCode::EDeviceError;
        if (kind == Pending::Zero && expected) {
            zero_rad_ = 0;
            ResetStability();
            // Strict current-window safe zero readback authorizes only neutral.
            // EF invalidated the old-coordinate normal cache at admission; this
            // never permits an old HOLD or extends the observation's freshness.
            disabled_carry_authorized_ = true;
        }
    }
    if (feedback.FaultBits()) {
        state_.safety_latched = true;
        state_.error = ErrorCode::EDeviceError;
        mode_ = Mode::Suspended;  // manufacturer fault automatically disables; never auto-enable
    } else if ((mode_ == Mode::Move || mode_ == Mode::Hold) && !feedback.Enabled()) {
        state_.safety_latched = true;
        mode_ = Mode::Suspended;
        state_.error = ErrorCode::EDeviceError;
    }
}
Status Controller::Tick(std::uint64_t now) {
    PreparedTransmission tx;
    const auto prepared = PrepareTick(now, next_msgid_, &tx);
    if (!prepared || !tx.token)
        return prepared;
    if (CaptureCancelled()) {
        (void)CancelPrepared(tx.token);
        (void)Stop(now);
        return Status(ErrorCode::ECommandRejected);
    }
    const auto admitted = AdmitPrepared(tx.token, now);
    if (!admitted) {
        if (prepared_.token)
            (void)CancelPrepared(tx.token);
        return admitted;
    }
    // The original single-joint path uses the same real admission/outcome seam.
    return CompletePrepared(tx.token, can_.Send(tx.frame));
}
Status Controller::PrepareTick(std::uint64_t now, std::uint16_t msgid, PreparedTransmission* out) {
    if (!out || !msgid)
        return Status(ErrorCode::EInvalidRequest);
    *out = {};
    if (prepared_.token)
        return Status(ErrorCode::EDeviceBusy);
    next_msgid_ = msgid;
    const auto result = TickImpl(now);
    if (!result && result.code() != ErrorCode::EDeviceBusy && state_.recovery_active)
        FinishRecovery(result.code() == ErrorCode::ECommandRejected ||
                               result.code() == ErrorCode::EDeviceError
                           ? driver::Phase::Failed
                           : driver::Phase::Unknown,
                       result.code());
    if (result && prepared_.token)
        *out = prepared_;
    return result;
}
Status Controller::TickImpl(std::uint64_t now) {
    now_us_ = now;
    if (!configured_)
        return Status(ErrorCode::EInvalidConfig);
    if (now == 0 || (last_tx_us_ && now < last_tx_us_) ||
        (state_.has_feedback && now < state_.feedback_mono_us))
        return Status(ErrorCode::EInvalidRequest);
    if (CaptureCancelled())
        return Stop(now);
    // Expire before RX: a reply first read at/after this observation deadline
    // must not complete the move by turning it into Hold before the timeout gate.
    if (mode_ == Mode::Move && now >= state_.native_arrival_deadline_us) {
        state_.native_rejection_reason = 3;
        state_.safety_latched = true;
        state_.error = ErrorCode::ECommandTimeout;
        state_.phase = driver::Phase::Unknown;
        pending_ = Pending::None;
        state_.pending_msgid = 0;
        ResetStability();
        mode_ = Mode::Suspended;
        return Status(state_.error);
    }
    if (state_.recovery_active && now - recovery_since_us_ >= config_.reply_timeout_us &&
        pending_ == Pending::None && special_queued_) {
        special_queued_ = false;
        mode_ = Mode::Suspended;
        state_.error = ErrorCode::ECommandTimeout;
        state_.safety_latched = true;
        return Status(state_.error);
    }
    // Every pending command has a fixed receive deadline, including Control.
    // Expire before polling: a newly read late MID cannot confirm, refresh state,
    // build stability, or re-anchor a trajectory at a historical position.
    if (capture_ != Capture::None && now - capture_since_us_ >= config_.reply_timeout_us)
        return FailCapture(ErrorCode::ECommandTimeout);
    if (pending_ == Pending::Control && now - pending_since_us_ >= config_.reply_timeout_us) {
        pending_ = Pending::None;
        state_.pending_msgid = 0;
        state_.phase = driver::Phase::Unknown;
        state_.error = ErrorCode::ECommandTimeout;
        state_.safety_latched = true;
        ResetStability();
        // Keep an existing, explicitly authorized HOLD target, with its normal
        // fresh/fault/torque gates on later ticks. A timed-out Move never becomes
        // a HOLD by anchoring late feedback and never resumes automatically.
        if (state_.recovery_active || mode_ != Mode::Hold)
            mode_ = Mode::Suspended;
        return Status(ErrorCode::ECommandTimeout);
    }
    if (pending_ != Pending::None && now - pending_since_us_ >= config_.reply_timeout_us) {
        const auto kind = pending_;
        RetireSpecial(driver::Phase::Unknown);
        state_.phase = driver::Phase::Unknown;
        state_.error = ErrorCode::ECommandTimeout;
        if (!state_.recovery_active && kind == Pending::Enable &&
            config_.special_reply_policy == SpecialReplyPolicy::Strict && Ready(now) &&
            FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) &&
            TorqueAllowed(state_.feedback.torque_nm))
            Anchor();  // Preserve the explicitly selected legacy strict/MID0 behavior.
        else {
            if (kind == Pending::Enable)
                disable_admitted_ = true;
            mode_ = Mode::Suspended;
            state_.safety_latched = true;
        }
        return Status(ErrorCode::ECommandTimeout);
    }
    bool drained = false;
    for (unsigned i = 0; i < 32; ++i) {
        auto frame = can_.Receive(0);
        if (!frame) {
            if (frame.code() == ErrorCode::ECommandTimeout) {
                drained = true;
                break;
            }
            state_.error = frame.code();
            disabled_carry_authorized_ = false;
            ResetStability();
            state_.safety_latched = true;
            mode_ = Mode::Suspended;
            if (capture_ != Capture::None)
                return FailCapture(frame.code());
            if (pending_ != Pending::None && pending_ != Pending::Control) {
                if (pending_ == Pending::Enable)
                    disable_admitted_ = true;
                RetireSpecial(driver::Phase::Unknown);
                state_.phase = driver::Phase::Unknown;
            }
            return Status(frame.code());
        }
        auto feedback = Decode(config_.joint_id, frame.value());
        if (feedback) {
            const auto previous_seq = state_.sample_seq;
            Observe(feedback.value(), now);
            if (pending_sample_unsafe_ && pending_sample_seen_) {
                if (capture_ != Capture::None)
                    return FailCapture(ErrorCode::ECommandRejected);
                if (pending_ == Pending::Enable)
                    disable_admitted_ = true;
                RetireSpecial(pending_sample_matches_ ? driver::Phase::Failed
                                                      : driver::Phase::Unknown);
                state_.phase = driver::Phase::Failed;
                state_.error = ErrorCode::ECommandRejected;
                state_.safety_latched = true;
                mode_ = Mode::Suspended;
                return Status(state_.error);
            }
            if ((capture_ == Capture::AwaitDisabled || capture_ == Capture::QueuedEnable ||
                 capture_ == Capture::AwaitEnabled || capture_ == Capture::QueuedZero ||
                 capture_ == Capture::AwaitZero) &&
                state_.sample_seq != previous_seq &&
                ((capture_ == Capture::AwaitEnabled ? !state_.feedback.Enabled()
                                                    : state_.feedback.Enabled()) ||
                 state_.feedback.FaultBits() ||
                 !FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
                 !TorqueAllowed(state_.feedback.torque_nm) ||
                 (ZeroCapture() && !ZeroSafe(state_.feedback)))) {
                return FailCapture(ErrorCode::ECommandRejected);
            }
        }
    }
    if (CaptureCancelled())
        return Stop(now);
    if (capture_ != Capture::None && now - capture_since_us_ >= config_.reply_timeout_us)
        return FailCapture(ErrorCode::ECommandTimeout);
    if (pending_sample_seen_ && pending_ != Pending::None && pending_ != Pending::Control) {
        // Keep the special window open through the full drain. A flood never admits
        // FC or HOLD; its original deadline still applies on the next Tick.
        if (!drained)
            return Status(ErrorCode::EDeviceBusy);
        const auto kind = pending_;
        const auto phase =
            pending_sample_matches_ ? driver::Phase::Confirmed : driver::Phase::Unknown;
        RetireSpecial(phase);
        state_.phase = phase;
        state_.error = ErrorCode::Ok;
        if (kind == Pending::Enable) {
            Anchor();
            // Keep the borrowed cancellation flag through the first HOLD's final
            // admission check, including a period/flood delay after this observation.
        } else if (kind == Pending::Zero && ZeroCapture()) {
            zero_rad_ = 0;
            ResetStability();
            state_.zero_operation.zero_readback_confirmed = true;
            // A completed strict EF is fresh disabled evidence in the new
            // coordinate system. Keep neutral carry after it ages, so another
            // member's lawful HOLD is not stalled by this completed m15.
            disabled_carry_authorized_ = true;
            FinishZero(driver::Phase::Confirmed, ErrorCode::Ok);
            capture_ = Capture::None;
            capture_cancel_ = nullptr;
            mode_ = Mode::Idle;
        }
    }
    if (capture_ == Capture::AwaitDisabled && state_.feedback_mono_us > capture_since_us_ &&
        state_.sample_seq > capture_sample_seq_) {
        if (!Fresh(now) || state_.feedback.Enabled() || state_.feedback.FaultBits() ||
            !FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
            !TorqueAllowed(state_.feedback.torque_nm) ||
            (ZeroCapture() && !ZeroSafe(state_.feedback))) {
            return FailCapture(ErrorCode::ECommandRejected);
        }
        // The RX queue was observed empty before FD. sample_seq establishes a
        // newly received observation after FD's send call, NOT when that frame
        // was generated on the bus: it could have queued between drain and FD.
        // MSGID 0 supplies state observation only; FD causality stays Unknown.
        if (pending_ == Pending::CaptureDisable) {
            RetireSpecial(driver::Phase::Unknown);
            state_.phase = driver::Phase::Unknown;
            state_.capture_disable_phase = driver::Phase::Unknown;
        }
        const bool zero = ZeroCapture();
        capture_ = zero ? Capture::QueuedZero : Capture::QueuedEnable;
        if (zero) {
            state_.zero_operation.stage = ZeroStage::QueuedZero;
        }
        const auto queued = zero ? MechanicalZero(now, true, true) : Enable(now);
        if (!queued) {
            return FailCapture(queued.code());
        }
    }
    if (pending_ != Pending::None)
        return Status::Ok();
    // Require an observed-empty RX before every new frame, including MSGID wrap reuse.
    // Bounded draining prevents a noisy bus from monopolizing the axis worker.
    if (!drained)
        return Status(ErrorCode::EDeviceBusy);
    if (special_queued_) {
        special_queued_ = false;
        // Revalidate immediately before wire delivery; a reviewed command may have sat
        // behind a receive flood long enough for its observations to become stale.
        if (special_ != Special::Disable &&
            ((!state_.recovery_active && (!Fresh(now) || state_.feedback.FaultBits())) ||
             (Fresh(now) && ((state_.recovery_active && state_.feedback.temperature_c >= 85) ||
                             !FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
                             !TorqueAllowed(state_.feedback.torque_nm))) ||
             (capture_ == Capture::QueuedEnable && state_.feedback.Enabled()) ||
             (special_ == Special::MechanicalZero &&
              (state_.feedback.Enabled() || std::abs(state_.feedback.velocity_rad_s) > 0.01)))) {
            mode_ = Mode::Suspended;
            state_.safety_latched = true;
            state_.phase = driver::Phase::Failed;
            state_.error = ErrorCode::ECommandRejected;
            FinishZero(driver::Phase::Failed, state_.error);
            capture_ = Capture::None;
            capture_cancel_ = nullptr;
            return Status(state_.error);
        }
        const auto kind = capture_ == Capture::QueuedDisable ? Pending::CaptureDisable
                          : special_ == Special::Enable      ? Pending::Enable
                          : special_ == Special::Disable     ? Pending::Disable
                                                             : Pending::Zero;
        auto frame = EncodeSpecial(config_.joint_id, next_msgid_, special_);
        if (!frame)
            return capture_ != Capture::None ? FailCapture(frame.code()) : Status(frame.code());
        // The final sequentially consistent cancellation load is the admission
        // point for this capture FD/FC. Stop/Close ordered before it cancels;
        // ordered after it cannot retract this already-admitted/in-flight frame,
        // even in the gap before SendFrame enters USB. SDK calls are not cancellable.
        if (CaptureCancelled())
            return Stop(now);
        return SendFrame(frame.value(), kind, now);
    }
    if (mode_ != Mode::Hold && mode_ != Mode::Move)
        return Status::Ok();
    if (!Ready(now)) {
        mode_ = Mode::Suspended;
        state_.safety_latched = true;
        state_.error = ErrorCode::EDeviceOffline;
        return Status(state_.error);  // cannot claim stopped or HOLD from stale feedback
    }
    if (last_tx_us_ && now - last_tx_us_ < config_.period_us)
        return Status::Ok();
    const bool excessive = !FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
                           !TorqueAllowed(state_.feedback.torque_nm);
    if (excessive) {
        state_.native_rejection_reason = 2;
        Anchor();
        state_.safety_latched = true;
        state_.error = ErrorCode::ECommandRejected;
    }
    prepared_old_setpoint_ = setpoint_rad_;
    prepared_old_budget_ = ramp_budget_rad_;
    prepared_old_mode_ = mode_;
    prepared_restore_target_ = true;
    double next = mode_ == Mode::Move ? goal_rad_ : setpoint_rad_;
    if (mode_ == Mode::Move && motion_mode_ == MotionMode::HostStep) {
        const double step = std::min(host_max_step_rad_,
                                    active_speed_rad_s_ * config_.period_us / 1000000.0);
        ramp_budget_rad_ = std::min(host_max_step_rad_, ramp_budget_rad_ + step);
        const double direction = goal_rad_ >= setpoint_rad_ ? 1 : -1;
        next = QuantizePositionRad(setpoint_rad_ +
                std::clamp(goal_rad_ - setpoint_rad_, -ramp_budget_rad_, ramp_budget_rad_)).value();
        if (std::abs(next - setpoint_rad_) > ramp_budget_rad_ + 1e-12)
            next = QuantizePositionRad(next - direction * kPositionMaxRad / 32767).value();
    }
    prepared_torque_limited_ = false;
    prepared_requested_predicted_nm_ = prepared_applied_predicted_nm_ = PredictedTorque(next);
    const double candidate_predicted = PredictedTorque(next);
    if (!state_.native_rejection_reason && motion_mode_ == MotionMode::NativePosition)
        state_.final_predicted_nm = candidate_predicted;
    if (!TorqueAllowed(candidate_predicted)) {
        state_.final_predicted_nm = candidate_predicted;
        // Reject the final wire target. Never advance a partial goal or alter gains.
        state_.native_rejection_reason = 1;
        mode_ = Mode::Suspended;
        state_.safety_latched = true;
        state_.error = ErrorCode::ECommandRejected;
        return Status(state_.error);
    }
    const double hold_predicted =
        -config_.kd * state_.feedback.velocity_rad_s + config_.feedforward_nm;
    if (!TorqueAllowed(hold_predicted)) {
        // Even current-position HOLD would exceed the configured predicted torque
        // budget. Do not silently clip gains or send a disabling FD on a loaded axis.
        mode_ = Mode::Suspended;
        state_.safety_latched = true;
        state_.error = ErrorCode::ECommandRejected;
        return Status(state_.error);
    }
    // A HOLD always has velocity=0 and configured positive Kp/Kd. Feedforward is explicit.
    auto frame = Encode(config_.joint_id, next_msgid_,
                        {next, 0, config_.kp, config_.kd, config_.feedforward_nm});
    if (!frame)
        return Status(frame.code());
    if (CaptureCancelled())
        return Stop(now);
    ramp_budget_rad_ = std::max(0.0, ramp_budget_rad_ - std::abs(next - setpoint_rad_));
    setpoint_rad_ = next;
    return SendFrame(frame.value(), Pending::Control, now);
}
CarryPermit Controller::CarryAuthorization(std::uint64_t now) const {
    CarryPermit permit;
    if (!configured_ || !state_.has_feedback || now < state_.feedback_mono_us ||
        state_.feedback.FaultBits() || state_.safety_latched || state_.error != ErrorCode::Ok ||
        special_queued_ || capture_ != Capture::None || prepared_.token ||
        (mode_ == Mode::Move && now >= state_.native_arrival_deadline_us) ||
        (pending_ != Pending::None && pending_ != Pending::Control) ||
        (pending_ == Pending::Control &&
         (now < pending_since_us_ || now - pending_since_us_ >= config_.reply_timeout_us)) ||
        !FeedbackSpeedAllowed(state_.feedback.velocity_rad_s) ||
        !TorqueAllowed(state_.feedback.torque_nm))
        return permit;
    Command command;
    if (state_.feedback.Enabled()) {
        if (!Fresh(now) ||
            (mode_ != Mode::Hold && !(mode_ == Mode::Move && state_.reference_sent)) ||
            disable_admitted_)
            return permit;
        command = {setpoint_rad_, 0, config_.kp, config_.kd, config_.feedforward_nm};
        const double predicted = PredictedTorque(setpoint_rad_);
        if (!TorqueAllowed(predicted))
            return permit;
    } else if (mode_ != Mode::Idle || pending_ != Pending::None || !disabled_carry_authorized_) {
        return permit;
    }
    const auto frame = Encode(config_.joint_id, 1, command);
    if (!frame)
        return permit;
    std::copy_n(frame.value().data.begin() + 2 + 10 * (config_.joint_id - 1),
                permit.hold_slot.size(), permit.hold_slot.begin());
    permit.allowed = true;
    return permit;
}
State Controller::Snapshot(std::uint64_t now) const {
    auto out = state_;
    // Retain historical counts and admitted predictions after a failure, but
    // never present a suspended/ended trajectory as currently torque-limited.
    out.trajectory_torque_limited = state_.trajectory_torque_limited && mode_ == Mode::Move;
    out.motion_mode = motion_mode_;
    out.disable_admitted = disable_admitted_;
    out.feedback_speed_guard_enabled = config_.feedback_speed_guard_enabled;
    out.enable_capture_active = capture_ != Capture::None && !ZeroCapture();
    out.fresh = Fresh(now);
    out.enabled = state_.has_feedback && state_.feedback.Enabled();
    out.fault = state_.has_feedback && state_.feedback.FaultBits();
    out.trajectory_active = mode_ == Mode::Move;
    out.host_action_active = out.trajectory_active || pending_ != Pending::None ||
                             special_queued_ || capture_ != Capture::None || state_.recovery_active;
    out.feedback_motion = state_.has_feedback && state_.feedback.velocity_rad_s != 0;
    out.feedback_near_zero = state_.has_feedback && NearZero(state_.feedback.velocity_rad_s);
    out.disabled_exit_observed = state_.disabled_exit_mono_us &&
                                 now >= state_.disabled_exit_mono_us &&
                                 now <= state_.disabled_exit_expires_us && disable_admitted_ &&
                                 !out.enabled && !out.fault && !out.host_action_active;
    out.stationary_observed =
        out.fresh && !out.trajectory_active && !out.fault && !state_.safety_latched &&
        state_.error == ErrorCode::Ok && out.feedback_near_zero && state_.stable_samples >= 3 &&
        now >= state_.stable_since_us &&
        state_.stable_last_us - state_.stable_since_us >= state_.stable_window_us;
    if (!configured_ || !state_.has_feedback)
        return out;
    out.position_deg = FromMotor(state_.feedback.position_rad);
    out.velocity_deg_s = RadToDeg(state_.feedback.velocity_rad_s) * config_.lift.direction;
    out.target_deg = FromMotor(setpoint_rad_);
    out.goal_deg = FromMotor(goal_rad_);
    out.moving = out.trajectory_active || (out.feedback_motion && !out.stationary_observed);
    out.holding = mode_ == Mode::Hold;
    return out;
}
}  // namespace km3::drivers::p65max_s
