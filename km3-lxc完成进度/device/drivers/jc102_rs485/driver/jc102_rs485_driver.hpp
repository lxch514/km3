#pragma once
#include "km3/hal/rs485_device.hpp"
#include "sensor_state.hpp"
#include <algorithm>
#include <array>
#include <vector>
namespace km3::drivers::jc102_rs485 {
enum class PressureReference { Unknown, Gauge, Absolute, Differential };
struct Config {
    Identity identity;
    SerialConfig serial;
    std::uint8_t slave;
    Range pressure_kpa;
    PressureReference reference;
    float kpa_per_count;
};
struct Diagnostics {
    driver::Validity validity;
    std::int32_t raw_counts;
    float pressure_kpa;
    PressureReference reference;
    std::uint64_t sequence;
    std::uint64_t received_mono_us;
    SampleTimeSource sample_time_source = SampleTimeSource::HostReceive;
};
class Driver final : public SensorState {
public:
    explicit Driver(Identity identity, Clock clock = MonotonicUs) : SensorState(identity, clock) {
        if (configured_) {
            snapshot_.validity = driver::Validity::Unsupported;
            snapshot_.error = ErrorCode::EInvalidConfig;
        }
    }
    static Result<float> Decode(std::uint16_t raw, Range range, float kpa_per_count) {
        if (!std::isfinite(kpa_per_count) || kpa_per_count <= 0)
            return Result<float>::Err(ErrorCode::EInvalidConfig);
        // Per-count scale is explicit configuration; source candidates stay unverified. See
        // docs/硬件手册/JC-102-RS485/协议/事实表.md:换算
        const std::int32_t value = raw < 32768U ? raw : static_cast<std::int32_t>(raw) - 65536;
        const float pressure = value * kpa_per_count;
        if (!range.Contains(pressure))
            return Result<float>::Err(ErrorCode::EVerifyFailed);
        return Result<float>::Ok(pressure);
    }
};
}  // namespace km3::drivers::jc102_rs485
