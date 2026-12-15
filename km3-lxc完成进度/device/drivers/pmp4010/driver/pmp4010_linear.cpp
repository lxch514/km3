#include "pmp4010_linear.hpp"
#include "od_access_generated.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace km3::pmp4010 {
namespace {
const od::Access* Access(const char* key) {
    for (const auto& a : od::kAccess)
        if (std::strcmp(a.key, key) == 0)
            return &a;
    return nullptr;
}
std::int32_t Signed(std::uint32_t n) {
    std::int32_t v;
    std::memcpy(&v, &n, sizeof(v));
    return v;
}
DriverConfig DriverOptions(ICanDevice& device, const LinearConfig& c) {
    DriverConfig d;
    d.logical_bus = device.LogicalName();
    d.node_count = 1;
    d.nodes[0].node_id = c.node_id;
    d.sdo_timeout_ms = c.sdo_timeout_ms;
    d.allow_fault_reset_on_enable = false;
    return d;
}
bool Same(const VelocityCalibration& a, const VelocityCalibration& b) {
    return a.encoder_increments == b.encoder_increments &&
           a.encoder_motor_revolutions == b.encoder_motor_revolutions &&
           a.gear_motor_revolutions == b.gear_motor_revolutions &&
           a.gear_output_revolutions == b.gear_output_revolutions;
}
bool Valid(const LinearConfig& c) {
    return c.node_id >= 1 && c.node_id <= 127 && std::isfinite(c.mm_per_motor_rev) &&
           c.mm_per_motor_rev > 0 && std::isfinite(c.min_mm) && std::isfinite(c.max_mm) &&
           c.min_mm < c.max_mm && (c.direction_sign == 1 || c.direction_sign == -1) &&
           c.sdo_timeout_ms > 0 && c.sdo_timeout_ms <= 5000 && c.mechanical_zero_timeout_ms > 0 &&
           c.mechanical_zero_timeout_ms <= 5000 && c.stationary_sample_ms > 0 &&
           c.stationary_sample_ms <= 1000 && c.stationary_tolerance_counts >= 0 &&
           std::isfinite(c.motion_stationary_tolerance_mm) &&
           c.motion_stationary_tolerance_mm >= 0 && c.acceleration_units_s2 > 0 &&
           std::isfinite(c.zero_stationary_tolerance_mm) && c.zero_stationary_tolerance_mm >= 0 &&
           std::isfinite(c.acceleration_mm_s2) && std::isfinite(c.deceleration_mm_s2) &&
           ((c.acceleration_mm_s2 == 0 && c.deceleration_mm_s2 == 0) ||
            (c.acceleration_mm_s2 > 0 && c.deceleration_mm_s2 > 0)) &&
           c.deceleration_units_s2 > 0 && std::isfinite(c.position_tolerance_mm) &&
           c.position_tolerance_mm > 0 && std::isfinite(c.motion_timeout_scale) &&
           c.motion_timeout_scale >= 1 && c.motion_settle_timeout_ms > 0 &&
           c.max_motion_timeout_ms >= c.motion_settle_timeout_ms &&
           (c.poll_action_policy == LinearPollActionPolicy::LegacyBench ||
            c.poll_action_policy == LinearPollActionPolicy::OwnerScheduled);
}
// Wire units are explicit here; the sole caller supplies anchor, target, speed.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
double TrajectorySeconds(std::int32_t start, std::int32_t target, std::uint32_t velocity,
                         std::uint32_t acceleration, std::uint32_t deceleration) {
    // Distance U, velocity U/s, acceleration/deceleration U/s^2. PP starts
    // stationary and ends at zero velocity; use the quantized wire values.
    const long double distance = std::abs(static_cast<std::int64_t>(target) - start);
    const long double v = velocity;
    const long double ramp = 1.0L / acceleration + 1.0L / deceleration;
    const long double ramp_distance = v * v * ramp / 2;
    return static_cast<double>(distance < ramp_distance ? std::sqrt(2 * distance / ramp) * ramp
                                                        : distance / v + v * ramp / 2);
}
}  // namespace
Result<std::uint32_t> LinearMotionTimeoutMs(double seconds, const LinearConfig& c) {
    if (!std::isfinite(seconds) || seconds < 0 || !std::isfinite(c.motion_timeout_scale) ||
        c.motion_timeout_scale < 1 || !c.motion_settle_timeout_ms ||
        c.max_motion_timeout_ms < c.motion_settle_timeout_ms)
        return Result<std::uint32_t>::Err(ErrorCode::EInvalidRequest);
    const long double budget =
        std::ceil(static_cast<long double>(seconds) * c.motion_timeout_scale * 1000) +
        c.motion_settle_timeout_ms;
    if (!std::isfinite(budget) || budget > c.max_motion_timeout_ms)
        return Result<std::uint32_t>::Err(ErrorCode::EInvalidRequest);
    return Result<std::uint32_t>::Ok(static_cast<std::uint32_t>(budget));
}
Result<double> LinearCountsPerMm(const VelocityCalibration& c, double mm) {
    if (!std::isfinite(mm) || mm <= 0 || !c.encoder_increments || !c.encoder_motor_revolutions ||
        !c.gear_motor_revolutions || !c.gear_output_revolutions)
        return Result<double>::Err(ErrorCode::EInvalidConfig);
    // E06 section 5: U/motor rev = encoder increments / encoder motor revs /
    // (gear motor revs / gear output revs). mm refers to MOTOR shaft, not output shaft.
    const long double ratio = static_cast<long double>(c.encoder_increments) *
                              c.gear_output_revolutions / c.encoder_motor_revolutions /
                              c.gear_motor_revolutions / mm;
    const double value = static_cast<double>(ratio);
    if (!std::isfinite(value) || value <= 0)
        return Result<double>::Err(ErrorCode::EInvalidConfig);
    return Result<double>::Ok(value);
}
Result<std::int32_t> LinearMmToCounts(double mm, const VelocityCalibration& c, double per_rev) {
    auto scale = LinearCountsPerMm(c, per_rev);
    if (!scale)
        return Result<std::int32_t>::Err(scale.code());
    const long double counts = std::round(static_cast<long double>(mm) * scale.value());
    if (!std::isfinite(mm) || !std::isfinite(counts) ||
        counts < std::numeric_limits<std::int32_t>::min() ||
        counts > std::numeric_limits<std::int32_t>::max())
        return Result<std::int32_t>::Err(ErrorCode::EInvalidRequest);
    return Result<std::int32_t>::Ok(static_cast<std::int32_t>(counts));
}
Result<std::uint32_t> LinearPhysicalToUnits(double value, const VelocityCalibration& c,
                                          double mm_per_rev) {
    const auto scale = LinearCountsPerMm(c, mm_per_rev);
    if (!scale) return Result<std::uint32_t>::Err(scale.code());
    // Positive physical magnitudes round to nearest raw integer, half up. A
    // sub-LSB request is not silently clamped; estimate the actual wire ramps.
    const long double raw = std::round(static_cast<long double>(value) * scale.value());
    if (!std::isfinite(value) || value <= 0 || !std::isfinite(raw) || raw < 1 ||
        raw > std::numeric_limits<std::uint32_t>::max())
        return Result<std::uint32_t>::Err(ErrorCode::EInvalidRequest);
    return Result<std::uint32_t>::Ok(static_cast<std::uint32_t>(raw));
}
LinearSession::LinearSession(ICanDevice& device, LinearConfig c)
    : transport_(device), driver_(transport_, DriverOptions(device, c)), config_(std::move(c)) {}
Status LinearSession::Finish(Status status, bool local_rejection) {
    if (!status && (status.code() == ErrorCode::ECommandTimeout ||
                    status.code() == ErrorCode::EDeviceOffline ||
                    (status.code() == ErrorCode::EDeviceError && !snapshot_.fault)))
        transport_.MarkUncertain();
    snapshot_.last_error = snapshot_.motion_timed_out ? ErrorCode::ECommandTimeout : status.code();
    snapshot_.quarantined = transport_.Uncertain() || driver_.IsQuarantined(config_.node_id);
    if (!status) {
        Invalidate();
        // A local gate rejects the command, not the last successful observation.
        // IO callers never infer this flag from a shared error code (e.g. 2002).
        // Existing uncertainty always wins; no observation or quarantine is healed.
        if (!local_rejection || snapshot_.quarantined)
            snapshot_.online = false;
    }
    // A failed observation after the motion deadline cannot prove arrival. The
    // transport guards above take effect BEFORE the single stop attempt.
    if (!status && executing_ && MonotonicUs() >= motion_deadline_us_)
        return MotionTimeout();
    return status;
}
void LinearSession::ClearMotionTimeout() noexcept {
    snapshot_.motion_timed_out = false;
    snapshot_.motion_stop_error = ErrorCode::Ok;
    snapshot_.last_error = ErrorCode::Ok;
}
void LinearSession::RequestStopAdvice(LinearStopReason reason) noexcept {
    // Latched until an explicit Stop records its outcome; a healthy/repeated
    // observation cannot lose a request before the owner schedules it. A new
    // genuine trigger may replace the previous event. There is no auto retry.
    snapshot_.stop_advice = {reason, LinearStopActionState::Requested, ErrorCode::Ok};
}
Status LinearSession::AttemptStop(LinearStopReason reason) {
    bool attempted = false;
    // docs/硬件手册/PMP4010/协议/一体化低压伺服电机CANopen通信用户手册-E06.md:10.3 表10-7
    transport_.TrackDownload(config_.node_id, 0x6040, 0, &attempted);
    const auto status = driver_.Stop(config_.node_id);
    transport_.TrackDownload(0, 0, 0, nullptr);
    snapshot_.stop_advice = {reason, attempted ? LinearStopActionState::Attempted
                                             : LinearStopActionState::NotAttempted,
                             status.code()};
    return status;
}
Status LinearSession::MotionTimeout() {
    Invalidate();
    executing_ = false;
    snapshot_.motion_timed_out = true;
    snapshot_.last_error = ErrorCode::ECommandTimeout;
    if (config_.poll_action_policy == LinearPollActionPolicy::OwnerScheduled) {
        RequestStopAdvice(LinearStopReason::MotionTimeout);
        snapshot_.quarantined = transport_.Uncertain() || driver_.IsQuarantined(config_.node_id);
        snapshot_.moving = snapshot_.velocity_units_s != 0;
        // No Stop was invoked: motion_stop_error==Ok is not action evidence.
        return Status(ErrorCode::ECommandTimeout);
    }
    // This is a host arrival deadline, not an SDO timeout. Do not quarantine a
    // healthy bus simply because the axis did not arrive. Never disable/unload.
    const bool blocked = transport_.Uncertain() || driver_.IsQuarantined(config_.node_id);
    const auto stopped = blocked ? Status(ErrorCode::EDeviceBusy)
                                : AttemptStop(LinearStopReason::MotionTimeout);
    if (blocked)
        snapshot_.stop_advice = {LinearStopReason::MotionTimeout,
                                 LinearStopActionState::NotAttempted, stopped.code()};
    snapshot_.motion_stop_error = stopped.code();
    if (!stopped) {
        if (stopped.code() == ErrorCode::ECommandTimeout ||
            stopped.code() == ErrorCode::EDeviceOffline ||
            (stopped.code() == ErrorCode::EDeviceError && !snapshot_.fault))
            transport_.MarkUncertain();
        snapshot_.online = false;
    }
    snapshot_.quarantined = transport_.Uncertain() || driver_.IsQuarantined(config_.node_id);
    snapshot_.moving = snapshot_.velocity_units_s != 0;
    return Status(ErrorCode::ECommandTimeout);
}
Result<std::uint32_t> LinearSession::Read(const char* key) {
    const auto* a = Access(key);
    if (!open_ || !a)
        return Result<std::uint32_t>::Err(ErrorCode::EInvalidConfig);
    return driver_.ReadObject(config_.node_id, a->index, a->sub);
}
Status LinearSession::Write(const char* key, std::uint32_t value) {
    const auto* a = Access(key);
    if (!open_ || !a)
        return Status(ErrorCode::EInvalidConfig);
    auto st = driver_.WriteObject(config_.node_id, a->index, a->sub, value);
    if (!st)
        return st;
    auto check = Read(key);
    return !check                   ? Status(check.code())
           : check.value() == value ? Status::Ok()
                                    : Status(ErrorCode::EDeviceError);
}
Status LinearSession::WriteTracked(const char* key, std::uint32_t value, bool* attempted) {
    if (attempted) *attempted = false;
    const auto* a = Access(key);
    if (!open_ || !a) return Status(ErrorCode::EInvalidConfig);
    transport_.TrackDownload(config_.node_id, a->index, a->sub, attempted);
    struct ClearTracker {
        LinearCanDevice& transport;
        ~ClearTracker() { transport.TrackDownload(0, 0, 0, nullptr); }
    } clear{transport_};
    return driver_.WriteObject(config_.node_id, a->index, a->sub, value);
}
Status LinearSession::RefreshCalibration() {
    const char* keys[] = {"encoder_increments", "encoder_motor_revolutions",
                          "gear_motor_revolutions", "gear_output_revolutions"};
    std::uint32_t v[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        auto r = Read(keys[i]);
        if (!r)
            return Status(r.code());
        v[i] = r.value();
    }
    calibration_ = {v[0], v[1], v[2], v[3]};
    const auto scale = LinearCountsPerMm(calibration_, config_.mm_per_motor_rev);
    return scale ? Status::Ok() : Status(scale.code());
}
Status LinearSession::Open() {
    if (ControlsFrozen()) return Finish(Status(ErrorCode::ECommandRejected), true);
    if (executing_ || snapshot_.motion_timed_out)
        return Finish(Status(ErrorCode::ECommandRejected));
    Invalidate();
    open_ = false;
    executing_ = false;
    snapshot_ = {};
    zero_counts_ = 0;
    if (!Valid(config_))
        return Finish(Status(ErrorCode::EInvalidConfig));
    auto st = driver_.Open();
    if (!st)
        return Finish(st);
    open_ = true;
    const auto type = Read("device_type_missing");
    if (!type)
        return Finish(Status(type.code()));
    return Poll();
}
Status LinearSession::Poll() {
    return PollImpl(true);
}
Status LinearSession::PollImpl(bool report_motion_timeout, bool suppress_stop_advice) {
    auto st = RefreshCalibration();
    if (!st)
        return Finish(st);
    // The snapshot includes multiple reads; its age must cover the oldest one.
    const auto feedback_us = MonotonicUs();
    const auto sw = driver_.ReadStatusword(config_.node_id);
    if (!sw)
        return Finish(Status(sw.code()));
    const auto pos = driver_.GetActualPosition(config_.node_id);
    if (!pos)
        return Finish(Status(pos.code()));
    const auto vel = driver_.GetActualVelocity(config_.node_id);
    if (!vel)
        return Finish(Status(vel.code()));
    const auto unit = Read("velocity_feedback_unit");
    if (!unit)
        return Finish(Status(unit.code()));
    if (unit.value() > 1)
        return Finish(Status(ErrorCode::EInvalidConfig));
    const auto fault = Read("error_code_object");
    if (!fault)
        return Finish(Status(fault.code()));
    const auto active_error = Read("error_register");
    if (!active_error)
        return Finish(Status(active_error.code()));
    const auto scale = LinearCountsPerMm(calibration_, config_.mm_per_motor_rev).value();
    const bool was_fault = snapshot_.fault;
    const bool was_alarm = snapshot_.active_alarm;
    snapshot_.statusword = sw.value();
    snapshot_.fault_code = static_cast<std::uint16_t>(fault.value());
    // E06 9.1: 603F records the LAST error's low 16 bits. E06 9.2 also
    // distinguishes warning/non-fault reactions from the statusword fault bit.
    // Keep 603F visible, but only the live statusword establishes current fault.
    snapshot_.fault = canopen::Fault(sw.value()) || canopen::FaultReaction(sw.value());
    // E06 table 4-4: Warning is independent of Fault; 1001 is an RO error
    // classification register, not an independently current alarm. M26 field
    // reset readbacks cleared Warning/603F but retained 1001=0x11. Require the
    // live Warning together with 1001; keep both raw 1001 and LAST error 603F.
    snapshot_.warning = (sw.value() & 0x80u) != 0;
    snapshot_.error_register = static_cast<std::uint8_t>(active_error.value());
    snapshot_.active_alarm = snapshot_.warning && snapshot_.error_register != 0;
    snapshot_.fault_status_valid = true;
    snapshot_.enabled = canopen::StateIs(sw.value(), canopen::wire::CIA402_ENABLED);
    snapshot_.position_counts = pos.value();
    snapshot_.velocity_units_s = vel.value();
    snapshot_.position_mm =
        static_cast<double>(static_cast<std::int64_t>(pos.value()) - zero_counts_) / scale *
        config_.direction_sign;
    snapshot_.velocity_mm_s =
        unit.value() == 1 ? vel.value() / scale * config_.direction_sign
                          : vel.value() * config_.mm_per_motor_rev / 60.0 * config_.direction_sign;
    const bool within_tolerance =
        std::abs(static_cast<double>(static_cast<std::int64_t>(pos.value()) -
                                     executing_target_counts_)) /
            scale <=
        config_.position_tolerance_mm;
    if (!snapshot_.active_alarm && !snapshot_.fault && snapshot_.enabled && executing_ &&
        within_tolerance && vel.value() == 0 &&
        (sw.value() & canopen::wire::CIA402_HOMING_TARGET_REACHED))
        executing_ = false;
    snapshot_.moving = vel.value() != 0 || (snapshot_.enabled && executing_);
    snapshot_.feedback_us = feedback_us;
    snapshot_.online = true;
    if (snapshot_.active_alarm && !snapshot_.fault) {
        Invalidate();
        executing_ = false;
        // A definite device alarm is not uncertain transport. One bounded stop
        // on its rising edge, no reset/retry/enable and no fabricated Fault.
        if (!was_alarm && snapshot_.enabled && !suppress_stop_advice) {
            if (config_.poll_action_policy == LinearPollActionPolicy::OwnerScheduled)
                RequestStopAdvice(LinearStopReason::ActiveAlarm);
            else
                (void)AttemptStop(LinearStopReason::ActiveAlarm);
        }
        snapshot_.moving = vel.value() != 0;
        snapshot_.last_error = ErrorCode::ECommandRejected;
        snapshot_.quarantined = transport_.Uncertain() || driver_.IsQuarantined(config_.node_id);
        return Status(ErrorCode::ECommandRejected);
    }
    if (snapshot_.fault) {
        Invalidate();
        executing_ = false;
        // One best effort quick-stop on a newly observed fault; no retries or
        // communication recovery. The read status/fault remains visible.
        if (!was_fault && !suppress_stop_advice) {
            if (config_.poll_action_policy == LinearPollActionPolicy::OwnerScheduled)
                RequestStopAdvice(LinearStopReason::Fault);
            else
                (void)AttemptStop(LinearStopReason::Fault);
        }
        snapshot_.last_error =
            snapshot_.motion_timed_out ? ErrorCode::ECommandTimeout : ErrorCode::EDeviceError;
        snapshot_.quarantined = transport_.Uncertain() || driver_.IsQuarantined(config_.node_id);
        return Status(ErrorCode::EDeviceError);
    }
    if (executing_ && MonotonicUs() >= motion_deadline_us_) {
        const auto timed_out = MotionTimeout();
        if (report_motion_timeout)
            return timed_out;
        if (!snapshot_.online)
            return Status(snapshot_.motion_stop_error);
    }
    const auto result = Finish(Status::Ok());
    return snapshot_.motion_timed_out && report_motion_timeout ? Status(ErrorCode::ECommandTimeout)
                                                               : result;
}
double LinearSession::MotionDeadbandMm() const noexcept {
    return std::min(
        {config_.motion_stationary_tolerance_mm, 0.001, config_.position_tolerance_mm / 10.0});
}
bool LinearSession::WithinStationaryTolerance(std::int64_t delta, bool motion_preflight,
                                              bool mechanical_zero) const {
    const auto magnitude = std::abs(delta);
    const auto deadband = mechanical_zero
        ? std::min({config_.zero_stationary_tolerance_mm, 0.001, config_.position_tolerance_mm / 10})
        : motion_preflight ? MotionDeadbandMm() : 0;
    if (deadband == 0)
        return magnitude <= config_.stationary_tolerance_counts;
    const auto scale = LinearCountsPerMm(calibration_, config_.mm_per_motor_rev);
    return scale && static_cast<long double>(magnitude) / scale.value() <= deadband;
}
Status LinearSession::Stationary(bool allow_motion_timeout, bool motion_preflight,
                                 bool* local_rejection, bool mechanical_zero) {
    if (local_rejection)
        *local_rejection = false;
    snapshot_.stationary_samples = 0;
    snapshot_.stationary_delta_counts = 0;
    snapshot_.stationary_deadband_mm = mechanical_zero
        ? std::min({config_.zero_stationary_tolerance_mm, 0.001, config_.position_tolerance_mm / 10})
        : motion_preflight ? MotionDeadbandMm() : 0;
    const auto reject = [&](ErrorCode code) {
        if (local_rejection)
            *local_rejection = true;
        return Status(code);
    };
    auto st = PollImpl(false);
    if (!st)
        return snapshot_.motion_timed_out ? Status(ErrorCode::ECommandRejected) : st;
    if (snapshot_.motion_timed_out && !allow_motion_timeout)
        return reject(ErrorCode::ECommandRejected);
    snapshot_.stationary_samples = 1;
    if (executing_ || snapshot_.velocity_units_s != 0 || snapshot_.moving)
        return reject(ErrorCode::EDeviceBusy);
    const auto first = snapshot_.position_counts;
    const auto first_calibration = calibration_;
    SleepUntilMonotonic(MonotonicUs() + std::uint64_t{config_.stationary_sample_ms} * 1000u);
    st = PollImpl(false);
    if (!st)
        return snapshot_.motion_timed_out ? Status(ErrorCode::ECommandRejected) : st;
    if (snapshot_.motion_timed_out && !allow_motion_timeout)
        return reject(ErrorCode::ECommandRejected);
    snapshot_.stationary_samples = 2;
    snapshot_.stationary_delta_counts =
        static_cast<std::int64_t>(snapshot_.position_counts) - first;
    if (!Same(calibration_, first_calibration))
        return reject(ErrorCode::ECommandRejected);
    if (snapshot_.velocity_units_s != 0 ||
        !WithinStationaryTolerance(snapshot_.stationary_delta_counts, motion_preflight, mechanical_zero))
        return reject(ErrorCode::EDeviceBusy);
    const auto offset = Read("home_offset");
    if (!offset)
        return Status(offset.code());
    return offset.value() == 0 ? Status::Ok() : Status(ErrorCode::EInvalidConfig);
}
Status LinearSession::ValidatePosition(std::int32_t target, bool* local_rejection) {
    if (local_rejection)
        *local_rejection = false;
    const auto lo = Read("software_position_limit"), hi = Read("software_position_limit_max");
    if (!lo)
        return Status(lo.code());
    if (!hi)
        return Status(hi.code());
    const auto low = Signed(lo.value()), high = Signed(hi.value());
    if (low > high)
        return Status(ErrorCode::EInvalidConfig);
    if (target >= low && target <= high)
        return Status::Ok();
    if (local_rejection)
        *local_rejection = true;
    return Status(ErrorCode::EInvalidRequest);
}
Status LinearSession::Enable() {
    if (ControlsFrozen()) return Finish(Status(ErrorCode::ECommandRejected), true);
    Invalidate();
    bool local = false;
    auto st = Stationary(true, false, &local);
    if (!st)
        return Finish(st, local);
    auto mode = driver_.GetOperationMode(config_.node_id);
    if (!mode)
        return Finish(Status(mode.code()));
    if (snapshot_.enabled && mode.value() != 1)
        return Finish(Status(ErrorCode::ECommandRejected), true);
    const auto requested_mode = Read("modes_of_operation");
    if (!requested_mode)
        return Finish(Status(requested_mode.code()));
    // Quick-stop is not the disabled state required for changing 6060. Reuse
    // PP only after BOTH live requested (6060) and actual (6061) modes agree;
    // e after Stop must not write a redundant mode or silently disable the axis.
    if (mode.value() != 1 || requested_mode.value() != 1) {
        if (snapshot_.enabled)
            return Finish(Status(ErrorCode::ECommandRejected), true);
        st = driver_.SetOperationMode(config_.node_id, 1);
        if (!st)
            return Finish(st);
    }
    // Anchor the residual target BEFORE enable; no set-point edge is emitted.
    st = Write("target_position", static_cast<std::uint32_t>(snapshot_.position_counts));
    if (st)
        st = driver_.Enable(config_.node_id);
    if (!st)
        return Finish(st);
    st = PollImpl(false);
    if (st)
        ClearMotionTimeout();
    return st;
}
Status LinearSession::Stop() {
    Invalidate();
    executing_ = false;
    const auto reason = snapshot_.stop_advice.state == LinearStopActionState::Requested
                            ? snapshot_.stop_advice.reason : LinearStopReason::Explicit;
    auto st = AttemptStop(reason);
    if (!st)
        return Finish(st);
    // LegacyBench retains its original Stop->Poll action behavior. Production
    // observes fresh faults/alarms here without recursively scheduling Stop or
    // overwriting the independent actual stop-attempt result above.
    st = PollImpl(false, config_.poll_action_policy == LinearPollActionPolicy::OwnerScheduled);
    if (st)
        ClearMotionTimeout();
    return st;
}
Status LinearSession::Disable() {
    Invalidate();
    executing_ = false;
    const auto st = driver_.Disable(config_.node_id);
    return st ? Poll() : Finish(st);
}
Status LinearSession::ResetFault() {
    if (ControlsFrozen()) return Finish(Status(ErrorCode::ECommandRejected), true);
    Invalidate();
    executing_ = false;
    snapshot_.stationary_samples = 0;
    snapshot_.stationary_delta_counts = 0;
    snapshot_.stationary_deadband_mm = 0;
    // Explicit reset only. No automatic fault recovery, no re-enable.
    auto v1 = driver_.GetActualVelocity(config_.node_id);
    if (!v1)
        return Finish(Status(v1.code()));
    auto p1 = driver_.GetActualPosition(config_.node_id);
    if (!p1)
        return Finish(Status(p1.code()));
    snapshot_.stationary_samples = 1;
    SleepUntilMonotonic(MonotonicUs() + std::uint64_t{config_.stationary_sample_ms} * 1000u);
    auto v2 = driver_.GetActualVelocity(config_.node_id);
    if (!v2)
        return Finish(Status(v2.code()));
    auto p2 = driver_.GetActualPosition(config_.node_id);
    if (!p2)
        return Finish(Status(p2.code()));
    snapshot_.stationary_samples = 2;
    snapshot_.stationary_delta_counts = static_cast<std::int64_t>(p2.value()) - p1.value();
    if (v1.value() != 0 || v2.value() != 0 ||
        std::abs(static_cast<std::int64_t>(p2.value()) - p1.value()) >
            config_.stationary_tolerance_counts)
        return Finish(Status(ErrorCode::EDeviceBusy), true);
    const auto offset = Read("home_offset");
    if (!offset)
        return Finish(Status(offset.code()));
    if (offset.value() != 0)
        return Finish(Status(ErrorCode::EInvalidConfig));
    auto st = driver_.FaultReset(config_.node_id);
    if (!st)
        return Finish(st);
    st = PollImpl(false);
    if (!st)
        return st;
    // Confirm disabled/no Fault or active Warning+1001 alarm. RO 1001/603F may
    // retain prior information; a Warning with 1001=0 remains nonblocking.
    // Never write those registers, clear quarantine, or auto-enable.
    if (snapshot_.enabled || snapshot_.fault || snapshot_.active_alarm)
        return Finish(Status(ErrorCode::ECommandRejected));
    ClearMotionTimeout();
    return Finish(Status::Ok());
}
Status LinearSession::SetMechanicalZero(const std::atomic<bool>* cancel) {
    if (ControlsFrozen()) return Finish(Status(ErrorCode::ECommandRejected), true);
    snapshot_.zero_origin_confirmed = snapshot_.zero_final_readback_valid = false;
    snapshot_.zero_disabled_pp_restored = snapshot_.zero_final_within_tolerance = false;
    snapshot_.zero_post_origin_counts = snapshot_.zero_final_counts = 0;
    snapshot_.zero_final_error_mm = 0;
    snapshot_.zero_final_tolerance_mm = std::min(
        {config_.zero_stationary_tolerance_mm, 0.001, config_.position_tolerance_mm / 10});
    Invalidate();
    const auto cancelled = [&] { return cancel && cancel->load(); };
    const auto rejected = [] { return Status(ErrorCode::ECommandRejected); };
    if (cancelled())
        return Finish(rejected());
    bool local = false;
    auto st = Stationary(false, false, &local, true);
    if (!st)
        return Finish(st, local);
    const auto selected = Read("control_mode_select");
    if (!selected)
        return Finish(Status(selected.code()));
    if (selected.value() != 0)
        return Finish(Status(ErrorCode::EInvalidConfig));
    const auto original_calibration = calibration_;
    if (cancelled())
        return Finish(rejected());
    // Once HM is entered, all exits attempt ONE disabled PP restoration. A failed
    // SDO/send remains quarantined: cleanup never clears it or retries a write.
    const auto cleanup = [&](Status result) {
        if (!result && !transport_.Uncertain() && !driver_.IsQuarantined(config_.node_id))
            (void)driver_.Stop(config_.node_id);
        auto disabled = driver_.Disable(config_.node_id);
        if (disabled)
            disabled = driver_.SetOperationMode(config_.node_id, 1);
        if (!disabled)
            return Finish(result ? disabled : result);
        const auto polled = Poll();
        if (polled) {
            snapshot_.zero_final_readback_valid = true;
            snapshot_.zero_final_counts = snapshot_.position_counts;
            snapshot_.zero_final_error_mm = snapshot_.position_counts /
                LinearCountsPerMm(original_calibration, config_.mm_per_motor_rev).value() *
                config_.direction_sign;
            snapshot_.zero_disabled_pp_restored = !snapshot_.enabled &&
                canopen::Disabled(snapshot_.statusword);
        }
        if (!result)
            return Finish(result);
        if (!polled)
            return polled;
        if (!Same(calibration_, original_calibration))
            return Finish(Status(ErrorCode::EInvalidConfig));
        // The origin must first have been established by a NEW HM cycle and an
        // exact6064=0 readback. Disabling afterwards may yield bounded encoder
        // displacement. Bench-only opt-in admits that real displacement; it
        // never rewrites it to0, retries homing, or relaxes the origin evidence.
        snapshot_.zero_final_within_tolerance = snapshot_.zero_origin_confirmed &&
            (snapshot_.zero_final_tolerance_mm > 0
                 ? std::abs(snapshot_.zero_final_error_mm) <= snapshot_.zero_final_tolerance_mm
                 : snapshot_.position_counts == 0);
        if (!snapshot_.zero_disabled_pp_restored || !snapshot_.zero_final_within_tolerance ||
            snapshot_.velocity_units_s != 0)
            return Finish(Status(ErrorCode::EDeviceError));
        return Finish(Status::Ok());
    };
    st = driver_.Disable(config_.node_id);
    if (!st)
        return Finish(st);
    if (cancelled())
        return cleanup(rejected());
    st = driver_.SetOperationMode(config_.node_id, 6);
    if (!st)
        return cleanup(st);
    if (cancelled())
        return cleanup(rejected());
    // Do not reuse Home(): it accepts moving switch-search methods and cannot
    // be cancelled between its enable transitions. Only the documented 35 is
    // admitted here, with explicit write/readback before any enable/trigger.
    st = Write("homing_method", 35);
    if (!st)
        return cleanup(st);
    for (const auto transition : {0, 1, 2}) {
        if (cancelled())
            return cleanup(rejected());
        if (transition == 0)
            st = driver_.Shutdown(config_.node_id);
        else if (transition == 1)
            st = driver_.SwitchOn(config_.node_id);
        else
            st = driver_.EnableOperation(config_.node_id);
        if (!st)
            return cleanup(st);
    }
    // Refresh all preconditions immediately before the one irreversible edge.
    st = Stationary(false, false, nullptr, true);
    if (!st)
        return cleanup(st);
    if (!Same(calibration_, original_calibration))
        return cleanup(Status(ErrorCode::EInvalidConfig));
    const auto method = Read("homing_method");
    if (!method)
        return cleanup(Status(method.code()));
    if (method.value() != 35)
        return cleanup(Status(ErrorCode::EInvalidConfig));
    if (cancelled())
        return cleanup(rejected());
    // E06 §6.7.4.1: method35 current-position origin uses 6040 0x0F -> 0x1F.
    st = Write("controlword", 0x0F);
    if (!st)
        return cleanup(st);
    const auto baseline = driver_.ReadStatusword(config_.node_id);
    if (!baseline)
        return cleanup(Status(baseline.code()));
    constexpr auto complete =
        canopen::wire::CIA402_HOMING_TARGET_REACHED | canopen::wire::CIA402_HOMING_ATTAINED;
    // E06 table 6-19 defines bit12 (homing attained) independently of bit10
    // (target reached). Only a fresh bit12 low -> high proves a new cycle;
    // a bit10 transition must not make a residual bit12 count as new homing.
    // A low pre-edge baseline also admits completion before the first poll.
    bool seen_unattained = (baseline.value() & canopen::wire::CIA402_HOMING_ATTAINED) == 0;
    if (!canopen::StateIs(baseline.value(), canopen::wire::CIA402_ENABLED) ||
        (baseline.value() & canopen::wire::CIA402_HOMING_ERROR))
        return cleanup(Status(ErrorCode::EDeviceError));
    if (cancelled())
        return cleanup(rejected());
    // The old host coordinate offset is no longer valid even if acknowledgement
    // or readback of the edge is lost. Persistence requires a real power cycle;
    // E06 7.6/7.7 do not establish that 1010 saves a method35 mechanical origin.
    zero_counts_ = 0;
    snapshot_.software_zero_set = false;
    executing_ = false;
    st = Write("controlword", 0x1F);
    if (!st)
        return cleanup(st);
    const auto deadline = MonotonicUs() + std::uint64_t{config_.mechanical_zero_timeout_ms} * 1000u;
    while (MonotonicUs() < deadline) {
        if (cancelled())
            return cleanup(rejected());
        const auto sw = driver_.ReadStatusword(config_.node_id);
        if (!sw)
            return cleanup(Status(sw.code()));
        if (!canopen::StateIs(sw.value(), canopen::wire::CIA402_ENABLED) ||
            (sw.value() & canopen::wire::CIA402_HOMING_ERROR))
            return cleanup(Status(ErrorCode::EDeviceError));
        if ((sw.value() & canopen::wire::CIA402_HOMING_ATTAINED) == 0)
            seen_unattained = true;
        if (seen_unattained && (sw.value() & complete) == complete) {
            const auto position = driver_.GetActualPosition(config_.node_id);
            if (!position)
                return cleanup(Status(position.code()));
            snapshot_.zero_post_origin_counts = position.value();
            if (position.value() != 0)
                return cleanup(Status(ErrorCode::EDeviceError));
            snapshot_.zero_origin_confirmed = true;
            if (cancelled())
                return cleanup(rejected());
            return cleanup(Status::Ok());
        }
        SleepUntilMonotonic(std::min(deadline, MonotonicUs() + 1000u));
    }
    // Missing cycle evidence is unknown, including when a fast low pulse was
    // not observed. The edge may have executed; never retry or claim otherwise.
    return cleanup(Status(ErrorCode::ECommandTimeout));
}
Status LinearSession::SetSoftwareZero() {
    if (ControlsFrozen()) return Finish(Status(ErrorCode::ECommandRejected), true);
    Invalidate();
    bool local = false;
    auto st = Stationary(false, false, &local);
    if (!st)
        return Finish(st, local);
    zero_counts_ = snapshot_.position_counts;
    snapshot_.software_zero_set = true;
    snapshot_.position_mm = 0;
    return Finish(Status::Ok());
}
Status LinearSession::Configure(double value) {
    if (ControlsFrozen()) return Finish(Status(ErrorCode::ECommandRejected), true);
    Invalidate();
    if (!std::isfinite(value) || value <= 0)
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    bool local = false;
    auto st = Stationary(false, false, &local);
    if (!st)
        return Finish(st, local);
    config_.mm_per_motor_rev = value;
    zero_counts_ = 0;
    snapshot_.software_zero_set = false;
    return Poll();
}
// Ordered interval API; the strict minimum < maximum check rejects reversal.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Status LinearSession::SetRange(double minimum, double maximum) {
    if (ControlsFrozen()) return Finish(Status(ErrorCode::ECommandRejected), true);
    Invalidate();
    if (!std::isfinite(minimum) || !std::isfinite(maximum) || minimum >= maximum)
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    bool local = false;
    auto st = Stationary(false, false, &local);
    if (!st)
        return Finish(st, local);
    // Inclusion uses the same physical tolerance as arrival: encoder noise near
    // an endpoint must not prevent setting that endpoint. Keep the raw feedback
    // and configured endpoints unchanged; Review still checks exact targets.
    if (snapshot_.position_mm < minimum - config_.position_tolerance_mm ||
        snapshot_.position_mm > maximum + config_.position_tolerance_mm)
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    st = ValidatePosition(snapshot_.position_counts, &local);
    if (!st)
        return Finish(st, local);
    config_.min_mm = minimum;
    config_.max_mm = maximum;
    return Finish(Status::Ok());
}
LinearProfile LinearSession::Profile() const {
    LinearProfile p;
    p.explicit_source = profile_explicit_;
    p.generation = profile_generation_;
    const auto scale = LinearCountsPerMm(calibration_, config_.mm_per_motor_rev);
    if (!scale) return p;
    p.acceleration_units_s2 = config_.acceleration_units_s2;
    p.deceleration_units_s2 = config_.deceleration_units_s2;
    if (config_.acceleration_mm_s2 > 0) {
        const auto a = LinearPhysicalToUnits(config_.acceleration_mm_s2, calibration_, config_.mm_per_motor_rev);
        const auto d = LinearPhysicalToUnits(config_.deceleration_mm_s2, calibration_, config_.mm_per_motor_rev);
        if (!a || !d) return p;
        p.acceleration_units_s2 = a.value(); p.deceleration_units_s2 = d.value();
    }
    p.acceleration_mm_s2 = p.acceleration_units_s2 / scale.value();
    p.deceleration_mm_s2 = p.deceleration_units_s2 / scale.value();
    p.calibration_valid = true;
    return p;
}
Status LinearSession::SetProfile(double acceleration, double deceleration) {
    if (ControlsFrozen() || executing_) return Finish(Status(ErrorCode::ECommandRejected), true);
    if (!std::isfinite(acceleration) || acceleration <= 0 || !std::isfinite(deceleration) || deceleration <= 0)
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    // Software-only configuration. Fresh calibration/drive ceilings are checked
    // in Review and again at Execute, never inferred from this cached conversion.
    if (!LinearPhysicalToUnits(acceleration, calibration_, config_.mm_per_motor_rev) ||
        !LinearPhysicalToUnits(deceleration, calibration_, config_.mm_per_motor_rev))
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    Invalidate();
    config_.acceleration_mm_s2 = acceleration;
    config_.deceleration_mm_s2 = deceleration;
    profile_explicit_ = true;
    ++profile_generation_;
    return Finish(Status::Ok());
}
Status LinearSession::ConfigureNodeId(unsigned new_id, const std::atomic<bool>* cancel) {
    Invalidate();
    if (ControlsFrozen() || new_id < 1 || new_id > 127 || new_id == config_.node_id)
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    node_id_operation_ = {};
    auto& op = node_id_operation_;
    op.active = true; op.stage = 2; op.old_id = config_.node_id; op.new_id = new_id;
    op.started_us = MonotonicUs();
    const auto cancelled = [&] { return cancel && cancel->load(); };
    const auto finish = [&](Status st, bool local = false) {
        op.active = false; op.stage = 6; op.error = st.code(); op.completed_us = MonotonicUs();
        op.phase = st ? 2u : op.id_write_attempted ? 4u : 3u;
        return Finish(st, local);
    };
    if (cancelled()) return finish(Status(ErrorCode::ECommandRejected), true);
    bool local = false;
    auto st = Stationary(false, false, &local);
    if (!st) return finish(st, local);
    if (snapshot_.enabled || !canopen::Disabled(snapshot_.statusword))
        return finish(Status(ErrorCode::ECommandRejected), true);
    const auto identity = Read("device_type_missing");
    if (!identity) return finish(Status(identity.code()));
    if ((identity.value() & 0xffffu) != 402u)
        return finish(Status(ErrorCode::EInvalidConfig), true);
    const auto old_id = Read("node_id_object");
    if (!old_id) return finish(Status(old_id.code()));
    if (old_id.value() != config_.node_id)
        return finish(Status(ErrorCode::EInvalidConfig), true);
    const auto capability = Read("store_parameters");
    if (!capability) return finish(Status(capability.code()));
    if (capability.value() != 1) return finish(Status(ErrorCode::EInvalidConfig), true);
    if (cancelled()) return finish(Status(ErrorCode::ECommandRejected), true);
    op.stage = 3;
    st = WriteTracked("node_id_object", new_id, &op.id_write_attempted);
    // Even a failed download can have changed RAM. No later normal control or
    // parameter write is allowed through this session; stop/disable/read remain.
    op.controls_frozen = op.id_write_attempted;
    op.id_write_ack = st.ok();
    if (!st) return finish(st);
    op.stage = 4;
    const auto readback = Read("node_id_object");
    if (!readback) return finish(Status(readback.code()));
    if (readback.value() != new_id) return finish(Status(ErrorCode::EDeviceError));
    op.id_readback_confirmed = true;
    if (cancelled()) return finish(Status(ErrorCode::ECommandRejected), true);
    op.stage = 5;
    st = WriteTracked("store_parameters", 0x65766173u, &op.save_attempted);
    op.save_ack = st.ok();
    if (!st) return finish(st);
    const auto saved = Read("store_parameters");
    if (!saved) return finish(Status(saved.code()));
    op.save_readback_valid = true; op.save_readback_value = saved.value();
    // E06's "returns1" is ambiguous between capability and completion. Retain
    // the raw observation; NEVER infer persistent storage from readback1.
    return finish(Status::Ok());
}
Result<LinearReview> LinearSession::Review(double target, bool relative, double speed) {
    Invalidate();
    if (ControlsFrozen()) return Result<LinearReview>::Err(ErrorCode::ECommandRejected);
    bool local = false;
    auto st = Stationary(false, true, &local);
    const auto fail = [&](ErrorCode code, bool local_rejection = true) {
        (void)Finish(Status(code), local_rejection);
        return Result<LinearReview>::Err(code);
    };
    if (!st)
        return fail(st.code(), local);
    if (!std::isfinite(target) || !std::isfinite(speed) || speed <= 0)
        return fail(ErrorCode::EInvalidRequest);
    if (relative)
        target += snapshot_.position_mm;
    if (!std::isfinite(target) || target < config_.min_mm || target > config_.max_mm)
        return fail(ErrorCode::EInvalidRequest);
    auto delta =
        LinearMmToCounts(target * config_.direction_sign, calibration_, config_.mm_per_motor_rev);
    if (!delta)
        return fail(delta.code());
    const auto raw = static_cast<std::int64_t>(delta.value()) + zero_counts_;
    if (raw < std::numeric_limits<std::int32_t>::min() ||
        raw > std::numeric_limits<std::int32_t>::max())
        return fail(ErrorCode::EInvalidRequest);
    const auto count = static_cast<std::int32_t>(raw);
    st = ValidatePosition(count, &local);
    if (!st)
        return fail(st.code(), local);
    const auto velocity = LinearMmToCounts(speed, calibration_, config_.mm_per_motor_rev);
    if (!velocity || velocity.value() <= 0)
        return fail(ErrorCode::EInvalidRequest);
    auto max_u = Read("max_velocity"), max_rpm = Read("max_motor_speed");
    if (!max_u)
        return fail(max_u.code(), false);
    if (!max_rpm)
        return fail(max_rpm.code(), false);
    if (static_cast<std::uint32_t>(velocity.value()) > max_u.value() ||
        UserVelocityWithinRpmLimit(velocity.value(), calibration_, max_rpm.value()) !=
            VelocityError::Ok)
        return fail(ErrorCode::EInvalidRequest);
    const auto profile = Profile();
    if (!profile.calibration_valid) return fail(ErrorCode::EInvalidRequest);
    auto max_a = Read("max_profile_acceleration"), max_d = Read("max_deceleration");
    if (!max_a) return fail(max_a.code(), false);
    if (!max_d) return fail(max_d.code(), false);
    if (profile.acceleration_units_s2 > max_a.value() ||
        profile.deceleration_units_s2 > max_d.value()) return fail(ErrorCode::EInvalidRequest);
    // E06 table4-6: explicit QuickStop uses either 6084 or6085 depending
    // on605A. Observe it for diagnosis, but never rewrite a stop policy or
    // claim the PP endpoint ramp also configures every stop action.
    snapshot_.quick_stop_diagnostics_valid = false;
    const auto stop_option = Read("quick_stop_option");
    if (!stop_option) return fail(stop_option.code(), false);
    const auto stop_deceleration = Read("quick_stop_deceleration");
    if (!stop_deceleration) return fail(stop_deceleration.code(), false);
    snapshot_.quick_stop_option_raw = stop_option.value();
    snapshot_.quick_stop_deceleration_units_s2 = stop_deceleration.value();
    snapshot_.quick_stop_diagnostics_valid = true;
    const auto seconds = TrajectorySeconds(snapshot_.position_counts, count,
        static_cast<std::uint32_t>(velocity.value()), profile.acceleration_units_s2,
        profile.deceleration_units_s2);
    const auto budget = LinearMotionTimeoutMs(seconds, config_);
    if (!budget)
        return fail(budget.code());
    if (++next_token_ == 0)
        ++next_token_;
    pending_ = {next_token_,
                target,
                speed,
                seconds,
                count,
                snapshot_.position_counts,
                static_cast<std::uint32_t>(velocity.value()),
                budget.value()};
    pending_.acceleration_units_s2 = profile.acceleration_units_s2;
    pending_.deceleration_units_s2 = profile.deceleration_units_s2;
    pending_.acceleration_mm_s2 = profile.acceleration_mm_s2;
    pending_.deceleration_mm_s2 = profile.deceleration_mm_s2;
    pending_.trapezoid = config_.acceleration_mm_s2 > 0;
    reviewed_calibration_ = calibration_;
    return Result<LinearReview>::Ok(pending_);
}
Status LinearSession::Execute(const LinearReview& review) {
    const auto saved = pending_;
    Invalidate();
    if (ControlsFrozen() || !saved.token || review.token != saved.token ||
        review.acceleration_units_s2 != saved.acceleration_units_s2 ||
        review.deceleration_units_s2 != saved.deceleration_units_s2 ||
        review.acceleration_mm_s2 != saved.acceleration_mm_s2 ||
        review.deceleration_mm_s2 != saved.deceleration_mm_s2 || review.trapezoid != saved.trapezoid ||
        review.target_counts != saved.target_counts ||
        review.anchor_counts != saved.anchor_counts ||
        review.profile_velocity != saved.profile_velocity || review.target_mm != saved.target_mm ||
        review.speed_mm_s != saved.speed_mm_s ||
        review.estimated_seconds != saved.estimated_seconds ||
        review.motion_timeout_ms != saved.motion_timeout_ms)
        return Finish(Status(ErrorCode::ECommandRejected), true);
    bool local = false;
    auto st = Stationary(false, true, &local);
    if (!st)
        return Finish(st, local);
    if (!Same(calibration_, reviewed_calibration_) ||
        !WithinStationaryTolerance(
            static_cast<std::int64_t>(snapshot_.position_counts) - saved.anchor_counts, true))
        return Finish(Status(ErrorCode::ECommandRejected), true);
    st = ValidatePosition(saved.target_counts, &local);
    if (!st)
        return Finish(st, local);
    // Validate current stop-effective profile ceilings, not hand-book defaults.
    auto max_u = Read("max_velocity"), max_rpm = Read("max_motor_speed");
    auto max_a = Read("max_profile_acceleration"), max_d = Read("max_deceleration");
    if (!max_u)
        return Finish(Status(max_u.code()));
    if (!max_rpm)
        return Finish(Status(max_rpm.code()));
    if (!max_a)
        return Finish(Status(max_a.code()));
    if (!max_d)
        return Finish(Status(max_d.code()));
    if (saved.profile_velocity > max_u.value() || saved.acceleration_units_s2 > max_a.value() ||
        saved.deceleration_units_s2 > max_d.value() ||
        UserVelocityWithinRpmLimit(static_cast<std::int32_t>(saved.profile_velocity), calibration_,
                                   max_rpm.value()) != VelocityError::Ok)
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    auto mode = driver_.GetOperationMode(config_.node_id);
    if (!mode)
        return Finish(Status(mode.code()));
    if (!snapshot_.enabled || mode.value() != 1)
        return Finish(Status(ErrorCode::ECommandRejected), true);
    // Explicit physical profile uses the documented constant-acceleration
    // planner. Never estimate a 0.5 s ramp while leaving an unknown S-curve.
    // Read before writing and verify after; no jerk/Stop policy is altered.
    if (saved.trapezoid) {
        const auto shape = Read("profile_ramp_type");
        if (!shape) return Finish(Status(shape.code()));
        st = Write("profile_ramp_type", 0);
        if (!st) return Finish(st);
    }
    for (const auto& setting : {std::pair<const char*, std::uint32_t>{"profile_end_velocity", 0},
                                {"profile_velocity", saved.profile_velocity},
                                {"profile_acceleration", saved.acceleration_units_s2},
                                {"profile_deceleration", saved.deceleration_units_s2}}) {
        st = Write(setting.first, setting.second);
        if (!st)
            return Finish(st);
    }
    const auto start_us = MonotonicUs();
    const auto duration_us = std::uint64_t{saved.motion_timeout_ms} * 1000u;
    if (!duration_us || duration_us > std::numeric_limits<std::uint64_t>::max() - start_us)
        return Finish(Status(ErrorCode::EInvalidRequest), true);
    st = driver_.MoveTo(config_.node_id, saved.target_counts);
    if (st) {
        executing_target_counts_ = saved.target_counts;
        executing_ = true;
        snapshot_.moving = true;
        motion_deadline_us_ = start_us + duration_us;
    }
    return Finish(st);
}
}  // namespace km3::pmp4010
