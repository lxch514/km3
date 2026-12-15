#pragma once
// Pure C++ mailbox fixture only. No SDK, bus device, process or network.
#include "binding.hpp"
#include "km3/clock.hpp"
#include <cstdlib>
#include <thread>

namespace km3::lift::test {
inline BindingConfiguration Configuration() {
    BindingConfiguration c;
    c.instance = 7;
    c.generation.boot[0] = 1;
    c.generation.module = 2;
    c.generation.helper = 3;
    c.position_operation = driver::Operation::SetLiftPositionMm;
    c.minimum = -10;
    c.maximum = 10;
    c.max_age_ms = 300;
    c.on_position = c.stop_policy_approved = true;
    return c;
}
struct Rig {
    std::shared_ptr<ModuleSignals> signals = std::make_shared<ModuleSignals>();
    std::shared_ptr<MailboxBinding> binding = std::make_shared<MailboxBinding>(Configuration(), signals);
    driver::DriverSnapshot Sample(std::uint64_t sequence) {
        driver::DriverSnapshot s{};
        s.instance_id = 7;
        s.boot_id.bytes[0] = 1;
        s.sample_seq = sequence;
        s.sample_mono_us = s.received_mono_us = MonotonicUs();
        s.timestamp_source = driver::TimestampSource::HostReceive;
        s.validity = driver::Validity::Valid;
        s.error = ErrorCode::Ok;
        s.max_age_ms = 300;
        s.measured_fields = driver::FieldMask(driver::ValueField::PositionMm);
        s.measured.position_mm = static_cast<float>(sequence);
        return s;
    }
    void Health(const driver::DriverSnapshot& s, bool ready = true) {
        AxisHealth h;
        h.ready = ready;
        h.validity = s.validity;
        h.error = s.error;
        h.sample_seq = s.sample_seq;
        h.sample_mono_us = s.sample_mono_us;
        h.has_manufacturer_error = s.has_manufacturer_error;
        h.manufacturer_error = s.manufacturer_error;
        binding->OwnerHealth(h);
    }
    void Ready(std::uint64_t sequence = 1) {
        const auto s = Sample(sequence);
        Health(s);
        (void)binding->OwnerSnapshot(s);
    }
    driver::DriverCommand Command() const {
        driver::DriverCommand c{};
        c.instance_id = 7;
        c.operation = driver::Operation::SetLiftPositionMm;
        c.deadline_mono_us = MonotonicUs() + 1000000;
        c.payload.kind = driver::PayloadKind::Position;
        c.payload.value = 1;
        return c;
    }
    bool Finish(const MailCommand& c, bool sent = true) {
        if (!binding->OwnerEvent(c.ticket, driver::Phase::Accepted, ErrorCode::Ok,
                                 driver::CompletionBasis::Unconfirmed, "accepted")) return false;
        if (sent && !binding->OwnerEvent(c.ticket, driver::Phase::Sent, ErrorCode::Ok,
                                         driver::CompletionBasis::Unconfirmed, "sent")) return false;
        return binding->OwnerEvent(c.ticket, driver::Phase::Failed, ErrorCode::ECommandRejected,
                                    driver::CompletionBasis::Unconfirmed, "exact terminal");
    }
};
struct Barrier {
    std::atomic<unsigned> state{0};
    static void Pause(void* context) {
        auto& b = *static_cast<Barrier*>(context);
        b.state.store(1);
        const auto deadline = MonotonicUs() + 2000000;
        while (b.state.load() != 2) {
            if (MonotonicUs() >= deadline) std::abort();
            std::this_thread::yield();
        }
    }
    void Wait() {
        const auto deadline = MonotonicUs() + 2000000;
        while (state.load() != 1) {
            if (MonotonicUs() >= deadline) std::abort();
            std::this_thread::yield();
        }
    }
};
}  // namespace km3::lift::test

// Native owner transport fixture. Explicit programmable C++ RX only; no helper
// process, SDK, devices or private Controller/Session state modifications.
#include "owner.hpp"
#include "km3/canopen.hpp"
#include "km3/lift/binding_adapter.hpp"
#include "od_access_generated.hpp"
#include <deque>
#include <map>
#include <functional>
namespace km3::lift::test {
struct NativeTransport final : OwnerTransport {
    std::array<std::deque<CanFrame>, 2> rx;
    std::array<std::vector<CanFrame>, 2> tx;
    mutable std::array<unsigned, 2> trace_calls{};
    std::array<unsigned, 2> receive_calls{};
    std::map<std::pair<unsigned, unsigned>, std::uint32_t> od;
    std::function<void(const CanFrame&)> after_read;
    // Test-only successful Send stall; never selected by production config.
    std::function<void()> before_b_return;
    bool follow_b_target = true;
    ErrorCode failure = ErrorCode::Ok;
    bool silence_a = false, fail_b = false, auto_b = true;
    bool persistent_a_alarm = false;  // Explicit fake input; not a physical stop model.
    std::array<bool, 6> enabled{};
    std::array<double, 6> position{};
    std::uint16_t sw = 0x40;
    bool moving = false;
    NativeTransport() {
        Set("device_type_missing", 1); Set("encoder_increments", 12000);
        Set("encoder_motor_revolutions", 2); Set("gear_motor_revolutions", 3);
        Set("gear_output_revolutions", 5); Set("velocity_feedback_unit", 1);
        Set("software_position_limit", static_cast<std::uint32_t>(-2000000000));
        Set("software_position_limit_max", 2000000000); Set("modes_of_operation_display", 1);
        Set("modes_of_operation", 1); Set("max_velocity", 1000000); Set("max_motor_speed", 3000);
        Set("max_profile_acceleration", 500000); Set("max_deceleration", 500000);
    }
    const pmp4010::od::Access& Access(const char* key) const {
        for (const auto& a : pmp4010::od::kAccess) if (std::string(a.key) == key) return a;
        std::abort();
    }
    void Set(const char* key, std::uint32_t value) { const auto& a = Access(key); od[{a.index, a.sub}] = value; }
    std::uint32_t Get(const char* key) { const auto& a = Access(key); return od[{a.index, a.sub}]; }
    static std::uint32_t Word(const CanFrame& f) {
        return std::uint32_t{f.data[4]} | (std::uint32_t{f.data[5]} << 8) |
            (std::uint32_t{f.data[6]} << 16) | (std::uint32_t{f.data[7]} << 24);
    }
    static void Store(CanFrame& f, std::uint32_t w) { for (unsigned i = 0; i < 4; ++i) f.data[i + 4] = static_cast<std::uint8_t>(w >> (8 * i)); }
    static CanFrame Reply(unsigned joint, std::uint16_t mid, double position, std::uint8_t status) {
        const auto encoded = drivers::p65max_s::Encode(static_cast<std::uint8_t>(joint), 1, {position, 0, 0, 0, 0}).value();
        const auto off = 2 + 10 * (joint - 1);
        CanFrame f; f.id = joint; f.fd = true; f.dlc = 12;
        f.data[0] = static_cast<std::uint8_t>(mid); f.data[1] = static_cast<std::uint8_t>(mid >> 8);
        f.data[2] = encoded.data[off]; f.data[3] = encoded.data[off + 1];
        f.data[4] = encoded.data[off + 2]; f.data[5] = encoded.data[off + 3];
        f.data[6] = encoded.data[off + 8]; f.data[7] = encoded.data[off + 9];
        f.data[8] = 65; f.data[9] = status; f.data[10] = 48; return f;
    }
    static bool SpecialAt(const CanFrame& f, unsigned joint, std::uint8_t special) {
        const auto off = 2 + 10 * (joint - 1);
        return std::all_of(f.data.begin() + off, f.data.begin() + off + 9,
                   [](std::uint8_t x) { return x == 0xff; }) && f.data[off + 9] == special;
    }
    unsigned SpecialCount(std::uint8_t value) const {
        unsigned count = 0; for (const auto& f : tx[1]) for (unsigned j = 1; j <= 6; ++j) count += SpecialAt(f, j, value);
        return count;
    }
    Status Send(unsigned slot, const CanFrame& f) noexcept override {
        tx[slot].push_back(f);
        if (slot == 1) {
            if (fail_b) return Status(ErrorCode::EDeviceOffline);
            if (auto_b) {
                const auto mid = static_cast<std::uint16_t>(std::uint16_t{f.data[0]} | (std::uint16_t{f.data[1]} << 8));
                for (unsigned j = 1; j <= 4; ++j) {
                    if (SpecialAt(f, j, 0xfc)) enabled[j - 1] = true;
                    else if (enabled[j - 1] && follow_b_target) {
                        // Fake plant moves directly to the ADMITTED native
                        // final bytes. This is fixture RX, no physical proof.
                        auto reply = Reply(j, mid, 0, 1);
                        const auto off = 2 + 10 * (j - 1);
                        reply.data[2] = f.data[off]; reply.data[3] = f.data[off + 1];
                        rx[1].push_back(reply); continue;
                    }
                    rx[1].push_back(Reply(j, mid, position[j - 1], enabled[j - 1] ? 1 : 0));
                }
            }
            if (before_b_return) before_b_return();
            return Status::Ok();
        }
        if (silence_a || f.data[0] == 0x80) return Status::Ok();
        const auto i = unsigned(f.data[1]) | (unsigned(f.data[2]) << 8), sub = unsigned(f.data[3]);
        CanFrame reply; reply.id = 0x580 + (f.id & 0x7f); reply.dlc = 8;
        std::copy_n(f.data.begin(), 4, reply.data.begin());
        if (f.data[0] == 0x40) {
            unsigned width = 4;
            for (const auto& access : pmp4010::od::kAccess) if (access.index == i && access.sub == sub) width = access.width;
            const auto value = i == 0x6041 ? sw : od[{i, sub}];
            reply.data[0] = static_cast<std::uint8_t>(0x43 | ((4 - width) << 2)); Store(reply, value);
        } else {
            const auto value = Word(f); od[{i, sub}] = value; reply.data[0] = 0x60;
            if (i == 0x6060) Set("modes_of_operation_display", value);
            if (i == 0x6040) {
                if (value == 6) sw = 0x21;
                if (value == 7) sw = 0x23;
                if (value == 15) { sw = moving ? 0x427 : 0x27; if (moving) Set("actual_position", Get("target_position")); }
                if (value == 31) { moving = true; sw = 0x1027; }
                if (value == 2) {
                    moving = false;
                    if (!persistent_a_alarm) sw = 0x07;
                    else if (!canopen::Fault(sw) && !canopen::FaultReaction(sw))
                        sw = static_cast<std::uint16_t>(0x07 | (sw & 0x80));
                }
            }
        }
        rx[0].push_back(reply); return Status::Ok();
    }
    Result<CanFrame> Receive(unsigned slot) override {
        ++receive_calls[slot];
        if (rx[slot].empty()) return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        const auto f = rx[slot].front(); rx[slot].pop_front();
        if (slot == 0 && after_read) after_read(f);
        return Result<CanFrame>::Ok(f);
    }
    ErrorCode Failure() const noexcept override { return failure; }
    IsolatedTraceHealth Trace(unsigned slot) const noexcept override { ++trace_calls[slot]; IsolatedTraceHealth t; t.written = tx[slot].size(); return t; }
};
struct NativeRig {
    ModuleSignals signals;
    NativeTransport transport;
    IpcGeneration generation;
    std::vector<std::shared_ptr<MailboxBinding>> bindings;
    std::vector<OwnerAxis> input;
    std::unique_ptr<ChannelOwner> owner;
    unsigned physical;
    explicit NativeRig(unsigned p, std::uint64_t max_age = 0, bool on_position = true) : physical(p) {
        generation.boot[0] = 1; generation.module = 2; generation.helper = 3;
        ChannelRuntimeConfig channel; channel.native.logical = p ? "test.a" : "test.b";
        channel.bitrate_switch = !p; channel.used = true;
        const unsigned n = p ? 1 : 4;
        for (unsigned i = 0; i < n; ++i) {
            InstanceRuntimeConfig c; c.instance_id = static_cast<driver::InstanceId>(i + 1); c.model = p ? RuntimeModel::Pmmp : RuntimeModel::P65;
            c.channel = p; c.enable_policy = on_position ? LiftEnablePolicy::OnPosition : LiftEnablePolicy::Disabled;
            c.stop_policy_approved = on_position; c.instance_max_age_us = max_age ? max_age : p ? 300000 : 100000;
            c.pmmp.poll_action_policy = pmp4010::LinearPollActionPolicy::OwnerScheduled;
            c.pmmp.sdo_timeout_ms = 5; c.pmmp.stationary_sample_ms = 1; c.pmmp.direction_sign = -1;
            c.pmmp.acceleration_mm_s2 = 3; c.pmmp.deceleration_mm_s2 = 4;
            c.pmmp.min_mm = -10; c.pmmp.max_mm = 10; c.speed_mm_s = 2;
            c.p65.joint_id = static_cast<std::uint8_t>(i + 1); c.p65.lift.present = true; c.p65.lift.reduction_ratio = 1; c.p65.lift.direction = 1;
            c.p65.lift.deg = {true, -10, 10, 0.1}; c.p65.kp = 3; c.p65.kd = .3;
            c.p65.torque_limit_nm = 2; c.p65.native_arrival_timeout_us = 30000000;
            if (!p) channel.powered_joint_ids.push_back(static_cast<std::uint8_t>(i + 1));
            bindings.push_back(std::make_shared<MailboxBinding>(MakeBindingConfiguration(c, generation),
                std::shared_ptr<ModuleSignals>(&signals, [](ModuleSignals*) {})));
            input.push_back({c, bindings.back().get()});
        }
        owner = std::make_unique<ChannelOwner>(p, channel, input, signals, transport);
    }
    void InitialDisabled() {
        if (!physical) for (unsigned j = 1; j <= 4; ++j) transport.rx[1].push_back(NativeTransport::Reply(j, 0, 0, 0));
        owner->StepForTesting();
    }
    driver::DriverCommand Command(unsigned axis = 0, std::uint64_t duration = 2000000, float goal = 1) {
        driver::DriverCommand c{}; c.instance_id = static_cast<driver::InstanceId>(axis + 1);
        c.operation = physical ? driver::Operation::SetLiftPositionMm : driver::Operation::SetLiftPositionDeg;
        c.deadline_mono_us = MonotonicUs() + duration; c.payload.kind = driver::PayloadKind::Position; c.payload.value = goal; return c;
    }
    static void Period() {
        const auto end = MonotonicUs() + 10000;
        timespec t{static_cast<time_t>(end / 1000000), static_cast<long>((end % 1000000) * 1000)};
        while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
    }
    void Step() { Period(); owner->StepForTesting(); }
    std::vector<driver::ResultEvent> Events(unsigned a = 0) {
        std::vector<driver::ResultEvent> out;
        for (unsigned n = 0; n < 32; ++n) { auto e = bindings[a]->PollResult(); if (!e) break; out.push_back(e.value()); }
        return out;
    }
};
}  // namespace km3::lift::test

namespace km3::lift::test {
// Test-only decoration for old Host SetFilters/Receive calls. They count and
// return no I/O; production delegated endpoints reject them until P3f.
struct DecoratedEndpoint final : ICanDevice, IDelegatedLiftEndpoint {
    std::vector<std::shared_ptr<MailboxBinding>> bindings;
    std::string name = "test.decorated";
    unsigned* filters = nullptr; unsigned* receives = nullptr;
    bool null_borrow = false;
    ReceiveOwnership ownership = ReceiveOwnership::Delegated;
    const std::string& LogicalName() const noexcept override { return name; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {true, 1000000, false, false}; }
    Status Open() noexcept override { return Status::Ok(); }
    Status Close() noexcept override { return Status::Ok(); }
    bool IsOpen() const noexcept override { return true; }
    DeviceStatus StatusOf() const override { return {}; }
    Status Send(const CanFrame&) noexcept override { return Status(ErrorCode::ECommandRejected); }
    Result<CanFrame> Receive(int) override { if (receives) ++*receives; return Result<CanFrame>::Err(ErrorCode::ECommandTimeout); }
    Status SetFilters(const std::vector<CanFilter>&) override { if (filters) ++*filters; return Status::Ok(); }
    CanBusStats Stats() const override { return {}; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    ReceiveOwnership Ownership() const noexcept override { return ownership; }
    EndpointReadiness Readiness() const noexcept override { return {}; }
    Result<std::shared_ptr<Binding>> BorrowBinding(driver::InstanceId id) const noexcept override {
        if (null_borrow) return Result<std::shared_ptr<Binding>>::Ok(nullptr);
        for (const auto& b : bindings) if (b->Instance() == id) return Result<std::shared_ptr<Binding>>::Ok(b);
        return Result<std::shared_ptr<Binding>>::Err(ErrorCode::ENotFound);
    }
};
}  // namespace km3::lift::test
