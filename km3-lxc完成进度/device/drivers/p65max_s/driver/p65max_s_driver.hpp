#pragma once
#include "km3/config.hpp"
#include "p65max_s_protocol.hpp"
#include <atomic>

namespace km3::drivers::p65max_s {
// Controller HOLD requires both actual encoded gains to remain positive. The
// protocol itself still allows zero for explicit neutral slots.
bool PositiveControlGains(double kp, double kd);
enum class MotionMode { NativePosition = 0, HostStep = 1 };
enum class SpecialReplyPolicy { Strict, StateObservation };
enum class ObservationSource { None, ZeroMsgid, MatchedReply, SpecialReply };
enum class SpecialCommand { None, Enable, Disable, CaptureDisable, MechanicalZero };
enum class ZeroStage {
    Idle,
    Requested,
    QueuedDisable,
    AwaitDisabled,
    QueuedZero,
    AwaitZero,
    Finished
};
struct ZeroOperation {
    std::uint64_t sequence = 0, started_us = 0, completed_us = 0;
    std::uint64_t fd_mono_us = 0, ef_mono_us = 0;
    ZeroStage stage = ZeroStage::Idle;
    driver::Phase phase = driver::Phase::Accepted;
    ErrorCode error = ErrorCode::Ok;
    bool active = false, used_capture = false, fd_admitted = false, ef_admitted = false;
    bool zero_readback_confirmed = false;
    driver::Phase fd_phase = driver::Phase::Accepted, ef_phase = driver::Phase::Accepted;
    std::uint16_t fd_msgid = 0, ef_msgid = 0;
};
// Bench policy defaults are user-approved starting limits, NOT manufacturer safety ratings.
struct Config {
    // User decision 2026-11-12: model-wide state observation for FC/FD only.
    // Reception in the current window does not prove when a reply was generated.
    SpecialReplyPolicy special_reply_policy = SpecialReplyPolicy::StateObservation;
    std::uint8_t joint_id = 3;
    LiftOptions lift;
    double kp = 3;
    double kd = 1;
    // User decision 2026-11-12: measured overspeed alone does not gate control.
    // max_speed_rad_s is retained for the optional measured-speed guard; it is NOT a
    // native-position speed limit. No profile velocity exists in this protocol.
    bool feedback_speed_guard_enabled = false;
    double max_speed_rad_s = 0.10;
    double max_step_rad = 0.001;
    double torque_limit_nm = 2.1;
    // Startup-frozen host policy. Defaults retain all production constraints.
    // Only the explicit manual bench debug factory disables these guards; wire
    // encoding, fault, freshness, cancellation and carry ownership remain active.
    bool software_position_limits_enabled = true;
    bool host_torque_limit_enabled = true;
    double feedforward_nm = 0;
    // Explicit host observation upper bound, not a physical arrival estimate.
    std::uint64_t native_arrival_timeout_us = 30000000;
    std::uint64_t period_us = 10000;
    std::uint64_t feedback_max_age_us = 100000;
    std::uint64_t reply_timeout_us = 30000;
};
struct Review {
    double target_deg = 0;
    double motor_rad = 0;
    double estimated_seconds = 0;
    double software_zero_rad = 0;
};
struct State {
    Feedback feedback;
    double position_deg = 0;
    double velocity_deg_s = 0;
    double target_deg = 0;  // admitted native final target, or explicit feedback HOLD
    double goal_deg = 0;
    bool enabled = false;
    bool fresh = false;
    bool moving = false;  // trajectory OR nonzero feedback without a fresh stable observation
    bool trajectory_active = false;  // native target pending physical arrival
    double requested_target_deg = 0, quantized_final_deg = 0, final_predicted_nm = 0;
    bool native_target_sent = false, native_arrival_observed = false;
    bool reference_sent = false, reference_complete = false;
    // First irreversible admission of this intent's final reference. Not an ACK
    // or arrival claim; retained across repeated final HOLD and HAL uncertainty.
    std::uint64_t final_reference_tx_us = 0;
    MotionMode motion_mode = MotionMode::NativePosition;
    std::uint32_t native_rejection_reason = 0;
    std::uint64_t native_arrival_deadline_us = 0;
    // Latest admitted normal candidate, not measured torque or an arrival claim.
    // SetTarget/Stop/Anchor clear current values; count/time retain history.
    bool trajectory_torque_limited = false;
    std::uint64_t torque_limit_count = 0, last_limit_mono_us = 0;
    double requested_predicted_nm = 0, applied_predicted_nm = 0;
    bool feedback_motion = false;         // raw decoded velocity != 0; never rounded away
    bool feedback_near_zero = false;      // at most one signed wire LSB from 0x8000
    bool stationary_observed = false;     // software position stability, NOT a brake proof
    bool host_action_active = false;      // queued/sent command, capture or trajectory
    bool disabled_exit_observed = false;  // bounded retained observation after explicit FD
    std::uint32_t stable_samples = 0;
    std::uint64_t stable_since_us = 0, stable_last_us = 0, stable_window_us = 0;
    std::uint64_t disabled_exit_mono_us = 0, disabled_exit_expires_us = 0;
    bool holding = false;
    bool fault = false;
    bool safety_latched = false;
    bool has_feedback = false;
    bool enable_capture_active = false;
    bool recovery_active = false;
    driver::Phase recovery_phase = driver::Phase::Accepted;
    ErrorCode recovery_error = ErrorCode::Ok;
    ZeroOperation zero_operation;
    bool feedback_speed_guard_enabled = false;
    std::uint64_t feedback_mono_us = 0;
    std::uint64_t sample_seq = 0;
    std::uint64_t tx_count = 0;
    std::uint64_t unmatched_count = 0;
    std::uint16_t pending_msgid = 0;
    driver::Phase phase = driver::Phase::Accepted;
    // Separate FD outcome: a zero-MSGID capture never changes this to Confirmed.
    driver::Phase capture_disable_phase = driver::Phase::Accepted;
    ObservationSource observation_source = ObservationSource::None;
    // Last admitted special command's outcome survives subsequent normal control ACKs.
    SpecialCommand special_command = SpecialCommand::None;
    driver::Phase special_phase = driver::Phase::Accepted;
    std::uint64_t special_observation_count = 0;
    ObservationSource special_observation_source = ObservationSource::None;
    std::uint16_t special_observation_msgid = 0;
    std::uint64_t special_observation_mono_us = 0;
    std::uint64_t matched_reply_count = 0;  // Successful normal Control matches only.
    std::uint64_t matched_reply_mono_us = 0;
    bool disable_admitted = false;  // Admission barrier, not a physical disabled-state claim.
    ErrorCode error = ErrorCode::Ok;
};
// A local proposal only. token==0 means this tick has no transmission. The frame
// carries a caller-supplied shared MSGID but has not reached a HAL or become Sent.
struct PreparedTransmission {
    std::uint64_t token = 0;
    CanFrame frame;
    std::uint8_t joint_id = 0;
    std::uint64_t valid_until_us = 0;
};
// Read-only permission for one noncandidate powered slot of an aggregate frame.
// Own FD plus a new healthy disabled observation, or strict healthy EF zero
// readback, authorizes only neutral,
// independently of feedback freshness. An enabled axis requires fresh healthy
// current normal HOLD or already-sent native final-target bytes. Unsent goals,
// expired native arrival/reply windows and special/uncertain states are not carryable.
struct CarryPermit {
    bool allowed = false;
    std::array<std::uint8_t, 10> hold_slot{};
};
// One non-RT axis worker owns ALL calls and the borrowed HAL. No threads, sleep, mutex or
// blocking Receive internally. Runtime must continue Tick while a hold is required.
class Controller {
public:
    Controller(ICanDevice& can, Config config);
    bool IsConfigured() const { return configured_; }
    const Config& Configuration() const { return config_; }
    Status Enable(std::uint64_t now_us);
    // Explicit manual recovery per vendor3.3.3: ONE FC, which enables power.
    // Stale feedback may authorize only this confirmed FC, never a cached HOLD.
    // New safe enabled feedback anchors HOLD; normal Control matching stays strict.
    Status RecoverFault(std::uint64_t now_us, bool reviewed, bool confirmed,
                        const std::atomic<bool>* cancel = nullptr);
    // Explicit operator action: one FD, then a newly RECEIVED safe disabled
    // observation before normal Enable. Software reception after FD does not
    // prove bus generation after FD; MSGID 0 is never a causal FD acknowledgment.
    // No startup/automatic retry. The borrowed cancellation flag must outlive
    // this action; only it may be written by a different thread. Its final atomic
    // check admits the capture frame: a later Stop cannot retract that admitted
    // frame, even if its USB call has not begun. No physical-stop claim is made.
    Status EnableWithCapture(std::uint64_t now_us, bool reviewed, bool confirmed,
                             const std::atomic<bool>* cancel = nullptr);
    // Local cancellation only; neither sends FD nor asserts physical standstill.
    void CancelEnableCapture();
    // Two explicit user decisions required. Disable = coils open, NO mechanical brake.
    Status Disable(std::uint64_t now_us, bool reviewed, bool confirmed);
    Result<Review> ReviewTargetDeg(double goal_deg, std::uint64_t now_us);
    Status SetTargetDeg(double goal_deg, std::uint64_t now_us);
    Status SetSpeedDegS(double speed_deg_s, std::uint64_t now_us);
    Status Stop(std::uint64_t now_us);  // persistent Kp/Kd current-position HOLD, never FD
    Status SetSoftwareZero(std::uint64_t now_us);  // session-only; does not send EF
    Status MechanicalZero(std::uint64_t now_us, bool reviewed, bool confirmed);
    // Explicitly authorizes FD (coils open, no brake) if fresh safe disabled state
    // is unavailable, then one strictly matched EF. Never enables or sends HOLD.
    Status MechanicalZeroWithCapture(std::uint64_t now_us, bool reviewed, bool confirmed,
                                     const std::atomic<bool>* cancel = nullptr);
    void CancelMechanicalZeroCapture();
    // Poll <=32 frames with Receive(0), then send <=1 frame. Does not retry uncertain writes.
    Status Tick(std::uint64_t now_us);
    // Multi-joint non-RT owner seam. One owner serializes all methods. Prepare
    // drains this joint's RX endpoint and prepares at most one slot; no Send.
    // Build the aggregate, then Admit every participating token immediately
    // before ONE physical Send and Complete with that actual HAL outcome.
    // Admission is irreversible. The owner must not cancel/Stop between an
    // admitted token and completion; another thread may only set cancellation.
    // The OWNER checks all cancellation flags and every candidate's valid_until_us
    // once at the common group admission boundary. Admit never rechecks flags:
    // cancellation after that boundary cannot split one physical frame in two.
    Status PrepareTick(std::uint64_t now_us, std::uint16_t shared_msgid, PreparedTransmission* out);
    // Pure preflight for all participants before any aggregate token is admitted.
    Status ValidatePrepared(std::uint64_t token, std::uint64_t now_us) const;
    Status AdmitPrepared(std::uint64_t token, std::uint64_t now_us);
    Status CompletePrepared(std::uint64_t token, Status actual_send_result);
    Status CancelPrepared(std::uint64_t token);
    // Host-only degree limits, fresh stationary observation required; no IO.
    Status SetRange(double minimum_deg, double maximum_deg, std::uint64_t now_us);
    // Owner-only host configuration. No IO, target change or recovery. A pending
    // normal HOLD retains its admitted bytes; only future control uses new gains.
    Status SetTuning(double kp, double kd, double torque_limit_nm, std::uint64_t now_us);
    // Owner-only, no IO or anchoring. Validate every group member before applying
    // any member. Only an explicit debug policy may change these session values.
    Status ValidateMotionMode(MotionMode mode, double speed_deg_s, double max_step_deg,
                              std::uint64_t now_us) const;
    Status SetMotionMode(MotionMode mode, double speed_deg_s, double max_step_deg,
                         std::uint64_t now_us);
    bool MotionModeHoldOnly() const;
    MotionMode CurrentMotionMode() const { return motion_mode_; }
    double StepSpeedDegS() const { return RadToDeg(active_speed_rad_s_); }
    double MaxStepDeg() const { return RadToDeg(host_max_step_rad_); }
    std::uint64_t ArrivalBudgetUs(const Review& review) const;
    State Snapshot(std::uint64_t now_us) const;
    // The owner re-reads at the common aggregate admission time. This never
    // admits a command, changes phase, extends freshness, or acknowledges carry RX.
    CarryPermit CarryAuthorization(std::uint64_t now_us) const;

private:
    enum class Mode { Idle, AwaitEnable, Hold, Move, Suspended };
    enum class Pending { None, Enable, Disable, Zero, Control, CaptureDisable };
    enum class Capture {
        None,
        QueuedDisable,
        AwaitDisabled,
        QueuedEnable,
        AwaitEnabled,
        QueuedZero,
        AwaitZero
    };
    enum class CaptureTarget { Enable, MechanicalZero };
    bool CaptureCancelled() const;
    bool ZeroCapture() const;
    bool ZeroSafe(const Feedback& feedback) const;
    void CancelCapture();
    void FinishZero(driver::Phase phase, ErrorCode error);
    Status FailCapture(ErrorCode error);
    bool Fresh(std::uint64_t now_us) const;
    bool Ready(std::uint64_t now_us) const;
    bool FeedbackSpeedAllowed(double velocity_rad_s) const;
    double PredictedTorque(double position_rad) const;
    bool TorqueAllowed(double torque_nm) const;
    bool TorqueAllowed(double torque_nm, double limit_nm) const;
    void Anchor();
    Status QueueSpecial(Special special, std::uint64_t now_us);
    Status SendFrame(CanFrame frame, Pending kind, std::uint64_t now_us);
    Status TickImpl(std::uint64_t now_us);
    void Observe(const Feedback& feedback, std::uint64_t now_us);
    void ResetStability();
    void ObserveStability(const Feedback& feedback, std::uint64_t now_us, bool normal_match,
                          bool disable_observation);
    void RetireSpecial(driver::Phase phase);
    void FinishRecovery(driver::Phase phase, ErrorCode error = ErrorCode::Ok);
    double ToMotor(double deg) const;
    double FromMotor(double rad) const;
    ICanDevice& can_;
    Config config_;
    bool configured_ = false;
    State state_;
    Mode mode_ = Mode::Idle;
    Pending pending_ = Pending::None;
    bool special_queued_ = false;
    // An FD admitted to Send has priority over later Stop/fault HOLD. Only a
    // separately requested Enable's FC admission releases this barrier. Queuing
    // and cancelling an unsent FD/FC cannot erase an earlier Unknown outcome.
    bool disable_admitted_ = false;
    // Own FD plus new healthy disabled observation, or strictly confirmed safe
    // EF zero readback, may authorize neutral carry after feedback expires.
    // Never feedback freshness, old-coordinate HOLD permission, or brake proof.
    bool disabled_carry_authorized_ = false;
    Special special_ = Special::Disable;
    std::uint16_t next_msgid_ = 1;
    std::uint64_t pending_since_us_ = 0;
    bool pending_sample_seen_ = false;
    bool pending_sample_matches_ = false;
    bool pending_sample_unsafe_ = false;
    std::uint64_t last_tx_us_ = 0;
    Capture capture_ = Capture::None;
    CaptureTarget capture_target_ = CaptureTarget::Enable;
    const std::atomic<bool>* capture_cancel_ = nullptr;
    const std::atomic<bool>* recovery_cancel_ = nullptr;
    std::uint64_t recovery_since_us_ = 0;
    std::uint64_t capture_since_us_ = 0, capture_sample_seq_ = 0;
    std::uint64_t now_us_ = 0;
    double zero_rad_ = 0;
    double setpoint_rad_ = 0;
    double goal_rad_ = 0;
    MotionMode motion_mode_ = MotionMode::NativePosition;
    double active_speed_rad_s_ = 0.1, host_max_step_rad_ = 0.001;
    double ramp_budget_rad_ = 0, prepared_old_budget_ = 0;
    double stable_position_rad_ = 0;
    PreparedTransmission prepared_{};
    Pending prepared_kind_ = Pending::None;
    bool prepared_admitted_ = false, prepared_restore_target_ = false;
    bool prepared_torque_limited_ = false;
    double prepared_requested_predicted_nm_ = 0, prepared_applied_predicted_nm_ = 0;
    std::uint64_t next_prepared_token_ = 0, prepared_us_ = 0;
    double prepared_old_setpoint_ = 0;
    Mode prepared_old_mode_ = Mode::Idle;
};
}  // namespace km3::drivers::p65max_s
