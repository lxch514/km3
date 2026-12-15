#pragma once
#include "ts5009_36b_protocol.hpp"

namespace km3::drivers::ts5009_36b {
struct Diagnostics {
    Status1 status1;
    Status2 status2;
    bool has_status1;
    bool has_status2;
    std::uint64_t status1_received_us;
    std::uint64_t status2_received_us;
    double voltage_v;
    double bus_current_a;
    double iq_a;
    double output_rpm;
};
// Non-RT single-owner object. Separate instances may run concurrently.
// now_mono_us is caller-owned injected monotonic time; it must outlive this object.
class OfflineDriver final : public driver::IDriver {
public:
    OfflineDriver(const OfflineConfig& config, const std::uint64_t& now_mono_us);
    Status Ingest(const OfflineFrame& frame, std::uint64_t received_mono_us);
    Diagnostics ReadDiagnostics() const;
    Result<driver::CommandTicket> Submit(const driver::DriverCommand&) override;
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest&) override;
    Status ReadSnapshot(driver::InstanceId instance_id, driver::DriverSnapshot& out) const override;
    Result<driver::ResultEvent> PollResult() override;

private:
    friend struct OfflineDriverTestAccess;
    OfflineConfig config_;
    Codec codec_;
    const std::uint64_t& now_;
    Diagnostics diagnostics_{};
    std::uint64_t sample_seq_ = 0;
    bool invalid_status1_ = false;
    bool invalid_status2_ = false;
    bool sequence_exhausted_ = false;
};
}  // namespace km3::drivers::ts5009_36b
