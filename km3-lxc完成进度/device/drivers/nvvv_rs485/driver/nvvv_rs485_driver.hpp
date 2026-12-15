#pragma once
#include "km3/hal/rs485_device.hpp"
#include "sensor_state.hpp"
#include <algorithm>
#include <array>
#include <vector>
namespace km3::drivers::nvvv_rs485 {
struct Config {
    Identity identity;
    SerialConfig serial;
    std::uint8_t slave;
    Range voltage_v;
    Range current_a;
    Range power_w;
    Range temperature_c;
    float voltage_v_per_count;
    float current_a_per_count;
    float power_w_per_count;
    float temperature_c_per_count;
    std::uint32_t minimum_interval_ms;  // Must also meet the unverified source minimum.
};
struct Reading {
    std::array<std::uint16_t, 10> raw;
    float voltage_v;
    float current_a;
    float power_w;
    float temperature_c;
    std::uint8_t output_mode;
    bool enabled;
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
    static Result<Reading> Decode(const std::vector<std::uint16_t>& raw, const Config& config) {
        if (!std::isfinite(config.voltage_v_per_count) || config.voltage_v_per_count <= 0 ||
            !std::isfinite(config.current_a_per_count) || config.current_a_per_count <= 0 ||
            !std::isfinite(config.power_w_per_count) || config.power_w_per_count <= 0 ||
            !std::isfinite(config.temperature_c_per_count) || config.temperature_c_per_count <= 0)
            return Result<Reading>::Err(ErrorCode::EInvalidConfig);
        if (raw.size() != 10 || raw[4] > 2 || raw[5] > 1 || raw[6] < 1 || raw[6] > 247 ||
            raw[6] != config.slave || raw[7] > 1 || raw[8] > 255 || raw[9] > 247)
            return Result<Reading>::Err(ErrorCode::EVerifyFailed);
        Reading reading{};
        std::copy(raw.begin(), raw.end(), reading.raw.begin());
        // Source defines unsigned electrical and temperature counts. Do not invent negative
        // temperature encoding.
        reading.voltage_v =
            raw[0] * config.voltage_v_per_count;  // docs/硬件手册/NVVV-RS485/协议/事实表.md:换算
        reading.current_a = raw[1] * config.current_a_per_count;
        reading.power_w = raw[2] * config.power_w_per_count;
        reading.temperature_c = raw[3] * config.temperature_c_per_count;
        reading.output_mode = static_cast<std::uint8_t>(raw[4]);
        reading.enabled = raw[5] != 0;
        if (!config.voltage_v.Contains(reading.voltage_v) ||
            !config.current_a.Contains(reading.current_a) ||
            !config.power_w.Contains(reading.power_w) ||
            !config.temperature_c.Contains(reading.temperature_c))
            return Result<Reading>::Err(ErrorCode::EVerifyFailed);
        return Result<Reading>::Ok(reading);
    }
};
}  // namespace km3::drivers::nvvv_rs485
