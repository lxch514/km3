#pragma once
#include "km3/clock.hpp"
#include "km3/driver_api.hpp"
#include <cmath>
#include <limits>

namespace km3::drivers::sensors {
using Clock = std::uint64_t (*)();
struct Identity {
    driver::InstanceId instance_id;
    driver::BootId boot_id;
    std::uint32_t max_age_ms;
};
struct Range {
    float minimum;
    float maximum;
    bool IsValid() const {
        return std::isfinite(minimum) && std::isfinite(maximum) && minimum < maximum;
    }
    bool Contains(float value) const {
        return IsValid() && std::isfinite(value) && value >= minimum && value <= maximum;
    }
};
enum class SampleTimeSource { HostReceive };  // No device clock proven by source.
// Non-RT, single borrowed owner; never opens a port, starts a worker or issues a stop.
class SensorState : public driver::IDriver {
public:
    explicit SensorState(Identity identity, Clock clock = MonotonicUs)
        : clock_(clock ? clock : MonotonicUs) {
        snapshot_.instance_id = identity.instance_id;
        snapshot_.boot_id = identity.boot_id;
        snapshot_.max_age_ms = identity.max_age_ms;
        configured_ = identity.instance_id != 0 && driver::IsValidBootId(identity.boot_id) &&
                      identity.max_age_ms != 0;
        snapshot_.validity = configured_ ? driver::Validity::Missing : driver::Validity::Fault;
        snapshot_.error = configured_ ? ErrorCode::EDeviceOffline : ErrorCode::EInvalidConfig;
        diagnostic_validity_ = snapshot_.validity;
    }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand&) override {
        return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest&) override {
        return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
    }
    Result<driver::ResultEvent> PollResult() override {
        return Result<driver::ResultEvent>::Err(ErrorCode::ENotFound);
    }
    Status ReadSnapshot(driver::InstanceId instance, driver::DriverSnapshot& out) const override {
        if (instance != snapshot_.instance_id)
            return Status(ErrorCode::ENotFound);
        out = snapshot_;
        out.validity = Aged(out.validity, out.received_mono_us);
        if (out.validity == driver::Validity::Stale)
            out.error = ErrorCode::ECommandTimeout;
        if (out.received_mono_us && clock_() < out.received_mono_us)
            out.error = ErrorCode::EVerifyFailed;
        return Status::Ok();
    }

protected:
    driver::Validity Aged(driver::Validity validity, std::uint64_t received) const {
        if (!received)
            return validity;
        const auto now = clock_();
        if (now < received)
            return driver::Validity::Fault;
        if (validity == driver::Validity::Valid &&
            now - received > static_cast<std::uint64_t>(snapshot_.max_age_ms) * 1000U)
            return driver::Validity::Stale;
        return validity;
    }
    Status Fail(ErrorCode error) {
        diagnostic_validity_ = (!snapshot_.sample_seq && (error == ErrorCode::ECommandTimeout ||
                                                          error == ErrorCode::EDeviceOffline))
                                   ? driver::Validity::Missing
                                   : driver::Validity::Fault;
        snapshot_.validity = diagnostic_validity_;
        snapshot_.error = error;
        return Status(error);
    }
    Status Commit(std::uint64_t received, std::uint32_t fields, driver::DriverValues values) {
        if (!configured_)
            return Fail(ErrorCode::EInvalidConfig);
        if (!received || received < snapshot_.received_mono_us ||
            snapshot_.sample_seq == std::numeric_limits<std::uint64_t>::max() ||
            !driver::AreValuesValid(values, fields))
            return Fail(ErrorCode::EVerifyFailed);
        ++snapshot_.sample_seq;
        snapshot_.timestamp_source = driver::TimestampSource::HostReceive;
        snapshot_.sample_mono_us = received;
        snapshot_.received_mono_us = received;
        snapshot_.measured_fields = fields;
        snapshot_.measured = values;
        snapshot_.validity = fields ? driver::Validity::Valid : driver::Validity::Unsupported;
        snapshot_.error = fields ? ErrorCode::Ok : ErrorCode::ECommandRejected;
        diagnostic_validity_ = driver::Validity::Valid;
        return Status::Ok();
    }
    driver::DriverSnapshot snapshot_{};
    Clock clock_;
    bool configured_ = false;
    driver::Validity diagnostic_validity_ = driver::Validity::Missing;
};
}  // namespace km3::drivers::sensors
