#include "test_harness.hpp"
#include "ts5009_36b_controller.hpp"

#include <algorithm>
#include <deque>
#include <functional>
#include <iostream>
#include <limits>
#include <type_traits>
#include <thread>

using namespace km3;
namespace ts = km3::drivers::ts5009_36b;
namespace {
thread_local std::uint64_t now_us = 1000000;
thread_local unsigned clock_override_countdown = 0;
thread_local std::uint64_t clock_override_value = 0;
std::uint64_t Clock() noexcept {
    if (clock_override_countdown && --clock_override_countdown == 0)
        return clock_override_value;
    return now_us;
}
ts::NodeConfig Config(std::uint8_t id = 1) {
    ts::NodeConfig c;
    c.node_id = id;
    c.response_policy = ts::ResponsePolicy::VerifiedSameId;
    c.response_evidence = "mock-only field-evidence fixture";
    c.jog_speed_dps = 65535;
    return c;
}
ts::NodeConfig BrakeConfig(std::uint8_t id = 1) {
    auto c = Config(id);
    c.brake_ack_contract_verified = true;
    c.brake_ack_evidence = "mock-only exclusive serial unicast with one reply per request";
    return c;
}
void Put(CanFrame& f, std::size_t at, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i)
        f.data[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}
std::int32_t Target(const CanFrame& f) {
    std::uint32_t raw = 0;
    for (std::size_t i = 0; i < 4; ++i) raw |= std::uint32_t(f.data[4 + i]) << (8 * i);
    return static_cast<std::int32_t>(raw <= 2147483647U ? std::int64_t(raw)
                                                        : std::int64_t(raw) - 4294967296LL);
}
struct Motor {
    std::int64_t angle = 10000;
    int temperature = 20, speed = 0;
    std::uint8_t state = 0, error = 0, brake = 1, run_state = 0;
};
class MockCan final : public ICanDevice {
public:
    std::array<Motor, 32> motors{};
    std::vector<CanFrame> sent;
    std::deque<CanFrame> queued;
    std::function<void(const CanFrame&)> on_send;
    std::function<void()> before_receive;
    std::uint32_t response_offset = 0;
    int drop_command = -1, fail_command = -1;
    bool complete_immediately = false;
    const std::string& LogicalName() const noexcept override { return logical_; }
    CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
    CanCapabilities Capabilities() const override { return {}; }
    Status Open() noexcept override { return Status::Ok(); }
    Status Close() noexcept override { return Status::Ok(); }
    bool IsOpen() const noexcept override { return true; }
    DeviceStatus StatusOf() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return {}; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& f) noexcept override {
        sent.push_back(f);
        if (on_send)
            on_send(f);
        if (f.data[0] == fail_command)
            return Status(ErrorCode::EDeviceOffline);
        if (f.data[0] == drop_command)
            return Status::Ok();
        auto reply = f;
        reply.id += response_offset;
        auto& m = motors.at(f.id - 0x141);
        switch (f.data[0]) {
        case 0x9A:
            reply.data = {};
            reply.data[0] = 0x9A;
            reply.data[1] = m.temperature;
            Put(reply, 2, 2400, 2);
            Put(reply, 4, 125, 2);
            reply.data[6] = m.state;
            reply.data[7] = m.error;
            break;
        case 0xA4:
            if (complete_immediately)
                m.angle = Target(f);
            [[fallthrough]];
        case 0x9C:
            reply.data = {};
            reply.data[0] = f.data[0];
            reply.data[1] = m.temperature;
            Put(reply, 2, 64, 2);
            Put(reply, 4, static_cast<std::uint16_t>(m.speed), 2);
            Put(reply, 6, 1, 2);
            break;
        case 0x8C:
            if (f.data[1] != 0x10)
                m.brake = f.data[1];
            reply.data[1] = m.brake;
            break;
        case 0x92:
            Put(reply, 1, static_cast<std::uint64_t>(m.angle), 7);
            break;
        case 0x19:
            Put(reply, 6, 0x1234, 2);
            break;
        case 0x94:
            Put(reply, 4, 10000, 4);
            break;
        case 0x90:
            Put(reply, 2, 123, 2);
            Put(reply, 4, 456, 2);
            Put(reply, 6, 789, 2);
            break;
        case 0x30:
            for (std::size_t i = 2; i < 8; ++i) reply.data[i] = i;
            break;
        case 0x33:
            Put(reply, 4, 1234, 4);
            break;
        case 0x37:
            reply.data[4] = 7;
            break;
        case 0x88:
            m.state = m.run_state;
            break;
        case 0x81:
            m.speed = 0;
            break;
        default:
            return Status(ErrorCode::EInvalidRequest);
        }
        queued.push_back(reply);
        return Status::Ok();
    }
    Result<CanFrame> Receive(int timeout_ms) override {
        if (before_receive)
            before_receive();
        if (queued.empty()) {
            now_us += std::uint64_t(timeout_ms) * 1000;
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        }
        now_us += 100;
        auto frame = queued.front();
        queued.pop_front();
        return Result<CanFrame>::Ok(frame);
    }
    std::size_t Count(std::uint8_t command) const {
        return std::count_if(sent.begin(), sent.end(),
                             [=](const auto& f) { return f.data[0] == command; });
    }

private:
    std::string logical_ = "can-2";
};
void Ready(ts::Controller& c, std::uint8_t id = 1) {
    KM3_REQUIRE(c.Refresh(id, ts::RefreshKind::Safety).ok());
}
ts::NodeSnapshot Snapshot(ts::Controller& c, std::uint8_t id = 1) {
    const auto s = c.Snapshot(id);
    KM3_CHECK(s.ok());
    return s.value();
}
}  // namespace

KM3_TEST(controller_is_unique_owner_and_typed_config_is_validated) {
    static_assert(!std::is_copy_constructible_v<ts::Controller>);
    static_assert(!std::is_move_constructible_v<ts::Controller>);
    MockCan bus;
    for (int bad = 0; bad < 28; ++bad) {
        auto config = Config();
        if (bad == 0)
            config.node_id = 0;
        if (bad == 1)
            config.node_id = 33;
        if (bad == 2)
            config.role = static_cast<ts::Role>(255);
        if (bad == 3)
            config.side = static_cast<ts::Side>(255);
        if (bad == 4)
            config.direction = static_cast<ts::Direction>(0);
        if (bad == 5)
            config.reduction_ratio = 0;
        if (bad == 6)
            config.reduction_ratio = std::numeric_limits<double>::infinity();
        if (bad == 7)
            config.reply_timeout = std::chrono::milliseconds(0);
        if (bad == 8)
            config.max_preflight_age = std::chrono::milliseconds(-1);
        if (bad == 9)
            config.jog_max_raw = 18001;
        if (bad == 10)
            config.cumulative_max_raw = 4608001;
        if (bad == 11)
            config.jog_speed_dps = 65536;
        if (bad == 12)
            config.jog_speed_dps = 72001;
        if (bad == 13)
            config.response_evidence = " \t";
        if (bad == 14)
            config.response_policy = static_cast<ts::ResponsePolicy>(255);
        if (bad == 15) {
            config.soft_min_raw = 1;
            config.soft_max_raw = 1;
        }
        if (bad == 16)
            config.reduction_ratio = std::numeric_limits<double>::denorm_min();
        if (bad == 17)
            config.reply_timeout = std::chrono::milliseconds::max();
        if (bad == 18)
            config.arrival_tolerance_raw = 3601;
        if (bad == 19)
            config.stationary_speed_dps = 101;
        if (bad == 20)
            config.overspeed_instant_percent = 100;
        if (bad == 21)
            config.overspeed_instant_percent = 401;
        if (bad == 22)
            config.overspeed_sustained_percent = 99;
        if (bad == 23)
            config.overspeed_sustained_percent = 201;
        if (bad == 24)
            config.overspeed_sustain_ms = 0;
        if (bad == 25)
            config.overspeed_sustain_ms = 5001;
        if (bad == 26)
            config.overspeed_instant_percent = 0;
        if (bad == 27)
            config.stationary_speed_dps = UINT32_MAX;
        ts::Controller controller(bus, {{config}}, Clock);
        KM3_CHECK_EQ(controller.Validate().code(), ErrorCode::EInvalidConfig);
        KM3_CHECK(!controller.Refresh(1));
        KM3_CHECK(!controller.SubmitJog(1, 1, 1));
        KM3_CHECK(bus.sent.empty());
    }
    ts::Controller duplicate(bus, {{Config(), Config()}}, Clock);
    KM3_CHECK(!duplicate.Validate());
}

KM3_TEST(controller_full_readback_preserves_raw_and_computes_units_in_cpp) {
    MockCan bus;
    ts::Controller c(bus, {{Config()}}, Clock);
    for (auto angle : {3600, 18000, 162000}) {
        bus.motors[0].angle = angle;
        auto read = c.Refresh(1);
        KM3_REQUIRE(read.ok());
        const auto& s = read.value();
        for (auto* sample : {&s.status1_sample, &s.status2_sample, &s.encoder_sample,
                             &s.multi_angle_sample, &s.single_angle_sample, &s.brake_sample}) {
            KM3_CHECK(sample->valid);
            KM3_CHECK(sample->received_mono_us > 0);
            KM3_CHECK_EQ(sample->raw.id, 0x141U);
        }
        KM3_CHECK_EQ(s.motor_degrees, angle / 100.0);
        KM3_CHECK_EQ(s.output_degrees, angle / 3600.0);
        KM3_CHECK_EQ(s.voltage_v, 24.0);
        KM3_CHECK_EQ(s.bus_current_a, 1.25);
        KM3_CHECK_EQ(s.iq_a, 64 * 66.0 / 4096.0);
        for (auto* sample : {&s.pid_sample, &s.acceleration_sample, &s.max_torque_sample}) {
            KM3_CHECK(!sample->valid);
            KM3_CHECK_EQ(sample->received_mono_us, 0U);
        }
        KM3_CHECK(!s.ratio_field_verified && !s.direction_field_verified);
    }
    auto negative = Config(2);
    negative.direction = ts::Direction::Negative;
    negative.reduction_ratio = 18;
    ts::Controller other(bus, {{negative}}, Clock);
    bus.motors[1].angle = 3600;
    Ready(other, 2);
    KM3_CHECK_EQ(Snapshot(other, 2).output_degrees, -2.0);
}

KM3_TEST(controller_parameter_silent_peers_full_refresh_and_actions_never_request_parameters) {
    for (auto silent : std::array<std::uint8_t, 3>{0x30, 0x33, 0x37}) {
        MockCan bus;
        bus.drop_command = silent;
        ts::Controller c(
            bus, {{BrakeConfig(), BrakeConfig(3)}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        for (auto id : std::array<std::uint8_t, 2>{1, 3}) {
            const auto first = bus.sent.size();
            auto result = c.Refresh(id, ts::RefreshKind::Full);
            KM3_REQUIRE(result.ok());
            const auto& s = result.value();
            KM3_CHECK(!s.isolated && s.last_error == ErrorCode::Ok);
            for (auto* sample : {&s.pid_sample, &s.acceleration_sample, &s.max_torque_sample})
                KM3_CHECK(!sample->valid && sample->received_mono_us == 0);
            for (auto* sample : {&s.status1_sample, &s.status2_sample, &s.brake_sample,
                                 &s.multi_angle_sample, &s.encoder_sample, &s.single_angle_sample})
                KM3_CHECK(sample->valid);
            // Assert the independent peer's actual request audit, including 8C read mode.
            for (auto command : {0x9A, 0x9C, 0x8C, 0x92, 0x90, 0x94}) {
                KM3_CHECK_EQ(std::count_if(bus.sent.begin() + first, bus.sent.end(),
                                           [=](const auto& f) {
                                               return f.id == 0x140U + id && f.data[0] == command;
                                           }),
                             1);
            }
            KM3_CHECK_EQ(bus.sent[first + 2].data[1], 0x10);
        }
        KM3_REQUIRE(c.Run(1).ok());
        KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
        KM3_REQUIRE(c.Refresh(1, ts::RefreshKind::Safety).ok());
        KM3_CHECK(Snapshot(c).motion_active);
        KM3_REQUIRE(c.RequestStop(1).ok());
        KM3_REQUIRE(c.Refresh(1, ts::RefreshKind::Full).ok());
        KM3_CHECK(Snapshot(c).motion_active);
        KM3_REQUIRE(c.Refresh(1, ts::RefreshKind::Safety).ok());
        KM3_CHECK(!Snapshot(c).motion_active);
        KM3_REQUIRE(c.SetBrake(1, ts::BrakeState::Applied).ok());
        KM3_REQUIRE(c.Refresh(1, ts::RefreshKind::Full).ok());
        const auto stopped = Snapshot(c);
        KM3_CHECK(!stopped.brake_tainted && stopped.brake_sample.valid);
        KM3_CHECK_EQ(stopped.brake, ts::BrakeState::Applied);
        for (auto* sample :
             {&stopped.pid_sample, &stopped.acceleration_sample, &stopped.max_torque_sample})
            KM3_CHECK(!sample->valid && sample->received_mono_us == 0);
        const auto count = bus.sent.size();
        KM3_CHECK(!c.SubmitJog(1, 1, 1));
        KM3_CHECK_EQ(bus.sent.size(), count);
        for (auto parameter : std::array<std::uint8_t, 3>{0x30, 0x33, 0x37})
            KM3_CHECK_EQ(bus.Count(parameter), 0U);
        KM3_CHECK_EQ(bus.Count(0x31), 0U);
        KM3_CHECK_EQ(bus.Count(0x32), 0U);
        KM3_CHECK_EQ(bus.Count(0xA4), 1U);
        KM3_CHECK_EQ(bus.Count(0x88), 1U);
        KM3_CHECK_EQ(bus.Count(0x81), 1U);
    }
}

KM3_TEST(controller_default_and_evidence_gates_never_trust_same_id) {
    MockCan bus;
    auto config = Config();
    config.response_policy = ts::ResponsePolicy::RejectRequestId;
    config.response_evidence.clear();
    ts::Controller c(bus, {{config}}, Clock);
    KM3_CHECK_EQ(c.Refresh(1).code(), ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(bus.Count(0x9A), 1U);
    KM3_CHECK_EQ(bus.Count(0x81), 0U);
    KM3_CHECK(Snapshot(c).isolated);
    const auto count = bus.sent.size();
    KM3_CHECK(!c.Refresh(1));
    KM3_CHECK(!c.Run(1));
    KM3_CHECK(!c.SubmitJog(1, 1, 1));
    KM3_CHECK_EQ(bus.sent.size(), count);
    auto stopped = c.RequestStop(1);
    KM3_REQUIRE(stopped.ok());
    KM3_CHECK(stopped.value().sent && !stopped.value().observation_confirmed);
    KM3_CHECK_EQ(bus.sent.size(), count + 1);
    KM3_CHECK_EQ(bus.sent.back().data[0], 0x81);
    auto offset = Config();
    offset.response_policy = ts::ResponsePolicy::VerifiedOffsetId;
    MockCan alternate;
    alternate.response_offset = 0x100;
    ts::Controller verified(alternate, {{offset}}, Clock);
    Ready(verified);
}

KM3_TEST(controller_invalid_frames_echoes_and_wrong_commands_cannot_change_state) {
    for (int bad = 0; bad < 10; ++bad) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        Ready(c);
        const auto before = Snapshot(c);
        bool injected = false, checked = false;
        bus.on_send = [&](const CanFrame& request) {
            if (injected || request.data[0] != 0x9A)
                return;
            injected = true;
            auto f = request;
            f.data[1] = 99;
            if (bad == 0)
                f.id++;
            if (bad == 1)
                f.data[0] = 0x9C;
            if (bad == 2)
                f.dlc = 7;
            if (bad == 3)
                f.dlc = 9;
            if (bad == 4)
                f.extended = true;
            if (bad == 5)
                f.remote = true;
            if (bad == 6)
                f.fd = true;
            if (bad == 7)
                f.bitrate_switch = true;
            if (bad == 8)
                f = request;
            if (bad == 9)
                f.id = 0x80000141U;
            bus.queued.push_back(f);
        };
        unsigned receives = 0;
        bus.before_receive = [&] {
            if (++receives != 2)
                return;
            const auto s = Snapshot(c);
            KM3_CHECK_EQ(s.status1.temperature_c, before.status1.temperature_c);
            KM3_CHECK_EQ(s.status1_sample.received_mono_us, before.status1_sample.received_mono_us);
            KM3_CHECK_EQ(s.status1_sample.valid, before.status1_sample.valid);
            KM3_CHECK_EQ(s.brake, before.brake);
            KM3_CHECK_EQ(s.isolated, before.isolated);
            checked = true;
        };
        Ready(c);
        KM3_CHECK(checked);
    }
}

KM3_TEST(controller_timeout_latches_unknown_and_late_reply_is_never_reused) {
    MockCan bus;
    ts::Controller c(bus, {{Config(), Config(2)}}, Clock);
    Ready(c);
    const auto before = Snapshot(c);
    bus.drop_command = 0x9A;
    KM3_CHECK_EQ(c.Refresh(1).code(), ErrorCode::ECommandTimeout);
    const auto isolated = Snapshot(c);
    KM3_CHECK(isolated.isolated);
    KM3_CHECK_EQ(isolated.brake, ts::BrakeState::Unknown);
    KM3_CHECK(!isolated.status1_sample.valid && !isolated.status2_sample.valid &&
              !isolated.multi_angle_sample.valid && !isolated.brake_sample.valid);
    KM3_CHECK_EQ(isolated.status1_sample.raw.data, before.status1_sample.raw.data);
    auto late = before.status1_sample.raw;
    late.data[1] = 70;
    bus.queued.push_back(late);
    const auto sent = bus.sent.size();
    KM3_CHECK(!c.Refresh(1));
    KM3_CHECK(!c.SubmitJog(1, 1, 1));
    KM3_CHECK_EQ(bus.sent.size(), sent);
    KM3_CHECK_EQ(Snapshot(c).status1.temperature_c, 20);
    bus.drop_command = -1;
    Ready(c, 2);  // Other node remains readable; stale node1 frame is ignored.
    KM3_CHECK_EQ(Snapshot(c).status1.temperature_c, 20);
    KM3_CHECK_EQ(bus.Count(0x9A), 3U);  // node1 initial, node1 timeout, node2 first read; no retry.
}

KM3_TEST(controller_reentrancy_is_rejected_without_nested_transactions) {
    MockCan bus;
    ts::Controller c(bus, {{Config()}}, Clock);
    bool checked = false;
    bus.on_send = [&](const CanFrame&) {
        if (checked)
            return;
        checked = true;
        KM3_CHECK_EQ(c.Refresh(1).code(), ErrorCode::EDeviceBusy);
        KM3_CHECK_EQ(c.RequestStop(1).code(), ErrorCode::EDeviceBusy);
    };
    Ready(c);
    KM3_CHECK(checked);
    KM3_CHECK_EQ(bus.sent.size(), 4U);
}

KM3_TEST(controller_known_unsafe_or_missing_preflight_has_zero_total_tx) {
    for (int unsafe = 0; unsafe < 8; ++unsafe) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        if (unsafe != 0) {
            if (unsafe == 1)
                bus.motors[0].brake = 0;
            if (unsafe == 2)
                bus.motors[0].error = 0x80;
            if (unsafe == 3)
                bus.motors[0].state = 0x30;
            if (unsafe == 4)
                bus.motors[0].temperature = 80;
            if (unsafe == 5)
                bus.motors[0].speed = 21;
            if (unsafe == 7)
                bus.motors[0].state = 0x10;
            Ready(c);
            if (unsafe == 6)
                now_us += 1000001;
        }
        bus.sent.clear();
        KM3_CHECK_EQ(c.SubmitJog(1, 3600, 500).code(), ErrorCode::ECommandRejected);
        KM3_CHECK(bus.sent.empty());
    }
}

KM3_TEST(controller_new_preflight_deterioration_has_zero_motion_tx) {
    for (int unsafe = 0; unsafe < 6; ++unsafe) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        Ready(c);
        bus.sent.clear();
        if (unsafe == 0)
            bus.motors[0].brake = 0;
        if (unsafe == 1)
            bus.motors[0].error = 1;
        if (unsafe == 2)
            bus.motors[0].state = 0x30;
        if (unsafe == 3)
            bus.motors[0].temperature = 80;
        if (unsafe == 4)
            bus.motors[0].speed = 21;
        if (unsafe == 5)
            bus.motors[0].temperature = 31;
        KM3_CHECK(!c.SubmitJog(1, 3600, 500));
        KM3_CHECK_EQ(bus.Count(0xA4), 0U);
        KM3_CHECK_EQ(bus.Count(0x81), 0U);
        KM3_CHECK_EQ(bus.sent.size(), 4U);
    }
}

KM3_TEST(controller_jog_sends_new_safety_reads_then_a4_and_blocks_overlapping_nodes) {
    MockCan bus;
    ts::Controller c(bus, {{Config(), Config(2)}}, Clock);
    Ready(c);
    Ready(c, 2);
    bus.sent.clear();
    auto jog = c.SubmitJog(1, 3600, 500);
    KM3_REQUIRE(jog.ok());
    KM3_CHECK(jog.value().sent && jog.value().observation_confirmed);
    KM3_CHECK_EQ(bus.sent.size(), 5U);
    const std::array<int, 5> commands{0x9A, 0x9C, 0x8C, 0x92, 0xA4};
    for (std::size_t i = 0; i < commands.size(); ++i)
        KM3_CHECK_EQ(bus.sent[i].data[0], commands[i]);
    KM3_CHECK_EQ(Target(bus.sent.back()), 13600);
    KM3_CHECK(Snapshot(c).motion_active);
    const auto sent = bus.sent.size();
    KM3_CHECK(!c.SubmitJog(2, 1, 1));
    KM3_CHECK(!c.SubmitJog(1, 1, 1));
    KM3_CHECK_EQ(bus.sent.size(), sent);
    KM3_REQUIRE(c.RequestStop(1).ok());
    KM3_CHECK(Snapshot(c).motion_active);
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
    KM3_REQUIRE(c.SubmitJog(2, 1, 1).ok());
    KM3_CHECK_EQ(Snapshot(c, 2).session_cumulative_raw, 3601U);
}

KM3_TEST(controller_active_node_owns_refresh_until_stop_is_observed) {
    MockCan bus;
    ts::Controller c(bus, {{Config(), Config(3)}}, Clock);
    Ready(c);
    Ready(c, 3);
    KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
    const auto sent = bus.sent.size();
    KM3_CHECK_EQ(c.Refresh(3, ts::RefreshKind::Safety).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(c.Refresh(3, ts::RefreshKind::Full).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bus.sent.size(), sent);
    KM3_CHECK(Snapshot(c).motion_active);
    KM3_REQUIRE(c.RequestStop(1).ok());
    KM3_CHECK(Snapshot(c).motion_active);
    const auto after_stop = bus.sent.size();
    KM3_CHECK_EQ(c.Refresh(3).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bus.sent.size(), after_stop);
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
    Ready(c, 3);
}

KM3_TEST(controller_limits_reject_overflow_speed_soft_bounds_and_session_budget) {
    for (auto delta :
         {std::int64_t(18001), std::int64_t(-18001), std::numeric_limits<std::int64_t>::min(),
          std::numeric_limits<std::int64_t>::max(), std::int64_t(0)}) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        Ready(c);
        bus.sent.clear();
        KM3_CHECK(!c.SubmitJog(1, delta, 500));
        KM3_CHECK(bus.sent.empty());
    }
    for (std::uint32_t speed :
         {0U, 65536U, 72000U, 72001U, std::numeric_limits<std::uint32_t>::max()}) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        Ready(c);
        bus.sent.clear();
        KM3_CHECK(!c.SubmitJog(1, 1, speed));
        KM3_CHECK(bus.sent.empty());
    }
    for (auto angle : std::array<std::int64_t, 4>{2147483647, -2147483648LL, 36028797018963967LL,
                                                  -36028797018963968LL}) {
        MockCan bus;
        bus.motors[0].angle = angle;
        ts::Controller c(bus, {{Config()}}, Clock);
        Ready(c);
        KM3_CHECK(!c.SubmitJog(1, angle > 0 ? 1 : -1, 500));
        KM3_CHECK_EQ(bus.Count(0xA4), 0U);
    }
    MockCan soft_bus;
    auto soft = Config();
    soft.soft_min_raw = 9990;
    soft.soft_max_raw = 10010;
    ts::Controller limited(soft_bus, {{soft}}, Clock);
    Ready(limited);
    KM3_CHECK(!limited.SubmitJog(1, 11, 500));
    KM3_CHECK_EQ(soft_bus.Count(0xA4), 0U);
    MockCan budget_bus;
    budget_bus.complete_immediately = true;
    auto budget = Config();
    budget.cumulative_max_raw = 3600;
    ts::Controller bounded(budget_bus, {{budget}}, Clock);
    Ready(bounded);
    KM3_REQUIRE(bounded.SubmitJog(1, 3600, 500).ok());
    Ready(bounded);
    KM3_CHECK(Snapshot(bounded).motion_active);
    Ready(bounded);
    KM3_CHECK(!Snapshot(bounded).motion_active);
    KM3_CHECK(!bounded.SubmitJog(1, -1, 500));
    KM3_CHECK_EQ(Snapshot(bounded).cumulative_raw, 3600U);
    MockCan shared_bus;
    shared_bus.complete_immediately = true;
    ts::Controller shared(shared_bus, {{Config(), Config(2)}}, Clock);
    Ready(shared);
    Ready(shared, 2);
    for (int i = 0; i < 256; ++i) {
        const auto id = static_cast<std::uint8_t>(i % 2 + 1);
        Ready(shared, id);
        KM3_REQUIRE(shared.SubmitJog(id, 18000, 500).ok());
        Ready(shared, id);
        KM3_CHECK(Snapshot(shared, id).motion_active);
        Ready(shared, id);
        KM3_CHECK(!Snapshot(shared, id).motion_active);
    }
    KM3_CHECK_EQ(Snapshot(shared).session_cumulative_raw, 4608000U);
    const auto count = shared_bus.Count(0xA4);
    KM3_CHECK(!shared.SubmitJog(1, 1, 500));
    KM3_CHECK_EQ(shared_bus.Count(0xA4), count);
}

KM3_TEST(controller_a4_timeout_sends_one_independent_stop_and_keeps_budget_and_unknown_motion) {
    MockCan bus;
    ts::Controller c(bus, {{Config(), Config(2)}}, Clock);
    Ready(c);
    Ready(c, 2);
    bus.drop_command = 0xA4;
    KM3_CHECK_EQ(c.SubmitJog(1, 18000, 500).code(), ErrorCode::ECommandTimeout);
    const auto s = Snapshot(c);
    KM3_CHECK(s.isolated && s.motion_active && s.abort_stop_sent);
    KM3_CHECK_EQ(s.abort_reason, ts::AbortReason::Timeout);
    KM3_CHECK_EQ(s.last_error, ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(s.cumulative_raw, 18000U);
    KM3_CHECK_EQ(s.session_cumulative_raw, 18000U);
    KM3_CHECK_EQ(bus.Count(0xA4), 1U);
    KM3_CHECK_EQ(bus.Count(0x81), 1U);
    KM3_CHECK(!c.SubmitJog(2, 1, 1));
    const auto count = bus.sent.size();
    KM3_CHECK(!c.Refresh(1));
    KM3_CHECK_EQ(bus.sent.size(), count);
    KM3_REQUIRE(c.RequestStop(1).ok());
    KM3_CHECK_EQ(bus.Count(0x81), 2U);
    KM3_CHECK(Snapshot(c).isolated && Snapshot(c).motion_active);
}

KM3_TEST(controller_a4_reply_danger_and_send_failure_stop_without_budget_refund) {
    for (int fault = 0; fault < 4; ++fault) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        Ready(c);
        bus.on_send = [&](const CanFrame& f) {
            if (f.data[0] != 0xA4)
                return;
            if (fault == 0)
                bus.motors[0].temperature = 80;
            if (fault == 1)
                bus.motors[0].temperature = 31;
            if (fault == 2)
                bus.motors[0].speed = 1001;
        };
        if (fault == 3)
            bus.fail_command = 0xA4;
        const auto jog = c.SubmitJog(1, 3600, 500);
        KM3_CHECK_EQ(jog.code(), fault == 3 ? ErrorCode::EDeviceOffline : ErrorCode::EDeviceError);
        const auto s = Snapshot(c);
        KM3_CHECK(s.isolated && s.motion_active && s.abort_stop_sent);
        KM3_CHECK_EQ(s.cumulative_raw, 3600U);
        KM3_CHECK_EQ(bus.Count(0x81), 1U);
        KM3_CHECK_EQ(bus.Count(0xA4), 1U);
    }
}

KM3_TEST(controller_readonly_full_read_timeouts_still_isolate_without_stop_or_retry) {
    for (auto command : std::array<std::uint8_t, 2>{0x90, 0x94}) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        bus.drop_command = command;
        KM3_CHECK_EQ(c.Refresh(1).code(), ErrorCode::ECommandTimeout);
        KM3_CHECK(Snapshot(c).isolated);
        KM3_CHECK_EQ(bus.Count(command), 1U);
        KM3_CHECK_EQ(bus.Count(0x81), 0U);
        const auto sent = bus.sent.size();
        KM3_CHECK(!c.Refresh(1));
        KM3_CHECK_EQ(bus.sent.size(), sent);
    }
}

KM3_TEST(controller_receive_exceptions_after_a4_stop_and_preserve_original_failure) {
    for (int scenario = 0; scenario < 3; ++scenario) {
        MockCan bus;
        ts::Controller c(bus, {{Config(), Config(3)}}, Clock);
        Ready(c);
        Ready(c, 3);
        if (scenario == 1) {
            // A later active-monitor receive exception, after a successful A4 reply.
            KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
            bus.before_receive = [] { throw 42; };
        } else {
            // Throw a primitive to ensure the fault injection itself does not allocate.
            // The A4 was already recorded/sent, whereas mandatory pre-reads still work.
            bus.before_receive = [&] {
                if (bus.sent.back().data[0] == 0xA4)
                    throw 42;
            };
        }
        if (scenario == 2)
            bus.fail_command = 0x81;
        if (scenario == 1) {
            KM3_CHECK_EQ(c.Refresh(1, ts::RefreshKind::Safety).code(), ErrorCode::EDeviceError);
        } else {
            KM3_CHECK_EQ(c.SubmitJog(1, 3600, 500).code(), ErrorCode::EDeviceError);
        }
        const auto s = Snapshot(c);
        KM3_CHECK(s.isolated && s.motion_active);
        KM3_CHECK_EQ(s.last_error, ErrorCode::EDeviceError);
        KM3_CHECK_EQ(s.abort_reason, ts::AbortReason::Transport);
        KM3_CHECK_EQ(s.abort_stop_sent, scenario != 2);
        KM3_CHECK_EQ(s.abort_stop_error, scenario == 2 ? ErrorCode::EDeviceOffline : ErrorCode::Ok);
        KM3_CHECK_EQ(s.cumulative_raw, 3600U);
        KM3_CHECK_EQ(s.session_cumulative_raw, 3600U);
        KM3_CHECK(!s.status1_sample.valid && !s.status2_sample.valid && !s.brake_sample.valid);
        KM3_CHECK_EQ(s.brake, ts::BrakeState::Unknown);
        KM3_CHECK_EQ(bus.Count(0xA4), 1U);
        KM3_CHECK_EQ(bus.Count(0x81), 1U);
        const auto count = bus.sent.size();
        KM3_CHECK(!c.SubmitJog(3, 1, 1));
        KM3_CHECK_EQ(c.Refresh(3).code(), ErrorCode::EDeviceBusy);
        KM3_CHECK(!c.Refresh(1));
        KM3_CHECK_EQ(bus.sent.size(), count);
    }
}

KM3_TEST(controller_readonly_receive_exception_isolates_without_stop_or_motion) {
    MockCan bus;
    ts::Controller c(bus, {{Config()}}, Clock);
    bus.before_receive = [] { throw 42; };
    KM3_CHECK_EQ(c.Refresh(1).code(), ErrorCode::EDeviceError);
    const auto s = Snapshot(c);
    KM3_CHECK(s.isolated && !s.motion_active);
    KM3_CHECK_EQ(s.last_error, ErrorCode::EDeviceError);
    KM3_CHECK_EQ(s.abort_reason, ts::AbortReason::Transport);
    KM3_CHECK_EQ(s.cumulative_raw, 0U);
    KM3_CHECK_EQ(bus.Count(0x81), 0U);
    KM3_CHECK_EQ(bus.Count(0xA4), 0U);
}

KM3_TEST(controller_run_uncertain_send_or_readback_always_attempts_stop_and_isolates) {
    for (int scenario = 0; scenario < 5; ++scenario) {
        MockCan bus;
        bus.motors[0].state = 0x10;
        ts::Controller c(bus, {{Config(), Config(3)}}, Clock);
        Ready(c);
        Ready(c, 3);
        bool run_attempted = false;
        bus.on_send = [&](const CanFrame& f) {
            if (f.data[0] != 0x88)
                return;
            run_attempted = true;
            if (scenario == 0 || scenario == 3)
                bus.drop_command = 0x9A;
            if (scenario == 1)
                bus.motors[0].error = 8;
        };
        if (scenario == 2) {
            bus.before_receive = [&] {
                if (run_attempted)
                    throw 42;
            };
        }
        if (scenario == 3)
            bus.fail_command = 0x81;
        if (scenario == 4)
            bus.fail_command = 0x88;
        const auto run = c.Run(1);
        const auto error = scenario == 0 || scenario == 3 ? ErrorCode::ECommandTimeout
                           : scenario == 4                ? ErrorCode::EDeviceOffline
                                                          : ErrorCode::EDeviceError;
        KM3_CHECK_EQ(run.code(), error);
        const auto s = Snapshot(c);
        KM3_CHECK(s.isolated && s.motion_active);
        KM3_CHECK_EQ(s.last_error, error);
        KM3_CHECK_EQ(s.abort_stop_sent, scenario != 3);
        KM3_CHECK_EQ(s.abort_stop_error, scenario == 3 ? ErrorCode::EDeviceOffline : ErrorCode::Ok);
        KM3_CHECK_EQ(s.cumulative_raw, 0U);
        KM3_CHECK_EQ(bus.Count(0x88), 1U);
        KM3_CHECK_EQ(bus.Count(0x81), 1U);
        const auto sent = bus.sent.size();
        KM3_CHECK(!c.SubmitJog(3, 1, 1));
        KM3_CHECK_EQ(c.Refresh(3).code(), ErrorCode::EDeviceBusy);
        KM3_CHECK_EQ(bus.sent.size(), sent);
    }
}

KM3_TEST(controller_active_refresh_danger_or_timeout_immediately_stops_and_preserves_failure) {
    for (int fault = 0; fault < 7; ++fault) {
        MockCan bus;
        ts::Controller c(bus, {{Config()}}, Clock);
        Ready(c);
        KM3_REQUIRE(c.SubmitJog(1, 18000, 500).ok());
        if (fault == 0)
            bus.motors[0].error = 8;
        if (fault == 1)
            bus.motors[0].temperature = 80;
        if (fault == 2)
            bus.motors[0].temperature = 31;
        if (fault == 3)
            bus.motors[0].speed = 1001;
        if (fault == 4)
            bus.motors[0].brake = 0;
        if (fault == 5)
            bus.drop_command = 0x9A;
        if (fault == 6) {
            bus.drop_command = 0x9A;
            bus.fail_command = 0x81;
        }
        KM3_CHECK(!c.Refresh(1, ts::RefreshKind::Safety));
        const auto s = Snapshot(c);
        KM3_CHECK(s.isolated && s.motion_active);
        KM3_CHECK_EQ(bus.Count(0x81), 1U);
        KM3_CHECK_EQ(s.abort_stop_sent, fault != 6);
        if (fault == 6) {
            KM3_CHECK_EQ(s.last_error, ErrorCode::ECommandTimeout);
            KM3_CHECK_EQ(s.abort_stop_error, ErrorCode::EDeviceOffline);
        }
    }
}

KM3_TEST(controller_brake_toggle_uses_its_own_read_to_choose_both_wire_targets) {
    for (std::uint8_t observed : {std::uint8_t(0), std::uint8_t(1)}) {
        MockCan bus;
        bus.motors[0].brake = 1 - observed;
        ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        Ready(c);
        // The fresh cache now disagrees with the next independent brake read.
        bus.motors[0].brake = observed;
        bus.sent.clear();
        const auto result = c.ToggleBrake(1);
        KM3_REQUIRE(result.ok());
        KM3_CHECK(result.value().sent && result.value().observation_confirmed);
        KM3_CHECK_EQ(result.value().confirmed_brake,
                     observed == 0 ? ts::BrakeState::Released : ts::BrakeState::Applied);
        KM3_CHECK_EQ(Snapshot(c).brake, result.value().confirmed_brake);
        const std::array<std::array<std::uint8_t, 8>, 6> expected = {{
            {{0x9A}}, {{0x9C}}, {{0x8C, 0x10}}, {{0x92}},
            {{0x8C, std::uint8_t(1 - observed)}}, {{0x8C, 0x10}},
        }};
        KM3_REQUIRE(bus.sent.size() == expected.size());
        for (std::size_t j = 0; j < expected.size(); ++j) {
            KM3_CHECK_EQ(bus.sent[j].id, 0x141U);
            KM3_CHECK_EQ(bus.sent[j].dlc, 8);
            KM3_CHECK(std::equal(expected[j].begin(), expected[j].end(), bus.sent[j].data.begin()));
        }
    }
}

KM3_TEST(controller_brake_toggle_rejects_unknown_or_unusable_new_brake_observations) {
    for (bool bad_state : {false, true}) {
        MockCan bus;
        ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        Ready(c);
        bus.sent.clear();
        bus.on_send = [&](const CanFrame& f) {
            if (f.data[0] != 0x8C || f.data[1] != 0x10)
                return;
            if (bad_state) {
                bus.motors[0].brake = 0x10;
            } else {
                // Fault injection: only the accepted brake timestamp is unusable.
                // The reply itself arrives within the transaction deadline.
                clock_override_countdown = 3;
                clock_override_value = 0;
            }
        };
        KM3_CHECK(!c.ToggleBrake(1));
        KM3_CHECK_EQ(Snapshot(c).brake, ts::BrakeState::Unknown);
        KM3_CHECK_EQ(bus.sent.size(), bad_state ? 3U : 4U);
        KM3_CHECK_EQ(bus.Count(0x8C), 1U);
    }
}

KM3_TEST(controller_brake_toggle_preserves_interlocks_and_does_not_retry_ambiguous_write) {
    for (bool motion_active : {false, true}) {
        MockCan bus;
        ts::Controller c(bus, {{motion_active ? BrakeConfig() : Config()},
                               ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        Ready(c);
        if (motion_active)
            KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
        bus.sent.clear();
        KM3_CHECK(!c.ToggleBrake(1));
        KM3_CHECK(bus.sent.empty());
    }

    MockCan bus;
    ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    bus.sent.clear();
    bool wrote = false;
    bus.on_send = [&](const CanFrame& f) {
        if (f.data[0] != 0x8C)
            return;
        if (f.data[1] != 0x10)
            wrote = true;
        else if (wrote)
            bus.motors[0].brake = 1;  // ACK matches Applied; independent read is Released.
    };
    KM3_CHECK(!c.ToggleBrake(1));
    const auto state = Snapshot(c);
    KM3_CHECK(state.isolated && state.brake_tainted && !state.brake_sample.valid);
    KM3_CHECK_EQ(state.brake, ts::BrakeState::Unknown);
    KM3_REQUIRE(bus.sent.size() == 6);
    KM3_CHECK_EQ(bus.sent[4].data[0], 0x8C);
    KM3_CHECK_EQ(bus.sent[4].data[1], 0);
    KM3_CHECK_EQ(bus.sent[5].data[0], 0x8C);
    KM3_CHECK_EQ(bus.sent[5].data[1], 0x10);
    KM3_CHECK(!c.ToggleBrake(1));
    KM3_CHECK_EQ(bus.sent.size(), 6U);
}

KM3_TEST(controller_brake_release_requires_write_ack_then_independent_matching_read) {
    MockCan bus;
    bus.motors[0].brake = 0;
    ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    bus.sent.clear();
    bool saw_independent_read = false;
    bus.on_send = [&](const CanFrame& f) {
        if (f.data[0] == 0x8C && f.data[1] == 0x10 && bus.Count(0x8C) > 2) {
            const auto before_read = Snapshot(c);
            KM3_CHECK(before_read.brake_tainted && !before_read.brake_sample.valid);
            KM3_CHECK_EQ(before_read.brake, ts::BrakeState::Unknown);
            saw_independent_read = true;
        }
    };
    auto released = c.SetBrake(1, ts::BrakeState::Released);
    KM3_REQUIRE(released.ok());
    KM3_CHECK(released.value().observation_confirmed && saw_independent_read);
    KM3_CHECK_EQ(bus.sent.size(), 6U);
    KM3_CHECK_EQ(bus.sent[4].data[0], 0x8C);
    KM3_CHECK_EQ(bus.sent[4].data[1], 1);
    KM3_CHECK_EQ(bus.sent[5].data[0], 0x8C);
    KM3_CHECK_EQ(bus.sent[5].data[1], 0x10);
    KM3_CHECK(!Snapshot(c).brake_tainted && Snapshot(c).brake_sample.valid);
    KM3_CHECK_EQ(Snapshot(c).brake, ts::BrakeState::Released);
    bus.on_send = {};
    KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
    KM3_REQUIRE(c.RequestStop(1).ok());
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
    KM3_REQUIRE(c.SetBrake(1, ts::BrakeState::Applied).ok());
    KM3_CHECK_EQ(Snapshot(c).brake, ts::BrakeState::Applied);
    KM3_CHECK(!Snapshot(c).brake_tainted && Snapshot(c).brake_sample.valid);
    const auto count = bus.sent.size();
    KM3_CHECK(!c.SubmitJog(1, 1, 1));
    KM3_CHECK_EQ(bus.sent.size(), count);
}

KM3_TEST(controller_run_uses_independent_status_read_and_never_forbidden_commands) {
    MockCan run_bus;
    run_bus.motors[0].state = 0x10;
    ts::Controller run(run_bus, {{Config()}}, Clock);
    Ready(run);
    run_bus.sent.clear();
    auto opened = run.Run(1);
    KM3_REQUIRE(opened.ok());
    KM3_CHECK(opened.value().observation_confirmed);
    KM3_CHECK_EQ(run_bus.Count(0x88), 1U);
    KM3_CHECK_EQ(run_bus.Count(0x9A), 2U);
    KM3_CHECK_EQ(Snapshot(run).status1.motor_state, 0);
    for (const auto& f : run_bus.sent)
        for (auto cmd : {0x19, 0x91, 0x31, 0x32, 0x34, 0x38, 0x95, 0x80, 0x9B})
            KM3_CHECK(f.data[0] != cmd);
}

KM3_TEST(controller_profiles_are_per_node_and_never_union_known_states) {
    for (bool alternate : {false, true}) {
        for (std::uint8_t raw : {0x00, 0x10, 0x20, 0x30, 0x40}) {
            MockCan bus;
            bus.motors[0].state = raw;
            auto config = Config();
            if (alternate) {
                config.motor_state_profile = ts::MotorStateProfile::Firmware20Disabled30Enabled;
                config.state_profile_evidence = "mock profile fixture; no hardware version claim";
            }
            ts::Controller c(bus, {{config}}, Clock);
            Ready(c);
            auto state = Snapshot(c);
            const bool known = alternate ? raw == 0x20 || raw == 0x30 : raw == 0 || raw == 0x10;
            const bool enabled = alternate ? raw == 0x30 : raw == 0;
            KM3_CHECK_EQ(state.motor_state_known, known);
            KM3_CHECK_EQ(state.motor_enabled, enabled);
            KM3_CHECK_EQ(state.status1.motor_state, raw);
            KM3_CHECK_EQ(state.status1_sample.raw.data[6], raw);
            const auto sent = bus.sent.size();
            KM3_CHECK_EQ(c.SubmitJog(1, 1, 100).ok(), enabled);
            KM3_CHECK_EQ(bus.Count(0x88), 0U);  // No automatic run, including disabled 20.
            KM3_CHECK_EQ(bus.Count(0xA4), enabled ? 1U : 0U);
            if (!enabled)
                KM3_CHECK_EQ(bus.sent.size(), sent);
        }
    }
    MockCan bus;
    bus.motors[0].state = 0x30;
    auto alternate = Config();
    alternate.motor_state_profile = ts::MotorStateProfile::Firmware20Disabled30Enabled;
    alternate.state_profile_evidence = "mock alternate node only";
    ts::Controller pair(bus, {{alternate, Config(3)}}, Clock);
    Ready(pair);
    Ready(pair, 3);
    KM3_CHECK(Snapshot(pair).motor_enabled && Snapshot(pair, 3).motor_enabled);
    now_us += 1001000;
    KM3_CHECK(!Snapshot(pair).motor_state_known && !Snapshot(pair).motor_enabled);
}

KM3_TEST(controller_profile_evidence_and_identical_read_transport_proof_are_strict) {
    MockCan bus;
    for (int bad = 0; bad < 8; ++bad) {
        auto node = Config();
        ts::ControllerConfig config{{node}};
        if (bad == 0)
            config.nodes[0].motor_state_profile = static_cast<ts::MotorStateProfile>(255);
        if (bad == 1) {
            config.nodes[0].motor_state_profile =
                ts::MotorStateProfile::Firmware20Disabled30Enabled;
            config.nodes[0].state_profile_evidence = " \t\n";
        }
        if (bad == 2)
            config.rx_origin_policy = static_cast<ts::RxOriginPolicy>(255);
        if (bad == 3 || bad == 4 || bad == 5 || bad == 7)
            config.nodes[0].allow_identical_read_responses = true;
        if (bad == 4 || bad == 6 || bad == 7)
            config.nodes[0].rx_origin_evidence = "mock-only no-TX-reception contract";
        if (bad == 5 || bad == 6 || bad == 7)
            config.rx_origin_policy = ts::RxOriginPolicy::NoLocalTxReception;
        if (bad == 7)
            config.nodes[0].response_policy = ts::ResponsePolicy::RejectRequestId;
        ts::Controller c(bus, config, Clock);
        KM3_CHECK_EQ(c.Validate().code(), ErrorCode::EInvalidConfig);
        KM3_CHECK(!c.Refresh(1));
        KM3_CHECK(bus.sent.empty());
    }
}

KM3_TEST(controller_explicit_run_and_active_monitor_use_selected_profile) {
    auto config = Config();
    config.motor_state_profile = ts::MotorStateProfile::Firmware20Disabled30Enabled;
    config.state_profile_evidence = "mock only";
    for (int outcome = 0; outcome < 3; ++outcome) {
        MockCan bus;
        bus.motors[0].state = 0x20;
        ts::Controller c(bus, {{config}}, Clock);
        Ready(c);
        bus.motors[0].run_state = outcome == 1 ? 0x00 : outcome == 2 ? 0x20 : 0x30;
        KM3_CHECK_EQ(c.Run(1).ok(), outcome == 0);
        KM3_CHECK_EQ(bus.Count(0x88), 1U);
        if (outcome != 0) {
            KM3_CHECK(Snapshot(c).isolated);
            KM3_CHECK_EQ(bus.Count(0x81), 1U);
            continue;
        }
        KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
        bus.motors[0].state = 0;  // PDF enabled must be unknown in this profile.
        KM3_CHECK(!c.Refresh(1, ts::RefreshKind::Safety));
        KM3_CHECK_EQ(Snapshot(c).abort_reason, ts::AbortReason::UnknownState);
        KM3_CHECK_EQ(bus.Count(0x81), 1U);
    }
}

KM3_TEST(controller_zero_encoder_requires_explicit_transport_proven_read_opt_in) {
    for (bool allow : {false, true}) {
        MockCan bus;
        auto node = Config();
        node.allow_identical_read_responses = allow;
        node.rx_origin_evidence = allow ? "mock-only Receive never returns local TX" : "";
        ts::Controller c(bus, {{node}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        bus.drop_command = 0x90;
        bus.on_send = [&](const CanFrame& request) {
            if (request.data[0] == 0x90)
                bus.queued.push_back(request);  // Independent mock's valid zero reply.
        };
        const auto result = c.Refresh(1);
        KM3_CHECK_EQ(result.ok(), allow);
        if (allow) {
            const auto s = Snapshot(c);
            KM3_CHECK(s.encoder_sample.valid);
            KM3_CHECK_EQ(s.encoder.position, 0);
            KM3_CHECK_EQ(s.encoder_sample.raw.data[0], 0x90);
        } else {
            KM3_CHECK_EQ(result.code(), ErrorCode::ECommandTimeout);
            KM3_CHECK(Snapshot(c).isolated);
            const auto sent = bus.sent.size();
            bus.drop_command = -1;
            CanFrame late{};
            late.id = 0x141;
            late.dlc = 8;
            late.data[0] = 0x90;
            bus.queued.push_back(late);
            KM3_CHECK(!c.Refresh(1));
            KM3_CHECK_EQ(bus.sent.size(), sent);
        }
        KM3_CHECK_EQ(bus.Count(0x81), 0U);
        KM3_CHECK_EQ(bus.Count(0x88), 0U);
    }
}

KM3_TEST(controller_identical_opt_in_never_bypasses_id_layout_range_or_control_checks) {
    for (int bad = 0; bad < 8; ++bad) {
        MockCan bus;
        auto node = Config();
        node.allow_identical_read_responses = true;
        node.rx_origin_evidence = "mock-only transport proof";
        ts::Controller c(bus, {{node}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        // Safety passes. The selected malformed full-read or identical A4 cannot.
        if (bad == 7)
            Ready(c);
        const auto command = bad == 6 ? 0x94 : bad == 7 ? 0xA4 : 0x90;
        bus.drop_command = command;
        bus.on_send = [&](const CanFrame& request) {
            if (request.data[0] != command)
                return;
            auto frame = request;
            if (bad == 0)
                frame.id++;
            if (bad == 1)
                frame.data[0] = 0x30;
            if (bad == 2)
                frame.dlc = 7;
            if (bad == 3)
                frame.fd = true;
            if (bad == 4)
                frame.data[1] = 1;
            if (bad == 5)
                frame.extended = true;
            if (bad == 6)
                Put(frame, 4, 1296000, 4);
            bus.queued.push_back(frame);
        };
        const auto error = bad == 7 ? c.SubmitJog(1, 1, 100).code() : c.Refresh(1).code();
        KM3_CHECK_EQ(error, ErrorCode::ECommandTimeout);
        KM3_CHECK(Snapshot(c).isolated);
        KM3_CHECK_EQ(bus.Count(0x81), bad == 7 ? 1U : 0U);
    }
    MockCan bus;
    auto node = Config();
    node.allow_identical_read_responses = true;
    node.rx_origin_evidence = "mock-only transport proof";
    ts::Controller c(bus, {{node}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    const auto sent = bus.sent.size();
    KM3_CHECK(!c.SetBrake(1, ts::BrakeState::Released));
    KM3_CHECK_EQ(bus.sent.size(), sent);
    KM3_CHECK(!Snapshot(c).isolated && Snapshot(c).brake_sample.valid);
    KM3_CHECK_EQ(Snapshot(c).brake, ts::BrakeState::Released);
}

KM3_TEST(controller_brake_ack_contract_requires_separate_evidence_and_transport) {
    for (int bad = 0; bad < 5; ++bad) {
        MockCan bus;
        auto node = BrakeConfig();
        auto origin = ts::RxOriginPolicy::NoLocalTxReception;
        if (bad == 0)
            node.brake_ack_evidence = " ";
        if (bad == 1)
            node.brake_ack_contract_verified = false;
        if (bad == 2)
            origin = ts::RxOriginPolicy::Unknown;
        if (bad == 3)
            node.response_policy = ts::ResponsePolicy::RejectRequestId;
        if (bad == 4)
            node.response_evidence = " ";
        ts::Controller c(bus, {{node}, origin}, Clock);
        KM3_CHECK_EQ(c.Validate().code(), ErrorCode::EInvalidConfig);
        KM3_CHECK(!c.SetBrake(1, ts::BrakeState::Released));
        KM3_CHECK(!c.SubmitJog(1, 1, 1));
        KM3_CHECK(bus.sent.empty());
    }
    for (std::uint8_t initial_brake : {std::uint8_t(0), std::uint8_t(1)}) {
        MockCan bus;
        bus.motors[0].brake = initial_brake;
        ts::Controller no_source(bus, {{Config()}}, Clock);
        Ready(no_source);
        const auto sent = bus.sent.size();
        const auto before = Snapshot(no_source);
        KM3_CHECK(!no_source.SetBrake(1, ts::BrakeState::Released));
        KM3_CHECK_EQ(bus.sent.size(), sent);
        KM3_CHECK(!Snapshot(no_source).isolated);
        KM3_CHECK_EQ(Snapshot(no_source).brake, before.brake);
        KM3_CHECK(Snapshot(no_source).brake_sample.valid);
        // A pure pre-write capability rejection neither manufactures a released
        // state nor invalidates independent prior readback. Applied stays blocked.
        if (initial_brake == 0) {
            KM3_CHECK(!no_source.SubmitJog(1, 1, 100));
            KM3_CHECK_EQ(bus.sent.size(), sent);
        } else {
            KM3_CHECK(no_source.SubmitJog(1, 1, 100).ok());
        }
    }
}

KM3_TEST(controller_brake_uncertainty_isolates_and_cannot_authorize_motion_or_retry) {
    // Lost ACK, late ACK, lost read, mismatching read, failed write Send,
    // mismatching ACK, unknown read, failed read Send, and preflight fault.
    for (int bad = 0; bad < 9; ++bad) {
        MockCan bus;
        bus.motors[0].brake = 0;
        ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        Ready(c);
        const auto first = bus.sent.size();
        bool write_seen = false;
        bus.on_send = [&](const CanFrame& request) {
            if (request.data[0] == 0x9A && bad == 8)
                bus.motors[0].error = 8;
            if (request.data[0] != 0x8C)
                return;
            if (request.data[1] == 1) {
                write_seen = true;
                if (bad == 0 || bad == 5)
                    bus.drop_command = 0x8C;
                if (bad == 1)
                    now_us += 200001;  // ACK arrives after absolute deadline.
                if (bad == 4)
                    bus.fail_command = 0x8C;
                if (bad == 5) {
                    auto wrong = request;
                    wrong.data[1] = 0;
                    bus.queued.push_back(wrong);
                }
            } else if (request.data[1] == 0x10 && write_seen) {
                if (bad == 2 || bad == 6)
                    bus.drop_command = 0x8C;
                if (bad == 3)
                    bus.motors[0].brake = 0;
                if (bad == 7)
                    bus.fail_command = 0x8C;
                if (bad == 6) {
                    auto unknown = request;  // 0x10 is not an observed brake state.
                    bus.queued.push_back(unknown);
                }
            }
        };
        KM3_CHECK(!c.SetBrake(1, ts::BrakeState::Released));
        const auto state = Snapshot(c);
        if (bad != 8) {
            KM3_CHECK(state.isolated && state.brake_tainted && !state.brake_sample.valid);
            KM3_CHECK_EQ(state.brake, ts::BrakeState::Unknown);
        } else {
            KM3_CHECK(!write_seen);
        }
        const auto after = bus.sent.size();
        KM3_CHECK(!c.SubmitJog(1, 1, 100));
        KM3_CHECK(!c.SetBrake(1, ts::BrakeState::Released));
        KM3_CHECK_EQ(bus.sent.size(), after);
        KM3_CHECK_EQ(bus.Count(0xA4), 0U);
        KM3_CHECK_EQ(bus.Count(0x81), 0U);
        std::size_t writes = 0;
        for (auto i = first; i < bus.sent.size(); ++i)
            if (bus.sent[i].data[0] == 0x8C && bus.sent[i].data[1] != 0x10)
                ++writes;
        KM3_CHECK_EQ(writes, bad == 8 ? 0U : 1U);
        // A late valid frame after isolation cannot be reused by a future read.
        CanFrame late{};
        late.id = 0x141;
        late.dlc = 8;
        late.data[0] = 0x8C;
        late.data[1] = 1;
        bus.queued.push_back(late);
        if (bad != 8)
            KM3_CHECK(!c.Refresh(1));
        KM3_CHECK_EQ(bus.sent.size(), after);
    }
}

KM3_TEST(controller_arrival_tolerance_requires_two_fresh_stable_post_command_cycles) {
    for (auto tolerance : {0U, 100U, 3600U}) {
        MockCan bus;
        auto node = Config();
        node.arrival_tolerance_raw = tolerance;
        ts::Controller c(bus, {{node, Config(3)}}, Clock);
        Ready(c);
        Ready(c, 3);
        KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
        const auto target = Snapshot(c).motion_target_raw;
        KM3_CHECK(Snapshot(c).motion_active);  // A4 zero-speed ACK is insufficient.
        bus.motors[0].angle = target + tolerance + 1;
        Ready(c);
        Ready(c);
        KM3_CHECK(Snapshot(c).motion_active);  // Outside tolerance even if stopped.
        bus.motors[0].angle = target + tolerance;
        bus.motors[0].speed = 21;
        Ready(c);
        Ready(c);
        KM3_CHECK(Snapshot(c).motion_active);  // Position alone is insufficient.
        bus.motors[0].speed = 0;
        Ready(c);
        KM3_CHECK(Snapshot(c).motion_active);
        if (tolerance) {
            bus.motors[0].angle = target - 1;
            Ready(c);
            KM3_CHECK(Snapshot(c).motion_active);  // Adjacent drift tolerance + 1.
        }
        Ready(c);
        KM3_CHECK(!Snapshot(c).motion_active);
        Ready(c, 3);
        KM3_REQUIRE(c.SubmitJog(3, 1, 100).ok());
    }
}

KM3_TEST(controller_expired_stable_candidate_cannot_confirm_with_only_one_fresh_cycle) {
    MockCan bus;
    bus.complete_immediately = true;
    ts::Controller c(bus, {{Config()}}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    now_us += 1000001;
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
}

KM3_TEST(controller_stop_requires_two_cycles_with_speed_and_position_tolerances) {
    MockCan bus;
    ts::Controller c(bus, {{Config()}}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitJog(1, 3600, 500).ok());
    KM3_REQUIRE(c.RequestStop(1).ok());
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    bus.motors[0].angle += 101;
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    bus.motors[0].speed = 21;
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    bus.motors[0].speed = 0;
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
    KM3_REQUIRE(c.SubmitJog(1, -1, 100).ok());
}

KM3_TEST(controller_practical_transient_and_instant_boundary_cover_ack_and_status2) {
    for (bool ack : {false, true}) {
        for (int speed : {3938, 7200, 7201, -7201}) {
            MockCan bus;
            ts::Controller c(bus, {{Config()}}, Clock);
            Ready(c);
            bus.on_send = [&](const CanFrame& frame) {
                if (ack && frame.data[0] == 0xA4)
                    bus.motors[0].speed = speed;
            };
            const auto jog = c.SubmitJog(1, 3600, 3600);
            bool ok = jog.ok();
            if (!ack) {
                KM3_REQUIRE(ok);
                bus.motors[0].speed = speed;
                ok = c.Refresh(1, ts::RefreshKind::Safety).ok();
            }
            KM3_CHECK_EQ(ok, std::abs(speed) <= 7200);
            KM3_CHECK_EQ(bus.Count(0x81), std::abs(speed) > 7200 ? 1U : 0U);
            KM3_CHECK_EQ(Snapshot(c).abort_reason, std::abs(speed) > 7200
                                                       ? ts::AbortReason::Overspeed
                                                       : ts::AbortReason::None);
        }
    }
}

KM3_TEST(controller_sustained_overspeed_exact_duration_and_recovery_boundary) {
    for (bool ack : {false, true}) {
        for (int high : {4320, 4321}) {
            MockCan bus;
            ts::Controller c(bus, {{Config()}}, Clock);
            Ready(c);
            bus.on_send = [&](const CanFrame& frame) {
                if (ack && frame.data[0] == 0xA4)
                    bus.motors[0].speed = high;
            };
            KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());
            bus.motors[0].speed = high;
            if (!ack)
                Ready(c);
            const auto start = Snapshot(c).status2_sample.received_mono_us;
            auto sample_at = [&](std::uint64_t time) {
                bus.on_send = [=](const CanFrame& frame) {
                    if (frame.data[0] == 0x9C)
                        now_us = time - 100;
                };
                return c.Refresh(1, ts::RefreshKind::Safety);
            };
            KM3_CHECK(sample_at(start + 199000).ok());
            KM3_CHECK_EQ(bus.Count(0x81), 0U);
            KM3_CHECK_EQ(sample_at(start + 200000).ok(), high == 4320);
            KM3_CHECK_EQ(bus.Count(0x81), high == 4321 ? 1U : 0U);
        }
    }
}

KM3_TEST(controller_sustained_timer_is_new_sample_only_and_recovery_resets_it) {
    MockCan bus;
    ts::Controller c(bus, {{Config()}}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());
    bus.motors[0].speed = 4321;
    Ready(c);
    now_us += 250000;
    for (int i = 0; i < 20; ++i) {
        const auto cached = Snapshot(c);
        KM3_CHECK(!cached.isolated && cached.abort_reason == ts::AbortReason::None);
    }
    bus.motors[0].speed = 4320;  // Equality clears the prior sustained interval.
    bus.on_send = [&](const CanFrame& frame) {
        if (frame.data[0] == 0x9A)
            KM3_CHECK_EQ(bus.Count(0x81), 0U);
    };
    Ready(c);  // Fresh 9A with cached high 9C cannot advance the timer.
    bus.motors[0].speed = 4321;
    Ready(c);
    now_us += 150000;
    Ready(c);
    KM3_CHECK_EQ(bus.Count(0x81), 0U);
    now_us += 50000;
    KM3_CHECK(!c.Refresh(1, ts::RefreshKind::Safety));
    KM3_CHECK_EQ(bus.Count(0x81), 1U);
}

KM3_TEST(controller_stop_stale_gap_and_new_jog_reset_sustained_observation) {
    MockCan bus;
    ts::Controller c(bus, {{Config()}}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());
    bus.motors[0].speed = 4321;
    Ready(c);
    KM3_REQUIRE(c.RequestStop(1).ok());
    now_us += 250000;
    bus.motors[0].speed = 4321;
    Ready(c);  // Stop discarded the old interval even though motion is unconfirmed.
    KM3_CHECK_EQ(bus.Count(0x81), 1U);
    now_us += 1000001;
    Ready(c);  // A stale gap starts a new continuous-observation interval.
    KM3_CHECK_EQ(bus.Count(0x81), 1U);
    bus.motors[0].speed = 20;
    Ready(c);
    bus.motors[0].angle += 100;
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
    now_us += 250000;
    KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());
    bus.motors[0].speed = 4321;
    Ready(c);
    KM3_CHECK_EQ(bus.Count(0x81), 1U);
}

KM3_TEST(controller_stationary_and_adjacent_position_boundaries_and_strict_zero) {
    for (unsigned stationary : {0U, 20U}) {
        for (unsigned tolerance : {0U, 100U}) {
            MockCan bus;
            auto node = Config();
            node.stationary_speed_dps = stationary;
            node.arrival_tolerance_raw = tolerance;
            ts::Controller c(bus, {{node}}, Clock);
            bus.motors[0].speed = -int(stationary);
            Ready(c);
            KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());  // Preflight inclusive.
            const auto target = Snapshot(c).motion_target_raw;
            bus.motors[0].angle = target + tolerance;
            bus.motors[0].speed = stationary + 1;
            Ready(c);
            Ready(c);
            KM3_CHECK(Snapshot(c).motion_active);
            bus.motors[0].speed = -int(stationary);
            Ready(c);
            bus.motors[0].angle = target;
            Ready(c);  // Both target errors and adjacent drift exactly at limit.
            KM3_CHECK(!Snapshot(c).motion_active);
            bus.motors[0].speed = stationary + 1;
            Ready(c);
            const auto before = bus.sent.size();
            KM3_CHECK(!c.SubmitJog(1, 1, 100));
            KM3_CHECK_EQ(bus.sent.size(), before);
        }
    }
}

KM3_TEST(controller_prior_speed_sample_must_remain_fresh_at_second_cycle_end) {
    MockCan bus;
    auto node = Config();
    node.max_preflight_age = std::chrono::milliseconds(1);
    bus.complete_immediately = true;
    ts::Controller c(bus, {{node}}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());
    Ready(c);
    const auto first = Snapshot(c);
    bool delayed = false;
    bus.on_send = [&](const CanFrame& frame) {
        if (!delayed && frame.data[0] == 0x9A) {
            now_us += 600;  // First 9C expires; first 92 and new cycle stay fresh.
            delayed = true;
        }
    };
    Ready(c);
    const auto second = Snapshot(c);
    KM3_CHECK(now_us - first.status2_sample.received_mono_us > 1000);
    KM3_CHECK(now_us - first.multi_angle_sample.received_mono_us <= 1000);
    KM3_CHECK(second.status2_sample.valid && second.multi_angle_sample.valid);
    KM3_CHECK(second.motion_active);
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
}

KM3_TEST(controller_invalid_speed_sample_clock_clears_sustain_but_keeps_instant_protection) {
    for (bool zero : {false, true}) {
        for (bool instant : {false, true}) {
            now_us = 1000000;
            MockCan bus;
            auto node = Config();
            node.max_preflight_age = std::chrono::milliseconds(60000);
            ts::Controller c(bus, {{node}}, Clock);
            Ready(c);
            KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());
            bus.motors[0].speed = 4321;
            Ready(c);
            const auto previous_us = Snapshot(c).status2_sample.received_mono_us;
            bus.before_receive = [&] {
                if (bus.sent.back().data[0] == 0x9C) {
                    // Transact checks its receive time first; only Accept's
                    // subsequent clock call receives the injected anomaly.
                    clock_override_countdown = 2;
                    clock_override_value = zero ? 0 : previous_us - 1000;
                }
            };
            bus.motors[0].speed = instant ? 7201 : 4321;
            const auto anomaly = c.Refresh(1, ts::RefreshKind::Safety);
            KM3_CHECK_EQ(anomaly.ok(), !instant);
            KM3_CHECK_EQ(bus.Count(0x81), instant ? 1U : 0U);
            bus.before_receive = {};
            if (instant) {
                KM3_CHECK_EQ(Snapshot(c).abort_reason, ts::AbortReason::Overspeed);
                continue;
            }
            now_us += 250000;
            Ready(c);  // First normal sample starts anew; bad time cannot count.
            KM3_CHECK_EQ(bus.Count(0x81), 0U);
            now_us += 199000;
            Ready(c);
            KM3_CHECK_EQ(bus.Count(0x81), 0U);
            now_us += 1000;
            KM3_CHECK(!c.Refresh(1, ts::RefreshKind::Safety));
            KM3_CHECK_EQ(bus.Count(0x81), 1U);
        }
    }
}

KM3_TEST(controller_stop_discards_pre_stop_arrival_candidate) {
    MockCan bus;
    bus.complete_immediately = true;
    ts::Controller c(bus, {{Config()}}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitJog(1, 3600, 3600).ok());
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    KM3_REQUIRE(c.RequestStop(1).ok());
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);  // First post-STOP cycle cannot settle.
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
}

KM3_TEST(controller_output_units_golden_payloads_preserve_ratio_direction_and_fractions) {
    struct Example {
        double ratio, angle, speed;
        ts::Direction direction;
        std::int64_t target;
        std::array<std::uint8_t, 8> payload;
    };
    // Independently calculated: 0.25*36*100=900, 2.5*36=90,
    // 10000+900=10900=0x2A94; 0.4*7.5*100*(-1)=-300,
    // 4*7.5=30, 10000-300=9700=0x25E4. No codec-generated expectations.
    for (const auto& e : {Example{36,
                                  0.25,
                                  2.5,
                                  ts::Direction::Positive,
                                  10900,
                                  {{0xA4, 0, 0x5A, 0, 0x94, 0x2A, 0, 0}}},
                          Example{7.5,
                                  0.4,
                                  4,
                                  ts::Direction::Negative,
                                  9700,
                                  {{0xA4, 0, 0x1E, 0, 0xE4, 0x25, 0, 0}}}}) {
        MockCan bus;
        auto node = Config();
        node.reduction_ratio = e.ratio;
        node.direction = e.direction;
        ts::Controller c(bus, {{node}}, Clock);
        Ready(c);
        const auto before = bus.sent.size();
        KM3_REQUIRE(c.ValidateOutputMotion(1, false, e.angle, e.speed).ok());
        KM3_CHECK_EQ(bus.sent.size(), before);
        const auto result = c.SubmitOutputMotion(1, false, e.angle, e.speed);
        KM3_REQUIRE(result.ok());
        KM3_CHECK_EQ(result.value().target_raw, e.target);
        KM3_CHECK(
            bus.sent.back().data ==
            (std::array<std::uint8_t, 64>{e.payload[0], e.payload[1], e.payload[2], e.payload[3],
                                          e.payload[4], e.payload[5], e.payload[6], e.payload[7]}));
        KM3_CHECK_EQ(Snapshot(c).motion_target_output_degrees,
                     double(e.target) * 0.01 / e.ratio * static_cast<int>(e.direction));
        KM3_CHECK(!Snapshot(c).ratio_field_verified);
        KM3_CHECK(!Snapshot(c).direction_field_verified);
    }
}

KM3_TEST(controller_output_validation_is_zero_frame_and_rejects_inexact_or_invalid_units) {
    MockCan bus;
    auto node = Config();
    node.soft_min_raw = -20000;
    node.soft_max_raw = 20000;
    ts::Controller c(bus, {{node}}, Clock);
    // Input editing needs neither observations nor an enabled/released motor.
    KM3_CHECK(c.ValidateOutputMotion(1, false, 0, 1).ok());
    KM3_CHECK(c.ValidateOutputMotion(1, false, 5, 65535.0 / 36).ok());
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    for (const auto angle : {nan, inf, -inf, 5.0001, 0.001, 1e-20, 1e300})
        KM3_CHECK(!c.ValidateOutputMotion(1, false, angle, 1));
    for (const auto speed : {nan, inf, -inf, 0.0, -1.0, 0.001, 65536.0 / 36, 1e300})
        KM3_CHECK(!c.ValidateOutputMotion(1, false, 1, speed));
    KM3_CHECK(!c.ValidateOutputMotion(2, false, 1, 1));
    KM3_CHECK(!c.ValidateOutputMotion(1, true, 6, 1));  // Soft max 21600 > 20000.
    KM3_CHECK(!c.ValidateOutputMotion(1, true, 1e20, 1));
    KM3_CHECK(bus.sent.empty());
    Ready(c);
    const auto before = bus.sent.size();
    KM3_CHECK(!c.SubmitOutputMotion(1, false, 0, 1));
    KM3_CHECK_EQ(bus.sent.size(), before);
    // Configured speed and node budget are stricter than global wire limits.
    node.jog_speed_dps = 35;
    node.cumulative_max_raw = 100;
    ts::Controller limited(bus, {{node}}, Clock);
    KM3_CHECK(!limited.ValidateOutputMotion(1, false, 0, 1));
    KM3_CHECK(!limited.ValidateOutputMotion(1, false, 1, 0.5));
    KM3_CHECK(limited.ValidateOutputMotion(1, false, 0, 0.5).ok());
}

KM3_TEST(controller_absolute_uses_same_fresh_position_for_delta_and_budget) {
    MockCan bus;
    auto node = Config();
    node.cumulative_max_raw = 100;
    ts::Controller c(bus, {{node}}, Clock);
    Ready(c);  // Cached raw 10000; absolute 10800 would need 800 raw from cache.
    bus.on_send = [&](const CanFrame& f) {
        if (f.data[0] == 0x92)
            bus.motors[0].angle = 10700;
    };
    KM3_REQUIRE(c.SubmitOutputMotion(1, true, 3, 2.5).ok());
    KM3_CHECK_EQ(Snapshot(c).cumulative_raw, 100U);
    KM3_CHECK_EQ(Snapshot(c).motion_target_raw, 10800);
    // 10800=0x2A30, speed90=0x005A, hand-computed A4 absolute target.
    const std::array<std::uint8_t, 8> golden{{0xA4, 0, 0x5A, 0, 0x30, 0x2A, 0, 0}};
    KM3_CHECK(std::equal(golden.begin(), golden.end(), bus.sent.back().data.begin()));
}

KM3_TEST(controller_absolute_fresh_delta_rechecks_single_budget_soft_and_safety_gates) {
    for (int scenario = 0; scenario < 7; ++scenario) {
        MockCan bus;
        auto node = Config();
        node.cumulative_max_raw = scenario == 1 ? 50 : 18000;
        if (scenario == 2)
            node.soft_max_raw = 10500;
        ts::Controller c(bus, {{node}}, Clock);
        Ready(c);
        if (scenario == 0)
            bus.motors[0].angle = -10000;  // Fresh delta 20800 exceeds single cap.
        if (scenario == 1)
            bus.motors[0].angle = 10700;  // Fresh 100 exceeds cumulative50.
        if (scenario == 3)
            bus.motors[0].angle = 10800;  // Absolute no-op rejected.
        if (scenario == 4)
            bus.motors[0].brake = 0;
        if (scenario == 5)
            bus.motors[0].error = 1;
        if (scenario == 6)
            bus.motors[0].state = 0x10;
        KM3_CHECK(!c.SubmitOutputMotion(1, true, 3, 1));
        KM3_CHECK_EQ(bus.Count(0xA4), 0U);
        KM3_CHECK_EQ(Snapshot(c).cumulative_raw, 0U);
    }
}

KM3_TEST(controller_absolute_negative_direction_and_stability_keep_final_error_gate) {
    MockCan bus;
    auto node = Config();
    node.reduction_ratio = 7.5;
    node.direction = ts::Direction::Negative;
    ts::Controller c(bus, {{node}}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitOutputMotion(1, true, -14, 4).ok());  // raw10500, delta500.
    KM3_CHECK_EQ(Snapshot(c).motion_target_raw, 10500);
    bus.motors[0].angle = 10601;  // Small overshoot does not fault, but isn't final arrival.
    Ready(c);
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    KM3_CHECK(!Snapshot(c).isolated);
    bus.motors[0].angle = 10550;
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    Ready(c);
    KM3_CHECK(!Snapshot(c).motion_active);
}

KM3_TEST(controller_range_edits_use_fresh_stable_snapshots_and_commit_all_nodes_together) {
    MockCan bus;
    auto positive = Config();
    positive.reduction_ratio = 1;
    positive.travel_mm_per_output_rev = 360.0;  // 100 raw per mm.
    positive.soft_max_raw = 10005;
    auto negative = positive;
    negative.node_id = 32;
    negative.direction = ts::Direction::Negative;
    negative.soft_max_raw.reset();
    bus.motors[31].angle = -10030;
    ts::Controller c(bus, {{positive, negative}}, Clock);
    const auto group = 0x80000001U;
    const ts::PositionRangeMm request{99.991, 100.099};  // Inward: [10000, 10009].
    KM3_CHECK(!c.SetRangeMm(group, request));
    KM3_CHECK(bus.sent.empty());
    Ready(c);
    Ready(c);
    Ready(c, 32);
    Ready(c, 32);
    auto before = bus.sent.size();
    KM3_CHECK_EQ(c.SetRangeMm(group, request).code(), ErrorCode::EConfigConflict);
    KM3_CHECK(!Snapshot(c).range_requested_mm);
    KM3_CHECK(!Snapshot(c, 32).range_requested_mm);
    for (const auto mask : {0U, 2U, 0x80000003U})
        KM3_CHECK_EQ(c.SetRangeMm(mask, request).code(), ErrorCode::EInvalidRequest);
    for (const auto invalid : {ts::PositionRangeMm{100, 100},
                               {100, 99},
                               {100, 100.001},
                               {99, std::numeric_limits<double>::infinity()},
                               {99, 1e300}})
        KM3_CHECK_EQ(c.SetRangeMm(1, invalid).code(), ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(bus.sent.size(), before);
    bus.motors[31].angle = -10001;
    Ready(c, 32);  // Its preceding observation was outside, so the edit still fails.
    before = bus.sent.size();
    KM3_CHECK_EQ(c.SetRangeMm(group, request).code(), ErrorCode::EConfigConflict);
    KM3_CHECK_EQ(bus.sent.size(), before);
    Ready(c, 32);
    before = bus.sent.size();
    KM3_REQUIRE(c.SetRangeMm(group, request).ok());
    KM3_CHECK_EQ(bus.sent.size(), before);
    KM3_CHECK_EQ(Snapshot(c).range_min_raw.value(), 10000);
    KM3_CHECK_EQ(Snapshot(c).range_max_raw.value(), 10005);
    KM3_CHECK_EQ(Snapshot(c, 32).range_min_raw.value(), -10009);
    KM3_CHECK_EQ(Snapshot(c, 32).range_max_raw.value(), -10000);
    KM3_CHECK_EQ(Snapshot(c, 32).range_requested_mm->maximum, request.maximum);
    now_us += 1000001;
    KM3_CHECK_EQ(c.SetRangeMm(group, request).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(bus.sent.size(), before);
}

KM3_TEST(controller_validates_range_before_preflight_and_again_before_release_or_a4) {
    auto node = BrakeConfig();
    node.reduction_ratio = 1;
    node.travel_mm_per_output_rev = 360;
    node.bench_range_mm = ts::PositionRangeMm{100, 100.105};  // Raw [10000, 10010].
    node.arrival_tolerance_raw = 3;
    MockCan bus;
    bus.motors[0].brake = 0;
    ts::Controller c(bus, {{node}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    KM3_REQUIRE(c.Validate().ok());
    KM3_CHECK_EQ(Snapshot(c).range_max_raw.value(), 10010);
    KM3_CHECK(bus.sent.empty());
    Ready(c);
    auto before = bus.sent.size();
    bool range_violation = false;
    KM3_CHECK(!c.SubmitAbsolute(1, 10011, 10, &range_violation));
    KM3_CHECK(range_violation);
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, 0.11, 10, std::nullopt, &range_violation));
    KM3_CHECK(range_violation);
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, 0.11, 10, 10.6L, &range_violation));
    KM3_CHECK(range_violation);  // Requested position exceeds the continuous endpoint.
    KM3_CHECK_EQ(bus.sent.size(), before);

    bus.motors[0].angle = 10008;
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, 0.05, 10, std::nullopt, &range_violation));
    KM3_CHECK(range_violation);
    KM3_CHECK_EQ(bus.sent.size(), before + 4);  // The new read detects the change.
    KM3_CHECK_EQ(bus.Count(0xA4), 0U);
    KM3_CHECK_EQ(bus.motors[0].brake, 0);

    bus.on_send = [&](const auto& frame) {
        if (frame.data[0] == 0x8C && frame.data[1] == 1)
            bus.motors[0].angle = 10014;  // Outside the range by more than the recovery tolerance.
    };
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, -0.03, 10, std::nullopt, &range_violation));
    KM3_CHECK(range_violation);
    KM3_CHECK_EQ(bus.Count(0xA4), 0U);
    KM3_CHECK_EQ(bus.Count(0x81),
                 1U);  // Brake was already released, so the original STOP path runs.
    KM3_CHECK_EQ(bus.Count(0x19), 0U);
    before = bus.sent.size();
    KM3_CHECK_EQ(c.SetRangeMm(1, {90, 110}).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bus.sent.size(), before);
}

KM3_TEST(controller_wide_managed_motion_keeps_legacy_budget_and_zero_frame_range_rejection) {
    auto node = BrakeConfig();
    node.reduction_ratio = 1;
    node.travel_mm_per_output_rev = 360;
    node.bench_range_mm = ts::PositionRangeMm{-100, 100};
    node.jog_max_raw = 100;
    node.cumulative_max_raw = 100;
    MockCan bus;
    bus.complete_immediately = true;
    bus.motors[0].angle = 1;  // Non-identical 0x92 reply.
    ts::Controller c(bus, {{node}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitJog(1, 100, 10).ok());  // Consume the separate legacy budget.
    Ready(c);
    Ready(c);
    auto before = bus.sent.size();
    KM3_CHECK(!c.SubmitJog(1, 1, 10));
    KM3_CHECK(!c.SubmitOutputMotion(1, false, 2, 10));
    KM3_CHECK_EQ(bus.sent.size(), before);
    KM3_REQUIRE(c.SubmitManagedOutputMotion(1, true, 100, 10, 10000.L).ok());
    KM3_CHECK_EQ(Target(bus.sent.back()), 10000);
    Ready(c);
    Ready(c);
    before = bus.sent.size();
    bool range_violation = false;
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, 1, 10, 100.L, &range_violation));
    KM3_CHECK(range_violation);
    KM3_CHECK_EQ(bus.sent.size(), before);
    KM3_REQUIRE(c.SubmitManagedOutputMotion(1, false, -198, 10, -19800.L).ok());
    KM3_CHECK_EQ(Target(bus.sent.back()), -9800);
    KM3_CHECK_EQ(Snapshot(c).cumulative_raw, 100U);
    KM3_CHECK_EQ(Snapshot(c).session_cumulative_raw, 100U);
}

namespace {
constexpr std::uint32_t kTwoAxes = 0x5;
std::array<ts::ManagedGroupTarget, 2> GroupTargets() {
    return {{{1, false, 0.2, 10, 720.L}, {3, false, 0.3, 10, 1080.L}}};
}
void ReadyGroup(ts::Controller& controller) {
    Ready(controller, 1);
    Ready(controller, 3);
}
std::size_t Writes(const MockCan& bus, std::uint8_t command, std::uint8_t data1, std::uint8_t id) {
    return std::count_if(bus.sent.begin(), bus.sent.end(), [&](const auto& frame) {
        return frame.id == 0x140u + id && frame.data[0] == command && frame.data[1] == data1;
    });
}
}  // namespace

KM3_TEST(group_brake_preflight_requires_every_selected_node_contract) {
    MockCan bus;
    ts::Controller c(bus, {{BrakeConfig(), Config(3)}, ts::RxOriginPolicy::NoLocalTxReception},
                     Clock);
    ReadyGroup(c);
    bus.sent.clear();
    const auto result = c.ToggleGroupBrake(kTwoAxes);
    KM3_CHECK_EQ(result.error, ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(result.target, ts::BrakeState::Unknown);
    KM3_CHECK(bus.sent.empty());
}

KM3_TEST(group_brake_write_ack_without_independent_readback_is_uncertain_and_stops_writes) {
    MockCan bus;
    ts::Controller c(bus,
                     {{BrakeConfig(), BrakeConfig(3), BrakeConfig(5)},
                      ts::RxOriginPolicy::NoLocalTxReception},
                     Clock);
    ReadyGroup(c);
    Ready(c, 5);
    bus.sent.clear();
    bool second_write_sent = false;
    bus.on_send = [&](const CanFrame& frame) {
        if (frame.id != 0x143 || frame.data[0] != 0x8C)
            return;
        if (frame.data[1] == 0)
            second_write_sent = true;
        else if (second_write_sent && frame.data[1] == 0x10)
            bus.drop_command = 0x8C;
    };
    const auto result = c.ToggleGroupBrake(0x15);
    KM3_CHECK_EQ(result.error, ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(result.target, ts::BrakeState::Applied);
    KM3_CHECK(result.members[0].sent && result.members[0].observation_confirmed);
    KM3_CHECK_EQ(result.members[0].brake, ts::BrakeState::Applied);
    KM3_CHECK(result.members[2].write_attempted && result.members[2].sent);
    KM3_CHECK(!result.members[2].observation_confirmed);
    KM3_CHECK_EQ(result.members[2].brake, ts::BrakeState::Unknown);
    KM3_CHECK(!result.members[4].write_attempted);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 0x10, 3), 2U);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 3), 1U);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 5), 0U);
    KM3_CHECK_EQ(bus.motors[2].brake, 0U);
    KM3_CHECK(Snapshot(c, 3).brake_tainted && Snapshot(c, 3).isolated);
    KM3_CHECK_EQ(Snapshot(c, 5).brake, ts::BrakeState::Released);
}

KM3_TEST(group_mechanical_zero_checks_both_safety_samples_against_group_clock) {
    using Phase = ts::GroupMechanicalZeroPhase;
    for (bool expire_during_write : {false, true}) {
        MockCan bus;
        auto first = BrakeConfig();
        first.max_preflight_age = std::chrono::milliseconds(expire_during_write ? 3 : 2);
        for (const auto id : {1, 3, 5})
            bus.motors[id - 1].brake = 0;
        ts::Controller c(bus,
                         {{first, BrakeConfig(3), BrakeConfig(5)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         Clock);
        bus.on_send = [&](const CanFrame& frame) {
            if (expire_during_write && frame.data[0] == 0x19)
                now_us += 1000;
        };
        const auto result = c.SetGroupMechanicalZero(0x15, true);
        KM3_CHECK_EQ(result.error, ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(result.phase, Phase::Freshness);
        KM3_CHECK_EQ(result.failed_node, 1U);
        KM3_CHECK_EQ(bus.Count(0x9A), 6U);
        KM3_CHECK_EQ(bus.Count(0x19), expire_during_write ? 1U : 0U);
        KM3_CHECK(!result.members[2].write_attempted && !result.members[4].write_attempted);
        KM3_CHECK_EQ(result.members[0].reply_confirmed, expire_during_write);
        KM3_CHECK_EQ(Snapshot(c).mechanical_zero_pending, expire_during_write);
        if (expire_during_write) {
            KM3_CHECK_EQ(result.members[0].error, ErrorCode::Ok);
            KM3_CHECK_EQ(result.members[0].encoder_offset.value(), 0x1234);
            KM3_CHECK(result.members[0].reply_layout == ts::MechanicalZeroReplyLayout::V235);
            KM3_CHECK(!c.SetBrake(1, ts::BrakeState::Released));
        }
    }
}

KM3_TEST(mechanical_zero_checks_reply_layout_and_receive_origin) {
    using Layout = ts::MechanicalZeroReplyLayout;
    constexpr auto same = ts::ResponsePolicy::VerifiedSameId;
    constexpr auto offset = ts::ResponsePolicy::VerifiedOffsetId;
    constexpr auto no_echo = ts::RxOriginPolicy::NoLocalTxReception;
    constexpr auto unknown = ts::RxOriginPolicy::Unknown;
    using Bytes = std::array<std::uint8_t, 8>;
    const Bytes identical{0x19, 0, 0, 0, 0, 0, 0, 0};
    const Bytes v235{0x19, 0, 0, 0, 0, 0, 0x34, 0x12};
    const Bytes capture{0x19, 0, 0, 0, 0x91, 0xC7, 0, 0};
    const Bytes oem{0x19, 0, 0, 1, 0x1D, 0xB2, 0, 0};
    const auto exercise = [&](std::uint8_t id, bool alternate, ts::ResponsePolicy policy,
                              ts::RxOriginPolicy origin, const Bytes& bytes,
                              std::optional<Layout> expected, unsigned dlc = 8,
                              unsigned id_delta = 0, CanRxOrigin rx_origin = CanRxOrigin::Unknown,
                              bool CanFrame::*flag = nullptr, bool at_deadline = false) {
        MockCan bus;
        auto node = Config(id);
        node.response_policy = policy;
        bus.response_offset = policy == offset ? 0x100 : 0;
        if (alternate) {
            node.motor_state_profile = ts::MotorStateProfile::Firmware20Disabled30Enabled;
            node.state_profile_evidence = "mock-only alternate profile";
        }
        auto& motor = bus.motors[id - 1];
        motor.state = alternate ? 0x30 : 0;
        motor.brake = 0;
        bus.drop_command = 0x19;
        bus.on_send = [&](const CanFrame& request) {
            if (request.data[0] == 0x19) {
                auto reply = request;
                reply.id += bus.response_offset + id_delta;
                reply.dlc = dlc;
                reply.rx_origin = rx_origin;
                if (flag)
                    reply.*flag = true;
                std::copy(bytes.begin(), bytes.end(), reply.data.begin());
                bus.queued.push_back(reply);
                if (at_deadline)
                    now_us += std::uint64_t(node.reply_timeout.count()) * 1000 - 100;
            }
        };
        ts::Controller controller(bus, {{node}, origin}, Clock);
        const auto receipt = controller.SetMechanicalZero(id, true);
        KM3_CHECK(receipt.write_attempted && receipt.sent);
        KM3_CHECK_EQ(receipt.reply_confirmed, expected.has_value());
        KM3_CHECK_EQ(receipt.error == ErrorCode::Ok, expected.has_value());
        if (rx_origin == CanRxOrigin::LocalHost || at_deadline)
            KM3_CHECK_EQ(receipt.error, ErrorCode::ECommandTimeout);
        KM3_CHECK(receipt.reply_layout == expected);
        KM3_CHECK(!receipt.readback_confirmed && !receipt.observation_confirmed);
        KM3_CHECK_EQ(receipt.encoder_offset.has_value(), expected == Layout::V235);
        if (expected == Layout::V235)
            KM3_CHECK_EQ(receipt.encoder_offset.value(), 0x1234);
        const auto state = Snapshot(controller, id);
        KM3_CHECK(state.mechanical_zero_attempted);
        KM3_CHECK_EQ(state.mechanical_zero_pending, expected.has_value());
        KM3_CHECK_EQ(state.multi_angle_raw, motor.angle);
        KM3_CHECK(!controller.SetMechanicalZero(id, true).write_attempted);
        KM3_CHECK(!controller.SetBrake(id, ts::BrakeState::Released));
        KM3_CHECK_EQ(bus.Count(0x19), 1U);
    };

    exercise(4, true, same, no_echo, capture, Layout::FieldVariant);
    exercise(3, true, same, no_echo, oem, Layout::FieldVariant);
    exercise(4, true, same, no_echo, v235, Layout::V235);
    exercise(4, false, same, no_echo, capture, std::nullopt);
    exercise(4, true, same, unknown, capture, std::nullopt);
    exercise(4, true, offset, no_echo, capture, std::nullopt);
    exercise(4, true, same, no_echo, capture, std::nullopt, 7);
    exercise(4, true, same, no_echo, capture, std::nullopt, 8, 1);
    for (bool alternate : {false, true}) {
        const auto id = alternate ? 3 : 1;
        exercise(id, alternate, same, no_echo, identical, Layout::BusIdentical, 8, 0,
                 CanRxOrigin::Bus);
        exercise(id, alternate, same, no_echo, identical, std::nullopt);
        exercise(id, alternate, same, no_echo, identical, std::nullopt, 8, 0,
                 CanRxOrigin::LocalHost);
    }
    exercise(3, true, same, unknown, identical, std::nullopt, 8, 0, CanRxOrigin::Bus);
    exercise(3, true, offset, no_echo, identical, std::nullopt, 8, 0, CanRxOrigin::Bus);
    exercise(3, true, same, no_echo, identical, std::nullopt, 7, 0, CanRxOrigin::Bus);
    exercise(3, true, same, no_echo, identical, std::nullopt, 8, 1, CanRxOrigin::Bus);
    for (const auto flag : {&CanFrame::extended, &CanFrame::remote, &CanFrame::fd,
                            &CanFrame::bitrate_switch})
        exercise(3, true, same, no_echo, identical, std::nullopt, 8, 0, CanRxOrigin::Bus, flag);
    exercise(3, true, same, no_echo, identical, std::nullopt, 8, 0, CanRxOrigin::Bus,
             nullptr, true);
    exercise(3, true, same, no_echo, v235, std::nullopt, 8, 0, CanRxOrigin::LocalHost);
    exercise(3, true, same, no_echo, oem, std::nullopt, 8, 0, CanRxOrigin::LocalHost);
    exercise(3, true, same, no_echo, {0x19, 0xFF}, std::nullopt, 8, 0, CanRxOrigin::LocalHost);

    for (unsigned index : {1u, 2u, 3u, 6u, 7u}) {
        auto malformed = capture;
        malformed[index] = 2;
        exercise(4, true, same, no_echo, malformed, std::nullopt);
    }
    exercise(4, true, same, no_echo, {0x19, 0, 0, 1, 0, 0, 0, 0}, std::nullopt);
}

KM3_TEST(group_mechanical_zero_records_mixed_receipts_after_ignoring_local_traffic) {
    using Layout = ts::MechanicalZeroReplyLayout;
    MockCan bus;
    bus.motors[0].brake = 0;
    bus.motors[2].brake = 0;
    bus.drop_command = 0x19;
    bus.on_send = [&](const CanFrame& request) {
        if (request.data[0] != 0x19)
            return;
        auto local = request;
        local.rx_origin = CanRxOrigin::LocalHost;
        local.data[1] = 0xFF;
        bus.queued.push_back(local);
        auto reply = request;
        reply.rx_origin = CanRxOrigin::Bus;
        if (request.id == 0x143)
            Put(reply, 6, 0x1234, 2);
        bus.queued.push_back(reply);
    };
    ts::Controller c(bus, {{BrakeConfig(), BrakeConfig(3)}, ts::RxOriginPolicy::NoLocalTxReception},
                     Clock);
    const auto result = c.SetGroupMechanicalZero(kTwoAxes, true);
    KM3_CHECK_EQ(result.error, ErrorCode::Ok);
    KM3_CHECK_EQ(bus.Count(0x19), 2U);
    KM3_CHECK(result.members[0].reply_confirmed && result.members[2].reply_confirmed);
    KM3_CHECK(result.members[0].reply_layout == Layout::BusIdentical);
    KM3_CHECK(!result.members[0].encoder_offset.has_value());
    KM3_CHECK(result.members[2].reply_layout == Layout::V235);
    KM3_CHECK_EQ(result.members[2].encoder_offset.value(), 0x1234);
    KM3_CHECK(Snapshot(c).mechanical_zero_pending && Snapshot(c, 3).mechanical_zero_pending);
}

KM3_TEST(group_mechanical_zero_hal_reject_still_interlocks_attempted_member) {
    MockCan bus;
    bus.motors[0].brake = 0;
    bus.motors[2].brake = 0;
    ts::Controller c(bus, {{BrakeConfig(), BrakeConfig(3)}, ts::RxOriginPolicy::NoLocalTxReception},
                     Clock);
    bus.fail_command = 0x19;
    const auto result = c.SetGroupMechanicalZero(kTwoAxes, true);
    KM3_CHECK_EQ(result.error, ErrorCode::EDeviceOffline);
    KM3_CHECK_EQ(result.phase, ts::GroupMechanicalZeroPhase::Write);
    KM3_CHECK_EQ(result.failed_node, 1U);
    KM3_CHECK(result.members[0].write_attempted);
    KM3_CHECK(!result.members[0].sent && !result.members[0].reply_confirmed);
    KM3_CHECK(!result.members[2].write_attempted);
    KM3_CHECK_EQ(bus.Count(0x19), 1U);
    KM3_CHECK_EQ(bus.Count(0x81), 0U);
    KM3_CHECK(Snapshot(c).mechanical_zero_attempted);
    KM3_CHECK(!Snapshot(c, 3).mechanical_zero_attempted);
}

KM3_TEST(group_stages_both_and_dispatches_both_before_any_ack_with_independent_arrival) {
    MockCan bus;
    auto a = BrakeConfig();
    a.bench_range_mm = ts::PositionRangeMm{-100, 100};
    auto b = BrakeConfig(3);
    b.direction = ts::Direction::Negative;
    bus.motors[0].brake = 0;
    bus.motors[2].brake = 0;
    ts::Controller c(bus, {{a, b, Config(4)}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    ReadyGroup(c);
    auto targets = GroupTargets();
    targets[0].angle_degrees = 10;
    targets[0].unrounded_session_target_raw = 36000.L;
    targets[1].angle_degrees = -0.3;
    bool checked_tx_order = false;
    bus.before_receive = [&] {
        if (!checked_tx_order && bus.Count(0xA4) != 0) {
            checked_tx_order = bus.Count(0xA4) == 2 && bus.queued.size() == 2;
            if (checked_tx_order)
                std::swap(bus.queued[0], bus.queued[1]);  // Reverse reply order.
        }
    };
    const auto result = c.SubmitManagedGroupMotion(targets);
    KM3_REQUIRE(result.ok());
    KM3_CHECK(checked_tx_order);
    KM3_CHECK_EQ(bus.sent[bus.sent.size() - 2].id, 0x141U);
    KM3_CHECK_EQ(bus.sent.back().id, 0x143U);
    KM3_CHECK_EQ(result.value()[0].target_raw, 46000);
    KM3_CHECK_EQ(result.value()[1].target_raw, 11080);
    KM3_CHECK_EQ(c.ManagedGroupMask(), kTwoAxes);
    KM3_CHECK_EQ(Snapshot(c).cumulative_raw, 0U);
    KM3_CHECK_EQ(Snapshot(c, 3).cumulative_raw, 1080U);
    KM3_CHECK_EQ(Snapshot(c, 3).session_cumulative_raw, 1080U);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 1), 1U);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 3), 1U);
    const auto before = bus.sent.size();
    KM3_CHECK_EQ(c.Refresh(4, ts::RefreshKind::Safety).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(c.Refresh(1, ts::RefreshKind::Full).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bus.sent.size(), before);
    bus.motors[0].angle = 46000;
    ReadyGroup(c);
    ReadyGroup(c);
    KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
    KM3_CHECK(Snapshot(c).managed_group_member);
    KM3_CHECK(Snapshot(c, 3).motion_active);
    Ready(c);  // Early-held members remain observable.
    KM3_CHECK_EQ(c.ManagedGroupMask(), kTwoAxes);
    bus.motors[2].angle = 11080;
    Ready(c, 3);
    Ready(c, 3);
    KM3_CHECK_EQ(c.ManagedGroupMask(), 0U);
    KM3_CHECK(Snapshot(c, 3).automatic_brake_confirmed);
    KM3_CHECK(!Snapshot(c).managed_group_member);
}

KM3_TEST(group_rejects_all_before_any_release_on_second_members_fresh_fault_or_limit) {
    for (bool fault : {true, false}) {
        MockCan bus;
        auto a = BrakeConfig();
        auto b = BrakeConfig(3);
        b.soft_max_raw = 11080;
        bus.motors[0].brake = 0;
        bus.motors[2].brake = 0;
        ts::Controller c(bus, {{a, b}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        ReadyGroup(c);
        if (fault)
            bus.motors[2].error = 8;
        else
            ++bus.motors[2].angle;
        std::uint32_t range_mask = 0;
        KM3_CHECK(!c.SubmitManagedGroupMotion(GroupTargets(), &range_mask));
        KM3_CHECK_EQ(range_mask, fault ? 0U : 4U);
        KM3_CHECK_EQ(bus.Count(0xA4), 0U);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 1), 0U);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 3), 0U);
        KM3_CHECK_EQ(c.ManagedGroupMask(), 0U);
        KM3_CHECK_EQ(Snapshot(c).session_cumulative_raw, 0U);
    }
}

KM3_TEST(group_missing_reply_stops_both_and_only_healthy_peer_can_complete_hold) {
    MockCan bus;
    const auto a = BrakeConfig();
    const auto b = BrakeConfig(3);
    ts::Controller c(bus, {{a, b}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    ReadyGroup(c);
    bus.on_send = [&](const auto& frame) {
        if (frame.id == 0x143 && frame.data[0] == 0xA4)
            bus.drop_command = 0xA4;
    };
    KM3_CHECK_EQ(c.SubmitManagedGroupMotion(GroupTargets()).code(), ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(bus.Count(0xA4), 2U);
    KM3_CHECK_EQ(Writes(bus, 0x81, 0, 1), 1U);
    KM3_CHECK_EQ(Writes(bus, 0x81, 0, 3), 1U);
    KM3_CHECK(!Snapshot(c).isolated);
    KM3_CHECK(Snapshot(c).automatic_brake_pending);
    KM3_CHECK(Snapshot(c, 3).isolated);
    KM3_CHECK(Snapshot(c, 3).abort_stop_sent);
    auto before = bus.sent.size();
    KM3_CHECK(!c.Refresh(3, ts::RefreshKind::Safety));
    KM3_CHECK_EQ(bus.sent.size(), before);
    Ready(c);
    Ready(c);
    KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 3), 0U);
    KM3_CHECK_EQ(c.ManagedGroupMask(), kTwoAxes);
    before = bus.sent.size();
    KM3_CHECK_EQ(c.SubmitManagedGroupMotion(GroupTargets()).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bus.sent.size(), before);
}

KM3_TEST(group_duplicate_or_partial_send_stops_both_without_retry) {
    for (bool duplicate : {true, false}) {
        MockCan bus;
        ts::Controller c(
            bus, {{BrakeConfig(), BrakeConfig(3)}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        ReadyGroup(c);
        bool injected = false;
        bus.before_receive = [&] {
            if (duplicate && !injected && bus.Count(0xA4) == 2) {
                injected = true;
                bus.queued.insert(bus.queued.begin() + 1, bus.queued.front());
            }
        };
        bus.on_send = [&](const auto& frame) {
            if (!duplicate && frame.id == 0x143 && frame.data[0] == 0xA4)
                bus.fail_command = 0xA4;
        };
        KM3_CHECK_EQ(c.SubmitManagedGroupMotion(GroupTargets()).code(),
                     duplicate ? ErrorCode::EDeviceError : ErrorCode::EDeviceOffline);
        KM3_CHECK_EQ(bus.Count(0xA4), 2U);
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, 1), 1U);
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, 3), 1U);
        KM3_CHECK(Snapshot(c).isolated);
        KM3_CHECK(Snapshot(c, 3).isolated);
    }
}

KM3_TEST(group_poll_of_other_axis_enforces_travel_deadline_and_stop_expands_to_both) {
    for (bool timeout : {true, false}) {
        MockCan bus;
        ts::Controller c(
            bus, {{BrakeConfig(), BrakeConfig(3)}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        ReadyGroup(c);
        KM3_REQUIRE(c.SubmitManagedGroupMotion(GroupTargets()).ok());
        bus.motors[0].angle = 10720;
        Ready(c);
        Ready(c);
        KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
        const auto sent = bus.sent.size();
        if (timeout) {
            now_us += 7000000;
            KM3_CHECK_EQ(c.Refresh(1, ts::RefreshKind::Safety).code(), ErrorCode::ECommandTimeout);
        } else {
            KM3_CHECK(c.RequestManagedGroupStop(1).ok());
        }
        KM3_REQUIRE(bus.sent.size() == sent + 2);
        KM3_CHECK_EQ(bus.sent[sent].id, 0x141U);
        KM3_CHECK_EQ(bus.sent[sent + 1].id, 0x143U);
        KM3_CHECK_EQ(bus.sent[sent].data[0], 0x81);
        KM3_CHECK_EQ(bus.sent[sent + 1].data[0], 0x81);
        KM3_CHECK(Snapshot(c, 3).automatic_brake_pending);
        Ready(c, 3);
        Ready(c, 3);
        KM3_CHECK(Snapshot(c, 3).automatic_brake_confirmed);
        KM3_CHECK_EQ(c.ManagedGroupMask(), timeout ? kTwoAxes : 0U);
    }
}

KM3_TEST(group_fault_in_early_held_member_stops_both_during_monitoring) {
    for (bool released_brake : {true, false}) {
        MockCan bus;
        ts::Controller c(
            bus, {{BrakeConfig(), BrakeConfig(3)}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        ReadyGroup(c);
        KM3_REQUIRE(c.SubmitManagedGroupMotion(GroupTargets()).ok());
        bus.motors[0].angle = 10720;
        Ready(c);
        Ready(c);
        KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
        if (released_brake)
            bus.motors[0].brake = 1;  // Readback switched from applied to released.
        else
            bus.motors[0].error = 8;
        KM3_CHECK_EQ(c.Refresh(1, ts::RefreshKind::Safety).code(), ErrorCode::EDeviceError);
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, 1), 1U);
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, 3), 1U);
        KM3_CHECK(Snapshot(c).isolated);
        KM3_CHECK(!Snapshot(c, 3).isolated);
        Ready(c, 3);
        Ready(c, 3);
        KM3_CHECK(Snapshot(c, 3).automatic_brake_confirmed);
    }
}

KM3_TEST(group_late_ack_or_unconfirmed_release_stops_both) {
    for (bool lost_release : {true, false}) {
        MockCan bus;
        auto a = BrakeConfig();
        auto b = BrakeConfig(3);
        b.reply_timeout = std::chrono::milliseconds(10);
        bus.motors[0].brake = 0;
        bus.motors[2].brake = 0;
        ts::Controller c(bus, {{a, b}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        ReadyGroup(c);
        bus.on_send = [&](const auto& frame) {
            if (lost_release && frame.id == 0x143 && frame.data[0] == 0x8C && frame.data[1] == 1)
                bus.drop_command = 0x8C;
        };
        bool late = false;
        bus.before_receive = [&] {
            if (!lost_release && !late && bus.Count(0xA4) == 2) {
                late = true;
                now_us += 10000;  // Node 3's independent deadline, not node 1's.
            }
        };
        KM3_CHECK_EQ(c.SubmitManagedGroupMotion(GroupTargets()).code(), ErrorCode::ECommandTimeout);
        KM3_CHECK_EQ(bus.Count(0xA4), lost_release ? 0U : 2U);
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, 1), 1U);
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, 3), 1U);
        KM3_CHECK(Snapshot(c, 3).isolated);
        KM3_CHECK_EQ(Snapshot(c).isolated, !lost_release);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 1), 1U);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 3), 1U);
    }
}

KM3_TEST(group_reserves_the_combined_legacy_budget_before_any_release) {
    MockCan bus;
    bus.complete_immediately = true;
    ts::Controller c(bus, {{BrakeConfig(), BrakeConfig(3)}, ts::RxOriginPolicy::NoLocalTxReception},
                     Clock);
    Ready(c);
    for (int i = 0; i < 255; ++i) {
        KM3_REQUIRE(c.SubmitJog(1, i % 2 == 0 ? 18000 : -18000, 3600).ok());
        Ready(c);
        Ready(c);
    }
    KM3_CHECK_EQ(Snapshot(c).session_cumulative_raw, 4590000U);
    KM3_REQUIRE(c.SetBrake(1, ts::BrakeState::Applied).ok());
    bus.motors[2].brake = 0;
    ReadyGroup(c);
    auto targets = GroupTargets();
    targets[0].angle_degrees = targets[1].angle_degrees = 5;
    targets[0].unrounded_session_target_raw = targets[1].unrounded_session_target_raw = 18000.L;
    KM3_CHECK_EQ(c.SubmitManagedGroupMotion(targets).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 1), 0U);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 3), 0U);
    KM3_CHECK_EQ(bus.Count(0xA4), 255U);
    KM3_CHECK_EQ(c.ManagedGroupMask(), 0U);
    KM3_CHECK_EQ(Snapshot(c).session_cumulative_raw, 4590000U);
}

KM3_TEST(ranged_single_cached_recovery_is_strictly_inward_and_does_not_change_legacy) {
    constexpr std::int64_t edge = 1146496;
    for (int side : {-1, 1}) {
        MockCan bus;
        auto node = BrakeConfig();
        node.bench_range_mm = ts::PositionRangeMm{-100, 100};
        node.arrival_tolerance_raw = 3;
        bus.motors[0].angle = side * (edge + 3);
        ts::Controller c(bus, {{node}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        Ready(c);

        const auto before = bus.sent.size();
        bool out_of_range = false;
        KM3_CHECK(!c.SubmitJog(1, side * -10, 360, &out_of_range));
        KM3_CHECK(out_of_range);
        KM3_CHECK(!c.SubmitOutputMotion(1, false, side * -10.0 / 3600, 10, &out_of_range));
        KM3_CHECK(out_of_range);
        KM3_CHECK(!c.ValidateManagedOutputMotion(1, true, side * (edge + 1) / 3600.0, 10,
                                                 side * (100.L * 1296000 / 113.04), &out_of_range));
        KM3_CHECK(out_of_range);  // Request at the crossed physical endpoint clamps to its edge.
        const auto inward = side * -20;
        KM3_CHECK(
            c.ValidateManagedOutputMotion(1, false, inward / 3600.0, 10, inward, &out_of_range)
                .ok());
        KM3_CHECK(!out_of_range);
        KM3_CHECK_EQ(bus.sent.size(), before);
        auto moved = c.SubmitManagedOutputMotion(1, false, inward / 3600.0, 10, inward);
        KM3_REQUIRE(moved.ok());
        KM3_CHECK_EQ(moved.value().target_raw, side * (edge - 17));
        KM3_CHECK_EQ(bus.Count(0xA4), 1U);
        KM3_CHECK_EQ(bus.Count(0x81), 0U);
    }
}

KM3_TEST(ranged_single_cached_recovery_cannot_cross_the_baseline_or_exceed_tolerance) {
    constexpr std::int64_t edge = 1146496;
    for (bool beyond_baseline : {false, true}) {
        MockCan bus;
        auto node = BrakeConfig();
        node.bench_range_mm = ts::PositionRangeMm{-100, 100};
        node.arrival_tolerance_raw = 3;
        if (beyond_baseline)
            node.soft_max_raw = edge + 1;  // Baseline is looser than the quantified user range.
        bus.motors[0].angle = edge + (beyond_baseline ? 3 : 4);
        bus.motors[0].brake = 0;
        ts::Controller c(bus, {{node}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        Ready(c);
        const auto before = bus.sent.size();
        bool range_violation = false;
        KM3_CHECK(!c.ValidateManagedOutputMotion(1, true, 0, 10, 0.L, &range_violation));
        KM3_CHECK(range_violation);
        KM3_CHECK(!c.SubmitManagedOutputMotion(1, true, 0, 10, 0.L, &range_violation));
        KM3_CHECK(range_violation);
        KM3_CHECK_EQ(bus.sent.size(), before);
    }
}

KM3_TEST(group_ranged_return_tolerates_field_release_drift_but_never_widens_the_target) {
    constexpr std::int64_t edge = 1146496;
    enum class Scenario { FieldReturn, LargerDrift, EdgeTarget, BaselineCrossed };
    for (const auto scenario : {Scenario::FieldReturn, Scenario::LargerDrift, Scenario::EdgeTarget,
                                Scenario::BaselineCrossed}) {
        MockCan bus;
        auto a = BrakeConfig();
        auto b = BrakeConfig(3);
        a.bench_range_mm = b.bench_range_mm = ts::PositionRangeMm{-100, 100};
        b.arrival_tolerance_raw = scenario == Scenario::EdgeTarget ? 4 : 3;
        if (scenario == Scenario::BaselineCrossed)
            b.soft_max_raw = edge + 1;
        bus.motors[0].brake = bus.motors[2].brake = 0;
        bus.motors[0].angle = edge - 5;
        bus.motors[2].angle = scenario == Scenario::EdgeTarget ? edge - 1 : edge;
        ts::Controller c(bus, {{a, b}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        ReadyGroup(c);
        KM3_CHECK_EQ(Snapshot(c, 3).range_max_raw.value(), edge);
        bus.on_send = [&](const auto& frame) {
            if (frame.id == 0x143 && frame.data[0] == 0x8C && frame.data[1] == 1)
                bus.motors[2].angle = edge + (scenario == Scenario::LargerDrift ? 4 : 3);
        };
        auto targets =
            std::array<ts::ManagedGroupTarget, 2>{{{1, true, 0, 10, 0.L}, {3, true, 0, 10, 0.L}}};
        if (scenario == Scenario::EdgeTarget) {
            targets[1].angle_degrees = (edge + 1) / 3600.0;
            targets[1].unrounded_session_target_raw = 100.L * 1296000 / 113.04;
        }
        std::uint32_t range_mask = 0;
        const auto moved = c.SubmitManagedGroupMotion(targets, &range_mask);
        if (scenario == Scenario::FieldReturn) {
            KM3_REQUIRE(moved.ok());
            KM3_CHECK_EQ(moved.value()[0].target_raw, 0);
            KM3_CHECK_EQ(moved.value()[1].target_raw, 0);
            KM3_CHECK_EQ(Snapshot(c, 3).multi_angle_raw, 1146499);
            KM3_CHECK(!Snapshot(c, 3).isolated);
            KM3_CHECK_EQ(bus.Count(0xA4), 2U);
            KM3_CHECK_EQ(bus.Count(0x81), 0U);
        } else {
            KM3_CHECK(!moved);
            if (scenario != Scenario::LargerDrift)
                KM3_CHECK_EQ(range_mask, 4U);
            KM3_CHECK_EQ(bus.Count(0xA4), 0U);
            KM3_CHECK_EQ(Writes(bus, 0x81, 0, 1), 1U);
            KM3_CHECK_EQ(Writes(bus, 0x81, 0, 3), 1U);
        }
    }
}

KM3_TEST_MAIN()

KM3_TEST(managed_motion_releases_and_only_finishes_after_two_safety_cycles_and_verified_apply) {
    MockCan bus;
    bus.motors[0].brake = 0;
    bus.complete_immediately = true;
    ts::Controller c(bus, {{BrakeConfig(), BrakeConfig(2)}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    Ready(c, 2);
    bus.sent.clear();
    const auto commands = [&] {
        std::vector<int> writes;
        for (const auto& f : bus.sent)
            if (f.data[0] == 0x8C)
                writes.push_back(0x8C00 + f.data[1]);
            else if (f.data[0] == 0xA4 || f.data[0] == 0x81 || f.data[0] == 0x92)
                writes.push_back(f.data[0]);
        return writes;
    };
    unsigned release_cycles = 0;
    bus.on_send = [&](const CanFrame& f) {
        if (f.data[0] == 0x9C && bus.motors[0].brake == 1) {
            ++release_cycles;
            // Synthetic first transient above the stationary threshold but
            // within the release observation envelope.
            bus.motors[0].speed = release_cycles == 1 ? 25 : 0;
        }
    };
    const auto action = c.SubmitManagedOutputMotion(1, false, 1, 100);
    KM3_REQUIRE(action.ok());
    KM3_CHECK_EQ(action.value().target_raw, 13600);
    KM3_CHECK(commands() ==
              std::vector<int>({0x8C10, 0x92, 0x8C01, 0x8C10, 0x8C10, 0x92, 0x8C10,
                                0x92, 0x8C10, 0x92, 0xA4}));
    const auto active = Snapshot(c);
    KM3_CHECK(active.motion_active && active.automatic_brake_pending && active.automatic_brake_used);
    KM3_CHECK(!active.automatic_brake_confirmed);
    KM3_CHECK_EQ(c.Refresh(2, ts::RefreshKind::Safety).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK(!c.ToggleBrake(1));
    Ready(c);
    KM3_CHECK(Snapshot(c).motion_active);
    KM3_CHECK_EQ(bus.motors[0].brake, 1);
    Ready(c);
    const auto done = Snapshot(c);
    KM3_CHECK(!done.motion_active && !done.automatic_brake_pending && done.automatic_brake_confirmed);
    const auto trace = commands();
    KM3_REQUIRE(trace.size() >= 2);
    KM3_CHECK_EQ(trace[trace.size() - 2], 0x8C00);
    KM3_CHECK_EQ(trace.back(), 0x8C10);
    KM3_CHECK_EQ(bus.Count(0x81), 0u);
    KM3_REQUIRE(c.SetBrake(1, ts::BrakeState::Released).ok());
    KM3_CHECK(!Snapshot(c).automatic_brake_confirmed && Snapshot(c).automatic_brake_used);
}

KM3_TEST(managed_motion_rejects_bad_targets_before_release) {
    MockCan bus;
    bus.motors[0].brake = 0;
    ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    bus.sent.clear();
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, 18001.0 / 3600, 100));
    KM3_CHECK(bus.sent.empty());
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, true, 28000.0 / 3600, 100, 28000.1L));
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, true, 10000.0 / 3600, 100));
    KM3_CHECK(std::all_of(bus.sent.begin(), bus.sent.end(), [](const CanFrame& f) {
        return f.data[0] != 0xA4 && (f.data[0] != 0x8C || f.data[1] == 0x10);
    }));
    KM3_CHECK(!Snapshot(c).automatic_brake_used);
}

KM3_TEST(managed_stop_first_sends_81_and_brakes_only_after_two_new_settled_cycles) {
    MockCan bus;
    ts::Controller c(bus, {{BrakeConfig(), BrakeConfig(2)}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitManagedOutputMotion(1, false, 1, 100).ok());
    bus.sent.clear();
    KM3_REQUIRE(c.RequestManagedStop(1).ok());
    KM3_REQUIRE(c.RequestManagedStop(2).ok());
    KM3_REQUIRE(bus.sent.size() == 2);
    KM3_CHECK_EQ(bus.sent[0].data[0], 0x81);
    KM3_CHECK_EQ(bus.sent[1].data[0], 0x81);
    KM3_CHECK_EQ(c.Refresh(2, ts::RefreshKind::Safety).code(), ErrorCode::EDeviceBusy);
    Ready(c);
    KM3_CHECK(Snapshot(c).automatic_brake_pending);
    KM3_CHECK_EQ(bus.motors[0].brake, 1);
    Ready(c);
    KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
    KM3_CHECK_EQ(Snapshot(c).multi_angle_raw, 10000);
    Ready(c, 2);
    KM3_CHECK(Snapshot(c, 2).automatic_brake_pending);
    Ready(c, 2);
    KM3_CHECK(Snapshot(c, 2).automatic_brake_confirmed);
    KM3_CHECK_EQ(bus.Count(0x81), 2u);
}

KM3_TEST(managed_release_ambiguity_stops_once_without_blind_brake_write) {
    for (bool lose_ack : {false, true}) {
        MockCan bus;
        bus.motors[0].brake = 0;
        ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
        Ready(c);
        bool release_written = false;
        bus.on_send = [&](const CanFrame& f) {
            if (f.data[0] == 0x8C && f.data[1] == 1) {
                release_written = true;
                if (lose_ack)
                    bus.drop_command = 0x8C;
            } else if (f.data[0] == 0x8C && release_written) {
                bus.motors[0].brake = 0;
            }
        };
        const auto result = c.SubmitManagedOutputMotion(1, false, 1, 100);
        KM3_CHECK(!result);
        const auto state = Snapshot(c);
        KM3_CHECK(state.isolated && state.motion_active && state.automatic_brake_used);
        KM3_CHECK(!state.automatic_brake_pending && !state.automatic_brake_confirmed);
        KM3_CHECK_EQ(state.brake, ts::BrakeState::Unknown);
        KM3_CHECK_EQ(bus.Count(0x81), 1u);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
        KM3_CHECK_EQ(std::count_if(bus.sent.begin(), bus.sent.end(), [](const CanFrame& f) {
            return f.data[0] == 0x8C && f.data[1] != 0x10;
        }), 1);
        KM3_CHECK(!c.Refresh(1, ts::RefreshKind::Safety));
        KM3_REQUIRE(c.RequestManagedStop(1).ok());
        KM3_CHECK_EQ(bus.Count(0x81), 2u);
        KM3_CHECK(!Snapshot(c).automatic_brake_pending);
    }
}

KM3_TEST(managed_release_drift_rechecks_target_then_stops_and_waits_to_rebrake) {
    MockCan bus;
    bus.motors[0].brake = 0;
    ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    bus.on_send = [&](const CanFrame& f) {
        if (f.data[0] == 0x92 && bus.motors[0].brake == 1)
            bus.motors[0].angle = 9996;  // Relative max now requires 18004 raw.
    };
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, 5, 100));
    KM3_CHECK_EQ(bus.Count(0xA4), 0u);
    KM3_CHECK_EQ(bus.Count(0x81), 1u);
    KM3_CHECK(Snapshot(c).automatic_brake_pending);
    Ready(c);
    KM3_CHECK_EQ(bus.motors[0].brake, 1);
    Ready(c);
    KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
    KM3_CHECK_EQ(Snapshot(c).cumulative_raw, 0u);
}

KM3_TEST(managed_arrival_timeout_stops_and_rebrakes_but_never_reports_move_success) {
    MockCan bus;
    ts::Controller c(bus, {{BrakeConfig()}, ts::RxOriginPolicy::NoLocalTxReception}, Clock);
    Ready(c);
    KM3_REQUIRE(c.SubmitManagedOutputMotion(1, false, 1, 100).ok());
    const auto before = bus.sent.size();
    now_us += 5100000;  // > 5s margin plus 36 degrees at 3600 dps.
    Ready(c);
    KM3_REQUIRE(bus.sent.size() > before);
    KM3_CHECK_EQ(bus.sent[before].data[0], 0x81);
    KM3_CHECK(Snapshot(c).automatic_brake_pending);
    Ready(c);
    const auto state = Snapshot(c);
    KM3_CHECK(state.automatic_brake_confirmed && !state.automatic_brake_pending);
    KM3_CHECK_EQ(state.last_error, ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(bus.Count(0x81), 1u);
    KM3_CHECK(!c.SubmitManagedOutputMotion(1, false, 1, 100));
}

KM3_TEST(managed_idle_peers_receive_four_real_fresh_samples_without_control_writes) {
    now_us = 1000000;
    MockCan bus;
    ts::Controller c(
        bus,
        {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)}, ts::RxOriginPolicy::NoLocalTxReception},
        Clock);
    for (const auto id : {1, 3, 4}) Ready(c, id);
    const auto initial = now_us;
    KM3_REQUIRE(c.SubmitManagedOutputMotion(1, false, 1, 100).ok());
    bus.sent.clear();
    constexpr std::array<std::uint8_t, 4> commands{0x9A, 0x9C, 0x8C, 0x92};
    for (unsigned cycle = 0; cycle < 160; ++cycle) {
        now_us += 20000;  // 3.2s: default 1s sample age is not expanded.
        Ready(c);
        const std::uint8_t peer = cycle % 2 ? 4 : 3;
        const std::uint8_t field = (cycle / 2) % 4;
        const auto before = bus.sent.size();
        KM3_REQUIRE(c.RefreshPeerSample(peer, field).ok());
        KM3_CHECK_EQ(bus.sent.size(), before + 1);
        KM3_CHECK_EQ(bus.sent.back().id, 0x140u + peer);
        KM3_CHECK_EQ(bus.sent.back().data[0], commands[field]);
        if (field == 2)
            KM3_CHECK_EQ(bus.sent.back().data[1], 0x10);
        // One optional read per new active Safety cycle, even another peer.
        KM3_CHECK_EQ(c.RefreshPeerSample(peer == 3 ? 4 : 3, field).code(), ErrorCode::EDeviceBusy);
        KM3_CHECK_EQ(bus.sent.size(), before + 1);
        const auto generic_before = bus.sent.size();
        KM3_CHECK_EQ(c.Refresh(peer, ts::RefreshKind::Safety).code(), ErrorCode::EDeviceBusy);
        KM3_CHECK_EQ(bus.sent.size(), generic_before);
    }
    for (const auto id : {1, 3, 4}) {
        const auto state = Snapshot(c, id);
        for (const auto* sample : {&state.status1_sample, &state.status2_sample,
                                   &state.brake_sample, &state.multi_angle_sample}) {
            KM3_CHECK(sample->valid);
            KM3_CHECK(sample->received_mono_us > initial);
            KM3_CHECK(now_us - sample->received_mono_us <= 1000000);
        }
    }
    KM3_CHECK(Snapshot(c).motion_active);
    for (const auto& frame : bus.sent)
        KM3_CHECK(frame.data[0] == 0x9A || frame.data[0] == 0x9C || frame.data[0] == 0x92 ||
                  (frame.data[0] == 0x8C && frame.data[1] == 0x10));
    KM3_REQUIRE(c.RequestManagedStop(1).ok());
    Ready(c);
    const auto before = bus.sent.size();
    KM3_CHECK_EQ(c.RefreshPeerSample(3, 0).code(), ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bus.sent.size(), before);
    Ready(c);
    KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
    KM3_CHECK_EQ(bus.Count(0x81), 1u);
}

KM3_TEST(lost_idle_peer_does_not_starve_active_or_other_peer_or_mask_active_fault) {
    for (bool active_fault : {false, true}) {
        now_us = 1000000;
        MockCan bus;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         Clock);
        for (const auto id : {1, 3, 4}) Ready(c, id);
        KM3_REQUIRE(c.SubmitManagedOutputMotion(1, false, 1, 100).ok());
        Ready(c);
        bus.sent.clear();
        const auto retained = Snapshot(c, 3).status1_sample.received_mono_us;
        bus.drop_command = 0x9A;
        KM3_CHECK_EQ(c.RefreshPeerSample(3, 0).code(), ErrorCode::ECommandTimeout);
        bus.drop_command = -1;
        const auto lost = Snapshot(c, 3);
        KM3_CHECK(lost.isolated);
        KM3_CHECK(!lost.status1_sample.valid && !lost.status2_sample.valid &&
                  !lost.brake_sample.valid && !lost.multi_angle_sample.valid);
        KM3_CHECK_EQ(lost.status1_sample.received_mono_us, retained);
        KM3_CHECK_EQ(bus.Count(0x81), 0u);
        const auto before = bus.sent.size();
        KM3_CHECK(!c.RefreshPeerSample(3, 0));
        KM3_CHECK_EQ(bus.sent.size(), before);
        Ready(c);
        KM3_REQUIRE(c.RefreshPeerSample(4, 0).ok());
        KM3_CHECK(Snapshot(c).motion_active);
        KM3_CHECK_EQ(bus.Count(0x81), 0u);
        if (active_fault) {
            bus.motors[0].error = 1;
            KM3_CHECK(!c.Refresh(1, ts::RefreshKind::Safety));
            KM3_CHECK(Snapshot(c).isolated);
            KM3_CHECK_EQ(bus.Count(0x81), 1u);
        } else {
            KM3_REQUIRE(c.RequestManagedStop(1).ok());
            Ready(c);
            Ready(c);
            KM3_CHECK(Snapshot(c).automatic_brake_confirmed);
            KM3_CHECK_EQ(bus.Count(0x81), 1u);
        }
    }
}

KM3_TEST(idle_peer_error_bits_do_not_mask_temperature_shared_stop) {
    for (const int temperature : {80, 31}) {  // absolute limit and >10C jump
        now_us = 1000000;
        MockCan bus;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         Clock);
        for (const auto id : {1, 3, 4}) Ready(c, id);
        KM3_REQUIRE(c.SubmitManagedOutputMotion(1, false, 1, 100).ok());
        Ready(c);
        bus.sent.clear();
        bus.motors[2].error = 1;
        bus.motors[2].temperature = temperature;
        KM3_CHECK_EQ(c.RefreshPeerSample(3, 0).code(), ErrorCode::EDeviceError);
        KM3_CHECK_EQ(bus.Count(0x81), 1u);
        const auto peer = Snapshot(c, 3);
        KM3_CHECK_EQ(peer.status1.error, 1);
        KM3_CHECK_EQ(peer.status1.temperature_c, temperature);
        KM3_CHECK(peer.isolated);
        KM3_CHECK_EQ(peer.abort_reason, temperature == 80 ? ts::AbortReason::Overtemperature
                                                          : ts::AbortReason::TemperatureJump);
        KM3_CHECK(Snapshot(c).isolated);
        KM3_REQUIRE(bus.sent.size() == 2);
        KM3_CHECK_EQ(bus.sent[0].id, 0x143u);
        KM3_CHECK_EQ(bus.sent[0].data[0], 0x9A);
        KM3_CHECK_EQ(bus.sent[1].id, 0x141u);
        KM3_CHECK_EQ(bus.sent[1].data[0], 0x81);
    }
}

KM3_TEST(regressive_idle_peer_receive_clock_is_shared_failure_not_missing_peer) {
    for (const bool zero_epoch : {false, true}) {
        now_us = 1000000;
        MockCan bus;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         Clock);
        for (const auto id : {1, 3, 4}) Ready(c, id);
        KM3_REQUIRE(c.SubmitManagedOutputMotion(1, false, 1, 100).ok());
        Ready(c);
        const auto old = Snapshot(c, 3).status1_sample;
        bus.motors[2].temperature = 21;  // Distinct reply bytes must not replace last-good.
        bus.sent.clear();
        bool changed = false;
        bus.before_receive = [&] {
            if (!changed) {
                changed = true;
                now_us = zero_epoch ? 0 : old.received_mono_us - 1000;
            }
        };
        KM3_CHECK(!c.RefreshPeerSample(3, 0));
        KM3_CHECK_EQ(c.PeerTimeoutNodeMask(), 0u);
        KM3_CHECK_EQ(bus.Count(0x81), 1u);
        KM3_CHECK(Snapshot(c).isolated);
        const auto peer = Snapshot(c, 3);
        KM3_CHECK(peer.isolated && !peer.status1_sample.valid);
        KM3_CHECK_EQ(peer.status1_sample.received_mono_us, old.received_mono_us);
        KM3_CHECK_EQ(peer.status1_sample.raw.data, old.raw.data);
        KM3_REQUIRE(bus.sent.size() == 2);
        KM3_CHECK_EQ(bus.sent[0].id, 0x143u);
        KM3_CHECK_EQ(bus.sent[0].data[0], 0x9A);
        KM3_CHECK_EQ(bus.sent[1].id, 0x141u);
        KM3_CHECK_EQ(bus.sent[1].data[0], 0x81);
    }
}

namespace {
std::uint64_t ReleaseWallClock() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::vector<ts::ManagedGroupTarget> ThreeReleaseTargets() {
    return {{1, false, 0.2, 10, 720.L}, {3, false, 0.2, 10, 720.L}, {4, false, 0.2, 10, 720.L}};
}
}  // namespace

KM3_TEST(group_release_interleaves_first_observations_before_second_stability_round) {
    for (const bool middle_already_released : {false, true}) {
        MockCan bus;
        for (const auto id : {1, 3, 4})
            bus.motors[id - 1].brake = id == 3 && middle_already_released ? 1 : 0;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         ReleaseWallClock);
        for (const auto id : {1, 3, 4}) Ready(c, id);
        bus.sent.clear();
        std::array<bool, 32> released{}, ack{}, readback{};
        std::array<unsigned, 32> safety_count{};
        std::array<std::uint64_t, 32> release_time{}, first_time{}, second_time{};
        unsigned releases = 0;
        const unsigned expected_releases = middle_already_released ? 2 : 3;
        bool early_second_cycle = false, missing_ack_or_readback = false;
        bus.before_receive = [&] {
            if (bus.queued.empty() || bus.sent.empty())
                return;
            const auto& request = bus.sent.back();
            const auto index = request.id - 0x141;
            if (request.data[0] == 0x8C && request.data[1] == 1)
                ack[index] = true;
            if (request.data[0] == 0x8C && request.data[1] == 0x10 && released[index]) {
                missing_ack_or_readback |= !ack[index];
                readback[index] = true;
            }
        };
        bus.on_send = [&](const CanFrame& frame) {
            const auto index = frame.id - 0x141;
            if (frame.data[0] == 0x8C && frame.data[1] == 1) {
                ++releases;
                released[index] = true;
                release_time[index] = ReleaseWallClock();
            }
            if (frame.data[0] == 0x9A && released[index]) {
                missing_ack_or_readback |= !ack[index] || !readback[index];
                const auto count = ++safety_count[index];
                if (count == 1)
                    first_time[index] = ReleaseWallClock();
                if (count == 2) {
                    second_time[index] = ReleaseWallClock();
                    early_second_cycle |= releases != expected_releases;
                }
            }
        };
        KM3_REQUIRE(c.SubmitManagedGroupMotionMany(ThreeReleaseTargets()).ok());
        KM3_CHECK_EQ(releases, expected_releases);
        KM3_CHECK(!missing_ack_or_readback);
        // Deterministic behavioral assertion: no latency threshold is needed.
        // Old serialized ObserveRelease reaches ID1's second cycle before it
        // even attempts either later axis's release.
        KM3_CHECK(!early_second_cycle);
        for (const auto id : {1, 3, 4}) {
            const auto index = id - 1;
            if (id == 3 && middle_already_released) {
                KM3_CHECK_EQ(Writes(bus, 0x8C, 1, id), 0u);
                continue;
            }
            KM3_CHECK_EQ(Writes(bus, 0x8C, 1, id), 1u);
            KM3_CHECK(safety_count[index] >= 3);  // two release + final preflight
            KM3_CHECK(first_time[index] >= release_time[index]);
            KM3_CHECK(second_time[index] > first_time[index]);
        }
        const auto first_a4 = std::find_if(bus.sent.begin(), bus.sent.end(),
                                           [](const auto& frame) { return frame.data[0] == 0xA4; });
        KM3_REQUIRE(first_a4 != bus.sent.end());
        KM3_REQUIRE(std::distance(bus.sent.begin(), first_a4) >= 12);
        auto last_preflight = first_a4 - 12;
        for (const auto id : {1, 3, 4})
            for (const auto command : {0x9A, 0x9C, 0x8C, 0x92}) {
                KM3_CHECK_EQ(last_preflight->id, 0x140u + id);
                KM3_CHECK_EQ(last_preflight->data[0], command);
                if (command == 0x8C)
                    KM3_CHECK_EQ(last_preflight->data[1], 0x10);
                ++last_preflight;
            }
        KM3_CHECK_EQ(bus.Count(0xA4), 3u);
        KM3_CHECK_EQ(bus.Count(0x81), 0u);
        std::cout << "group release mixed=" << middle_already_released
                  << " attempt spread us=" << release_time[3] - release_time[0]
                  << " first-to-second ID1 us=" << second_time[0] - first_time[0] << '\n';
    }
}

KM3_TEST(group_release_failure_stops_all_without_more_release_or_blind_reapply) {
    // Failure occurs at ID3, after ID1 has received its first observation.
    for (const unsigned mode : {0u, 1u, 2u, 3u}) {
        MockCan bus;
        for (const auto id : {1, 3, 4}) bus.motors[id - 1].brake = 0;
        auto one = BrakeConfig(1), three = BrakeConfig(3), four = BrakeConfig(4);
        one.reply_timeout = three.reply_timeout = four.reply_timeout = std::chrono::milliseconds(5);
        ts::Controller c(bus, {{one, three, four}, ts::RxOriginPolicy::NoLocalTxReception},
                         ReleaseWallClock);
        for (const auto id : {1, 3, 4}) Ready(c, id);
        bus.sent.clear();
        bool released_three = false, injected = false;
        bus.on_send = [&](const CanFrame& frame) {
            if (frame.id == 0x143 && frame.data[0] == 0x8C && frame.data[1] == 1) {
                released_three = true;
                if (mode == 0) {  // ACK loss
                    bus.drop_command = 0x8C;
                    injected = true;
                }
            }
            if (released_three && frame.id == 0x143 && frame.data[0] == 0x8C &&
                frame.data[1] == 0x10 && mode == 1) {
                bus.motors[2].brake = 0;  // Independent read contradicts write ACK.
                injected = true;
            }
            if (released_three && frame.id == 0x143 && frame.data[0] == 0x9A) {
                if (mode == 2)
                    bus.drop_command = 0x9A;
                if (mode == 3)
                    bus.motors[2].error = 1;
                injected |= mode >= 2;
            }
        };
        KM3_CHECK(!c.SubmitManagedGroupMotionMany(ThreeReleaseTargets()));
        KM3_CHECK(injected);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
        for (const auto id : {1, 3, 4}) {
            KM3_CHECK_EQ(Writes(bus, 0x81, 0, id), 1u);
            KM3_CHECK_EQ(Writes(bus, 0x8C, 0, id), 0u);
        }
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 4), 0u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 3), 1u);
    }
}

KM3_TEST(group_release_rechecks_steady_member_while_trailing_peer_settles_and_late_drift) {
    for (const bool earlier_fault : {false, true}) {
        MockCan bus;
        for (const auto id : {1, 3, 4}) bus.motors[id - 1].brake = 0;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         ReleaseWallClock);
        for (const auto id : {1, 3, 4}) Ready(c, id);
        bus.sent.clear();
        bool released_four = false, injected = false, earlier_rechecked = false;
        unsigned trailing_positions = 0;
        bus.on_send = [&](const CanFrame& frame) {
            if (frame.id == 0x144 && frame.data[0] == 0x8C && frame.data[1] == 1) {
                released_four = true;
                if (earlier_fault)
                    bus.motors[3].speed = 21;  // tolerated transient, not settled
            }
            if (released_four && frame.id == 0x144 && frame.data[0] == 0x92) {
                ++trailing_positions;
                if (earlier_fault && trailing_positions == 1) {
                    bus.motors[0].error = 1;
                    injected = true;
                }
                if (!earlier_fault && trailing_positions == 2) {
                    bus.motors[3].angle += 101;  // outside unchanged 100raw gate
                    injected = true;
                }
            }
            if (earlier_fault && injected && frame.id == 0x141 && frame.data[0] == 0x9A)
                earlier_rechecked = true;
        };
        KM3_CHECK(!c.SubmitManagedGroupMotionMany(ThreeReleaseTargets()));
        KM3_CHECK(injected);
        if (earlier_fault)
            KM3_CHECK(earlier_rechecked);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
        for (const auto id : {1, 3, 4}) {
            KM3_CHECK_EQ(Writes(bus, 0x81, 0, id), 1u);
            KM3_CHECK_EQ(Writes(bus, 0x8C, 0, id), 0u);
            KM3_CHECK_EQ(Writes(bus, 0x8C, 1, id), 1u);
        }
    }
}

KM3_TEST(group_release_transient_polling_is_bounded_without_any_motion) {
    MockCan bus;
    for (const auto id : {1, 3, 4})
        bus.motors[id - 1].brake = 0;
    ts::Controller c(
        bus,
        {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)}, ts::RxOriginPolicy::NoLocalTxReception},
        ReleaseWallClock);
    for (const auto id : {1, 3, 4}) Ready(c, id);
    bus.sent.clear();
    std::array<bool, 32> released{};
    std::array<unsigned, 32> cycles{};
    bus.on_send = [&](const CanFrame& frame) {
        const auto index = frame.id - 0x141;
        if (frame.data[0] == 0x8C && frame.data[1] == 1) {
            released[index] = true;
            if (frame.id == 0x144)
                bus.motors[3].speed = 21;  // Never settles; stays below transient cap50.
        }
        if (released[index] && frame.data[0] == 0x9A)
            ++cycles[index];
    };
    KM3_CHECK(!c.SubmitManagedGroupMotionMany(ThreeReleaseTargets()));
    KM3_CHECK_EQ(bus.Count(0xA4), 0u);
    for (const auto id : {1, 3, 4}) {
        KM3_CHECK(cycles[id - 1] >= 2 && cycles[id - 1] <= 5);
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, id), 1u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, id), 1u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, id), 0u);
    }
}

KM3_TEST(group_release_mild_sag_blocks_later_releases_until_two_stationary_observations) {
    MockCan bus;
    for (const auto id : {1, 3, 4})
        bus.motors[id - 1].brake = 0;
    ts::Controller c(bus,
                     {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                      ts::RxOriginPolicy::NoLocalTxReception}, ReleaseWallClock);
    for (const auto id : {1, 3, 4})
        Ready(c, id);
    bus.sent.clear();
    bool first_released = false, unsafe_next_release = false;
    unsigned cycles = 0, stationary_cycles = 0;
    bus.on_send = [&](const CanFrame& frame) {
        if (frame.id == 0x141 && frame.data[0] == 0x8C && frame.data[1] == 1)
            first_released = true;
        if (first_released && frame.id == 0x141 && frame.data[0] == 0x9A)
            ++cycles;
        if (first_released && frame.id == 0x141 && frame.data[0] == 0x9C) {
            bus.motors[0].speed = cycles <= 2 ? 25 : 0;
            if (cycles > 2)
                ++stationary_cycles;
        }
        if (frame.id != 0x141 && frame.data[0] == 0x8C && frame.data[1] == 1)
            unsafe_next_release |= stationary_cycles < 2;
    };
    KM3_REQUIRE(c.SubmitManagedGroupMotionMany(ThreeReleaseTargets()).ok());
    KM3_CHECK(!unsafe_next_release);
    KM3_CHECK_EQ(bus.Count(0xA4), 3u);
    for (const auto id : {1, 3, 4}) KM3_CHECK_EQ(Writes(bus, 0x8C, 1, id), 1u);
}

namespace {
thread_local int release_clock_countdown = 0;
thread_local std::int64_t release_clock_shift = 0, release_clock_pending_shift = 0;
std::uint64_t ReleaseFaultClock() noexcept {
    if (release_clock_countdown && --release_clock_countdown == 0)
        release_clock_shift = release_clock_pending_shift;
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(ReleaseWallClock()) +
                                       release_clock_shift);
}
}  // namespace

KM3_TEST(group_release_clock_failure_after_peer_safety_stops_before_trailing_release) {
    for (const bool backwards : {false, true}) {
        release_clock_countdown = 0;
        release_clock_shift = 0;
        MockCan bus;
        for (const auto id : {1, 3, 4}) bus.motors[id - 1].brake = 0;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         ReleaseFaultClock);
        for (const auto id : {1, 3, 4}) Ready(c, id);
        bus.sent.clear();
        bool first_released = false, third_released = false, armed = false;
        unsigned first_cycles = 0;
        bus.on_send = [&](const CanFrame& frame) {
            if (frame.id == 0x141 && frame.data[0] == 0x8C && frame.data[1] == 1)
                first_released = true;
            if (first_released && frame.id == 0x141 && frame.data[0] == 0x9A)
                ++first_cycles;
            if (first_released && frame.id == 0x141 && frame.data[0] == 0x9C)
                bus.motors[0].speed = first_cycles <= 2 ? 25 : 0;
            if (frame.id == 0x143 && frame.data[0] == 0x8C && frame.data[1] == 1)
                third_released = true;
        };
        bus.before_receive = [&] {
            if (armed || !third_released || bus.sent.back().id != 0x143 ||
                bus.sent.back().data[0] != 0x92)
                return;
            armed = true;
            // Transact's after_receive and Accept's timestamp remain in the
            // original epoch. The next boundary check sees the clock change,
            // after a whole peer Safety was accepted, before another release.
            release_clock_pending_shift = backwards ? -1000000 : 900000;
            release_clock_countdown = 3;
        };
        KM3_CHECK(!c.SubmitManagedGroupMotionMany(ThreeReleaseTargets()));
        KM3_CHECK(armed && release_clock_countdown == 0);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 4), 0u);
        for (const auto id : {1, 3, 4}) {
            KM3_CHECK_EQ(Writes(bus, 0x81, 0, id), 1u);
            KM3_CHECK_EQ(Writes(bus, 0x8C, 0, id), 0u);
        }
        release_clock_shift = 0;
    }
}

KM3_TEST(group_release_qualified_low_speed_position_step_blocks_trailing_release) {
    MockCan bus;
    for (const auto id : {1, 3, 4})
        bus.motors[id - 1].brake = 0;
    auto one = BrakeConfig(1);
    one.arrival_tolerance_raw = 1;
    ts::Controller c(bus,
                     {{one, BrakeConfig(3), BrakeConfig(4)},
                      ts::RxOriginPolicy::NoLocalTxReception}, ReleaseWallClock);
    for (const auto id : {1, 3, 4})
        Ready(c, id);
    bus.sent.clear();
    bool released_one = false, released_three = false, delayed_ack = false;
    bool shifted = false, shifted_reply_observed = false;
    unsigned first_positions = 0, third_status_cycles = 0;
    std::array<std::uint64_t, 2> stationary_position_times{};
    bus.on_send = [&](const CanFrame& frame) {
        if (frame.id == 0x141 && frame.data[0] == 0x8C && frame.data[1] == 1)
            released_one = true;
        if (frame.id == 0x143 && frame.data[0] == 0x8C && frame.data[1] == 1)
            released_three = true;
        if (released_three && frame.id == 0x143 && frame.data[0] == 0x9A)
            ++third_status_cycles;
        if (released_three && frame.id == 0x143 && frame.data[0] == 0x9C)
            // Keep ID3 blocking through its first observation; this forces a
            // shared recheck of already-qualified ID1 before ID4 can release.
            bus.motors[2].speed = third_status_cycles == 1 ? 25 : 0;
        if (released_one && frame.id == 0x141 && frame.data[0] == 0x92) {
            ++first_positions;
            if (first_positions == 3) {
                // First two samples have identical position and zero speed.
                // The third stays inside the100raw transient envelope, but
                // exceeds this node's unchanged1raw arrival/stability bound.
                bus.motors[0].angle += 10;
                shifted = true;
            }
        }
    };
    bus.before_receive = [&] {
        const auto& request = bus.sent.back();
        if (!delayed_ack && request.id == 0x143 && request.data[0] == 0x8C &&
            request.data[1] == 1) {
            delayed_ack = true;
            // Makes ID1 due before ID4 admission, without stretching an
            // individual transaction beyond its original200ms reply limit.
            std::this_thread::sleep_for(std::chrono::milliseconds(70));
        }
        if (released_one && request.id == 0x141 && request.data[0] == 0x92 && !bus.queued.empty()) {
            if (first_positions <= 2)
                stationary_position_times[first_positions - 1] = ReleaseWallClock();
            if (first_positions == 3) {
                const auto& reply = bus.queued.front();
                shifted_reply_observed = reply.id == 0x141 && reply.data[0] == 0x92 &&
                                         reply.data[1] == (10010 & 0xFF) &&
                                         reply.data[2] == (10010 >> 8);
            }
        }
    };
    KM3_CHECK(!c.SubmitManagedGroupMotionMany(ThreeReleaseTargets()));
    KM3_CHECK(delayed_ack);
    KM3_CHECK(first_positions >= 3);
    KM3_CHECK(stationary_position_times[0] > 0);
    KM3_CHECK(stationary_position_times[1] > stationary_position_times[0]);
    KM3_CHECK(shifted && shifted_reply_observed);
    KM3_CHECK_EQ(Snapshot(c, 1).multi_angle_raw, 10010);
    KM3_CHECK_EQ(bus.motors[0].speed, 0);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 1, 4), 0u);
    KM3_CHECK_EQ(bus.Count(0xA4), 0u);
    for (const auto id : {1, 3, 4}) {
        KM3_CHECK_EQ(Writes(bus, 0x81, 0, id), 1u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, id), 0u);
    }
}

namespace {
// Preserve a behavioral red run against the frozen old header: only this
// test adapter selects the new explicit flag when that overload exists.
template <class ControllerT>
auto AlignedGroupStop(ControllerT& controller, int)
    -> decltype(controller.RequestManagedGroupStop(0xD, true)) {
    return controller.RequestManagedGroupStop(0xD, true);
}
template <class ControllerT>
Status AlignedGroupStop(ControllerT& controller, long) {
    return controller.RequestManagedGroupStop(0xD);
}
void StartThreeStopAxes(ts::Controller& controller, MockCan& bus, bool first_held = false) {
    for (const auto id : {1, 3, 4}) Ready(controller, id);
    KM3_REQUIRE(controller.SubmitManagedGroupMotionMany(ThreeReleaseTargets()).ok());
    if (first_held) {
        bus.motors[0].angle = 10720;
        Ready(controller, 1);
        Ready(controller, 1);
        KM3_REQUIRE(Snapshot(controller, 1).automatic_brake_confirmed);
    }
    bus.sent.clear();
    KM3_REQUIRE(AlignedGroupStop(controller, 0).ok());
    // STOP is its own immediate first pass, never waiting for coordination.
    KM3_REQUIRE(bus.sent.size() == 3);
    constexpr std::array<unsigned, 3> stop_ids{1, 3, 4};
    for (std::size_t i = 0; i < 3; ++i) {
        KM3_CHECK_EQ(bus.sent[i].id, 0x140u + stop_ids[i]);
        KM3_CHECK_EQ(bus.sent[i].data[0], 0x81);
    }
}
unsigned GroupApplyCount(const MockCan& bus) {
    return static_cast<unsigned>(Writes(bus, 0x8C, 0, 1) + Writes(bus, 0x8C, 0, 3) +
                                 Writes(bus, 0x8C, 0, 4));
}
}  // namespace

KM3_TEST(manual_group_stop_waits_for_early_axis_then_applies_independent_readbacks_in_cluster) {
    now_us = 1000000;
    MockCan bus;
    ts::Controller c(
        bus,
        {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)}, ts::RxOriginPolicy::NoLocalTxReception},
        Clock);
    StartThreeStopAxes(c, bus);
    // Matches the field mismatch: ID3 settles one whole sweep before1/4.
    bus.motors[0].speed = bus.motors[3].speed = 25;
    Ready(c, 1);
    Ready(c, 3);
    Ready(c, 4);
    bus.motors[0].speed = bus.motors[3].speed = 0;
    Ready(c, 1);
    Ready(c, 3);
    Ready(c, 4);
    KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
    KM3_CHECK(!Snapshot(c, 3).automatic_brake_confirmed);
    KM3_CHECK(Snapshot(c, 3).automatic_brake_pending);
    Ready(c, 1);
    KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
    Ready(c, 3);
    KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
    Ready(c, 4);
    KM3_REQUIRE(bus.sent.size() >= 6);
    auto frame = bus.sent.end() - 6;
    for (const auto id : {1, 3, 4}) {
        KM3_CHECK_EQ(frame->id, 0x140u + id);
        KM3_CHECK_EQ(frame->data[0], 0x8C);
        KM3_CHECK_EQ(frame->data[1], 0);
        ++frame;
        KM3_CHECK_EQ(frame->id, 0x140u + id);
        KM3_CHECK_EQ(frame->data[0], 0x8C);
        KM3_CHECK_EQ(frame->data[1], 0x10);
        ++frame;
        const auto state = Snapshot(c, id);
        KM3_CHECK(!state.motion_active && !state.automatic_brake_pending);
        KM3_CHECK(state.automatic_brake_confirmed && state.brake == ts::BrakeState::Applied);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, id), 1u);
    }
    KM3_CHECK_EQ(c.ManagedGroupMask(), 0u);
    KM3_CHECK_EQ(bus.Count(0xA4), 0u);
}

KM3_TEST(manual_group_stop_withdraws_stale_or_moving_early_readiness_until_two_new_cycles) {
    for (const bool stale : {false, true}) {
        now_us = 1000000;
        MockCan bus;
        auto three = BrakeConfig(3);
        if (stale)
            three.max_preflight_age = std::chrono::milliseconds(10);
        ts::Controller c(
            bus, {{BrakeConfig(1), three, BrakeConfig(4)}, ts::RxOriginPolicy::NoLocalTxReception},
            Clock);
        StartThreeStopAxes(c, bus);
        Ready(c, 3);
        Ready(c, 3);
        KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
        if (stale) {
            now_us += 11000;
            KM3_CHECK(!Snapshot(c, 3).multi_angle_sample.valid);
        } else {
            bus.motors[2].speed = 25;
            Ready(c, 3);
            bus.motors[2].speed = 0;
        }
        Ready(c, 1);
        Ready(c, 4);
        Ready(c, 1);
        Ready(c, 4);
        KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
        Ready(c, 3);
        KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
        Ready(c, 3);
        KM3_CHECK_EQ(GroupApplyCount(bus), 3u);
        for (const auto id : {1, 3, 4}) KM3_CHECK(Snapshot(c, id).automatic_brake_confirmed);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
    }
}

KM3_TEST(manual_group_stop_grace_expires_to_independent_holds_without_reapply) {
    for (const bool first_held : {false, true}) {
        now_us = 1000000;
        MockCan bus;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         Clock);
        StartThreeStopAxes(c, bus, first_held);
        if (!first_held)
            bus.motors[0].speed = 25;
        bus.motors[3].speed = 25;
        Ready(c, 1);
        Ready(c, 3);
        Ready(c, 4);
        Ready(c, 3);
        KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
        now_us += 251000;  // Fixed grace; much less than unchanged1s freshness.
        Ready(c, 3);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 3), 1u);
        KM3_CHECK(Snapshot(c, 3).automatic_brake_confirmed);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 1), 0u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 4), 0u);
        bus.motors[0].speed = bus.motors[3].speed = 0;
        Ready(c, 1);
        Ready(c, 4);
        Ready(c, 1);
        Ready(c, 4);
        for (const auto id : {1, 3, 4}) {
            KM3_CHECK(Snapshot(c, id).automatic_brake_confirmed);
            KM3_CHECK_EQ(Writes(bus, 0x8C, 0, id), id == 1 && first_held ? 0u : 1u);
        }
        KM3_CHECK_EQ(c.ManagedGroupMask(), 0u);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
    }
}

KM3_TEST(manual_group_stop_bad_apply_receipt_falls_back_without_retry_or_reapplying_held_axis) {
    for (const bool lose_ack : {false, true}) {
        now_us = 1000000;
        MockCan bus;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         Clock);
        StartThreeStopAxes(c, bus);
        bool attempted_three = false;
        bus.on_send = [&](const CanFrame& frame) {
            if (frame.id == 0x143 && frame.data[0] == 0x8C && frame.data[1] == 0) {
                attempted_three = true;
                if (lose_ack)
                    bus.drop_command = 0x8C;
            }
            if (attempted_three && !lose_ack && frame.id == 0x143 && frame.data[0] == 0x8C &&
                frame.data[1] == 0x10)
                bus.motors[2].brake = 1;
        };
        Ready(c, 1);
        Ready(c, 3);
        Ready(c, 4);
        Ready(c, 1);
        Ready(c, 3);
        KM3_CHECK(!c.Refresh(4, ts::RefreshKind::Safety));
        KM3_CHECK(attempted_three);
        KM3_CHECK(Snapshot(c, 1).automatic_brake_confirmed);
        KM3_CHECK(Snapshot(c, 3).isolated);
        KM3_CHECK(!Snapshot(c, 3).automatic_brake_confirmed);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 1), 1u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 3), 1u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 4), 0u);
        bus.drop_command = -1;
        Ready(c, 4);
        Ready(c, 4);
        KM3_CHECK(Snapshot(c, 4).automatic_brake_confirmed);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 4), 1u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 1), 1u);
        KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 3), 1u);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
    }
}

KM3_TEST(manual_group_stop_direct_member_duplicates_keep_original_stop_deadline) {
    for (const bool managed : {false, true}) {
        now_us = 1000000;
        MockCan bus;
        ts::Controller c(bus,
                         {{BrakeConfig(1), BrakeConfig(3), BrakeConfig(4)},
                          ts::RxOriginPolicy::NoLocalTxReception},
                         Clock);
        StartThreeStopAxes(c, bus);
        Ready(c, 3);
        Ready(c, 3);
        KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
        // Admission has consumed only a few milliseconds;4.9s is still
        // below the original5s deadline, then the next0.2s crosses it.
        now_us += 4900000;
        bus.sent.clear();
        if (managed)
            KM3_REQUIRE(c.RequestManagedStop(1).ok());
        else
            KM3_REQUIRE(c.RequestStop(1).ok());
        KM3_REQUIRE(bus.sent.size() == 3);
        for (const auto id : {1, 3, 4}) KM3_CHECK_EQ(Writes(bus, 0x81, 0, id), 1u);
        KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
        now_us += 200000;
        KM3_CHECK_EQ(c.Refresh(1, ts::RefreshKind::Safety).code(), ErrorCode::ECommandTimeout);
        KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
        KM3_CHECK_EQ(bus.Count(0xA4), 0u);
        KM3_CHECK(!Snapshot(c, 3).automatic_brake_confirmed);
    }
}

KM3_TEST(manual_group_stop_unrelated_stop_does_not_erase_early_member_readiness) {
    now_us = 1000000;
    MockCan bus;
    ts::Controller c(bus,
                     {{BrakeConfig(1), BrakeConfig(2), BrakeConfig(3), BrakeConfig(4)},
                      ts::RxOriginPolicy::NoLocalTxReception},
                     Clock);
    StartThreeStopAxes(c, bus);
    Ready(c, 3);
    Ready(c, 3);
    KM3_CHECK_EQ(GroupApplyCount(bus), 0u);
    const auto before = bus.sent.size();
    KM3_REQUIRE(c.RequestStop(2).ok());
    KM3_REQUIRE(bus.sent.size() == before + 1);
    KM3_CHECK_EQ(bus.sent.back().id, 0x142u);
    KM3_CHECK_EQ(bus.sent.back().data[0], 0x81);
    // No third ID3 refresh: its existing independent stable pair remains valid.
    Ready(c, 1);
    Ready(c, 4);
    Ready(c, 1);
    Ready(c, 4);
    KM3_CHECK_EQ(GroupApplyCount(bus), 3u);
    for (const auto id : {1, 3, 4}) KM3_CHECK(Snapshot(c, id).automatic_brake_confirmed);
    KM3_CHECK_EQ(Writes(bus, 0x8C, 0, 2), 0u);
    KM3_CHECK_EQ(bus.Count(0xA4), 0u);
}
