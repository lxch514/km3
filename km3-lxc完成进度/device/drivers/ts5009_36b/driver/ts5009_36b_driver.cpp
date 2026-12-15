#include "ts5009_36b_driver.hpp"
#include "ts5009_36b_registration.hpp"
#include "km3/lift/binding_adapter.hpp"
#include <algorithm>
#include <limits>

namespace km3::drivers::ts5009_36b {
OfflineDriver::OfflineDriver(const OfflineConfig& config, const std::uint64_t& now)
    : config_(config), codec_(config), now_(now) {}
Status OfflineDriver::Ingest(const OfflineFrame& frame, std::uint64_t received) {
    if (!ValidateConfig(config_).ok())
        return Status(ErrorCode::EInvalidConfig);
    const auto own = codec_.Read(ReadKind::Status1);
    if (frame.id != own.value().id)
        return Status(ErrorCode::ENotFound);
    const auto a = codec_.DecodeStatus1(frame);
    const auto b = codec_.DecodeStatus2(frame);
    if ((!a && !b) || (frame.bytes[0] != 0x9A && frame.bytes[0] != 0x9C)) {
        // A rejected frame never changes any state or last-good validity.
        return Status(ErrorCode::EInvalidRequest);
    }
    if (received == 0 || received > now_ || (a && received <= diagnostics_.status1_received_us) ||
        (b && received <= diagnostics_.status2_received_us)) {
        // Invalid local time revokes current validity without replacing last-good data.
        invalid_status1_ = invalid_status2_ = true;
        return Status(ErrorCode::EInvalidRequest);
    }
    if (sequence_exhausted_ || sample_seq_ == std::numeric_limits<std::uint64_t>::max()) {
        sequence_exhausted_ = true;
        return Status(ErrorCode::EDeviceError);
    }
    if (a) {
        diagnostics_.status1 = a.value();
        diagnostics_.has_status1 = true;
        diagnostics_.status1_received_us = received;
        invalid_status1_ = false;
    } else {
        diagnostics_.status2 = b.value();
        diagnostics_.has_status2 = true;
        diagnostics_.status2_received_us = received;
        invalid_status2_ = false;
    }
    if (diagnostics_.has_status1 && diagnostics_.has_status2)
        ++sample_seq_;
    return Status::Ok();
}
Diagnostics OfflineDriver::ReadDiagnostics() const {
    auto d = diagnostics_;
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
    d.voltage_v = d.status1.voltage_centivolt * 0.01;
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
    d.bus_current_a = d.status1.current_centiamp * 0.01;
    d.iq_a = d.status2.iq_raw * config_.iq_amp_per_raw;
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p7
    d.output_rpm = d.status2.speed_dps / (6.0 * config_.reduction_ratio) * config_.direction;
    return d;
}
Result<driver::CommandTicket> OfflineDriver::Submit(const driver::DriverCommand&) {
    return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
}
Result<driver::CommandTicket> OfflineDriver::RequestStop(const driver::StopRequest&) {
    // No approved stop policy or transport; neither confirmation nor persistent writes are
    // invented.
    return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
}
Status OfflineDriver::ReadSnapshot(driver::InstanceId instance, driver::DriverSnapshot& out) const {
    if (!ValidateConfig(config_).ok())
        return Status(ErrorCode::EInvalidConfig);
    if (instance != config_.instance_id)
        return Status(ErrorCode::ENotFound);
    out = {};
    out.instance_id = instance;
    out.boot_id = config_.boot_id;
    out.max_age_ms = config_.max_age_ms;
    out.validity = driver::Validity::Missing;
    out.error = ErrorCode::EDeviceOffline;
    if (!diagnostics_.has_status1 || !diagnostics_.has_status2)
        return Status::Ok();
    out.sample_seq = sample_seq_;
    out.timestamp_source = driver::TimestampSource::HostReceive;
    // No device timestamp: oldest component receive time is conservative sample time.
    out.sample_mono_us =
        std::min(diagnostics_.status1_received_us, diagnostics_.status2_received_us);
    out.received_mono_us =
        std::max(diagnostics_.status1_received_us, diagnostics_.status2_received_us);
    out.measured_fields = driver::FieldMask(driver::ValueField::TemperatureC) |
                          driver::FieldMask(driver::ValueField::CurrentA);
    out.measured.temperature_c = diagnostics_.status2.temperature_c;
    out.measured.current_a =
        static_cast<float>(diagnostics_.status2.iq_raw * config_.iq_amp_per_raw);
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p5
    const bool known_state =
        diagnostics_.status1.motor_state == 0 || diagnostics_.status1.motor_state == 0x10;
    if (known_state) {
        out.measured_fields |= driver::FieldMask(driver::ValueField::Enabled);
        out.measured.enabled = diagnostics_.status1.motor_state == 0;
    }
    out.has_manufacturer_error = true;
    out.manufacturer_error = diagnostics_.status1.error;
    if (invalid_status1_ || invalid_status2_ || sequence_exhausted_ || !known_state ||
        out.manufacturer_error) {
        out.validity = driver::Validity::Fault;
        out.error = ErrorCode::EDeviceError;
    } else if (now_ < out.received_mono_us ||
               now_ - out.sample_mono_us > std::uint64_t(config_.max_age_ms) * 1000U) {
        out.validity = driver::Validity::Stale;
        out.error = ErrorCode::ECommandTimeout;
    } else {
        out.validity = driver::Validity::Valid;
        out.error = ErrorCode::Ok;
    }
    return Status::Ok();
}
Result<driver::ResultEvent> OfflineDriver::PollResult() {
    return Result<driver::ResultEvent>::Err(ErrorCode::ENotFound);
}
namespace {
Result<driver::IDriver*> Create(const driver::DriverInstanceConfig& config,
                                driver::DriverFactoryContext& context) {
    return lift::CreateBindingAdapter(config, context, "ts5009_36b", ErrorCode::EInvalidConfig);
}
void Destroy(driver::IDriver* value) noexcept {
    delete value;
}
constexpr driver::Operation kOperations[]{driver::Operation::SetLiftPositionMm,
                                           driver::Operation::StopLift};
}  // namespace
driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "ts5009_36b", Create, Destroy},
            false,
            "lift",
            kOperations,
            std::size(kOperations)};
}
}  // namespace km3::drivers::ts5009_36b
