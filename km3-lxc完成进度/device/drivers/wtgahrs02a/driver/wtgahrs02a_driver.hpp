#pragma once

#include <array>
#include <cstdint>

#include "km3/drivers/modbus_rtu.hpp"
#include "km3/drivers/sensor_state.hpp"

namespace km3::drivers::wtgahrs02a {

inline constexpr std::uint8_t kSlaveAddress = 0x65;
inline constexpr std::uint32_t kBaudRate = 9600;
inline constexpr int kMaxTransactionMs = 200;
inline constexpr std::uint32_t kMaxAgeMs = 1000;

struct Config {
    sensors::Identity identity;
    std::uint8_t slave_address;
};

struct VersionSnapshot {
    // 原始字，不解读版本位域或将其当作型号标识。
    std::array<std::uint16_t, 2> words{};
    std::uint64_t sample_seq = 0;
    std::uint64_t received_mono_us = 0;
    std::uint64_t round_trip_us = 0;
    driver::Validity validity = driver::Validity::Missing;
    ErrorCode error = ErrorCode::EDeviceOffline;
};

// 非实时；每条端口上只有一个事务所有者。调用者先核对目标及串口、打开 HAL，
// 并保证 HAL 生命周期超过 Driver。此类不打开、关闭或清空端口，不得复制会话状态。
class Driver final : public sensors::SensorState {
public:
    Driver(IRs485Device& device, Config config, sensors::Clock clock = MonotonicUs);
    Driver(const Driver&) = delete;
    Driver& operator=(const Driver&) = delete;

    Status SampleAttitude();  // FC03 003D..003F，roll/pitch/yaw。
    Status ReadVersion();     // FC03 002E..002F，不改变姿态快照。
    Status ReadSnapshot(driver::InstanceId instance, driver::DriverSnapshot& out) const override;

    // 与 ReadSnapshot 的最后一组有效姿态对应；仅在姿态 sample_seq 非零时有意义。
    // 使用快照的 validity 判断这组值能否代表当前姿态。
    std::array<std::int16_t, 3> AttitudeRaw() const noexcept { return attitude_raw_; }
    std::uint64_t AttitudeRoundTripUs() const noexcept { return attitude_round_trip_us_; }
    VersionSnapshot GetVersionSnapshot() const;
    bool IsConfigured() const noexcept;

    // 可信 Modbus 异常只影响发出请求的通道。静默、失步或不可信帧锁止会话，
    // 两个通道立即失效并保留首个传输错误和最后有效数据。
    // 确认迟到响应不再可能后才可由外部所有者重建会话。
    bool IsPoisoned() const noexcept { return modbus_.IsPoisoned(); }
    ErrorCode PoisonCause() const noexcept { return poison_cause_; }

private:
    Result<ModbusResponse> ReadHolding(std::uint16_t first_register, std::uint16_t count);
    Status FailVersion(ErrorCode error);
    bool IsReceiveTimeValid(std::uint64_t received) const noexcept;
    void ApplyAge(std::uint64_t received, driver::Validity& validity, ErrorCode& error) const;

    const IRs485Device& device_;
    modbus::Client modbus_;
    std::array<std::int16_t, 3> attitude_raw_{};
    std::uint64_t attitude_round_trip_us_ = 0;
    VersionSnapshot version_{};
    ErrorCode poison_cause_ = ErrorCode::Ok;
};

}  // namespace km3::drivers::wtgahrs02a
