#include "p65max_s_protocol.hpp"
#include <algorithm>
#include <cmath>

namespace km3::drivers::p65max_s {
namespace {
std::uint16_t Read16(const std::uint8_t* p) {
    return p[0] | (std::uint16_t(p[1]) << 8U);
}
void Write16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>(value);
    p[1] = static_cast<std::uint8_t>(value >> 8U);
}
bool Within(double value, double lo, double hi) {
    return std::isfinite(value) && value >= lo && value <= hi;
}
// Manual defines both endpoints and exact midpoint 0x8000. Piecewise interpolation
// preserves all three; a uniform 65535-span affine map would decode midpoint as nonzero.
std::uint16_t SignedEncode(double v, double max) {
    return static_cast<std::uint16_t>(std::lround(32768.0 + v / max * (v < 0 ? 32768 : 32767)));
}
double SignedDecode(std::uint16_t v, double max) {
    return (static_cast<double>(v) - 32768) / (v < 32768 ? 32768 : 32767) * max;
}
Result<CanFrame> Base(std::uint8_t joint_id, std::uint16_t msgid) {
    if (joint_id < 1 || joint_id > 6 || msgid == 0)
        return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    CanFrame f;
    f.fd = true;
    f.bitrate_switch = true;
    f.dlc = 64;
    Write16(f.data.data(), msgid);
    constexpr std::uint8_t neutral[]{0, 0x80, 0, 0x80, 0, 0, 0, 0, 0, 0x80};
    for (unsigned slot = 0; slot < 6; ++slot)
        std::copy(std::begin(neutral), std::end(neutral), f.data.begin() + 2 + 10 * slot);
    return Result<CanFrame>::Ok(f);
}
}  // namespace
Result<double> QuantizePositionRad(double position_rad) {
    if (!Within(position_rad, -kPositionMaxRad, kPositionMaxRad))
        return Result<double>::Err(ErrorCode::EInvalidRequest);
    return Result<double>::Ok(
        SignedDecode(SignedEncode(position_rad, kPositionMaxRad), kPositionMaxRad));
}
Result<CanFrame> Encode(std::uint8_t joint_id, std::uint16_t msgid, const Command& c) {
    if (!Within(c.position_rad, -kPositionMaxRad, kPositionMaxRad) ||
        !Within(c.velocity_rad_s, -kVelocityMaxRadS, kVelocityMaxRadS) ||
        !Within(c.torque_nm, -kTorqueMaxNm, kTorqueMaxNm) || !Within(c.kp, 0, kKpMax) ||
        !Within(c.kd, 0, kKdMax))
        return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    auto result = Base(joint_id, msgid);
    if (!result)
        return result;
    auto* p = result.value().data.data() + 2 + 10 * (joint_id - 1);
    Write16(p, SignedEncode(c.position_rad, kPositionMaxRad));
    Write16(p + 2, SignedEncode(c.velocity_rad_s, kVelocityMaxRadS));
    Write16(p + 4, static_cast<std::uint16_t>(std::lround(c.kp / kKpMax * 65535)));
    Write16(p + 6, static_cast<std::uint16_t>(std::lround(c.kd / kKdMax * 65535)));
    Write16(p + 8, SignedEncode(c.torque_nm, kTorqueMaxNm));
    return result;
}
Result<CanFrame> EncodeSpecial(std::uint8_t joint_id, std::uint16_t msgid, Special special) {
    if (special != Special::Enable && special != Special::Disable &&
        special != Special::MechanicalZero)
        return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    auto result = Base(joint_id, msgid);
    if (!result)
        return result;
    auto* p = result.value().data.data() + 2 + 10 * (joint_id - 1);
    std::fill(p, p + 9, 0xFF);
    p[9] = static_cast<std::uint8_t>(special);
    return result;
}
Result<Feedback> Decode(std::uint8_t joint_id, const CanFrame& f) {
    if (joint_id < 1 || joint_id > 6 || f.id != joint_id || !f.fd || f.extended || f.remote ||
        f.dlc != 12)
        return Result<Feedback>::Err(ErrorCode::EInvalidRequest);
    Feedback out;
    out.msgid = Read16(f.data.data());
    out.position_rad = SignedDecode(Read16(f.data.data() + 2), kPositionMaxRad);
    out.velocity_rad_s = SignedDecode(Read16(f.data.data() + 4), kVelocityMaxRadS);
    out.torque_nm = SignedDecode(Read16(f.data.data() + 6), kTorqueMaxNm);
    out.temperature_c = static_cast<int>(f.data[8]) - 40;
    out.status = f.data[9];
    out.voltage_v = f.data[10];
    return Result<Feedback>::Ok(out);
}
}  // namespace km3::drivers::p65max_s
