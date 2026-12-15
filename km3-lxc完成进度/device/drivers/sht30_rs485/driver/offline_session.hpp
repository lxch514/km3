#pragma once
#if !defined(KM3_SENSOR_OFFLINE_TEST) || KM3_SENSOR_OFFLINE_TEST != 1
#error "Unverified sensor transport is available only in explicitly isolated offline tests"
#endif
#include "km3/drivers/modbus_rtu.hpp"
#include "sht30_rs485_driver.hpp"
namespace km3::drivers::sht30_rs485 {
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
            config.slave <= 247 && config.temperature_c.IsValid() && config.humidity_rh.IsValid() &&
            config.humidity_rh.minimum >= 0 && config.humidity_rh.maximum <= 100 &&
            std::isfinite(config.temperature_c_per_count) && config.temperature_c_per_count > 0 &&
            std::isfinite(config.humidity_rh_per_count) && config.humidity_rh_per_count > 0;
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
        const auto response =
            client_.ReadInput(0x0000, 2);  // docs/硬件手册/SHT30-RS485/协议/事实表.md:读数
        if (!response.ok())
            return Fail(response.code());
        const auto received = clock_();
        if (!received || (snapshot_.received_mono_us && received < snapshot_.received_mono_us))
            return Fail(ErrorCode::EVerifyFailed);
        const auto decoded = Driver::Decode(
            response.value().registers[0], response.value().registers[1], config_.temperature_c,
            config_.humidity_rh, config_.temperature_c_per_count, config_.humidity_rh_per_count);
        if (!decoded.ok())
            return Fail(decoded.code());
        driver::DriverValues values{};
        values.temperature_c = decoded.value().temperature_c;
        const auto status =
            Commit(received, driver::FieldMask(driver::ValueField::TemperatureC), values);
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
};
}  // namespace km3::drivers::sht30_rs485
