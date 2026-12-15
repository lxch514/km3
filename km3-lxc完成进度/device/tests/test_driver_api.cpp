#include "km3/candidate_stop_evidence.hpp"
#include <array>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <type_traits>
#include "km3/driver_api.hpp"
#include "km3/spsc_ring.hpp"
#include "test_harness.hpp"

using namespace km3::driver;
using km3::ErrorCode;
using km3::Result;
using km3::Status;

namespace {
constexpr CommandLimits kLimits{80.0F, 1.0F};  // 离线 fixture；不是硬件额定值。
BootId Boot() { BootId b{}; b.bytes[0] = 1; return b; }
DriverCommand PercentCommand(Operation operation = Operation::SetThrusterPercent) {
    DriverCommand c{}; c.instance_id = 1; c.operation = operation;
    c.deadline_mono_us = 200; c.payload.kind = PayloadKind::Percent; c.payload.value = 50;
    return c;
}
DriverSnapshot Sample() {
    DriverSnapshot s{}; s.instance_id = 1; s.boot_id = Boot(); s.sample_seq = 1;
    s.sample_mono_us = 1000; s.received_mono_us = 2000; s.validity = Validity::Valid;
    s.timestamp_source = TimestampSource::HostReceive;
    s.measured_fields = FieldMask(ValueField::SpeedMps); s.measured.speed_mps = -0.2F;
    s.max_age_ms = 10; return s;
}
ResultEvent Event() {
    ResultEvent e{}; e.ticket = 1; e.instance_id = 1; e.boot_id = Boot();
    e.event_mono_us = 1000; return e;
}
// 只验证接口可被静态实现；不冒充 M2 host、总线或生产队列。
class OfflineDriver final : public IDriver {
public:
    explicit OfflineDriver(bool approved_stop_policy = true) : approved_stop_policy_(approved_stop_policy) {}
    Result<CommandTicket> Submit(const DriverCommand& c) override {
        auto status = ValidateCommand(c, kLimits, 100);
        if (!status.ok()) { return Result<CommandTicket>::Err(status.code()); }
        if (c.instance_id != 1) { return Result<CommandTicket>::Err(ErrorCode::ENotFound); }
        if (stop_latched_) { return Result<CommandTicket>::Err(ErrorCode::ECommandRejected); }
        if (accepted_) { return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy); }
        accepted_ = true; accepted_ticket_ = next_ticket_++;
        return Result<CommandTicket>::Ok(accepted_ticket_);
    }
    Result<CommandTicket> RequestStop(const StopRequest& request) override {
        auto status = ValidateStopRequest(request);
        if (!status.ok()) { return Result<CommandTicket>::Err(status.code()); }
        if (request.instance_id != 1) { return Result<CommandTicket>::Err(ErrorCode::ENotFound); }
        if (!approved_stop_policy_) { return Result<CommandTicket>::Err(ErrorCode::ECommandRejected); }
        if (stop_ticket_ != 0) { return Result<CommandTicket>::Ok(stop_ticket_); }
        stop_latched_ = true;  // 优先锁存；不等待取消事件。
        stop_ticket_ = next_ticket_++;
        auto stop = Event(); stop.ticket = stop_ticket_; events_[event_count_++] = stop;
        if (accepted_) {
            auto cancel = Event(); cancel.ticket = accepted_ticket_; cancel.phase = Phase::Failed;
            cancel.error = ErrorCode::ECommandRejected; events_[event_count_++] = cancel;
            accepted_ = false;
        }
        return Result<CommandTicket>::Ok(stop_ticket_);
    }
    void ExpireUnconfirmedStop() {
        auto e = Event(); e.ticket = stop_ticket_; e.phase = Phase::Unknown;
        e.error = ErrorCode::ECommandTimeout; events_[event_count_++] = e;
    }
    Status ReadSnapshot(InstanceId instance_id, DriverSnapshot& out) const override {
        if (instance_id != 1) { return Status(ErrorCode::ENotFound); }
        out = {}; out.instance_id = 1; out.boot_id = Boot(); out.validity = Validity::Missing;
        return Status::Ok();
    }
    Result<ResultEvent> PollResult() override {
        if (read_index_ == event_count_) { return Result<ResultEvent>::Err(ErrorCode::ENotFound); }
        return Result<ResultEvent>::Ok(events_[read_index_++]);
    }
private:
    bool approved_stop_policy_;
    bool accepted_ = false;
    bool stop_latched_ = false;
    CommandTicket next_ticket_ = 1;
    CommandTicket accepted_ticket_ = 0;
    CommandTicket stop_ticket_ = 0;
    std::array<ResultEvent, 4> events_{};  // fixture仅一普通命令+一停止；非生产结果队列。
    std::size_t event_count_ = 0;
    std::size_t read_index_ = 0;
};
Result<IDriver*> CreateOffline(const DriverInstanceConfig&, DriverFactoryContext&) {
    return Result<IDriver*>::Err(ErrorCode::EDeviceOffline);  // 不打开设备。
}
void DestroyOffline(IDriver* driver) noexcept { delete driver; }
}

KM3_TEST(pod_records_work_in_bounded_spsc_without_aliasing) {
    KM3_CHECK(std::is_trivial_v<DriverCommand>);
    KM3_CHECK(std::is_standard_layout_v<DriverSnapshot>);
    KM3_CHECK(std::is_trivially_copyable_v<ResultEvent>);
    km3::SpscRing<DriverSnapshot, 2> snapshots;
    auto source = Sample(); KM3_CHECK(snapshots.Push(source)); source.measured.speed_mps = 5;
    DriverSnapshot out{}; KM3_REQUIRE(snapshots.Pop(out)); KM3_CHECK_EQ(out.measured.speed_mps, -0.2F);
    km3::SpscRing<ResultEvent, 2> results; KM3_CHECK(results.Push(Event())); KM3_CHECK(results.Push(Event()));
    KM3_CHECK(!results.Push(Event())); KM3_CHECK_EQ(results.Dropped(), std::uint64_t{1});
}
KM3_TEST(instance_identity_never_silently_truncates) {
    KM3_CHECK(IsValidRuntimeId("thruster.left", 13));
    KM3_CHECK(IsValidRuntimeId("abcdefghijklmnopqrstuvw", 23));
    KM3_CHECK(!IsValidRuntimeId("abcdefghijklmnopqrstuvwx", 24));
    KM3_CHECK(!IsValidRuntimeId("Thruster.left", 13));
    KM3_CHECK(!IsValidRuntimeId("thruster-left", 13));
    KM3_CHECK(!IsValidRuntimeId("a\0b", 3));
    KM3_CHECK(!IsValidRuntimeId(nullptr, 1)); KM3_CHECK(!IsValidRuntimeId("", 0));
    auto c = PercentCommand(); c.instance_id = 0;
    KM3_CHECK(ValidateCommand(c, kLimits, 100).code() == ErrorCode::EInvalidRequest);
}
KM3_TEST(percent_is_bounded_finite_and_never_clamped) {
    for (auto operation : {Operation::SetThrusterPercent, Operation::SetSuctionOutput, Operation::SetAirKnifeOutput}) {
        auto c = PercentCommand(operation);
        for (float value : {0.0F, 80.0F}) { c.payload.value = value; KM3_CHECK(ValidateCommand(c, kLimits, 100).ok()); }
        for (float value : {-1.0F, 80.01F, 101.0F, std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
            c.payload.value = value; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
        }
    }
    auto c = PercentCommand();
    KM3_CHECK(!ValidateCommand(c, CommandLimits{101, 1}, 100).ok());
    KM3_CHECK(!ValidateCommand(c, CommandLimits{-1, 1}, 100).ok());
    KM3_CHECK(!ValidateCommand(c, CommandLimits{std::numeric_limits<float>::quiet_NaN(), 1}, 100).ok());
}
KM3_TEST(climb_uses_separate_nonnegative_speed_and_direction) {
    auto c = PercentCommand(); c.operation = Operation::Climb; c.payload.kind = PayloadKind::Climb;
    c.payload.value = 0.5F;
    for (auto direction : {Direction::Up, Direction::Down}) { c.payload.direction = direction; KM3_CHECK(ValidateCommand(c, kLimits, 100).ok()); }
    c.payload.direction = static_cast<Direction>(2); KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
    c.payload.direction = Direction::Up;
    for (float value : {-0.1F, 1.01F, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        c.payload.value = value; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
    }
    c.payload.value = 0; KM3_CHECK(ValidateCommand(c, kLimits, 100).ok());
    KM3_CHECK(!ValidateCommand(c, CommandLimits{80, -1}, 100).ok());
}
KM3_TEST(switches_stop_and_deadlines_reject_ambiguous_payloads) {
    auto c = PercentCommand();
    for (auto operation : {Operation::SetSuctionEnabled, Operation::SetAirKnifeEnabled}) {
        c.operation = operation; c.payload = {}; c.payload.kind = PayloadKind::Enabled;
        for (bool enabled : {false, true}) { c.payload.enabled = enabled; KM3_CHECK(ValidateCommand(c, kLimits, 100).ok()); }
        c.payload.kind = PayloadKind::Percent; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
        c.payload.kind = PayloadKind::Enabled; c.payload.value = 1; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
    }
    c.operation = Operation::StopClimb; c.payload = {}; KM3_CHECK(ValidateCommand(c, kLimits, 100).ok());
    c.payload.enabled = true; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok()); c.payload = {};
    c.deadline_mono_us = 100; KM3_CHECK(ValidateCommand(c, kLimits, 100).code() == ErrorCode::ECommandTimeout);
    c.deadline_mono_us = 0; KM3_CHECK(ValidateCommand(c, kLimits, 100).code() == ErrorCode::ECommandTimeout);
    c.deadline_mono_us = 200; c.operation = static_cast<Operation>(255); KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
    c = PercentCommand(); c.payload.kind = PayloadKind::Climb; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
    c = PercentCommand(); c.payload.enabled = true; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
}
KM3_TEST(snapshot_missing_is_distinct_from_zero_and_target_is_not_measured) {
    auto s = Sample(); KM3_CHECK(ValidateSnapshot(s).ok());
    KM3_CHECK_EQ(s.target_fields, std::uint32_t{0});
    s.measured.speed_mps = 0; KM3_CHECK(ValidateSnapshot(s).ok());
    s.measured_fields = 0; KM3_CHECK(!ValidateSnapshot(s).ok());
    s.validity = Validity::Missing; s.sample_seq = 0; s.sample_mono_us = 0; s.received_mono_us = 0;
    KM3_CHECK(ValidateSnapshot(s).ok()); KM3_CHECK(!IsSnapshotFresh(s, 2000));
    s.measured_fields = FieldMask(ValueField::SpeedMps); KM3_CHECK(!ValidateSnapshot(s).ok());
}
KM3_TEST(snapshot_time_validity_masks_and_quality_are_checked) {
    auto s = Sample(); KM3_CHECK(IsSnapshotFresh(s, 11000)); KM3_CHECK(!IsSnapshotFresh(s, 11001));
    KM3_CHECK(!IsSnapshotFresh(s, 1999)); s.max_age_ms = 0; KM3_CHECK(!IsSnapshotFresh(s, 2000));
    s = Sample(); s.validity = Validity::Stale; KM3_CHECK(ValidateSnapshot(s).ok()); KM3_CHECK(!IsSnapshotFresh(s, 2000));
    s = Sample(); s.received_mono_us = 999; KM3_CHECK(!ValidateSnapshot(s).ok());
    s = Sample(); s.boot_id = {}; KM3_CHECK(!ValidateSnapshot(s).ok());
    s = Sample(); s.has_quality = true; s.quality = 101; KM3_CHECK(!ValidateSnapshot(s).ok());
    s.quality = 100; KM3_CHECK(ValidateSnapshot(s).ok()); s.has_quality = false; KM3_CHECK(!ValidateSnapshot(s).ok());
    s = Sample(); s.measured_fields |= 1U << 31U; KM3_CHECK(!ValidateSnapshot(s).ok());
    s = Sample(); s.measured.speed_mps = std::numeric_limits<float>::quiet_NaN(); KM3_CHECK(!ValidateSnapshot(s).ok());
    s = Sample(); s.error = ErrorCode::EDeviceError; KM3_CHECK(!ValidateSnapshot(s).ok());
    s.validity = Validity::Fault; KM3_CHECK(ValidateSnapshot(s).ok());
    s = Sample(); s.target_fields = FieldMask(ValueField::Percent); s.target.percent = 101; KM3_CHECK(!ValidateSnapshot(s).ok());
    s = Sample(); s.validity = static_cast<Validity>(255); KM3_CHECK(!ValidateSnapshot(s).ok());
}
KM3_TEST(result_phase_requires_truthful_completion_basis) {
    auto e = Event();
    for (auto phase : {Phase::Accepted, Phase::Sent}) { e.phase = phase; KM3_CHECK(ValidateResultEvent(e).ok()); }
    e.phase = Phase::Confirmed; KM3_CHECK(!ValidateResultEvent(e).ok());
    for (auto basis : {CompletionBasis::WriteAck, CompletionBasis::FeedbackReached}) {
        e.completion_basis = basis; KM3_CHECK(ValidateResultEvent(e).ok());
    }
    e.phase = Phase::Sent; KM3_CHECK(!ValidateResultEvent(e).ok());
    e.completion_basis = CompletionBasis::Unconfirmed;
    for (auto phase : {Phase::Failed, Phase::Unknown}) {
        e.phase = phase; e.error = ErrorCode::Ok; KM3_CHECK(!ValidateResultEvent(e).ok());
        e.error = ErrorCode::ECommandTimeout; KM3_CHECK(ValidateResultEvent(e).ok());
    }
    e.phase = static_cast<Phase>(255); KM3_CHECK(!ValidateResultEvent(e).ok());
    e = Event(); e.ticket = 0; KM3_CHECK(!ValidateResultEvent(e).ok());
    e = Event(); e.instance_id = 0; KM3_CHECK(!ValidateResultEvent(e).ok());
    e = Event(); e.boot_id = {}; KM3_CHECK(!ValidateResultEvent(e).ok());
    e = Event(); e.manufacturer_error = 7; KM3_CHECK(!ValidateResultEvent(e).ok());
}
KM3_TEST(interface_rejection_has_no_accepted_ticket_and_snapshot_is_a_copy) {
    OfflineDriver driver; IDriver& api = driver;
    auto c = PercentCommand(); c.instance_id = 2;
    auto absent = api.Submit(c); KM3_CHECK(!absent.ok()); KM3_CHECK(absent.code() == ErrorCode::ENotFound);
    c.instance_id = 1; auto accepted = api.Submit(c); KM3_REQUIRE(accepted.ok()); KM3_CHECK(accepted.value() != 0);
    auto full = api.Submit(c); KM3_CHECK(!full.ok()); KM3_CHECK(full.code() == ErrorCode::EDeviceBusy);
    DriverSnapshot out{}; KM3_CHECK(api.ReadSnapshot(2, out).code() == ErrorCode::ENotFound);
    KM3_REQUIRE(api.ReadSnapshot(1, out).ok()); KM3_CHECK(ValidateSnapshot(out).ok());
    KM3_CHECK(out.validity == Validity::Missing); KM3_CHECK_EQ(out.measured_fields, std::uint32_t{0});
    KM3_CHECK(api.PollResult().code() == ErrorCode::ENotFound);
}
KM3_TEST(stop_bypasses_full_queue_cancels_only_unsent_and_coalesces_pending_ticket) {
    OfflineDriver driver; auto normal = driver.Submit(PercentCommand()); KM3_REQUIRE(normal.ok());
    KM3_CHECK(driver.Submit(PercentCommand()).code() == ErrorCode::EDeviceBusy);
    StopRequest request{1, StopReason::Emergency, 200};
    auto stop = driver.RequestStop(request); KM3_REQUIRE(stop.ok()); KM3_CHECK(stop.value() != normal.value());
    auto repeat = driver.RequestStop(request); KM3_REQUIRE(repeat.ok()); KM3_CHECK_EQ(repeat.value(), stop.value());
    KM3_CHECK(driver.Submit(PercentCommand()).code() == ErrorCode::ECommandRejected);
    auto accepted = driver.PollResult(); KM3_REQUIRE(accepted.ok()); KM3_CHECK(ValidateResultEvent(accepted.value()).ok());
    KM3_CHECK_EQ(accepted.value().ticket, stop.value()); KM3_CHECK(accepted.value().phase == Phase::Accepted);
    auto cancelled = driver.PollResult(); KM3_REQUIRE(cancelled.ok()); KM3_CHECK(ValidateResultEvent(cancelled.value()).ok());
    KM3_CHECK_EQ(cancelled.value().ticket, normal.value()); KM3_CHECK(cancelled.value().phase == Phase::Failed);
    KM3_CHECK(cancelled.value().error == ErrorCode::ECommandRejected);
    KM3_CHECK(driver.PollResult().code() == ErrorCode::ENotFound);
    driver.ExpireUnconfirmedStop(); auto timeout = driver.PollResult(); KM3_REQUIRE(timeout.ok());
    KM3_CHECK(ValidateResultEvent(timeout.value()).ok()); KM3_CHECK(timeout.value().phase == Phase::Unknown);
    KM3_CHECK(timeout.value().completion_basis == CompletionBasis::Unconfirmed);
    KM3_CHECK(timeout.value().error == ErrorCode::ECommandTimeout);
}
KM3_TEST(stop_requires_explicit_policy_and_does_not_skip_an_expired_confirmation_budget) {
    OfflineDriver no_policy(false);
    StopRequest request{1, StopReason::Emergency, 1}; // 已过当前fixture时间100，仍锁存停止。
    KM3_CHECK(ValidateStopRequest(request).ok());
    KM3_CHECK(no_policy.RequestStop(request).code() == ErrorCode::ECommandRejected);
    OfflineDriver driver;
    KM3_CHECK(driver.RequestStop(request).ok());
    request.instance_id = 0; KM3_CHECK(!ValidateStopRequest(request).ok());
    request.instance_id = 1; request.deadline_mono_us = 0; KM3_CHECK(!ValidateStopRequest(request).ok());
    request.deadline_mono_us = 1; request.reason = static_cast<StopReason>(255); KM3_CHECK(!ValidateStopRequest(request).ok());
}
KM3_TEST(registry_is_an_explicit_static_table_without_global_registration) {
    const StaticDriverRegistration entries[]{{kDriverApiVersion, "offline_fixture", CreateOffline, DestroyOffline}};
    const StaticDriverRegistry registry{entries, 1};
    KM3_CHECK_EQ(registry.count, std::size_t{1}); KM3_CHECK_EQ(registry.entries[0].api_version, kDriverApiVersion);
    KM3_CHECK_EQ(std::string(registry.entries[0].model), std::string("offline_fixture"));
    KM3_CHECK(registry.entries[0].create != nullptr); KM3_CHECK(registry.entries[0].destroy != nullptr);
}
KM3_TEST(v2_appends_enums_fields_and_preserves_fixed_copy_layout) {
    KM3_CHECK(kDriverApiVersion >= 3U);  // v3 只追加，v4 再追加一字段，不改既有值。
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::SetAirKnifeOutput), 7U);
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::SetLiftPositionMm), 8U);
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::SetLiftPositionDeg), 9U);
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::StopLift), 10U);
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::SetRelayChannel), 11U);
    KM3_CHECK_EQ(static_cast<unsigned>(PayloadKind::Position), 4U);
    KM3_CHECK_EQ(static_cast<unsigned>(PayloadKind::Channel), 5U);
    KM3_CHECK_EQ(FieldMask(ValueField::Pressure), 1U << 6U);
    KM3_CHECK_EQ(FieldMask(ValueField::Humidity), 1U << 7U);
    KM3_CHECK_EQ(FieldMask(ValueField::Voltage), 1U << 8U);
    KM3_CHECK_EQ(FieldMask(ValueField::Attitude), 1U << 9U);
    KM3_CHECK_EQ(FieldMask(ValueField::PositionCounts), 1U << 10U);
    KM3_CHECK_EQ(FieldMask(ValueField::PositionDeg), 1U << 11U);
    KM3_CHECK_EQ(kAllValueFields, 16383U); // v4 adds output bitmap bit 13.
    KM3_CHECK_EQ(kAllValueFields & ((1U << 13U) - 1U), 8191U); // v3 low 13 bits unchanged.
    KM3_CHECK(std::is_aggregate_v<DriverSnapshot>);
    KM3_CHECK(std::is_trivially_copyable_v<DriverSnapshot>);
    KM3_CHECK(std::is_standard_layout_v<DriverSnapshot>);
    KM3_CHECK(offsetof(DriverPayload, channel) > offsetof(DriverPayload, enabled));
    KM3_CHECK(offsetof(DriverValues, pressure_pa) > offsetof(DriverValues, enabled));
    KM3_CHECK(offsetof(DriverSnapshot, timestamp_source) > offsetof(DriverSnapshot, measured));
    // Four-field aggregate source remains legal; omitted appended channel is zero.
    const DriverPayload legacy{PayloadKind::Percent, 1, Direction::Up, false};
    KM3_CHECK_EQ(legacy.channel, 0U);
    const DriverSnapshot defaults{};
    KM3_CHECK(defaults.timestamp_source == TimestampSource::Unknown);
    KM3_CHECK_EQ(defaults.capture_uncertainty_us, 0U);
    KM3_CHECK(defaults.pressure_reference == PressureReference::Unknown);
}
// v4：DriverValues 末尾追加逐路输出回读位图，既有枚举值与字段偏移一律不变。
KM3_TEST(v4_appends_output_bitmap_and_keeps_existing_offsets) {
    KM3_CHECK_EQ(kDriverApiVersion, 4U);
    KM3_CHECK_EQ(FieldMask(ValueField::OutputBitmap), 1U << 13U);
    KM3_CHECK(offsetof(DriverValues, output_bitmap) > offsetof(DriverValues, raw_throttle));
    KM3_CHECK((std::is_same_v<decltype(DriverValues::output_bitmap), std::uint32_t>));
    KM3_CHECK(std::is_trivially_copyable_v<DriverSnapshot>);
    // 任意 32 位值都在域内；未置位时该值不构成测量，也不参与校验。
    DriverValues values{};
    values.output_bitmap = 0x3FFU;
    KM3_CHECK(AreValuesValid(values, 0));
    KM3_CHECK(AreValuesValid(values, FieldMask(ValueField::OutputBitmap)));
    values.output_bitmap = 0xFFFFFFFFU;
    KM3_CHECK(AreValuesValid(values, FieldMask(ValueField::OutputBitmap)));
}
KM3_TEST(lift_positions_stop_and_legacy_operations_reject_ambiguous_channel) {
    for (auto operation : {Operation::SetLiftPositionMm, Operation::SetLiftPositionDeg}) {
        auto command = PercentCommand(operation);
        command.payload = {PayloadKind::Position, -123.5F, Direction::Up, false, 0};
        KM3_CHECK(ValidateCommand(command, kLimits, 100).ok());
        command.payload.kind = PayloadKind::Percent;
        KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
        command.payload.kind = PayloadKind::Position;
        for (auto bad : {Direction::Down, static_cast<Direction>(255)}) {
            command.payload.direction = bad; KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
        }
        command.payload.direction = Direction::Up;
        command.payload.enabled = true; KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
        command.payload.enabled = false;
        command.payload.channel = 1; KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
        command.payload.channel = 0;
        for (float value : {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
                            std::numeric_limits<float>::quiet_NaN()}) {
            command.payload.value = value; KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
        }
    }
    auto stop = PercentCommand(Operation::StopLift); stop.payload = {};
    KM3_CHECK(ValidateCommand(stop, kLimits, 100).ok());
    stop.payload.value = 1; KM3_CHECK(!ValidateCommand(stop, kLimits, 100).ok());
    stop.payload = {}; stop.payload.enabled = true; KM3_CHECK(!ValidateCommand(stop, kLimits, 100).ok());
    stop.payload = {}; stop.payload.direction = Direction::Down; KM3_CHECK(!ValidateCommand(stop, kLimits, 100).ok());
    stop.payload = {}; stop.payload.kind = PayloadKind::Position; KM3_CHECK(!ValidateCommand(stop, kLimits, 100).ok());
    for (auto operation : {Operation::SetThrusterPercent, Operation::SetSuctionOutput, Operation::SetAirKnifeOutput,
                            Operation::Climb, Operation::SetSuctionEnabled, Operation::SetAirKnifeEnabled,
                            Operation::StopClimb, Operation::StopLift}) {
        auto command = PercentCommand(operation);
        if (operation == Operation::Climb) { command.payload.kind = PayloadKind::Climb; command.payload.value = 0.5F; }
        if (operation == Operation::SetSuctionEnabled || operation == Operation::SetAirKnifeEnabled) {
            command.payload = {}; command.payload.kind = PayloadKind::Enabled;
        }
        if (operation == Operation::StopClimb || operation == Operation::StopLift) command.payload = {};
        KM3_CHECK(ValidateCommand(command, kLimits, 100).ok());
        command.payload.channel = 1;
        KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
    }
}
KM3_TEST(relay_channel_accepts_both_boolean_states_and_full_uint16_api_range) {
    auto command = PercentCommand(Operation::SetRelayChannel);
    command.payload = {PayloadKind::Channel, 0, Direction::Up, false, 1};
    for (auto channel : {std::uint16_t{1}, std::uint16_t{255}, std::uint16_t{256}, std::uint16_t{UINT16_MAX}}) {
        command.payload.channel = channel;
        for (bool enabled : {false, true}) {
            command.payload.enabled = enabled; KM3_CHECK(ValidateCommand(command, kLimits, 100).ok());
        }
    }
    command.payload.channel = 0; KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
    command.payload.channel = 1; command.payload.kind = PayloadKind::Enabled;
    KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok()); command.payload.kind = PayloadKind::Channel;
    command.payload.direction = Direction::Down; KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
    command.payload.direction = Direction::Up;
    for (float value : {1.0F, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        command.payload.value = value; KM3_CHECK(!ValidateCommand(command, kLimits, 100).ok());
    }
}
KM3_TEST(new_value_fields_enforce_finite_ranges_and_preserve_raw_counts) {
    DriverValues values{};
    KM3_CHECK(AreValuesValid(values, kAllValueFields));
    for (auto count : {INT64_MIN, INT64_MAX}) {
        values.position_counts = count; KM3_CHECK(AreValuesValid(values, FieldMask(ValueField::PositionCounts)));
    }
    for (float humidity : {0.0F, 100.0F}) {
        values.humidity_rh = humidity; KM3_CHECK(AreValuesValid(values, FieldMask(ValueField::Humidity)));
    }
    for (float humidity : {-0.1F, 101.0F, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        values.humidity_rh = humidity; KM3_CHECK(!AreValuesValid(values, FieldMask(ValueField::Humidity)));
    }
    values = {}; values.voltage_v = -0.1F; KM3_CHECK(!AreValuesValid(values, FieldMask(ValueField::Voltage)));
    values.voltage_v = 0; KM3_CHECK(AreValuesValid(values, FieldMask(ValueField::Voltage)));
    for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                      -std::numeric_limits<float>::infinity()}) {
        values.pressure_pa = bad; KM3_CHECK(!AreValuesValid(values, FieldMask(ValueField::Pressure)));
        values.voltage_v = bad; KM3_CHECK(!AreValuesValid(values, FieldMask(ValueField::Voltage)));
        values.position_deg = bad; KM3_CHECK(!AreValuesValid(values, FieldMask(ValueField::PositionDeg)));
        for (std::size_t axis = 0; axis < 3; ++axis) {
            values = {}; values.attitude_rad[axis] = bad;
            KM3_CHECK(!AreValuesValid(values, FieldMask(ValueField::Attitude)));
        }
    }
    values = {}; values.pressure_pa = -100; values.position_deg = -360;
    KM3_CHECK(AreValuesValid(values, kAllValueFields));
    values.attitude_rad[0] = std::numeric_limits<float>::quiet_NaN();
    KM3_CHECK(AreValuesValid(values, FieldMask(ValueField::PositionCounts))); // Unselected values carry no claim.
}
KM3_TEST(snapshot_timestamp_source_uncertainty_and_pressure_reference_are_consistent) {
    auto sample = Sample(); sample.timestamp_source = TimestampSource::Unknown;
    KM3_CHECK(!ValidateSnapshot(sample).ok());
    for (auto source : {TimestampSource::Device, TimestampSource::HostReceive}) {
        sample.timestamp_source = source; KM3_CHECK(ValidateSnapshot(sample).ok());
    }
    sample.capture_uncertainty_us = 1; KM3_CHECK(!ValidateSnapshot(sample).ok());
    sample.timestamp_source = TimestampSource::Device; KM3_CHECK(ValidateSnapshot(sample).ok());
    sample.timestamp_source = static_cast<TimestampSource>(3); KM3_CHECK(!ValidateSnapshot(sample).ok());
    sample = Sample(); sample.pressure_reference = PressureReference::Gauge;
    KM3_CHECK(!ValidateSnapshot(sample).ok());
    for (bool target : {false, true}) {
        sample = Sample();
        if (target) sample.target_fields |= FieldMask(ValueField::Pressure);
        else sample.measured_fields |= FieldMask(ValueField::Pressure);
        KM3_CHECK(!ValidateSnapshot(sample).ok());
        for (auto reference : {PressureReference::Gauge, PressureReference::Absolute, PressureReference::Differential}) {
            sample.pressure_reference = reference; KM3_CHECK(ValidateSnapshot(sample).ok());
        }
        sample.pressure_reference = static_cast<PressureReference>(4); KM3_CHECK(!ValidateSnapshot(sample).ok());
    }
    sample = {}; sample.instance_id = 1; sample.boot_id = Boot(); sample.validity = Validity::Missing;
    KM3_CHECK(ValidateSnapshot(sample).ok());
    sample.capture_uncertainty_us = 1; KM3_CHECK(!ValidateSnapshot(sample).ok());
    sample.capture_uncertainty_us = 0; sample.timestamp_source = static_cast<TimestampSource>(255);
    KM3_CHECK(!ValidateSnapshot(sample).ok());
    sample.timestamp_source = TimestampSource::Unknown; sample.pressure_reference = static_cast<PressureReference>(255);
    KM3_CHECK(!ValidateSnapshot(sample).ok());
}
// Numeric 12 keeps this fixture runnable against the unmodified v2 product.
KM3_TEST(v3_thruster_enable_is_explicit_strict_and_deadline_bound) {
    KM3_CHECK(kDriverApiVersion >= 3U);
    DriverCommand command{};
    command.instance_id = 1;
    command.operation = static_cast<Operation>(12);
    command.deadline_mono_us = 200;
    command.payload.kind = PayloadKind::Enabled;
    for (bool enabled : {false, true}) {
        command.payload.enabled = enabled;
        KM3_CHECK(ValidateCommand(command, kLimits, 100).ok());
    }
    const auto valid = command;
    for (auto kind : {PayloadKind::None, PayloadKind::Percent, PayloadKind::Climb,
                      PayloadKind::Position, PayloadKind::Channel, static_cast<PayloadKind>(255)}) {
        command = valid; command.payload.kind = kind;
        KM3_CHECK(ValidateCommand(command, kLimits, 100).code() == ErrorCode::EInvalidRequest);
    }
    for (float value : {-1.0F, 1.0F, std::numeric_limits<float>::infinity(),
                        std::numeric_limits<float>::quiet_NaN()}) {
        command = valid; command.payload.value = value;
        KM3_CHECK(ValidateCommand(command, kLimits, 100).code() == ErrorCode::EInvalidRequest);
    }
    for (auto direction : {Direction::Down, static_cast<Direction>(2), static_cast<Direction>(255)}) {
        command = valid; command.payload.direction = direction;
        KM3_CHECK(ValidateCommand(command, kLimits, 100).code() == ErrorCode::EInvalidRequest);
    }
    for (auto channel : {std::uint16_t{1}, std::uint16_t{65535}}) {
        command = valid; command.payload.channel = channel;
        KM3_CHECK(ValidateCommand(command, kLimits, 100).code() == ErrorCode::EInvalidRequest);
    }
    for (auto deadline : {std::uint64_t{0}, std::uint64_t{99}, std::uint64_t{100}}) {
        command = valid; command.deadline_mono_us = deadline;
        KM3_CHECK(ValidateCommand(command, kLimits, 100).code() == ErrorCode::ECommandTimeout);
    }
    command = valid; command.instance_id = 0;
    KM3_CHECK(ValidateCommand(command, kLimits, 100).code() == ErrorCode::EInvalidRequest);
    for (auto operation : {0U, 13U, 14U, 255U}) {
        command = valid; command.operation = static_cast<Operation>(operation);
        KM3_CHECK(ValidateCommand(command, kLimits, 100).code() == ErrorCode::EInvalidRequest);
    }
}


// Baseline-compatible positive probe: numeric values intentionally compile before
// the candidate raw members exist. Zero raw is represented by aggregate zero tail.
KM3_TEST(item3_raw_zero_runtime_admission_probe) {
    DriverCommand command{};
    command.instance_id = 1; command.operation = static_cast<Operation>(13);
    command.deadline_mono_us = 200; command.payload.kind = static_cast<PayloadKind>(6);
    KM3_CHECK(ValidateCommand(command, kLimits, 100).ok());
}

KM3_TEST(item3_raw_integer_contract_and_append_only_layout) {
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::SetThrusterRawThrottle), 13U);
    KM3_CHECK_EQ(static_cast<unsigned>(PayloadKind::RawThrottle), 6U);
    KM3_CHECK_EQ(FieldMask(ValueField::RawThrottle), 1U << 12U);
    KM3_CHECK(offsetof(DriverPayload, raw_throttle) > offsetof(DriverPayload, channel));
    KM3_CHECK(offsetof(CommandLimits, max_raw_throttle) > offsetof(CommandLimits, max_climb_speed_mps));
    KM3_CHECK(offsetof(DriverValues, raw_throttle) > offsetof(DriverValues, position_deg));
    KM3_CHECK((std::is_same_v<decltype(DriverPayload::raw_throttle), std::uint16_t>));
    KM3_CHECK((std::is_same_v<decltype(DriverValues::raw_throttle), std::uint16_t>));
    KM3_CHECK((std::is_same_v<decltype(CommandLimits::max_raw_throttle), std::uint16_t>));
    const DriverPayload legacy{PayloadKind::Percent, 1, Direction::Up, false, 0};
    KM3_CHECK_EQ(legacy.raw_throttle, 0U);
    const CommandLimits limits{80, 1}; KM3_CHECK_EQ(limits.max_raw_throttle, 0U);
    CommandLimits default_limits{}; KM3_CHECK_EQ(default_limits.max_raw_throttle, 0U);
    DriverCommand c{}; c.instance_id = 1; c.operation = Operation::SetThrusterRawThrottle;
    c.deadline_mono_us = 200; c.payload.kind = PayloadKind::RawThrottle;
    for (std::uint16_t raw : {std::uint16_t{0}, std::uint16_t{1}, std::uint16_t{8191}}) {
        c.payload.raw_throttle = raw; KM3_CHECK(ValidateCommand(c, {80, 1, 8191}, 100).ok());
    }
    for (std::uint16_t raw : {std::uint16_t{8192}, std::uint16_t{65535}}) {
        c.payload.raw_throttle = raw; KM3_CHECK(!ValidateCommand(c, {80, 1, 8191}, 100).ok());
        KM3_CHECK(!ValidateCommand(c, {80, 1, 65535}, 100).ok());
    }
    c.payload.raw_throttle = 0; KM3_CHECK(ValidateCommand(c, kLimits, 100).ok());
    c.payload.raw_throttle = 1; KM3_CHECK(!ValidateCommand(c, kLimits, 100).ok());
    KM3_CHECK(ValidateCommand(c, {80, 1, 1}, 100).ok());
    c.payload.raw_throttle = 2; KM3_CHECK(!ValidateCommand(c, {80, 1, 1}, 100).ok());
    c.payload.raw_throttle = 8191; KM3_CHECK(!ValidateCommand(c, {80, 1, 8190}, 100).ok());
    c.payload.raw_throttle = 0;
    for (std::uint16_t limit : {std::uint16_t{8192}, std::uint16_t{65535}}) {
        KM3_CHECK(!ValidateCommand(c, {80, 1, limit}, 100).ok());
        KM3_CHECK(!ValidateCommand(PercentCommand(), {80, 1, limit}, 100).ok());
    }
    auto percent = PercentCommand(); percent.payload.value = 101;
    KM3_CHECK(!ValidateCommand(percent, {100, 1, 8191}, 100).ok());
}
KM3_TEST(item3_raw_command_strict_fields_ids_and_deadlines) {
    DriverCommand good{}; good.instance_id = 1; good.operation = Operation::SetThrusterRawThrottle;
    good.deadline_mono_us = 200; good.payload.kind = PayloadKind::RawThrottle;
    good.payload.raw_throttle = 1; const CommandLimits limits{80, 1, 8191};
    for (auto kind : {PayloadKind::None, PayloadKind::Percent, PayloadKind::Climb,
                      PayloadKind::Enabled, PayloadKind::Position, PayloadKind::Channel,
                      static_cast<PayloadKind>(255)}) {
        auto c = good; c.payload.kind = kind; KM3_CHECK(!ValidateCommand(c, limits, 100).ok());
    }
    for (float value : {1.0F, -1.0F, std::numeric_limits<float>::quiet_NaN(),
                        std::numeric_limits<float>::infinity()}) {
        auto c = good; c.payload.value = value; KM3_CHECK(!ValidateCommand(c, limits, 100).ok());
    }
    for (auto direction : {Direction::Down, static_cast<Direction>(255)}) {
        auto c = good; c.payload.direction = direction; KM3_CHECK(!ValidateCommand(c, limits, 100).ok());
    }
    auto c = good; c.payload.enabled = true; KM3_CHECK(!ValidateCommand(c, limits, 100).ok());
    c = good; c.payload.channel = 1; KM3_CHECK(!ValidateCommand(c, limits, 100).ok());
    c = good; c.instance_id = 0; KM3_CHECK(!ValidateCommand(c, limits, 100).ok());
    for (std::uint64_t deadline : {std::uint64_t{0}, std::uint64_t{99}, std::uint64_t{100}}) {
        c = good; c.deadline_mono_us = deadline;
        KM3_CHECK_EQ(ValidateCommand(c, limits, 100).code(), ErrorCode::ECommandTimeout);
    }
    // Every old operation still accepts its valid payload, then rejects raw tail contamination.
    for (unsigned operation = 1; operation <= 12; ++operation) {
        c = good; c.operation = static_cast<Operation>(operation); c.payload = {};
        switch (c.operation) {
        case Operation::SetThrusterPercent: case Operation::SetSuctionOutput: case Operation::SetAirKnifeOutput:
            c.payload.kind = PayloadKind::Percent; c.payload.value = 1; break;
        case Operation::Climb: c.payload.kind = PayloadKind::Climb; c.payload.value = 0.5F; break;
        case Operation::SetThrusterEnabled: case Operation::SetSuctionEnabled: case Operation::SetAirKnifeEnabled:
            c.payload.kind = PayloadKind::Enabled; break;
        case Operation::SetLiftPositionMm: case Operation::SetLiftPositionDeg:
            c.payload.kind = PayloadKind::Position; break;
        case Operation::SetRelayChannel: c.payload.kind = PayloadKind::Channel; c.payload.channel = 1; break;
        default: break;
        }
        KM3_CHECK(ValidateCommand(c, limits, 100).ok());
        c.payload.raw_throttle = 1; KM3_CHECK(!ValidateCommand(c, limits, 100).ok());
    }
}
KM3_TEST(item3_raw_snapshot_selected_range_and_unknown_mask) {
    const auto raw_field = FieldMask(ValueField::RawThrottle);
    for (bool target : {false, true}) {
        for (std::uint16_t raw : {std::uint16_t{0}, std::uint16_t{1}, std::uint16_t{8191},
                                 std::uint16_t{8192}, std::uint16_t{65535}}) {
            auto s = Sample();
            if (target) { s.target_fields = raw_field; s.target.raw_throttle = raw; }
            else { s.measured_fields = raw_field; s.measured.raw_throttle = raw; }
            KM3_CHECK_EQ(ValidateSnapshot(s).ok(), raw <= 8191);
        }
    }
    auto s = Sample(); s.target.raw_throttle = 65535; s.measured.raw_throttle = 65535;
    KM3_CHECK(ValidateSnapshot(s).ok()); // Unselected members carry no measurement claim, like existing values.
    s.target_fields |= 1U << 14U; KM3_CHECK(!ValidateSnapshot(s).ok()); // Next unknown candidate bit.
    s = Sample(); s.measured_fields |= 1U << 14U; KM3_CHECK(!ValidateSnapshot(s).ok());
}

// Integration: add #include "km3/candidate_stop_evidence.hpp" to existing includes;
// append this fragment BEFORE the existing KM3_TEST_MAIN(). Preserve every old case.
// HARDWAREOWNERDECISION: all units/times below are synthetic, not hardware limits.
namespace {
CandidateStopPolicy CandidateLiftPolicy() {
    CandidateStopPolicy p{};
    p.kind = CandidateStopKind::LiftHold; p.approved = true; p.policy_revision = 1;
    p.dwell_us = 1000; p.max_abs_velocity = 0.1F; p.position_tolerance = 1.0F;
    p.require_brake = true;
    return p;
}
CandidateStopBinding CandidateBinding() {
    CandidateStopBinding b{}; b.expected_boot_id.bytes[0] = 7; b.expected_instance_id = 11;
    return b;
}
CandidateStopEvidence CandidateLiftSample(std::uint64_t seq, std::uint64_t sample) {
    CandidateStopEvidence e{};
    e.source = CandidateStopSource::IndependentFeedback;
    e.boot_id = CandidateBinding().expected_boot_id; e.instance_id = 11;
    e.sample_seq = seq; e.sample_mono_us = sample; e.received_mono_us = sample;
    e.max_age_ms = 10; e.policy_revision = 1; e.validity = Validity::Valid;
    e.evidence_fields = CandidateStopFieldMask(CandidateStopField::Velocity) |
        CandidateStopFieldMask(CandidateStopField::Position) |
        CandidateStopFieldMask(CandidateStopField::MotionInactive) |
        CandidateStopFieldMask(CandidateStopField::BrakeEngaged);
    e.position = 20; e.motion_inactive = true; e.brake_engaged = true;
    return e;
}
CandidateStopPolicy CandidateRelayPolicy() {
    auto p = CandidateLiftPolicy(); p.kind = CandidateStopKind::RelaySafeOutputs;
    p.require_brake = false;
    // Includes channel 1, 63, 64, 127, 128, 191, 192 and 255.
    p.relay_required_mask[0] = (std::uint64_t{1} << 1U) | (std::uint64_t{1} << 63U);
    for (std::size_t i = 1; i < 4; ++i) {
        p.relay_required_mask[i] = 1U | (std::uint64_t{1} << 63U);
    }
    for (std::size_t i = 0; i < 4; ++i) { p.relay_declared_mask[i] = p.relay_required_mask[i]; }
    return p;
}
CandidateStopEvidence CandidateRelaySample(std::uint64_t seq, std::uint64_t sample) {
    auto e = CandidateLiftSample(seq, sample);
    e.evidence_fields = CandidateStopFieldMask(CandidateStopField::RelayOutputs);
    const auto p = CandidateRelayPolicy();
    for (std::size_t i = 0; i < 4; ++i) {
        e.relay_required_mask[i] = p.relay_required_mask[i];
        e.relay_measured_safe_mask[i] = p.relay_required_mask[i];
    }
    return e;
}
// A rejected intermediate sample must remove all accumulated dwell. The next
// valid sample only starts a fresh window, followed by a new complete interval.
void CandidateRejectClearsWindow(const CandidateStopEvidence& bad, std::uint64_t now = 1500) {
    CandidateStopEvaluator evaluator{}; const auto p = CandidateLiftPolicy();
    const auto b = CandidateBinding();
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(1, 1000), 1000));
    KM3_CHECK(!evaluator.Evaluate(p, b, bad, now));
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(3, 2000), 2000));
    KM3_CHECK(evaluator.Evaluate(p, b, CandidateLiftSample(4, 3000), 3000));
}
}  // namespace

KM3_TEST(candidate_stop_defaults_are_fixed_and_unapproved) {
    static_assert(std::is_trivially_copyable_v<CandidateStopPolicy>);
    static_assert(std::is_standard_layout_v<CandidateStopPolicy>);
    static_assert(std::is_trivially_copyable_v<CandidateStopEvidence>);
    static_assert(std::is_standard_layout_v<CandidateStopEvidence>);
    const CandidateStopPolicy empty{};
    KM3_CHECK(!empty.approved); KM3_CHECK(empty.kind == CandidateStopKind::Unsupported);
    auto p = CandidateLiftPolicy(); const auto b = CandidateBinding();
    auto rejects = [&](const CandidateStopPolicy& invalid) {
        CandidateStopEvaluator evaluator{};
        KM3_CHECK(!evaluator.Evaluate(invalid, b, CandidateLiftSample(1, 1000), 1000));
        KM3_CHECK(!evaluator.Evaluate(invalid, b, CandidateLiftSample(2, 2000), 2000));
    };
    rejects(empty);
    auto invalid = p; invalid.approved = false; rejects(invalid);  // mutant approved bypass
    invalid = p; invalid.policy_revision = 0; rejects(invalid);
    invalid = p; invalid.dwell_us = 0; rejects(invalid);
    for (auto kind : {CandidateStopKind::Unsupported, static_cast<CandidateStopKind>(255)}) {
        invalid = p; invalid.kind = kind; rejects(invalid);
    }
    for (float value : {-1.0F, std::numeric_limits<float>::infinity(),
                        std::numeric_limits<float>::quiet_NaN()}) {
        invalid = p; invalid.max_abs_velocity = value; rejects(invalid);
        invalid = p; invalid.position_tolerance = value; rejects(invalid);
    }
    invalid = p; invalid.relay_declared_mask[0] = 2; rejects(invalid);
}

KM3_TEST(candidate_stop_requires_two_advancing_samples_and_full_sample_dwell) {
    const auto p = CandidateLiftPolicy(); const auto b = CandidateBinding();
    CandidateStopEvaluator evaluator{};
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(1, 1000), 1000));
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(2, 1999), 1999));
    KM3_CHECK(evaluator.Evaluate(p, b, CandidateLiftSample(3, 2000), 2000));
    evaluator.Reset();
    // now alone cannot create dwell or turn a single sample into proof.
    const auto single = CandidateLiftSample(1, 1000);
    KM3_CHECK(!evaluator.Evaluate(p, b, single, 2000));
    KM3_CHECK(!evaluator.Evaluate(p, b, single, 3000));
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(2, 2000), 3000));
    KM3_CHECK(evaluator.Evaluate(p, b, CandidateLiftSample(3, 3000), 3000));
}

KM3_TEST(candidate_stop_rejects_untrusted_identity_source_validity_and_unknown_bits) {
    const auto good = CandidateLiftSample(2, 1500); auto bad = good;
    bad.boot_id.bytes[0] = 8; CandidateRejectClearsWindow(bad);
    bad = good; bad.instance_id = 12; CandidateRejectClearsWindow(bad);
    bad = good; bad.policy_revision = 2; CandidateRejectClearsWindow(bad);
    for (auto source : {CandidateStopSource::Unknown, CandidateStopSource::WriteAck,
                        CandidateStopSource::CommandTarget, static_cast<CandidateStopSource>(255)}) {
        bad = good; bad.source = source; CandidateRejectClearsWindow(bad);
    }
    for (auto validity : {Validity::Unknown, Validity::Stale, Validity::Missing,
                          Validity::Fault, Validity::Unsupported, static_cast<Validity>(255)}) {
        bad = good; bad.validity = validity; CandidateRejectClearsWindow(bad);
    }
    bad = good; bad.error = ErrorCode::EInvalidRequest; CandidateRejectClearsWindow(bad);
    bad = good; bad.error = static_cast<ErrorCode>(65535); CandidateRejectClearsWindow(bad);
    bad = good; bad.evidence_fields |= 1U << 31U; CandidateRejectClearsWindow(bad);
    const auto p = CandidateLiftPolicy();
    for (int fault = 0; fault < 2; ++fault) {
        auto b = CandidateBinding();
        if (fault == 0) { b.expected_boot_id = {}; } else { b.expected_instance_id = 0; }
        CandidateStopEvaluator evaluator{};
        KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(1, 1000), 1000));
        KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(2, 2000), 2000));
    }
}

KM3_TEST(candidate_stop_time_and_sequence_failures_clear_dwell) {
    const auto good = CandidateLiftSample(2, 1500); auto bad = good;
    bad.sample_seq = 0; CandidateRejectClearsWindow(bad);
    bad = good; bad.sample_seq = 1; CandidateRejectClearsWindow(bad);
    bad = good; bad.sample_mono_us = 0; CandidateRejectClearsWindow(bad);
    bad = good; bad.sample_mono_us = 1000; CandidateRejectClearsWindow(bad);
    bad = good; bad.sample_mono_us = 999; CandidateRejectClearsWindow(bad);
    bad = good; bad.max_age_ms = 0; CandidateRejectClearsWindow(bad);
    bad = good; bad.sample_mono_us = 1501; CandidateRejectClearsWindow(bad);
    bad = good; bad.received_mono_us = 1501; CandidateRejectClearsWindow(bad);
    // Older than age, without rolling the evaluation clock backwards.
    CandidateStopEvaluator evaluator{}; const auto p = CandidateLiftPolicy();
    const auto b = CandidateBinding();
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(1, 1000), 1000));
    auto old = CandidateLiftSample(2, 1500); old.max_age_ms = 1;
    KM3_CHECK(!evaluator.Evaluate(p, b, old, 2501));
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(3, 3000), 3000));
    KM3_CHECK(evaluator.Evaluate(p, b, CandidateLiftSample(4, 4000), 4000));
    evaluator.Reset();
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(1, 1000), 1000));
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(2, 999), 999));
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(3, 2000), 2000));
}

KM3_TEST(candidate_lift_checks_required_fields_brake_velocity_and_window_anchor) {
    const auto good = CandidateLiftSample(2, 1500); auto bad = good;
    for (auto field : {CandidateStopField::Velocity, CandidateStopField::Position,
                       CandidateStopField::MotionInactive, CandidateStopField::BrakeEngaged}) {
        bad = good; bad.evidence_fields &= ~CandidateStopFieldMask(field);
        CandidateRejectClearsWindow(bad);
    }
    bad = good; bad.evidence_fields = 0; CandidateRejectClearsWindow(bad);
    bad = good; bad.motion_inactive = false; CandidateRejectClearsWindow(bad);
    bad = good; bad.brake_engaged = false; CandidateRejectClearsWindow(bad);
    for (float velocity : {-0.2F, 0.2F, std::numeric_limits<float>::infinity(),
                           std::numeric_limits<float>::quiet_NaN()}) {
        bad = good; bad.velocity = velocity; CandidateRejectClearsWindow(bad);
    }
    bad = good; bad.position = std::numeric_limits<float>::quiet_NaN();
    CandidateRejectClearsWindow(bad);
    CandidateStopEvaluator evaluator{}; auto p = CandidateLiftPolicy();
    const auto b = CandidateBinding();
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(1, 1000), 1000));
    auto step = CandidateLiftSample(2, 1500); step.position = 20.75F;
    KM3_CHECK(!evaluator.Evaluate(p, b, step, 1500));
    step = CandidateLiftSample(3, 2000); step.position = 21.5F;
    KM3_CHECK(!evaluator.Evaluate(p, b, step, 2000));  // per-step drift would incorrectly pass
    evaluator.Reset(); p.require_brake = false; p.max_abs_velocity = 0; p.position_tolerance = 0;
    auto e = CandidateLiftSample(1, 1000);
    e.evidence_fields &= ~CandidateStopFieldMask(CandidateStopField::BrakeEngaged);
    e.brake_engaged = false;
    KM3_CHECK(!evaluator.Evaluate(p, b, e, 1000));
    e.sample_seq = 2; e.sample_mono_us = 2000; e.received_mono_us = 2000;
    KM3_CHECK(evaluator.Evaluate(p, b, e, 2000));
}

KM3_TEST(candidate_stop_gaps_policy_changes_and_reboots_require_new_windows) {
    auto p = CandidateLiftPolicy(); p.dwell_us = 2000;
    const auto b = CandidateBinding(); CandidateStopEvaluator evaluator{};
    auto e = CandidateLiftSample(1, 1000); e.max_age_ms = 1;
    KM3_CHECK(!evaluator.Evaluate(p, b, e, 1000));
    e = CandidateLiftSample(2, 3000); e.max_age_ms = 10;
    KM3_CHECK(!evaluator.Evaluate(p, b, e, 3000));  // previous tighter age governs gap
    e = CandidateLiftSample(3, 5000);
    KM3_CHECK(evaluator.Evaluate(p, b, e, 5000));
    p.position_tolerance = 2;  // changed contents with same revision still clears
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(4, 6000), 6000));
    auto next_b = b; next_b.expected_boot_id.bytes[0] = 8;
    e = CandidateLiftSample(1, 7000); e.boot_id = next_b.expected_boot_id;
    KM3_CHECK(!evaluator.Evaluate(p, next_b, e, 7000));
    e.sample_seq = 2; e.sample_mono_us = 8000; e.received_mono_us = 8000;
    KM3_CHECK(!evaluator.Evaluate(p, next_b, e, 8000));
    e.sample_seq = 3; e.sample_mono_us = 9000; e.received_mono_us = 9000;
    KM3_CHECK(evaluator.Evaluate(p, next_b, e, 9000));
}

KM3_TEST(candidate_relay_requires_every_approved_channel_and_rejects_mask_forgery) {
    const auto p = CandidateRelayPolicy(); const auto b = CandidateBinding();
    CandidateStopEvaluator evaluator{};
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateRelaySample(1, 1000), 1000));
    KM3_CHECK(evaluator.Evaluate(p, b, CandidateRelaySample(2, 2000), 2000));
    for (std::size_t word = 0; word < 4; ++word) {
        for (unsigned bit : {word == 0 ? 1U : 0U, 63U}) {
            evaluator.Reset();
            KM3_CHECK(!evaluator.Evaluate(p, b, CandidateRelaySample(1, 1000), 1000));
            auto bad = CandidateRelaySample(2, 2000);
            bad.relay_measured_safe_mask[word] &= ~(std::uint64_t{1} << bit);
            KM3_CHECK(!evaluator.Evaluate(p, b, bad, 2000));  // mutant: omit one channel
            bad.relay_required_mask[word] &= ~(std::uint64_t{1} << bit);
            bad.sample_seq = 3; bad.sample_mono_us = 3000; bad.received_mono_us = 3000;
            KM3_CHECK(!evaluator.Evaluate(p, b, bad, 3000));  // cannot weaken policy via evidence
        }
    }
    auto rejects = [&](CandidateStopPolicy invalid, CandidateStopEvidence e) {
        CandidateStopEvaluator test{};
        KM3_CHECK(!test.Evaluate(invalid, b, e, 1000));
        e.sample_seq = 2; e.sample_mono_us = 2000; e.received_mono_us = 2000;
        KM3_CHECK(!test.Evaluate(invalid, b, e, 2000));
    };
    auto bad = CandidateRelaySample(1, 1000);
    bad.relay_measured_safe_mask[0] |= 1U; rejects(p, bad);  // channel 0 forbidden
    bad = CandidateRelaySample(1, 1000); bad.relay_measured_safe_mask[0] |= 4U; rejects(p, bad);
    bad = CandidateRelaySample(1, 1000); bad.evidence_fields = 0; rejects(p, bad);
    auto invalid = p;
    for (auto& mask : invalid.relay_required_mask) { mask = 0; }
    rejects(invalid, CandidateRelaySample(1, 1000));
    invalid = p; invalid.relay_required_mask[0] |= 4U; rejects(invalid, CandidateRelaySample(1, 1000));
    invalid = p; invalid.relay_declared_mask[0] |= 1U; rejects(invalid, CandidateRelaySample(1, 1000));
    // Unselected lift bytes have no measurement meaning; selected NaN must reject.
    evaluator.Reset(); bad = CandidateRelaySample(1, 1000);
    bad.position = std::numeric_limits<float>::quiet_NaN();
    bad.velocity = std::numeric_limits<float>::quiet_NaN();
    KM3_CHECK(!evaluator.Evaluate(p, b, bad, 1000));
    bad.sample_seq = 2; bad.sample_mono_us = 2000; bad.received_mono_us = 2000;
    KM3_CHECK(evaluator.Evaluate(p, b, bad, 2000));
    bad.sample_seq = 3; bad.sample_mono_us = 3000; bad.received_mono_us = 3000;
    bad.evidence_fields |= CandidateStopFieldMask(CandidateStopField::Velocity);
    KM3_CHECK(!evaluator.Evaluate(p, b, bad, 3000));
}

KM3_TEST(candidate_stop_uint64_edges_do_not_wrap_or_synthesize_progress) {
    auto p = CandidateLiftPolicy(); p.dwell_us = 1;
    const auto b = CandidateBinding(); CandidateStopEvaluator evaluator{};
    const auto top = std::numeric_limits<std::uint64_t>::max();
    auto e = CandidateLiftSample(top - 1, top - 1); e.max_age_ms = 0xffffffffU;
    KM3_CHECK(!evaluator.Evaluate(p, b, e, top - 1));
    e.sample_seq = top; e.sample_mono_us = top; e.received_mono_us = top;
    KM3_CHECK(evaluator.Evaluate(p, b, e, top));
    e.sample_seq = 1;
    KM3_CHECK(!evaluator.Evaluate(p, b, e, top));  // no wrap-around ordering
    evaluator.Reset(); p.dwell_us = top;
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(1, 1000), 1000));
    KM3_CHECK(!evaluator.Evaluate(p, b, CandidateLiftSample(2, 2000), 2000));
}

KM3_TEST_MAIN()

// Numeric operation intentionally compiles against the pre-item4 interface.
KM3_TEST(item4_clear_none_baseline_compatible_admission_probe) {
    DriverCommand c{}; c.instance_id = 1; c.operation = static_cast<Operation>(14);
    c.deadline_mono_us = 200; c.payload.kind = PayloadKind::None;
    KM3_CHECK(ValidateCommand(c, kLimits, 100).ok());
}

KM3_TEST(item4_clear_append_only_enum_and_strict_empty_payload) {
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::ClearServoFault), 14U);
    KM3_CHECK_EQ(static_cast<unsigned>(Operation::SetThrusterRawThrottle), 13U);
    KM3_CHECK_EQ(static_cast<unsigned>(PayloadKind::None), 0U);
    DriverCommand good{}; good.instance_id = 1; good.operation = Operation::ClearServoFault;
    good.deadline_mono_us = 200;
    KM3_CHECK(ValidateCommand(good, kLimits, 100).ok());
    for (auto kind : {PayloadKind::Percent, PayloadKind::Climb, PayloadKind::Enabled,
                      PayloadKind::Position, PayloadKind::Channel, PayloadKind::RawThrottle,
                      static_cast<PayloadKind>(255)}) {
        auto c = good; c.payload.kind = kind;
        KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::EInvalidRequest);
    }
    for (float value : {1.0F, -1.0F, std::numeric_limits<float>::quiet_NaN(),
                        std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        auto c = good; c.payload.value = value;
        KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::EInvalidRequest);
    }
    for (auto direction : {Direction::Down, static_cast<Direction>(255)}) {
        auto c = good; c.payload.direction = direction;
        KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::EInvalidRequest);
    }
    auto c = good; c.payload.enabled = true;
    KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::EInvalidRequest);
    for (std::uint16_t channel : {std::uint16_t{1}, std::uint16_t{65535}}) {
        c = good; c.payload.channel = channel;
        KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::EInvalidRequest);
    }
    for (std::uint16_t raw : {std::uint16_t{1}, std::uint16_t{8191}, std::uint16_t{65535}}) {
        c = good; c.payload.raw_throttle = raw;
        KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::EInvalidRequest);
    }
    c = good; c.instance_id = 0;
    KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::EInvalidRequest);
    for (auto deadline : {std::uint64_t{0}, std::uint64_t{99}, std::uint64_t{100}}) {
        c = good; c.deadline_mono_us = deadline;
        KM3_CHECK_EQ(ValidateCommand(c, kLimits, 100).code(), ErrorCode::ECommandTimeout);
    }
}

KM3_TEST(command_limits_remains_fixed_pod_and_zero_initialized) {
    KM3_CHECK((std::is_trivial_v<CommandLimits>));
    KM3_CHECK((std::is_trivially_copyable_v<CommandLimits>));
    KM3_CHECK((std::is_standard_layout_v<CommandLimits>));
    const CommandLimits value{};
    const CommandLimits aggregate{80, 1};
    KM3_CHECK_EQ(value.max_raw_throttle, 0U);
    KM3_CHECK_EQ(aggregate.max_raw_throttle, 0U);
}
