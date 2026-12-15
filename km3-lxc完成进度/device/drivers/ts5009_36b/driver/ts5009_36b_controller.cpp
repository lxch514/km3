#include "ts5009_36b_controller.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>
#include <utility>

namespace km3::drivers::ts5009_36b {
namespace {
constexpr std::uint64_t kSessionBudget = 4608000;
constexpr std::uint32_t kJogLimit = 18000, kSpeedLimit = 72000;
// Release settling is an observation-only window. The count also bounds
// calls under a stalled/injected clock; each transaction retains its timeout.
constexpr unsigned kReleaseCycles = 5;
constexpr auto kReleaseInterval = std::chrono::milliseconds(50);
constexpr std::uint64_t kReleaseDeadlineUs = 1000000, kManagedStopDeadlineUs = 5000000;
constexpr std::uint64_t kGroupStopHoldUs = 200000;
constexpr int kReleaseTransientDps = 50;
constexpr std::uint32_t kReleaseTransientRaw = 100;
constexpr std::uint32_t kRequestBase =
    0x140;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
// This alternative is never trusted without field evidence in NodeConfig.
constexpr std::uint32_t kOffsetResponseBase =
    0x240;  // docs/硬件手册/TS5009-36B/协议/原厂示例及命令清单-摘录.md#motor2-cpp-id
constexpr double kIqAmpPerRaw =
    66.0 / 4096.0;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p7
constexpr double kDegreesPerRaw =
    0.01;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p17
constexpr int kTemperatureLimit = 80, kTemperatureDeltaLimit = 10;

std::uint64_t SteadyMicros() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}
constexpr std::uint32_t NodeBit(std::uint8_t id) noexcept {
    return std::uint32_t{1} << (id - 1);  // Only validated node IDs.
}
struct BusyGuard {
    explicit BusyGuard(bool& busy) : busy_(busy) { busy_ = true; }
    ~BusyGuard() { busy_ = false; }
    bool& busy_;
};
CanFrame ToCan(const OfflineFrame& f) {
    CanFrame result{};
    result.id = f.id;
    result.extended = f.extended;
    result.remote = f.remote;
    result.fd = f.fd;
    result.bitrate_switch = f.bitrate_switch;
    result.dlc = f.size;
    std::copy(f.bytes.begin(), f.bytes.end(), result.data.begin());
    return result;
}
OfflineFrame ToOffline(const CanFrame& f, std::uint8_t node_id) {
    // ID authorization is performed by the transaction layer before this pure
    // decoder normalization. The codec itself only knows the request-ID format.
    OfflineFrame result{};
    result.id = kRequestBase + node_id;
    result.extended = f.extended;
    result.remote = f.remote;
    result.fd = f.fd;
    result.bitrate_switch = f.bitrate_switch;
    result.size = f.dlc;
    std::copy_n(f.data.begin(), 8, result.bytes.begin());
    return result;
}
bool Fresh(const Sample& sample, std::uint64_t now, std::uint64_t max_age_us) {
    return sample.valid && sample.received_mono_us != 0 && now >= sample.received_mono_us &&
           now - sample.received_mono_us <= max_age_us;
}
OfflineFrame MaintenanceFrame(std::uint8_t node_id, std::uint8_t command) {
    OfflineFrame frame{};
    frame.id = kRequestBase + node_id;
    frame.size = 8;
    frame.bytes[0] = command;
    return frame;
}
std::uint64_t Distance(std::int64_t a, std::int64_t b) {
    return a >= b ? std::uint64_t(a) - std::uint64_t(b) : std::uint64_t(b) - std::uint64_t(a);
}
bool EnabledMotorState(MotorStateProfile profile, std::uint8_t state) {
    return profile == MotorStateProfile::Pdf00Enabled10Disabled ? state == 0 : state == 0x30;
}
bool KnownMotorState(MotorStateProfile profile, std::uint8_t state) {
    // PDF pair: docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p6
    // Alternate: docs/硬件手册/TS5009-36B/协议/现场固件差异补充-2026-11-17.md#mapping
    // Explicit per-node evidence; no automatic detection/union or version inference.
    return profile == MotorStateProfile::Pdf00Enabled10Disabled ? state == 0 || state == 0x10
                                                                : state == 0x20 || state == 0x30;
}
struct RawRange {
    std::int32_t minimum, maximum;
};

struct PhysicalRawBounds {
    long double minimum, maximum;
};

PhysicalRawBounds PhysicalRawInterval(const NodeConfig& c, PositionRangeMm range) noexcept {
    const long double raw_per_mm =
        36000.0L * c.reduction_ratio / c.travel_mm_per_output_rev * static_cast<int>(c.direction);
    const auto a = range.minimum * raw_per_mm, b = range.maximum * raw_per_mm;
    return {std::min(a, b), std::max(a, b)};
}

std::optional<RawRange> QuantizeRange(const NodeConfig& c, PositionRangeMm range) noexcept {
    if (!std::isfinite(range.minimum) || !std::isfinite(range.maximum) ||
        range.minimum >= range.maximum)
        return std::nullopt;
    const auto [low, high] = PhysicalRawInterval(c, range);
    if (!std::isfinite(low) || !std::isfinite(high) ||
        low < std::numeric_limits<std::int32_t>::min() ||
        high > std::numeric_limits<std::int32_t>::max())
        return std::nullopt;
    // Select only wire positions within the requested physical interval, then
    // intersect with the original configured raw limits without modifying them.
    const auto min_raw =
        std::max(static_cast<std::int32_t>(std::ceil(low)), c.soft_min_raw.value_or(INT32_MIN));
    const auto max_raw =
        std::min(static_cast<std::int32_t>(std::floor(high)), c.soft_max_raw.value_or(INT32_MAX));
    if (min_raw >= max_raw)
        return std::nullopt;
    return RawRange{min_raw, max_raw};
}

void InstallRange(NodeSnapshot& state, PositionRangeMm request, RawRange effective) noexcept {
    state.range_min_raw = effective.minimum;
    state.range_max_raw = effective.maximum;
    state.range_requested_mm = request;
}

bool WithinRange(const NodeSnapshot& state, std::int64_t position) noexcept {
    return (!state.range_min_raw || position >= *state.range_min_raw) &&
           (!state.range_max_raw || position <= *state.range_max_raw);
}

bool MeasuredPositionAllowsTarget(const NodeSnapshot& state, const NodeConfig& config,
                                  std::int64_t target, bool allow_inward_recovery) noexcept {
    const auto current = state.multi_angle_raw;
    if (!state.range_requested_mm || WithinRange(state, current))
        return true;
    // A settled axis can sit a few counts beyond an inward-quantized user
    // endpoint. Permit only a return strictly inside that edge. The original
    // raw envelope and target limits continue to be strict.
    if (!allow_inward_recovery || !state.RangeControlsTravel() ||
        (config.soft_min_raw && current < *config.soft_min_raw) ||
        (config.soft_max_raw && current > *config.soft_max_raw))
        return false;
    if (current < *state.range_min_raw)
        return target > *state.range_min_raw &&
               Distance(current, *state.range_min_raw) <= config.arrival_tolerance_raw;
    return target < *state.range_max_raw &&
           Distance(current, *state.range_max_raw) <= config.arrival_tolerance_raw;
}

// Caller checks the header, including the 0x19 local-origin exclusion.
std::optional<MechanicalZeroReplyLayout> ClassifyMechanicalZeroPayload(
    const CanFrame& frame, const NodeConfig& config, RxOriginPolicy rx_origin) {
    const auto& data = frame.data;
    // Bytes 1..7 all zero are the exact 0x19 request shape. Classify this
    // separately from V2.35: there is no verified offset in this receipt.
    if (std::all_of(data.begin() + 1, data.begin() + 8,
                    [](std::uint8_t byte) { return byte == 0; })) {
        if (frame.rx_origin == CanRxOrigin::Bus &&
            config.response_policy == ResponsePolicy::VerifiedSameId &&
            rx_origin == RxOriginPolicy::NoLocalTxReception)
            return MechanicalZeroReplyLayout::BusIdentical;
        return std::nullopt;
    }
    // V2.35 p.17: reserved bytes 1..5 are zero; offset is bytes 6..7.
    if (std::all_of(data.begin() + 1, data.begin() + 6,
                    [](std::uint8_t byte) { return byte == 0; }))
        return MechanicalZeroReplyLayout::V235;

    // Narrow match for the field capture and the OEM command-line transcript
    // (p.2). Bytes 3..5 have no verified interpretation.
    if (config.motor_state_profile == MotorStateProfile::Firmware20Disabled30Enabled &&
        config.response_policy == ResponsePolicy::VerifiedSameId &&
        rx_origin == RxOriginPolicy::NoLocalTxReception && data[1] == 0 && data[2] == 0 &&
        (data[3] == 0 || data[3] == 1) && (data[4] != 0 || data[5] != 0) &&
        data[6] == 0 && data[7] == 0)
        return MechanicalZeroReplyLayout::FieldVariant;
    return std::nullopt;
}

bool IdenticalReadAllowed(const OfflineFrame& request) {
    switch (request.bytes[0]) {
    case 0x9A:
    case 0x9C:
    case 0x90:
    case 0x92:
    case 0x94:
    case 0x30:
    case 0x33:
        return true;
    case 0x8C:
        return request.bytes[1] == 0x10;  // Read only; never a brake write.
    default:
        return false;  // A4, control ACKs and unknown-layout 37 never qualify.
    }
}
}  // namespace

Controller::Controller(ICanDevice& bus, ControllerConfig config, Clock clock)
    : Controller(bus, std::move(config), clock, nullptr, nullptr) {}

Controller::Controller(ICanDevice& bus, ControllerConfig config, Clock clock, MotionGate gate,
                       void* context)
    : bus_(bus), config_(std::move(config)), clock_(clock ? clock : SteadyMicros),
      motion_gate_(gate), gate_context_(context) {
    for (const auto& c : config_.nodes) {
        if (c.node_id == 0 || c.node_id > nodes_.size())
            continue;
        auto& node = nodes_[c.node_id - 1];
        node.present = true;
        auto& s = node.snapshot;
        s.node_id = c.node_id;
        s.role = c.role;
        s.side = c.side;
        s.reduction_ratio = c.reduction_ratio;
        s.direction = c.direction;
        s.motor_state_profile = c.motor_state_profile;
        s.ratio_field_verified = c.ratio_field_verified;
        s.direction_field_verified = c.direction_field_verified;
        s.range_min_raw = c.soft_min_raw;
        s.range_max_raw = c.soft_max_raw;
        if (c.bench_range_mm)
            if (const auto range = QuantizeRange(c, *c.bench_range_mm))
                InstallRange(s, *c.bench_range_mm, *range);
    }
}

bool Controller::MotionAllowed(const NodeState& node, const OfflineFrame& frame) const noexcept {
    return !motion_gate_ || motion_gate_(gate_context_, node.snapshot, frame);
}

Status Controller::Validate() const noexcept {
    if ((config_.rx_origin_policy != RxOriginPolicy::Unknown &&
         config_.rx_origin_policy != RxOriginPolicy::NoLocalTxReception) ||
        config_.nodes.empty() || config_.nodes.size() > nodes_.size())
        return Status(ErrorCode::EInvalidConfig);
    std::array<bool, 32> seen{};
    for (const auto& c : config_.nodes) {
        if (c.node_id == 0 || c.node_id > seen.size() || seen[c.node_id - 1])
            return Status(ErrorCode::EInvalidConfig);
        seen[c.node_id - 1] = true;
        if ((c.role != Role::Unassigned && c.role != Role::Brush && c.role != Role::Scraper) ||
            (c.side != Side::Unspecified && c.side != Side::Left && c.side != Side::Right) ||
            (c.direction != Direction::Positive && c.direction != Direction::Negative) ||
            !std::isfinite(c.reduction_ratio) || c.reduction_ratio <= 0 ||
            !std::isfinite(c.travel_mm_per_output_rev) || c.travel_mm_per_output_rev < 0.01 ||
            c.travel_mm_per_output_rev > 10000 || !std::isfinite(36000.0 * c.reduction_ratio) ||
            !std::isfinite(36028797018963968.0 / c.reduction_ratio) || c.jog_max_raw == 0 ||
            c.jog_max_raw > kJogLimit || c.arrival_tolerance_raw > 3600 ||
            c.stationary_speed_dps > 100 || c.overspeed_instant_percent < 101 ||
            c.overspeed_instant_percent > 400 || c.overspeed_sustained_percent < 100 ||
            c.overspeed_sustained_percent > c.overspeed_instant_percent ||
            c.overspeed_sustain_ms < 1 || c.overspeed_sustain_ms > 5000 ||
            c.cumulative_max_raw == 0 || c.cumulative_max_raw > kSessionBudget ||
            c.jog_speed_dps == 0 || c.jog_speed_dps > kSpeedLimit || c.jog_speed_dps > 65535 ||
            c.reply_timeout.count() <= 0 || c.reply_timeout.count() > 60000 ||
            c.max_preflight_age.count() <= 0 || c.max_preflight_age.count() > 60000 ||
            (c.soft_min_raw && c.soft_max_raw && *c.soft_min_raw >= *c.soft_max_raw))
            return Status(ErrorCode::EInvalidConfig);
        if (c.bench_range_mm && !QuantizeRange(c, *c.bench_range_mm))
            return Status(ErrorCode::EInvalidConfig);
        if ((c.motor_state_profile != MotorStateProfile::Pdf00Enabled10Disabled &&
             c.motor_state_profile != MotorStateProfile::Firmware20Disabled30Enabled) ||
            (c.motor_state_profile == MotorStateProfile::Firmware20Disabled30Enabled &&
             c.state_profile_evidence.find_first_not_of(" \t\r\n") == std::string::npos))
            return Status(ErrorCode::EInvalidConfig);
        const bool has_rx_evidence =
            c.rx_origin_evidence.find_first_not_of(" \t\r\n") != std::string::npos;
        if (c.allow_identical_read_responses != has_rx_evidence ||
            (c.allow_identical_read_responses &&
             (config_.rx_origin_policy != RxOriginPolicy::NoLocalTxReception ||
              c.response_policy == ResponsePolicy::RejectRequestId)))
            return Status(ErrorCode::EInvalidConfig);
        const bool has_brake_evidence =
            c.brake_ack_evidence.find_first_not_of(" \t\r\n") != std::string::npos;
        if (c.brake_ack_contract_verified != has_brake_evidence ||
            (c.brake_ack_contract_verified &&
             (config_.rx_origin_policy != RxOriginPolicy::NoLocalTxReception ||
              c.response_policy == ResponsePolicy::RejectRequestId)))
            return Status(ErrorCode::EInvalidConfig);
        switch (c.response_policy) {
        case ResponsePolicy::RejectRequestId:
            break;
        case ResponsePolicy::VerifiedSameId:
        case ResponsePolicy::VerifiedOffsetId:
            if (c.response_evidence.find_first_not_of(" \t\r\n") == std::string::npos)
                return Status(ErrorCode::EInvalidConfig);
            break;
        default:
            return Status(ErrorCode::EInvalidConfig);
        }
    }
    return Status::Ok();
}

Status Controller::SetRangeMm(std::uint32_t node_mask, PositionRangeMm range) {
    if (!Validate())
        return Status(ErrorCode::EInvalidConfig);
    std::uint32_t configured_mask = 0;
    for (const auto& c : config_.nodes) configured_mask |= std::uint32_t{1} << (c.node_id - 1);
    if (node_mask == 0 || (node_mask & ~configured_mask) != 0)
        return Status(ErrorCode::EInvalidRequest);
    if (busy_ || AnyMotionActive())
        return Status(ErrorCode::EDeviceBusy);
    const auto now = clock_();
    std::array<std::optional<RawRange>, 32> proposed{};
    for (const auto& c : config_.nodes) {
        const auto i = c.node_id - 1;
        if ((node_mask & (std::uint32_t{1} << i)) == 0)
            continue;
        proposed[i] = QuantizeRange(c, range);
        if (!proposed[i])
            return Status(ErrorCode::EInvalidRequest);
        const auto& node = nodes_[i];
        const auto& s = node.snapshot;
        const auto& previous = node.range_observations[0];
        const auto& latest = node.range_observations[1];
        const auto age = std::uint64_t(c.max_preflight_age.count()) * 1000;
        if (s.isolated || s.mechanical_zero_attempted || s.brake_tainted ||
            s.brake == BrakeState::Unknown || !Fresh(s.brake_sample, now, age) ||
            !ObservedSafety(node, false, false) || previous.speed_us == 0 ||
            now < previous.speed_us || now - previous.speed_us > age ||
            latest.position_us != s.multi_angle_sample.received_mono_us ||
            latest.speed_us != s.status2_sample.received_mono_us ||
            Distance(previous.position_raw, latest.position_raw) > c.arrival_tolerance_raw)
            return Status(ErrorCode::ECommandRejected);
        if (s.multi_angle_raw < proposed[i]->minimum || s.multi_angle_raw > proposed[i]->maximum ||
            previous.position_raw < proposed[i]->minimum ||
            previous.position_raw > proposed[i]->maximum)
            return Status(ErrorCode::EConfigConflict);
    }
    for (std::size_t i = 0; i < proposed.size(); ++i)
        if (proposed[i])
            InstallRange(nodes_[i].snapshot, range, *proposed[i]);
    return Status::Ok();
}

Controller::NodeState* Controller::Find(std::uint8_t id) noexcept {
    return id > 0 && id <= nodes_.size() && nodes_[id - 1].present ? &nodes_[id - 1] : nullptr;
}
const Controller::NodeState* Controller::Find(std::uint8_t id) const noexcept {
    return id > 0 && id <= nodes_.size() && nodes_[id - 1].present ? &nodes_[id - 1] : nullptr;
}
const NodeConfig& Controller::Config(std::uint8_t id) const noexcept {
    for (const auto& c : config_.nodes)
        if (c.node_id == id)
            return c;
    // Only called after successful Validate and Find.
    return config_.nodes.front();
}
Codec Controller::MakeCodec(std::uint8_t id) const {
    const auto& c = Config(id);
    const OfflineConfig codec_config{id,
                                     {{1}},
                                     id,
                                     c.reduction_ratio,
                                     static_cast<int>(c.direction),
                                     kIqAmpPerRaw,
                                     2048,
                                     7200000,
                                     std::numeric_limits<std::int32_t>::min(),
                                     std::numeric_limits<std::int32_t>::max(),
                                     65535,
                                     std::numeric_limits<std::int32_t>::max(),
                                     static_cast<std::uint32_t>(c.max_preflight_age.count())};
    return Codec(codec_config);
}

bool Controller::ResponseHeaderMatches(const CanFrame& f, const OfflineFrame& request,
                                       const NodeConfig& c) const {
    if (f.extended || f.remote || f.fd || f.bitrate_switch || f.dlc != 8 || f.id > 0x7FF ||
        f.data[0] != request.bytes[0])
        return false;
    // A host-local 0x19 frame cannot be a receipt or signal an unsupported
    // motor reply layout, even when its payload differs from the request.
    if (request.bytes[0] == 0x19 && f.rx_origin == CanRxOrigin::LocalHost)
        return false;
    std::uint32_t expected = 0;
    switch (c.response_policy) {
    case ResponsePolicy::VerifiedSameId:
        expected = request.id;
        break;
    case ResponsePolicy::VerifiedOffsetId:
        expected = kOffsetResponseBase + c.node_id;
        break;
    default:
        return false;
    }
    return f.id == expected;
}

bool Controller::ResponseValid(const CanFrame& f, const OfflineFrame& request,
                               const NodeConfig& c) const {
    if (!ResponseHeaderMatches(f, request, c))
        return false;
    if (request.bytes[0] == 0x19)
        return ClassifyMechanicalZeroPayload(f, c, config_.rx_origin_policy).has_value();
    const bool proven_origin = config_.rx_origin_policy == RxOriginPolicy::NoLocalTxReception;
    const bool brake_write_ack = request.bytes[0] == 0x8C &&
                                 (request.bytes[1] == 0 || request.bytes[1] == 1) &&
                                 c.brake_ack_contract_verified && proven_origin;
    if (std::equal(request.bytes.begin(), request.bytes.end(), f.data.begin()) &&
        !(brake_write_ack ||
          (c.allow_identical_read_responses && proven_origin && IdenticalReadAllowed(request))))
        return false;
    const auto wire = ToOffline(f, c.node_id);
    const auto codec = MakeCodec(c.node_id);
    switch (request.bytes[0]) {
    case 0x9B: {
        // V2.35 p.6: exactly Status1's layout with a different opcode. The
        // ACK is consumed but never accepted into the Status1 observation slot.
        auto status1 = wire;
        status1.bytes[0] = 0x9A;
        return codec.DecodeStatus1(status1).ok();
    }
    case 0x9A:
        return codec.DecodeStatus1(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
    case 0x9C:
    case 0xA4:
        return codec.DecodeStatus2(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p7
    case 0x8C:
        return codec.DecodeBrake(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p9
    case 0x92:
        return codec.DecodeMultiAngle(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p17
    case 0x94:
        return codec.DecodeSingleAngle(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p18
    case 0x90:
        return codec.DecodeEncoder(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p16
    case 0x30:
        return codec.DecodePid(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p14
    case 0x33:
        return codec.DecodeAcceleration(wire)
            .ok();  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p15
    case 0x37:
        return true;  // docs/硬件手册/TS5009-36B/协议/原厂示例及命令清单-摘录.md#test-txt-torque
    default:
        return false;
    }
}

void Controller::Isolate(NodeState& node, ErrorCode error, AbortReason reason) noexcept {
    auto& s = node.snapshot;
    node.overspeed_started_us.reset();
    node.overspeed_detected = false;
    node.settled_position.reset();
    node.settled_sample_us = node.settled_status2_us = 0;
    if (s.automatic_brake_pending)
        s.motion_active = true;  // The released axis may no longer be mechanically restrained.
    s.automatic_brake_pending = false;
    s.automatic_brake_confirmed = false;
    s.isolated = true;
    s.device_fault = false;
    s.last_error = error;
    s.abort_reason = reason;
    s.brake = BrakeState::Unknown;
    // Preserve raw last-good data for diagnosis; no consumer may treat it as current.
    for (auto* sample : {&s.status1_sample, &s.status2_sample, &s.encoder_sample,
                         &s.multi_angle_sample, &s.single_angle_sample, &s.brake_sample,
                         &s.pid_sample, &s.acceleration_sample, &s.max_torque_sample})
        sample->valid = false;
    // motion_active deliberately remains true until stopping is observed; isolation
    // cannot prove that the motor stopped, so all other nodes remain motion-blocked.
}
Status Controller::SendStop(NodeState& node) noexcept {
    // Exception cleanup must not allocate, invoke a codec/config builder, or wait.
    // ICanDevice::Send is noexcept; only fixed-size stack values are used here.
    CanFrame frame{};
    frame.id = kRequestBase + node.snapshot.node_id;
    frame.dlc = 8;
    frame.data[0] = 0x81;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p8
    node.overspeed_started_us.reset();
    node.overspeed_detected = false;
    node.group_stop_ready = false;
    node.stop_pair_speed_us = node.stop_pair_position_us = 0;
    // Never join a pre-STOP arrival candidate to a post-STOP confirmation.
    // Keep this stop/exception path free of clock callbacks.
    node.settled_position.reset();
    node.settled_sample_us = node.settled_status2_us = 0;
    const auto status = bus_.Send(frame);
    if (status)
        node.stop_requested = true;
    return status;
}
Status Controller::StopGroup(std::uint32_t mask, bool abort) noexcept {
    Status first = Status::Ok();
    auto attempted = mask;
    std::array<std::uint64_t, 32> original_stop_started{};
    // Keep this first pass independent: every STOP is attempted before updates
    // that may consult clocks, and before any observation or brake write.
    for (auto& node : nodes_) {
        auto& s = node.snapshot;
        if (!node.present || (mask & NodeBit(s.node_id)) == 0)
            continue;
        // Every group-stop entry shares this protection, including fault and
        // close paths. Only an already successful STOP earns a retained origin.
        if (group_stop_alignment_used_ && s.managed_group_member && node.stop_requested)
            original_stop_started[s.node_id - 1] = node.motion_started_us;
        const auto stopped = SendStop(node);
        if (abort) {
            s.abort_stop_sent = stopped.ok();
            s.abort_stop_error = stopped.code();
        }
        if (!stopped) {
            if (first)
                first = stopped;
            if (!s.isolated)
                Isolate(node, stopped.code(), AbortReason::Transport);
            attempted &= ~NodeBit(s.node_id);
        }
    }
    if ((mask & managed_group_mask_) != 0)
        EndGroupStopAlignment();
    const auto started = clock_();
    for (auto& node : nodes_) {
        auto& s = node.snapshot;
        if (!node.present || (attempted & NodeBit(s.node_id)) == 0 || s.isolated ||
            s.mechanical_zero_attempted || !BrakeContract(node))
            continue;
        s.automatic_brake_used = true;
        // An early-held member is already restrained. Do not erase good hold
        // evidence or blindly reapply just because its sibling needed STOP.
        if (!s.motion_active && !s.automatic_brake_pending && s.automatic_brake_confirmed &&
            s.brake == BrakeState::Applied && !s.brake_tainted)
            continue;
        s.automatic_brake_confirmed = false;
        s.automatic_brake_pending = true;
        const auto original = original_stop_started[s.node_id - 1];
        node.motion_started_us = original != 0 ? original : started;
    }
    return first;
}

void Controller::AbortGroup(NodeState& failed, ErrorCode error, AbortReason reason,
                            std::uint32_t uncertain_mask) noexcept {
    EndGroupStopAlignment();
    Isolate(failed, error, reason);
    for (auto& node : nodes_) {
        if (node.present && (uncertain_mask & NodeBit(node.snapshot.node_id)) != 0 &&
            !node.snapshot.isolated)
            Isolate(node, error, reason);
    }
    if (!group_aborted_) {
        group_aborted_ = true;
        (void)StopGroup(managed_group_mask_, true);
    }
}

Status Controller::CheckGroupDeadlines() noexcept {
    if (managed_group_mask_ == 0)
        return Status::Ok();
    const auto now = clock_();
    for (auto& node : nodes_) {
        auto& s = node.snapshot;
        if (!s.managed_group_member || s.isolated || !s.automatic_brake_pending)
            continue;
        if (!s.motion_active && !node.stop_requested)
            continue;  // Before first A4.
        if (now < node.motion_started_us) {
            AbortGroup(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
            return Status(ErrorCode::EDeviceError);
        }
        const auto age = now - node.motion_started_us;
        if (node.stop_requested && age >= kManagedStopDeadlineUs) {
            AbortGroup(node, ErrorCode::ECommandTimeout, AbortReason::Timeout);
            return Status(ErrorCode::ECommandTimeout);
        }
        if (!node.stop_requested && age >= node.managed_travel_time_us) {
            node.managed_arrival_timed_out = true;
            s.last_error = ErrorCode::ECommandTimeout;
            s.abort_reason = AbortReason::Timeout;
            if (!group_aborted_) {
                group_aborted_ = true;
                (void)StopGroup(managed_group_mask_, true);
            }
            return Status(ErrorCode::ECommandTimeout);
        }
    }
    return Status::Ok();
}

void Controller::EndGroupStopAlignment() noexcept {
    group_stop_alignment_ = false;
    group_stop_hold_deadline_us_.reset();
    for (auto& node : nodes_)
        node.group_stop_ready = false;
}

bool Controller::GroupStopReady(const NodeState& node, std::uint64_t now) const {
    const auto& s = node.snapshot;
    const auto age = std::uint64_t(Config(s.node_id).max_preflight_age.count()) * 1000;
    return node.group_stop_ready && !node.group_stop_sampling && node.stop_requested &&
           s.automatic_brake_pending &&
           !s.isolated && !s.brake_tainted && s.brake == BrakeState::Released &&
           SafetyCycleFresh(node, now) && Hazard(node) == AbortReason::None &&
           EnabledMotorState(s.motor_state_profile, s.status1.motor_state) &&
           std::abs(int(s.status2.speed_dps)) <= int(Config(s.node_id).stationary_speed_dps) &&
           node.stop_pair_speed_us > node.motion_started_us &&
           node.stop_pair_position_us > node.motion_started_us &&
           now >= node.stop_pair_speed_us && now - node.stop_pair_speed_us <= age &&
           now >= node.stop_pair_position_us && now - node.stop_pair_position_us <= age &&
           s.status2_sample.received_mono_us > node.stop_pair_speed_us &&
           s.multi_angle_sample.received_mono_us > node.stop_pair_position_us;
}

Status Controller::FollowGroupStopAlignment() {
    if (!group_stop_alignment_ || group_aborted_)
        return Status::Ok();
    const auto deadlines = CheckGroupDeadlines();
    if (!deadlines)
        return deadlines;
    const auto now = clock_();
    if (now == 0 || now < group_stop_alignment_clock_us_) {
        for (auto& node : nodes_)
            if (node.snapshot.managed_group_member && node.snapshot.automatic_brake_pending) {
                AbortGroup(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
                break;
            }
        return Status(ErrorCode::EDeviceError);
    }
    group_stop_alignment_clock_us_ = now;
    bool all_ready = true;
    for (auto& node : nodes_) {
        if (!node.snapshot.managed_group_member || !node.snapshot.automatic_brake_pending)
            continue;
        if (!GroupStopReady(node, now)) {
            node.group_stop_ready = false;
            all_ready = false;
        }
    }
    const bool expired = group_stop_hold_deadline_us_ && now >= *group_stop_hold_deadline_us_;
    if (!all_ready && !expired)
        return Status::Ok();
    // No additional observations between these serialized writes. Readiness is
    // rechecked at every write boundary; expired/renewed movement never writes.
    // On grace expiry these are independent healthy applies, not a new barrier.
    group_stop_alignment_ = false;
    for (auto& node : nodes_) {
        auto& state = node.snapshot;
        if (!state.managed_group_member || !state.automatic_brake_pending)
            continue;
        const auto checked = CheckGroupDeadlines();
        if (!checked)
            return checked;
        const auto boundary = clock_();
        if (boundary < group_stop_alignment_clock_us_) {
            AbortGroup(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
            return Status(ErrorCode::EDeviceError);
        }
        group_stop_alignment_clock_us_ = boundary;
        if (!GroupStopReady(node, boundary)) {
            node.group_stop_ready = false;
            continue;
        }
        // Retain the original STOP deadline even if an ACK/readback is slow.
        node.release_deadline_us = node.motion_started_us + kManagedStopDeadlineUs;
        struct ResetDeadline {
            std::optional<std::uint64_t>& deadline;
            ~ResetDeadline() { deadline.reset(); }
        } reset{node.release_deadline_us};
        const auto applied = WriteBrake(node, BrakeState::Applied);
        if (!applied)
            return applied;
        state.automatic_brake_confirmed = true;
        state.automatic_brake_pending = false;
        state.motion_active = false;
        node.stop_requested = false;
        node.group_stop_ready = false;
        node.overspeed_started_us.reset();
        node.overspeed_detected = false;
        node.settled_position.reset();
        node.settled_sample_us = node.settled_status2_us = 0;
    }
    EndGroupStopAlignment();
    return Status::Ok();
}

void Controller::FinishGroupIfHeld() noexcept {
    if (managed_group_mask_ == 0 || group_aborted_)
        return;  // Keep failed membership for healthy-peer observation and explicit STOP.
    for (const auto& node : nodes_) {
        const auto& s = node.snapshot;
        if (s.managed_group_member && (s.motion_active || s.automatic_brake_pending))
            return;
    }
    for (auto& node : nodes_) {
        node.snapshot.managed_group_member = false;
        node.group_a4_request.reset();
    }
    managed_group_mask_ = 0;
    group_stop_alignment_used_ = false;
    EndGroupStopAlignment();
}

void Controller::AbortMotion(NodeState& node, ErrorCode error, AbortReason reason) noexcept {
    const auto& s = node.snapshot;
    if (s.managed_group_member) {
        AbortGroup(node, error, reason);
        return;
    }
    const bool active = s.automatic_brake_pending ? !node.stop_requested : s.motion_active;
    Isolate(node, error, reason);
    if (active) {
        const auto stopped = SendStop(node);
        node.snapshot.abort_stop_sent = stopped.ok();
        node.snapshot.abort_stop_error = stopped.code();
    }
}

Result<CanFrame> Controller::Transact(NodeState& node, const OfflineFrame& request,
                                      MaintenanceResult* maintenance) {
    auto& s = node.snapshot;
    if (s.isolated)
        return Result<CanFrame>::Err(ErrorCode::ECommandRejected);
    node.transaction_clock_invalid = false;
    const auto& c = Config(s.node_id);
    const auto started = clock_();
    const auto timeout_us = static_cast<std::uint64_t>(c.reply_timeout.count()) * 1000;
    if (started == 0 || started > std::numeric_limits<std::uint64_t>::max() - timeout_us) {
        node.transaction_clock_invalid = true;
        AbortMotion(node, ErrorCode::EInvalidRequest, AbortReason::Transport);
        return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    }
    const auto deadline = node.release_deadline_us
                              ? std::min(started + timeout_us, *node.release_deadline_us)
                              : started + timeout_us;
    if (started >= deadline) {
        AbortMotion(node, ErrorCode::ECommandTimeout, AbortReason::Timeout);
        return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
    }
    if (maintenance) {
        maintenance->write_attempted = true;
        // Even Send failure does not prove that the ROM command did not reach
        // the drive. From this point on the original coordinate is unusable.
        if (request.bytes[0] == 0x19)
            s.mechanical_zero_attempted = true;
    }
    const auto sent = bus_.Send(ToCan(request));
    if (maintenance)
        maintenance->sent = sent.ok();
    if (!sent) {
        AbortMotion(node, sent.code(), AbortReason::Transport);
        return Result<CanFrame>::Err(sent.code());
    }
    try {
        for (;;) {
            const auto now = clock_();
            if (now < started || now >= deadline) {
                node.transaction_clock_invalid = now < started;
                AbortMotion(node, ErrorCode::ECommandTimeout, AbortReason::Timeout);
                return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
            }
            const auto remaining_ms = static_cast<int>((deadline - now + 999) / 1000);
            auto received = bus_.Receive(remaining_ms);
            if (!received) {
                const auto reason = received.code() == ErrorCode::ECommandTimeout
                                        ? AbortReason::Timeout
                                        : AbortReason::Transport;
                AbortMotion(node, received.code(), reason);
                return Result<CanFrame>::Err(received.code());
            }
            const auto after_receive = clock_();
            if (after_receive < started || after_receive >= deadline) {
                node.transaction_clock_invalid = after_receive < started;
                AbortMotion(node, ErrorCode::ECommandTimeout, AbortReason::Timeout);
                return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
            }
            if (ResponseValid(received.value(), request, c))
                return received;
            if (managed_group_mask_ != 0 && received.value().data[0] == 0xA4) {
                for (auto& group_node : nodes_) {
                    if (group_node.group_a4_request &&
                        ResponseValid(received.value(), *group_node.group_a4_request,
                                      Config(group_node.snapshot.node_id))) {
                        // This read was also sent and its reply is still
                        // unconsumed. Never reuse that transaction's owner.
                        AbortGroup(group_node, ErrorCode::EDeviceError, AbortReason::Transport,
                                   NodeBit(s.node_id));
                        return Result<CanFrame>::Err(ErrorCode::EDeviceError);
                    }
                }
            }
            // An unsupported payload with a matching header is an ambiguous
            // completion of this write. Do not accept a later frame as its ACK.
            if (request.bytes[0] == 0x19 && ResponseHeaderMatches(received.value(), request, c) &&
                !std::equal(request.bytes.begin(), request.bytes.end(),
                            received.value().data.begin())) {
                Isolate(node, ErrorCode::EDeviceError, AbortReason::Transport);
                return Result<CanFrame>::Err(ErrorCode::EDeviceError);
            }
            // Other IDs, commands, malformed frames and indistinguishable echoes
            // never update a snapshot. The absolute deadline does not move.
        }
    } catch (...) {
        // Receive is intentionally not noexcept. Even allocation/system/backend
        // exceptions cannot escape an already-issued motion without cleanup.
        // Preserve the original failure separately from a failed stop attempt.
        AbortMotion(node, ErrorCode::EDeviceError, AbortReason::Transport);
        return Result<CanFrame>::Err(ErrorCode::EDeviceError);
    }
}

void Controller::UpdateUnits(NodeState& node) {
    auto& s = node.snapshot;
    const double direction = static_cast<int>(s.direction);
    s.voltage_v = s.status1.voltage_centivolt *
                  0.01;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
    s.bus_current_a = s.status1.current_centiamp *
                      0.01;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
    s.iq_a = s.status2.iq_raw * kIqAmpPerRaw;
    s.motor_degrees = static_cast<double>(s.multi_angle_raw) * kDegreesPerRaw;
    const auto zero = s.session_zero_raw.value_or(0);
    s.physical_output_degrees = s.motor_degrees / s.reduction_ratio * direction;
    s.output_degrees = static_cast<double>(s.multi_angle_raw - zero) * kDegreesPerRaw /
                       s.reduction_ratio * direction;
    s.motion_target_output_degrees = static_cast<double>(s.motion_target_raw - zero) *
                                     kDegreesPerRaw / s.reduction_ratio * direction;
    s.single_motor_degrees = s.single_angle_raw * kDegreesPerRaw;
    s.single_output_degrees = s.single_motor_degrees / s.reduction_ratio * direction;
    s.output_speed_dps = s.status2.speed_dps / s.reduction_ratio * direction;
    s.output_rpm = s.output_speed_dps / 6.0;
    s.session_cumulative_raw = session_cumulative_raw_;
    s.motor_state_known =
        s.status1_sample.valid && KnownMotorState(s.motor_state_profile, s.status1.motor_state);
    s.motor_enabled =
        s.motor_state_known && EnabledMotorState(s.motor_state_profile, s.status1.motor_state);
}

Status Controller::Accept(NodeState& node, const CanFrame& response, ReadKind kind) {
    const auto codec = MakeCodec(node.snapshot.node_id);
    const auto wire = ToOffline(response, node.snapshot.node_id);
    auto& s = node.snapshot;
    Sample* sample = nullptr;
    switch (kind) {
    case ReadKind::Status1:
        s.status1 = codec.DecodeStatus1(wire).value();
        s.device_fault = !s.motion_active && s.status1.error != 0 &&
                         KnownMotorState(s.motor_state_profile, s.status1.motor_state);
        sample = &s.status1_sample;
        break;
    case ReadKind::Status2:
        s.status2 = codec.DecodeStatus2(wire).value();
        sample = &s.status2_sample;
        break;
    case ReadKind::Encoder:
        s.encoder = codec.DecodeEncoder(wire).value();
        sample = &s.encoder_sample;
        break;
    case ReadKind::MultiAngle:
        s.multi_angle_raw = codec.DecodeMultiAngle(wire).value();
        sample = &s.multi_angle_sample;
        break;
    case ReadKind::SingleAngle:
        s.single_angle_raw = codec.DecodeSingleAngle(wire).value();
        sample = &s.single_angle_sample;
        break;
    case ReadKind::Brake:
        s.brake = s.brake_tainted ? BrakeState::Unknown : codec.DecodeBrake(wire).value();
        if (s.brake != BrakeState::Applied)
            s.automatic_brake_confirmed = false;
        sample = &s.brake_sample;
        break;
    case ReadKind::Pid:
        s.pid = codec.DecodePid(wire).value();
        sample = &s.pid_sample;
        break;
    case ReadKind::Acceleration:
        s.acceleration_dps2 = codec.DecodeAcceleration(wire).value();
        sample = &s.acceleration_sample;
        break;
    case ReadKind::MaxTorque:
        sample = &s.max_torque_sample;
        break;
    default:
        return Status(ErrorCode::EInvalidRequest);
    }
    const auto received_us = clock_();
    if (kind == ReadKind::Status2)
        ObserveSpeed(node, received_us);
    if (kind == ReadKind::Brake && s.automatic_brake_confirmed &&
        !Fresh(*sample, received_us, std::uint64_t(Config(s.node_id).max_preflight_age.count()) * 1000))
        s.automatic_brake_confirmed = false;
    *sample = {!(kind == ReadKind::Brake && s.brake_tainted), received_us, response};
    UpdateUnits(node);
    return Status::Ok();
}
Status Controller::ReadOne(NodeState& node, ReadKind kind) {
    auto request = MakeCodec(node.snapshot.node_id).Read(kind);
    if (!request)
        return Status(request.code());
    auto response = Transact(node, request.value());
    if (!response)
        return Status(response.code());
    return Accept(node, response.value(), kind);
}

void Controller::ObserveSpeed(NodeState& node, std::uint64_t received_us) {
    const auto& s = node.snapshot;
    const auto& c = Config(s.node_id);
    if (!s.motion_active) {
        node.overspeed_started_us.reset();
        node.overspeed_detected = false;
        return;
    }
    const auto& previous = s.status2_sample;
    const bool invalid_time = received_us == 0 || received_us < previous.received_mono_us;
    if (invalid_time)
        node.overspeed_started_us.reset();
    const auto measured = std::abs(int(s.status2.speed_dps)) * 100LL;
    const auto commanded = std::int64_t(node.motion_speed_dps);
    // Strict > preserves the configured boundary. An ACK is a speed sample,
    // but never an arrival observation (only complete Safety cycles can settle).
    if (measured > commanded * c.overspeed_instant_percent) {
        node.overspeed_detected = true;
        return;
    }
    // Bad timestamps cannot start/extend a continuous interval. The data above
    // still triggers instantaneous protection independently of timestamp health.
    if (invalid_time)
        return;
    if (measured <= commanded * c.overspeed_sustained_percent) {
        node.overspeed_started_us.reset();
        return;
    }
    const auto age_us = std::uint64_t(c.max_preflight_age.count()) * 1000;
    // A gap containing stale/missing feedback cannot prove continuous overspeed.
    if (!node.overspeed_started_us || !previous.valid || previous.received_mono_us == 0 ||
        received_us - previous.received_mono_us > age_us)
        node.overspeed_started_us = received_us;
    if (received_us >= *node.overspeed_started_us &&
        received_us - *node.overspeed_started_us >= std::uint64_t(c.overspeed_sustain_ms) * 1000)
        node.overspeed_detected = true;
}

AbortReason Controller::Hazard(const NodeState& node, bool ignore_status_fault) const {
    const auto& s = node.snapshot;
    if (!KnownMotorState(s.motor_state_profile, s.status1.motor_state) ||
        (s.motion_active && !EnabledMotorState(s.motor_state_profile, s.status1.motor_state)))
        return AbortReason::UnknownState;
    if (!ignore_status_fault && s.status1.error != 0)
        return AbortReason::StatusFault;
    const int temperature = std::max(int(s.status1.temperature_c), int(s.status2.temperature_c));
    if (temperature >= kTemperatureLimit)
        return AbortReason::Overtemperature;
    if (node.baseline_temperature &&
        std::abs(temperature - *node.baseline_temperature) > kTemperatureDeltaLimit)
        return AbortReason::TemperatureJump;
    if (s.motion_active && node.overspeed_detected)
        return AbortReason::Overspeed;
    if (s.motion_active && !(s.automatic_brake_pending && node.stop_requested) &&
        (s.brake != BrakeState::Released || !s.brake_sample.valid))
        return AbortReason::UnknownState;
    return AbortReason::None;
}

Status Controller::ObservedSafety(const NodeState& node, bool need_running, bool need_brake) const {
    const auto& s = node.snapshot;
    if (s.isolated)
        return Status(ErrorCode::ECommandRejected);
    const auto age = static_cast<std::uint64_t>(Config(s.node_id).max_preflight_age.count()) * 1000;
    const auto now = clock_();
    if (!Fresh(s.status1_sample, now, age) || !Fresh(s.status2_sample, now, age) ||
        !Fresh(s.multi_angle_sample, now, age) ||
        (need_brake && (!Fresh(s.brake_sample, now, age) || s.brake != BrakeState::Released)) ||
        Hazard(node) != AbortReason::None ||
        std::abs(int(s.status2.speed_dps)) > int(Config(s.node_id).stationary_speed_dps) ||
        (need_running && !EnabledMotorState(s.motor_state_profile, s.status1.motor_state)))
        return Status(ErrorCode::ECommandRejected);
    return Status::Ok();
}

Status Controller::RefreshInternal(NodeState& node, RefreshKind kind) {
    auto& s = node.snapshot;
    const auto entry_group_status = CheckGroupDeadlines();
    if (!entry_group_status)
        return entry_group_status;
    const auto stop_followup = FollowGroupStopAlignment();
    if (!stop_followup)
        return stop_followup;
    // Other ready members may fall back on grace expiry during this poll, but
    // this member's previous-cycle readiness must never cover partial new data.
    node.group_stop_sampling = group_stop_alignment_ && s.managed_group_member;
    struct ResetSampling {
        bool& sampling;
        ~ResetSampling() { sampling = false; }
    } reset_sampling{node.group_stop_sampling};
    if (!s.managed_group_member && s.automatic_brake_pending && s.motion_active &&
        !node.stop_requested) {
        const auto now = clock_();
        if (now < node.motion_started_us) {
            AbortMotion(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
            return Status(ErrorCode::EDeviceError);
        }
        if (now - node.motion_started_us >= node.managed_travel_time_us) {
            const auto stopped = StartManagedStop(node);
            if (!stopped)
                return stopped;
            // Continue monitoring. An expired position move is still a failure
            // even if feedback later proves STOP and brake application succeeded.
            node.managed_arrival_timed_out = true;
        }
    }
    for (auto read :
         {ReadKind::Status1, ReadKind::Status2, ReadKind::Brake, ReadKind::MultiAngle}) {
        // Accept(Brake) withdraws the held flag when the readback changes.
        const bool was_group_held = s.managed_group_member && s.automatic_brake_confirmed;
        const auto status = ReadOne(node, read);
        if (!status)
            return status;
        const auto group_status = CheckGroupDeadlines();
        if (!group_status)
            return group_status;
        // Detect a fresh dangerous item immediately, before waiting for later reads.
        AbortReason reason = AbortReason::None;
        if (read == ReadKind::Status1) {
            if (!KnownMotorState(s.motor_state_profile, s.status1.motor_state) ||
                ((s.motion_active || s.managed_group_member) &&
                 !EnabledMotorState(s.motor_state_profile, s.status1.motor_state)))
                reason = AbortReason::UnknownState;
            else if (s.status1.error)
                reason = AbortReason::StatusFault;
            else if (s.status1.temperature_c >= kTemperatureLimit)
                reason = AbortReason::Overtemperature;
            else if (node.baseline_temperature &&
                     std::abs(int(s.status1.temperature_c) - *node.baseline_temperature) >
                         kTemperatureDeltaLimit)
                reason = AbortReason::TemperatureJump;
        } else if (read == ReadKind::Status2) {
            if (s.status2.temperature_c >= kTemperatureLimit)
                reason = AbortReason::Overtemperature;
            else if (node.baseline_temperature &&
                     std::abs(int(s.status2.temperature_c) - *node.baseline_temperature) >
                         kTemperatureDeltaLimit)
                reason = AbortReason::TemperatureJump;
            else if (s.motion_active && node.overspeed_detected)
                reason = AbortReason::Overspeed;
        } else if (read == ReadKind::Brake && s.motion_active &&
                   !(s.automatic_brake_pending && node.stop_requested) &&
                   s.brake != BrakeState::Released) {
            reason = AbortReason::UnknownState;
        }
        if (was_group_held &&
            ((read == ReadKind::Brake && s.brake != BrakeState::Applied) ||
             (read == ReadKind::Status2 &&
              std::abs(int(s.status2.speed_dps)) > int(Config(s.node_id).stationary_speed_dps))))
            reason = AbortReason::UnknownState;
        if (reason != AbortReason::None &&
            (s.motion_active || s.automatic_brake_pending || s.managed_group_member)) {
            AbortMotion(node, ErrorCode::EDeviceError, reason);
            return Status(ErrorCode::EDeviceError);
        }
        if (group_stop_alignment_ && group_stop_hold_deadline_us_ &&
            clock_() >= *group_stop_hold_deadline_us_) {
            const auto followup = FollowGroupStopAlignment();
            if (!followup)
                return followup;
        }
    }
    node.group_stop_sampling = false;  // Complete, hazard-checked Safety cycle.
    if (!node.baseline_temperature && Hazard(node) == AbortReason::None)
        node.baseline_temperature =
            std::max(int(s.status1.temperature_c), int(s.status2.temperature_c));
    const auto cycle_finished = s.multi_angle_sample.received_mono_us;
    if (SafetyCycleFresh(node, cycle_finished) && !s.brake_tainted &&
        s.brake != BrakeState::Unknown && Hazard(node) == AbortReason::None &&
        std::abs(int(s.status2.speed_dps)) <= int(Config(s.node_id).stationary_speed_dps)) {
        auto& previous = node.range_observations[0];
        auto& latest = node.range_observations[1];
        if (latest.position_us < s.status1_sample.received_mono_us ||
            (latest.position_us == s.status1_sample.received_mono_us &&
             latest.speed_us < s.status2_sample.received_mono_us))
            previous = latest;
        else
            previous = {};
        latest = {s.multi_angle_raw, s.status2_sample.received_mono_us,
                  s.multi_angle_sample.received_mono_us};
    } else {
        node.range_observations = {};
    }
    if (s.motion_active || (s.automatic_brake_pending && node.stop_requested)) {
        const auto now = clock_();
        const auto& c = Config(s.node_id);
        if (s.automatic_brake_pending && node.stop_requested &&
            (now < node.motion_started_us || now - node.motion_started_us >= kManagedStopDeadlineUs)) {
            AbortMotion(node, ErrorCode::ECommandTimeout, AbortReason::Timeout);
            return Status(ErrorCode::ECommandTimeout);
        }
        // A4's ACK and pre-command feedback cannot count toward settlement.
        const bool candidate =
            SafetyCycleFresh(node, now) &&
            s.status2_sample.received_mono_us > node.motion_started_us &&
            s.multi_angle_sample.received_mono_us > node.motion_started_us &&
            std::abs(int(s.status2.speed_dps)) <= int(c.stationary_speed_dps) &&
            (node.stop_requested || Distance(s.multi_angle_raw, s.motion_target_raw) <=
                                        c.arrival_tolerance_raw);
        const auto previous_speed_us = node.settled_status2_us;
        const auto previous_position_us = node.settled_sample_us;
        const bool settled = ObserveSettlement(node, candidate, now);
        if (group_stop_alignment_ && s.managed_group_member && node.stop_requested &&
            s.automatic_brake_pending) {
            node.group_stop_ready = settled;
            if (settled) {
                node.stop_pair_speed_us = previous_speed_us;
                node.stop_pair_position_us = previous_position_us;
                // Re-arm with the latest trusted sample for continued scrutiny.
                node.settled_position = s.multi_angle_raw;
                node.settled_sample_us = s.multi_angle_sample.received_mono_us;
                node.settled_status2_us = s.status2_sample.received_mono_us;
                if (!group_stop_hold_deadline_us_) {
                    if (now > std::numeric_limits<std::uint64_t>::max() - kGroupStopHoldUs) {
                        AbortGroup(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
                        return Status(ErrorCode::EDeviceError);
                    }
                    group_stop_hold_deadline_us_ = now + kGroupStopHoldUs;
                }
            }
            const auto followup = FollowGroupStopAlignment();
            if (!followup)
                return followup;
        } else if (settled) {
            if (s.automatic_brake_pending) {
                const auto status = WriteBrake(node, BrakeState::Applied);
                if (!status)
                    return status;
                s.automatic_brake_confirmed = true;
                s.automatic_brake_pending = false;
            }
            s.motion_active = false;
            node.overspeed_started_us.reset();
            node.overspeed_detected = false;
            node.stop_requested = false;
        }
    }
    if (kind == RefreshKind::Full) {
        // Parameter collection is deferred: it is not a runtime-state dependency.
        // Keep parameter codecs and snapshots without sending 0x30/0x33/0x37 here.
        for (auto read : {ReadKind::Encoder, ReadKind::SingleAngle}) {
            const auto status = ReadOne(node, read);
            if (!status)
                return status;
        }
    }
    s.device_fault = s.device_fault && Hazard(node, true) == AbortReason::None;
    if (node.managed_arrival_timed_out && !s.automatic_brake_pending) {
        s.last_error = ErrorCode::ECommandTimeout;
        s.abort_reason = AbortReason::Timeout;
    } else {
        s.last_error = Hazard(node) == AbortReason::None ? ErrorCode::Ok : ErrorCode::EDeviceError;
    }
    UpdateUnits(node);
    return Status::Ok();
}

bool Controller::SafetyCycleFresh(const NodeState& node, std::uint64_t now) const {
    const auto& s = node.snapshot;
    const auto age = std::uint64_t(Config(s.node_id).max_preflight_age.count()) * 1000;
    return Fresh(s.status1_sample, now, age) && Fresh(s.status2_sample, now, age) &&
           Fresh(s.brake_sample, now, age) && Fresh(s.multi_angle_sample, now, age) &&
           s.status1_sample.received_mono_us <= s.status2_sample.received_mono_us &&
           s.status2_sample.received_mono_us <= s.brake_sample.received_mono_us &&
           s.brake_sample.received_mono_us <= s.multi_angle_sample.received_mono_us;
}

bool Controller::ObserveSettlement(NodeState& node, bool candidate, std::uint64_t now) {
    const auto& s = node.snapshot;
    const auto& c = Config(s.node_id);
    const auto age = std::uint64_t(c.max_preflight_age.count()) * 1000;
    const bool settled =
        candidate && node.settled_position &&
        Distance(s.multi_angle_raw, *node.settled_position) <= c.arrival_tolerance_raw &&
        node.settled_status2_us != 0 && node.settled_sample_us != 0 &&
        node.settled_status2_us <= node.settled_sample_us &&
        now >= node.settled_status2_us && now - node.settled_status2_us <= age &&
        now >= node.settled_sample_us && now - node.settled_sample_us <= age &&
        s.status2_sample.received_mono_us > node.settled_status2_us &&
        s.multi_angle_sample.received_mono_us > node.settled_sample_us &&
        s.status1_sample.received_mono_us >= node.settled_sample_us;
    if (candidate && !settled) {
        node.settled_position = s.multi_angle_raw;
        node.settled_sample_us = s.multi_angle_sample.received_mono_us;
        node.settled_status2_us = s.status2_sample.received_mono_us;
    } else {
        node.settled_position.reset();
        node.settled_sample_us = node.settled_status2_us = 0;
    }
    return settled;
}

bool Controller::AnyMotionActive() const noexcept {
    if (managed_group_mask_ != 0)
        return true;
    for (const auto& node : nodes_)
        if (node.snapshot.motion_active || node.snapshot.automatic_brake_pending)
            return true;
    return false;
}
bool Controller::AnyDeviceFault() const noexcept {
    return std::any_of(nodes_.begin(), nodes_.end(),
                       [](const NodeState& node) { return node.snapshot.device_fault; });
}
bool Controller::AdmissionBlocked() const noexcept {
    return peer_timeout_node_mask_ != 0 || AnyDeviceFault();
}
ActionResult Controller::Action(const NodeState& node, bool observed) const {
    const auto remaining_node =
        Config(node.snapshot.node_id).cumulative_max_raw - node.snapshot.cumulative_raw;
    return {true,
            observed,
            node.snapshot.motion_target_raw,
            std::min<std::uint64_t>(remaining_node, kSessionBudget - session_cumulative_raw_),
            BrakeState::Unknown,
            std::nullopt};
}
Result<NodeSnapshot> Controller::Snapshot(std::uint8_t id) const {
    if (!Validate())
        return Result<NodeSnapshot>::Err(ErrorCode::EInvalidConfig);
    const auto* node = Find(id);
    if (!node)
        return Result<NodeSnapshot>::Err(ErrorCode::ENotFound);
    auto snapshot = node->snapshot;
    const auto age = static_cast<std::uint64_t>(Config(id).max_preflight_age.count()) * 1000;
    const auto now = clock_();
    for (auto* sample :
         {&snapshot.status1_sample, &snapshot.status2_sample, &snapshot.encoder_sample,
          &snapshot.multi_angle_sample, &snapshot.single_angle_sample, &snapshot.brake_sample,
          &snapshot.pid_sample, &snapshot.acceleration_sample, &snapshot.max_torque_sample})
        sample->valid = Fresh(*sample, now, age);
    if (!snapshot.brake_sample.valid)
        snapshot.brake = BrakeState::Unknown;
    snapshot.automatic_brake_confirmed =
        snapshot.automatic_brake_confirmed && snapshot.brake == BrakeState::Applied;
    snapshot.motor_state_known =
        snapshot.status1_sample.valid &&
        KnownMotorState(snapshot.motor_state_profile, snapshot.status1.motor_state);
    snapshot.motor_enabled =
        snapshot.motor_state_known &&
        EnabledMotorState(snapshot.motor_state_profile, snapshot.status1.motor_state);
    snapshot.session_cumulative_raw = session_cumulative_raw_;
    snapshot.stop_requested = node->stop_requested;
    return Result<NodeSnapshot>::Ok(snapshot);
}
Result<NodeSnapshot> Controller::Refresh(std::uint8_t id, RefreshKind kind) {
    if (!Validate())
        return Result<NodeSnapshot>::Err(ErrorCode::EInvalidConfig);
    if (busy_)
        return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
    auto* node = Find(id);
    if (!node)
        return Result<NodeSnapshot>::Err(ErrorCode::ENotFound);
    // Preserve the active motor's monitoring budget. No other node's blocking
    // transaction may delay it or introduce a separate failure during motion.
    if (managed_group_mask_ != 0) {
        if (!node->snapshot.managed_group_member || kind != RefreshKind::Safety)
            return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
        if (node->snapshot.isolated)
            return Result<NodeSnapshot>::Err(ErrorCode::ECommandRejected);
    } else if (AnyMotionActive() && !node->snapshot.motion_active &&
               (!node->snapshot.automatic_brake_pending ||
                std::any_of(nodes_.begin(), nodes_.end(),
                            [](const NodeState& other) { return other.snapshot.motion_active; }))) {
        return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
    }
    if (kind != RefreshKind::Safety && kind != RefreshKind::Full)
        return Result<NodeSnapshot>::Err(ErrorCode::EInvalidRequest);
    BusyGuard guard(busy_);
    const auto status = RefreshInternal(*node, kind);
    if (!status)
        return Result<NodeSnapshot>::Err(status.code());
    FinishGroupIfHeld();
    return Snapshot(id);
}

Result<NodeSnapshot> Controller::RefreshPeerSample(std::uint8_t id, std::uint8_t field) {
    if (!Validate())
        return Result<NodeSnapshot>::Err(ErrorCode::EInvalidConfig);
    if (field > 3)
        return Result<NodeSnapshot>::Err(ErrorCode::EInvalidRequest);
    if (busy_)
        return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
    auto* peer = Find(id);
    if (!peer)
        return Result<NodeSnapshot>::Err(ErrorCode::ENotFound);
    const auto& target = peer->snapshot;
    if (target.isolated || target.brake_tainted || target.mechanical_zero_attempted)
        return Result<NodeSnapshot>::Err(ErrorCode::ECommandRejected);
    if (target.motion_active || target.automatic_brake_pending || target.managed_group_member ||
        group_aborted_)
        return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);

    const auto now = clock_();
    const auto extra_us = std::uint64_t(Config(id).reply_timeout.count()) * 1000;
    if (now == 0 || now > std::numeric_limits<std::uint64_t>::max() - extra_us)
        return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
    const auto horizon = now + extra_us;
    bool moving = false;
    for (const auto& node : nodes_) {
        const auto& s = node.snapshot;
        if (!node.present ||
            (!s.motion_active && !s.automatic_brake_pending && !s.managed_group_member))
            continue;
        // Released/held group members stay under the same safety owner. STOP,
        // arrival timeout, fault and uncertain cleanup get no extra peer IO.
        if (s.isolated || s.brake_tainted || node.stop_requested ||
            node.managed_arrival_timed_out || s.last_error != ErrorCode::Ok ||
            s.abort_reason != AbortReason::None || Hazard(node) != AbortReason::None ||
            !SafetyCycleFresh(node, horizon) ||
            s.multi_angle_sample.received_mono_us <= peer_consumed_cycle_us_[s.node_id - 1])
            return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
        if (s.motion_active || s.automatic_brake_pending) {
            if (!s.automatic_brake_pending || now < node.motion_started_us ||
                horizon - node.motion_started_us >= node.managed_travel_time_us ||
                s.status1_sample.received_mono_us <= node.motion_started_us)
                return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
            moving = true;
        } else if (!s.automatic_brake_confirmed || s.brake != BrakeState::Applied) {
            return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
        }
    }
    if (!moving)
        return Result<NodeSnapshot>::Err(ErrorCode::EDeviceBusy);
    BusyGuard guard(busy_);
    for (const auto& node : nodes_)
        if (node.present && (node.snapshot.motion_active || node.snapshot.automatic_brake_pending ||
                             node.snapshot.managed_group_member))
            peer_consumed_cycle_us_[node.snapshot.node_id - 1] =
                node.snapshot.multi_angle_sample.received_mono_us;
    constexpr std::array<ReadKind, 4> kFields = {ReadKind::Status1, ReadKind::Status2,
                                                 ReadKind::Brake, ReadKind::MultiAngle};
    const auto shared_failure = [&] {
        // A backend/transport failure is not evidence of one missing idle
        // node. Keep the established native fail-stop behavior for actual axes.
        for (auto& node : nodes_)
            if (node.present && !node.snapshot.isolated &&
                (node.snapshot.motion_active || node.snapshot.automatic_brake_pending))
                AbortMotion(node, ErrorCode::EDeviceError, AbortReason::Transport);
    };
    const auto before = peer->snapshot;
    const auto sample_for = [field](const NodeSnapshot& s) -> const Sample& {
        switch (field) {
        case 0:
            return s.status1_sample;
        case 1:
            return s.status2_sample;
        case 2:
            return s.brake_sample;
        default:
            return s.multi_angle_sample;
        }
    };
    try {
        const auto status = ReadOne(*peer, kFields[field]);
        if (!status) {
            if (status.code() == ErrorCode::ECommandTimeout && peer->snapshot.isolated &&
                peer->snapshot.abort_reason == AbortReason::Timeout &&
                !peer->transaction_clock_invalid && clock_() >= now)
                peer_timeout_node_mask_ |= NodeBit(id);
            else
                shared_failure();
            return Result<NodeSnapshot>::Err(status.code());
        }
        const auto received_us = sample_for(peer->snapshot).received_mono_us;
        if (received_us < now || received_us < sample_for(before).received_mono_us ||
            clock_() < received_us) {
            // A clock regression cannot create a new observation or be
            // classified as a missing idle-node reply. Keep last-good raw/time.
            peer->snapshot = before;
            Isolate(*peer, ErrorCode::EDeviceError, AbortReason::Transport);
            shared_failure();
            return Result<NodeSnapshot>::Err(ErrorCode::EDeviceError);
        }
        // This is an observation of an idle peer, never motion supervision.
        // Preserve observable device faults; other uncertain failures fail-stop.
        const auto& s = peer->snapshot;
        AbortReason reason = AbortReason::None;
        if (field == 0 && !KnownMotorState(s.motor_state_profile, s.status1.motor_state))
            reason = AbortReason::UnknownState;
        else if ((field == 0 && s.status1.temperature_c >= kTemperatureLimit) ||
                 (field == 1 && s.status2.temperature_c >= kTemperatureLimit))
            reason = AbortReason::Overtemperature;
        else if ((field == 0 || field == 1) && peer->baseline_temperature &&
                 std::abs(int(field == 0 ? s.status1.temperature_c : s.status2.temperature_c) -
                          *peer->baseline_temperature) > kTemperatureDeltaLimit)
            reason = AbortReason::TemperatureJump;
        // Unlike a lone observable idle device fault, temperature hazards
        // require fail-stop even when the same 9A also has an error bit.
        else if (field == 0 && s.status1.error)
            reason = AbortReason::StatusFault;
        else if (field == 2 && s.brake == BrakeState::Unknown)
            reason = AbortReason::UnknownState;
        if (reason != AbortReason::None) {
            if (reason != AbortReason::StatusFault) {
                Isolate(*peer, ErrorCode::EDeviceError, reason);
                shared_failure();
            } else {
                peer->snapshot.last_error = ErrorCode::EDeviceError;
            }
            return Result<NodeSnapshot>::Err(ErrorCode::EDeviceError);
        }
        peer->snapshot.last_error = ErrorCode::Ok;
        return Snapshot(id);
    } catch (...) {
        // Exceptions represent transport/processing uncertainty, not a
        // positively identified node-local timeout. Preserve native fail-stop.
        Isolate(*peer, ErrorCode::EDeviceError, AbortReason::Transport);
        shared_failure();
        return Result<NodeSnapshot>::Err(ErrorCode::EDeviceError);
    }
}

Status Controller::ConvertOutputMotion(std::uint8_t id, bool absolute, double angle,
                                       double output_speed, std::int64_t& raw, std::uint32_t& speed,
                                       bool managed, bool* range_violation) const {
    if (range_violation)
        *range_violation = false;
    if (!Validate())
        return Status(ErrorCode::EInvalidConfig);
    if (!Find(id))
        return Status(ErrorCode::ENotFound);
    const auto& state = Find(id)->snapshot;
    const bool range_controls_travel = managed && state.RangeControlsTravel();
    if (state.mechanical_zero_attempted)
        return Status(ErrorCode::ECommandRejected);
    const auto& c = Config(id);
    if (!std::isfinite(angle) || !std::isfinite(output_speed) || output_speed <= 0)
        return Status(ErrorCode::ECommandRejected);
    // Decimal input reaches us as binary doubles. Permit only representation
    // noise around an integer wire unit, never silently round a fractional raw
    // position or motor dps. Bounds are checked before conversion to integers.
    const auto exact_integer = [](long double value, long double limit) {
        if (!std::isfinite(value) || std::abs(std::round(value)) > limit)
            return false;
        const auto tolerance =
            8 * std::numeric_limits<double>::epsilon() * std::max(1.0L, std::abs(value));
        return std::abs(value - std::round(value)) <= tolerance;
    };
    const long double position =
        static_cast<long double>(angle) * c.reduction_ratio * 100 * static_cast<int>(c.direction);
    const long double velocity = static_cast<long double>(output_speed) * c.reduction_ratio;
    constexpr long double kSessionPositionLimit = 4294967295.0L;  // int32 target minus int32 zero
    const auto position_limit = range_controls_travel || (absolute && state.session_zero_raw)
                                    ? kSessionPositionLimit
                                    : 2147483648.0L;
    if (!exact_integer(position, position_limit) ||
        !exact_integer(velocity, std::min(c.jog_speed_dps, 65535u)))
        return Status(ErrorCode::ECommandRejected);
    raw = static_cast<std::int64_t>(std::round(position));
    speed = static_cast<std::uint32_t>(std::round(velocity));
    if (raw == 0 && angle != 0)
        return Status(ErrorCode::ECommandRejected);
    if (absolute)
        raw += state.session_zero_raw.value_or(0);
    if (speed == 0 ||
        (absolute && (raw < std::numeric_limits<std::int32_t>::min() ||
                      raw > std::numeric_limits<std::int32_t>::max())) ||
        (!absolute && !range_controls_travel &&
         (raw < -std::int64_t(c.jog_max_raw) || raw > c.jog_max_raw)))
        return Status(ErrorCode::ECommandRejected);
    return range_controls_travel || (!absolute && raw == 0)
               ? Status::Ok()
               : CheckMotionRange(state, absolute, raw, range_violation);
}

Status Controller::CheckMotionRange(const NodeSnapshot& state, bool absolute, std::int64_t raw,
                                    bool* range_violation, bool allow_inward_recovery) const {
    if (!state.range_min_raw && !state.range_max_raw)
        return Status::Ok();
    const auto& config = Config(state.node_id);
    const auto age = std::uint64_t(config.max_preflight_age.count()) * 1000;
    const bool current_known = Fresh(state.multi_angle_sample, clock_(), age);
    // Relative displacement is bounded by the distance between two int32
    // targets. The signed 56-bit measured position cannot overflow this sum.
    const auto target = absolute ? raw : state.multi_angle_raw + raw;
    const bool target_outside =
        (absolute || (raw != 0 && current_known)) && !WithinRange(state, target);
    const bool current_outside = current_known && !MeasuredPositionAllowsTarget(
                                                      state, config, target, allow_inward_recovery);
    if (!target_outside && !current_outside)
        return Status::Ok();
    if (range_violation)
        *range_violation = true;
    return Status(ErrorCode::ECommandRejected);
}

Status Controller::RangedLinearTarget(const NodeSnapshot& state, bool absolute, std::int64_t raw,
                                      std::optional<long double> requested_raw, bool allow_uncached,
                                      std::int64_t origin, std::int64_t& target) const {
    const auto& c = Config(state.node_id);
    const bool current_known =
        !allow_uncached || Fresh(state.multi_angle_sample, clock_(),
                                 std::uint64_t(c.max_preflight_age.count()) * 1000);
    if (!absolute && !current_known)
        return Status::Ok();  // Relative target must use fresh position at submission.
    const auto wire = absolute ? raw : raw + origin;
    const auto requested =
        requested_raw ? *requested_raw + (absolute ? state.session_zero_raw.value_or(0) : origin)
                      : static_cast<long double>(wire);
    const auto [low, high] = PhysicalRawInterval(c, *state.range_requested_mm);
    // The ABI has already compared the original mm input to the physical
    // endpoints exactly; tolerate only numeric conversion noise at a live edge.
    const auto tolerance = 8 * std::numeric_limits<double>::epsilon() *
                           std::max({1.0L, std::abs(low), std::abs(high), std::abs(requested)});
    if (!std::isfinite(requested) || requested < low - tolerance || requested > high + tolerance ||
        (c.soft_min_raw && requested < *c.soft_min_raw - tolerance) ||
        (c.soft_max_raw && requested > *c.soft_max_raw + tolerance))
        return Status(ErrorCode::ECommandRejected);
    target =
        std::clamp(wire, std::int64_t(*state.range_min_raw), std::int64_t(*state.range_max_raw));
    if (Distance(wire, target) > 1 ||
        (current_known && !MeasuredPositionAllowsTarget(state, c, target, true)))
        return Status(ErrorCode::ECommandRejected);
    return Status::Ok();
}

Status Controller::ValidateOutputMotion(std::uint8_t id, bool absolute, double angle,
                                        double output_speed, bool* range_violation) const {
    return ValidateMotion(id, absolute, angle, output_speed, false, std::nullopt, range_violation);
}

Status Controller::ValidateManagedOutputMotion(std::uint8_t id, bool absolute, double angle,
                                               double output_speed, long double requested_raw,
                                               bool* range_violation) const {
    return ValidateMotion(id, absolute, angle, output_speed, true, requested_raw, range_violation);
}

Status Controller::ValidateMotion(std::uint8_t id, bool absolute, double angle, double output_speed,
                                  bool managed, std::optional<long double> requested_raw,
                                  bool* range_violation) const {
    std::int64_t raw = 0;
    std::uint32_t speed = 0;
    const auto converted = ConvertOutputMotion(id, absolute, angle, output_speed, raw, speed,
                                               managed, range_violation);
    if (!converted)
        return converted;
    const auto& state = Find(id)->snapshot;
    if (managed && state.RangeControlsTravel()) {
        if (!absolute && raw == 0)
            return Status::Ok();  // Speed-only edit.
        std::int64_t unused_target = 0;
        const auto range = RangedLinearTarget(state, absolute, raw, requested_raw, true,
                                              state.multi_angle_raw, unused_target);
        if (range_violation)
            *range_violation = !range;
        return range;
    }
    // Absolute distance is known only after the live position refresh.
    if (!absolute) {
        const auto amount = static_cast<std::uint64_t>(raw < 0 ? -raw : raw);
        if (amount > Config(id).cumulative_max_raw - state.cumulative_raw ||
            amount > kSessionBudget - session_cumulative_raw_)
            return Status(ErrorCode::ECommandRejected);
    }
    return Status::Ok();
}

Result<ActionResult> Controller::SubmitOutputMotion(std::uint8_t id, bool absolute, double angle,
                                                    double output_speed, bool* range_violation) {
    std::int64_t raw = 0;
    std::uint32_t speed = 0;
    const auto converted =
        ConvertOutputMotion(id, absolute, angle, output_speed, raw, speed, false, range_violation);
    if (!converted)
        return Result<ActionResult>::Err(converted.code());
    return SubmitMotion(id, absolute, raw, speed, false, std::nullopt, range_violation);
}

Result<ActionResult> Controller::SubmitManagedOutputMotion(
    std::uint8_t id, bool absolute, double angle, double output_speed,
    std::optional<long double> unrounded_session_target_raw, bool* range_violation) {
    std::int64_t raw = 0;
    std::uint32_t speed = 0;
    const auto converted =
        ConvertOutputMotion(id, absolute, angle, output_speed, raw, speed, true, range_violation);
    if (!converted)
        return Result<ActionResult>::Err(converted.code());
    return SubmitMotion(id, absolute, raw, speed, true, unrounded_session_target_raw,
                        range_violation);
}

bool Controller::BrakeContract(const NodeState& node) const noexcept {
    return Config(node.snapshot.node_id).brake_ack_contract_verified &&
           config_.rx_origin_policy == RxOriginPolicy::NoLocalTxReception;
}

Status Controller::PlanMotion(const NodeState& node, bool absolute, std::int64_t raw,
                              std::int64_t& target, std::uint64_t& amount,
                              bool range_controls_travel, bool* range_violation) const {
    const auto& c = Config(node.snapshot.node_id);
    const auto current = node.snapshot.multi_angle_raw;
    // Absolute targets fit int32; the freshly read multi-angle fits signed 56
    // bits, so subtraction cannot overflow int64. Relative addition is guarded.
    const auto range =
        CheckMotionRange(node.snapshot, absolute, raw, range_violation, range_controls_travel);
    if (!range)
        return range;
    const auto delta = absolute ? raw - current : raw;
    if (delta == 0 ||
        (!range_controls_travel && (delta < -std::int64_t(c.jog_max_raw) || delta > c.jog_max_raw)))
        return Status(ErrorCode::ECommandRejected);
    amount = static_cast<std::uint64_t>(delta < 0 ? -delta : delta);
    if ((!range_controls_travel && (amount > c.cumulative_max_raw - node.snapshot.cumulative_raw ||
                                    amount > kSessionBudget - session_cumulative_raw_)) ||
        (delta > 0 && current > std::numeric_limits<std::int64_t>::max() - delta) ||
        (delta < 0 && current < std::numeric_limits<std::int64_t>::min() - delta))
        return Status(ErrorCode::ECommandRejected);
    target = absolute ? raw : current + delta;
    if (!WithinRange(node.snapshot, target) ||
        !MeasuredPositionAllowsTarget(node.snapshot, c, target, range_controls_travel)) {
        if (range_violation)
            *range_violation = true;
        return Status(ErrorCode::ECommandRejected);
    }
    if (target < std::numeric_limits<std::int32_t>::min() ||
        target > std::numeric_limits<std::int32_t>::max())
        return Status(ErrorCode::ECommandRejected);
    return Status::Ok();
}

Status Controller::ObserveRelease(NodeState& node, std::int64_t release_origin) {
    auto& s = node.snapshot;
    const auto started = clock_();
    if (started == 0 || started > std::numeric_limits<std::uint64_t>::max() - kReleaseDeadlineUs) {
        AbortMotion(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
        return Status(ErrorCode::EDeviceError);
    }
    node.release_deadline_us = started + kReleaseDeadlineUs;
    struct ResetDeadline {
        std::optional<std::uint64_t>& deadline;
        ~ResetDeadline() { deadline.reset(); }
    } reset{node.release_deadline_us};
    const auto within_time = [&](std::uint64_t now) {
        return now >= started && now - started < kReleaseDeadlineUs;
    };
    for (unsigned i = 0; i < kReleaseCycles; ++i) {
        if (i != 0)
            std::this_thread::sleep_for(kReleaseInterval);
        if (!within_time(clock_()))
            break;
        const auto status = RefreshInternal(node, RefreshKind::Safety);
        if (!status)
            return status;  // The transport path already isolated on uncertainty.
        const auto now = clock_();
        if (!SafetyCycleFresh(node, now) || s.brake != BrakeState::Released ||
            !EnabledMotorState(s.motor_state_profile, s.status1.motor_state)) {
            AbortMotion(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
            return Status(ErrorCode::EDeviceError);
        }
        const auto speed = std::abs(int(s.status2.speed_dps));
        if (speed > kReleaseTransientDps ||
            Distance(s.multi_angle_raw, release_origin) > kReleaseTransientRaw ||
            !within_time(now))
            break;
        if (s.status2_sample.received_mono_us > started &&
            s.multi_angle_sample.received_mono_us > started &&
            ObserveSettlement(node, speed <= int(Config(s.node_id).stationary_speed_dps), now))
            return Status::Ok();
    }
    return Status(ErrorCode::ECommandRejected);
}

Result<ActionResult> Controller::SubmitJog(std::uint8_t id, std::int64_t delta, std::uint32_t speed,
                                           bool* range_violation) {
    return SubmitMotion(id, false, delta, speed, false, std::nullopt, range_violation);
}

Result<ActionResult> Controller::SubmitAbsolute(std::uint8_t id, std::int64_t target,
                                                std::uint32_t speed, bool* range_violation) {
    return SubmitMotion(id, true, target, speed, false, std::nullopt, range_violation);
}

Result<ActionResult> Controller::SubmitExternalMotion(std::uint8_t id, std::int32_t target,
                                                       std::uint32_t speed,
                                                       std::uint32_t max_travel_raw) {
    if (!motion_gate_ || !max_travel_raw)
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    return SubmitMotion(id, true, target, speed, true, std::nullopt, nullptr, max_travel_raw);
}

Result<ActionResult>
Controller::SubmitMotion(std::uint8_t id, bool absolute, std::int64_t raw, std::uint32_t speed,
                         bool managed, std::optional<long double> unrounded_session_target_raw,
                         bool* range_violation, std::uint32_t external_travel_raw) {
    if (range_violation)
        *range_violation = false;
    if (!Validate())
        return Result<ActionResult>::Err(ErrorCode::EInvalidConfig);
    if (busy_)
        return Result<ActionResult>::Err(ErrorCode::EDeviceBusy);
    auto* node = Find(id);
    if (!node)
        return Result<ActionResult>::Err(ErrorCode::ENotFound);
    const auto& c = Config(id);
    auto& s = node->snapshot;
    const bool range_controls_travel = managed && (s.RangeControlsTravel() || external_travel_raw);
    const auto observed = [&](bool newly_refreshed) {
        if (!ObservedSafety(*node, true, !managed).ok())
            return false;
        if (!managed)
            return true;
        const auto now = clock_();
        const auto age = std::uint64_t(c.max_preflight_age.count()) * 1000;
        // A verified Apply updates the cached brake sample after the angle
        // sample. Require individually fresh brake evidence at entry, then
        // enforce cycle ordering on the new mandatory pre-motion observation.
        return BrakeContract(*node) && Fresh(s.brake_sample, now, age) &&
               (!newly_refreshed || SafetyCycleFresh(*node, now)) && !s.brake_tainted &&
               s.brake != BrakeState::Unknown &&
               (!external_travel_raw || s.brake == BrakeState::Released);
    };
    // Relative wire travel can span the difference between two int32 targets;
    // the absolute target is still checked before A4 encoding.
    const std::int64_t relative_limit =
        range_controls_travel ? std::numeric_limits<std::uint32_t>::max() : c.jog_max_raw;
    if ((!absolute && (raw == 0 || raw < -relative_limit || raw > relative_limit)) ||
        (absolute && (raw < std::numeric_limits<std::int32_t>::min() ||
                      raw > std::numeric_limits<std::int32_t>::max())))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    if (!range_controls_travel) {
        const auto cached_range = CheckMotionRange(s, absolute, raw, range_violation);
        if (!cached_range)
            return Result<ActionResult>::Err(cached_range.code());
    }
    if (AnyMotionActive() || AdmissionBlocked() || s.mechanical_zero_attempted ||
        node->managed_arrival_timed_out || speed == 0 || speed > c.jog_speed_dps ||
        speed > kSpeedLimit || speed > 65535 || !observed(false))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    const auto within_budget = [&](std::uint64_t amount) {
        return amount <= c.cumulative_max_raw - node->snapshot.cumulative_raw &&
               amount <= kSessionBudget - session_cumulative_raw_;
    };
    if (!range_controls_travel && !absolute &&
        !within_budget(static_cast<std::uint64_t>(raw < 0 ? -raw : raw)))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    const auto zero = absolute ? s.session_zero_raw.value_or(0) : 0;
    if (unrounded_session_target_raw &&
        (!managed || !std::isfinite(*unrounded_session_target_raw) ||
         std::round(*unrounded_session_target_raw) + zero != raw))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    const auto within_unrounded_delta = [&] {
        return range_controls_travel || !unrounded_session_target_raw || !absolute ||
               std::abs(*unrounded_session_target_raw + zero - s.multi_angle_raw) <= c.jog_max_raw;
    };
    const auto unrounded_range_ok = [&](std::int64_t origin, bool cached) {
        if (range_controls_travel || !unrounded_session_target_raw ||
            (!s.range_min_raw && !s.range_max_raw))
            return true;
        if (cached && !absolute &&
            !Fresh(s.multi_angle_sample, clock_(),
                   std::uint64_t(c.max_preflight_age.count()) * 1000))
            return true;
        const auto target = *unrounded_session_target_raw + (absolute ? zero : origin);
        // Leave room for conversion noise at an exact raw-grid endpoint. The
        // separately checked rounded wire target must still obey exact bounds.
        const auto tolerance =
            8 * std::numeric_limits<double>::epsilon() * std::max(1.0L, std::abs(target));
        if ((!s.range_min_raw || target >= *s.range_min_raw - tolerance) &&
            (!s.range_max_raw || target <= *s.range_max_raw + tolerance))
            return true;
        if (range_violation)
            *range_violation = true;
        return false;
    };
    const auto check_range = [&](bool cached, std::int64_t origin, std::int64_t& endpoint) {
        if (external_travel_raw) {
            endpoint = raw;
            return !s.session_zero_raw && !s.range_requested_mm &&
                           Distance(raw, origin) <= external_travel_raw
                       ? CheckMotionRange(s, true, raw, range_violation)
                       : Status(ErrorCode::ECommandRejected);
        }
        if (!range_controls_travel)
            return CheckMotionRange(s, absolute, raw, range_violation);
        const auto status = RangedLinearTarget(s, absolute, raw, unrounded_session_target_raw,
                                               cached, origin, endpoint);
        if (range_violation)
            *range_violation = !status;
        return status;
    };
    std::int64_t normalized_endpoint = 0;
    if (range_controls_travel) {
        const auto cached_range = check_range(true, s.multi_angle_raw, normalized_endpoint);
        if (!cached_range)
            return Result<ActionResult>::Err(cached_range.code());
    }
    if (!unrounded_range_ok(s.multi_angle_raw, true))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    BusyGuard guard(busy_);
    const auto previous_angle = s.multi_angle_raw;
    const auto previous_angle_us = s.multi_angle_sample.received_mono_us;
    const auto refreshed = RefreshInternal(*node, RefreshKind::Safety);
    if (!refreshed)
        return Result<ActionResult>::Err(refreshed.code());
    const auto preflight_origin = s.multi_angle_raw;
    const auto fresh_range = check_range(false, preflight_origin, normalized_endpoint);
    if (!fresh_range)
        return Result<ActionResult>::Err(fresh_range.code());
    if (!unrounded_range_ok(preflight_origin, false) || !observed(true) ||
        !within_unrounded_delta() ||
        (managed && (s.status2_sample.received_mono_us <= previous_angle_us ||
                     Distance(previous_angle, s.multi_angle_raw) > c.arrival_tolerance_raw)))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    std::int64_t target = 0;
    std::uint64_t amount = 0;
    auto planned = PlanMotion(*node, range_controls_travel || absolute,
                              range_controls_travel ? normalized_endpoint : raw, target, amount,
                              range_controls_travel, range_violation);
    if (!planned)
        return Result<ActionResult>::Err(planned.code());
    if (managed && !external_travel_raw) {
        s.automatic_brake_used = true;
        s.automatic_brake_pending = true;
        s.automatic_brake_confirmed = false;
        node->stop_requested = false;
        if (s.brake == BrakeState::Applied) {
            const auto release_origin = s.multi_angle_raw;
            const auto released = WriteBrake(*node, BrakeState::Released);
            if (!released)
                return Result<ActionResult>::Err(released.code());
            const auto settled = ObserveRelease(*node, release_origin);
            // Use the original target, including relative requests. A release
            // transient does not shift either the raw or the unrounded endpoint.
            planned = settled && within_unrounded_delta() &&
                              unrounded_range_ok(preflight_origin, false) &&
                              (!range_controls_travel ||
                               check_range(false, preflight_origin, normalized_endpoint).ok())
                          ? PlanMotion(*node, true, target, target, amount, range_controls_travel,
                                       range_violation)
                          : Status(ErrorCode::ECommandRejected);
            if (!planned || !ObservedSafety(*node, true, true)) {
                if (s.isolated)
                    return Result<ActionResult>::Err(settled.code());
                const auto stopped = StartManagedStop(*node);
                return Result<ActionResult>::Err(stopped ? ErrorCode::ECommandRejected
                                                         : stopped.code());
            }
        }
    }
    const auto request =
        MakeCodec(id).Position(PositionMode::MultiLimited, target, speed, Spin::Clockwise);
    if (!request) {
        if (managed && !external_travel_raw)
            StartManagedStop(*node);
        return Result<ActionResult>::Err(request.code());
    }
    if (!MotionAllowed(*node, request.value())) {
        if (managed && !external_travel_raw)
            StartManagedStop(*node);
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    }
    if (external_travel_raw) {
        s.automatic_brake_used = true;
        s.automatic_brake_pending = true;
        s.automatic_brake_confirmed = false;
    }
    // Keep range-governed travel separate from legacy jog budgets. For a jog,
    // reserve before Send: failure is not evidence that the command did not apply.
    if (!range_controls_travel) {
        node->snapshot.cumulative_raw += amount;
        session_cumulative_raw_ += amount;
    }
    s.motion_active = true;
    s.motion_target_raw = target;
    UpdateUnits(*node);
    node->range_observations = {};
    node->motion_speed_dps = speed;
    node->overspeed_started_us.reset();
    node->overspeed_detected = false;
    node->stop_requested = false;
    node->settled_position.reset();
    node->settled_sample_us = node->settled_status2_us = 0;
    node->motion_started_us = clock_();
    if (managed) {
        // Distance is centidegrees of motor travel, speed is motor degrees/s.
        // Allow nominal travel plus a margin for acceleration/settling. This
        // is a host observation deadline, not a drive timing guarantee.
        node->managed_travel_time_us =
            (amount * 10000 + speed - 1) / speed + kManagedStopDeadlineUs;
    }
    auto response = Transact(*node, request.value());
    if (!response)
        return Result<ActionResult>::Err(response.code());
    const auto accepted = Accept(*node, response.value(), ReadKind::Status2);
    if (!accepted) {
        AbortMotion(*node, accepted.code(), AbortReason::Transport);
        return Result<ActionResult>::Err(accepted.code());
    }
    const auto hazard = Hazard(*node);
    if (hazard != AbortReason::None) {
        AbortMotion(*node, ErrorCode::EDeviceError, hazard);
        return Result<ActionResult>::Err(ErrorCode::EDeviceError);
    }
    UpdateUnits(*node);
    auto action = Action(*node, true);
    if (managed)
        action.encoded_input_raw = target - (absolute ? zero : preflight_origin);
    return Result<ActionResult>::Ok(action);
}

Result<std::array<ActionResult, 2>>
Controller::SubmitManagedGroupMotion(const std::array<ManagedGroupTarget, 2>& targets,
                                     std::uint32_t* range_violation_mask) {
    const auto result = SubmitManagedGroupMotionMany(
        std::vector<ManagedGroupTarget>(targets.begin(), targets.end()), range_violation_mask);
    if (!result)
        return Result<std::array<ActionResult, 2>>::Err(result.code());
    return Result<std::array<ActionResult, 2>>::Ok({result.value()[0], result.value()[1]});
}

Result<std::vector<ActionResult>>
Controller::SubmitManagedGroupMotionMany(const std::vector<ManagedGroupTarget>& targets,
                                         std::uint32_t* range_violation_mask) {
    using GroupResult = Result<std::vector<ActionResult>>;
    if (range_violation_mask)
        *range_violation_mask = 0;
    if (!Validate())
        return GroupResult::Err(ErrorCode::EInvalidConfig);
    if (busy_ || AnyMotionActive())
        return GroupResult::Err(ErrorCode::EDeviceBusy);
    if (targets.size() < 2 || targets.size() > kMaxManagedGroupMembers)
        return GroupResult::Err(ErrorCode::EInvalidRequest);
    for (auto it = targets.begin(); it != targets.end(); ++it)
        if (std::any_of(targets.begin(), it, [id = it->node_id](const auto& other) {
                return other.node_id == id;
            }))
            return GroupResult::Err(ErrorCode::EInvalidRequest);
    if (AdmissionBlocked())
        return GroupResult::Err(ErrorCode::ECommandRejected);

    struct Stage {
        NodeState* node = nullptr;
        const ManagedGroupTarget* input = nullptr;
        std::int64_t raw = 0, cached_origin = 0, origin = 0, target = 0;
        std::uint32_t speed = 0;
        std::uint64_t cached_position_us = 0, amount = 0, started = 0, deadline = 0;
        bool ranged = false, acked = false;
        std::uint64_t release_started = 0, release_deadline = 0;
        std::uint64_t release_speed_us = 0, release_position_us = 0;
        unsigned release_cycles = 0;
        bool release_qualified = false, release_blocking = false;
        std::optional<std::int64_t> release_position;
        std::chrono::steady_clock::time_point next_release_poll{};
        OfflineFrame request{};
    };
    std::vector<Stage> stages(targets.size());
    std::vector<ActionResult> results(targets.size());
    std::uint32_t mask = 0;
    const auto report_range = [&](std::uint8_t id) {
        if (range_violation_mask)
            *range_violation_mask |= NodeBit(id);
    };
    const auto ready = [&](const NodeState& node, bool final, bool fresh) {
        const auto& s = node.snapshot;
        const auto& c = Config(s.node_id);
        const auto now = clock_();
        return !s.mechanical_zero_attempted && !node.managed_arrival_timed_out &&
               BrakeContract(node) && !s.brake_tainted && s.brake != BrakeState::Unknown &&
               Fresh(s.brake_sample, now, std::uint64_t(c.max_preflight_age.count()) * 1000) &&
               (!fresh || SafetyCycleFresh(node, now)) && ObservedSafety(node, true, final).ok();
    };
    const auto plan = [&](Stage& stage, bool anchored, bool cached) {
        const auto& in = *stage.input;
        const auto& s = stage.node->snapshot;
        const auto& c = Config(s.node_id);
        const auto origin = anchored ? stage.origin : s.multi_angle_raw;
        auto target = in.absolute ? stage.raw : origin + stage.raw;
        const auto requested_raw = in.unrounded_session_target_raw;
        if (stage.ranged) {
            const auto status = RangedLinearTarget(s, in.absolute, stage.raw, requested_raw, cached,
                                                   origin, target);
            if (!status) {
                report_range(s.node_id);
                return status;
            }
        } else if (requested_raw) {
            const auto unrounded_target =
                *requested_raw + (in.absolute ? s.session_zero_raw.value_or(0) : origin);
            const auto tolerance = 8 * std::numeric_limits<double>::epsilon() *
                                   std::max(1.0L, std::abs(unrounded_target));
            if ((s.range_min_raw && unrounded_target < *s.range_min_raw - tolerance) ||
                (s.range_max_raw && unrounded_target > *s.range_max_raw + tolerance)) {
                report_range(s.node_id);
                return Status(ErrorCode::ECommandRejected);
            }
            if (std::abs(unrounded_target - s.multi_angle_raw) > c.jog_max_raw + tolerance)
                return Status(ErrorCode::ECommandRejected);
        }
        if (anchored && target != stage.target)
            return Status(ErrorCode::ECommandRejected);
        bool range = false;
        const auto status =
            PlanMotion(*stage.node, true, target, stage.target, stage.amount, stage.ranged, &range);
        if (range)
            report_range(s.node_id);
        return status;
    };
    const auto fits_shared_budget = [&] {
        std::uint64_t reserved = 0;
        for (const auto& stage : stages)
            if (!stage.ranged)
                reserved += stage.amount;
        return reserved <= kSessionBudget - session_cumulative_raw_;
    };
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& input = targets[i];
        auto& stage = stages[i];
        stage.node = Find(input.node_id);
        stage.input = &input;
        if (!stage.node)
            return GroupResult::Err(ErrorCode::ENotFound);
        const auto& s = stage.node->snapshot;
        if (!ready(*stage.node, false, false))
            return GroupResult::Err(ErrorCode::ECommandRejected);
        bool range = false;
        const auto converted =
            ConvertOutputMotion(input.node_id, input.absolute, input.angle_degrees,
                                input.speed_degrees_s, stage.raw, stage.speed, true, &range);
        if (range)
            report_range(input.node_id);
        if (!converted)
            return GroupResult::Err(converted.code());
        const auto zero = input.absolute ? s.session_zero_raw.value_or(0) : 0;
        if ((!input.absolute && stage.raw == 0) ||
            (input.unrounded_session_target_raw &&
             (!std::isfinite(*input.unrounded_session_target_raw) ||
              std::round(*input.unrounded_session_target_raw) + zero != stage.raw)))
            return GroupResult::Err(ErrorCode::ECommandRejected);
        stage.ranged = s.RangeControlsTravel();
        stage.cached_origin = s.multi_angle_raw;
        stage.cached_position_us = s.multi_angle_sample.received_mono_us;
        // Cached geometry can reject before even a read. Absolute distance
        // and its budget are committed only from the live observations below.
        if (stage.ranged) {
            std::int64_t endpoint = 0;
            const auto valid =
                RangedLinearTarget(s, input.absolute, stage.raw, input.unrounded_session_target_raw,
                                   true, stage.cached_origin, endpoint);
            if (!valid) {
                report_range(input.node_id);
                return GroupResult::Err(valid.code());
            }
        }
        mask |= NodeBit(input.node_id);
    }

    BusyGuard guard(busy_);
    for (auto& stage : stages) {
        const auto status = RefreshInternal(*stage.node, RefreshKind::Safety);
        if (!status)
            return GroupResult::Err(status.code());
        const auto& s = stage.node->snapshot;
        if (!ready(*stage.node, false, true) ||
            s.status2_sample.received_mono_us <= stage.cached_position_us ||
            Distance(s.multi_angle_raw, stage.cached_origin) >
                Config(s.node_id).arrival_tolerance_raw)
            return GroupResult::Err(ErrorCode::ECommandRejected);
        stage.origin = s.multi_angle_raw;
        const auto planned = plan(stage, false, false);
        if (!planned)
            return GroupResult::Err(planned.code());
    }
    if (!fits_shared_budget())
        return GroupResult::Err(ErrorCode::ECommandRejected);
    for (auto& stage : stages)
        if (!ready(*stage.node, false, true))
            return GroupResult::Err(ErrorCode::ECommandRejected);

    // From the first release attempt onward every member can be exposed to
    // motion. Preserve membership throughout any transactional uncertainty.
    managed_group_mask_ = mask;
    group_aborted_ = false;
    group_stop_alignment_used_ = false;
    EndGroupStopAlignment();
    for (auto& stage : stages) {
        auto& s = stage.node->snapshot;
        s.managed_group_member = true;
        s.automatic_brake_used = s.automatic_brake_pending = true;
        s.automatic_brake_confirmed = false;
        s.abort_stop_sent = false;
        s.abort_stop_error = ErrorCode::Ok;
        stage.node->stop_requested = false;
    }
    const auto fail = [&](Stage& stage, ErrorCode error, AbortReason reason,
                          std::uint32_t uncertain = 0) {
        if (!group_aborted_ || uncertain != 0)
            AbortGroup(*stage.node, error, reason, uncertain);
        return GroupResult::Err(error);
    };
    // Keep each exposed axis under its own one-second window. A transaction
    // for another axis is also capped by the earliest exposed-axis deadline.
    // On any return (including an exception) no admission deadline leaks into
    // subsequent STOP/brake followup.
    struct ResetReleaseDeadlines {
        std::vector<Stage>& stages;
        ~ResetReleaseDeadlines() {
            for (auto& stage : stages)
                stage.node->release_deadline_us.reset();
        }
    } reset_release_deadlines{stages};
    auto last_release_clock = clock_();
    const auto release_window = [&](Stage& current) {
        const auto now = clock_();
        if (now == 0 || now < last_release_clock)
            return Status(ErrorCode::EDeviceError);
        last_release_clock = now;
        std::optional<std::uint64_t> earliest;
        for (const auto& stage : stages) {
            if (stage.release_started == 0)
                continue;
            if (now < stage.release_started)
                return Status(ErrorCode::EDeviceError);
            if (now >= stage.release_deadline)
                return Status(ErrorCode::ECommandTimeout);
            if (!earliest || stage.release_deadline < *earliest)
                earliest = stage.release_deadline;
        }
        current.node->release_deadline_us = earliest;
        return Status::Ok();
    };
    const auto poll_release = [&](Stage& stage) {
        auto window = release_window(stage);
        if (!window)
            return window;
        if (stage.release_cycles >= kReleaseCycles)
            return Status(ErrorCode::ECommandRejected);
        ++stage.release_cycles;
        const auto observed = RefreshInternal(*stage.node, RefreshKind::Safety);
        if (!observed)
            return observed;
        window = release_window(stage);
        if (!window)
            return window;
        auto& node = *stage.node;
        const auto& state = node.snapshot;
        const auto now = clock_();
        if (now < last_release_clock || !SafetyCycleFresh(node, now) ||
            state.brake != BrakeState::Released ||
            !EnabledMotorState(state.motor_state_profile, state.status1.motor_state))
            return Status(ErrorCode::EDeviceError);
        last_release_clock = now;
        // Successful transport alone is not a new settling observation. Both
        // dynamic samples must belong to this release and advance each cycle.
        if (state.status2_sample.received_mono_us <= stage.release_started ||
            state.multi_angle_sample.received_mono_us <= stage.release_started ||
            state.status2_sample.received_mono_us <= stage.release_speed_us ||
            state.multi_angle_sample.received_mono_us <= stage.release_position_us)
            return Status(ErrorCode::EDeviceError);
        stage.release_speed_us = state.status2_sample.received_mono_us;
        stage.release_position_us = state.multi_angle_sample.received_mono_us;
        const auto speed = std::abs(int(state.status2.speed_dps));
        if (speed > kReleaseTransientDps ||
            Distance(state.multi_angle_raw, stage.origin) > kReleaseTransientRaw)
            return Status(ErrorCode::ECommandRejected);
        const auto tolerance = Config(state.node_id).arrival_tolerance_raw;
        const bool outside_final_bound = Distance(state.multi_angle_raw, stage.origin) > tolerance;
        const bool position_step = stage.release_position &&
            Distance(state.multi_angle_raw, *stage.release_position) > tolerance;
        stage.release_position = state.multi_angle_raw;
        stage.release_qualified =
            ObserveSettlement(node, speed <= int(Config(state.node_id).stationary_speed_dps), now);
        // Low reported speed does not negate measured displacement. Hold later
        // releases until another stable pair also lies inside the final bound.
        if (speed > int(Config(state.node_id).stationary_speed_dps) || position_step ||
            outside_final_bound)
            stage.release_blocking = true;
        if (stage.release_qualified) {
            if (!outside_final_bound)
                stage.release_blocking = false;
            // ObserveSettlement consumes a successful pair. Retain its latest
            // endpoint so subsequent shared rounds can withdraw qualification
            // immediately if a previously steady member starts drifting.
            node.settled_position = state.multi_angle_raw;
            node.settled_sample_us = state.multi_angle_sample.received_mono_us;
            node.settled_status2_us = state.status2_sample.received_mono_us;
        }
        stage.next_release_poll = std::chrono::steady_clock::now() + kReleaseInterval;
        return Status::Ok();
    };
    Stage* release_failed = &stages[0];
    const auto shared_release_round = [&] {
        std::array<bool, kMaxManagedGroupMembers> polled{};
        for (std::size_t count = 0; count < stages.size(); ++count) {
            std::size_t next = stages.size();
            for (std::size_t i = 0; i < stages.size(); ++i) {
                if (polled[i] || stages[i].release_started == 0)
                    continue;
                if (next == stages.size() ||
                    stages[i].next_release_poll < stages[next].next_release_poll)
                    next = i;
            }
            if (next == stages.size())
                break;
            polled[next] = true;
            auto& stage = stages[next];
            release_failed = &stage;
            const auto window = release_window(stage);
            if (!window)
                return window;
            // Earliest due member first: never sleep past another member's
            // already-due observation. Each member is sampled once per round.
            if (std::chrono::steady_clock::now() < stage.next_release_poll)
                std::this_thread::sleep_until(stage.next_release_poll);
            const auto observed = poll_release(stage);
            if (!observed)
                return observed;
        }
        return Status::Ok();
    };
    for (auto& stage : stages) {
        // A slow earlier handshake can make an exposed member due before the
        // next release. Service it before another write, including one that was
        // already qualified, and stop immediately on any fresh hazard.
        for (auto& exposed : stages) {
            if (exposed.release_started != 0 &&
                std::chrono::steady_clock::now() >= exposed.next_release_poll) {
                const auto observed = poll_release(exposed);
                if (!observed)
                    return fail(exposed, observed.code(), AbortReason::UnknownState);
            }
        }
        while (std::any_of(stages.begin(), stages.end(), [](const Stage& member) {
            return member.release_blocking;
        })) {
            const auto observed = shared_release_round();
            if (!observed)
                return fail(*release_failed, observed.code(), AbortReason::UnknownState);
        }
        const auto window = release_window(stage);
        if (!window)
            return fail(stage, window.code(), AbortReason::UnknownState);
        if (stage.node->snapshot.brake != BrakeState::Applied)
            continue;
        const auto released = WriteBrake(*stage.node, BrakeState::Released);
        if (!released)
            return fail(stage, released.code(), AbortReason::UnknownState);
        const auto still_open = release_window(stage);
        if (!still_open)
            return fail(stage, still_open.code(), AbortReason::UnknownState);
        stage.release_started = clock_();
        if (stage.release_started < last_release_clock || stage.release_started == 0 ||
            stage.release_started > std::numeric_limits<std::uint64_t>::max() - kReleaseDeadlineUs)
            return fail(stage, ErrorCode::EDeviceError, AbortReason::UnknownState);
        last_release_clock = stage.release_started;
        stage.release_deadline = stage.release_started + kReleaseDeadlineUs;
        stage.node->settled_position.reset();
        stage.node->settled_sample_us = stage.node->settled_status2_us = 0;
        // Observe fresh safety/position immediately before releasing the next
        // member. Only the longer stability waits move into shared rounds.
        const auto first = poll_release(stage);
        if (!first)
            return fail(stage, first.code(), AbortReason::UnknownState);
    }
    for (unsigned round = 1; round < kReleaseCycles; ++round) {
        if (std::all_of(stages.begin(), stages.end(), [](const Stage& stage) {
            return stage.release_started == 0 || stage.release_qualified;
        }))
            break;
        const auto observed = shared_release_round();
        if (!observed)
            return fail(*release_failed, observed.code(), AbortReason::UnknownState);
    }
    for (auto& stage : stages) {
        const auto window = release_window(stage);
        if (!window)
            return fail(stage, window.code(), AbortReason::UnknownState);
        if (stage.release_started != 0 && !stage.release_qualified)
            return fail(stage, ErrorCode::ECommandRejected, AbortReason::UnknownState);
    }
    for (auto& stage : stages) {
        const auto window = release_window(stage);
        if (!window)
            return fail(stage, window.code(), AbortReason::UnknownState);
        const auto status = RefreshInternal(*stage.node, RefreshKind::Safety);
        if (!status)
            return fail(stage, status.code(), AbortReason::Transport);
        const auto still_open = release_window(stage);
        if (!still_open)
            return fail(stage, still_open.code(), AbortReason::UnknownState);
        auto& s = stage.node->snapshot;
        if (!ready(*stage.node, true, true) ||
            Distance(s.multi_angle_raw, stage.origin) > Config(s.node_id).arrival_tolerance_raw)
            return fail(stage, ErrorCode::ECommandRejected, AbortReason::UnknownState);
        const auto planned = plan(stage, true, false);
        if (!planned)
            return fail(stage, planned.code(), AbortReason::UnknownState);
        const auto request = MakeCodec(s.node_id).Position(PositionMode::MultiLimited, stage.target,
                                                           stage.speed, Spin::Clockwise);
        if (!request)
            return fail(stage, request.code(), AbortReason::Transport);
        stage.request = request.value();
    }
    if (!fits_shared_budget())
        return fail(stages[0], ErrorCode::ECommandRejected, AbortReason::UnknownState);
    for (auto& stage : stages)
        if (!ready(*stage.node, true, true))
            return fail(stage, ErrorCode::ECommandRejected, AbortReason::UnknownState);

    std::optional<std::uint64_t> release_cutoff;
    for (auto& stage : stages) {
        const auto window = release_window(stage);
        if (!window)
            return fail(stage, window.code(), AbortReason::UnknownState);
        if (stage.release_started != 0 &&
            (!release_cutoff || stage.release_deadline < *release_cutoff))
            release_cutoff = stage.release_deadline;
    }
    for (auto& stage : stages)
        stage.node->release_deadline_us.reset();

    std::uint32_t pending = 0;
    Stage* earliest = nullptr;
    for (auto& stage : stages) {
        auto& node = *stage.node;
        auto& s = node.snapshot;
        stage.started = clock_();
        if (stage.started < last_release_clock)
            return fail(stage, ErrorCode::EDeviceError, AbortReason::UnknownState, pending);
        if (release_cutoff && stage.started >= *release_cutoff)
            return fail(stage, ErrorCode::ECommandTimeout, AbortReason::Timeout, pending);
        const auto timeout = std::uint64_t(Config(s.node_id).reply_timeout.count()) * 1000;
        if (earliest &&
            (stage.started < stages[0].started || stage.started >= earliest->deadline))
            return fail(*earliest, ErrorCode::ECommandTimeout, AbortReason::Timeout, pending);
        if (stage.started == 0 ||
            stage.started > std::numeric_limits<std::uint64_t>::max() - timeout)
            return fail(stage, ErrorCode::EInvalidRequest, AbortReason::Transport, pending);
        stage.deadline = stage.started + timeout;
        if (!earliest || stage.deadline < earliest->deadline)
            earliest = &stage;
        pending |= NodeBit(s.node_id);
        if (!stage.ranged) {
            s.cumulative_raw += stage.amount;
            session_cumulative_raw_ += stage.amount;
        }
        s.motion_active = true;
        s.motion_target_raw = stage.target;
        UpdateUnits(node);
        node.motion_started_us = stage.started;
        node.managed_travel_time_us =
            (stage.amount * 10000 + stage.speed - 1) / stage.speed + kManagedStopDeadlineUs;
        node.motion_speed_dps = stage.speed;
        node.range_observations = {};
        node.overspeed_started_us.reset();
        node.overspeed_detected = false;
        node.settled_position.reset();
        node.settled_sample_us = node.settled_status2_us = 0;
        const auto send_time = clock_();
        if (send_time < stage.started)
            return fail(stage, ErrorCode::EDeviceError, AbortReason::UnknownState, pending);
        if (release_cutoff && send_time >= *release_cutoff)
            return fail(stage, ErrorCode::ECommandTimeout, AbortReason::Timeout, pending);
        last_release_clock = send_time;
        const auto sent = bus_.Send(ToCan(stage.request));
        if (!sent)
            return fail(stage, sent.code(), AbortReason::Transport, pending);
        node.group_a4_request = stage.request;
    }

    try {
        while (pending != 0) {
            Stage* first = nullptr;
            for (auto& stage : stages)
                if (!stage.acked && (!first || stage.deadline < first->deadline))
                    first = &stage;
            const auto now = clock_();
            if (now < first->started || now >= first->deadline)
                return fail(*first, ErrorCode::ECommandTimeout, AbortReason::Timeout, pending);
            const auto received =
                bus_.Receive(static_cast<int>((first->deadline - now + 999) / 1000));
            if (!received)
                return fail(*first, received.code(),
                            received.code() == ErrorCode::ECommandTimeout ? AbortReason::Timeout
                                                                          : AbortReason::Transport,
                            pending);
            const auto after = clock_();
            if (after < first->started || after >= first->deadline)
                return fail(*first, ErrorCode::ECommandTimeout, AbortReason::Timeout, pending);
            for (auto& stage : stages) {
                auto& node = *stage.node;
                auto& s = node.snapshot;
                if (!ResponseValid(received.value(), stage.request, Config(s.node_id)))
                    continue;
                if (stage.acked)
                    return fail(stage, ErrorCode::EDeviceError, AbortReason::Transport, pending);
                if (after < stage.started || after >= stage.deadline)
                    return fail(stage, ErrorCode::ECommandTimeout, AbortReason::Timeout, pending);
                const auto accepted = Accept(node, received.value(), ReadKind::Status2);
                if (!accepted)
                    return fail(stage, accepted.code(), AbortReason::Transport, pending);
                const auto hazard = Hazard(node);
                if (hazard != AbortReason::None)
                    return fail(stage, ErrorCode::EDeviceError, hazard, pending);
                stage.acked = true;
                pending &= ~NodeBit(s.node_id);
                break;
            }
        }
    } catch (...) {
        for (auto& stage : stages)
            if (!stage.acked)
                return fail(stage, ErrorCode::EDeviceError, AbortReason::Transport, pending);
        return fail(stages[0], ErrorCode::EDeviceError, AbortReason::Transport);
    }
    for (std::size_t i = 0; i < stages.size(); ++i) {
        const auto& stage = stages[i];
        UpdateUnits(*stage.node);
        results[i] = Action(*stage.node, true);
        results[i].encoded_input_raw =
            stage.target - (stage.input->absolute
                                ? stage.node->snapshot.session_zero_raw.value_or(0)
                                : stage.origin);
    }
    return GroupResult::Ok(std::move(results));
}

Result<ActionResult> Controller::Run(std::uint8_t id) {
    if (!Validate())
        return Result<ActionResult>::Err(ErrorCode::EInvalidConfig);
    if (busy_)
        return Result<ActionResult>::Err(ErrorCode::EDeviceBusy);
    auto* node = Find(id);
    if (!node)
        return Result<ActionResult>::Err(ErrorCode::ENotFound);
    if (AnyMotionActive() || AdmissionBlocked() || node->snapshot.mechanical_zero_attempted ||
        !ObservedSafety(*node, false, true))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    BusyGuard guard(busy_);
    auto status = RefreshInternal(*node, RefreshKind::Safety);
    if (!status)
        return Result<ActionResult>::Err(status.code());
    if (!ObservedSafety(*node, false, true))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    auto request = MakeCodec(id).Run();
    if (!request)
        return Result<ActionResult>::Err(request.code());
    if (!MotionAllowed(*node, request.value()))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    const auto fail_after_run = [&](ErrorCode error, AbortReason reason) {
        // Once 88 was attempted, failure cannot prove old motion stayed inactive.
        // Preserve possible motion as Unknown and block all other node motion.
        node->snapshot.motion_active = true;
        AbortMotion(*node, error, reason);
        return Result<ActionResult>::Err(error);
    };
    status = bus_.Send(ToCan(request.value()));
    if (!status)
        return fail_after_run(status.code(), AbortReason::Transport);
    node->snapshot.status1_sample.valid = false;
    status = ReadOne(*node, ReadKind::Status1);
    if (!status)
        return fail_after_run(status.code(), node->snapshot.abort_reason == AbortReason::None
                                                 ? AbortReason::Transport
                                                 : node->snapshot.abort_reason);
    const auto hazard = Hazard(*node);
    if (!EnabledMotorState(node->snapshot.motor_state_profile,
                           node->snapshot.status1.motor_state) ||
        hazard != AbortReason::None)
        return fail_after_run(ErrorCode::EDeviceError,
                              hazard == AbortReason::None ? AbortReason::UnknownState : hazard);
    return Result<ActionResult>::Ok(Action(*node, true));
}

Result<ActionResult> Controller::SetBrake(std::uint8_t id, BrakeState state) {
    return ChangeBrake(id, state, false);
}

Result<ActionResult> Controller::ToggleBrake(std::uint8_t id) {
    return ChangeBrake(id, BrakeState::Unknown, true);
}

Result<ActionResult> Controller::ChangeBrake(std::uint8_t id, BrakeState state, bool toggle) {
    if (!Validate())
        return Result<ActionResult>::Err(ErrorCode::EInvalidConfig);
    if (busy_)
        return Result<ActionResult>::Err(ErrorCode::EDeviceBusy);
    auto* node = Find(id);
    if (!node)
        return Result<ActionResult>::Err(ErrorCode::ENotFound);
    const auto& c = Config(id);
    // Reject before any TX unless the caller has established the narrow bus /
    // node-response contract. Ordinary identical-read opt-in grants no control ACKs.
    if (!c.brake_ack_contract_verified ||
        config_.rx_origin_policy != RxOriginPolicy::NoLocalTxReception ||
        (!toggle && state != BrakeState::Applied && state != BrakeState::Released) ||
        AnyMotionActive() || AdmissionBlocked() || node->snapshot.mechanical_zero_attempted ||
        !ObservedSafety(*node, false, false))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    BusyGuard guard(busy_);
    auto status = RefreshInternal(*node, RefreshKind::Safety);
    if (!status)
        return Result<ActionResult>::Err(status.code());
    if (!ObservedSafety(*node, false, false))
        return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
    auto& s = node->snapshot;
    if (toggle) {
        // Safety has just completed a new 8C10 transaction. Its observation must
        // still be fresh after the subsequent 92 transaction, even though explicit
        // SetBrake does not need to know the initial brake state.
        const auto age = static_cast<std::uint64_t>(c.max_preflight_age.count()) * 1000;
        if (s.brake_tainted || !Fresh(s.brake_sample, clock_(), age) ||
            (s.brake != BrakeState::Applied && s.brake != BrakeState::Released))
            return Result<ActionResult>::Err(ErrorCode::ECommandRejected);
        state = s.brake == BrakeState::Applied ? BrakeState::Released : BrakeState::Applied;
    }
    status = WriteBrake(*node, state);
    if (!status)
        return Result<ActionResult>::Err(status.code());
    auto result = Action(*node, true);
    result.confirmed_brake = s.brake;
    return Result<ActionResult>::Ok(result);
}

GroupBrakeResult Controller::ToggleGroupBrake(std::uint32_t mask) {
    GroupBrakeResult result{};
    const auto fail = [&](ErrorCode error) {
        result.error = error;
        return result;
    };
    if (!Validate())
        return fail(ErrorCode::EInvalidConfig);
    std::uint32_t configured = 0;
    for (const auto& c : config_.nodes) configured |= NodeBit(c.node_id);
    if (mask == 0 || (mask & (mask - 1)) == 0 || (mask & ~configured) != 0)
        return fail(ErrorCode::EInvalidRequest);
    if (busy_ || AnyMotionActive())
        return fail(ErrorCode::EDeviceBusy);
    if (AdmissionBlocked())
        return fail(ErrorCode::ECommandRejected);

    const auto ready = [&](const NodeState& node, bool fresh_cycle) {
        const auto& s = node.snapshot;
        return BrakeContract(node) && !s.mechanical_zero_attempted && !s.brake_tainted &&
               ObservedSafety(node, false, false).ok() &&
               (!fresh_cycle || (SafetyCycleFresh(node, clock_()) &&
                                 (s.brake == BrakeState::Applied ||
                                  s.brake == BrakeState::Released)));
    };
    for (const auto& c : config_.nodes)
        if ((mask & NodeBit(c.node_id)) && !ready(nodes_[c.node_id - 1], false))
            return fail(ErrorCode::ECommandRejected);

    BusyGuard guard(busy_);
    bool all_applied = true;
    for (const auto& c : config_.nodes) {
        if (!(mask & NodeBit(c.node_id)))
            continue;
        auto& node = nodes_[c.node_id - 1];
        const auto status = RefreshInternal(node, RefreshKind::Safety);
        if (!status)
            return fail(status.code());
        if (!ready(node, true))
            return fail(ErrorCode::ECommandRejected);
        all_applied &= node.snapshot.brake == BrakeState::Applied;
    }
    // An earlier member's preflight may have expired while a later node was read.
    for (const auto& c : config_.nodes)
        if ((mask & NodeBit(c.node_id)) && !ready(nodes_[c.node_id - 1], true))
            return fail(ErrorCode::ECommandRejected);

    result.target = all_applied ? BrakeState::Released : BrakeState::Applied;
    for (const auto& c : config_.nodes) {
        if (!(mask & NodeBit(c.node_id)))
            continue;
        auto& node = nodes_[c.node_id - 1];
        auto& member = result.members[c.node_id - 1];
        if (node.snapshot.brake == result.target) {
            member.observation_confirmed = true;
            member.brake = result.target;
        }
    }
    for (const auto& c : config_.nodes) {
        if (!(mask & NodeBit(c.node_id)))
            continue;
        auto& node = nodes_[c.node_id - 1];
        auto& member = result.members[c.node_id - 1];
        if (member.observation_confirmed)
            continue;  // Already at target in this action's independent preflight.
        if (!ready(node, true))
            return fail(ErrorCode::ECommandRejected);
        MaintenanceResult write{};
        const auto status = WriteBrake(node, result.target, &write);
        member.write_attempted = write.write_attempted;
        member.sent = write.sent;
        if (!status)
            return fail(status.code());
        member.observation_confirmed = true;
        member.brake = node.snapshot.brake;
    }
    return result;
}

Status Controller::WriteBrake(NodeState& node, BrakeState state, MaintenanceResult* write) {
    auto& s = node.snapshot;
    const auto request = MakeCodec(s.node_id).Brake(state);
    if (!request)
        return Status(request.code());
    if (state == BrakeState::Released && !MotionAllowed(node, request.value()))
        return Status(ErrorCode::ECommandRejected);
    // Taint before attempting Send, including uncertain send failure. p8/p9's
    // one-response-per-request contract lets us consume the write ACK separately;
    // it is NOT a state observation and is never passed to Accept.
    s.brake_tainted = true;
    s.automatic_brake_confirmed = false;
    s.brake_sample.valid = false;
    s.brake = BrakeState::Unknown;
    auto ack = Transact(node, request.value(), write);
    if (!ack)
        return Status(ack.code());
    const auto codec = MakeCodec(s.node_id);
    if (codec.DecodeBrake(ToOffline(ack.value(), s.node_id)).value() != state) {
        AbortMotion(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
        return Status(ErrorCode::EDeviceError);
    }
    const auto read = codec.Read(ReadKind::Brake);
    if (!read) {
        AbortMotion(node, read.code(), AbortReason::Transport);
        return Status(read.code());
    }
    auto response = Transact(node, read.value());
    if (!response)
        return Status(response.code());
    if (codec.DecodeBrake(ToOffline(response.value(), s.node_id)).value() != state) {
        AbortMotion(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
        return Status(ErrorCode::EDeviceError);
    }
    // Only a valid independent read, following a consumed matching write ACK,
    // clears taint. No retry, flush, delay, fault clearing or automatic movement.
    s.brake_tainted = false;
    const auto status = Accept(node, response.value(), ReadKind::Brake);
    if (!status) {
        s.brake_tainted = true;
        AbortMotion(node, status.code(), AbortReason::Transport);
        return Status(status.code());
    }
    if (s.automatic_brake_pending &&
        !Fresh(s.brake_sample, clock_(), std::uint64_t(Config(s.node_id).max_preflight_age.count()) * 1000)) {
        s.brake_tainted = true;
        AbortMotion(node, ErrorCode::EDeviceError, AbortReason::UnknownState);
        return Status(ErrorCode::EDeviceError);
    }
    return Status::Ok();
}

Status Controller::ObserveStable(NodeState& node, bool require_applied_brake,
                                 bool allow_status_fault, std::uint64_t* oldest_sample_us) {
    const auto& c = Config(node.snapshot.node_id);
    const auto max_age = static_cast<std::uint64_t>(c.max_preflight_age.count()) * 1000;
    const auto complete = [&](const NodeSnapshot& s, std::uint64_t now) {
        return (s.last_error == ErrorCode::Ok || (allow_status_fault && s.device_fault)) &&
               s.motor_state_known && !s.brake_tainted && Fresh(s.status1_sample, now, max_age) &&
               Fresh(s.status2_sample, now, max_age) && Fresh(s.brake_sample, now, max_age) &&
               Fresh(s.multi_angle_sample, now, max_age) &&
               s.status1_sample.received_mono_us <= s.status2_sample.received_mono_us &&
               s.status2_sample.received_mono_us <= s.brake_sample.received_mono_us &&
               s.brake_sample.received_mono_us <= s.multi_angle_sample.received_mono_us &&
               (!require_applied_brake || s.brake == BrakeState::Applied) &&
               std::abs(int(s.status2.speed_dps)) <= int(c.stationary_speed_dps);
    };
    auto status = RefreshInternal(node, RefreshKind::Safety);
    if (!status)
        return status;
    const auto first = node.snapshot;
    if (!complete(first, clock_()))
        return Status(ErrorCode::ECommandRejected);
    status = RefreshInternal(node, RefreshKind::Safety);
    if (!status)
        return status;
    const auto& second = node.snapshot;
    const auto now = clock_();
    if (!complete(first, now) || !complete(second, now) ||
        second.status1_sample.received_mono_us < first.multi_angle_sample.received_mono_us ||
        second.status2_sample.received_mono_us <= first.status2_sample.received_mono_us ||
        second.multi_angle_sample.received_mono_us <= first.multi_angle_sample.received_mono_us ||
        Distance(first.multi_angle_raw, second.multi_angle_raw) > c.arrival_tolerance_raw)
        return Status(ErrorCode::ECommandRejected);
    if (oldest_sample_us)
        *oldest_sample_us = first.status1_sample.received_mono_us;
    return Status::Ok();
}

MaintenanceResult Controller::ClearFault(std::uint8_t id, bool confirmed) {
    MaintenanceResult result;
    auto* node = Find(id);
    if (!Validate() || busy_ || !node || !confirmed || AnyMotionActive() ||
        peer_timeout_node_mask_ != 0 || node->snapshot.isolated || node->snapshot.brake_tainted ||
        node->snapshot.mechanical_zero_attempted) {
        result.error = ErrorCode::ECommandRejected;
        return result;
    }
    BusyGuard guard(busy_);
    auto& s = node->snapshot;
    const auto max_age = static_cast<std::uint64_t>(Config(id).max_preflight_age.count()) * 1000;
    const auto finish_status = [&] {
        s.device_fault = s.device_fault && Hazard(*node, true) == AbortReason::None;
        s.last_error = Hazard(*node) == AbortReason::None ? ErrorCode::Ok : ErrorCode::EDeviceError;
    };
    const auto readback = [&] {
        result.fault_readback_error = s.status1.error;
        result.readback_confirmed = s.motor_state_known && s.status1.error == 0;
        result.observation_confirmed = result.readback_confirmed;
        if (!result.readback_confirmed || s.last_error != ErrorCode::Ok)
            result.error = ErrorCode::ECommandRejected;
    };
    auto status = ReadOne(*node, ReadKind::Status1);
    if (!status) {
        result.error = status.code();
        return result;
    }
    finish_status();
    if (!Fresh(s.status1_sample, clock_(), max_age) || (!s.device_fault && s.status1.error != 0)) {
        result.error = ErrorCode::ECommandRejected;
        return result;
    }
    if (!s.device_fault) {
        readback();
        return result;
    }
    // The controller must see fresh stationary feedback before a fault write.
    // A valid device fault is allowed here; other hazards still fail closed.
    status = ObserveStable(*node, false, true);
    if (!status) {
        result.error = status.code();
        return result;
    }
    if (!s.device_fault) {
        readback();
        return result;
    }
    const auto before = s.status1_sample.received_mono_us;
    const auto reply = Transact(*node, MaintenanceFrame(id, 0x9B), &result);
    if (!reply) {
        result.error = reply.code();
        return result;
    }
    result.reply_confirmed = true;
    status = ReadOne(*node, ReadKind::Status1);
    if (!status) {
        result.error = status.code();
        return result;
    }
    if (!Fresh(s.status1_sample, clock_(), max_age) ||
        s.status1_sample.received_mono_us <= before) {
        Isolate(*node, ErrorCode::EDeviceError, AbortReason::Transport);
        result.error = ErrorCode::EDeviceError;
        return result;
    }
    finish_status();
    readback();
    return result;
}

MaintenanceResult Controller::SetMechanicalZero(std::uint8_t id, bool confirmed) {
    MaintenanceResult result;
    auto* node = Find(id);
    if (!Validate() || busy_ || !node || !confirmed || AnyMotionActive() || AdmissionBlocked() ||
        node->snapshot.isolated || node->snapshot.mechanical_zero_attempted) {
        result.error = ErrorCode::ECommandRejected;
        return result;
    }
    BusyGuard guard(busy_);
    const auto stable = ObserveStable(*node, true);
    if (!stable) {
        result.error = stable.code();
        return result;
    }
    return WriteMechanicalZero(*node);
}

MaintenanceResult Controller::WriteMechanicalZero(NodeState& node) {
    MaintenanceResult result;
    const auto reply = Transact(node, MaintenanceFrame(node.snapshot.node_id, 0x19), &result);
    result.error = reply.code();
    if (reply) {
        node.snapshot.mechanical_zero_pending = true;
        result.reply_confirmed = true;
        result.reply_layout = ClassifyMechanicalZeroPayload(
            reply.value(), Config(node.snapshot.node_id), config_.rx_origin_policy);
        if (result.reply_layout == MechanicalZeroReplyLayout::V235)
            result.encoder_offset =
                std::uint16_t(reply.value().data[6] | (std::uint16_t(reply.value().data[7]) << 8));
        // A matching reply is pending re-power; it cannot establish persistence.
    }
    return result;
}

GroupMechanicalZeroResult Controller::SetGroupMechanicalZero(std::uint32_t mask, bool confirmed) {
    using Phase = GroupMechanicalZeroPhase;
    GroupMechanicalZeroResult result{};
    const auto fail = [&](ErrorCode error, Phase phase, std::uint8_t id = 0) {
        result.error = error;
        result.phase = phase;
        result.failed_node = id;
        if (id && !result.members[id - 1].write_attempted)
            result.members[id - 1].error = error;
        return result;
    };
    if (!Validate())
        return fail(ErrorCode::EInvalidConfig, Phase::Eligibility);
    std::uint32_t configured = 0;
    std::size_t selected = 0;
    for (const auto& c : config_.nodes) {
        configured |= NodeBit(c.node_id);
        if (mask & NodeBit(c.node_id))
            ++selected;
    }
    if (!confirmed || selected < 2 || selected > kMaxManagedGroupMembers ||
        (mask & ~configured) != 0)
        return fail(ErrorCode::EInvalidRequest, Phase::Eligibility);
    if (busy_ || AnyMotionActive())
        return fail(ErrorCode::EDeviceBusy, Phase::Eligibility);

    if (peer_timeout_node_mask_ != 0)
        return fail(ErrorCode::ECommandRejected, Phase::Eligibility);

    // Raw count limits are tied to the old origin; retain the group interlock.
    // Physical millimeter bounds intentionally apply to the new origin after repower.
    for (const auto& c : config_.nodes) {
        if (!(mask & NodeBit(c.node_id)))
            continue;
        if (c.soft_min_raw || c.soft_max_raw)
            return fail(ErrorCode::ECommandRejected, Phase::Range, c.node_id);
    }
    for (const auto& c : config_.nodes) {
        const auto& s = nodes_[c.node_id - 1].snapshot;
        if (s.device_fault ||
            ((mask & NodeBit(c.node_id)) &&
             (s.isolated || s.mechanical_zero_attempted || s.brake_tainted)))
            return fail(ErrorCode::ECommandRejected, Phase::Eligibility, c.node_id);
    }

    BusyGuard guard(busy_);
    std::array<std::uint64_t, 32> oldest{};
    for (const auto& c : config_.nodes) {
        if (!(mask & NodeBit(c.node_id)))
            continue;
        auto& node = nodes_[c.node_id - 1];
        const auto stable = ObserveStable(node, true, false, &oldest[c.node_id - 1]);
        if (!stable)
            return fail(stable.code(), Phase::Stability, c.node_id);
    }
    for (const auto& c : config_.nodes) {
        if (!(mask & NodeBit(c.node_id)))
            continue;
        // Before the first write this is the final admission gate. A previous
        // ACK can consume the freshness budget; never refresh/retry mid-write.
        const auto now = clock_();
        for (const auto& peer : config_.nodes) {
            if (!(mask & NodeBit(peer.node_id)))
                continue;
            const auto stamp = oldest[peer.node_id - 1];
            const auto age = std::uint64_t(peer.max_preflight_age.count()) * 1000;
            const auto newest =
                nodes_[peer.node_id - 1].snapshot.multi_angle_sample.received_mono_us;
            if (stamp == 0 || now < stamp || now < newest || now - stamp > age)
                return fail(ErrorCode::ECommandRejected, Phase::Freshness, peer.node_id);
        }
        auto& member = result.members[c.node_id - 1];
        member = WriteMechanicalZero(nodes_[c.node_id - 1]);
        if (member.error != ErrorCode::Ok)
            return fail(member.error, Phase::Write, c.node_id);
    }
    return result;
}

MaintenanceResult Controller::SetSessionZero(std::uint8_t id) {
    MaintenanceResult result;
    auto* node = Find(id);
    if (!Validate() || busy_ || !node || AnyMotionActive() || AdmissionBlocked() ||
        node->snapshot.isolated || node->snapshot.mechanical_zero_attempted) {
        result.error = ErrorCode::ECommandRejected;
        return result;
    }
    BusyGuard guard(busy_);
    const auto stable = ObserveStable(*node, false);
    result.error = stable.code();
    if (!stable)
        return result;
    auto& s = node->snapshot;
    if (s.multi_angle_raw < std::numeric_limits<std::int32_t>::min() ||
        s.multi_angle_raw > std::numeric_limits<std::int32_t>::max()) {
        result.error = ErrorCode::ECommandRejected;
        return result;
    }
    s.session_zero_raw = s.multi_angle_raw;
    UpdateUnits(*node);
    result.observation_confirmed = true;
    return result;
}

Result<ActionResult> Controller::RequestStop(std::uint8_t id) {
    if (!Validate())
        return Result<ActionResult>::Err(ErrorCode::EInvalidConfig);
    if (busy_)
        return Result<ActionResult>::Err(ErrorCode::EDeviceBusy);
    auto* node = Find(id);
    if (!node)
        return Result<ActionResult>::Err(ErrorCode::ENotFound);
    BusyGuard guard(busy_);
    if (node->snapshot.managed_group_member) {
        const auto stopped = StopGroup(managed_group_mask_, false);
        if (!stopped)
            group_aborted_ = true;
        return stopped ? Result<ActionResult>::Ok(Action(*node, false))
                       : Result<ActionResult>::Err(stopped.code());
    }
    const auto stopped = SendStop(*node);
    if (!stopped) {
        Isolate(*node, stopped.code(), AbortReason::Transport);
        return Result<ActionResult>::Err(stopped.code());
    }
    if (node->snapshot.automatic_brake_pending)
        node->motion_started_us = clock_();
    return Result<ActionResult>::Ok(Action(*node, false));
}

Status Controller::StartManagedStop(NodeState& node) {
    auto& s = node.snapshot;
    s.automatic_brake_used = true;
    s.automatic_brake_confirmed = false;
    const auto stopped = SendStop(node);
    if (!stopped) {
        Isolate(node, stopped.code(), AbortReason::Transport);
        return stopped;
    }
    if (!s.isolated && !s.mechanical_zero_attempted && BrakeContract(node)) {
        s.automatic_brake_pending = true;
        node.motion_started_us = clock_();
    }
    return Status::Ok();
}

Status Controller::RequestManagedGroupStop(std::uint32_t mask, bool align_brakes) {
    if (!Validate())
        return Status(ErrorCode::EInvalidConfig);
    if (busy_)
        return Status(ErrorCode::EDeviceBusy);
    std::uint32_t configured = 0;
    for (const auto& c : config_.nodes) configured |= NodeBit(c.node_id);
    if (mask == 0 || (mask & ~configured) != 0)
        return Status(ErrorCode::EInvalidRequest);
    if ((mask & managed_group_mask_) != 0)
        mask |= managed_group_mask_;
    BusyGuard guard(busy_);
    bool eligible = align_brakes && !group_stop_alignment_used_ && !group_aborted_ && managed_group_mask_ != 0 &&
                    (mask & managed_group_mask_) == managed_group_mask_;
    unsigned pending = 0;
    for (const auto& node : nodes_) {
        if (!node.snapshot.managed_group_member)
            continue;
        const auto& state = node.snapshot;
        if (node.stop_requested) {
            eligible = false;
        }
        if (state.isolated || state.brake_tainted || state.last_error != ErrorCode::Ok ||
            state.abort_reason != AbortReason::None)
            eligible = false;
        if (state.automatic_brake_pending)
            ++pending;
    }
    const auto stopped = StopGroup(mask, false);
    if (stopped && eligible && pending >= 2) {
        group_stop_alignment_ = true;
        group_stop_alignment_used_ = true;
        group_stop_alignment_clock_us_ = clock_();
    }
    if (!stopped && (mask & managed_group_mask_) != 0)
        group_aborted_ = true;
    return stopped;
}

Result<ActionResult> Controller::RequestManagedStop(std::uint8_t id) {
    if (!Validate())
        return Result<ActionResult>::Err(ErrorCode::EInvalidConfig);
    if (busy_)
        return Result<ActionResult>::Err(ErrorCode::EDeviceBusy);
    auto* node = Find(id);
    if (!node)
        return Result<ActionResult>::Err(ErrorCode::ENotFound);
    BusyGuard guard(busy_);
    const auto stopped = node->snapshot.managed_group_member ? StopGroup(managed_group_mask_, false)
                                                             : StartManagedStop(*node);
    if (!stopped && node->snapshot.managed_group_member)
        group_aborted_ = true;
    if (!stopped)
        return Result<ActionResult>::Err(stopped.code());
    return Result<ActionResult>::Ok(Action(*node, false));
}

}  // namespace km3::drivers::ts5009_36b
