#pragma once
#include "sensor_state.hpp"
#include <array>
#include <vector>
namespace km3::drivers::wtgahrs02a_reference {
struct AttitudeConfig {
    Range angle_deg;
    Range temperature_c;
    float angle_deg_per_count;
    float temperature_c_per_count;
};
struct Attitude {
    std::array<float, 3> angle_deg;
    float temperature_c;
};
// Clean-room candidate decoding of already validated register words ONLY.
// No SDK include/call, request builder, calibration, GPS or physical model claim.
inline Result<Attitude> DecodeAttitude(const std::vector<std::uint16_t>& words,
                                       AttitudeConfig config) {
    if (words.size() != 4 || !config.angle_deg.IsValid() || !config.temperature_c.IsValid())
        return Result<Attitude>::Err(ErrorCode::EInvalidRequest);
    if (!std::isfinite(config.angle_deg_per_count) || config.angle_deg_per_count <= 0 ||
        !std::isfinite(config.temperature_c_per_count) || config.temperature_c_per_count <= 0)
        return Result<Attitude>::Err(ErrorCode::EInvalidConfig);
    Attitude out{};
    for (std::size_t i = 0; i < words.size(); ++i) {
        const auto value = words[i] < 32768U ? static_cast<std::int32_t>(words[i])
                                             : static_cast<std::int32_t>(words[i]) - 65536;
        if (i < 3) {
            out.angle_deg[i] =
                value * config.angle_deg_per_count;  // docs/硬件手册/WTGAHRS02A/协议/事实表.md:换算
            if (!config.angle_deg.Contains(out.angle_deg[i]))
                return Result<Attitude>::Err(ErrorCode::EVerifyFailed);
        } else {
            out.temperature_c =
                value *
                config.temperature_c_per_count;  // docs/硬件手册/WTGAHRS02A/协议/事实表.md:换算
            if (!config.temperature_c.Contains(out.temperature_c))
                return Result<Attitude>::Err(ErrorCode::EVerifyFailed);
        }
    }
    return Result<Attitude>::Ok(out);
}
class Driver final : public SensorState {
public:
    explicit Driver(Identity identity, Clock clock = MonotonicUs) : SensorState(identity, clock) {
        if (configured_) {
            snapshot_.validity = driver::Validity::Unsupported;
            snapshot_.error = ErrorCode::EInvalidConfig;
        }
    }
    // No wire sampling: source physical identity is SINDT-485, compatible protocol only.
};
}  // namespace km3::drivers::wtgahrs02a_reference
