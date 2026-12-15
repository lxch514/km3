#include "test_harness.hpp"

#include "../src/aux_hardware/ts5009_axis.hpp"
#include "../src/lift/binding.hpp"
#include "km3/clock.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <thread>

using namespace km3;
using driver::CompletionBasis;
using driver::Phase;
using driver::Validity;
namespace {
constexpr std::uint64_t kModulus = std::uint64_t{1} << 33;
constexpr std::uint64_t kZero = kModulus - 20;
constexpr std::uint64_t kCommandUs = 1000000;

struct Encoder {
    std::uint64_t count = kZero;
    std::uint16_t fault = 0;
    ErrorCode error = ErrorCode::Ok;
    std::int64_t time_shift_us = 0;
    static aux::EncoderReading Read(void* p, std::string_view bus) noexcept {
        auto& encoder = *static_cast<Encoder*>(p);
        if (bus != "rs485-lift")
            return {};
        return {encoder.count,
                static_cast<std::uint64_t>(static_cast<std::int64_t>(MonotonicUs()) +
                                           encoder.time_shift_us),
                encoder.fault, encoder.error};
    }
};

class Can final : public ICanDevice {
public:
    Encoder& encoder;
    std::int64_t raw = 60000;
    bool brake_released = false, enabled = true, advance_position = false, offset = false;
    std::optional<CanFrame> reply;
    std::array<CanFrame, 2048> sent{};
    std::size_t send_count = 0;
    std::uint8_t watch_reply = 0;
    std::function<void()> on_reply;
    bool wrong_brake_readback = false;
    bool drop_a4 = false;
    explicit Can(Encoder& e) : encoder(e) {}

    const std::string& LogicalName() const noexcept override { return name_; }
    Status Open() noexcept override { return Status::Ok(); }
    Status Close() noexcept override { return Status::Ok(); }
    bool IsOpen() const noexcept override { return true; }
    DeviceStatus StatusOf() const override { return {}; }
    CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
    CanCapabilities Capabilities() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return {}; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& f) noexcept override {
        if (send_count >= sent.size())
            return Status(ErrorCode::EDeviceError);
        sent[send_count++] = f;
        auto response = f;
        response.rx_origin = CanRxOrigin::Bus;
        if (offset)
            response.id += 0x100;
        switch (f.data[0]) {
        case 0x9A:
            response.data[1] = 23;
            response.data[6] = enabled ? 0 : 0x10;
            break;
        case 0x9C:
            response.data[1] = 23;
            break;
        case 0x8C:
            if (f.data[1] == 0x10)
                response.data[1] = brake_released || wrong_brake_readback ? 1 : 0;
            else
                brake_released = f.data[1] == 1;
            break;
        case 0x92:
            for (unsigned i = 0; i < 7; ++i)
                response.data[i + 1] =
                    static_cast<std::uint8_t>(static_cast<std::uint64_t>(raw) >> (8 * i));
            break;
        case 0x88:
            enabled = true;
            return Status::Ok();
        case 0x81:
            return Status::Ok();  // Sending STOP alone yields no observation.
        case 0xA4: {
            auto target = WireTarget(f);
            if (advance_position) {
                // Fixture calibration: +1 count/mm, 360 raw/mm.
                const auto delta_mm = (target - raw) / 360;
                encoder.count = (encoder.count + kModulus + delta_mm) % kModulus;
                raw = target;
            }
            if (drop_a4)
                return Status::Ok();
            std::fill(response.data.begin() + 2, response.data.end(), 0);
            response.data[1] = 23;
            break;
        }
        default:
            return Status(ErrorCode::EInvalidRequest);
        }
        reply = response;
        return Status::Ok();
    }
    Result<CanFrame> Receive(int) override {
        if (!reply)
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        const auto r = *reply;
        reply.reset();
        if (r.data[0] == watch_reply && on_reply) {
            auto hook = std::move(on_reply);
            on_reply = {};
            hook();
        }
        std::this_thread::sleep_for(std::chrono::microseconds(80));
        return Result<CanFrame>::Ok(r);
    }
    static std::int64_t WireTarget(const CanFrame& f) {
        std::uint32_t raw = 0;
        for (unsigned i = 0; i < 4; ++i) raw |= std::uint32_t(f.data[4 + i]) << (8 * i);
        return raw > INT32_MAX ? std::int64_t(raw) - (std::int64_t{1} << 32) : raw;
    }
    std::optional<std::int64_t> PositionTarget() const {
        for (std::size_t i = 0; i < send_count; ++i)
            if (sent[i].data[0] == 0xA4)
                return WireTarget(sent[i]);
        return std::nullopt;
    }
    unsigned Count(std::uint8_t command, std::optional<std::uint8_t> byte = std::nullopt) const {
        return static_cast<unsigned>(std::count_if(sent.begin(), sent.begin() + send_count,
            [&](const CanFrame& f) {
                return f.data[0] == command && (!byte || f.data[1] == *byte);
            }));
    }
    unsigned Writes() const {
        return Count(0xA4) + Count(0x81) + Count(0x88) + Count(0x8C, 0) + Count(0x8C, 1);
    }

private:
    const std::string name_ = "can-2";
};

DriverInstance Config(bool enabled = true, int encoder_direction = 1, int motor_direction = 1) {
    DriverInstance d;
    d.instance_id = 1;
    d.runtime_id = "brush1";
    d.model = "ts5009_36b";
    d.bus = "can-2";
    d.address = 1;
    d.stop_policy_approved = enabled;
    d.completion_basis = CompletionBasis::FeedbackReached;
    d.max_age_ms = 200;
    auto& l = d.lift_options;
    l.present = true;
    l.reduction_ratio = 1;
    l.direction = motor_direction;
    l.mm = {true, -50, 50, 0.25};
    l.runtime.present = true;
    l.runtime.enable_policy = enabled ? LiftEnablePolicy::OnPosition : LiftEnablePolicy::Disabled;
    auto& ts = l.runtime.ts5009;
    ts.present = true;
    ts.encoder_bus = "rs485-lift";
    ts.encoder_zero_count = kZero;
    ts.encoder_direction = encoder_direction;
    ts.encoder_counts_per_output_rev = 100;
    ts.travel_mm_per_output_rev = 100;
    ts.speed_mm_s = 5;
    ts.encoder_max_age_ms = 100;
    ts.reply_timeout_ms = 5;
    ts.response_policy = "same_id";
    ts.motor_state_profile = "pdf_00_10";
    if (enabled) {
        ts.response_evidence = "mock same-node reply";
        ts.state_profile_evidence = "mock PDF profile";
        ts.rx_origin_evidence = "mock no local frames";
        ts.brake_ack_evidence = "mock one serialized reply";
    }
    return d;
}

lift::BindingConfiguration BindingConfig(const DriverInstance& d) {
    return {d.instance_id,
            {{1}, 1, 1},
            driver::Operation::SetLiftPositionMm,
            d.lift_options.mm.range_min,
            d.lift_options.mm.range_max,
            d.max_age_ms,
            d.lift_options.runtime.enable_policy == LiftEnablePolicy::OnPosition,
            d.stop_policy_approved};
}

struct Fixture {
    DriverInstance config;
    Encoder encoder;
    Can can{encoder};
    lift::MailboxBinding binding;
    aux::Ts5009Group group;
    explicit Fixture(DriverInstance d = Config())
        : config(std::move(d)),
          binding(BindingConfig(config), std::make_shared<lift::ModuleSignals>()),
          group(can, {{config, &binding}}, &Encoder::Read, &encoder) {
        can.offset = config.lift_options.runtime.ts5009.response_policy == "offset_id";
    }

    driver::DriverSnapshot Sample() const {
        driver::DriverSnapshot out{};
        KM3_CHECK(binding.ReadSnapshot(config.instance_id, out).ok());
        return out;
    }
    Result<driver::CommandTicket> Position(float target) {
        driver::DriverCommand c{};
        c.instance_id = config.instance_id;
        c.operation = driver::Operation::SetLiftPositionMm;
        c.deadline_mono_us = MonotonicUs() + kCommandUs;
        c.payload.kind = driver::PayloadKind::Position;
        c.payload.value = target;
        return binding.Submit(c);
    }
    Result<driver::CommandTicket> Stop(std::uint64_t deadline = MonotonicUs() + kCommandUs) {
        return binding.RequestStop({config.instance_id, driver::StopReason::Emergency, deadline});
    }
    std::optional<driver::ResultEvent> Event(driver::CommandTicket ticket, Phase phase) {
        while (auto e = binding.PollResult())
            if (e.value().ticket == ticket && e.value().phase == phase)
                return e.value();
        return std::nullopt;
    }
    bool GoToPositionSend() {
        const auto until = MonotonicUs() + 220000;
        while (!can.Count(0xA4) && MonotonicUs() < until) {
            group.Step();
            (void)Sample();  // Drain the bounded boundary snapshot ring as the core does.
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        return can.Count(0xA4) == 1;
    }
};
}  // namespace

KM3_TEST(absolute_position_survives_motor_coordinate_reset_and_uses_new_wire_origin) {
    for (const auto motor_raw : {60000, -16500}) {
        Fixture f;
        f.can.raw = motor_raw;
        f.encoder.count = 5;  // (2^33 - 20) -> 5 crosses the count wrap, +25 mm.
        f.can.advance_position = true;
        f.can.enabled = false;
        KM3_REQUIRE(f.group.Validate().ok());
        KM3_CHECK_EQ(f.can.send_count, 0U);
        f.group.Step();
        KM3_CHECK_EQ(f.can.Writes(), 0U);
        KM3_CHECK_EQ(f.Sample().measured.position_mm, 25.0F);
        const auto goal = f.Position(30);
        KM3_REQUIRE(goal);
        KM3_REQUIRE(f.GoToPositionSend());
        KM3_CHECK_EQ(f.can.Count(0x88), 1U);
        KM3_CHECK_EQ(f.can.PositionTarget().value(), motor_raw + 5 * 360);
        KM3_CHECK(!f.Event(goal.value(), Phase::Confirmed));
        for (int i = 0; i < 3; ++i) f.group.Step();
        const auto done = f.Event(goal.value(), Phase::Confirmed);
        KM3_REQUIRE(done);
        KM3_CHECK_EQ(done->completion_basis, CompletionBasis::FeedbackReached);
        KM3_CHECK_EQ(f.Sample().measured.position_mm, 30.0F);
        KM3_CHECK_EQ(f.can.Count(0x8C, 0), 1U);
        f.group.Shutdown();
        KM3_CHECK_EQ(f.can.Count(0x81), 0U);
    }
}

KM3_TEST(modular_wrap_zero_reverse_and_half_range_are_decoded_without_motor_offset) {
    struct Case {
        std::uint64_t count;
        int direction;
        Validity validity;
        float mm;
    };
    const auto half = (kZero + kModulus / 2) % kModulus;
    for (const Case c :
         {Case{kZero, 1, Validity::Valid, 0.0F}, Case{kZero - 15, 1, Validity::Valid, -15.0F},
          Case{5, -1, Validity::Valid, -25.0F}, Case{half, 1, Validity::Missing, 0.0F},
          Case{kModulus, 1, Validity::Missing, 0.0F}}) {
        Fixture f(Config(false, c.direction));
        f.encoder.count = c.count;
        KM3_REQUIRE(f.group.Validate().ok());
        f.group.Step();
        const auto sample = f.Sample();
        KM3_CHECK_EQ(sample.validity, c.validity);
        if (sample.validity == Validity::Valid)
            KM3_CHECK_EQ(sample.measured.position_mm, c.mm);
        KM3_CHECK_EQ(f.can.send_count,
                     0U);  // Missing CAN evidence permits encoder observation only.
        KM3_CHECK(!f.Position(4));
        f.group.Shutdown();
        KM3_CHECK_EQ(f.can.send_count, 0U);
    }
}

KM3_TEST(reversed_motor_and_external_direction_are_independent) {
    auto config = Config(true, -1, -1);
    config.lift_options.runtime.ts5009.response_policy = "offset_id";
    Fixture f(config);
    f.encoder.count = kZero - 4;
    KM3_REQUIRE(f.group.Validate().ok());
    f.group.Step();
    KM3_CHECK_EQ(f.Sample().measured.position_mm, 4.0F);
    KM3_REQUIRE(f.Position(7));
    KM3_REQUIRE(f.GoToPositionSend());
    KM3_CHECK_EQ(f.can.PositionTarget().value(), f.can.raw - 3 * 360);
    f.group.Shutdown();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
}

KM3_TEST(no_motion_with_missing_stale_future_alarm_outside_or_disagreeing_encoder) {
    for (int failure = 0; failure < 6; ++failure) {
        Fixture f;
        f.group.Step();
        const auto goal = f.Position(10);
        KM3_REQUIRE(goal);
        f.group.Step();  // Take a legitimately authorized mailbox command.
        switch (failure) {
        case 0:
            f.encoder.error = ErrorCode::EDeviceOffline;
            break;
        case 1:
            f.encoder.time_shift_us = -300000;
            break;
        case 2:
            f.encoder.time_shift_us = 300000;
            break;
        case 3:
            f.encoder.fault = 7;
            break;
        case 4:
            f.encoder.count = 60;
            break;  // +80 mm is beyond the configured end.
        case 5:
            f.can.raw += 360 * 12;
            break;  // Unmatched movement indicated by 92.
        }
        f.group.Step();
        KM3_CHECK_EQ(f.can.Writes(), 0U);
        KM3_CHECK(f.Event(goal.value(), Phase::Failed).has_value());
        KM3_CHECK(!f.binding.Ready());
        f.group.Shutdown();
        KM3_CHECK_EQ(f.can.Writes(), 0U);
    }
}

KM3_TEST(rechecks_encoder_and_authority_after_native_preflight_before_brake_release) {
    for (const bool stop : {false, true}) {
        Fixture f;
        f.group.Step();
        const auto goal = f.Position(10);
        KM3_REQUIRE(goal);
        f.group.Step();
        f.group.Step();  // Native preflight now staged for release.
        f.can.watch_reply = 0x92;
        std::optional<driver::CommandTicket> stop_ticket;
        f.can.on_reply = [&] {
            if (stop) {
                const auto s = f.Stop();
                if (s)
                    stop_ticket = s.value();
            } else {
                f.encoder.fault = 17;
            }
        };
        f.group.Step();
        KM3_CHECK_EQ(f.can.Count(0x8C, 1), 0U);
        KM3_CHECK_EQ(f.can.Count(0x88), 0U);
        KM3_CHECK_EQ(f.can.Count(0xA4), 0U);
        KM3_CHECK_EQ(f.can.Count(0x81), stop ? 1U : 0U);
        KM3_CHECK(f.Event(goal.value(), Phase::Failed).has_value());
        if (stop) {
            KM3_REQUIRE(stop_ticket.has_value());
            for (int i = 0; i < 3; ++i) f.group.Step();
            KM3_CHECK(f.Event(*stop_ticket, Phase::Confirmed).has_value());
        }
        f.group.Shutdown();
    }
}

KM3_TEST(lost_active_encoder_is_unknown_and_stops_once_without_waiting_for_encoder) {
    Fixture f;
    f.group.Step();
    const auto goal = f.Position(10);
    KM3_REQUIRE(goal);
    KM3_REQUIRE(f.GoToPositionSend());
    f.encoder.error = ErrorCode::EDeviceOffline;
    f.group.Step();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    KM3_CHECK(f.Event(goal.value(), Phase::Unknown).has_value());
    KM3_CHECK(!f.binding.Ready());
    for (int i = 0; i < 4; ++i) f.group.Step();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    KM3_CHECK_EQ(f.can.Count(0x8C, 0), 1U);
    KM3_CHECK(!f.group.Busy());
    f.group.Shutdown();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
}

KM3_TEST(dedicated_stop_is_not_completion_and_does_not_require_encoder) {
    Fixture f;
    f.group.Step();
    const auto goal = f.Position(10);
    KM3_REQUIRE(goal);
    KM3_REQUIRE(f.GoToPositionSend());
    f.encoder.fault = 17;
    const auto stop = f.Stop();
    KM3_REQUIRE(stop);
    f.group.DrainStops();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    KM3_CHECK(f.Event(stop.value(), Phase::Sent).has_value());
    KM3_CHECK(f.Event(goal.value(), Phase::Unknown).has_value());
    KM3_CHECK(!f.Event(stop.value(), Phase::Confirmed));
    for (int i = 0; i < 4; ++i) f.group.Step();
    const auto done = f.Event(stop.value(), Phase::Confirmed);
    KM3_REQUIRE(done);
    KM3_CHECK_EQ(done->completion_basis, CompletionBasis::FeedbackReached);
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    f.group.Shutdown();
}

KM3_TEST(expired_dedicated_stop_still_sends_and_never_reports_confirmation) {
    Fixture f;
    const auto stop = f.Stop(MonotonicUs() - 1);
    KM3_REQUIRE(stop);
    f.group.DrainStops();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    const auto result = f.Event(stop.value(), Phase::Unknown);
    KM3_REQUIRE(result);
    KM3_CHECK_EQ(result->error, ErrorCode::ECommandTimeout);
    for (int i = 0; i < 4; ++i) f.group.Step();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    KM3_CHECK(!f.Event(stop.value(), Phase::Confirmed));
    f.group.Shutdown();
}

KM3_TEST(a4_reply_loss_latches_unknown_and_does_not_duplicate_native_stop) {
    Fixture f;
    f.group.Step();
    f.can.drop_a4 = true;
    const auto goal = f.Position(10);
    KM3_REQUIRE(goal);
    KM3_REQUIRE(f.GoToPositionSend());
    KM3_CHECK(f.Event(goal.value(), Phase::Unknown).has_value());
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    KM3_CHECK(f.group.Busy());
    f.group.Shutdown();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
}

KM3_TEST(late_encoder_loss_after_run_blocks_a4_at_the_final_gate) {
    Fixture f;
    f.can.enabled = false;
    f.group.Step();
    const auto goal = f.Position(10);
    KM3_REQUIRE(goal);
    const auto until = MonotonicUs() + 220000;
    while (!f.can.Count(0x88) && MonotonicUs() < until) {
        f.group.Step();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    KM3_REQUIRE(f.can.Count(0x88) == 1U);
    f.can.watch_reply = 0x92;
    f.can.on_reply = [&] { f.encoder.fault = 13; };
    f.group.Step();
    KM3_CHECK_EQ(f.can.Count(0xA4), 0U);
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    KM3_CHECK(!f.binding.Ready());
    const auto result = f.Event(goal.value(), Phase::Unknown);
    KM3_REQUIRE(result);
    KM3_CHECK_EQ(result->manufacturer_error, 13U);
    f.group.Shutdown();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
}

KM3_TEST(brake_apply_ack_without_matching_readback_does_not_confirm_stop) {
    Fixture f;
    f.group.Step();
    KM3_REQUIRE(f.Position(10));
    KM3_REQUIRE(f.GoToPositionSend());
    f.can.wrong_brake_readback = true;
    const auto stop = f.Stop();
    KM3_REQUIRE(stop);
    f.group.DrainStops();
    for (int i = 0; i < 4; ++i) f.group.Step();
    const auto result = f.Event(stop.value(), Phase::Unknown);
    KM3_REQUIRE(result);
    KM3_CHECK_EQ(f.can.Count(0x8C, 0), 1U);
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
    KM3_CHECK(f.group.Busy());
    f.group.Shutdown();
    KM3_CHECK_EQ(f.can.Count(0x81), 1U);
}

KM3_TEST_MAIN()
