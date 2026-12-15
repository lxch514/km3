#pragma once
#if !defined(KM3_SENSOR_OFFLINE_TEST) || KM3_SENSOR_OFFLINE_TEST != 1
#error "Unverified sensor transport is available only in explicitly isolated offline tests"
#endif
#include "jc102_rs485_driver.hpp"
#include "km3/drivers/modbus_rtu.hpp"
namespace km3::drivers::jc102_rs485 {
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
        configured_ = configured_ && ValidSerial(config.serial) &&
                      SameSerial(device.Config(), config.serial) && config.slave >= 1 &&
                      config.slave <= 247 && config.pressure_kpa.IsValid() &&
                      config.reference >= PressureReference::Gauge &&
                      config.reference <= PressureReference::Differential &&
                      std::isfinite(config.kpa_per_count) && config.kpa_per_count > 0;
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
            client_.ReadInput(0x0001, 1);  // docs/硬件手册/JC-102-RS485/协议/事实表.md:读数
        if (!response.ok())
            return Fail(response.code());
        const auto received = clock_();
        if (!received || (snapshot_.received_mono_us && received < snapshot_.received_mono_us))
            return Fail(ErrorCode::EVerifyFailed);
        const auto decoded = Driver::Decode(response.value().registers[0], config_.pressure_kpa,
                                            config_.kpa_per_count);
        if (!decoded.ok())
            return Fail(decoded.code());
        // Do not replace last-good diagnostics if the common sequence/time gate rejects.
        const auto status = Commit(received, 0, {});
        if (!status.ok())
            return status;
        raw_ = response.value().registers[0] < 32768U
                   ? response.value().registers[0]
                   : static_cast<std::int32_t>(response.value().registers[0]) - 65536;
        pressure_kpa_ = decoded.value();
        return Status::Ok();
    }
    Diagnostics ReadDiagnostics() const {
        return {Aged(diagnostic_validity_, snapshot_.received_mono_us),
                raw_,
                pressure_kpa_,
                config_.reference,
                snapshot_.sample_seq,
                snapshot_.received_mono_us};
    }

private:
    IRs485Device& device_;
    modbus::Client client_;
    Config config_;
    std::int32_t raw_ = 0;
    float pressure_kpa_ = 0;
};
}  // namespace km3::drivers::jc102_rs485
