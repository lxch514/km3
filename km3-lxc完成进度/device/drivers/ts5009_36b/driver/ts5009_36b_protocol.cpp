#include "ts5009_36b_protocol.hpp"
#include <cmath>
#include <limits>

namespace km3::drivers::ts5009_36b {
namespace {
constexpr std::uint8_t kStatus1 =
    0x9A;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
constexpr std::uint8_t kStatus2 =
    0x9C;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p6
constexpr std::uint8_t kStatus3 =
    0x9D;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p7
constexpr std::uint8_t kTorque =
    0xA1;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p10
constexpr std::uint8_t kSpeed =
    0xA2;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p10
constexpr std::uint8_t kReadPid =
    0x30;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p14
constexpr std::uint8_t kReadAccel =
    0x33;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p15
constexpr std::uint8_t kEncoder =
    0x90;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p16
constexpr std::uint8_t kMulti =
    0x92;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p17
constexpr std::uint8_t kSingle =
    0x94;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p18
constexpr std::uint8_t kBrake = 0x8C, kStop = 0x81,
                       kRun =
                           0x88;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p8
// 0x37 is an explicit M37 read-only exception, retained raw, not a verified layout.
constexpr std::uint8_t kReadMaxTorque =
    0x37;  // docs/硬件手册/TS5009-36B/协议/原厂示例及命令清单-摘录.md#test-txt-torque
constexpr std::uint32_t kCanBase =
    0x140;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
std::uint16_t U16(const OfflineFrame& f, std::size_t at) {
    return static_cast<std::uint16_t>(f.bytes[at] | (std::uint16_t(f.bytes[at + 1]) << 8U));
}
std::int16_t I16(const OfflineFrame& f, std::size_t at) {
    const auto v = U16(f, at);
    return static_cast<std::int16_t>(v < 32768U ? v : std::int32_t(v) - 65536);
}
std::uint32_t U32(const OfflineFrame& f, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) value |= std::uint32_t(f.bytes[at + i]) << (8U * i);
    return value;
}
std::int32_t I32(const OfflineFrame& f) {
    const auto v = U32(f, 4);
    return static_cast<std::int32_t>(v <= 2147483647U ? std::int64_t(v)
                                                      : std::int64_t(v) - 4294967296LL);
}
void Put(OfflineFrame& f, std::size_t at, std::uint32_t value, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i)
        f.bytes[at + i] = static_cast<std::uint8_t>(value >> (8U * i));
}
template <class T>
Result<T> Invalid() {
    return Result<T>::Err(ErrorCode::EInvalidRequest);
}
}  // namespace
Status ValidateConfig(const OfflineConfig& c) noexcept {
    if (c.instance_id == 0 || !driver::IsValidBootId(c.boot_id) || c.node_id == 0 ||
        c.node_id > 32 || !std::isfinite(c.reduction_ratio) || c.reduction_ratio <= 0 ||
        (c.direction != 1 && c.direction != -1) || !std::isfinite(36000.0 * c.reduction_ratio) ||
        !std::isfinite(c.iq_amp_per_raw) || c.iq_amp_per_raw <= 0 ||
        !std::isfinite(c.iq_amp_per_raw * 32768.0) ||
        c.iq_amp_per_raw * 32768.0 > std::numeric_limits<float>::max() || c.max_torque_raw <= 0 ||
        c.max_torque_raw > 2048 || c.max_speed_centidps <= 0 || c.max_speed_centidps > 7200000 ||
        c.min_angle_centideg >= c.max_angle_centideg || c.max_position_speed_dps == 0 ||
        c.max_acceleration_dps2 <= 0 || c.max_age_ms == 0)
        return Status(ErrorCode::EInvalidConfig);
    return Status::Ok();
}
bool Codec::Matches(const OfflineFrame& f) const {
    return ValidateConfig(config_).ok() && f.id == kCanBase + config_.node_id && !f.extended &&
           !f.remote && !f.fd && !f.bitrate_switch && f.size == 8;
}
Result<OfflineFrame> Codec::Empty(std::uint8_t command) const {
    if (!ValidateConfig(config_).ok())
        return Result<OfflineFrame>::Err(ErrorCode::EInvalidConfig);
    OfflineFrame frame{};
    frame.id = kCanBase + config_.node_id;
    frame.size = 8;
    frame.bytes[0] = command;
    return Result<OfflineFrame>::Ok(frame);
}
Result<OfflineFrame> Codec::Read(ReadKind kind) const {
    switch (kind) {
    case ReadKind::Status1:
        return Empty(kStatus1);
    case ReadKind::Status2:
        return Empty(kStatus2);
    case ReadKind::Pid:
        return Empty(kReadPid);
    case ReadKind::Acceleration:
        return Empty(kReadAccel);
    case ReadKind::Encoder:
        return Empty(kEncoder);
    case ReadKind::MultiAngle:
        return Empty(kMulti);
    case ReadKind::SingleAngle:
        return Empty(kSingle);
    case ReadKind::Status3:
        return Empty(kStatus3);
    case ReadKind::Brake: {
        auto frame = Empty(kBrake);
        if (frame)
            frame.value().bytes[1] =
                0x10;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p8
        return frame;
    }
    case ReadKind::MaxTorque:
        return Empty(kReadMaxTorque);
    }
    return Invalid<OfflineFrame>();
}
Result<OfflineFrame> Codec::Torque(std::int32_t raw) const {
    if (std::int64_t(raw) < -std::int64_t(config_.max_torque_raw) || raw > config_.max_torque_raw)
        return Invalid<OfflineFrame>();
    auto f = Empty(kTorque);
    if (f)
        Put(f.value(), 4, static_cast<std::uint32_t>(raw), 2);
    return f;
}
Result<OfflineFrame> Codec::Speed(std::int64_t raw) const {
    if (raw < -std::int64_t(config_.max_speed_centidps) || raw > config_.max_speed_centidps)
        return Invalid<OfflineFrame>();
    auto f = Empty(kSpeed);
    if (f)
        Put(f.value(), 4, static_cast<std::uint32_t>(raw), 4);
    return f;
}
Result<OfflineFrame> Codec::Position(PositionMode mode, std::int64_t raw, std::uint32_t speed,
                                     Spin spin) const {
    std::uint8_t cmd = 0;
    bool single = false, limited = false;
    switch (mode) {
    case PositionMode::Multi:
        cmd = 0xA3;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p11
        break;
    case PositionMode::MultiLimited:
        cmd = 0xA4;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p11
        limited = true;
        break;
    case PositionMode::Single:
        cmd = 0xA5;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p12
        single = true;
        break;
    case PositionMode::SingleLimited:
        cmd = 0xA6;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p12
        single = true;
        limited = true;
        break;
    case PositionMode::Increment:
        cmd = 0xA7;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p13
        break;
    case PositionMode::IncrementLimited:
        cmd = 0xA8;  // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p13
        limited = true;
        break;
    default:
        return Invalid<OfflineFrame>();
    }
    if (raw < config_.min_angle_centideg || raw > config_.max_angle_centideg ||
        (single && (raw < 0 || raw > std::numeric_limits<std::uint32_t>::max() ||
                    static_cast<double>(raw) >= 36000.0 * config_.reduction_ratio)) ||
        (limited ? (speed == 0 || speed > 65535 || speed > config_.max_position_speed_dps)
                 : speed != 0) ||
        (spin != Spin::Clockwise && spin != Spin::Counterclockwise) ||
        (!single && spin != Spin::Clockwise))
        return Invalid<OfflineFrame>();
    auto f = Empty(cmd);
    if (f) {
        f.value().bytes[1] = static_cast<std::uint8_t>(spin);
        Put(f.value(), 2, speed, 2);
        Put(f.value(), 4, static_cast<std::uint32_t>(raw), 4);
    }
    return f;
}
Result<OfflineFrame> Codec::Stop() const {
    return Empty(kStop);
}
Result<OfflineFrame> Codec::Run() const {
    return Empty(kRun);
}
Result<OfflineFrame> Codec::Brake(BrakeState state) const {
    if (state != BrakeState::Applied && state != BrakeState::Released)
        return Invalid<OfflineFrame>();
    auto frame = Empty(kBrake);
    if (frame)
        frame.value().bytes[1] = state == BrakeState::Applied ? 0 : 1;
    return frame;
}
Result<OfflineFrame> Codec::WritePid(Storage, const Pid&) const {
    return Result<OfflineFrame>::Err(ErrorCode::ECommandRejected);
}
Result<OfflineFrame> Codec::WriteAcceleration(std::int64_t) const {
    return Result<OfflineFrame>::Err(ErrorCode::ECommandRejected);
}
Result<OfflineFrame> Codec::SetCurrentZero() const {
    return Result<OfflineFrame>::Err(ErrorCode::ECommandRejected);
}
Result<OfflineFrame> Codec::WriteZeroOffset(std::uint16_t) const {
    return Result<OfflineFrame>::Err(ErrorCode::ECommandRejected);
}
Result<std::int32_t> Codec::OutputRpmToSpeed(double rpm) const {
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p11
    const double raw = rpm * 600.0 * config_.reduction_ratio * config_.direction;
    if (!ValidateConfig(config_).ok() || !std::isfinite(raw) || raw < -config_.max_speed_centidps ||
        raw > config_.max_speed_centidps)
        return Invalid<std::int32_t>();
    return Result<std::int32_t>::Ok(static_cast<std::int32_t>(std::llround(raw)));
}
Result<std::int32_t> Codec::OutputDegreesToAngle(double degrees) const {
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p11
    const double raw = degrees * 100.0 * config_.reduction_ratio * config_.direction;
    if (!ValidateConfig(config_).ok() || !std::isfinite(raw) || raw < config_.min_angle_centideg ||
        raw > config_.max_angle_centideg)
        return Invalid<std::int32_t>();
    return Result<std::int32_t>::Ok(static_cast<std::int32_t>(std::llround(raw)));
}
Result<Status1> Codec::DecodeStatus1(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kStatus1)
        return Invalid<Status1>();
    Status1 s{};
    s.temperature_c =
        static_cast<std::int8_t>(f.bytes[1] < 128 ? f.bytes[1] : int(f.bytes[1]) - 256);
    s.voltage_centivolt = U16(f, 2);
    s.current_centiamp = U16(f, 4);
    s.motor_state = f.bytes[6];
    s.error = f.bytes[7];
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p6
    s.undervoltage = (s.error & 0x01U) != 0;
    s.overtemperature = (s.error & 0x08U) != 0;
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p6
    s.unknown_error_bits = static_cast<std::uint8_t>(s.error & 0xF6U);
    return Result<Status1>::Ok(s);
}
Result<Status2> Codec::DecodeStatus2(const OfflineFrame& f) const {
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p7
    if (!Matches(f) || !(f.bytes[0] == kStatus2 || (f.bytes[0] >= 0xA1 && f.bytes[0] <= 0xA8)))
        return Invalid<Status2>();
    return Result<Status2>::Ok(
        {static_cast<std::int8_t>(f.bytes[1] < 128 ? f.bytes[1] : int(f.bytes[1]) - 256), I16(f, 2),
         I16(f, 4), U16(f, 6)});
}
Result<Pid> Codec::DecodePid(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kReadPid || f.bytes[1])
        return Invalid<Pid>();
    Pid pid{};
    for (std::size_t i = 0; i < 6; ++i) pid.values[i] = f.bytes[i + 2];
    return Result<Pid>::Ok(pid);
}
Result<std::int32_t> Codec::DecodeAcceleration(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kReadAccel || f.bytes[1] || f.bytes[2] || f.bytes[3])
        return Invalid<std::int32_t>();
    return Result<std::int32_t>::Ok(I32(f));
}
Result<Encoder> Codec::DecodeEncoder(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kEncoder || f.bytes[1])
        return Invalid<Encoder>();
    return Result<Encoder>::Ok({U16(f, 2), U16(f, 4), U16(f, 6)});
}
Result<std::int64_t> Codec::DecodeMultiAngle(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kMulti)
        return Invalid<std::int64_t>();
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 7; ++i) value |= std::uint64_t(f.bytes[i + 1]) << (8U * i);
    // Sign extension via subtraction avoids implementation-defined unsigned-to-signed overflow.
    const std::int64_t signed_value =
        static_cast<std::int64_t>(value) - ((f.bytes[7] & 128U) ? (std::int64_t(1) << 56U) : 0);
    return Result<std::int64_t>::Ok(signed_value);
}
Result<std::uint32_t> Codec::DecodeSingleAngle(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kSingle || f.bytes[1] || f.bytes[2] || f.bytes[3])
        return Invalid<std::uint32_t>();
    const auto raw = U32(f, 4);
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p18
    if (static_cast<double>(raw) >= 36000.0 * config_.reduction_ratio)
        return Invalid<std::uint32_t>();
    return Result<std::uint32_t>::Ok(raw);
}
Result<Status3> Codec::DecodeStatus3(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kStatus3)
        return Invalid<Status3>();
    return Result<Status3>::Ok(
        {static_cast<std::int8_t>(f.bytes[1] < 128 ? f.bytes[1] : int(f.bytes[1]) - 256),
         {I16(f, 2), I16(f, 4), I16(f, 6)}});
}
Result<BrakeState> Codec::DecodeBrake(const OfflineFrame& f) const {
    if (!Matches(f) || f.bytes[0] != kBrake || f.bytes[1] > 1)
        return Invalid<BrakeState>();
    for (std::size_t i = 2; i < 8; ++i)
        if (f.bytes[i] != 0)
            return Invalid<BrakeState>();
    return Result<BrakeState>::Ok(f.bytes[1] == 0 ? BrakeState::Applied : BrakeState::Released);
}
Result<std::uint16_t> Codec::DecodeZero(const OfflineFrame&) const {
    // Conflicting zero-write examples are not interpreted as verified readback.
    return Result<std::uint16_t>::Err(ErrorCode::ECommandRejected);
}
}  // namespace km3::drivers::ts5009_36b
