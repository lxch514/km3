#pragma once
#if !defined(KM3_SENSOR_OFFLINE_TEST) || KM3_SENSOR_OFFLINE_TEST != 1
#error "Unverified sensor transport is available only in explicitly isolated offline tests"
#endif
#include "km3/drivers/modbus_rtu.hpp"
#include "nvvv_rs485_driver.hpp"
namespace km3::drivers::nvvv_rs485 {
// Deliberately explicit: an inert example never picks a physical endpoint.
struct OfflineSessionTag {};
inline bool SameSerial(const SerialConfig& a, const SerialConfig& b) {
    return a.baudrate == b.baudrate && a.data_bits == b.data_bits && a.stop_bits == b.stop_bits &&
           a.parity == b.parity && a.read_timeout_ms == b.read_timeout_ms &&
           a.direction_delay_us == b.direction_delay_us;
}
inline bool ValidSerial(const SerialConfig& s) {
    return s.baudrate > 0 && s.data_bits == 8 && (s.stop_bits == 1 || s.stop_bits == 2) &&
           (s.parity == 'N' || s.parity == 'E' || s.parity == 'O') && s.read_timeout_ms > 0 &&
           s.direction_delay_us >= 0;
}
class OfflineSession : public SensorState {
public:
    OfflineSession(OfflineSessionTag, IRs485Device& device, Config config,
                   Clock clock = MonotonicUs)
        : SensorState(config.identity, clock), device_(device), client_(device, config.slave),
          config_(config) {
        configured_ =
            configured_ && ValidSerial(config.serial) &&
            SameSerial(device.Config(), config.serial) && config.slave >= 1 &&
            config.slave <= 247 && config.voltage_v.IsValid() && config.current_a.IsValid() &&
            config.power_w.IsValid() && config.temperature_c.IsValid() &&
            std::isfinite(config.voltage_v_per_count) && config.voltage_v_per_count > 0 &&
            std::isfinite(config.current_a_per_count) && config.current_a_per_count > 0 &&
            std::isfinite(config.power_w_per_count) && config.power_w_per_count > 0 &&
            std::isfinite(config.temperature_c_per_count) && config.temperature_c_per_count > 0 &&
            config.minimum_interval_ms >= 50;  // docs/硬件手册/NVVV-RS485/协议/事实表.md:周期
        if (!configured_) {
            snapshot_.validity = driver::Validity::Fault;
            snapshot_.error = ErrorCode::EInvalidConfig;
            diagnostic_validity_ = driver::Validity::Fault;
        }
    }

    Status SampleOnce() {
        if (!configured_)
            return Status(ErrorCode::EInvalidConfig);
        if (!device_.IsOpen())
            return Fail(ErrorCode::EDeviceOffline);
        const auto started = clock_();
        if (!started || (last_started_ && started < last_started_))
            return Fail(ErrorCode::EVerifyFailed);
        if (last_started_ && started - last_started_ <
                                 static_cast<std::uint64_t>(config_.minimum_interval_ms) * 1000U)
            return Status(ErrorCode::ERateLimit);  // No sleep, retry or TX.
        last_started_ = started;
        const auto response =
            client_.ReadInput(0x0000, 10);  // docs/硬件手册/NVVV-RS485/协议/事实表.md:读数
        if (!response.ok())
            return Fail(response.code());
        const auto received = clock_();
        if (received < started)
            return Fail(ErrorCode::EVerifyFailed);
        const auto decoded = Driver::Decode(response.value().registers, config_);
        if (!decoded.ok())
            return Fail(decoded.code());
        driver::DriverValues values{};
        values.current_a = decoded.value().current_a;
        values.temperature_c = decoded.value().temperature_c;
        values.enabled = decoded.value().enabled;
        const auto status = Commit(received,
                                   driver::FieldMask(driver::ValueField::CurrentA) |
                                       driver::FieldMask(driver::ValueField::TemperatureC) |
                                       driver::FieldMask(driver::ValueField::Enabled),
                                   values);
        if (status.ok())
            reading_ = decoded.value();
        return status;
    }
    Diagnostics ReadDiagnostics() const {
        return {Aged(diagnostic_validity_, snapshot_.received_mono_us), reading_,
                snapshot_.sample_seq, snapshot_.received_mono_us};
    }

private:
    IRs485Device& device_;
    modbus::Client client_;
    Config config_;
    Reading reading_{};
    std::uint64_t last_started_ = 0;
};
}  // namespace km3::drivers::nvvv_rs485
