#include "../src/aux_hardware/imu_axis.hpp"
#include "../src/aux_hardware/suspension_axis.hpp"
#include "../src/lift/binding.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <linux/can/netlink.h>
#include <thread>

#include "km3/clock.hpp"
#include "km3/drivers/im57ec20.hpp"
#include "test_harness.hpp"

namespace {
using namespace km3;
using namespace std::chrono_literals;
using driver::Operation;
using driver::Phase;
using driver::Validity;

constexpr auto kStart = std::int32_t{-2130706416};  // 0x81000010, not an exact float.
constexpr auto kTarget = kStart + 17;

lift::BindingConfiguration BindingConfig(bool motion, std::uint32_t age = 1000) {
    lift::BindingConfiguration config{};
    config.instance = 9;
    config.generation.boot[0] = 72;
    config.generation.module = 1;
    config.generation.helper = 1;
    config.position_operation = motion ? Operation::SetSuspensionPosition : Operation::Invalid;
    config.minimum = kStart - 500;
    config.maximum = kStart + 500;
    config.max_age_ms = age;
    config.on_position = motion;
    config.stop_policy_approved = motion;
    return config;
}

DriverInstance SuspensionConfig(bool motion) {
    DriverInstance i{};
    i.instance_id = 9;
    i.model = "im57ec20";
    i.address = 0x16;
    i.max_age_ms = 1000;
    i.stop_policy_approved = motion;
    i.suspension_options = {
        true, motion, 40, kStart - 500, kStart + 500, 100, 140, 220, 330, 440, 500, 0,
        1,    50,     1,  700,          80,           1,   2,   4,   7};
    return i;
}

std::uint32_t Word(const CanFrame& frame) {
    return frame.data[4] | (std::uint32_t{frame.data[5]} << 8) |
           (std::uint32_t{frame.data[6]} << 16) | (std::uint32_t{frame.data[7]} << 24);
}

class MotorPeer {
public:
    im57ec20::ReplayCan lane{&Reply, this};
    unsigned uploads = 0, downloads = 0, triggers = 0, stops = 0, targets = 0;
    unsigned bad_wire = 0, budget_violations = 0;
    bool continue_moving = false, stop_transition = true, stop_ack = true, protect = true;
    bool corrupt_profile_readback = false;
    lift::MailboxBinding* revoke_during_fault_upload = nullptr;
    std::uint32_t target = 0;

    bool Open() {
        lane.SetIdleReceiveHandler(&Heartbeat);
        return lane.Open().ok();
    }

    static Result<SocketCanLinkInfo> Probe(void* context, std::uint64_t deadline) {
        auto& p = *static_cast<MotorPeer*>(context);
        const auto now = MonotonicUs();
        if (deadline <= now || deadline - now > 50000)
            ++p.budget_violations;
        SocketCanLinkInfo link{};
        link.up = link.is_can = link.has_bitrate = link.has_state = link.has_stats =
            link.has_berr_counter = link.has_interface_stats = true;
        link.bitrate = 1000000;
        link.state = CAN_STATE_ERROR_ACTIVE;
        return Result<SocketCanLinkInfo>::Ok(link);
    }

private:
    static void Heartbeat(void*, im57ec20::ReplayCan& bus) noexcept {
        CanFrame f{};
        f.id = 0x716;
        f.dlc = 1;
        f.rx_origin = CanRxOrigin::Bus;
        f.data[0] = 5;
        (void)bus.Inject(f);
    }

    static Status Reply(void* p, im57ec20::ReplayCan& bus, const CanFrame& request) noexcept {
        return static_cast<MotorPeer*>(p)->Respond(bus, request);
    }

    Status Respond(im57ec20::ReplayCan& bus, const CanFrame& req) noexcept {
        const auto bad = [&] {
            ++bad_wire;
            return Status(ErrorCode::EInvalidRequest);
        };
        if (req.id != 0x616 || req.dlc != 8 || req.extended || req.remote || req.fd)
            return bad();
        const auto index = static_cast<std::uint16_t>(req.data[1] | (unsigned{req.data[2]} << 8));
        CanFrame response{};
        response.id = 0x596;
        response.rx_origin = CanRxOrigin::Bus;
        response.dlc = 8;
        response.data[1] = req.data[1];
        response.data[2] = req.data[2];
        response.data[3] = req.data[3];
        if (req.data[0] == 0x40) {
            ++uploads;
            response.data[0] = 0x43;
            std::uint32_t v = 0;
            switch (index) {
            case 0x1018:
                v = req.data[3] == 1 ? 0x04cd : 0x5ab9;
                break;
            case 0x1017:
                response.data[0] = 0x4b;
                v = 1000;
                break;
            case 0x6041:
                response.data[0] = 0x4b;
                v = status_;
                break;
            case 0x6061:
                response.data[0] = 0x4f;
                v = 1;
                break;
            case 0x6064:
                v = position_;
                break;
            case 0x606c:
                break;
            case 0x2150:
                response.data[0] = 0x4b;
                v = 22;
                break;
            case 0x2151:
                response.data[0] = 0x4b;
                v = 1;
                break;
            case 0x2180:
                response.data[0] = 0x4b;
                v = 5;
                break;
            case 0x603f:
                response.data[0] = 0x4b;
                if (revoke_during_fault_upload) {
                    revoke_during_fault_upload->OwnerRevoke();
                    revoke_during_fault_upload = nullptr;
                }
                break;
            case 0x60fd:
                v = protect ? 0 : 4;
                break;
            case 0x607a:
                v = target;
                break;
            case 0x6081:
                v = corrupt_profile_readback ? velocity_ + 1 : velocity_;
                break;
            case 0x6083:
                v = accel_;
                break;
            case 0x6084:
                v = decel_;
                break;
            default:
                return bad();
            }
            for (unsigned byte = 0; byte < 4; ++byte)
                response.data[4 + byte] = static_cast<std::uint8_t>(v >> (8 * byte));
        } else {
            ++downloads;
            response.data[0] = 0x60;
            const auto value = Word(req);
            if (index == 0x6040 && req.data[0] == 0x2b) {
                switch (value) {
                case 0x06:
                    status_ = 0x0231;
                    break;
                case 0x07:
                    status_ = 0x0233;
                    break;
                case 0x0f:
                    status_ = static_cast<std::uint16_t>(0x0237 | (status_ & 0x0400));
                    break;
                case 0x3f:
                    ++triggers;
                    if (!continue_moving)
                        position_ = target;
                    status_ = continue_moving ? 0x1237 : 0x1637;
                    break;
                case 0x02:
                    ++stops;
                    if (stop_transition)
                        status_ = 0x0217;
                    if (!stop_ack)
                        return Status::Ok();
                    break;
                default:
                    return bad();
                }
            } else if (req.data[0] == 0x23) {
                switch (index) {
                case 0x607a:
                    target = value;
                    ++targets;
                    break;
                case 0x6081:
                    velocity_ = value;
                    break;
                case 0x6083:
                    accel_ = value;
                    break;
                case 0x6084:
                    decel_ = value;
                    break;
                default:
                    return bad();
                }
            } else {
                return bad();
            }
        }
        return bus.Inject(response) ? Status::Ok() : Status(ErrorCode::EDeviceBusy);
    }

    std::uint16_t status_ = 0x0250;
    std::uint32_t position_ = static_cast<std::uint32_t>(kStart);
    std::uint32_t velocity_ = 0, accel_ = 0, decel_ = 0;
};

struct MotorFixture {
    MotorPeer peer;
    lift::MailboxBinding binding;
    aux::SuspensionAxis axis;
    unsigned stop_accepted = 0, stop_sent = 0, stop_confirmed = 0, stop_unknown = 0;
    unsigned move_failed = 0, move_confirmed = 0;
    driver::CommandTicket stop_ticket = 0;

    explicit MotorFixture(bool motion)
        : binding(BindingConfig(motion), std::make_shared<lift::ModuleSignals>()),
          axis(peer.lane, SuspensionConfig(motion), binding, &MotorPeer::Probe, &peer) {}

    void Start() {
        KM3_REQUIRE(peer.Open());
        KM3_REQUIRE(axis.Open().ok());
        KM3_CHECK_EQ(peer.downloads, 0U);
        KM3_CHECK_EQ(peer.uploads, 0U);
        driver::DriverSnapshot initial{};
        KM3_REQUIRE(binding.ReadSnapshot(9, initial).ok());
        KM3_CHECK_EQ(initial.validity, Validity::Missing);
        KM3_CHECK_EQ(initial.sample_seq, 0U);
        KM3_CHECK_EQ(initial.measured_fields, 0U);
        axis.Step();
        KM3_CHECK_EQ(peer.uploads, 0U);  // Passive heartbeat admission.
        axis.Step();
        axis.Step();
        KM3_CHECK_EQ(peer.downloads, 0U);
        KM3_CHECK_EQ(peer.budget_violations, 0U);
        KM3_CHECK(binding.Ready());
    }

    Result<driver::CommandTicket> Move(std::int32_t target) {
        return binding.Submit({9, Operation::SetSuspensionPosition, MonotonicUs() + 800000,
                               driver::MakeSuspensionPositionPayload(target)});
    }

    void Stop(bool expired = false) {
        const auto deadline = expired ? MonotonicUs() - 1 : MonotonicUs() + 300000;
        const auto stopped = binding.RequestStop({9, driver::StopReason::Emergency, deadline});
        KM3_REQUIRE(stopped.ok());
        stop_ticket = stopped.value();
        axis.DrainStops();  // No ordinary Step is required to issue the STOP.
        Results();
    }

    void Results() {
        for (auto r = binding.PollResult(); r; r = binding.PollResult()) {
            const auto& event = r.value();
            if (event.ticket == stop_ticket) {
                if (event.phase == Phase::Accepted)
                    ++stop_accepted;
                if (event.phase == Phase::Sent)
                    ++stop_sent;
                if (event.phase == Phase::Unknown)
                    ++stop_unknown;
                if (event.phase == Phase::Confirmed) {
                    KM3_CHECK_EQ(event.completion_basis, driver::CompletionBasis::FeedbackReached);
                    ++stop_confirmed;
                }
            } else {
                if (event.phase == Phase::Failed)
                    ++move_failed;
                if (event.phase == Phase::Confirmed) {
                    KM3_CHECK_EQ(event.completion_basis, driver::CompletionBasis::FeedbackReached);
                    ++move_confirmed;
                }
            }
        }
    }

    void DriveUntilTriggered() {
        KM3_REQUIRE(Move(kTarget).ok());
        for (unsigned i = 0; i < 25 && !peer.triggers; ++i) {
            axis.DrainStops();
            axis.Step();
            Results();
        }
        KM3_REQUIRE(peer.triggers == 1);
    }

    void FinishStop() {
        for (unsigned i = 0; i < 40 && axis.Busy(); ++i) {
            std::this_thread::sleep_for(4ms);
            axis.DrainStops();
            Results();
        }
        KM3_CHECK(!axis.Busy());
        KM3_CHECK_EQ(peer.bad_wire, 0U);
        KM3_CHECK_EQ(peer.budget_violations, 0U);
    }
};

class SerialPeer final : public IRs485Device {
public:
    unsigned reads = 0, writes = 0, lifecycle = 0;
    bool bad_crc = false;
    SerialConfig config{9600, 8, 1, 'N', 100, 0};
    const std::string& LogicalName() const noexcept override { return name_; }
    Rs485Backend Backend() const noexcept override { return Rs485Backend::UsbSerial; }
    const SerialConfig& Config() const noexcept override { return config; }
    Status Open() noexcept override {
        ++lifecycle;
        return Status(ErrorCode::ECommandRejected);
    }
    Status Close() noexcept override {
        ++lifecycle;
        return Status(ErrorCode::ECommandRejected);
    }
    bool IsOpen() const noexcept override { return true; }
    DeviceStatus StatusOf() const override { return {}; }
    Rs485BusStats Stats() const override { return {}; }

    Result<ModbusResponse> ModbusRead(std::uint8_t slave, ModbusFunction function,
                                      std::uint16_t reg, std::uint16_t count) override {
        ++reads;
        KM3_CHECK_EQ(slave, 0x65);
        KM3_CHECK_EQ(function, ModbusFunction::ReadHoldingRegisters);
        KM3_CHECK_EQ(reg, 0x003d);
        KM3_CHECK_EQ(count, 3U);
        if (bad_crc)
            return Result<ModbusResponse>::Err(ErrorCode::EVerifyFailed);
        return Result<ModbusResponse>::Ok({{0x004a, 0xff0e, 0x001b}, 35000});
    }
    Status ModbusWrite(std::uint8_t, ModbusFunction, std::uint16_t,
                       const std::vector<std::uint16_t>&) override {
        ++writes;
        return Status(ErrorCode::ECommandRejected);
    }
    Status WriteOnly(const std::vector<std::uint8_t>&) override {
        ++writes;
        return Status(ErrorCode::ECommandRejected);
    }
    Result<std::vector<std::uint8_t>> Transact(const std::vector<std::uint8_t>&,
                                               std::size_t) override {
        KM3_CHECK(false);
        return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
    }

private:
    const std::string name_{"test-usb"};
};

}  // namespace

KM3_TEST(suspension_readonly_uses_borrowed_lane_and_publishes_only_measured_counts) {
    MotorFixture f(false);
    f.Start();
    driver::DriverSnapshot sample{};
    KM3_REQUIRE(f.binding.ReadSnapshot(9, sample).ok());
    KM3_CHECK_EQ(sample.validity, Validity::Valid);
    KM3_CHECK_EQ(sample.measured.position_counts, kStart);
    KM3_CHECK_EQ(sample.timestamp_source, driver::TimestampSource::HostReceive);
    KM3_CHECK(sample.measured_fields & driver::FieldMask(driver::ValueField::PositionCounts));
    KM3_CHECK(!(sample.measured_fields & driver::FieldMask(driver::ValueField::PositionMm)));
    KM3_CHECK_EQ(sample.target_fields, 0U);
    KM3_CHECK(!f.Move(kTarget).ok());
    f.axis.Shutdown();
    KM3_CHECK(f.peer.lane.IsOpen());
    KM3_CHECK_EQ(f.peer.downloads, 0U);
    KM3_CHECK_EQ(f.peer.bad_wire, 0U);
}

KM3_TEST(suspension_rejects_excess_travel_and_unsafe_inputs_before_download) {
    MotorFixture f(true);
    f.Start();
    KM3_REQUIRE(f.Move(kStart + 250).ok());  // Global range permits; per-move budget does not.
    f.axis.Step();
    f.Results();
    KM3_CHECK_EQ(f.move_failed, 1U);
    KM3_CHECK_EQ(f.peer.downloads, 0U);
    f.peer.protect = false;
    f.axis.Step();
    f.axis.Step();
    KM3_REQUIRE(f.Move(kTarget).ok());
    f.axis.Step();
    f.Results();
    KM3_CHECK_EQ(f.move_failed, 2U);
    KM3_CHECK_EQ(f.peer.downloads, 0U);
}

KM3_TEST(suspension_exact_signed_position_and_feedback_completion) {
    MotorFixture f(true);
    f.Start();
    f.DriveUntilTriggered();
    KM3_CHECK_EQ(f.peer.target, static_cast<std::uint32_t>(kTarget));
    KM3_CHECK_EQ(f.peer.targets, 1U);
    KM3_CHECK_EQ(f.move_confirmed, 0U);
    for (unsigned i = 0; i < 30 && f.axis.Busy(); ++i) {
        f.axis.Step();
        f.Results();
        std::this_thread::sleep_for(4ms);
    }
    KM3_CHECK_EQ(f.move_confirmed, 1U);
    KM3_CHECK_EQ(f.peer.triggers, 1U);
    KM3_CHECK_EQ(f.peer.bad_wire, 0U);
    f.Stop();
    KM3_CHECK_EQ(f.stop_confirmed, 0U);
    f.FinishStop();
    KM3_CHECK_EQ(f.stop_confirmed, 1U);
    f.Stop();
    KM3_CHECK_EQ(f.peer.stops, 1U);
    KM3_CHECK_EQ(f.stop_sent, 1U);
    KM3_CHECK_EQ(f.stop_confirmed, 1U);  // Previous feedback is not a new confirmation.
    KM3_CHECK_EQ(f.stop_unknown, 1U);
}

KM3_TEST(suspension_stop_independent_of_expiry_and_requires_current_feedback) {
    for (unsigned variant = 0; variant < 4; ++variant) {
        MotorFixture f(true);
        f.peer.continue_moving = true;
        f.peer.stop_transition = variant != 1;  // ACK + enabled/zero-speed is not stopped.
        f.peer.stop_ack = variant != 2;
        f.Start();
        f.DriveUntilTriggered();
        f.Stop(variant == 3);
        KM3_CHECK_EQ(f.stop_accepted, 1U);
        KM3_CHECK_EQ(f.peer.stops, 1U);
        KM3_CHECK_EQ(f.stop_confirmed, 0U);
        f.FinishStop();
        KM3_CHECK_EQ(f.stop_confirmed, variant == 0 ? 1U : 0U);
        KM3_CHECK_EQ(f.stop_unknown, variant == 0 ? 0U : 1U);
        KM3_CHECK_EQ(f.stop_sent, variant == 2 ? 0U : 1U);
        KM3_CHECK_EQ(f.peer.triggers, 1U);
        f.axis.Shutdown();
        KM3_CHECK_EQ(f.peer.stops, 1U);
    }
}

KM3_TEST(suspension_revoked_queue_or_wrong_readback_never_triggers) {
    {
        MotorFixture f(true);
        f.Start();
        KM3_REQUIRE(f.Move(kTarget).ok());
        f.Stop();
        f.axis.Step();
        f.Results();
        KM3_CHECK_EQ(f.peer.downloads, 0U);
        KM3_CHECK_EQ(f.stop_unknown, 1U);
        KM3_CHECK_EQ(f.move_failed, 1U);
    }
    {
        MotorFixture f(true);
        f.peer.corrupt_profile_readback = true;
        f.Start();
        KM3_REQUIRE(f.Move(kTarget).ok());
        for (unsigned i = 0; i < 25 && f.peer.stops == 0; ++i) f.axis.Step();
        KM3_CHECK_EQ(f.peer.targets, 1U);
        KM3_CHECK_EQ(f.peer.triggers, 0U);
        KM3_CHECK_EQ(f.peer.stops, 1U);
        f.FinishStop();
        KM3_CHECK_EQ(f.move_failed, 1U);
    }
}

KM3_TEST(suspension_shared_owner_defers_motion_and_rechecks_lease_at_wire_send) {
    MotorFixture f(true);
    f.Start();
    f.peer.continue_moving = true;
    KM3_REQUIRE(f.Move(kTarget).ok());
    const auto starting_uploads = f.peer.uploads;
    for (unsigned i = 0; i < 4; ++i) f.axis.Step(false);
    KM3_CHECK(f.peer.uploads > starting_uploads);
    KM3_CHECK_EQ(f.peer.downloads, 0U);
    KM3_CHECK(!f.binding.PollResult().ok());
    for (unsigned i = 0; i < 25 && !f.peer.triggers; ++i) f.axis.Step();
    KM3_REQUIRE(f.peer.triggers == 1);
    const auto before = f.peer.downloads;
    f.peer.revoke_during_fault_upload = &f.binding;
    f.axis.Step();
    // Revocation occurred after the poll was entered; the next ordinary
    // write (clear the PP trigger edge) cannot reach the wire. STOP still does.
    KM3_CHECK_EQ(f.peer.downloads, before + 1);
    KM3_CHECK_EQ(f.peer.stops, 1U);
    f.FinishStop();
    KM3_CHECK_EQ(f.move_confirmed, 0U);
    KM3_CHECK_EQ(f.move_failed, 1U);
}

KM3_TEST(imu_fc03_preserves_sign_radians_freshness_and_last_good) {
    SerialPeer peer;
    lift::MailboxBinding mailbox(BindingConfig(false, 20), std::make_shared<lift::ModuleSignals>());
    DriverInstance instance{};
    instance.instance_id = 9;
    instance.address = 0x65;
    instance.max_age_ms = 20;
    instance.model = "wtgahrs02a";
    aux::ImuAxis imu(peer, instance, mailbox);
    KM3_REQUIRE(imu.Validate().ok());
    driver::DriverSnapshot sample{};
    KM3_REQUIRE(mailbox.ReadSnapshot(9, sample).ok());
    KM3_CHECK_EQ(sample.sample_seq, 0U);
    KM3_CHECK_EQ(sample.validity, Validity::Missing);
    imu.Step();
    KM3_REQUIRE(mailbox.ReadSnapshot(9, sample).ok());
    KM3_CHECK_EQ(sample.validity, Validity::Valid);
    KM3_CHECK_EQ(sample.sample_seq, 1U);
    KM3_CHECK_EQ(sample.measured_fields, driver::FieldMask(driver::ValueField::Attitude));
    KM3_CHECK_EQ(sample.timestamp_source, driver::TimestampSource::HostReceive);
    constexpr auto radians = 3.14159265358979323846 / 32768.0;
    KM3_CHECK(std::abs(sample.measured.attitude_rad[0] - 74 * radians) < 1e-7);
    KM3_CHECK(std::abs(sample.measured.attitude_rad[1] - (-242 * radians)) < 1e-7);
    KM3_CHECK(std::abs(sample.measured.attitude_rad[2] - 27 * radians) < 1e-7);
    const auto last_good = sample.received_mono_us;
    std::this_thread::sleep_for(25ms);
    KM3_REQUIRE(mailbox.ReadSnapshot(9, sample).ok());
    KM3_CHECK_EQ(sample.validity, Validity::Stale);
    peer.bad_crc = true;
    imu.Step();
    imu.Step();  // A poisoned RTU transaction cannot be followed by a new read.
    KM3_REQUIRE(mailbox.ReadSnapshot(9, sample).ok());
    KM3_CHECK_EQ(sample.validity, Validity::Fault);
    KM3_CHECK_EQ(sample.error, ErrorCode::EVerifyFailed);
    KM3_CHECK_EQ(sample.sample_seq, 1U);
    KM3_CHECK_EQ(sample.received_mono_us, last_good);
    KM3_CHECK_EQ(peer.reads, 2U);
    KM3_CHECK_EQ(peer.writes, 0U);
    KM3_CHECK_EQ(peer.lifecycle, 0U);
}

KM3_TEST_MAIN()
