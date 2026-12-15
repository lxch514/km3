#include "p65max_s_driver.hpp"
#include "test_harness.hpp"
#include <chrono>
#include <deque>
#include <limits>
#include <thread>
#include <vector>
using namespace km3;
using namespace km3::drivers::p65max_s;
namespace {
CanFrame Reply(std::uint16_t msgid = 0, double pos = 0, std::uint8_t status = 0,
               double velocity = 0, double torque = 0);
struct FakeHardware {
    std::uint16_t last_normal_msgid = 0xFFF7;
    bool enabled = false;
    double position_rad = .7;
};
class FakeCan : public ICanDevice {
public:
    FakeHardware* hardware = nullptr;  // Persists across Controller reconstruction.
    std::vector<CanFrame> sent;
    std::deque<CanFrame> rx;
    bool fail_send = false;
    bool fd_capable = true;
    ErrorCode receive_error = ErrorCode::Ok;
    std::atomic<bool>* cancel_on_receive = nullptr;
    unsigned cancel_poll = 0;
    unsigned polls = 0;
    enum class Barrier { None, EmptyReceive, EnableSend, ZeroSend };
    Barrier barrier = Barrier::None;
    std::atomic<bool> barrier_entered{false}, release_barrier{false};
    const std::string& LogicalName() const noexcept override { return name_; }
    Status Open() noexcept override { return Status::Ok(); }
    Status Close() noexcept override { return Status::Ok(); }
    bool IsOpen() const noexcept override { return true; }
    DeviceStatus StatusOf() const override { return {}; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {fd_capable, 1000000, true, false}; }
    Status Send(const CanFrame& frame) noexcept override {
        if (barrier == Barrier::EnableSend && frame.data[22] == 0xFF && frame.data[31] == 0xFC)
            Block();  // After Controller's final admission check, before fake wire delivery.
        if (barrier == Barrier::ZeroSend && frame.data[22] == 0xFF && frame.data[31] == 0xEF)
            Block();
        sent.push_back(frame);
        if (hardware && !fail_send) {
            if (frame.data[22] == 0xFF && frame.data[31] == 0xFC)
                hardware->enabled = true;
            else if (frame.data[22] == 0xFF && frame.data[31] == 0xFD)
                hardware->enabled = false;
            else
                hardware->last_normal_msgid =
                    static_cast<std::uint16_t>(frame.data[0] | (std::uint16_t(frame.data[1]) << 8));
            rx.push_back(Reply(hardware->last_normal_msgid, hardware->position_rad,
                               hardware->enabled ? 1 : 0));
        }
        return fail_send ? Status(ErrorCode::EDeviceError) : Status::Ok();
    }
    Result<CanFrame> Receive(int timeout) override {
        KM3_CHECK_EQ(timeout, 0);
        ++polls;
        if (cancel_on_receive && polls == cancel_poll)
            cancel_on_receive->store(true);
        if (receive_error != ErrorCode::Ok)
            return Result<CanFrame>::Err(receive_error);
        if (rx.empty()) {
            if (barrier == Barrier::EmptyReceive)
                Block();  // Before Controller's final admission check.
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        }
        auto f = rx.front();
        rx.pop_front();
        return Result<CanFrame>::Ok(f);
    }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return {}; }
    Status RecoverFromBusOff() override { return Status::Ok(); }

private:
    void Block() {
        barrier_entered = true;
        while (!release_barrier.load()) std::this_thread::yield();
    }
    std::string name_ = "usb-can-1";
};
Config Options() {
    Config c;
    c.special_reply_policy = SpecialReplyPolicy::Strict;  // Legacy strict regression matrix.
    c.feedback_speed_guard_enabled = true;  // Preserve the original guarded regressions.
    c.lift.present = true;
    c.lift.reduction_ratio = 1;
    c.lift.direction = 1;
    c.lift.deg = {true, -180, 180, 0.1};
    return c;
}
Config CompatibleOptions() {
    auto c = Options();
    c.special_reply_policy = Config{}.special_reply_policy;  // Exercise the model default.
    return c;
}
Config NoFeedbackSpeedGuardOptions() {
    auto c = CompatibleOptions();
    c.feedback_speed_guard_enabled = Config{}.feedback_speed_guard_enabled;
    return c;
}
std::uint16_t Id(const CanFrame& f) {
    return f.data[0] | (std::uint16_t(f.data[1]) << 8);
}
CanFrame Reply(std::uint16_t msgid, double pos, std::uint8_t status, double velocity,
               double torque) {
    auto cmd = Encode(3, 1, {pos, velocity, 0, 0, torque}).value();
    CanFrame f;
    f.id = 3;
    f.fd = true;
    f.dlc = 12;
    f.data[0] = msgid & 0xFF;
    f.data[1] = msgid >> 8;
    f.data[2] = cmd.data[22];
    f.data[3] = cmd.data[23];
    f.data[4] = cmd.data[24];
    f.data[5] = cmd.data[25];
    f.data[6] = cmd.data[30];
    f.data[7] = cmd.data[31];
    f.data[8] = 65;
    f.data[9] = status;
    f.data[10] = 48;
    return f;
}
void Ready(FakeCan& bus, Controller& c, std::uint64_t start = 1000, double pos = 0) {
    bus.rx.push_back(Reply(0, pos, 0));
    KM3_REQUIRE(c.Tick(start));
    KM3_REQUIRE(c.Enable(start));
    KM3_REQUIRE(c.Tick(start));
    auto id = Id(bus.sent.back());
    bus.rx.push_back(Reply(id, pos, 1));
    KM3_REQUIRE(c.Tick(start + 10000));
}
void Ack(FakeCan& bus, Controller& c, std::uint64_t now, double pos = 0, std::uint8_t status = 1) {
    bus.rx.push_back(Reply(Id(bus.sent.back()), pos, status));
    c.Tick(now);
}
}  // namespace
KM3_TEST(codec_neutral_special_and_bounds) {
    auto zero = Encode(3, 0x1234, {});
    KM3_REQUIRE(zero);
    KM3_CHECK_EQ(zero.value().id, 0U);
    KM3_CHECK_EQ(zero.value().dlc, 64);
    KM3_CHECK(zero.value().fd && zero.value().bitrate_switch);
    const std::uint8_t neutral[]{0, 128, 0, 128, 0, 0, 0, 0, 0, 128};
    for (unsigned s = 0; s < 6; ++s)
        for (unsigned i = 0; i < 10; ++i)
            KM3_CHECK_EQ(zero.value().data[2 + 10 * s + i], neutral[i]);
    for (auto special : {Special::Enable, Special::Disable, Special::MechanicalZero}) {
        auto f = EncodeSpecial(3, 2, special);
        KM3_REQUIRE(f);
        for (unsigned i = 0; i < 9; ++i) KM3_CHECK_EQ(f.value().data[22 + i], 255);
        KM3_CHECK_EQ(f.value().data[31], static_cast<std::uint8_t>(special));
        for (unsigned i = 0; i < 10; ++i) KM3_CHECK_EQ(f.value().data[2 + i], neutral[i]);
    }
    for (double scale : {-1., 0., 1.}) {
        auto f = Encode(
            3, 1,
            {scale * 12.5, scale * 65, scale > 0 ? 500. : 0., scale > 0 ? 5. : 0., scale * 100});
        KM3_REQUIRE(f);
        auto reply = Reply(1);
        std::copy(f.value().data.begin() + 22, f.value().data.begin() + 26, reply.data.begin() + 2);
        reply.data[6] = f.value().data[30];
        reply.data[7] = f.value().data[31];
        auto got = Decode(3, reply);
        KM3_REQUIRE(got);
        KM3_CHECK_EQ(got.value().position_rad, scale * 12.5);
        KM3_CHECK_EQ(got.value().velocity_rad_s, scale * 65);
        KM3_CHECK_EQ(got.value().torque_nm, scale * 100);
    }
    for (unsigned field = 0; field < 5; ++field) {
        for (double bad : {std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(), 10000.}) {
            Command cmd;
            double* fields[]{&cmd.position_rad, &cmd.velocity_rad_s, &cmd.kp, &cmd.kd,
                             &cmd.torque_nm};
            *fields[field] = bad;
            KM3_CHECK(!Encode(3, 1, cmd));
        }
    }
    KM3_CHECK(!Encode(0, 1, {}));
    KM3_CHECK(!Encode(7, 1, {}));
    KM3_CHECK(!Encode(3, 0, {}));
    KM3_CHECK(!Encode(3, 1, {0, 0, -1, 0, 0}));
    KM3_CHECK(!Encode(3, 1, {0, 0, 0, -1, 0}));
}
KM3_TEST(feedback_status_and_frame_rejection) {
    auto f = Reply(0, 0, 0xFF);
    auto got = Decode(3, f);
    KM3_REQUIRE(got);
    KM3_CHECK(got.value().Enabled());
    KM3_CHECK_EQ(got.value().FaultBits(), 0x7E);
    KM3_CHECK_EQ(got.value().temperature_c, 25);
    KM3_CHECK_EQ(got.value().voltage_v, 48);
    KM3_CHECK_EQ(got.value().msgid, 0);
    f.dlc = 11;
    KM3_CHECK(!Decode(3, f));
    f.dlc = 12;
    f.extended = true;
    KM3_CHECK(!Decode(3, f));
    f.extended = false;
    f.remote = true;
    KM3_CHECK(!Decode(3, f));
    f.remote = false;
    f.fd = false;
    KM3_CHECK(!Decode(3, f));
    f.fd = true;
    f.id = 2;
    KM3_CHECK(!Decode(3, f));
    for (unsigned b = 1; b <= 6; ++b) {
        f = Reply(0, 0, 1U << b);
        KM3_CHECK(Decode(3, f).value().FaultBits());
    }
}
KM3_TEST(anchor_native_final_stop_and_continuous_hold) {
    FakeCan b;
    Controller c(b, Options());
    KM3_REQUIRE(c.IsConfigured());
    Ready(b, c, 1000, 0.7);
    KM3_REQUIRE(b.sent.size() >= 2);  // FC + first control
    auto first = b.sent.back();
    KM3_CHECK_EQ(first.data[22], Reply(0, .7).data[2]);
    KM3_CHECK_EQ(first.data[23], Reply(0, .7).data[3]);
    auto before = c.Snapshot(11000);
    KM3_CHECK(before.holding);
    KM3_CHECK(!before.moving);
    KM3_REQUIRE(c.SetTargetDeg(before.position_deg + 1, 11000));
    Ack(b, c, 21000, .7);
    auto after = c.Snapshot(21000);
    KM3_CHECK(after.target_deg > before.target_deg);
    KM3_CHECK_EQ(after.target_deg, after.goal_deg);
    KM3_REQUIRE(c.Stop(21000));
    Ack(b, c, 31000, .702);
    KM3_CHECK(c.Snapshot(31000).holding);
    const auto count = b.sent.size();
    Ack(b, c, 41000, .702);
    KM3_CHECK(b.sent.size() > count);
    KM3_CHECK(b.sent.back().data[31] != 0xFD);
    KM3_CHECK(b.sent.back().data[26] != 0 || b.sent.back().data[27] != 0);
    KM3_CHECK(b.sent.back().data[28] != 0 || b.sent.back().data[29] != 0);
}
KM3_TEST(msgid_zero_observation_does_not_confirm_enable) {
    FakeCan b;
    Controller c(b, Options());
    b.rx.push_back(Reply());
    c.Tick(1000);
    KM3_REQUIRE(c.Enable(1000));
    c.Tick(1000);
    b.rx.push_back(Reply(0, .3, 1));
    c.Tick(11000);
    KM3_CHECK(c.Snapshot(11000).phase == driver::Phase::Sent);
    KM3_CHECK(c.Snapshot(11000).pending_msgid != 0);
    KM3_CHECK(!c.Tick(31000));
    auto s = c.Snapshot(31000);
    KM3_CHECK(s.phase == driver::Phase::Unknown);
    KM3_CHECK(s.holding);
    KM3_CHECK(s.enabled);
    KM3_CHECK(s.fresh);
    c.Tick(41000);
    KM3_CHECK_EQ(b.sent.size(), 2U);
    // Unknown enable observation must still anchor, not jump to a default zero target.
    KM3_CHECK_EQ(b.sent.back().data[22], Reply(0, .3).data[2]);
    KM3_CHECK_EQ(b.sent.back().data[23], Reply(0, .3).data[3]);
}
KM3_TEST(freshness_fault_safety_and_confirmation_gates) {
    FakeCan b;
    Controller c(b, Options());
    KM3_CHECK(!c.SetTargetDeg(1, 1000));
    KM3_CHECK(!c.Disable(1000, true, false));
    KM3_CHECK(!c.MechanicalZero(1000, true, true));
    Ready(b, c);
    KM3_CHECK(!c.MechanicalZero(11000, true, true));
    KM3_CHECK(!c.SetTargetDeg(181, 11000));
    KM3_CHECK(!c.SetTargetDeg(NAN, 11000));
    const auto n = b.sent.size();
    c.Tick(200000);
    c.Tick(210000);
    KM3_CHECK_EQ(n, b.sent.size());
    KM3_CHECK(!c.Snapshot(210000).fresh);
    KM3_CHECK(!c.SetTargetDeg(1, 210000));
    FakeCan b2;
    Controller c2(b2, Options());
    Ready(b2, c2);
    Ack(b2, c2, 21000, 0, 0x20);
    KM3_CHECK(c2.Snapshot(21000).fault);
    KM3_CHECK(!c2.SetTargetDeg(1, 21000));
    KM3_CHECK(!c2.Enable(21000));
    const auto n2 = b2.sent.size();
    c2.Tick(31000);
    KM3_CHECK_EQ(n2, b2.sent.size());
}
KM3_TEST(no_retry_single_flight_and_bounded_receive) {
    FakeCan b;
    Controller c(b, Options());
    b.fail_send = true;
    KM3_REQUIRE(c.Disable(1000, true, true));
    KM3_CHECK(!c.Tick(1000));
    c.Tick(11000);
    c.Tick(41000);
    KM3_CHECK_EQ(b.sent.size(), 1U);
    KM3_CHECK(c.Snapshot(41000).phase == driver::Phase::Unknown);
    FakeCan b2;
    Controller c2(b2, Options());
    c2.Disable(1000, true, true);
    c2.Tick(1000);
    KM3_CHECK(!c2.Disable(2000, true, true));
    c2.Tick(11000);
    KM3_CHECK_EQ(b2.sent.size(), 1U);
    b2.rx.push_back(Reply(999));
    c2.Tick(21000);
    KM3_CHECK_EQ(c2.Snapshot(21000).unmatched_count, 1U);
    KM3_CHECK(!c2.Snapshot(21000).has_feedback);
    FakeCan b3;
    Controller c3(b3, Options());
    c3.Disable(1000, true, true);
    for (unsigned i = 0; i < 40; ++i) b3.rx.push_back(Reply());
    KM3_CHECK(!c3.Tick(1000));
    KM3_CHECK_EQ(b3.polls, 32U);
    KM3_CHECK(b3.sent.empty());
    c3.Tick(2000);
    KM3_CHECK_EQ(b3.sent.size(), 1U);
}
KM3_TEST(explicit_disable_unknown_cannot_be_undone_by_stop_from_cached_enabled) {
    FakeCan bus;
    Controller c(bus, Options());
    Ready(bus, c);
    // Finish the last normal control before admitting the explicit FD.
    const auto last_normal = Id(bus.sent.back());
    bus.rx.push_back(Reply(last_normal, 0, 1));
    KM3_REQUIRE(c.Tick(12000));
    KM3_REQUIRE(c.Disable(13000, true, true));
    KM3_REQUIRE(c.Tick(13000));
    const auto after_fd = bus.sent.size();
    KM3_CHECK_EQ(bus.sent.back().data[31], 0xFD);
    bus.rx.push_back(Reply(last_normal, 0, 0));  // Field behavior: old nonzero ID, status0.
    KM3_REQUIRE(c.Tick(14000));
    KM3_CHECK(c.Snapshot(14000).enabled);  // No promotion of unmatched status to state/ACK.
    KM3_CHECK(!c.Stop(15000));             // A stop before timeout must also respect the FD intent.
    KM3_CHECK(!c.Tick(43000));
    KM3_CHECK(c.Snapshot(43000).phase == driver::Phase::Unknown);
    KM3_CHECK(c.Snapshot(43000).error == ErrorCode::ECommandTimeout);
    KM3_CHECK(!c.Stop(44000));
    KM3_CHECK(c.Snapshot(44000).phase == driver::Phase::Unknown);
    KM3_CHECK(c.Snapshot(44000).error == ErrorCode::ECommandTimeout);
    // Requeue/cancel cannot erase a previous Unknown FD admission.
    KM3_REQUIRE(c.Disable(44000, true, true));
    KM3_CHECK(!c.Stop(44000));
    KM3_CHECK(c.Snapshot(44000).phase == driver::Phase::Unknown);
    c.Tick(45000);
    KM3_CHECK_EQ(bus.sent.size(), after_fd);
    KM3_CHECK(!c.SetTargetDeg(1, 45000));
    KM3_REQUIRE(c.Enable(45000));
    KM3_CHECK(!c.Stop(45000));  // Queuing/cancelling FC is not its admission either.
    KM3_CHECK(c.Snapshot(45000).error == ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(bus.sent.size(), after_fd);
    // Only a separate explicit enable, with all original fresh/safety guards,
    // releases the barrier. A normal matching FC acknowledgment anchors HOLD.
    KM3_REQUIRE(c.Enable(45000));
    KM3_REQUIRE(c.Tick(45000));
    KM3_CHECK_EQ(bus.sent.back().data[31], 0xFC);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
    KM3_REQUIRE(c.Tick(46000));
    KM3_REQUIRE(c.Stop(47000));
    KM3_REQUIRE(c.Tick(56000));
    KM3_CHECK(bus.sent.back().data[31] != 0xFD && bus.sent.back().data[31] != 0xFC);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
    KM3_REQUIRE(c.Tick(57000));
    KM3_REQUIRE(c.Disable(58000, true, true));
    KM3_REQUIRE(c.Tick(58000));
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 0));
    KM3_REQUIRE(c.Tick(59000));
    const auto confirmed_fd = bus.sent.size();
    KM3_REQUIRE(c.Stop(60000));
    KM3_REQUIRE(c.Tick(61000));
    KM3_CHECK_EQ(bus.sent.size(), confirmed_fd);
    KM3_CHECK(c.Snapshot(61000).phase == driver::Phase::Confirmed);
    KM3_CHECK(!c.Enable(200000));  // Explicit enable still cannot bypass freshness.
    KM3_CHECK(!c.SetTargetDeg(0, 200000));
}
KM3_TEST(stop_cancels_first_unsent_disable_and_keeps_normal_hold_semantics) {
    FakeCan bus;
    Controller c(bus, Options());
    Ready(bus, c);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
    KM3_REQUIRE(c.Tick(12000));
    KM3_REQUIRE(c.Disable(13000, true, true));
    const auto before = bus.sent.size();
    KM3_REQUIRE(c.Stop(13000));  // The first FD never reached wire admission.
    KM3_REQUIRE(c.Tick(23000));
    KM3_CHECK_EQ(bus.sent.size(), before + 1);
    KM3_CHECK(bus.sent.back().data[22] != 0xFF);
    KM3_CHECK(!c.Snapshot(23000).safety_latched);
}
KM3_TEST(lift_options_software_zero_and_review_without_io) {
    FakeCan b;
    auto conf = Options();
    conf.lift.reduction_ratio = 2;
    conf.lift.direction = -1;
    Controller c(b, conf);
    Ready(b, c, 1000, .5);
    Ack(b, c, 21000, .5);
    KM3_REQUIRE(c.SetSoftwareZero(21000));
    const auto n = b.sent.size();
    auto review = c.ReviewTargetDeg(2, 21000);
    KM3_REQUIRE(review);
    KM3_CHECK(std::abs(review.value().motor_rad -
                       QuantizePositionRad(c.Snapshot(21000).feedback.position_rad - DegToRad(2))
                           .value()) < 1e-10);
    KM3_CHECK_EQ(b.sent.size(), n);
    KM3_CHECK_EQ(c.Snapshot(21000).position_deg, 0.);
    for (unsigned type = 0; type < 7; ++type) {
        auto bad = Options();
        if (type == 0)
            bad.lift.present = false;
        if (type == 1)
            bad.lift.deg.present = false;
        if (type == 2)
            bad.lift.reduction_ratio = 0;
        if (type == 3)
            bad.lift.direction = 0;
        if (type == 4)
            bad.kp = NAN;
        if (type == 5)
            bad.kd = 0;
        if (type == 6)
            bad.lift.deg.tolerance = 0;
        Controller invalid(b, bad);
        KM3_CHECK(!invalid.IsConfigured());
        KM3_CHECK(!invalid.Disable(1000, true, true));
    }
}
KM3_TEST(msgid_wrap_beyond_eleven_minutes) {
    FakeCan b;
    Controller c(b, Options());
    Ready(b, c);
    std::uint16_t previous = Id(b.sent.back());
    bool wrapped = false;
    for (unsigned i = 0; i < 65540; ++i) {
        const auto now = 21000ULL + 10000ULL * i;
        Ack(b, c, now);
        const auto id = Id(b.sent.back());
        KM3_CHECK(id != 0);
        if (id < previous)
            wrapped = true;
        previous = id;
    }
    KM3_CHECK(wrapped);
    KM3_CHECK(c.Snapshot(655421000).holding);
    KM3_CHECK(b.sent.size() > 65535);
}
KM3_TEST(mechanical_zero_two_confirmations_and_delayed_enable) {
    FakeCan b;
    Controller c(b, Options());
    b.rx.push_back(Reply());
    c.Tick(1000);
    KM3_CHECK(!c.MechanicalZero(1000, false, true));
    KM3_CHECK(!c.MechanicalZero(1000, true, false));
    KM3_REQUIRE(c.MechanicalZero(1000, true, true));
    c.Tick(1000);
    KM3_REQUIRE(!b.sent.empty());
    KM3_CHECK_EQ(b.sent.back().data[31], 0xEF);
    auto reply = Reply(Id(b.sent.back()));
    b.rx.push_back(reply);
    c.Tick(11000);
    KM3_REQUIRE(c.Enable(11000));
    const auto before = b.sent.size();
    KM3_CHECK(!c.Tick(200000));
    KM3_CHECK_EQ(b.sent.size(), before);
}
KM3_TEST(speed_torque_gates_and_stop_after_reply_timeout) {
    FakeCan b;
    Controller c(b, Options());
    Ready(b, c);
    KM3_CHECK(!c.SetSpeedDegS(0, 11000));
    KM3_CHECK(!c.SetSpeedDegS(NAN, 11000));
    KM3_CHECK(!c.SetSpeedDegS(100, 11000));
    KM3_CHECK(!c.SetSpeedDegS(1, 11000));
    auto r = c.ReviewTargetDeg(1, 11000);
    KM3_REQUIRE(r);
    KM3_CHECK_EQ(r.value().estimated_seconds, 0.);
    KM3_REQUIRE(c.SetTargetDeg(1, 11000));
    KM3_CHECK(!c.SetSpeedDegS(2, 11000));
    KM3_REQUIRE(c.Stop(11000));
    const auto n = b.sent.size();
    KM3_CHECK(!c.Tick(41000));
    KM3_CHECK(c.Snapshot(41000).holding);
    c.Tick(51000);
    KM3_CHECK_EQ(b.sent.size(), n + 1);
    // Overspeed with feasible damping freezes at measured position, retaining Kp/Kd HOLD.
    auto fast = Reply(Id(b.sent.back()), 0, 1);
    fast.data[4] = 100;
    fast.data[5] = 128;
    b.rx.push_back(fast);
    c.Tick(61000);
    KM3_CHECK(c.Snapshot(61000).safety_latched);
    KM3_CHECK(c.Snapshot(61000).holding);
    KM3_CHECK(!c.SetTargetDeg(1, 61000));
    FakeCan b2;
    auto conf = Options();
    conf.kd = 5;
    Controller c2(b2, conf);
    Ready(b2, c2);
    auto extreme = Reply(Id(b2.sent.back()), 0, 1);
    extreme.data[4] = 0xFF;
    extreme.data[5] = 0xFF;
    const auto n2 = b2.sent.size();
    b2.rx.push_back(extreme);
    KM3_CHECK(!c2.Tick(21000));
    KM3_CHECK_EQ(b2.sent.size(), n2);
    KM3_CHECK(!c2.Snapshot(21000).holding);
}
KM3_TEST(native_position_sends_final_from_first_control_and_repeats_unchanged) {
    for (double direction : {-1., 1.}) {
        FakeCan bus;
        auto config = NoFeedbackSpeedGuardOptions();
        config.kp = 500;
        config.kd = .2;
        Controller c(bus, config);
        Ready(bus, c);
        KM3_CHECK(!c.SetSpeedDegS(1, 11000));
        const double goal = direction * .2;
        auto review = c.ReviewTargetDeg(goal, 11000);
        KM3_REQUIRE(review);
        KM3_CHECK_EQ(review.value().estimated_seconds, 0.);
        KM3_REQUIRE(c.SetTargetDeg(goal, 11000));
        const auto expected = Encode(3, 1, {DegToRad(goal), 0, 500, .2, 0}).value();
        for (unsigned i = 0; i < 80; ++i) {
            const auto now = 21000 + 10000ULL * i;
            Ack(bus, c, now);  // stalled at zero; matching does not mean arrival
            const auto state = c.Snapshot(now);
            KM3_CHECK(state.trajectory_active && !state.holding);
            KM3_CHECK(state.native_target_sent && !state.native_arrival_observed);
            KM3_CHECK(!state.trajectory_torque_limited);
            KM3_CHECK_EQ(state.torque_limit_count, 0u);
            KM3_CHECK_EQ(state.target_deg, state.goal_deg);
            KM3_CHECK(std::equal(expected.data.begin() + 22, expected.data.begin() + 32,
                                 bus.sent.back().data.begin() + 22));
            KM3_CHECK_EQ(bus.sent.back().data[24], 0u);
            KM3_CHECK_EQ(bus.sent.back().data[25], 128u);
            KM3_CHECK(c.CarryAuthorization(now).allowed);
        }
        KM3_REQUIRE(c.Stop(811000));
        Ack(bus, c, 821000);
        KM3_CHECK(c.Snapshot(821000).holding);
        KM3_CHECK(std::abs(c.Snapshot(821000).target_deg) < 1e-12);
        KM3_CHECK(!c.Snapshot(821000).native_arrival_observed);
    }
}
KM3_TEST(native_position_rejects_full_final_torque_at_review_execute_and_prepare) {
    for (double direction : {-1., 1.}) {
        FakeCan bus;
        auto config = NoFeedbackSpeedGuardOptions();
        config.kp = 500;
        config.kd = .2;
        Controller c(bus, config);
        Ready(bus, c);
        const auto count = bus.sent.size();
        KM3_CHECK(!c.ReviewTargetDeg(direction * 10, 11000));
        KM3_CHECK(std::abs(c.Snapshot(11000).final_predicted_nm) > 87.);
        KM3_CHECK_EQ(c.Snapshot(11000).native_rejection_reason, 1u);
        KM3_CHECK(!c.SetTargetDeg(direction * 10, 11000));
        KM3_CHECK_EQ(bus.sent.size(), count);
        KM3_REQUIRE(c.ReviewTargetDeg(direction * .2, 11000));
        // Feedback shifts after review. Execute rechecks the final wire command.
        Ack(bus, c, 12000, -direction * .01);
        KM3_CHECK(!c.SetTargetDeg(direction * .2, 12000));
        KM3_REQUIRE(c.SetTargetDeg(c.Snapshot(12000).position_deg + direction * .2, 12000));
        const auto before = bus.sent.size();
        bus.rx.push_back(Reply(0, -direction * .02, 1));
        KM3_CHECK(!c.Tick(21000));
        KM3_CHECK_EQ(bus.sent.size(), before);
        KM3_CHECK(c.Snapshot(21000).safety_latched);
        KM3_CHECK_EQ(c.Snapshot(21000).native_rejection_reason, 1u);
    }
}
KM3_TEST(native_position_wire_rounding_boundary_uses_final_encoded_demand) {
    for (double direction : {-1., 1.}) {
        FakeCan bus;
        auto config = NoFeedbackSpeedGuardOptions();
        config.kp = 500;
        config.kd = .2;
        const double quantum = direction > 0 ? 12.5 / 32767 : 12.5 / 32768;
        config.torque_limit_nm = 500 * quantum * 10.75;
        Controller c(bus, config);
        Ready(bus, c);
        KM3_REQUIRE(c.ReviewTargetDeg(RadToDeg(direction * 10.49 * quantum), 11000));
        KM3_CHECK(!c.ReviewTargetDeg(RadToDeg(direction * 10.51 * quantum), 11000));
        KM3_CHECK(!c.SetTargetDeg(RadToDeg(direction * 11 * quantum), 11000));
        KM3_REQUIRE(c.SetTargetDeg(RadToDeg(direction * 10 * quantum), 11000));
        Ack(bus, c, 21000);
        KM3_CHECK(std::abs(c.Snapshot(21000).applied_predicted_nm) < config.torque_limit_nm);
    }
}
KM3_TEST(native_position_cancel_unadmitted_keeps_final_goal_and_identical_next_proposal) {
    FakeCan bus;
    Controller c(bus, NoFeedbackSpeedGuardOptions());
    Ready(bus, c);
    KM3_REQUIRE(c.SetTargetDeg(1, 11000));
    const auto before = c.Snapshot(11000);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
    PreparedTransmission prepared;
    KM3_REQUIRE(c.PrepareTick(21000, 300, &prepared));
    KM3_REQUIRE(prepared.token);
    const auto bytes = prepared.frame.data;
    KM3_CHECK(!c.Snapshot(21000).native_target_sent);
    KM3_REQUIRE(c.CancelPrepared(prepared.token));
    KM3_CHECK_EQ(c.Snapshot(21000).target_deg, before.target_deg);
    KM3_CHECK_EQ(c.Snapshot(21000).goal_deg, before.goal_deg);
    KM3_REQUIRE(c.PrepareTick(21000, 300, &prepared));
    KM3_CHECK(prepared.frame.data == bytes);
    KM3_REQUIRE(c.AdmitPrepared(prepared.token, 21000));
    KM3_REQUIRE(c.CompletePrepared(prepared.token, Status::Ok()));
    KM3_CHECK(c.Snapshot(21000).native_target_sent);
    KM3_CHECK(c.Snapshot(21000).trajectory_active);
    KM3_REQUIRE(c.Stop(21000));
    KM3_CHECK(!c.Snapshot(21000).trajectory_active);
}
KM3_TEST(native_position_retains_measured_torque_fault_stale_and_deadline_gates) {
    for (unsigned failure = 0; failure < 4; ++failure) {
        FakeCan bus;
        auto config = NoFeedbackSpeedGuardOptions();
        config.kp = 500;
        config.kd = .2;
        config.native_arrival_timeout_us = 1000000;
        Controller c(bus, config);
        Ready(bus, c);
        KM3_REQUIRE(c.SetTargetDeg(.2, 11000));
        Ack(bus, c, 21000);
        if (failure < 2) {
            bus.rx.push_back(
                Reply(Id(bus.sent.back()), 0, failure == 1 ? 3 : 1, 0, failure == 0 ? 2.2 : 0));
            c.Tick(31000);
        } else if (failure == 2) {
            c.Tick(121001);
        } else {
            for (std::uint64_t now = 31000; now < 1011000; now += 10000) Ack(bus, c, now);
            bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
            KM3_CHECK(!c.Tick(1011000));
            KM3_CHECK_EQ(c.Snapshot(1011000).native_rejection_reason, 3u);
        }
        const auto now = failure == 3 ? 1011000 : failure == 2 ? 121001 : 31000;
        KM3_CHECK(c.Snapshot(now).safety_latched);
        KM3_CHECK(c.Snapshot(now).error != ErrorCode::Ok);
        KM3_CHECK(!c.SetTargetDeg(.2, now));
    }
}
KM3_TEST(native_position_carry_cannot_cross_arrival_deadline_while_reply_is_pending) {
    FakeCan bus;
    auto config = NoFeedbackSpeedGuardOptions();
    config.native_arrival_timeout_us = 1000000;
    Controller c(bus, config);
    Ready(bus, c);
    KM3_REQUIRE(c.SetTargetDeg(1, 11000));
    for (std::uint64_t now = 21000; now <= 1001000; now += 10000) Ack(bus, c, now);
    KM3_CHECK(c.Snapshot(1001000).pending_msgid != 0);
    KM3_CHECK(c.CarryAuthorization(1010999).allowed);
    KM3_CHECK(!c.CarryAuthorization(1011000).allowed);
    KM3_CHECK(!c.CarryAuthorization(1011001).allowed);
}
KM3_TEST(native_position_arrival_at_or_after_deadline_cannot_wash_timeout) {
    for (std::uint64_t late : {0ULL, 1ULL}) {
        FakeCan bus;
        auto config = NoFeedbackSpeedGuardOptions();
        config.native_arrival_timeout_us = 1000000;
        Controller c(bus, config);
        Ready(bus, c);
        KM3_REQUIRE(c.SetTargetDeg(1, 11000));
        for (std::uint64_t now = 21000; now <= 1001000; now += 10000) Ack(bus, c, now);
        const auto before = c.Snapshot(1001000);
        const auto frames = bus.sent.size();
        bus.rx.push_back(Reply(before.pending_msgid, DegToRad(1), 1));
        KM3_CHECK_EQ(c.Tick(1011000 + late).code(), ErrorCode::ECommandTimeout);
        const auto state = c.Snapshot(1011000 + late);
        KM3_CHECK_EQ(state.phase, driver::Phase::Unknown);
        KM3_CHECK_EQ(state.native_rejection_reason, 3u);
        KM3_CHECK(!state.native_arrival_observed && !state.holding && state.safety_latched);
        KM3_CHECK_EQ(state.matched_reply_count, before.matched_reply_count);
        KM3_CHECK_EQ(state.sample_seq, before.sample_seq);
        KM3_CHECK_EQ(bus.sent.size(), frames);
        KM3_REQUIRE(c.Tick(1012000 + late));  // drain the now-late original matched MID
        const auto after = c.Snapshot(1012000 + late);
        KM3_CHECK_EQ(after.phase, driver::Phase::Unknown);
        KM3_CHECK_EQ(after.error, ErrorCode::ECommandTimeout);
        KM3_CHECK(!after.native_arrival_observed && !after.holding);
        KM3_CHECK_EQ(after.matched_reply_count, before.matched_reply_count);
        KM3_CHECK_EQ(after.sample_seq, before.sample_seq);
        KM3_CHECK_EQ(bus.sent.size(), frames);
    }
}
KM3_TEST(native_position_arrival_requires_new_matched_final_near_zero_feedback) {
    for (std::uint16_t code :
         {std::uint16_t{0x7FFF}, std::uint16_t{0x8000}, std::uint16_t{0x8001}}) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        Ready(bus, c);
        KM3_REQUIRE(c.SetTargetDeg(1, 11000));
        Ack(bus, c, 21000);
        auto feedback = Reply(0, DegToRad(1), 1);
        feedback.data[4] = code & 255;
        feedback.data[5] = code >> 8;
        bus.rx.push_back(feedback);
        c.Tick(22000);
        KM3_CHECK(c.Snapshot(22000).trajectory_active);  // MID0 cannot acknowledge arrival
        auto wrong_position = Reply(Id(bus.sent.back()), 0, 1);
        wrong_position.data[4] = code & 255;
        wrong_position.data[5] = code >> 8;
        bus.rx.push_back(wrong_position);
        c.Tick(31000);
        KM3_CHECK(c.Snapshot(31000).trajectory_active);
        for (std::uint64_t now = 41000; now <= 441000; now += 10000) {
            feedback.data[0] = Id(bus.sent.back()) & 255;
            feedback.data[1] = Id(bus.sent.back()) >> 8;
            bus.rx.push_back(feedback);
            KM3_REQUIRE(c.Tick(now));
        }
        const auto state = c.Snapshot(441000);
        KM3_CHECK(state.holding && !state.trajectory_active);
        KM3_CHECK(state.native_arrival_observed && state.stationary_observed);
        KM3_CHECK(!state.moving);
        KM3_CHECK_EQ(state.feedback.velocity_rad_s, Decode(3, feedback).value().velocity_rad_s);
    }
}
KM3_TEST(motion_observation_survives_disable_hold_and_completed_ramp) {
    // Only the exact velocity midpoint decodes to software zero. Adjacent wire
    // codes, in either direction, still report motion even with coils disabled.
    for (double velocity :
         {0.02, -0.02, kVelocityMaxRadS / 32767, -kVelocityMaxRadS / 32768, 0.0, 0.0001}) {
        FakeCan bus;
        Controller c(bus, Options());
        KM3_REQUIRE(c.Disable(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        auto reply = Reply(Id(bus.sent.back()), 0, 0, velocity);
        bus.rx.push_back(reply);
        KM3_REQUIRE(c.Tick(11000));
        auto state = c.Snapshot(11000);
        KM3_CHECK(state.fresh);
        KM3_CHECK(!state.enabled);
        KM3_CHECK(!state.holding);
        KM3_CHECK_EQ(state.moving, Decode(3, reply).value().velocity_rad_s != 0);
        KM3_CHECK(!c.Snapshot(111001).fresh);  // last motion remains historical
    }
    FakeCan bus;
    Controller c(bus, Options());
    Ready(bus, c);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1, .02));
    KM3_REQUIRE(c.Tick(21000));
    KM3_CHECK(c.Snapshot(21000).holding);
    KM3_CHECK(c.Snapshot(21000).moving);
    KM3_REQUIRE(c.Stop(21000));
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1, .02));
    KM3_REQUIRE(c.Tick(31000));
    KM3_CHECK(c.Snapshot(31000).holding);
    KM3_CHECK(c.Snapshot(31000).moving);
    KM3_REQUIRE(c.SetTargetDeg(.02, 31000));
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1, .02));
    KM3_REQUIRE(c.Tick(41000));
    const auto completed = c.Snapshot(41000);
    KM3_CHECK(!completed.holding &&
              completed.trajectory_active);  // target sent, rotor still moving
    KM3_CHECK_EQ(completed.target_deg, completed.goal_deg);
    KM3_CHECK(completed.moving);
    Ack(bus, c, 51000);
    KM3_CHECK(c.Snapshot(51000).holding);
    KM3_CHECK(!c.Snapshot(51000).moving);
    KM3_CHECK(bus.sent.back().data[31] != 0xFD);  // stop remains Kp/Kd HOLD
}
KM3_TEST(quantized_velocity_requires_matched_unchanged_position_window) {
    for (std::uint16_t code :
         {std::uint16_t{0x7FFF}, std::uint16_t{0x8000}, std::uint16_t{0x8001}}) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        Ready(bus, c, 1000, .7);
        for (std::uint64_t now = 21000; now <= 421000; now += 10000) {
            auto reply = Reply(Id(bus.sent.back()), .7, 1);
            reply.data[4] = static_cast<std::uint8_t>(code);
            reply.data[5] = static_cast<std::uint8_t>(code >> 8);
            bus.rx.push_back(reply);
            KM3_REQUIRE(c.Tick(now));
            const auto s = c.Snapshot(now);
            KM3_CHECK_EQ(s.stable_window_us, 400000U);
            KM3_CHECK_EQ(s.feedback_motion, code != 0x8000);
            KM3_CHECK(s.feedback_near_zero);
            KM3_CHECK_EQ(s.stationary_observed, now == 421000);
            KM3_CHECK_EQ(s.moving, code != 0x8000 && now != 421000);
            KM3_CHECK_EQ(s.feedback.velocity_rad_s, Decode(3, reply).value().velocity_rad_s);
        }
        const auto stable = c.Snapshot(421000);
        KM3_CHECK_EQ(stable.stable_samples, 41U);
        KM3_CHECK(!stable.trajectory_active && stable.holding);
        KM3_CHECK(!c.Snapshot(521001).stationary_observed);
        KM3_CHECK_EQ(c.Snapshot(521001).moving, code != 0x8000);
        auto moved = Reply(Id(bus.sent.back()), .701, 1);
        moved.data[4] = static_cast<std::uint8_t>(code);
        moved.data[5] = static_cast<std::uint8_t>(code >> 8);
        bus.rx.push_back(moved);
        KM3_REQUIRE(c.Tick(431000));
        KM3_CHECK(!c.Snapshot(431000).stationary_observed);
        KM3_CHECK_EQ(c.Snapshot(431000).stable_samples, 1U);
    }
}
KM3_TEST(near_zero_drift_and_unmatched_samples_cannot_establish_stability) {
    for (unsigned scenario = 0; scenario < 5; ++scenario) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        Ready(bus, c, 1000, .7);
        for (std::uint64_t now = 21000; now <= 621000; now += 10000) {
            const double position = scenario == 0 ? .7 + double(now - 21000) * 2e-9 : .7;
            auto reply = Reply(scenario == 1   ? 0
                               : scenario == 2 ? 60000
                                               : Id(bus.sent.back()),
                               position, scenario == 3 ? 3 : 1);
            const auto code = scenario == 4 ? 0x7FFE : 0x7FFF;
            reply.data[4] = static_cast<std::uint8_t>(code);
            reply.data[5] = static_cast<std::uint8_t>(code >> 8);
            bus.rx.push_back(reply);
            (void)c.Tick(now);
            KM3_CHECK(!c.Snapshot(now).stationary_observed);
            if (scenario != 2)
                KM3_CHECK(c.Snapshot(now).moving || !c.Snapshot(now).fresh);
        }
        if (scenario == 2)
            KM3_CHECK(c.Snapshot(621000).unmatched_count > 0);
    }
}
KM3_TEST(stable_window_is_cancelled_by_trajectory_error_and_sample_gap) {
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        Ready(bus, c, 1000, .7);
        for (std::uint64_t now = 21000; now <= 421000; now += 10000) Ack(bus, c, now, .7);
        KM3_REQUIRE(c.Snapshot(421000).stationary_observed);
        if (scenario == 0) {
            KM3_REQUIRE(c.SetTargetDeg(c.Snapshot(421000).position_deg + 1, 421000));
            KM3_CHECK(c.Snapshot(421000).trajectory_active);
            KM3_CHECK(!c.Snapshot(421000).stationary_observed);
        } else if (scenario == 1) {
            bus.receive_error = ErrorCode::EDeviceError;
            KM3_CHECK(!c.Tick(431000));
            KM3_CHECK_EQ(c.Snapshot(431000).stable_samples, 0U);
        } else if (scenario == 2) {
            Ack(bus, c, 531001, .7);
            KM3_CHECK(!c.Snapshot(531001).stationary_observed);
            // This reply is 110001us late: a fixed 30ms deadline cannot
            // accept it as the first sample of a new stability window.
            KM3_CHECK_EQ(c.Snapshot(531001).stable_samples, 0U);
        } else {
            Ack(bus, c, 431000, .7, 3);
            KM3_CHECK(!c.Snapshot(431000).stationary_observed);
        }
    }
}
KM3_TEST(disabled_stable_observation_is_bounded_and_unknown_is_retained) {
    FakeCan bus;
    Controller c(bus, CompatibleOptions());
    Ready(bus, c, 1000, .7);
    for (std::uint64_t now = 21000; now <= 421000; now += 10000) {
        auto reply = Reply(Id(bus.sent.back()), .7, 1, -kVelocityMaxRadS / 32768);
        bus.rx.push_back(reply);
        KM3_REQUIRE(c.Tick(now));
    }
    KM3_REQUIRE(c.Snapshot(421000).stationary_observed);
    // Resolve the final ordinary transaction before explicit FD admission.
    bus.rx.push_back(Reply(Id(bus.sent.back()), .7, 1, -kVelocityMaxRadS / 32768));
    KM3_REQUIRE(c.Tick(422000));
    KM3_REQUIRE(c.Disable(422000, true, true));
    KM3_REQUIRE(c.Tick(422000));
    auto fd = Reply(55555, .7, 0, -kVelocityMaxRadS / 32768);
    bus.rx.push_back(fd);
    KM3_REQUIRE(c.Tick(423000));
    auto s = c.Snapshot(423000);
    KM3_CHECK(s.disabled_exit_observed && !s.enabled && !s.host_action_active);
    KM3_CHECK_EQ(s.special_phase, driver::Phase::Unknown);
    const auto count = bus.sent.size();
    KM3_REQUIRE(c.Stop(423000));
    KM3_CHECK(c.Snapshot(600000).disabled_exit_observed);
    KM3_CHECK(!c.Snapshot(600000).stationary_observed);
    KM3_CHECK(!c.Snapshot(823001).disabled_exit_observed);
    KM3_CHECK_EQ(c.Snapshot(823001).special_phase, driver::Phase::Unknown);
    // A new dangerous observation revokes a still-live certificate immediately.
    bus.rx.push_back(Reply(0, .7, 2));
    (void)c.Tick(700000);
    KM3_CHECK(!c.Snapshot(700000).disabled_exit_observed);
    (void)c.Tick(824000);
    KM3_CHECK_EQ(bus.sent.size(), count);
}
KM3_TEST(fd_certificate_requires_prior_complete_window_and_current_special_receive_window) {
    for (unsigned scenario = 0; scenario < 5; ++scenario) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        Ready(bus, c, 1000, .7);
        const auto final = scenario == 0 ? 411000U : 421000U;
        for (std::uint64_t now = 21000; now <= final; now += 10000) {
            bus.rx.push_back(Reply(Id(bus.sent.back()), .7, 1, -kVelocityMaxRadS / 32768));
            KM3_REQUIRE(c.Tick(now));
        }
        bus.rx.push_back(Reply(Id(bus.sent.back()), .7, 1, -kVelocityMaxRadS / 32768));
        KM3_REQUIRE(c.Tick(final + 1000));
        KM3_REQUIRE(c.Disable(final + 1000, true, true));
        KM3_REQUIRE(c.Tick(final + 1000));
        // scenario0: insufficient ordinary window; 1: same-time MID0; 2: deadline
        // MID0; 3: contradictory position; 4: actual non-near-zero movement.
        const auto receive = final + (scenario == 1 ? 1000 : scenario == 2 ? 31000 : 10000);
        auto reply = Reply(0, scenario == 3 ? .701 : .7, 0,
                           scenario == 4 ? -.02 : -kVelocityMaxRadS / 32768);
        bus.rx.push_back(reply);
        (void)c.Tick(receive);
        KM3_CHECK(!c.Snapshot(receive).disabled_exit_observed);
        // An empty later Tick cannot reclassify that historical state into a new
        // post-FD sample or complete an ordinary stability window by elapsed time.
        (void)c.Tick(receive + 1000);
        KM3_CHECK(!c.Snapshot(receive + 1000).disabled_exit_observed);
    }
}
KM3_TEST(enable_capture_requires_two_decisions_and_never_uses_cached_feedback) {
    FakeCan bus;
    Controller c(bus, Options());
    KM3_CHECK(!c.EnableWithCapture(1000, false, true));
    KM3_CHECK(!c.EnableWithCapture(1000, true, false));
    c.Tick(1000);
    KM3_CHECK(bus.sent.empty());
    bus.rx.push_back(Reply());  // Even a fresh frame queued BEFORE FD is not a capture.
    KM3_REQUIRE(c.EnableWithCapture(2000, true, true));
    KM3_REQUIRE(c.Tick(2000));
    KM3_REQUIRE(bus.sent.size() == 1);
    KM3_CHECK_EQ(bus.sent[0].data[31], 0xFD);
    KM3_REQUIRE(c.Tick(12000));
    KM3_CHECK_EQ(bus.sent.size(), 1u);
    KM3_CHECK(c.Snapshot(12000).enable_capture_active);
    KM3_CHECK(!c.Tick(32000));
    KM3_CHECK_EQ(bus.sent.size(), 1u);
    KM3_CHECK(!c.Snapshot(32000).enable_capture_active);
    KM3_CHECK(c.Snapshot(32000).capture_disable_phase == driver::Phase::Unknown);
    bus.rx.push_back(Reply());
    c.Tick(33000);
    KM3_CHECK_EQ(bus.sent.size(), 1u);  // No retry or later automatic FC.
}
KM3_TEST(enable_capture_new_zero_msgid_disabled_state_is_not_fd_ack_then_anchors_normally) {
    FakeCan bus;
    Controller c(bus, Options());
    KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
    KM3_REQUIRE(c.Tick(1000));
    KM3_REQUIRE(bus.sent.size() == 1);
    KM3_CHECK_EQ(bus.sent[0].data[31], 0xFD);
    bus.rx.push_back(Reply(0, .7));
    KM3_REQUIRE(c.Tick(11000));
    KM3_REQUIRE(bus.sent.size() == 2);
    KM3_CHECK_EQ(bus.sent[1].data[31], 0xFC);
    const auto state = c.Snapshot(11000);
    KM3_CHECK(state.fresh);
    KM3_CHECK(!state.enabled);
    KM3_CHECK(state.enable_capture_active);  // Keep cancellation live through the FC reply.
    KM3_CHECK(state.capture_disable_phase == driver::Phase::Unknown);
    KM3_CHECK(state.phase == driver::Phase::Sent);  // Only FC is now in flight.
    bus.rx.push_back(Reply(Id(bus.sent.back()), .7, 1));
    KM3_REQUIRE(c.Tick(21000));
    KM3_REQUIRE(bus.sent.size() == 3);
    KM3_CHECK(c.Snapshot(21000).holding);
    KM3_CHECK_EQ(bus.sent.back().data[22], Reply(0, .7).data[2]);
    KM3_CHECK_EQ(bus.sent.back().data[23], Reply(0, .7).data[3]);
    KM3_CHECK(c.Snapshot(21000).capture_disable_phase == driver::Phase::Unknown);
}
KM3_TEST(enable_capture_bad_status_wrong_joint_and_transport_errors_never_enable) {
    for (unsigned reason = 0; reason < 8; ++reason) {
        FakeCan bus;
        Controller c(bus, Options());
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
        if (reason == 0)
            bus.fail_send = true;
        const auto sent = c.Tick(1000);
        KM3_CHECK_EQ(sent.ok(), reason != 0);
        auto f = Reply();
        if (reason == 1)
            f = Reply(0, 0, 2);  // Fault.
        if (reason == 2)
            f = Reply(0, 0, 1);  // Still enabled.
        if (reason == 3)
            f = Reply(0, 0, 0, .2);  // Overspeed.
        if (reason == 4)
            f.data[6] = f.data[7] = 0xFF;  // Excess torque.
        if (reason == 5)
            f.id = 2;  // Different actuator cannot refresh this configured joint.
        if (reason == 6)
            f = Reply(999);  // Nonmatching nonzero MSGID cannot refresh.
        if (reason == 7)
            bus.receive_error = ErrorCode::EDeviceOffline;
        bus.rx.push_back(f);
        if (reason >= 1 && reason <= 4)
            bus.rx.push_back(
                Reply());  // A later healthy sample cannot erase this capture's hazard.
        c.Tick(11000);
        c.Tick(31000);
        c.Tick(41000);
        KM3_REQUIRE(bus.sent.size() == 1);
        KM3_CHECK_EQ(bus.sent.front().data[31], 0xFD);
        KM3_CHECK(!c.Snapshot(41000).enable_capture_active);
    }
}
KM3_TEST(enable_capture_stop_and_close_cancellation_block_unsent_fd_and_later_fc) {
    for (unsigned when = 0; when < 4; ++when) {
        FakeCan bus;
        Controller c(bus, Options());
        std::atomic<bool> stop{false};
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true, &stop));
        if (when == 0)
            stop = true;  // queued Stop/Close before FD.
        c.Tick(1000);
        if (when == 0) {
            KM3_CHECK(bus.sent.empty());
            continue;
        }
        KM3_REQUIRE(bus.sent.size() == 1);
        bus.rx.push_back(Reply());
        if (when == 1)
            c.Stop(11000);  // Explicit Stop during capture.
        if (when == 2)
            stop = true;  // queued Stop/Close at FD -> FC boundary.
        if (when == 3) {
            bus.cancel_on_receive = &stop;
            bus.cancel_poll = bus.polls + 2;  // Stop arrives while RX is draining.
        }
        c.Tick(11000);
        c.Tick(21000);
        c.Tick(41000);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
        KM3_CHECK(!c.Snapshot(41000).enable_capture_active);
    }
}
KM3_TEST(enable_capture_matched_disabled_reply_preserves_causal_fd_confirmation) {
    FakeCan bus;
    Controller c(bus, Options());
    KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
    KM3_REQUIRE(c.Tick(1000));
    bus.rx.push_back(Reply(Id(bus.sent.back())));
    KM3_REQUIRE(c.Tick(11000));
    KM3_REQUIRE(bus.sent.size() == 2);
    KM3_CHECK_EQ(bus.sent.back().data[31], 0xFC);
    KM3_CHECK(c.Snapshot(11000).capture_disable_phase == driver::Phase::Confirmed);
}
KM3_TEST(enable_capture_stop_before_admission_cancels_after_admission_is_in_flight_without_retry) {
    for (bool after_admission : {false, true}) {
        FakeCan bus;
        Controller c(bus, Options());
        std::atomic<bool> stop{false};
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true, &stop));
        KM3_REQUIRE(c.Tick(1000));  // One FD; no automatic repeat.
        bus.rx.push_back(Reply());
        bus.barrier =
            after_admission ? FakeCan::Barrier::EnableSend : FakeCan::Barrier::EmptyReceive;
        Status result = Status::Ok();
        std::thread owner([&] { result = c.Tick(11000); });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!bus.barrier_entered.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::yield();
        const bool entered = bus.barrier_entered.load();
        // This models Session's asynchronous Stop/Close acceptance. The owner
        // consumes it later; accepting it does not retract an admitted frame.
        stop = true;
        bus.release_barrier = true;
        owner.join();
        KM3_REQUIRE(entered);
        KM3_CHECK_EQ(result.ok(), after_admission);
        KM3_CHECK_EQ(bus.sent.size(), after_admission ? 2u : 1u);
        if (after_admission)
            KM3_CHECK_EQ(bus.sent.back().data[31], 0xFC);
        (void)c.Stop(12000);  // Normal owner-side stop processing, no new special frame.
        c.Tick(21000);
        c.Tick(41000);
        c.Tick(51000);
        unsigned fd = 0, fc = 0;
        for (const auto& frame : bus.sent) {
            fd += frame.data[22] == 0xFF && frame.data[31] == 0xFD;
            fc += frame.data[22] == 0xFF && frame.data[31] == 0xFC;
        }
        KM3_CHECK_EQ(fd, 1u);
        KM3_CHECK_EQ(fc, after_admission ? 1u : 0u);
        KM3_CHECK(!c.Snapshot(51000).enable_capture_active);
    }
}
KM3_TEST(compatible_restart_retains_hardware_old_mid_and_anchors_without_timeout) {
    FakeHardware hardware;
    FakeCan bus;
    bus.hardware = &hardware;
    KM3_CHECK(CompatibleOptions().special_reply_policy == SpecialReplyPolicy::StateObservation);
    for (unsigned session = 0; session < 2; ++session) {
        Controller c(bus, CompatibleOptions());
        const auto start = 1000ULL + session * 40000ULL;
        const auto old_mid = hardware.last_normal_msgid;
        const auto before = bus.sent.size();
        KM3_REQUIRE(c.EnableWithCapture(start, true, true));
        KM3_REQUIRE(c.Tick(start));
        KM3_REQUIRE(c.Tick(start + 10000));
        auto fd = c.Snapshot(start + 10000);
        KM3_CHECK(fd.capture_disable_phase == driver::Phase::Unknown);
        KM3_CHECK(fd.special_observation_source == ObservationSource::SpecialReply);
        KM3_CHECK_EQ(fd.special_observation_msgid, old_mid);
        KM3_CHECK(fd.enable_capture_active);
        KM3_REQUIRE(c.Tick(start + 20000));
        const auto held = c.Snapshot(start + 20000);
        KM3_REQUIRE(bus.sent.size() == before + 3);
        KM3_CHECK(held.holding && held.fresh && held.enabled);
        KM3_CHECK(!held.enable_capture_active && !held.disable_admitted);
        KM3_CHECK(held.special_phase == driver::Phase::Unknown);
        KM3_CHECK(held.special_command == SpecialCommand::Enable);
        KM3_CHECK_EQ(held.special_observation_count, 2u);
        KM3_CHECK_EQ(bus.sent.back().data[22], Reply(0, .7).data[2]);
        KM3_CHECK_EQ(bus.sent.back().data[23], Reply(0, .7).data[3]);
        KM3_REQUIRE(c.Tick(start + 21000));  // Strict normal echo, no second send this period.
        const auto normal = c.Snapshot(start + 21000);
        KM3_CHECK(normal.phase == driver::Phase::Confirmed);
        KM3_CHECK(normal.special_phase == driver::Phase::Unknown);
        KM3_CHECK_EQ(normal.matched_reply_count, 1u);
        KM3_CHECK_EQ(normal.matched_reply_mono_us, start + 21000);
        KM3_REQUIRE(c.Disable(start + 22000, true, true));
        KM3_REQUIRE(c.Tick(start + 22000));
        KM3_REQUIRE(c.Tick(start + 23000));
        const auto disabled = c.Snapshot(start + 23000);
        KM3_CHECK(disabled.phase == driver::Phase::Unknown);
        KM3_CHECK(disabled.disable_admitted && !disabled.enabled && !disabled.holding);
        KM3_CHECK(c.Stop(start + 24000));  // Healthy fresh disabled observation, no TX/ACK claim.
        KM3_CHECK(c.Snapshot(start + 24000).phase == driver::Phase::Unknown);
        KM3_CHECK_EQ(bus.sent.size(), before + 4);
    }
}
KM3_TEST(compatible_direct_specials_keep_unknown_and_normal_mid_isolation) {
    for (std::uint16_t old_mid : {std::uint16_t{0}, std::uint16_t{0xFFF7}}) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        KM3_REQUIRE(c.Disable(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        bus.rx.push_back(Reply(old_mid, .3));
        KM3_REQUIRE(c.Tick(11000));
        const auto fd = c.Snapshot(11000);
        KM3_CHECK(fd.phase == driver::Phase::Unknown);
        KM3_CHECK(fd.special_command == SpecialCommand::Disable);
        KM3_CHECK(fd.special_phase == driver::Phase::Unknown);
        KM3_CHECK_EQ(fd.pending_msgid, 0);
        KM3_CHECK(fd.disable_admitted && fd.fresh && !fd.enabled);
        KM3_REQUIRE(c.Enable(12000));
        KM3_REQUIRE(c.Tick(12000));
        bus.rx.push_back(Reply(old_mid, .4, 1));
        KM3_REQUIRE(c.Tick(22000));
        const auto fc = c.Snapshot(22000);
        KM3_CHECK(fc.holding && fc.enabled && fc.fresh);
        KM3_CHECK(fc.special_phase == driver::Phase::Unknown);
        KM3_CHECK_EQ(fc.special_observation_count, 2u);
        KM3_CHECK_EQ(bus.sent.size(), 3u);  // FD, FC, immediate current-position HOLD.
        const auto special_mid = fc.special_observation_msgid;
        const auto special_time = fc.special_observation_mono_us;
        auto dangerous_old = Reply(0xFFF7, 1.5, 3, .2);
        dangerous_old.data[6] = dangerous_old.data[7] = 0xFF;
        bus.rx.push_back(dangerous_old);  // Retired special cannot refresh normal Control state.
        KM3_REQUIRE(c.Tick(23000));
        const auto rejected = c.Snapshot(23000);
        KM3_CHECK_EQ(rejected.sample_seq, fc.sample_seq);
        KM3_CHECK_EQ(rejected.feedback_mono_us, fc.feedback_mono_us);
        KM3_CHECK_EQ(rejected.matched_reply_count, 0u);
        KM3_CHECK(!rejected.fault && !rejected.safety_latched);
        KM3_CHECK_EQ(rejected.unmatched_count, fc.unmatched_count + 1);
        bus.rx.push_back(Reply(Id(bus.sent.back()), .4, 1));
        KM3_REQUIRE(c.Tick(24000));
        const auto confirmed = c.Snapshot(24000);
        KM3_CHECK(confirmed.phase == driver::Phase::Confirmed);
        KM3_CHECK(confirmed.observation_source == ObservationSource::MatchedReply);
        KM3_CHECK(confirmed.special_phase == driver::Phase::Unknown);
        KM3_CHECK(confirmed.special_observation_source == ObservationSource::SpecialReply);
        KM3_CHECK_EQ(confirmed.special_observation_msgid, special_mid);
        KM3_CHECK_EQ(confirmed.special_observation_mono_us, special_time);
        KM3_CHECK_EQ(confirmed.matched_reply_count, 1u);
    }
}
KM3_TEST(compatible_disable_danger_is_terminal_before_later_good_samples) {
    for (bool capture : {false, true}) {
        for (bool matching : {false, true}) {
            for (unsigned danger = 0; danger < 4; ++danger) {
                FakeCan bus;
                Controller c(bus, CompatibleOptions());
                KM3_REQUIRE(capture ? c.EnableWithCapture(1000, true, true)
                                    : c.Disable(1000, true, true));
                KM3_REQUIRE(c.Tick(1000));
                const auto mid = matching ? Id(bus.sent.back()) : std::uint16_t{0xFFF7};
                auto bad = danger == 0   ? Reply(mid, .2, 1)
                           : danger == 1 ? Reply(mid, .2, 2)
                           : danger == 2 ? Reply(mid, .2, 0, .2)
                                         : Reply(mid, .2);
                if (danger == 3)
                    bad.data[6] = bad.data[7] = 0xFF;
                bus.rx.push_back(bad);
                bus.rx.push_back(Reply(0xFFF7));
                bus.rx.push_back(Reply());
                KM3_CHECK(!c.Tick(11000));
                const auto failed = c.Snapshot(11000);
                KM3_CHECK(failed.safety_latched && !failed.holding);
                KM3_CHECK(!failed.enable_capture_active && failed.disable_admitted);
                KM3_CHECK_EQ(failed.sample_seq, 1u);  // No later good sample erased this event.
                KM3_CHECK(failed.special_phase ==
                          (matching ? driver::Phase::Failed : driver::Phase::Unknown));
                c.Tick(21000);
                c.Tick(41000);
                KM3_CHECK_EQ(bus.sent.size(), 1u);
                KM3_CHECK(c.Snapshot(41000).safety_latched);
                KM3_CHECK(c.Snapshot(41000).error != ErrorCode::Ok);
            }
        }
    }
}
KM3_TEST(compatible_fc_danger_cannot_be_washed_into_hold) {
    for (bool matching : {false, true}) {
        for (unsigned danger = 0; danger < 4; ++danger) {
            FakeCan bus;
            Controller c(bus, CompatibleOptions());
            KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
            KM3_REQUIRE(c.Tick(1000));
            bus.rx.push_back(Reply(0xFFF7));
            KM3_REQUIRE(c.Tick(11000));
            const auto mid = matching ? Id(bus.sent.back()) : std::uint16_t{0xFFF7};
            auto bad = danger == 0   ? Reply(mid)
                       : danger == 1 ? Reply(mid, 0, 3)
                       : danger == 2 ? Reply(mid, 0, 1, .2)
                                     : Reply(mid, 0, 1);
            if (danger == 3)
                bad.data[6] = bad.data[7] = 0xFF;
            bus.rx.push_back(bad);
            bus.rx.push_back(Reply(0xFFF7, 0, 1));
            KM3_CHECK(!c.Tick(12000));
            KM3_CHECK(c.Snapshot(12000).disable_admitted);
            KM3_CHECK(c.Snapshot(12000).safety_latched);
            c.Tick(22000);
            c.Tick(42000);
            KM3_CHECK_EQ(bus.sent.size(), 2u);
            KM3_CHECK(!c.Snapshot(42000).holding);
            KM3_CHECK(!c.Snapshot(42000).enable_capture_active);
        }
    }
}
KM3_TEST(compatible_special_windows_expire_and_do_not_accept_same_time_or_wrong_frames) {
    for (auto policy : {SpecialReplyPolicy::Strict, SpecialReplyPolicy::StateObservation}) {
        FakeCan bus;
        auto options = CompatibleOptions();
        options.special_reply_policy = policy;
        Controller c(bus, options);
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        bus.rx.push_back(Reply());
        KM3_REQUIRE(c.Tick(1000));  // Globally observable MID0, outside the special window.
        KM3_CHECK_EQ(c.Snapshot(1000).sample_seq, 1u);
        KM3_REQUIRE(c.Tick(11000));  // No new RX: a later Tick cannot promote that old sample.
        KM3_CHECK_EQ(bus.sent.size(), 1u);
        KM3_CHECK(!c.Tick(31000));
        KM3_CHECK_EQ(bus.sent.size(), 1u);
    }
    for (unsigned invalid = 0; invalid < 5; ++invalid) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        auto frame = Reply(0xFFF7);
        if (invalid == 1)
            frame.id = 2;
        if (invalid == 2)
            frame.dlc = 11;
        if (invalid == 3)
            frame.extended = true;
        if (invalid == 4)
            frame.fd = false;
        bus.rx.push_back(frame);
        KM3_REQUIRE(c.Tick(invalid == 0 ? 1000 : 11000));
        KM3_CHECK_EQ(c.Snapshot(11000).sample_seq, 0u);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
        bus.rx.push_back(Reply(0xFFF7));  // Received at the FD deadline, not admissible.
        KM3_CHECK(!c.Tick(31000));
        c.Tick(32000);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
        KM3_CHECK(c.Snapshot(32000).special_phase == driver::Phase::Unknown);
    }
    for (bool exact_deadline : {false, true}) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        bus.rx.push_back(Reply(0xFFF7));
        KM3_REQUIRE(c.Tick(30000));  // FD's original window, never extended by polling.
        bus.rx.push_back(Reply(0xFFF7, .2, 1));
        const auto result = c.Tick(exact_deadline ? 60000 : 59000);
        KM3_CHECK_EQ(result.ok(), !exact_deadline);
        KM3_CHECK_EQ(c.Snapshot(60000).holding, !exact_deadline);
        KM3_CHECK_EQ(bus.sent.size(), exact_deadline ? 2u : 3u);
    }
}
KM3_TEST(compatible_flood_cannot_admit_fc_or_extend_capture_deadline) {
    for (bool after_fd : {false, true}) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
        if (after_fd)
            KM3_REQUIRE(c.Tick(1000));
        for (unsigned i = 0; i < 40; ++i) bus.rx.push_back(Reply(0xFFF7));
        const auto polls = bus.polls;
        KM3_CHECK(!c.Tick(11000));
        KM3_CHECK_EQ(bus.polls - polls, 32u);
        KM3_CHECK_EQ(bus.sent.size(), after_fd ? 1u : 0u);
        KM3_CHECK(!c.Tick(31000));
        c.Tick(41000);
        KM3_CHECK_EQ(bus.sent.size(), after_fd ? 1u : 0u);
        KM3_CHECK(!c.Snapshot(41000).enable_capture_active);
    }
}
KM3_TEST(compatible_fc_cancellation_preserves_unknown_and_blocks_cached_enabled_hold) {
    for (unsigned when = 0; when < 4; ++when) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        std::atomic<bool> stop{false};
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true, &stop));
        KM3_REQUIRE(c.Tick(1000));
        bus.rx.push_back(Reply(0xFFF7));
        KM3_REQUIRE(c.Tick(11000));
        KM3_REQUIRE(c.Snapshot(11000).enable_capture_active);
        bus.rx.push_back(Reply(0xFFF7, .3, 1));
        if (when == 0)
            stop = true;
        else if (when == 1) {
            bus.cancel_on_receive = &stop;
            bus.cancel_poll = bus.polls + 2;  // New enabled sample read, before HOLD admission.
        } else if (when == 2)
            KM3_CHECK(!c.Stop(12000));
        else {
            KM3_REQUIRE(c.Tick(12000));  // New enabled sample; period still blocks first HOLD.
            KM3_CHECK(c.Snapshot(12000).enable_capture_active);
            KM3_CHECK_EQ(bus.sent.size(), 2u);
            stop = true;
        }
        c.Tick(21000);
        bus.rx.push_back(Reply(0, .3, 1));
        c.Tick(31000);
        c.Tick(51000);
        const auto state = c.Snapshot(51000);
        KM3_CHECK_EQ(bus.sent.size(), 2u);
        KM3_CHECK(!state.holding && !state.enable_capture_active && state.disable_admitted);
        KM3_CHECK(state.special_phase == driver::Phase::Unknown);
        KM3_CHECK(!c.SetTargetDeg(1, 51000));
        KM3_CHECK(!c.Stop(51000));
    }
}
KM3_TEST(compatible_send_failures_are_not_recovered_by_old_or_zero_state) {
    for (bool fail_fc : {false, true}) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
        if (!fail_fc)
            bus.fail_send = true;
        const auto fd_result = c.Tick(1000);
        KM3_CHECK_EQ(fd_result.ok(), fail_fc);
        if (fail_fc) {
            bus.fail_send = true;
            bus.rx.push_back(Reply(0xFFF7));
            KM3_CHECK(!c.Tick(11000));
        }
        bus.rx.push_back(Reply(0xFFF7, .3, 1));
        bus.rx.push_back(Reply(0, .3, 1));
        bus.fail_send = false;
        c.Tick(21000);
        c.Tick(41000);
        KM3_CHECK_EQ(bus.sent.size(), fail_fc ? 2u : 1u);
        KM3_CHECK(c.Snapshot(41000).special_phase == driver::Phase::Unknown);
        KM3_CHECK(c.Snapshot(41000).safety_latched);
        KM3_CHECK(c.Snapshot(41000).disable_admitted);
        KM3_CHECK(!c.Stop(41000));
        KM3_CHECK(!c.Snapshot(41000).holding);
    }
}
KM3_TEST(compatible_direct_enable_unknown_cannot_recover_from_cached_enabled_state) {
    for (bool send_failure : {false, true}) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        bus.rx.push_back(Reply(0, .2, 1));
        KM3_REQUIRE(c.Tick(1000));
        KM3_REQUIRE(c.Enable(1000));
        bus.fail_send = send_failure;
        KM3_CHECK_EQ(c.Tick(1000).ok(), !send_failure);
        bus.fail_send = false;
        if (!send_failure)
            KM3_CHECK(!c.Tick(31000));
        bus.rx.push_back(Reply(0xFFF7, .2, 1));
        bus.rx.push_back(Reply(0, .2, 1));
        c.Tick(41000);
        KM3_CHECK(c.Snapshot(41000).disable_admitted);
        KM3_CHECK(c.Snapshot(41000).special_phase == driver::Phase::Unknown);
        KM3_CHECK(!c.Stop(41000));
        c.Tick(51000);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
        KM3_CHECK(!c.Snapshot(51000).holding);
    }
}
KM3_TEST(compatible_direct_special_receive_error_retires_window_without_auto_recovery) {
    for (bool enable : {false, true}) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        bus.rx.push_back(Reply(0, .2, 1));
        KM3_REQUIRE(c.Tick(1000));
        KM3_REQUIRE(enable ? c.Enable(1000) : c.Disable(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        bus.receive_error = ErrorCode::EDeviceOffline;
        KM3_CHECK(!c.Tick(11000));
        const auto failed = c.Snapshot(11000);
        KM3_CHECK(failed.special_phase == driver::Phase::Unknown);
        KM3_CHECK_EQ(failed.pending_msgid, 0);
        KM3_CHECK(failed.disable_admitted && failed.safety_latched);
        bus.receive_error = ErrorCode::Ok;
        bus.rx.push_back(Reply(0xFFF7, .3, 1));
        bus.rx.push_back(Reply(0, .3, 1));
        KM3_REQUIRE(c.Tick(21000));
        KM3_CHECK(c.Snapshot(21000).error == ErrorCode::EDeviceOffline);
        KM3_CHECK(!c.Snapshot(21000).holding);
        KM3_CHECK(!c.Stop(21000));
        KM3_CHECK_EQ(bus.sent.size(), 1u);
    }
}
KM3_TEST(compatible_policy_does_not_relax_ef_or_ordinary_zero_mid_semantics) {
    {
        FakeCan invalid_bus;
        auto invalid_config = CompatibleOptions();
        invalid_config.special_reply_policy = static_cast<SpecialReplyPolicy>(99);
        Controller invalid(invalid_bus, invalid_config);
        KM3_CHECK(!invalid.IsConfigured());
        KM3_CHECK(!invalid.Disable(1000, true, true));
        KM3_CHECK(invalid_bus.sent.empty());
    }
    FakeCan bus;
    Controller c(bus, CompatibleOptions());
    bus.rx.push_back(Reply(0, .5));
    KM3_REQUIRE(c.Tick(1000));
    KM3_REQUIRE(c.SetSoftwareZero(1000));
    KM3_REQUIRE(c.MechanicalZero(1000, true, true));
    KM3_REQUIRE(c.Tick(1000));
    const auto before = c.Snapshot(1000);
    bus.rx.push_back(Reply(0xFFF7, 0));
    KM3_REQUIRE(c.Tick(11000));
    KM3_CHECK_EQ(c.Snapshot(11000).sample_seq, before.sample_seq);
    KM3_CHECK_EQ(c.Snapshot(11000).special_observation_count, 0u);
    KM3_CHECK(!c.Tick(31000));
    KM3_CHECK(c.Snapshot(31000).special_command == SpecialCommand::MechanicalZero);
    KM3_CHECK(c.Snapshot(31000).special_phase == driver::Phase::Unknown);
    bus.rx.push_back(Reply(0, .5));
    KM3_REQUIRE(c.Tick(32000));
    KM3_CHECK_EQ(c.Snapshot(32000).position_deg, 0.);
    KM3_CHECK(c.Snapshot(32000).observation_source == ObservationSource::ZeroMsgid);
    KM3_CHECK(!c.Tick(31999));  // A future-dated cached sample cannot be made fresh.
}
KM3_TEST(feedback_speed_guard_defaults_off_and_high_speed_keeps_healthy_hold_move_and_matching) {
    FakeCan bus;
    auto options = NoFeedbackSpeedGuardOptions();
    KM3_CHECK(!Config{}.feedback_speed_guard_enabled);
    KM3_CHECK(!options.feedback_speed_guard_enabled);
    Controller c(bus, options);
    KM3_CHECK(!c.Configuration().feedback_speed_guard_enabled);
    bus.rx.push_back(Reply(0, .3, 0, .117));
    KM3_REQUIRE(c.Tick(1000));
    KM3_REQUIRE(c.Enable(1000));  // Admission and send-time revalidation allow measured speed.
    KM3_REQUIRE(c.Tick(1000));
    bus.rx.push_back(Reply(Id(bus.sent.back()), .3, 1, .117));
    KM3_REQUIRE(c.Tick(11000));
    auto held = c.Snapshot(11000);
    KM3_CHECK(held.fresh && held.enabled && held.holding && !held.safety_latched);
    KM3_CHECK(!held.feedback_speed_guard_enabled);
    KM3_CHECK(held.feedback.velocity_rad_s > options.max_speed_rad_s);
    bus.rx.push_back(Reply(Id(bus.sent.back()), .3, 1, .117));
    KM3_REQUIRE(c.Tick(12000));
    const auto normal = c.Snapshot(12000);
    KM3_CHECK(normal.phase == driver::Phase::Confirmed);
    KM3_CHECK_EQ(normal.matched_reply_count, 1u);
    KM3_CHECK_EQ(normal.matched_reply_mono_us, 12000u);
    KM3_REQUIRE(c.ReviewTargetDeg(normal.position_deg + 1, 12000));
    KM3_CHECK(!c.SetSpeedDegS(RadToDeg(options.max_speed_rad_s) * 2, 12000));
    KM3_CHECK(!c.SetSpeedDegS(1, 12000));
    KM3_REQUIRE(c.SetTargetDeg(normal.position_deg + 1, 12000));
    const auto start = c.Snapshot(12000).target_deg;
    double previous = start;
    for (unsigned i = 0; i < 10; ++i) {
        const auto now = 21000ULL + i * 10000ULL;
        if (i)
            bus.rx.push_back(Reply(Id(bus.sent.back()), .3, 1, .117));
        KM3_REQUIRE(c.Tick(now));
        const auto moving = c.Snapshot(now);
        KM3_CHECK(moving.moving && !moving.holding && !moving.safety_latched);
        KM3_CHECK(moving.error == ErrorCode::Ok);
        KM3_CHECK_EQ(moving.target_deg, moving.goal_deg);
        KM3_CHECK(i == 0 || moving.target_deg == previous);
        previous = moving.target_deg;
    }
    KM3_CHECK(previous > start);  // The first Control carries the complete native target.
    KM3_CHECK_EQ(c.Snapshot(111000).matched_reply_count, 10u);
}
KM3_TEST(feedback_speed_guard_off_accepts_high_speed_direct_fd_and_capture_for_both_policies) {
    for (auto policy : {SpecialReplyPolicy::Strict, SpecialReplyPolicy::StateObservation}) {
        for (bool capture : {false, true}) {
            FakeCan bus;
            auto options = NoFeedbackSpeedGuardOptions();
            options.special_reply_policy = policy;
            Controller c(bus, options);
            KM3_REQUIRE(capture ? c.EnableWithCapture(1000, true, true)
                                : c.Disable(1000, true, true));
            KM3_REQUIRE(c.Tick(1000));
            bus.rx.push_back(Reply(
                policy == SpecialReplyPolicy::Strict ? Id(bus.sent.back()) : 0xFFF7, .3, 0, .117));
            KM3_REQUIRE(c.Tick(11000));
            if (!capture) {
                const auto disabled = c.Snapshot(11000);
                KM3_CHECK(disabled.fresh && !disabled.enabled && !disabled.safety_latched);
                KM3_CHECK(disabled.disable_admitted);
                KM3_REQUIRE(c.Enable(12000));
                KM3_REQUIRE(c.Tick(12000));
            }
            KM3_CHECK_EQ(bus.sent.size(), 2u);
            KM3_CHECK_EQ(bus.sent.back().data[31], 0xFC);
            bus.rx.push_back(Reply(
                policy == SpecialReplyPolicy::Strict ? Id(bus.sent.back()) : 0xFFF7, .3, 1, .117));
            KM3_REQUIRE(c.Tick(22000));
            const auto enabled = c.Snapshot(22000);
            KM3_CHECK(enabled.holding && enabled.fresh && enabled.enabled);
            KM3_CHECK(!enabled.safety_latched && !enabled.enable_capture_active);
            KM3_CHECK(enabled.special_phase == (policy == SpecialReplyPolicy::Strict
                                                    ? driver::Phase::Confirmed
                                                    : driver::Phase::Unknown));
            KM3_CHECK_EQ(bus.sent.size(), 3u);
        }
    }
}
KM3_TEST(feedback_speed_guard_off_preserves_capture_fault_torque_and_timeout_rejection) {
    for (unsigned reason = 0; reason < 3; ++reason) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        KM3_REQUIRE(c.EnableWithCapture(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        if (reason < 2) {
            auto frame = Reply(0xFFF7, .3, reason == 0 ? 2 : 0, .117);
            if (reason == 1)
                frame.data[6] = frame.data[7] = 0xFF;
            bus.rx.push_back(frame);
            bus.rx.push_back(Reply(0xFFF7, .3, 0, .117));
        }
        KM3_CHECK(!c.Tick(reason == 2 ? 31000 : 11000));
        c.Tick(41000);
        const auto failed = c.Snapshot(41000);
        KM3_CHECK(failed.safety_latched && !failed.holding && !failed.enable_capture_active);
        KM3_CHECK(failed.error != ErrorCode::Ok);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
    }
}
KM3_TEST(feedback_speed_guard_off_preserves_zero_stationarity_and_hold_torque_model) {
    for (bool enabled : {false, true}) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        bus.rx.push_back(Reply(0, .3, enabled ? 1 : 0, .117));
        KM3_REQUIRE(c.Tick(1000));
        KM3_CHECK(!c.SetSoftwareZero(1000));
        KM3_CHECK(!c.MechanicalZero(1000, true, true));
        KM3_CHECK(bus.sent.empty());
    }
    FakeCan bus;
    auto options = NoFeedbackSpeedGuardOptions();
    options.kd = 5;
    Controller c(bus, options);
    Ready(bus, c);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1, 1));
    const auto before = bus.sent.size();
    KM3_CHECK(!c.Tick(21000));  // Kd * measured speed exceeds the original torque budget.
    const auto rejected = c.Snapshot(21000);
    KM3_CHECK(rejected.safety_latched && !rejected.holding);
    KM3_CHECK(rejected.error == ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(rejected.matched_reply_count, 1u);  // Not misclassified as speed rejection.
    KM3_CHECK_EQ(bus.sent.size(), before);
}
KM3_TEST(zero_capture_enabled_uses_one_fd_then_strict_ef_without_enable_or_hold) {
    FakeCan bus;
    Controller c(bus, NoFeedbackSpeedGuardOptions());
    bus.rx.push_back(Reply(0, 1, 1));
    KM3_REQUIRE(c.Tick(1000));
    KM3_REQUIRE(c.SetSoftwareZero(1000));
    KM3_CHECK(!c.MechanicalZero(1000, true, true));  // Original direct API stays guarded.
    KM3_CHECK(!c.MechanicalZeroWithCapture(1000, false, true));
    KM3_CHECK(!c.MechanicalZeroWithCapture(1000, true, false));
    KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true));
    KM3_REQUIRE(c.Tick(1000));
    KM3_REQUIRE(bus.sent.size() == 1);
    KM3_CHECK_EQ(bus.sent[0].data[31], 0xFD);
    bus.rx.push_back(Reply(0x7777, 1, 0, -.001));
    KM3_REQUIRE(c.Tick(2000));
    KM3_REQUIRE(bus.sent.size() == 2);
    KM3_CHECK_EQ(bus.sent[1].data[31], 0xEF);
    auto state = c.Snapshot(2000);
    KM3_CHECK(state.zero_operation.active && state.disable_admitted);
    KM3_CHECK(state.zero_operation.fd_phase == driver::Phase::Unknown);
    KM3_CHECK(state.zero_operation.ef_phase == driver::Phase::Sent);
    KM3_CHECK(state.capture_disable_phase == driver::Phase::Unknown);
    KM3_CHECK(!state.enable_capture_active);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 0, -.001));
    KM3_REQUIRE(c.Tick(3000));
    state = c.Snapshot(3000);
    KM3_CHECK(!state.zero_operation.active && !state.host_action_active && !state.enabled);
    KM3_CHECK(state.zero_operation.phase == driver::Phase::Confirmed);
    KM3_CHECK(state.zero_operation.zero_readback_confirmed && state.position_deg == 0);
    KM3_CHECK(state.zero_operation.fd_admitted && state.zero_operation.ef_admitted);
    KM3_CHECK(state.special_command == SpecialCommand::MechanicalZero);
    KM3_CHECK(state.special_phase == driver::Phase::Confirmed);
    KM3_CHECK(!state.holding && !state.stationary_observed && !state.disabled_exit_observed);
    for (auto now : {4000u, 40000u, 200000u}) c.Tick(now);
    KM3_CHECK_EQ(bus.sent.size(), 2u);
    KM3_CHECK(c.Snapshot(200000).zero_operation.phase == driver::Phase::Confirmed);
}
KM3_TEST(zero_capture_stale_and_fresh_disabled_paths_have_bounded_independent_stages) {
    for (bool stale : {false, true}) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        bus.rx.push_back(Reply(0, .5, 0));
        c.Tick(1000);
        const std::uint64_t start = stale ? 200000 : 2000;
        KM3_REQUIRE(c.MechanicalZeroWithCapture(start, true, true));
        KM3_REQUIRE(c.Tick(start));
        KM3_CHECK_EQ(bus.sent.back().data[31], stale ? 0xFD : 0xEF);
        if (stale) {
            bus.rx.push_back(Reply(Id(bus.sent.back()), .5, 0));
            KM3_REQUIRE(c.Tick(start + 1000));
            KM3_CHECK_EQ(bus.sent.back().data[31], 0xEF);
        }
        const auto ef_start = stale ? start + 1000 : start;
        bus.rx.push_back(Reply(Id(bus.sent.back()), kPositionMaxRad / 32767, 0));
        KM3_REQUIRE(c.Tick(ef_start + 1000));
        const auto op = c.Snapshot(ef_start + 1000).zero_operation;
        KM3_CHECK(op.phase == driver::Phase::Confirmed && op.zero_readback_confirmed);
        KM3_CHECK(op.used_capture == stale && op.fd_admitted == stale);
        KM3_CHECK(!stale || op.fd_phase == driver::Phase::Confirmed);
        KM3_CHECK_EQ(bus.sent.size(), stale ? 2u : 1u);
    }
}
KM3_TEST(zero_capture_fd_safety_stays_strict_when_feedback_speed_guard_is_off) {
    for (unsigned failure = 0; failure < 4; ++failure) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        const auto status = failure == 0 ? 1 : failure == 1 ? 2 : 0;
        const auto velocity = failure == 2 ? .011 : 0;
        const auto torque = failure == 3 ? 2.2 : 0;
        bus.rx.push_back(Reply(Id(bus.sent.back()), .5, status, velocity, torque));
        KM3_CHECK(!c.Tick(2000));
        const auto state = c.Snapshot(2000);
        KM3_CHECK(!state.zero_operation.active && !state.zero_operation.ef_admitted);
        KM3_CHECK(state.zero_operation.phase == driver::Phase::Failed);
        KM3_CHECK(state.zero_operation.fd_phase == driver::Phase::Failed);
        KM3_CHECK(state.disable_admitted && state.safety_latched);
        bus.rx.push_back(Reply(0, .5, 0));
        c.Tick(3000);
        c.Stop(4000);
        c.Tick(5000);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
    }
}
KM3_TEST(zero_capture_ef_requires_strict_matching_zero_and_safe_disabled_readback) {
    for (unsigned failure = 0; failure < 8; ++failure) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        bus.rx.push_back(Reply(0, 1, 0));
        c.Tick(1000);
        c.SetSoftwareZero(1000);
        KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        auto frame = Reply(failure == 0   ? 0
                           : failure == 1 ? 0x4321
                                          : Id(bus.sent.back()),
                           failure == 3 ? .1 : 0,
                           failure == 4   ? 1
                           : failure == 5 ? 2
                                          : 0,
                           failure == 6 ? .011 : 0, failure == 7 ? 2.2 : 0);
        if (failure == 2)
            frame.id = 4;  // Wrong joint cannot qualify or refresh state.
        bus.rx.push_back(frame);
        c.Tick(2000);
        if (failure < 3) {
            KM3_CHECK(c.Snapshot(2000).zero_operation.active);
            KM3_CHECK(!c.Tick(31000));
        }
        const auto state = c.Snapshot(31000);
        KM3_CHECK(!state.zero_operation.active && !state.zero_operation.zero_readback_confirmed);
        KM3_CHECK(state.zero_operation.phase ==
                  (failure < 3 ? driver::Phase::Unknown : driver::Phase::Failed));
        KM3_CHECK(state.zero_operation.ef_phase == state.zero_operation.phase);
        // Software zero stays at the original 1 rad when EF readback did not qualify.
        KM3_CHECK(std::abs(state.position_deg - RadToDeg(state.feedback.position_rad - 1)) < .03);
        c.Tick(32000);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
    }
}
KM3_TEST(zero_capture_cancel_at_all_unsent_and_pending_boundaries_is_terminal) {
    for (unsigned stage = 0; stage < 4; ++stage) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        std::atomic<bool> cancel{false};
        KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true, &cancel));
        if (stage) {
            KM3_REQUIRE(c.Tick(1000));
            if (stage > 1) {
                bus.rx.push_back(Reply(Id(bus.sent.back()), .5, 0));
                if (stage == 2) {
                    bus.cancel_on_receive = &cancel;
                    bus.cancel_poll = bus.polls + 2;  // after receiving FD, at empty RX
                }
                c.Tick(2000);
            }
        }
        cancel = true;
        c.Tick(3000);
        const auto op = c.Snapshot(3000).zero_operation;
        KM3_CHECK(!op.active && op.phase == driver::Phase::Unknown);
        KM3_CHECK(op.stage == ZeroStage::Finished && !op.zero_readback_confirmed);
        c.Tick(4000);
        KM3_CHECK_EQ(bus.sent.size(), stage == 0 ? 0u : stage == 3 ? 2u : 1u);
    }
}
KM3_TEST(zero_capture_send_receive_failures_and_fixed_deadlines_never_retry) {
    for (unsigned stage = 0; stage < 2; ++stage) {
        for (unsigned failure = 0; failure < 3; ++failure) {
            FakeCan bus;
            Controller c(bus, NoFeedbackSpeedGuardOptions());
            KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true));
            if (!stage && failure == 0)
                bus.fail_send = true;
            c.Tick(1000);
            if (stage) {
                if (failure == 0)
                    bus.fail_send = true;
                bus.rx.push_back(Reply(Id(bus.sent.back()), .5, 0));
                c.Tick(2000);
            }
            if (failure == 1)
                bus.receive_error = ErrorCode::EDeviceOffline;
            c.Tick(failure == 2 ? (stage ? 32000 : 31000) : 3000);
            const auto op = c.Snapshot(40000).zero_operation;
            KM3_CHECK(!op.active && op.phase == driver::Phase::Unknown);
            KM3_CHECK((stage ? op.ef_phase : op.fd_phase) == driver::Phase::Unknown);
            bus.fail_send = false;
            bus.receive_error = ErrorCode::Ok;
            bus.rx.push_back(Reply(0, 0, 0));
            c.Tick(40000);
            c.Stop(41000);
            c.Tick(42000);
            KM3_CHECK_EQ(bus.sent.size(), stage ? 2u : 1u);
        }
    }
}
KM3_TEST(zero_capture_flood_cannot_admit_ef_or_confirm_it_or_extend_deadlines) {
    for (bool ef_stage : {false, true}) {
        FakeCan bus;
        Controller c(bus, NoFeedbackSpeedGuardOptions());
        if (ef_stage) {
            bus.rx.push_back(Reply(0, .5, 0));
            c.Tick(1000);
        }
        KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true));
        KM3_REQUIRE(c.Tick(1000));
        for (unsigned i = 0; i < 32; ++i)
            bus.rx.push_back(Reply(Id(bus.sent.back()), ef_stage ? 0 : .5, 0));
        const auto polls_before = bus.polls;
        KM3_CHECK(c.Tick(2000).code() == ErrorCode::EDeviceBusy);
        KM3_CHECK_EQ(bus.polls - polls_before, 32u);
        KM3_CHECK(c.Snapshot(2000).zero_operation.active);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
        KM3_CHECK(!c.Tick(31000));
        const auto op = c.Snapshot(31000).zero_operation;
        KM3_CHECK(!op.active && op.phase == driver::Phase::Unknown);
        KM3_CHECK(!op.zero_readback_confirmed);
        KM3_CHECK_EQ(bus.sent.size(), 1u);
    }
}
KM3_TEST(zero_capture_cancel_after_matching_ef_before_final_empty_check_is_unknown) {
    FakeCan bus;
    Controller c(bus, NoFeedbackSpeedGuardOptions());
    std::atomic<bool> cancel{false};
    bus.rx.push_back(Reply(0, .5, 0));
    c.Tick(1000);
    KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true, &cancel));
    KM3_REQUIRE(c.Tick(1000));
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 0));
    bus.cancel_on_receive = &cancel;
    bus.cancel_poll = bus.polls + 2;
    c.Tick(2000);
    const auto op = c.Snapshot(2000).zero_operation;
    KM3_CHECK(!op.active && op.phase == driver::Phase::Unknown);
    KM3_CHECK(!op.zero_readback_confirmed && op.ef_phase == driver::Phase::Unknown);
    KM3_CHECK_EQ(bus.sent.size(), 1u);
}
KM3_TEST(zero_capture_can_acquire_after_host_stale_latch_without_clearing_it) {
    FakeCan bus;
    Controller c(bus, NoFeedbackSpeedGuardOptions());
    KM3_CHECK(!c.Stop(1000));
    KM3_REQUIRE(c.Snapshot(1000).safety_latched);
    KM3_REQUIRE(c.MechanicalZeroWithCapture(2000, true, true));
    KM3_REQUIRE(c.Tick(2000));
    bus.rx.push_back(Reply(Id(bus.sent.back()), .5, 0));
    KM3_REQUIRE(c.Tick(3000));
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 0));
    KM3_REQUIRE(c.Tick(4000));
    const auto state = c.Snapshot(4000);
    KM3_CHECK(state.zero_operation.phase == driver::Phase::Confirmed);
    KM3_CHECK(state.zero_operation.zero_readback_confirmed && state.safety_latched);
    KM3_CHECK(!state.holding && !state.enabled && !state.host_action_active);
    KM3_CHECK_EQ(bus.sent.size(), 2u);
}
KM3_TEST(zero_capture_cancel_after_ef_admission_cannot_retract_or_confirm_it) {
    FakeCan bus;
    Controller c(bus, NoFeedbackSpeedGuardOptions());
    std::atomic<bool> cancel{false};
    bus.rx.push_back(Reply(0, .5, 0));
    c.Tick(1000);
    KM3_REQUIRE(c.MechanicalZeroWithCapture(1000, true, true, &cancel));
    bus.barrier = FakeCan::Barrier::ZeroSend;
    std::thread worker([&] { c.Tick(1000); });
    while (!bus.barrier_entered.load()) std::this_thread::yield();
    cancel = true;
    bus.release_barrier = true;
    worker.join();
    KM3_REQUIRE(bus.sent.size() == 1);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 0));
    c.Tick(2000);
    const auto op = c.Snapshot(2000).zero_operation;
    KM3_CHECK(!op.active && op.ef_admitted && op.ef_phase == driver::Phase::Unknown);
    KM3_CHECK(!op.zero_readback_confirmed && op.phase == driver::Phase::Unknown);
    KM3_CHECK_EQ(bus.sent.size(), 1u);
}
KM3_TEST(ordinary_control_fixed_reply_window_rejects_same_tick_and_deadline_replies) {
    for (const std::uint64_t delta : {0ULL, 29999ULL, 30000ULL, 30001ULL}) {
        FakeCan bus;
        Controller axis(bus, CompatibleOptions());
        Ready(bus, axis);
        KM3_REQUIRE(axis.SetTargetDeg(1, 11000));
        Ack(bus, axis, 21000);
        const auto before = axis.Snapshot(21000);
        const auto sent = bus.sent.size();
        KM3_REQUIRE(before.trajectory_active && before.pending_msgid != 0);
        bus.rx.push_back(Reply(before.pending_msgid, .2, 1));
        PreparedTransmission tx;
        const auto status = axis.PrepareTick(21000 + delta, Id(bus.sent.back()) + 1, &tx);
        const auto state = axis.Snapshot(21000 + delta);
        if (delta == 29999) {
            KM3_CHECK(status);
            KM3_CHECK_EQ(state.phase, driver::Phase::Confirmed);
            KM3_CHECK_EQ(state.matched_reply_count, before.matched_reply_count + 1);
            KM3_CHECK_EQ(state.feedback_mono_us, 21000 + delta);
        } else {
            KM3_CHECK_EQ(state.matched_reply_count, before.matched_reply_count);
            KM3_CHECK_EQ(state.stable_samples, before.stable_samples);
            KM3_CHECK_EQ(state.feedback_mono_us, before.feedback_mono_us);
            KM3_CHECK_EQ(state.sample_seq, before.sample_seq);
            KM3_CHECK_EQ(state.target_deg, before.target_deg);
            if (delta == 0) {
                KM3_CHECK(status);
                KM3_CHECK_EQ(state.phase, driver::Phase::Sent);
                KM3_CHECK_EQ(state.pending_msgid, before.pending_msgid);
                KM3_CHECK_EQ(state.unmatched_count, before.unmatched_count + 1);
            } else {
                KM3_CHECK_EQ(status.code(), ErrorCode::ECommandTimeout);
                KM3_CHECK_EQ(state.phase, driver::Phase::Unknown);
                KM3_CHECK_EQ(state.pending_msgid, 0);
                KM3_CHECK(!state.trajectory_active && !state.holding && state.safety_latched);
                KM3_CHECK_EQ(tx.token, 0u);
                KM3_CHECK(!axis.SetTargetDeg(1, 21000 + delta));
                (void)axis.Tick(22000 + delta);
                KM3_CHECK_EQ(axis.Snapshot(22000 + delta).phase, driver::Phase::Unknown);
                KM3_CHECK_EQ(axis.Snapshot(22000 + delta).matched_reply_count,
                             before.matched_reply_count);
            }
        }
        if (tx.token)
            KM3_REQUIRE(axis.CancelPrepared(tx.token));
        KM3_CHECK_EQ(bus.sent.size(), sent);
    }
}
KM3_TEST(ordinary_hold_timeout_keeps_existing_target_without_late_anchor_or_ack) {
    FakeCan bus;
    Controller axis(bus, CompatibleOptions());
    Ready(bus, axis, 1000, .7);
    KM3_REQUIRE(axis.Stop(11000));
    const auto before = axis.Snapshot(11000);
    const auto sent = bus.sent.size();
    bus.rx.push_back(Reply(before.pending_msgid, .8, 1));
    KM3_CHECK_EQ(axis.Tick(41000).code(), ErrorCode::ECommandTimeout);
    const auto timed_out = axis.Snapshot(41000);
    KM3_CHECK_EQ(timed_out.phase, driver::Phase::Unknown);
    KM3_CHECK(timed_out.holding && !timed_out.trajectory_active);
    KM3_CHECK_EQ(timed_out.target_deg, before.target_deg);
    KM3_CHECK_EQ(timed_out.feedback_mono_us, before.feedback_mono_us);
    KM3_CHECK_EQ(timed_out.matched_reply_count, before.matched_reply_count);
    KM3_CHECK_EQ(bus.sent.size(), sent);
    KM3_REQUIRE(axis.Tick(51000));
    KM3_CHECK_EQ(bus.sent.size(), sent + 1);
    KM3_CHECK(Id(bus.sent.back()) != before.pending_msgid);
    KM3_CHECK_EQ(bus.sent.back().data[22], Reply(0, .7).data[2]);
    KM3_CHECK_EQ(bus.sent.back().data[23], Reply(0, .7).data[3]);
}
KM3_TEST(max_step_requires_full_position_quantum_and_boundary_progresses_both_directions) {
    // Signed codec uses 32768 negative intervals and 32767 positive intervals.
    // A global max-step must fit BOTH without silently increasing user limits.
    const double quantum = QuantizePositionRad(kPositionMaxRad / 32767).value();
    const double negative_quantum = -QuantizePositionRad(-kPositionMaxRad / 32768).value();
    KM3_CHECK_EQ(quantum, kPositionMaxRad / 32767);
    KM3_CHECK(negative_quantum < quantum);
    for (double step : {0.0001, negative_quantum, std::nextafter(quantum, 0.0)}) {
        FakeCan bus;
        auto config = CompatibleOptions();
        config.max_step_rad = step;
        Controller axis(bus, config);
        KM3_CHECK(!axis.IsConfigured());
        KM3_CHECK_EQ(axis.Tick(1000).code(), ErrorCode::EInvalidConfig);
        KM3_CHECK(bus.sent.empty());
    }
    for (double direction : {-1., 1.}) {
        FakeCan bus;
        auto config = CompatibleOptions();
        config.max_step_rad = quantum;
        Controller axis(bus, config);
        KM3_REQUIRE(axis.IsConfigured());
        KM3_CHECK_EQ(axis.Configuration().max_step_rad, quantum);
        Ready(bus, axis);
        KM3_REQUIRE(axis.SetTargetDeg(direction, 11000));
        double previous = 0;
        for (unsigned i = 0; i < 8; ++i) {
            Ack(bus, axis, 21000 + i * 10000);
            const auto position = DegToRad(axis.Snapshot(21000 + i * 10000).target_deg);
            KM3_CHECK_EQ(position, QuantizePositionRad(DegToRad(direction)).value());
            KM3_CHECK(direction * position >= direction * previous);
            previous = position;
        }
        KM3_CHECK(direction * previous > 0);
    }
    FakeCan bus;
    Controller default_axis(bus, CompatibleOptions());
    KM3_CHECK(default_axis.IsConfigured());
    KM3_CHECK_EQ(default_axis.Configuration().max_step_rad, .001);
}

KM3_TEST(mid0_after_control_timeout_refreshes_state_without_resuming_or_matching_motion) {
    for (bool moving : {false, true}) {
        FakeCan bus;
        Controller axis(bus, CompatibleOptions());
        Ready(bus, axis, 1000, .7);
        if (moving) {
            KM3_REQUIRE(axis.SetTargetDeg(RadToDeg(.7) + 1, 11000));
            Ack(bus, axis, 21000, .7);
        }
        const std::uint64_t sent_at = moving ? 21000 : 11000;
        const auto before = axis.Snapshot(sent_at);
        const auto sent = bus.sent.size();
        bus.rx.push_back(Reply(0, .8, 1));
        KM3_CHECK_EQ(axis.Tick(sent_at + 30000).code(), ErrorCode::ECommandTimeout);
        KM3_CHECK_EQ(axis.Snapshot(sent_at + 30000).phase, driver::Phase::Unknown);
        KM3_REQUIRE(axis.Tick(sent_at + 31000));
        const auto state = axis.Snapshot(sent_at + 31000);
        KM3_CHECK(state.fresh && state.observation_source == ObservationSource::ZeroMsgid);
        KM3_CHECK_EQ(state.feedback_mono_us, sent_at + 31000);
        KM3_CHECK_EQ(state.matched_reply_count, before.matched_reply_count);
        KM3_CHECK_EQ(state.stable_samples, 0u);
        KM3_CHECK_EQ(state.target_deg, before.target_deg);
        KM3_CHECK(!state.trajectory_active);
        if (moving) {
            KM3_CHECK_EQ(state.phase, driver::Phase::Unknown);
            KM3_CHECK_EQ(bus.sent.size(), sent);
            KM3_CHECK(!axis.CarryAuthorization(sent_at + 31000).allowed);
        } else {
            KM3_CHECK_EQ(bus.sent.size(), sent + 1);
            KM3_CHECK_EQ(bus.sent.back().data[22], Reply(0, .7).data[2]);
            KM3_CHECK_EQ(bus.sent.back().data[23], Reply(0, .7).data[3]);
        }
    }
}
KM3_TEST(disabled_neutral_permission_requires_own_fd_observation_and_never_fakes_freshness) {
    FakeCan bus;
    Controller axis(bus, CompatibleOptions());
    bus.rx.push_back(Reply());
    KM3_REQUIRE(axis.Tick(1000));
    KM3_CHECK(!axis.CarryAuthorization(1000).allowed);  // Startup data has no own FD.
    KM3_REQUIRE(axis.Disable(1000, true, true));
    KM3_CHECK(!axis.CarryAuthorization(1000).allowed);
    KM3_REQUIRE(axis.Tick(1000));
    KM3_CHECK(!axis.CarryAuthorization(1001).allowed);
    bus.rx.push_back(Reply(0));
    KM3_REQUIRE(axis.Tick(2000));
    const auto before = axis.Snapshot(2000);
    KM3_CHECK_EQ(before.phase, driver::Phase::Unknown);  // State observation, no FD ACK.
    const auto permit = axis.CarryAuthorization(502000);
    const auto after = axis.Snapshot(502000);
    KM3_CHECK(permit.allowed);
    KM3_CHECK(!after.fresh && !after.stationary_observed && !after.disabled_exit_observed);
    KM3_CHECK_EQ(after.phase, before.phase);
    KM3_CHECK_EQ(after.feedback_mono_us, before.feedback_mono_us);
    KM3_CHECK_EQ(after.matched_reply_count, before.matched_reply_count);
    const auto neutral = Encode(3, 1, {}).value();
    KM3_CHECK(
        std::equal(permit.hold_slot.begin(), permit.hold_slot.end(), neutral.data.begin() + 22));
    KM3_CHECK(!axis.CarryAuthorization(1999).allowed);
    KM3_REQUIRE(axis.Disable(502000, true, true));
    KM3_CHECK(!axis.CarryAuthorization(502000).allowed);
    KM3_REQUIRE(axis.Tick(502000));
    KM3_CHECK(!axis.CarryAuthorization(502001).allowed);
}
KM3_TEST(disabled_neutral_permission_is_revoked_by_unsafe_io_and_new_special_admission) {
    for (unsigned hazard = 0; hazard < 8; ++hazard) {
        FakeCan bus;
        Controller axis(bus, CompatibleOptions());
        KM3_REQUIRE(axis.Disable(1000, true, true));
        KM3_REQUIRE(axis.Tick(1000));
        bus.rx.push_back(Reply(0));
        KM3_REQUIRE(axis.Tick(2000));
        KM3_REQUIRE(axis.CarryAuthorization(2000).allowed);
        if (hazard < 3) {
            // Even valid but unmatched nonzero observations may revoke permission;
            // they cannot establish it or refresh the ordinary feedback cache.
            bus.rx.push_back(Reply(60000, 0,
                                   hazard == 0   ? 1
                                   : hazard == 1 ? 2
                                                 : 0,
                                   0, hazard == 2 ? 3 : 0));
            (void)axis.Tick(3000);
        } else if (hazard == 3) {
            bus.receive_error = ErrorCode::EDeviceError;
            KM3_CHECK(!axis.Tick(3000));
        } else {
            if (hazard == 4 || hazard == 7)
                KM3_REQUIRE(axis.Disable(3000, true, true));
            else if (hazard == 5)
                KM3_REQUIRE(axis.Enable(3000));
            else
                KM3_REQUIRE(axis.MechanicalZero(3000, true, true));
            bus.fail_send = hazard == 7;
            (void)axis.Tick(3000);
        }
        KM3_CHECK(!axis.CarryAuthorization(3001).allowed);
        KM3_CHECK(!axis.CarryAuthorization(503000).allowed);
    }
}
KM3_TEST(enabled_carry_requires_current_hold_and_unexpired_pending_deadline) {
    FakeCan bus;
    Controller axis(bus, CompatibleOptions());
    Ready(bus, axis, 1000, .7);
    const auto before = axis.Snapshot(11000);
    KM3_CHECK(axis.CarryAuthorization(40999).allowed);
    KM3_CHECK(!axis.CarryAuthorization(41000).allowed);
    KM3_CHECK(!axis.CarryAuthorization(111001).allowed);
    KM3_CHECK_EQ(axis.Snapshot(41000).phase, before.phase);  // Read-only permission.
    KM3_CHECK_EQ(axis.Snapshot(41000).matched_reply_count, before.matched_reply_count);
    KM3_REQUIRE(axis.SetTargetDeg(before.position_deg + 1, 11000));
    KM3_CHECK(!axis.CarryAuthorization(11001).allowed);
}

KM3_TEST(strict_healthy_zero_readback_authorizes_only_neutral_after_zero_apis) {
    for (unsigned api = 0; api < 3; ++api) {
        FakeCan bus;
        Controller axis(bus, CompatibleOptions());
        if (api == 2) {
            Ready(bus, axis, 1000, .7);
            Ack(bus, axis, 12000, .7);  // No pending HOLD before explicit m15.
            KM3_REQUIRE(axis.MechanicalZeroWithCapture(13000, true, true));
            KM3_REQUIRE(axis.Tick(13000));
            bus.rx.push_back(Reply(Id(bus.sent.back()), .7, 0));
            KM3_REQUIRE(axis.Tick(14000));  // Now strictly awaiting EF, not FD.
        } else {
            bus.rx.push_back(Reply(0, .7, 0));
            KM3_REQUIRE(axis.Tick(13000));
            KM3_REQUIRE(api == 0 ? axis.MechanicalZero(14000, true, true)
                                 : axis.MechanicalZeroWithCapture(14000, true, true));
            KM3_REQUIRE(axis.Tick(14000));
        }
        KM3_REQUIRE(bus.sent.back().data[31] == 0xEF);
        KM3_CHECK(!axis.CarryAuthorization(14001).allowed);
        bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 0));
        KM3_REQUIRE(axis.Tick(15000));
        const auto confirmed = axis.Snapshot(15000);
        KM3_REQUIRE(confirmed.phase == driver::Phase::Confirmed);
        KM3_CHECK(!confirmed.enabled && !confirmed.host_action_active);
        const auto permit = axis.CarryAuthorization(515000);
        KM3_CHECK(permit.allowed);
        const auto neutral = Encode(3, 1, {}).value();
        KM3_CHECK(std::equal(permit.hold_slot.begin(), permit.hold_slot.end(),
                             neutral.data.begin() + 22));
        const auto later = axis.Snapshot(515000);
        KM3_CHECK(!later.fresh && !later.stationary_observed && !later.disabled_exit_observed);
        KM3_CHECK_EQ(later.feedback_mono_us, confirmed.feedback_mono_us);
        KM3_CHECK_EQ(later.matched_reply_count, confirmed.matched_reply_count);
        KM3_CHECK_EQ(later.phase, driver::Phase::Confirmed);
    }
}
KM3_TEST(ef_noncausal_unsafe_same_tick_and_expired_readbacks_never_authorize_neutral) {
    for (bool capture : {false, true}) {
        for (unsigned hazard = 0; hazard < 8; ++hazard) {
            FakeCan bus;
            Controller axis(bus, CompatibleOptions());
            if (capture) {
                Ready(bus, axis, 1000, .7);
                Ack(bus, axis, 12000, .7);
                KM3_REQUIRE(axis.MechanicalZeroWithCapture(13000, true, true));
                KM3_REQUIRE(axis.Tick(13000));
                bus.rx.push_back(Reply(Id(bus.sent.back()), .7, 0));
                KM3_REQUIRE(axis.Tick(14000));
            } else {
                bus.rx.push_back(Reply(0, .7, 0));
                KM3_REQUIRE(axis.Tick(13000));
                KM3_REQUIRE(axis.MechanicalZero(14000, true, true));
                KM3_REQUIRE(axis.Tick(14000));
            }
            KM3_REQUIRE(bus.sent.back().data[31] == 0xEF);
            const auto id = Id(bus.sent.back());
            auto feedback = Reply(hazard == 3   ? std::uint16_t(id + 1)
                                  : hazard == 4 ? 0
                                                : id,
                                  hazard == 0 ? .1 : 0,
                                  hazard == 1   ? 1
                                  : hazard == 2 ? 2
                                                : 0);
            bus.rx.push_back(feedback);
            if (hazard == 7)
                bus.receive_error = ErrorCode::EDeviceError;
            const std::uint64_t now = hazard == 5 ? 44000 : hazard == 6 ? 14000 : 15000;
            (void)axis.Tick(now);
            KM3_CHECK(!axis.CarryAuthorization(now).allowed);
            KM3_CHECK(!axis.CarryAuthorization(now + 500000).allowed);
            KM3_CHECK(axis.Snapshot(now).phase != driver::Phase::Confirmed);
            KM3_CHECK_EQ(axis.Snapshot(now).matched_reply_count, capture ? 1u : 0u);
        }
    }
}

KM3_TEST(manual_recovery_stale_fault_sends_one_fc_then_new_feedback_hold) {
    for (const bool observation : {false, true}) {
        FakeCan bus;
        Controller c(bus, observation ? CompatibleOptions() : Options());
        bus.rx.push_back(Reply(0, 0.7, 4));
        (void)c.Tick(1000);
        KM3_CHECK(!c.Enable(1000));
        const auto now = 1000 + c.Configuration().feedback_max_age_us + 1000;
        KM3_CHECK(!c.Snapshot(now).fresh);
        std::atomic<bool> cancel{false};
        KM3_REQUIRE(c.RecoverFault(now, true, true, &cancel));
        KM3_REQUIRE(c.Tick(now));
        KM3_REQUIRE(bus.sent.size() == 1);
        KM3_CHECK_EQ(bus.sent[0].data[31], 0xFC);
        KM3_CHECK(c.Snapshot(now).recovery_active);
        const auto fc = Id(bus.sent.back());
        bus.rx.push_back(Reply(observation ? 0 : fc, 0.7, 1));
        KM3_REQUIRE(c.Tick(now + 10000));
        KM3_CHECK(c.Snapshot(now + 10000).holding);
        KM3_CHECK(c.Snapshot(now + 10000).recovery_active);
        KM3_CHECK_EQ(c.Snapshot(now + 10000).special_phase,
                     observation ? driver::Phase::Unknown : driver::Phase::Confirmed);
        KM3_REQUIRE(bus.sent.size() >= 2);
        KM3_CHECK(bus.sent.back().data[31] != 0xFD);
        bus.rx.push_back(Reply(Id(bus.sent.back()), 0.7, 1));
        KM3_REQUIRE(c.Tick(now + 20000));
        KM3_CHECK(!c.Snapshot(now + 20000).recovery_active);
        KM3_CHECK_EQ(c.Snapshot(now + 20000).recovery_phase, driver::Phase::Confirmed);
        unsigned fc_count = 0;
        for (const auto& frame : bus.sent) {
            if (frame.data[22] == 0xFF && frame.data[30] == 0xFF) {
                KM3_CHECK_EQ(frame.data[31], 0xFC);
                ++fc_count;
            }
        }
        KM3_CHECK_EQ(fc_count, 1u);
    }
}
KM3_TEST(manual_recovery_never_retries_persistent_fault_timeout_send_failure_or_cancel) {
    for (unsigned reason = 0; reason < 4; ++reason) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        bus.rx.push_back(Reply(0, 0.7, 4));
        (void)c.Tick(1000);
        std::atomic<bool> cancel{false};
        const std::uint64_t now = 1000000;
        KM3_REQUIRE(c.RecoverFault(now, true, true, &cancel));
        if (reason == 3)
            cancel.store(true);
        if (reason == 2)
            bus.fail_send = true;
        const auto sent = c.Tick(now);
        if (reason >= 2)
            KM3_CHECK(!sent);
        else {
            KM3_REQUIRE(sent);
            if (reason == 0)
                bus.rx.push_back(Reply(Id(bus.sent.back()), 0.7, 4));
            const auto result =
                c.Tick(now + (reason == 1 ? c.Configuration().reply_timeout_us : 10000));
            KM3_CHECK(!result);
        }
        KM3_CHECK(!c.Snapshot(now + 200000).recovery_active);
        const auto count = bus.sent.size();
        (void)c.Tick(now + 300000);
        KM3_CHECK_EQ(bus.sent.size(), count);
        for (const auto& frame : bus.sent) KM3_CHECK_EQ(frame.data[31], 0xFC);
        KM3_CHECK(bus.sent.size() <= 1);
    }
}
KM3_TEST(manual_recovery_stop_before_first_hold_and_unmatched_or_hot_reply_never_continue) {
    for (unsigned reason = 0; reason < 5; ++reason) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        auto old = Reply(0, 0.7, 4);
        if (reason == 3)
            old.data[8] = 125;  // 85 C
        bus.rx.push_back(old);
        (void)c.Tick(1000);
        std::atomic<bool> cancel{false};
        const std::uint64_t now = reason == 3 ? 1000 : 1000000;
        if (reason == 3) {
            KM3_CHECK(!c.RecoverFault(now, true, true, &cancel));
            KM3_CHECK(bus.sent.empty());
            continue;
        }
        KM3_REQUIRE(c.RecoverFault(now, true, true, &cancel));
        KM3_REQUIRE(c.Tick(now));
        const auto fc = Id(bus.sent.back());
        auto reply = Reply(fc, 0.7, 1);
        if (reason == 4)
            reply.data[8] = 130;  // 90 C, unsafe despite cleared bits
        bus.rx.push_back(reply);
        if (reason == 0) {
            PreparedTransmission prepared;
            KM3_REQUIRE(c.PrepareTick(now + 10000, fc + 1, &prepared));
            KM3_REQUIRE(prepared.token);
            cancel.store(true);
            (void)c.Stop(now + 10000);
        } else if (reason == 2) {
            KM3_CHECK(!c.Tick(now + c.Configuration().reply_timeout_us));  // exact deadline is late
        } else {
            const auto result = c.Tick(now + 10000);
            if (reason == 4)
                KM3_CHECK(!result);
            else {
                KM3_REQUIRE(result);
                KM3_CHECK(!c.Tick(now + 10000 + c.Configuration().reply_timeout_us));
            }
        }
        const auto count = bus.sent.size();
        (void)c.Tick(now + 300000);
        KM3_CHECK_EQ(bus.sent.size(), count);
        KM3_CHECK(!c.Snapshot(now + 300000).recovery_active);
        KM3_CHECK(!c.Snapshot(now + 300000).holding);
        if (reason != 1)
            KM3_CHECK_EQ(count, 1u);
    }
}
KM3_TEST(manual_recovery_new_danger_before_first_hold_match_cannot_be_washed_by_good_reply) {
    for (unsigned reason = 0; reason < 5; ++reason) {
        FakeCan bus;
        Controller c(bus, CompatibleOptions());
        bus.rx.push_back(Reply(0, 0.7, 4));
        (void)c.Tick(1000);
        const std::uint64_t now = 1000000;
        KM3_REQUIRE(c.RecoverFault(now, true, true));
        KM3_REQUIRE(c.Tick(now));
        bus.rx.push_back(Reply(Id(bus.sent.back()), 0.7, 1));
        KM3_REQUIRE(c.Tick(now + 10000));
        KM3_REQUIRE(bus.sent.size() == 2);
        const auto hold = Id(bus.sent.back());
        auto unsafe = Reply(0, 0.7, reason == 0 ? 5 : reason == 1 ? 0 : 1);
        if (reason == 2)
            unsafe.data[8] = 130;
        if (reason == 3)
            unsafe = Reply(0, 0.7, 1, 0.1);
        if (reason == 4)
            unsafe = Reply(0, 0.7, 1, 0, 3);
        bus.rx.push_back(unsafe);
        bus.rx.push_back(Reply(hold, 0.7, 1));
        (void)c.Tick(now + 20000);
        const auto final = c.Snapshot(now + 20000);
        KM3_CHECK(!final.recovery_active);
        KM3_CHECK_EQ(final.recovery_phase, driver::Phase::Failed);
        KM3_CHECK(final.safety_latched && !final.holding);
        KM3_CHECK_EQ(bus.sent.size(), 2u);
        KM3_CHECK_EQ(final.recovery_error, ErrorCode::ECommandRejected);
        bus.rx.push_back(Reply(0, 0.7, 1));
        (void)c.Tick(now + 30000);
        KM3_CHECK_EQ(c.Snapshot(now + 30000).recovery_phase, driver::Phase::Failed);
        KM3_CHECK_EQ(c.Snapshot(now + 30000).recovery_error, ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(bus.sent.size(), 2u);
    }
}
KM3_TEST(bench_debug_bypasses_only_software_range_and_host_torque_budget) {
    for (bool debug : {false, true}) {
        FakeCan bus;
        auto options = NoFeedbackSpeedGuardOptions();
        options.kp = 500;
        options.lift.deg.range_min = -1;
        options.lift.deg.range_max = 1;
        options.software_position_limits_enabled = !debug;
        options.host_torque_limit_enabled = !debug;
        Controller c(bus, options);
        Ready(bus, c);
        KM3_CHECK_EQ(c.Configuration().torque_limit_nm, 2.1);
        KM3_CHECK(!c.SetTargetDeg(std::numeric_limits<double>::quiet_NaN(), 11000));
        KM3_CHECK(!c.SetTargetDeg(std::numeric_limits<double>::infinity(), 11000));
        KM3_CHECK(!c.SetTargetDeg(720, 11000));
        const auto before = bus.sent.size();
        if (!debug) {
            KM3_CHECK(!c.SetTargetDeg(200, 11000));
            // Inside software range, but encoded demand exceeds host torque.
            KM3_CHECK(!c.SetTargetDeg(.5, 11000));
            KM3_CHECK_EQ(bus.sent.size(), before);
            continue;
        }
        KM3_REQUIRE(c.SetTargetDeg(200, 11000));
        KM3_CHECK(c.Snapshot(11000).final_predicted_nm > kTorqueMaxNm);
        Ack(bus, c, 21000);
        auto expected = Encode(3, 1, {DegToRad(200), 0, 500, options.kd, 0}).value();
        KM3_REQUIRE(bus.sent.size() > before);
        KM3_CHECK(std::equal(expected.data.begin() + 22, expected.data.begin() + 32,
                             bus.sent.back().data.begin() + 22));
        // Actual decoded torque also exceeds the old cached budget. Debug
        // preserves numeric validity and the remaining carry/expiry guards.
        bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1, 0, 70));
        KM3_REQUIRE(c.Tick(31000));
        KM3_CHECK(c.Snapshot(31000).feedback.torque_nm > 69);
        KM3_CHECK(c.CarryAuthorization(31000).allowed);
        KM3_CHECK(!c.CarryAuthorization(500000).allowed);
        KM3_REQUIRE(c.Stop(31000));
        KM3_CHECK(!c.Snapshot(31000).trajectory_active);
        bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 5, 0, 70));
        const auto sent = bus.sent.size();
        (void)c.Tick(41000);
        KM3_CHECK_EQ(bus.sent.size(), sent);
        KM3_CHECK(!c.CarryAuthorization(41000).allowed);
        KM3_CHECK(!c.ReviewTargetDeg(200, 41000));
    }
}
KM3_TEST(bench_debug_guards_are_independent_and_defaults_stay_enabled) {
    KM3_CHECK(Config{}.software_position_limits_enabled);
    KM3_CHECK(Config{}.host_torque_limit_enabled);
    for (bool range_only : {false, true}) {
        FakeCan bus;
        auto options = NoFeedbackSpeedGuardOptions();
        options.kp = 500;
        options.lift.deg = {true, -1, 1, .1};
        options.software_position_limits_enabled = !range_only;
        options.host_torque_limit_enabled = range_only;
        Controller c(bus, options);
        Ready(bus, c);
        KM3_CHECK(!c.SetTargetDeg(200, 11000));
    }
}
KM3_TEST(bench_debug_tuning_preserves_gains_validity_and_changes_future_wire_bytes) {
    FakeCan bus;
    auto options = NoFeedbackSpeedGuardOptions();
    options.software_position_limits_enabled = false;
    options.host_torque_limit_enabled = false;
    Controller c(bus, options);
    Ready(bus, c);
    for (unsigned i = 2; i <= 50; ++i) Ack(bus, c, 1000 + i * 10000);
    const auto now = 501000ULL;
    KM3_REQUIRE(c.Snapshot(now).stationary_observed);
    const auto admitted = bus.sent.back();
    const auto count = bus.sent.size();
    KM3_CHECK(!c.SetTuning(0, 1, 2.1, now));
    KM3_CHECK(!c.SetTuning(1e-6, 1, 2.1, now));
    KM3_CHECK(!c.SetTuning(1, 1e-6, 2.1, now));
    KM3_CHECK(!c.SetTuning(501, 1, 2.1, now));
    KM3_REQUIRE(c.SetTuning(450, .3, 2.1, now));
    KM3_CHECK_EQ(bus.sent.size(), count);  // Host edit itself emits nothing.
    KM3_CHECK(bus.sent.back().data == admitted.data);
    KM3_REQUIRE(c.SetTargetDeg(200, now));
    Ack(bus, c, now + 10000);
    const auto expected = Encode(3, 1, {DegToRad(200), 0, 450, .3, 0}).value();
    KM3_CHECK(std::equal(expected.data.begin() + 22, expected.data.begin() + 32,
                         bus.sent.back().data.begin() + 22));
    KM3_CHECK(c.Snapshot(now + 10000).final_predicted_nm > kTorqueMaxNm);
}
namespace {
Config StepDebugOptions() {
    auto options = NoFeedbackSpeedGuardOptions();
    options.software_position_limits_enabled = false;
    options.host_torque_limit_enabled = false;
    options.lift.deg.tolerance = 0.001;
    return options;
}
std::uint64_t StableStepBoundary(FakeCan& bus, Controller& c) {
    Ready(bus, c);
    for (unsigned i = 2; i <= 50; ++i)
        Ack(bus, c, 1000 + i * 10000);
    // Drain the last normal ACK without sending another HOLD.
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
    PreparedTransmission proposal;
    KM3_CHECK(c.PrepareTick(501001, 200, &proposal));
    KM3_CHECK(!proposal.token);
    KM3_CHECK(c.Snapshot(501001).stationary_observed);
    return 501001;
}
void CheckStepSlot(const CanFrame& frame, std::uint8_t low, std::uint8_t high = 0x80) {
    // Independent vendor wire literals: no Encode/Decode-derived expectation.
    const std::array<std::uint8_t, 10> expected =
        {low, high, 0x00, 0x80, 0x89, 0x01, 0x33, 0x33, 0x00, 0x80};
    KM3_CHECK(std::equal(expected.begin(), expected.end(), frame.data.begin() + 22));
}
}
KM3_TEST(debug_step_exact_three_frames_cancel_delay_and_native_default) {
    FakeCan bus;
    Controller c(bus, StepDebugOptions());
    const auto start = StableStepBoundary(bus, c);
    const auto held = c.Snapshot(start).target_deg;
    const auto sent = bus.sent.size();
    KM3_REQUIRE(c.SetMotionMode(MotionMode::HostStep, RadToDeg(.1), RadToDeg(.001), start));
    KM3_CHECK_EQ(bus.sent.size(), sent);
    KM3_CHECK_EQ(c.Snapshot(start).target_deg, held);
    KM3_REQUIRE(c.SetTargetDeg(RadToDeg(.01), start));
    PreparedTransmission cancelled;
    KM3_REQUIRE(c.PrepareTick(start + 10000, 201, &cancelled));
    KM3_REQUIRE(cancelled.token);
    CheckStepSlot(cancelled.frame, 2);
    KM3_REQUIRE(c.CancelPrepared(cancelled.token));
    KM3_CHECK_EQ(c.Snapshot(start + 10000).target_deg, held);
    KM3_REQUIRE(c.Tick(start + 20000));
    CheckStepSlot(bus.sent.back(), 2);
    Ack(bus, c, start + 30000);
    CheckStepSlot(bus.sent.back(), 4);
    // A delayed turn never earns extra travel credit.
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
    KM3_REQUIRE(c.Tick(start + 55000));
    CheckStepSlot(bus.sent.back(), 6);
    const auto observed = c.Snapshot(start + 55000);
    KM3_CHECK_EQ(observed.position_deg, 0);
    KM3_CHECK(observed.reference_sent);
    KM3_CHECK(!observed.reference_complete);
    KM3_CHECK(!observed.native_target_sent);
    KM3_CHECK(!observed.native_arrival_observed);
    KM3_CHECK(observed.trajectory_active);
    KM3_CHECK(!c.SetMotionMode(MotionMode::NativePosition, RadToDeg(.1), RadToDeg(.001), start + 55000));
    FakeCan native_bus;
    Controller native(native_bus, StepDebugOptions());
    const auto native_start = StableStepBoundary(native_bus, native);
    KM3_REQUIRE(native.SetTargetDeg(RadToDeg(.01), native_start));
    KM3_REQUIRE(native.Tick(native_start + 10000));
    CheckStepSlot(native_bus.sent.back(), 0x1a);
}
KM3_TEST(debug_step_speed_budget_preserves_existing_speed_range_and_ack_bound) {
    FakeCan bus;
    auto options = StepDebugOptions();
    Controller c(bus, options);
    const auto start = StableStepBoundary(bus, c);
    KM3_CHECK(!c.SetMotionMode(MotionMode::HostStep, std::numeric_limits<double>::denorm_min(),
                              RadToDeg(.001), start));
    KM3_CHECK(!c.SetMotionMode(MotionMode::HostStep, RadToDeg(.10001), RadToDeg(.001), start));
    KM3_REQUIRE(c.SetMotionMode(MotionMode::HostStep, RadToDeg(.1), RadToDeg(.001), start));
    auto review = c.ReviewTargetDeg(RadToDeg(.1), start);
    KM3_REQUIRE(review);
    // .001rad tick cap advances only two wire quanta, less than nominal .1rad/s.
    KM3_CHECK(review.value().estimated_seconds > 1.2);
    KM3_CHECK(c.ArrivalBudgetUs(review.value()) >= options.native_arrival_timeout_us +
        static_cast<std::uint64_t>(review.value().estimated_seconds * 3e6));
}
KM3_TEST(debug_step_negative_and_subquantum_credit_cancel) {
    FakeCan bus;
    Controller c(bus, StepDebugOptions());
    auto now = StableStepBoundary(bus, c);
    KM3_REQUIRE(c.SetMotionMode(MotionMode::HostStep, RadToDeg(.1), RadToDeg(.001), now));
    KM3_REQUIRE(c.SetTargetDeg(RadToDeg(-.01), now));
    KM3_REQUIRE(c.Tick(now + 10000));
    CheckStepSlot(bus.sent.back(), 0xfe, 0x7f);
    Ack(bus, c, now + 20000);
    CheckStepSlot(bus.sent.back(), 0xfc, 0x7f);
    FakeCan slow_bus;
    Controller slow(slow_bus, StepDebugOptions());
    now = StableStepBoundary(slow_bus, slow);
    KM3_REQUIRE(slow.SetMotionMode(MotionMode::HostStep, RadToDeg(.00001), RadToDeg(.001), now));
    KM3_REQUIRE(slow.SetTargetDeg(RadToDeg(kPositionMaxRad / 32767), now));
    for (unsigned i = 1; i <= 3840; ++i) {
        if (i > 1)
            slow_bus.rx.push_back(Reply(Id(slow_bus.sent.back()), 0, 1));
        KM3_REQUIRE(slow.Tick(now + i * 10000));
        if (i <= 3814)
            CheckStepSlot(slow_bus.sent.back(), 0);
    }
    CheckStepSlot(slow_bus.sent.back(), 1);
    auto end = slow.Snapshot(now + 38400000);
    KM3_CHECK(end.reference_complete);
    KM3_CHECK(end.native_target_sent);
    KM3_CHECK(!end.native_arrival_observed);
    KM3_CHECK(end.trajectory_active); // reference done is not physical arrival
}
KM3_TEST(debug_step_finite_maximum_budget_rejects_too_slow_without_motion) {
    FakeCan bus;
    Controller c(bus, StepDebugOptions());
    const auto now = StableStepBoundary(bus, c);
    KM3_REQUIRE(c.SetMotionMode(MotionMode::HostStep, RadToDeg(1e-9), RadToDeg(.001), now));
    const auto before = bus.sent.size();
    KM3_CHECK(!c.SetTargetDeg(1, now));
    KM3_CHECK_EQ(c.Snapshot(now).native_rejection_reason, 4u);
    KM3_CHECK_EQ(bus.sent.size(), before);
    KM3_CHECK(!c.Snapshot(now).trajectory_active);
}
KM3_TEST(debug_step_final_reference_time_excludes_intermediate_ack_and_survives_final_hold) {
    FakeCan bus;
    Controller c(bus, StepDebugOptions());
    const auto start = StableStepBoundary(bus, c);
    KM3_REQUIRE(c.SetMotionMode(MotionMode::HostStep, RadToDeg(.1), RadToDeg(.001), start));
    KM3_REQUIRE(c.SetTargetDeg(RadToDeg(.002), start));
    KM3_REQUIRE(c.Tick(start + 10000));
    Ack(bus, c, start + 20000);
    KM3_CHECK_EQ(c.Snapshot(start + 20000).final_reference_tx_us, 0u);
    bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
    PreparedTransmission final;
    KM3_REQUIRE(c.PrepareTick(start + 30000, 221, &final));
    KM3_REQUIRE(final.token);
    CheckStepSlot(final.frame, 5);
    KM3_CHECK_EQ(c.Snapshot(start + 30000).final_reference_tx_us, 0u);
    KM3_REQUIRE(c.AdmitPrepared(final.token, start + 31000));
    KM3_CHECK_EQ(c.Snapshot(start + 31000).final_reference_tx_us, start + 31000);
    KM3_REQUIRE(bus.Send(final.frame));
    KM3_REQUIRE(c.CompletePrepared(final.token, Status::Ok()));
    auto state = c.Snapshot(start + 31000);
    KM3_CHECK(state.native_target_sent && state.reference_complete);
    KM3_CHECK_EQ(state.matched_reply_mono_us, start + 30000);
    KM3_CHECK(state.matched_reply_mono_us < state.final_reference_tx_us);
    KM3_CHECK(!state.native_arrival_observed);
    // The first final ACK remains useful even outside the arrival tolerance.
    Ack(bus, c, start + 32000);
    state = c.Snapshot(start + 32000);
    KM3_CHECK(state.matched_reply_mono_us > state.final_reference_tx_us);
    KM3_CHECK(!state.native_arrival_observed);
    KM3_REQUIRE(c.Tick(start + 41000));
    KM3_CHECK_EQ(c.Snapshot(start + 41000).final_reference_tx_us, start + 31000);
    Ack(bus, c, start + 42000, QuantizePositionRad(.002).value());
    state = c.Snapshot(start + 42000);
    KM3_CHECK(state.native_arrival_observed);
    KM3_REQUIRE(c.Tick(start + 51000));
    KM3_CHECK_EQ(c.Snapshot(start + 51000).final_reference_tx_us, start + 31000);
    KM3_REQUIRE(c.SetTargetDeg(RadToDeg(.003), start + 51000));
    state = c.Snapshot(start + 51000);
    KM3_CHECK_EQ(state.final_reference_tx_us, 0u);
    KM3_CHECK(!state.native_target_sent && !state.reference_complete);
    KM3_REQUIRE(c.Stop(start + 51000));
    KM3_CHECK_EQ(c.Snapshot(start + 51000).final_reference_tx_us, 0u);
}
KM3_TEST(debug_step_final_reference_cancel_and_hal_unknown_never_claim_success) {
    for (const bool fail : {false, true}) {
        FakeCan bus;
        Controller c(bus, StepDebugOptions());
        const auto start = StableStepBoundary(bus, c);
        KM3_REQUIRE(c.SetMotionMode(MotionMode::HostStep, RadToDeg(.1), RadToDeg(.001), start));
        KM3_REQUIRE(c.SetTargetDeg(RadToDeg(kPositionMaxRad / 32767), start));
        PreparedTransmission final;
        KM3_REQUIRE(c.PrepareTick(start + 10000, 222, &final));
        KM3_REQUIRE(final.token);
        if (!fail) {
            KM3_REQUIRE(c.CancelPrepared(final.token));
            const auto state = c.Snapshot(start + 10000);
            KM3_CHECK_EQ(state.final_reference_tx_us, 0u);
            KM3_CHECK(!state.reference_complete && !state.native_target_sent);
            continue;
        }
        KM3_REQUIRE(c.AdmitPrepared(final.token, start + 11000));
        KM3_CHECK(!c.CompletePrepared(final.token, Status(ErrorCode::EDeviceError)));
        auto state = c.Snapshot(start + 11000);
        KM3_CHECK_EQ(state.final_reference_tx_us, start + 11000);
        KM3_CHECK(state.phase == driver::Phase::Unknown);
        KM3_CHECK(state.error == ErrorCode::EDeviceError);
        KM3_CHECK(!state.native_arrival_observed);
        bus.rx.push_back(Reply(222, kPositionMaxRad / 32767, 1));
        (void)c.Tick(start + 12000);
        state = c.Snapshot(start + 12000);
        KM3_CHECK(state.phase == driver::Phase::Unknown);
        KM3_CHECK(state.error == ErrorCode::EDeviceError);
        KM3_CHECK(!state.native_arrival_observed);
    }
}
KM3_TEST(debug_native_final_reference_time_invalidated_by_stop_zero_and_special) {
    for (const unsigned action : {0u, 1u, 2u}) {
        FakeCan bus;
        Controller c(bus, StepDebugOptions());
        const auto start = StableStepBoundary(bus, c);
        KM3_REQUIRE(c.SetTargetDeg(0, start));
        KM3_REQUIRE(c.Tick(start + 10000));
        KM3_CHECK_EQ(c.Snapshot(start + 10000).final_reference_tx_us, start + 10000);
        bus.rx.push_back(Reply(Id(bus.sent.back()), 0, 1));
        PreparedTransmission none;
        KM3_REQUIRE(c.PrepareTick(start + 11000, 223, &none));
        KM3_REQUIRE(!none.token);
        if (action == 0)
            KM3_REQUIRE(c.Stop(start + 11000));
        else if (action == 1)
            KM3_REQUIRE(c.SetSoftwareZero(start + 11000));
        else
            KM3_REQUIRE(c.Disable(start + 11000, true, true));
        KM3_CHECK_EQ(c.Snapshot(start + 11000).final_reference_tx_us, 0u);
    }
}
int main() {
    return km3test::RunAll();
}
