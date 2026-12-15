#pragma once
#include "km3/hal/rs485_device.hpp"
#include "sensor_state.hpp"
#include <algorithm>
#include <array>
#include <vector>
namespace km3::drivers::sht30_rs485 {
struct Config {
    Identity identity;
    SerialConfig serial;
    std::uint8_t slave;
    Range temperature_c;
    Range humidity_rh;
    float temperature_c_per_count;
    float humidity_rh_per_count;
};
struct Reading {
    std::uint16_t raw_temperature;
    std::uint16_t raw_humidity;
    float temperature_c;
    float humidity_rh;
};
struct Diagnostics {
    driver::Validity validity;
    Reading last_good;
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
    static Result<Reading> Decode(std::uint16_t temperature, std::uint16_t humidity, Range t_range,
                                  Range h_range, float temperature_c_per_count,
                                  float humidity_rh_per_count) {
        if (!std::isfinite(temperature_c_per_count) || temperature_c_per_count <= 0 ||
            !std::isfinite(humidity_rh_per_count) || humidity_rh_per_count <= 0)
            return Result<Reading>::Err(ErrorCode::EInvalidConfig);
        // Offset encoding, NOT int16 two's complement.
        // docs/硬件手册/SHT30-RS485/协议/事实表.md:换算
        const std::int32_t t_counts =
            temperature < 10000U ? temperature : -(static_cast<int>(temperature) - 10000);
        const float t = t_counts * temperature_c_per_count;
        const float h = humidity * humidity_rh_per_count;
        if (!t_range.Contains(t) || !h_range.Contains(h) || h < 0 || h > 100)
            return Result<Reading>::Err(ErrorCode::EVerifyFailed);
        return Result<Reading>::Ok({temperature, humidity, t, h});
    }
};
}  // namespace km3::drivers::sht30_rs485
