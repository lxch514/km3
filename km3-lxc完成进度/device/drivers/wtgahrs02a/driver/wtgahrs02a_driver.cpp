#include "wtgahrs02a_driver.hpp"

#include <limits>

namespace km3::drivers::wtgahrs02a {
namespace {

constexpr std::uint16_t kAttitudeRegister = 0x003D;
constexpr std::uint16_t kVersionRegister = 0x002E;
constexpr double kRadPerCount = 3.14159265358979323846 / 32768.0;

bool IsTargetSerial(const SerialConfig& config) noexcept {
    return config.baudrate == kBaudRate && config.data_bits == 8 && config.stop_bits == 1 &&
           config.parity == 'N' && config.read_timeout_ms > 0 &&
           config.read_timeout_ms <= kMaxTransactionMs && config.direction_delay_us >= 0 &&
           config.direction_delay_us < config.read_timeout_ms * 1000;
}

std::int16_t ToSignedWord(std::uint16_t word) noexcept {
    // Avoid C++17's implementation-defined unsigned-to-signed narrowing for negative values.
    const auto value = static_cast<std::int32_t>(word);
    return static_cast<std::int16_t>(value <= 32767 ? value : value - 65536);
}

}  // namespace

Driver::Driver(IRs485Device& device, Config config, sensors::Clock clock)
    : SensorState(config.identity, clock), device_(device), modbus_(device, config.slave_address) {
    configured_ = configured_ && config.slave_address == kSlaveAddress &&
                  config.identity.max_age_ms <= kMaxAgeMs && IsTargetSerial(device_.Config());
    if (!configured_) {
        Fail(ErrorCode::EInvalidConfig);
        FailVersion(ErrorCode::EInvalidConfig);
    }
}

bool Driver::IsConfigured() const noexcept {
    return configured_ && IsTargetSerial(device_.Config());
}

Result<ModbusResponse> Driver::ReadHolding(std::uint16_t first_register, std::uint16_t count) {
    auto response = modbus_.ReadHolding(first_register, count);
    if (!response.ok() && IsPoisoned() && poison_cause_ == ErrorCode::Ok) {
        poison_cause_ = response.code();
        // Both channels share the same RTU session, with no transaction ID to
        // disambiguate a future reply. Preserve both records as last-good only.
        Fail(poison_cause_);
        FailVersion(poison_cause_);
    }
    return response;
}

bool Driver::IsReceiveTimeValid(std::uint64_t received) const noexcept {
    return received != 0 && received >= snapshot_.received_mono_us &&
           received >= version_.received_mono_us;
}

Status Driver::SampleAttitude() {
    if (IsPoisoned()) {
        return Status(ErrorCode::ECommandRejected);
    }
    if (!IsConfigured()) {
        return Fail(ErrorCode::EInvalidConfig);
    }
    auto response = ReadHolding(kAttitudeRegister, attitude_raw_.size());
    if (!response.ok()) {
        return IsPoisoned() ? Status(poison_cause_) : Fail(response.code());
    }

    const auto received = clock_();
    if (!IsReceiveTimeValid(received)) {
        return Fail(ErrorCode::EVerifyFailed);
    }

    std::array<std::int16_t, 3> raw{};
    driver::DriverValues values{};
    for (std::size_t i = 0; i < raw.size(); ++i) {
        raw[i] = ToSignedWord(response.value().registers[i]);
        values.attitude_rad[i] = static_cast<float>(raw[i] * kRadPerCount);
    }
    auto status = Commit(received, driver::FieldMask(driver::ValueField::Attitude), values);
    if (status.ok()) {
        attitude_raw_ = raw;
        attitude_round_trip_us_ = response.value().round_trip_us;
    }
    return status;
}

Status Driver::FailVersion(ErrorCode error) {
    version_.validity = !version_.sample_seq && (error == ErrorCode::ECommandTimeout ||
                                                 error == ErrorCode::EDeviceOffline)
                            ? driver::Validity::Missing
                            : driver::Validity::Fault;
    version_.error = error;
    return Status(error);
}

Status Driver::ReadVersion() {
    if (IsPoisoned()) {
        return Status(ErrorCode::ECommandRejected);
    }
    if (!IsConfigured()) {
        return FailVersion(ErrorCode::EInvalidConfig);
    }
    auto response = ReadHolding(kVersionRegister, version_.words.size());
    if (!response.ok()) {
        return IsPoisoned() ? Status(poison_cause_) : FailVersion(response.code());
    }

    const auto received = clock_();
    if (!IsReceiveTimeValid(received) ||
        version_.sample_seq == std::numeric_limits<std::uint64_t>::max()) {
        return FailVersion(ErrorCode::EVerifyFailed);
    }
    version_.words = {response.value().registers[0], response.value().registers[1]};
    ++version_.sample_seq;
    version_.received_mono_us = received;
    version_.round_trip_us = response.value().round_trip_us;
    version_.validity = driver::Validity::Valid;
    version_.error = ErrorCode::Ok;
    return Status::Ok();
}

void Driver::ApplyAge(std::uint64_t received, driver::Validity& validity, ErrorCode& error) const {
    if (!received || IsPoisoned()) {
        return;
    }
    const auto now = clock_();
    if (now < received) {
        validity = driver::Validity::Fault;
        error = ErrorCode::EVerifyFailed;
    } else if (validity == driver::Validity::Valid &&
               now - received >= static_cast<std::uint64_t>(snapshot_.max_age_ms) * 1000U) {
        // Inclusive bound: the bench requires samples to expire no later than 1 second.
        validity = driver::Validity::Stale;
        error = ErrorCode::ECommandTimeout;
    }
}

Status Driver::ReadSnapshot(driver::InstanceId instance, driver::DriverSnapshot& out) const {
    if (instance != snapshot_.instance_id) {
        return Status(ErrorCode::ENotFound);
    }
    out = snapshot_;
    ApplyAge(out.received_mono_us, out.validity, out.error);
    return Status::Ok();
}

VersionSnapshot Driver::GetVersionSnapshot() const {
    auto out = version_;
    ApplyAge(out.received_mono_us, out.validity, out.error);
    return out;
}

}  // namespace km3::drivers::wtgahrs02a
