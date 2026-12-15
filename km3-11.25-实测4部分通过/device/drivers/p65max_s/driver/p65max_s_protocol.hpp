#pragma once
#include "km3/hal/can_device.hpp"

namespace km3::drivers::p65max_s {
// Manufacturer CANFD通信协议 §3.3.4, P65MAX-S row. Wire quantities are output-shaft SI.
inline constexpr double kPositionMaxRad = 12.5;
inline constexpr double kVelocityMaxRadS = 65;
inline constexpr double kTorqueMaxNm = 100;
inline constexpr double kKpMax = 500;
inline constexpr double kKdMax = 5;
inline constexpr double kPi = 3.14159265358979323846;
constexpr double DegToRad(double deg) {
    return deg * kPi / 180;
}
constexpr double RadToDeg(double rad) {
    return rad * 180 / kPi;
}
struct Command {
    double position_rad = 0;
    double velocity_rad_s = 0;
    double kp = 0;
    double kd = 0;
    double torque_nm = 0;
};
enum class Special : std::uint8_t { Enable = 0xFC, Disable = 0xFD, MechanicalZero = 0xEF };
struct Feedback {
    std::uint16_t msgid = 0;
    double position_rad = 0;
    double velocity_rad_s = 0;
    double torque_nm = 0;
    int temperature_c = 0;
    std::uint8_t status = 0;
    std::uint8_t voltage_v = 0;
    bool Enabled() const { return (status & 1U) != 0; }
    std::uint8_t FaultBits() const { return status & 0x7EU; }
};
// Reject all nonfinite/out-of-range values; never silently clamp caller commands.
Result<double> QuantizePositionRad(double position_rad);
Result<CanFrame> Encode(std::uint8_t joint_id, std::uint16_t msgid, const Command& command);
Result<CanFrame> EncodeSpecial(std::uint8_t joint_id, std::uint16_t msgid, Special special);
Result<Feedback> Decode(std::uint8_t joint_id, const CanFrame& frame);
}  // namespace km3::drivers::p65max_s
