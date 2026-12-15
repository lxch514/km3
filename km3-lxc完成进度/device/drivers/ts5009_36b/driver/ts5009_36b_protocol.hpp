#pragma once
// Fixed-size pure codec. Encoding is not authorization to send or move hardware.
#include "km3/driver_api.hpp"
#include <array>
#include <cstdint>

namespace km3::drivers::ts5009_36b {

// Pure wire value, independent of transport and therefore usable without IO.
struct OfflineFrame {
    std::uint32_t id;
    bool extended;
    bool remote;
    bool fd;
    std::uint8_t size;
    std::array<std::uint8_t, 8> bytes;
    bool bitrate_switch = false;
};
struct OfflineConfig {
    driver::InstanceId instance_id;
    driver::BootId boot_id;
    std::uint8_t node_id;
    double reduction_ratio;  // motor revolutions / output revolution
    int direction;           // exactly +1 or -1, output to motor sign
    double iq_amp_per_raw;
    std::int32_t max_torque_raw;
    std::int32_t max_speed_centidps;
    std::int32_t min_angle_centideg;
    std::int32_t max_angle_centideg;
    std::uint16_t max_position_speed_dps;
    std::int32_t max_acceleration_dps2;
    std::uint32_t max_age_ms;
};
Status ValidateConfig(const OfflineConfig& config) noexcept;
enum class PositionMode { Multi, MultiLimited, Single, SingleLimited, Increment, IncrementLimited };
enum class Spin : std::uint8_t { Clockwise = 0, Counterclockwise = 1 };
enum class BrakeState : std::uint8_t { Unknown, Applied, Released };
enum class ReadKind {
    Status1,
    Status2,
    Pid,
    Acceleration,
    Encoder,
    MultiAngle,
    SingleAngle,
    Status3,
    Brake,
    MaxTorque
};
enum class Storage { Ram, Rom };
struct Pid {
    std::array<std::uint8_t, 6> values;
};
struct Status1 {
    std::int8_t temperature_c;
    std::uint16_t voltage_centivolt;
    std::uint16_t current_centiamp;
    std::uint8_t motor_state;
    std::uint8_t error;
    bool undervoltage;
    bool overtemperature;
    std::uint8_t unknown_error_bits;
};
struct Status2 {
    std::int8_t temperature_c;
    std::int16_t iq_raw;
    std::int16_t speed_dps;
    std::uint16_t encoder;
};

struct Encoder {
    std::uint16_t position;
    std::uint16_t raw;
    std::uint16_t offset;
};
struct Status3 {
    std::int8_t temperature_c;
    std::array<std::int16_t, 3> phase_current_raw;
};

class Codec final {
public:
    explicit Codec(const OfflineConfig& config) : config_(config) {}
    Result<OfflineFrame> Read(ReadKind kind) const;
    Result<OfflineFrame> Torque(std::int32_t raw) const;
    Result<OfflineFrame> Speed(std::int64_t centidps) const;
    Result<OfflineFrame> Position(PositionMode mode, std::int64_t centideg, std::uint32_t speed_dps,
                                  Spin spin) const;
    Result<OfflineFrame> Stop() const;
    Result<OfflineFrame> Run() const;
    Result<OfflineFrame> Brake(BrakeState state) const;
    // Legacy write signatures remain for source compatibility, but always fail.
    // No public encoding path can produce persistent/configuration writes.
    Result<OfflineFrame> WritePid(Storage storage, const Pid& pid) const;
    Result<OfflineFrame> WriteAcceleration(std::int64_t dps2) const;
    Result<OfflineFrame> SetCurrentZero() const;
    Result<OfflineFrame> WriteZeroOffset(std::uint16_t offset) const;
    Result<std::int32_t> OutputRpmToSpeed(double rpm) const;
    Result<std::int32_t> OutputDegreesToAngle(double degrees) const;
    Result<Status1> DecodeStatus1(const OfflineFrame& frame) const;
    Result<Status2> DecodeStatus2(const OfflineFrame& frame) const;
    Result<Status3> DecodeStatus3(const OfflineFrame& frame) const;
    Result<BrakeState> DecodeBrake(const OfflineFrame& frame) const;
    Result<Pid> DecodePid(const OfflineFrame& frame) const;
    Result<std::int32_t> DecodeAcceleration(const OfflineFrame& frame) const;
    Result<Encoder> DecodeEncoder(const OfflineFrame& frame) const;
    Result<std::int64_t> DecodeMultiAngle(const OfflineFrame& frame) const;
    Result<std::uint32_t> DecodeSingleAngle(const OfflineFrame& frame) const;
    Result<std::uint16_t> DecodeZero(const OfflineFrame& frame) const;

private:
    bool Matches(const OfflineFrame& frame) const;
    Result<OfflineFrame> Empty(std::uint8_t command) const;
    OfflineConfig config_;
};
}  // namespace km3::drivers::ts5009_36b
