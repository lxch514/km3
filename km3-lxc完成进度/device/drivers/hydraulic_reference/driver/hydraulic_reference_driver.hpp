#pragma once
#include "sensor_state.hpp"
namespace km3::drivers::hydraulic_reference {
enum class PressureReference { Unknown, Gauge, Absolute, Differential };
// No vendor unit-code mapping: caller supplies normalized unit and reference from a future manual.
enum class Unit { Unknown, Kpa, Mpa };
struct ConversionConfig {
    Unit unit;
    PressureReference reference;
    Range range;
};
inline Result<float> DecodeSignedDecimal(std::uint16_t raw, std::uint16_t decimals,
                                         ConversionConfig config) {
    if (decimals > 4 || config.unit < Unit::Kpa || config.unit > Unit::Mpa ||
        config.reference < PressureReference::Gauge ||
        config.reference > PressureReference::Differential || !config.range.IsValid())
        return Result<float>::Err(ErrorCode::EInvalidConfig);
    const std::int32_t signed_value = raw < 32768U ? raw : static_cast<std::int32_t>(raw) - 65536;
    constexpr float divisors[] = {1, 10, 100, 1000,
                                  10000};  // docs/硬件手册/水压变送器/协议/事实表.md:换算
    const float value = signed_value / divisors[decimals];
    if (!config.range.Contains(value))
        return Result<float>::Err(ErrorCode::EVerifyFailed);
    return Result<float>::Ok(value);
}
class Driver final : public SensorState {
public:
    explicit Driver(Identity identity, Clock clock = MonotonicUs) : SensorState(identity, clock) {
        if (configured_) {
            snapshot_.validity = driver::Validity::Unsupported;
            snapshot_.error = ErrorCode::EInvalidConfig;
        }
    }
    // No port, HAL, slave, register or physical range binding for an unknown model.
};
}  // namespace km3::drivers::hydraulic_reference
