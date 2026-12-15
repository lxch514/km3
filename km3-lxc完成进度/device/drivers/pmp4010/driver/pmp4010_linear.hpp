#pragma once
// One PMMP4010B linear PP session. Non-RT owner only, no concurrent calls.
// A shared physical bus must serialize all node sessions through one owner.
// Calls have bounded SDO budgets; no thread, mutex, NMT, or cross-axis wait here.
#include "pmp4010_driver.hpp"
#include <atomic>
#include <type_traits>

namespace km3::pmp4010 {
enum class LinearPollActionPolicy : std::uint8_t { LegacyBench, OwnerScheduled };
enum class LinearStopReason : std::uint8_t { None, ActiveAlarm, Fault, MotionTimeout, Explicit };
enum class LinearStopActionState : std::uint8_t { None, Requested, NotAttempted, Attempted };
// Single-owner, bounded diagnostics, not a hardware authorization or a C ABI.
// Requested has NO action outcome: its default Ok must never mean "stopped".
// NotAttempted/Attempted have a valid action_error from native Stop. Attempted
// means the actual HAL Send boundary was crossed, including a failed send that
// may have arrived. Attempted+Ok is native quick-stop feedback, not mechanical
// safety proof. Enable's lower-driver CleanupStop is outside this advice.
struct LinearStopAdvice {
    LinearStopReason reason = LinearStopReason::None;
    LinearStopActionState state = LinearStopActionState::None;
    ErrorCode action_error = ErrorCode::Ok;
};
static_assert(std::is_trivially_copyable_v<LinearStopAdvice> &&
              std::is_standard_layout_v<LinearStopAdvice>);
struct LinearConfig {
    std::uint8_t node_id = 1;                  // User-confirmed M13 node, configurable.
    double mm_per_motor_rev = 4.0;             // User 2026-10-19; NOT physically calibrated.
    double min_mm = -1000.0, max_mm = 1000.0;  // explicit host travel policy
    std::int8_t direction_sign = 1;
    std::uint32_t sdo_timeout_ms = 50;
    std::uint32_t stationary_sample_ms = 10;
    std::uint32_t mechanical_zero_timeout_ms = 1000;  // method35 only, no search motion
    std::int32_t stationary_tolerance_counts = 1;
    // Opt-in bench policy for ordinary Review/Execute only. Zero has its own
    // explicit policy below. Effective physical deadband is capped at 0.001 mm
    // and position_tolerance_mm / 10, using each fresh live calibration.
    double motion_stationary_tolerance_mm = 0;
    // Explicit bench opt-in for method35 ONLY; all other strict actions retain
    // stationary_tolerance_counts. Capped at .001 mm and position tolerance/10.
    // After an exact origin readback, this also bounds the final disabled-PP
    // displacement; default0 still requires final position exactly0.
    double zero_stationary_tolerance_mm = 0;
    std::uint32_t acceleration_units_s2 = 10000;
    std::uint32_t deceleration_units_s2 = 10000;
    // 0/0 preserves legacy raw-unit policy and existing shape. Positive values
    // select physical ramps and explicit E06 trapezoid6086=0 at Execute only.
    double acceleration_mm_s2 = 0, deceleration_mm_s2 = 0;
    double position_tolerance_mm = 0.01;
    // Host policy, not manufacturer limits. Reject trajectories exceeding max;
    // never truncate a slow, legitimate trajectory to a shorter deadline.
    double motion_timeout_scale = 2.0;
    std::uint32_t motion_settle_timeout_ms = 2000;
    std::uint32_t max_motion_timeout_ms = 600000;  // 10 min host ceiling permits slow bench moves.
    // Production must explicitly choose OwnerScheduled: Open/Poll only observe
    // and latch advice; the caller separately authorizes and schedules Stop.
    LinearPollActionPolicy poll_action_policy = LinearPollActionPolicy::LegacyBench;
};
struct LinearSnapshot {
    bool online = false, enabled = false, fault = false, moving = false;
    bool quarantined = false, software_zero_set = false;
    bool warning = false, active_alarm = false, fault_status_valid = false;
    std::uint8_t error_register = 0;
    std::uint16_t statusword = 0, fault_code = 0;
    std::int32_t position_counts = 0, velocity_units_s = 0;
    // Owner-only diagnostics; not part of any C ABI. Zero deadband means the
    // strict count policy. Frames retain the original position/velocity reads.
    std::int64_t stationary_delta_counts = 0;
    unsigned stationary_samples = 0;
    double stationary_deadband_mm = 0;
    double position_mm = 0, velocity_mm_s = 0;
    std::uint64_t feedback_us = 0;
    ErrorCode last_error = ErrorCode::Ok;
    bool motion_timed_out = false;
    ErrorCode motion_stop_error = ErrorCode::Ok;
    // Captured during Review only, never added to the periodic Poll cost.
    bool quick_stop_diagnostics_valid = false;
    std::uint32_t quick_stop_option_raw = 0, quick_stop_deceleration_units_s2 = 0;
    // Retained owner-only method35 evidence; never rewrite actual position to0.
    bool zero_origin_confirmed = false, zero_final_readback_valid = false;
    bool zero_disabled_pp_restored = false, zero_final_within_tolerance = false;
    std::int32_t zero_post_origin_counts = 0, zero_final_counts = 0;
    double zero_final_error_mm = 0, zero_final_tolerance_mm = 0;
    LinearStopAdvice stop_advice{};
};
struct LinearReview {
    std::uint64_t token = 0;
    double target_mm = 0, speed_mm_s = 0, estimated_seconds = 0;
    std::int32_t target_counts = 0, anchor_counts = 0;
    std::uint32_t profile_velocity = 0;
    std::uint32_t motion_timeout_ms = 0;
    std::uint32_t acceleration_units_s2 = 0, deceleration_units_s2 = 0;
    double acceleration_mm_s2 = 0, deceleration_mm_s2 = 0;
    bool trapezoid = false;
};
struct LinearProfile {
    double acceleration_mm_s2 = 0, deceleration_mm_s2 = 0;
    std::uint32_t acceleration_units_s2 = 0, deceleration_units_s2 = 0;
    bool calibration_valid = false, explicit_source = false;
    std::uint64_t generation = 0;
};
// Retains physical-command truth independently from subsequent stop/poll.
// Save ACK and 1010 capability readback NEVER prove persistent storage.
struct LinearNodeIdOperation {
    bool active = false, id_write_attempted = false, id_write_ack = false;
    bool id_readback_confirmed = false, save_attempted = false, save_ack = false;
    bool save_readback_valid = false, controls_frozen = false;
    unsigned stage = 0, phase = 0, old_id = 0, new_id = 0;
    std::uint32_t save_readback_value = 0;
    ErrorCode error = ErrorCode::Ok;
    std::uint64_t started_us = 0, completed_us = 0;
};
// Pure conversions use LIVE 608F/6091 values, never the historical 131072 default.
Result<double> LinearCountsPerMm(const VelocityCalibration&, double mm_per_motor_rev);
Result<std::int32_t> LinearMmToCounts(double mm, const VelocityCalibration&,
                                      double mm_per_motor_rev);
Result<std::uint32_t> LinearMotionTimeoutMs(double estimated_seconds, const LinearConfig&);
Result<std::uint32_t> LinearPhysicalToUnits(double value, const VelocityCalibration&, double mm_per_rev);
// A failed send may already have reached the bus. Block later sends, including
// lower-level cleanup, until this session is destroyed and external recovery is
// established by the operator. This is transport uncertainty, not OD verification.
class LinearCanDevice final : public ICanDevice {
public:
    explicit LinearCanDevice(ICanDevice& device) : device_(device) {}
    bool Uncertain() const noexcept { return uncertain_; }
    void MarkUncertain() noexcept { uncertain_ = true; }
    void TrackDownload(std::uint8_t node, std::uint16_t index, std::uint8_t sub, bool* attempted) noexcept {
        tracked_node_ = node; tracked_index_ = index; tracked_sub_ = sub; attempted_ = attempted;
        if (attempted_) *attempted_ = false;
    }
    CanBackend Backend() const noexcept override { return device_.Backend(); }
    CanCapabilities Capabilities() const override { return device_.Capabilities(); }
    const std::string& LogicalName() const noexcept override { return device_.LogicalName(); }
    Status Open() noexcept override { return Status(ErrorCode::ECommandRejected); }
    Status Close() noexcept override { return Status(ErrorCode::ECommandRejected); }
    bool IsOpen() const noexcept override { return device_.IsOpen(); }
    DeviceStatus StatusOf() const override { return device_.StatusOf(); }
    Status SetFilters(const std::vector<CanFilter>&) override {
        return Status(ErrorCode::ECommandRejected);
    }
    CanBusStats Stats() const override { return device_.Stats(); }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& frame) noexcept override {
        if (uncertain_)
            return Status(ErrorCode::EDeviceBusy);
        // Begin()/drain/deadline failures before this exact download are NOT
        // wire attempts. Mark immediately before the actual HAL Send boundary,
        // including failed sends that may already have reached the bus.
        if (attempted_ && frame.id == 0x600u + tracked_node_ && frame.dlc == 8 &&
            !frame.extended && !frame.remote && !frame.fd && (frame.data[0] & 0xe0u) == 0x20u &&
            static_cast<std::uint16_t>(frame.data[1] | (std::uint16_t{frame.data[2]} << 8)) == tracked_index_ &&
            frame.data[3] == tracked_sub_) *attempted_ = true;
        const auto status = device_.Send(frame);
        if (!status)
            uncertain_ = true;
        return status;
    }
    Result<CanFrame> Receive(int timeout) override {
        if (uncertain_)
            return Result<CanFrame>::Err(ErrorCode::EDeviceBusy);
        auto result = device_.Receive(timeout);
        if (!result && result.code() != ErrorCode::ECommandTimeout)
            uncertain_ = true;
        return result;
    }

private:
    ICanDevice& device_;
    bool uncertain_ = false;
    bool* attempted_ = nullptr;
    std::uint8_t tracked_node_ = 0, tracked_sub_ = 0;
    std::uint16_t tracked_index_ = 0;
};
class LinearSession {
public:
    LinearSession(ICanDevice&, LinearConfig);
    Status Open();        // no enable/motion/NMT; reads 1000 + live state
    Status Poll();        // read snapshot; failure invalidates review
    // Explicit action; failed lower-driver enable may CleanupStop. Production
    // on_position MUST have approved stop policy BEFORE invoking Enable, even
    // with OwnerScheduled. Observation policy never grants action permission.
    Status Enable();      // stationary, 607C=0, PP; NO implicit fault reset
    Status Stop();        // quick stop, independent of review/state sampling
    Status Disable();     // UI must obtain its separate confirmation
    Status ResetFault();  // bounded explicit reset; never auto retry/recover
    // E06 6.7.4.1 method35, current position only. Never saves parameters.
    // Cancellation is sampled between bounded SDO calls; no implicit fault reset.
    Status SetMechanicalZero(const std::atomic<bool>* cancel = nullptr);
    Status SetProfile(double acceleration_mm_s2, double deceleration_mm_s2);
    LinearProfile Profile() const;
    Status ConfigureNodeId(unsigned new_id, const std::atomic<bool>* cancel = nullptr);
    const LinearNodeIdOperation& NodeIdOperation() const noexcept { return node_id_operation_; }
    bool ControlsFrozen() const noexcept { return node_id_operation_.controls_frozen; }
    Status SetSoftwareZero();                   // session-only, requires stationary; no OD writes
    Status Configure(double mm_per_motor_rev);  // stationary; invalidates review + zero
    Status
    SetRange(double min_mm,
             double max_mm);  // session only; stationary/current position inside; no OD writes
    Result<LinearReview> Review(double target_mm, bool relative, double speed_mm_s);
    Status Execute(const LinearReview&);  // consume once, revalidate, start PP; no arrival wait
    const LinearSnapshot& Snapshot() const noexcept { return snapshot_; }
    const LinearConfig& Config() const noexcept { return config_; }
    VelocityCalibration Calibration() const noexcept { return calibration_; }

private:
    Result<std::uint32_t> Read(const char*);
    Status Write(const char*, std::uint32_t);
    Status WriteTracked(const char*, std::uint32_t, bool* attempted);
    Status RefreshCalibration();
    Status PollImpl(bool report_motion_timeout, bool suppress_stop_advice = false);
    void RequestStopAdvice(LinearStopReason) noexcept;
    Status AttemptStop(LinearStopReason);
    Status Stationary(bool allow_motion_timeout = false, bool motion_preflight = false,
                      bool* local_rejection = nullptr, bool mechanical_zero = false);
    Status ValidatePosition(std::int32_t, bool* local_rejection = nullptr);
    double MotionDeadbandMm() const noexcept;
    bool WithinStationaryTolerance(std::int64_t delta, bool motion_preflight,
                                   bool mechanical_zero = false) const;
    Status Finish(Status, bool local_rejection = false);
    Status MotionTimeout();
    void ClearMotionTimeout() noexcept;
    void Invalidate() noexcept { pending_.token = 0; }
    LinearCanDevice transport_;
    Pmp4010Driver driver_;
    LinearConfig config_;
    LinearSnapshot snapshot_{};
    VelocityCalibration calibration_{};
    VelocityCalibration reviewed_calibration_{};
    LinearReview pending_{};
    std::int32_t zero_counts_ = 0, executing_target_counts_ = 0;
    bool open_ = false, executing_ = false;
    std::uint64_t next_token_ = 0;
    std::uint64_t motion_deadline_us_ = 0;
    LinearNodeIdOperation node_id_operation_{};
    std::uint64_t profile_generation_ = 1;
    bool profile_explicit_ = false;
};
}  // namespace km3::pmp4010
