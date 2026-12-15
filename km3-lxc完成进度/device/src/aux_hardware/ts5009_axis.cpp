#include "ts5009_axis.hpp"

#include "../lift/binding.hpp"
#include "km3/clock.hpp"
#include "ts5009_36b_controller.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace km3::aux {
namespace {
namespace ts = drivers::ts5009_36b;
using driver::CompletionBasis;
using driver::FieldMask;
using driver::Phase;
using driver::Validity;
using driver::ValueField;

constexpr std::uint64_t kEncoderModulus = std::uint64_t{1} << 33;
constexpr std::uint64_t kEncoderHalf = kEncoderModulus / 2;
constexpr std::uint64_t kReleaseSettleUs = 50000;  // Same interval as the native bench.
constexpr std::uint64_t kStopObservationUs = 5000000;
constexpr std::uint32_t kMaxReplyMs = 25;
constexpr std::uint32_t kMaxNativeTolerance = 3600;
constexpr long double kRawPerMotorRev = 36000;
constexpr long double kDegreesPerMotorRev = 360;

bool Evidence(std::string_view s) noexcept {
    return s.size() <= 256 && s.find('\0') == std::string_view::npos &&
           s.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

bool VerifiedMotor(const Ts5009RuntimeOptions& o) noexcept {
    return Evidence(o.response_evidence) && Evidence(o.state_profile_evidence) &&
           Evidence(o.rx_origin_evidence);
}

std::uint64_t Gap(std::uint64_t a, std::uint64_t b) noexcept {
    return a > b ? a - b : b - a;
}

struct Calibration {
    long double mm_per_count = 0, raw_per_mm = 0;
    std::uint32_t speed_dps = 0, max_travel_raw = 0, tolerance_raw = 0;
};

std::optional<Calibration> Calibrate(const DriverInstance& d) noexcept {
    const auto& lift = d.lift_options;
    const auto& options = lift.runtime.ts5009;
    const auto& mm = lift.mm;
    const auto enabled = lift.runtime.enable_policy == LiftEnablePolicy::OnPosition;
    if (!lift.present || !lift.runtime.present || !options.present || !mm.present ||
        lift.deg.present || d.model != "ts5009_36b" || d.address < 1 || d.address > 32 ||
        !d.instance_id || !d.max_age_ms || d.max_age_ms > 60000 ||
        (lift.direction != 1 && lift.direction != -1) ||
        (options.encoder_direction != 1 && options.encoder_direction != -1) ||
        !Evidence(options.encoder_bus) || options.encoder_zero_count >= kEncoderModulus ||
        !options.encoder_max_age_ms || options.encoder_max_age_ms > 60000 ||
        !options.reply_timeout_ms || options.reply_timeout_ms > kMaxReplyMs ||
        !std::isfinite(mm.range_min) || !std::isfinite(mm.range_max) ||
        std::max(std::abs(mm.range_min), std::abs(mm.range_max)) >
            std::numeric_limits<float>::max() ||
        !std::isfinite(mm.tolerance) || mm.tolerance <= 0 || mm.range_min >= mm.range_max ||
        !std::isfinite(lift.reduction_ratio) || lift.reduction_ratio <= 0 ||
        !std::isfinite(options.travel_mm_per_output_rev) || options.travel_mm_per_output_rev <= 0 ||
        !std::isfinite(options.encoder_counts_per_output_rev) ||
        options.encoder_counts_per_output_rev <= 0 || !std::isfinite(options.speed_mm_s) ||
        options.speed_mm_s <= 0 ||
        (options.response_policy != "same_id" && options.response_policy != "offset_id") ||
        (options.motor_state_profile != "pdf_00_10" &&
         options.motor_state_profile != "firmware_20_30") ||
        (enabled && (!d.stop_policy_approved || !VerifiedMotor(options) ||
                     !Evidence(options.brake_ack_evidence) ||
                     d.completion_basis != CompletionBasis::FeedbackReached)) ||
        (!enabled && lift.runtime.enable_policy != LiftEnablePolicy::Disabled))
        return std::nullopt;
    const long double span = static_cast<long double>(mm.range_max) - mm.range_min;
    if (mm.tolerance > span)
        return std::nullopt;
    Calibration c;
    c.mm_per_count = static_cast<long double>(options.travel_mm_per_output_rev) /
                     options.encoder_counts_per_output_rev;
    c.raw_per_mm =
        kRawPerMotorRev * lift.reduction_ratio / options.travel_mm_per_output_rev * lift.direction;
    const auto speed_dps = std::floor(kDegreesPerMotorRev * lift.reduction_ratio *
                                      options.speed_mm_s / options.travel_mm_per_output_rev);
    const auto travel_raw = std::floor(span * std::abs(c.raw_per_mm));
    const auto tolerance_raw = std::floor(mm.tolerance * std::abs(c.raw_per_mm));
    if (!std::isfinite(c.mm_per_count) || c.mm_per_count <= 0 || !std::isfinite(c.raw_per_mm) ||
        c.raw_per_mm == 0 || std::abs(mm.range_min / c.mm_per_count) >= kEncoderHalf ||
        std::abs(mm.range_max / c.mm_per_count) >= kEncoderHalf ||
        span / c.mm_per_count >= kEncoderHalf || speed_dps < 1 || speed_dps > 65535 ||
        travel_raw < 1 || travel_raw > UINT32_MAX || !std::isfinite(tolerance_raw))
        return std::nullopt;
    c.speed_dps = static_cast<std::uint32_t>(speed_dps);
    c.max_travel_raw = static_cast<std::uint32_t>(travel_raw);
    c.tolerance_raw =
        static_cast<std::uint32_t>(std::min<long double>(tolerance_raw, kMaxNativeTolerance));
    return c;
}

ts::NodeConfig NativeConfig(const DriverInstance& d, const Calibration& c) {
    const auto& lift = d.lift_options;
    const auto& options = lift.runtime.ts5009;
    ts::NodeConfig n;
    n.node_id = static_cast<std::uint8_t>(d.address);
    n.reduction_ratio = lift.reduction_ratio;
    n.direction = lift.direction < 0 ? ts::Direction::Negative : ts::Direction::Positive;
    n.ratio_field_verified = n.direction_field_verified = true;
    n.travel_mm_per_output_rev = options.travel_mm_per_output_rev;
    if (VerifiedMotor(options)) {
        n.response_policy = options.response_policy == "same_id"
                                ? ts::ResponsePolicy::VerifiedSameId
                                : ts::ResponsePolicy::VerifiedOffsetId;
        n.response_evidence = options.response_evidence;
        n.motor_state_profile = options.motor_state_profile == "pdf_00_10"
                                    ? ts::MotorStateProfile::Pdf00Enabled10Disabled
                                    : ts::MotorStateProfile::Firmware20Disabled30Enabled;
        n.state_profile_evidence = options.state_profile_evidence;
        n.allow_identical_read_responses = true;
        n.rx_origin_evidence = options.rx_origin_evidence;
        n.brake_ack_contract_verified = Evidence(options.brake_ack_evidence);
        if (n.brake_ack_contract_verified)
            n.brake_ack_evidence = options.brake_ack_evidence;
    }
    n.arrival_tolerance_raw = c.tolerance_raw;
    n.jog_speed_dps = c.speed_dps;
    n.reply_timeout = std::chrono::milliseconds(options.reply_timeout_ms);
    n.max_preflight_age = std::chrono::milliseconds(d.max_age_ms);
    return n;
}

struct Position {
    EncoderReading reading;
    long double mm = 0;
};

struct Paired {
    Position external;
    std::int64_t raw = 0;
    std::uint64_t raw_us = 0;
};

std::optional<std::int32_t> Plan(const DriverInstance& d, const Calibration& c, const Paired& p,
                                 long double target) noexcept {
    const auto& mm = d.lift_options.mm;
    if (!std::isfinite(target) || target < mm.range_min || target > mm.range_max ||
        p.raw < INT32_MIN || p.raw > INT32_MAX)
        return std::nullopt;
    const auto raw_at = [&](long double pos) {
        return p.raw + (pos - p.external.mm) * c.raw_per_mm;
    };
    const auto a = raw_at(mm.range_min), b = raw_at(mm.range_max), requested = raw_at(target);
    if (requested < INT32_MIN || requested > INT32_MAX)
        return std::nullopt;
    // Round nearest within the physical interval. A requested range endpoint
    // which is between two wire values is quantized toward the allowed travel.
    const auto lower = std::max<long double>(INT32_MIN, std::ceil(std::min(a, b)));
    const auto upper = std::min<long double>(INT32_MAX, std::floor(std::max(a, b)));
    if (lower > upper)
        return std::nullopt;
    const auto rounded = std::clamp(std::round(requested), lower, upper);
    const auto displacement = rounded - p.raw;
    if (std::abs(rounded - requested) > 1 ||
        std::abs((rounded - requested) / c.raw_per_mm) > mm.tolerance ||
        std::abs(displacement) > c.max_travel_raw ||
        (displacement != 0 && (displacement > 0) != (requested > p.raw)))
        return std::nullopt;
    return static_cast<std::int32_t>(rounded);
}

bool Stationary(const ts::NodeSnapshot& n) noexcept {
    return n.status2_sample.valid && std::abs(int(n.status2.speed_dps)) <= 20;
}

bool Stable(const Calibration& c, const DriverInstance& d, const Paired& from,
            const Paired& to) noexcept {
    return std::abs(static_cast<long double>(to.raw) - from.raw) <= c.tolerance_raw &&
           std::abs(to.external.mm - from.external.mm) <= d.lift_options.mm.tolerance;
}
}  // namespace

struct Ts5009Group::Impl {
    enum class Stage { Prepare, Release, Stabilize, Run, Dispatch, Moving };
    struct AxisState {
        DriverInstance config;
        lift::MailboxBinding* mailbox = nullptr;
        Calibration calibration;
        driver::DriverSnapshot snapshot{};
        EncoderReading last_encoder;
        std::optional<Paired> anchor, preflight, release_sample;
        std::optional<lift::MailCommand> command;
        std::optional<lift::MailStop> stop;
        Stage stage = Stage::Prepare;
        std::int32_t planned_raw = 0;
        std::uint64_t published_encoder_us = 0, accepted_us = 0, released_us = 0,
                      position_sent_us = 0, stop_until_us = 0;
        ErrorCode gate_error = ErrorCode::ECommandRejected;
        std::uint16_t gate_fault = 0;
        bool attempted = false, stopping = false, stop_attempted = false, blocked = false;
        bool gate_feedback_invalid = false;
    };

    std::vector<AxisState> axes;
    EncoderReader reader;
    void* context;
    std::unique_ptr<ts::Controller> native;
    AxisState* active = nullptr;
    std::size_t next = 0;
    bool closed = false;

    Impl(ICanDevice& bus, std::vector<Axis> input, EncoderReader read, void* ctx)
        : reader(read), context(ctx) {
        if (!reader || input.empty() || bus.Capabilities().supports_fd)
            return;
        ts::ControllerConfig native_config;
        native_config.rx_origin_policy = ts::RxOriginPolicy::NoLocalTxReception;
        axes.reserve(input.size());
        for (auto& [d, mailbox] : input) {
            const auto calibrated = Calibrate(d);
            if (!mailbox || !calibrated || mailbox->Instance() != d.instance_id ||
                std::any_of(axes.begin(), axes.end(), [&](const AxisState& a) {
                    return a.config.instance_id == d.instance_id ||
                           a.config.lift_options.runtime.ts5009.encoder_bus ==
                               d.lift_options.runtime.ts5009.encoder_bus;
                }))
                return;
            const auto& binding = mailbox->Configuration();
            if (binding.position_operation != driver::Operation::SetLiftPositionMm ||
                binding.minimum != d.lift_options.mm.range_min ||
                binding.maximum != d.lift_options.mm.range_max ||
                binding.max_age_ms != d.max_age_ms ||
                binding.on_position !=
                    (d.lift_options.runtime.enable_policy == LiftEnablePolicy::OnPosition) ||
                binding.stop_policy_approved != d.stop_policy_approved)
                return;
            native_config.nodes.push_back(NativeConfig(d, *calibrated));
            AxisState axis;
            axis.config = std::move(d);
            axis.mailbox = mailbox;
            axis.calibration = *calibrated;
            auto& s = axis.snapshot;
            s.instance_id = axis.config.instance_id;
            s.max_age_ms = std::min(axis.config.max_age_ms,
                                    axis.config.lift_options.runtime.ts5009.encoder_max_age_ms);
            std::copy(binding.generation.boot.begin(), binding.generation.boot.end(),
                      s.boot_id.bytes);
            s.validity = Validity::Missing;
            s.error = ErrorCode::EDeviceOffline;
            axes.push_back(std::move(axis));
        }
        native = std::make_unique<ts::Controller>(bus, std::move(native_config), MonotonicUs, Gate,
                                                  this);
        if (!native->Validate())
            native.reset();
    }

    static std::uint8_t Id(const AxisState& a) noexcept {
        return static_cast<std::uint8_t>(a.config.address);
    }

    Result<Position> ReadEncoder(AxisState& a, std::uint16_t& fault) noexcept {
        const auto& options = a.config.lift_options.runtime.ts5009;
        const auto e = reader(context, options.encoder_bus);
        const auto now = MonotonicUs();
        fault = e.fault;
        if (e.fault)
            return Result<Position>::Err(ErrorCode::EDeviceError);
        if (e.error != ErrorCode::Ok)
            return Result<Position>::Err(e.error);
        if (!e.received_us || e.received_us > now || e.received_us < a.last_encoder.received_us ||
            (e.received_us == a.last_encoder.received_us &&
             e.total_count != a.last_encoder.total_count) ||
            e.total_count >= kEncoderModulus)
            return Result<Position>::Err(ErrorCode::EInvalidRequest);
        if (now - e.received_us > std::uint64_t(options.encoder_max_age_ms) * 1000)
            return Result<Position>::Err(ErrorCode::ECommandTimeout);
        const auto modular =
            (e.total_count + kEncoderModulus - options.encoder_zero_count) % kEncoderModulus;
        if (modular == kEncoderHalf)
            return Result<Position>::Err(ErrorCode::EDeviceError);
        const auto delta = static_cast<std::int64_t>(modular) -
                           (modular > kEncoderHalf ? std::int64_t(kEncoderModulus) : 0);
        const auto mm = delta * a.calibration.mm_per_count * options.encoder_direction;
        const auto& range = a.config.lift_options.mm;
        if (mm < range.range_min || mm > range.range_max)
            return Result<Position>::Err(ErrorCode::EDeviceError);
        a.last_encoder = e;
        return Result<Position>::Ok({e, mm});
    }

    Result<Paired> Pair(AxisState& a, const ts::NodeSnapshot& n, std::uint16_t& fault) noexcept {
        auto external = ReadEncoder(a, fault);
        if (!external)
            return Result<Paired>::Err(external.code());
        const auto now = MonotonicUs();
        const auto age = std::uint64_t(a.config.max_age_ms) * 1000;
        const auto fresh = [&](const ts::Sample& s) {
            return s.valid && s.received_mono_us && s.received_mono_us <= now &&
                   now - s.received_mono_us <= age;
        };
        if (n.isolated || n.brake_tainted || n.brake == ts::BrakeState::Unknown ||
            !n.motor_state_known || n.last_error != ErrorCode::Ok)
            return Result<Paired>::Err(n.last_error != ErrorCode::Ok ? n.last_error
                                                                     : ErrorCode::EDeviceError);
        if (!fresh(n.status1_sample) || !fresh(n.status2_sample) || !fresh(n.brake_sample) ||
            !fresh(n.multi_angle_sample))
            return Result<Paired>::Err(ErrorCode::ECommandTimeout);
        const Paired p{external.value(), n.multi_angle_raw, n.multi_angle_sample.received_mono_us};
        const auto skew = Gap(p.raw_us, p.external.reading.received_us);
        const auto& options = a.config.lift_options.runtime.ts5009;
        const auto tolerance = a.config.lift_options.mm.tolerance;
        // Pair only samples whose age and time skew bound the uncertainty
        // inside the configured position tolerance at the requested speed.
        const auto skew_mm = options.speed_mm_s * (static_cast<long double>(skew) / 1000000);
        if (p.raw_us > now || !p.raw_us || skew > std::uint64_t(a.snapshot.max_age_ms) * 1000 ||
            skew_mm > tolerance)
            return Result<Paired>::Err(ErrorCode::ECommandTimeout);
        if (a.anchor) {
            const auto& origin = *a.anchor;
            const auto motor_delta =
                (static_cast<long double>(p.raw) - origin.raw) / a.calibration.raw_per_mm;
            const auto physical_delta = p.external.mm - origin.external.mm;
            const auto origin_skew_mm =
                options.speed_mm_s *
                (static_cast<long double>(Gap(origin.raw_us, origin.external.reading.received_us)) /
                 1000000);
            if (std::abs(physical_delta - motor_delta) > tolerance + skew_mm + origin_skew_mm)
                return Result<Paired>::Err(ErrorCode::EDeviceError);
        } else {
            // The 92 offset is session-local. Never persist it or derive
            // absolute position from it. Keep this pair as a disagreement guard.
            if (!Stationary(n))
                return Result<Paired>::Err(ErrorCode::EDeviceBusy);
            a.anchor = p;
        }
        return Result<Paired>::Ok(p);
    }

    void Publish(AxisState& a, ErrorCode error, const Position* p = nullptr,
                 const ts::NodeSnapshot* n = nullptr, std::uint16_t fault = 0) {
        auto& s = a.snapshot;
        if (p && p->reading.received_us > a.published_encoder_us) {
            if (s.sample_seq == std::numeric_limits<std::uint64_t>::max()) {
                error = ErrorCode::EDeviceError;
            } else {
                a.published_encoder_us = p->reading.received_us;
                ++s.sample_seq;
                s.sample_mono_us = s.received_mono_us = p->reading.received_us;
                s.timestamp_source = driver::TimestampSource::HostReceive;
                s.measured_fields =
                    FieldMask(ValueField::PositionMm) | FieldMask(ValueField::PositionCounts);
                s.measured.position_mm = static_cast<float>(p->mm);
                s.measured.position_counts = static_cast<std::int64_t>(p->reading.total_count);
                if (n) {
                    s.sample_mono_us = std::min(
                        {s.sample_mono_us, n->status1_sample.received_mono_us,
                         n->status2_sample.received_mono_us, n->multi_angle_sample.received_mono_us,
                         n->brake_sample.received_mono_us});
                    s.received_mono_us =
                        std::max({s.received_mono_us, n->multi_angle_sample.received_mono_us,
                                  n->brake_sample.received_mono_us});
                    s.measured_fields |= FieldMask(ValueField::Enabled);
                    s.measured.enabled = n->motor_enabled;
                }
            }
        }
        const auto now = MonotonicUs();
        if (error == ErrorCode::Ok && (!s.sample_seq || now < s.sample_mono_us ||
                                       now - s.sample_mono_us > std::uint64_t(s.max_age_ms) * 1000))
            error = ErrorCode::ECommandTimeout;
        s.has_manufacturer_error = fault || (n && n->status1_sample.valid);
        s.manufacturer_error = fault ? fault : s.has_manufacturer_error ? n->status1.error : 0;
        s.error = error;
        s.validity = error == ErrorCode::Ok ? Validity::Valid
                     : !s.sample_seq        ? Validity::Missing
                     : error == ErrorCode::ECommandTimeout || error == ErrorCode::EDeviceOffline
                         ? Validity::Stale
                         : Validity::Fault;
        lift::AxisHealth h;
        h.validity = s.validity;
        h.error = s.error;
        h.ready = error == ErrorCode::Ok && !closed && !a.blocked && !a.stopping;
        h.sample_seq = s.sample_seq;
        h.sample_mono_us = s.sample_mono_us;
        h.has_manufacturer_error = s.has_manufacturer_error;
        h.manufacturer_error = s.manufacturer_error;
        a.mailbox->OwnerHealth(h);
        (void)a.mailbox->OwnerSnapshot(s);
    }

    static long double Target(const AxisState& a) noexcept {
        return a.command->command.payload.value;
    }

    bool Authorized(const AxisState& a) const noexcept {
        return !closed && a.command && !a.stopping && !a.blocked &&
               a.mailbox->Authorized(*a.command, MonotonicUs());
    }

    static ErrorCode LeaseError(const AxisState& a) noexcept {
        return a.command && MonotonicUs() >= a.command->command.deadline_mono_us
                   ? ErrorCode::ECommandTimeout
                   : ErrorCode::ECommandRejected;
    }

    static bool Gate(void* self, const ts::NodeSnapshot& n,
                     const ts::OfflineFrame& frame) noexcept {
        auto& group = *static_cast<Impl*>(self);
        auto* a = group.active;
        if (!a || Id(*a) != n.node_id || !a->preflight || !group.Authorized(*a))
            return false;
        if ((frame.bytes[0] == 0x8C && a->stage != Stage::Release) ||
            (frame.bytes[0] == 0x88 && a->stage != Stage::Run) ||
            (frame.bytes[0] == 0xA4 && a->stage != Stage::Dispatch))
            return false;
        const auto paired = group.Pair(*a, n, a->gate_fault);
        a->gate_error = paired ? ErrorCode::ECommandRejected : paired.code();
        a->gate_feedback_invalid = !paired;
        if (!paired || !Stationary(n) ||
            !Stable(a->calibration, a->config, *a->preflight, paired.value()))
            return false;
        const auto planned = Plan(a->config, a->calibration, paired.value(), Target(*a));
        if (!planned || *planned == paired.value().raw)
            return false;
        if (frame.bytes[0] == 0xA4) {
            const auto displacement = static_cast<long double>(a->planned_raw) - paired.value().raw;
            const auto projected =
                paired.value().external.mm + displacement / a->calibration.raw_per_mm;
            const auto& limits = a->config.lift_options.mm;
            if (displacement == 0 || (displacement > 0) != (*planned > paired.value().raw) ||
                std::abs(displacement) > a->calibration.max_travel_raw ||
                projected < limits.range_min || projected > limits.range_max ||
                std::abs(projected - Target(*a)) > limits.tolerance)
                return false;
        }
        if (!group.Authorized(*a))
            return false;
        a->attempted = true;
        if (frame.bytes[0] == 0xA4)
            a->position_sent_us = MonotonicUs();
        return true;
    }

    bool Event(AxisState& a, driver::CommandTicket ticket, Phase phase, ErrorCode error,
               const char* detail, CompletionBasis basis = CompletionBasis::Unconfirmed) {
        return a.mailbox->OwnerEvent(ticket, phase, error, basis, detail,
                                     a.snapshot.has_manufacturer_error,
                                     a.snapshot.manufacturer_error);
    }

    void FinishPosition(AxisState& a, ErrorCode error, const char* detail) {
        if (!a.command)
            return;
        const auto phase = error == ErrorCode::Ok ? Phase::Confirmed
                           : a.attempted          ? Phase::Unknown
                                                  : Phase::Failed;
        Event(a, a.command->ticket, phase, error, detail,
              error == ErrorCode::Ok ? CompletionBasis::FeedbackReached
                                     : CompletionBasis::Unconfirmed);
        a.command.reset();
        a.snapshot.target_fields = 0;
        if (active == &a)
            active = nullptr;
    }

    void FinishStop(AxisState& a, ErrorCode error, const char* detail) {
        if (!a.stop)
            return;
        Event(a, a.stop->ticket, error == ErrorCode::Ok ? Phase::Confirmed : Phase::Unknown, error,
              detail,
              error == ErrorCode::Ok ? CompletionBasis::FeedbackReached
                                     : CompletionBasis::Unconfirmed);
        a.stop.reset();
    }

    void BeginStop(AxisState& a, bool explicit_request) {
        a.mailbox->OwnerRevoke();
        if (!a.config.stop_policy_approved) {
            FinishStop(a, ErrorCode::ECommandRejected, "TS5009 stop policy is not approved");
            return;
        }
        const auto before = native->Snapshot(Id(a));
        if (!explicit_request && before && before.value().stop_requested &&
            before.value().automatic_brake_pending) {
            // The native travel deadline already sent 81. Adopt its ongoing
            // brake confirmation without adding a second stop or renewing it.
            if (!a.stopping) {
                a.stop_attempted = a.stopping = true;
                a.stop_until_us = MonotonicUs() + kStopObservationUs;
            }
            return;
        }
        if (!explicit_request &&
            (a.stop_attempted ||
             (before &&
              (before.value().abort_stop_sent || before.value().abort_stop_error != ErrorCode::Ok ||
               (before.value().last_error == ErrorCode::ECommandTimeout &&
                before.value().automatic_brake_confirmed))))) {
            a.blocked = a.blocked || (before && before.value().isolated);
            return;  // Preserve the native one-attempt result, even on uncertain Send.
        }
        a.stop_attempted = true;
        const auto stopped = native->RequestManagedStop(Id(a));
        if (a.stop && stopped)
            Event(a, a.stop->ticket, Phase::Sent, ErrorCode::Ok, "TS5009 stop frame sent");
        const auto state = native->Snapshot(Id(a));
        a.stopping =
            stopped && state && state.value().automatic_brake_pending && !state.value().isolated;
        if (a.stopping) {
            a.stop_until_us = MonotonicUs() + kStopObservationUs;
        } else {
            a.blocked =
                a.blocked || !stopped ||
                (state && (state.value().motion_active || (state.value().isolated && a.attempted)));
            FinishStop(a, stopped ? ErrorCode::EDeviceError : stopped.code(),
                       "TS5009 stop has no confirmed stationary/brake feedback");
        }
    }

    void DrainStops() {
        if (!native)
            return;
        for (auto& a : axes) {
            lift::MailStop stop;
            if (!a.stop && a.mailbox->OwnerTakeStop(stop)) {
                a.stop = stop;
                Event(a, stop.ticket, Phase::Accepted, ErrorCode::Ok, "TS5009 stop accepted");
                // STOP never waits for the encoder, a valid lease or position queue.
                BeginStop(a, true);
                FinishPosition(a, ErrorCode::ECommandRejected, "TS5009 position revoked by stop");
            }
            if (a.stop && MonotonicUs() >= a.stop->request.deadline_mono_us)
                FinishStop(a, ErrorCode::ECommandTimeout, "TS5009 stop feedback deadline expired");
        }
    }

    void FailPosition(AxisState& a, ErrorCode error, const char* detail) {
        DrainStops();  // A concurrent dedicated STOP takes precedence over automatic cleanup.
        if (!a.command)
            return;
        const auto state = native->Snapshot(Id(a));
        if (a.gate_feedback_invalid || (state && state.value().isolated))
            Publish(a, error, nullptr, state ? &state.value() : nullptr, a.gate_fault);
        if (a.attempted)
            BeginStop(a, false);
        if (error == ErrorCode::ECommandRejected)
            error = LeaseError(a);
        FinishPosition(a, error, detail);
    }

    Result<Paired> Observe(AxisState& a) {
        std::uint16_t fault = 0;
        if (!VerifiedMotor(a.config.lift_options.runtime.ts5009)) {
            const auto p = ReadEncoder(a, fault);
            Publish(a, p.code(), p ? &p.value() : nullptr, nullptr, fault);
            return Result<Paired>::Err(ErrorCode::ECommandRejected);
        }
        const auto update = native->Refresh(Id(a), ts::RefreshKind::Safety);
        if (!update) {
            const auto cached = native->Snapshot(Id(a));
            Publish(a, update.code(), nullptr, cached ? &cached.value() : nullptr);
            return Result<Paired>::Err(update.code());
        }
        const auto paired = Pair(a, update.value(), fault);
        Publish(a, paired.code(), paired ? &paired.value().external : nullptr, &update.value(),
                fault);
        return paired;
    }

    void ObserveStop(AxisState& a) {
        (void)Observe(a);  // Only the independent native observations prove stopping.
        const auto state = native->Snapshot(Id(a));
        if (state && state.value().automatic_brake_confirmed && !state.value().motion_active &&
            !state.value().automatic_brake_pending && Stationary(state.value())) {
            if (a.stop && MonotonicUs() < a.stop->request.deadline_mono_us)
                FinishStop(a, ErrorCode::Ok, "TS5009 stationary feedback and brake confirmed");
            a.stopping = a.blocked = false;
        } else if (!state || state.value().isolated || MonotonicUs() >= a.stop_until_us) {
            FinishStop(a, ErrorCode::ECommandTimeout, "TS5009 stop could not be confirmed");
            a.stopping = false;
            a.blocked = true;
            Publish(a, ErrorCode::EDeviceError);
        }
    }

    void StartPosition(AxisState& a, const lift::MailCommand& command) {
        a.command = command;
        a.stage = Stage::Prepare;
        a.attempted = a.stop_attempted = false;
        a.preflight.reset();
        a.release_sample.reset();
        a.accepted_us = MonotonicUs();
        a.position_sent_us = 0;
        active = &a;
        const bool accepted =
            Event(a, command.ticket, Phase::Accepted, ErrorCode::Ok, "TS5009 position accepted");
        if (!accepted || !Authorized(a))
            FinishPosition(a, LeaseError(a), "TS5009 position admission revoked");
    }

    void Advance(AxisState& a) {
        std::uint16_t fault = 0;
        const auto external = ReadEncoder(a, fault);
        if (!Authorized(a) || !external) {
            if (!external)
                Publish(a, external.code(), nullptr, nullptr, fault);
            FailPosition(a, external ? ErrorCode::ECommandRejected : external.code(),
                         "TS5009 position lost authorization or external encoder");
            return;
        }
        a.gate_error = ErrorCode::ECommandRejected;
        a.gate_fault = 0;
        a.gate_feedback_invalid = false;
        switch (a.stage) {
        case Stage::Release: {
            const auto released = native->SetBrake(Id(a), ts::BrakeState::Released);
            if (!released || released.value().confirmed_brake != ts::BrakeState::Released) {
                FailPosition(a,
                             released.code() == ErrorCode::ECommandRejected ? a.gate_error
                             : released ? ErrorCode::EDeviceError
                                        : released.code(),
                             "TS5009 brake release could not be verified");
                return;
            }
            a.released_us = MonotonicUs();
            a.stage = Stage::Stabilize;
            return;
        }
        case Stage::Run: {
            const auto run = native->Run(Id(a));
            if (!run) {
                FailPosition(a,
                             run.code() == ErrorCode::ECommandRejected ? a.gate_error : run.code(),
                             "TS5009 Run could not be verified");
                return;
            }
            a.stage = Stage::Dispatch;
            return;
        }
        case Stage::Dispatch: {
            const auto latest = native->Snapshot(Id(a));
            const auto measured =
                latest ? Pair(a, latest.value(), fault) : Result<Paired>::Err(latest.code());
            const auto planned = measured
                                     ? Plan(a.config, a.calibration, measured.value(), Target(a))
                                     : std::nullopt;
            if (!planned || *planned == measured.value().raw) {
                FailPosition(a, measured ? ErrorCode::ECommandRejected : measured.code(),
                             "TS5009 absolute wire target is not representable");
                return;
            }
            a.planned_raw = *planned;
            const auto sent = native->SubmitExternalMotion(
                Id(a), a.planned_raw, a.calibration.speed_dps, a.calibration.max_travel_raw);
            if (sent && !Event(a, a.command->ticket, Phase::Sent, ErrorCode::Ok,
                               "TS5009 position frame sent")) {
                FailPosition(a, ErrorCode::EDeviceError, "TS5009 result channel failed");
                return;
            }
            if (!sent) {
                FailPosition(
                    a, sent.code() == ErrorCode::ECommandRejected ? a.gate_error : sent.code(),
                    "TS5009 position send or response uncertain");
                return;
            }
            a.snapshot.target_fields = FieldMask(ValueField::PositionMm);
            a.snapshot.target.position_mm = static_cast<float>(Target(a));
            a.stage = Stage::Moving;
            return;
        }
        case Stage::Prepare:
        case Stage::Moving:
            break;
        case Stage::Stabilize:
            if (a.release_sample && MonotonicUs() < a.release_sample->raw_us + kReleaseSettleUs)
                return;
            break;
        }

        const auto paired = Observe(a);
        const auto state = native->Snapshot(Id(a));
        if (!paired || !state || !Authorized(a)) {
            FailPosition(a,
                         !paired  ? paired.code()
                         : !state ? state.code()
                                  : ErrorCode::ECommandRejected,
                         "TS5009 position lost paired feedback or authorization");
            return;
        }
        const auto& p = paired.value();
        const auto& n = state.value();
        const auto reached =
            std::abs(p.external.mm - Target(a)) <= a.config.lift_options.mm.tolerance;
        if (a.stage == Stage::Moving) {
            if (!n.motion_active && !n.automatic_brake_pending && n.automatic_brake_confirmed) {
                if (reached && p.external.reading.received_us > a.position_sent_us && Stationary(n))
                    FinishPosition(a, ErrorCode::Ok,
                                   "external position reached; TS5009 brake confirmed");
                else
                    FailPosition(a, ErrorCode::EDeviceError,
                                 "TS5009 settled without fresh external target feedback");
            }
            return;
        }
        if (!Stationary(n) || (a.preflight && !Stable(a.calibration, a.config, *a.preflight, p))) {
            FailPosition(a, ErrorCode::EDeviceError,
                         "TS5009 or external position moved during preflight");
            return;
        }
        if (a.stage == Stage::Prepare) {
            if (reached && n.brake == ts::BrakeState::Applied) {
                if (a.preflight && p.raw_us > a.preflight->raw_us &&
                    p.external.reading.received_us > a.preflight->external.reading.received_us &&
                    p.external.reading.received_us > a.accepted_us)
                    FinishPosition(a, ErrorCode::Ok,
                                   "fresh paired feedback already at target with brake applied");
                else if (!a.preflight)
                    a.preflight = p;
                return;
            }
            const auto planned = Plan(a.config, a.calibration, p, Target(a));
            if (!planned || *planned == p.raw) {
                FailPosition(a, ErrorCode::ECommandRejected, "TS5009 target not representable");
                return;
            }
            a.preflight = p;
            a.stage = n.brake == ts::BrakeState::Applied ? Stage::Release : Stage::Stabilize;
            a.released_us = n.brake_sample.received_mono_us;
            return;
        }
        if (n.brake != ts::BrakeState::Released) {
            FailPosition(a, ErrorCode::EDeviceError, "TS5009 brake no longer observed released");
            return;
        }
        if (p.raw_us <= a.released_us || p.external.reading.received_us <= a.released_us)
            return;
        if (!a.release_sample) {
            a.release_sample = p;
        } else if (p.raw_us - a.release_sample->raw_us >= kReleaseSettleUs &&
                   p.external.reading.received_us >
                       a.release_sample->external.reading.received_us &&
                   Stable(a.calibration, a.config, *a.release_sample, p)) {
            a.stage = n.motor_enabled ? Stage::Dispatch : Stage::Run;
        }
    }

    bool Busy() const noexcept {
        return active || std::any_of(axes.begin(), axes.end(),
                                     [](const AxisState& a) { return a.stopping || a.blocked; });
    }

    bool StopPending() const noexcept {
        return std::any_of(axes.begin(), axes.end(),
                           [](const AxisState& a) { return a.stopping; });
    }

    AxisState* NextStopObservation() {
        AxisState* first = nullptr;
        for (auto& a : axes) {
            if (!a.stopping)
                continue;
            if (!first)
                first = &a;
            const auto state = native->Snapshot(Id(a));
            if (state && state.value().motion_active && !state.value().isolated)
                return &a;  // Native prioritizes the previously moving node as well.
        }
        return first;
    }

    void Step(bool admit_motion) {
        if (!native || closed)
            return;
        DrainStops();
        if (active) {
            Advance(*active);
        } else if (auto* stopped = NextStopObservation()) {
            ObserveStop(*stopped);
        } else {
            AxisState& a = axes[next++ % axes.size()];
            (void)Observe(a);
            lift::MailCommand command;
            if (admit_motion && a.mailbox->OwnerTakeCommand(command)) {
                StartPosition(a, command);
                if (active && std::any_of(axes.begin(), axes.end(), [](const AxisState& other) {
                        return other.blocked || other.stopping;
                    }))
                    FinishPosition(a, ErrorCode::EDeviceBusy, "TS5009 bus has unresolved motion");
            }
        }
        DrainStops();
    }

    void Shutdown() {
        if (!native || closed)
            return;
        closed = true;
        DrainStops();
        for (auto& a : axes) {
            const auto state = native->Snapshot(Id(a));
            if ((a.command && a.attempted) ||
                (state && (state.value().motion_active || state.value().automatic_brake_pending)))
                BeginStop(a, false);
            FinishPosition(a, ErrorCode::EDeviceOffline, "TS5009 owner shutting down");
            FinishStop(a, ErrorCode::EDeviceOffline,
                       "TS5009 owner stopped before feedback confirmation");
            lift::MailCommand pending;
            if (a.mailbox->OwnerTakeCommand(pending)) {
                Event(a, pending.ticket, Phase::Accepted, ErrorCode::Ok, "TS5009 owner draining");
                Event(a, pending.ticket, Phase::Failed, ErrorCode::EDeviceOffline,
                      "TS5009 position not sent");
            }
            Publish(a, ErrorCode::EDeviceOffline);
        }
    }
};

Ts5009Group::Ts5009Group(ICanDevice& bus, std::vector<Axis> axes, EncoderReader reader,
                         void* context)
    : impl_(std::make_unique<Impl>(bus, std::move(axes), reader, context)) {}

Ts5009Group::~Ts5009Group() = default;

Status Ts5009Group::Validate() const noexcept {
    return impl_->native ? Status::Ok() : Status(ErrorCode::EInvalidConfig);
}

bool Ts5009Group::Busy() const noexcept {
    return impl_->Busy();
}
bool Ts5009Group::StopPending() const noexcept {
    return impl_->StopPending();
}
void Ts5009Group::DrainStops() {
    impl_->DrainStops();
}
void Ts5009Group::Step(bool admit_motion) {
    impl_->Step(admit_motion);
}
void Ts5009Group::Shutdown() {
    impl_->Shutdown();
}

}  // namespace km3::aux
