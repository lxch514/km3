#include "km3/drivers/im57ec20.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <limits>
#include <linux/can/netlink.h>
#include <thread>
#include <vector>

using namespace km3;
using namespace km3::im57ec20;

namespace {

unsigned checks = 0, failures = 0;
#define CHECK(expr)                                                                                \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(expr)) {                                                                             \
            ++failures;                                                                            \
            std::fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr);                 \
        }                                                                                          \
    } while (false)

using Bytes = std::array<std::uint8_t, 8>;
std::uint64_t clock_us = 1000000;
std::uint64_t FakeNow() noexcept {
    return clock_us;
}

std::uint16_t Index(const CanFrame& f) {
    return std::uint16_t(f.data[1] | (unsigned{f.data[2]} << 8));
}

std::uint16_t Word(const CanFrame& f) {
    return std::uint16_t(f.data[4] | (unsigned{f.data[5]} << 8));
}

Bytes WireData(const CanFrame& f) {
    Bytes bytes{};
    std::copy_n(f.data.begin(), bytes.size(), bytes.begin());
    return bytes;
}

CanFrame Frame(std::uint32_t id, std::uint8_t dlc, Bytes bytes) {
    CanFrame f{};
    f.id = id;
    f.dlc = dlc;
    f.rx_origin = CanRxOrigin::Bus;
    std::copy(bytes.begin(), bytes.end(), f.data.begin());
    return f;
}

struct Fixture {
    // All literals here are independent of the encoder and decoder in the driver.
    // Driver writes are checked against fixed request vectors in the tests below.
    Bytes position{0x43, 0x64, 0x60, 0, 0xfe, 0xff, 0xff, 0xff};
    Bytes speed{0x43, 0x6c, 0x60, 0, 0, 0, 0, 0};
    Bytes mode{0x4f, 0x61, 0x60, 0, 1, 0, 0, 0};
    Bytes status{0x4b, 0x41, 0x60, 0, 0x37, 0x02, 0, 0};
    Bytes configured_node{0x4b, 0x50, 0x21, 0, 0x16, 0, 0, 0};
    Bytes eds_quick_stop_deceleration{0x43, 0x85, 0x60, 0, 0, 0, 0, 0};
    Bytes digital_inputs{0x43, 0xfd, 0x60, 0, 0x02, 0, 0, 0};
    Bytes fault_code{0x4b, 0x3f, 0x60, 0, 0, 0, 0, 0};
    Bytes velocity{}, accel{}, decel{}, target{};
    bool wrong_vendor = false, wrong_rx_flags = false, boot = false, emcy = false;
    bool interleave = true, peer_heartbeats = true, lose_trigger_ack = false;
    bool hold_motion = false, lose_stop_ack = false, wrong_profile = false, wrong_echo = false;
    bool ignore_power = false, ignore_ack = false;
    std::uint16_t late_echo_on_stop = 0;
    std::uint8_t nmt = 5;
    // Lisan 4.05 p27 transition 11, independent of the driver's constants.
    std::uint16_t stop_status = 0x0217;
    std::uint16_t drop_index = 0, abort_index = 0;
    Driver* request_stop_on_write = nullptr;
    std::uint16_t stop_on_index = 0;
    ErrorCode stop_requested_during_send = ErrorCode::Ok;
    std::vector<CanFrame> sent;
    std::vector<CanFrame> writes;
    ReplayCan bus{&Handle, this};

    Fixture() {
        sent.reserve(1000);
        writes.reserve(50);
        clock_us = 1000000;
    }

    static Status Handle(void* context, ReplayCan& bus, const CanFrame& request) noexcept {
        return static_cast<Fixture*>(context)->Reply(bus, request);
    }

    Status Reply(ReplayCan& can, const CanFrame& req) {
        sent.push_back(req);
        CHECK(req.id == 0x616 && req.dlc == 8 && !req.extended && !req.remote && !req.fd);
        CHECK(req.data[0] == 0x40 || req.data[0] == 0x23 || req.data[0] == 0x2b);
        CHECK(Index(req) != 0x1000);
        if (req.data[0] == 0x40) {
            CHECK(req.data[4] == 0 && req.data[5] == 0 && req.data[6] == 0 && req.data[7] == 0);
        }
        const auto index = Index(req);
        CHECK(index != 0x6085);  // EDS-only object is neither read nor written.
        if (late_echo_on_stop && index == 0x6040 && Word(req) == 2)
            CHECK(can.Inject(Frame(0x596, 4, {0x4b, static_cast<std::uint8_t>(late_echo_on_stop),
                                             static_cast<std::uint8_t>(late_echo_on_stop >> 8), 0})));
        if (index == drop_index)
            return Status::Ok();
        if (index == abort_index) {
            CHECK(can.Inject(
                Frame(0x596, 8, {0x80, req.data[1], req.data[2], req.data[3], 0, 0, 2, 6})));
            return Status::Ok();
        }
        if (index == 0x1018 && req.data[3] == 1 && peer_heartbeats) {
            if (interleave) {
                // Other node, stale echo for another object, a local echo and an RTR.
                auto local = Frame(0x716, 1, {4});
                local.rx_origin = CanRxOrigin::LocalHost;
                CHECK(can.Inject(local));
                CHECK(can.Inject(Frame(0x701, 1, {5})));
                CHECK(can.Inject(Frame(0x596, 8, {0x43, 0x64, 0x60, 0, 0xf1, 0, 0, 0})));
                auto rtr = Frame(0x716, 1, {4});
                rtr.remote = true;
                CHECK(can.Inject(rtr));
            }
            if (boot)
                CHECK(can.Inject(Frame(0x716, 1, {0})));
            CHECK(can.Inject(Frame(0x716, 1, {nmt})));
        }
        if (emcy && index == 0x6061) {
            CHECK(can.Inject(Frame(0x096, 8, {0x10, 0x23, 0x01})));
            CHECK(can.Inject(Frame(0x096, 8, {0, 0, 0})));  // cannot hide original event
        }
        Bytes answer{};
        if (req.data[0] != 0x40) {
            writes.push_back(req);
            answer = {0x60, req.data[1], req.data[2], req.data[3], 0, 0, 0, 0};
            if (request_stop_on_write && index == stop_on_index) {
                auto* stop = request_stop_on_write;
                request_stop_on_write = nullptr;
                // RequestStop is the only cross-thread entry; no concurrent Rx/Tx.
                std::thread t(
                    [this, stop] { stop_requested_during_send = stop->RequestStop().code(); });
                t.join();
            }
            CHECK(req.data[3] == 0);
            switch (index) {
            case 0x6040:
                switch (Word(req)) {
                case 0x0006:
                    if (!ignore_power)
                        status[4] = 0x31;
                    break;
                case 0x0007:
                    if (!ignore_power)
                        status[4] = 0x33;
                    break;
                case 0x000f:
                    if (!ignore_power)
                        status[4] = 0x37;
                    status[5] &= 0xef;
                    break;
                case 0x003f:
                    if (lose_trigger_ack)
                        return Status::Ok();
                    status[5] = ignore_ack ? 0x02 : 0x12;
                    if (!hold_motion) {
                        status[5] |= 4;
                        std::copy(target.begin() + 4, target.end(), position.begin() + 4);
                    } else {
                        speed[4] = 5;
                    }
                    break;
                case 0x0002:
                    CHECK((WireData(req) == Bytes{0x2b, 0x40, 0x60, 0, 0x02, 0, 0, 0}));
                    CHECK(status[4] == 0x37 && (status[5] & 0x03) == 0x02);
                    if (lose_stop_ack)
                        return Status::Ok();
                    status[4] = static_cast<std::uint8_t>(stop_status & 0xff);
                    status[5] = static_cast<std::uint8_t>(stop_status >> 8);
                    speed[4] = 0;
                    break;
                default:
                    CHECK(false);
                    break;
                }
                break;
            case 0x6081:
                velocity = WireData(req);
                break;
            case 0x6083:
                accel = WireData(req);
                break;
            case 0x6084:
                decel = WireData(req);
                break;
            case 0x607a:
                target = WireData(req);
                break;
            default:
                CHECK(false);
                break;
            }
        } else {
            switch (index) {
            case 0x1018:
                answer = req.data[3] == 1 ? Bytes{0x43, 0x18, 0x10, 1, 0xcd, 4, 0, 0}
                                          : Bytes{0x43, 0x18, 0x10, 2, 0xb9, 0x5a, 0, 0};
                if (req.data[3] == 1 && wrong_vendor)
                    answer[4] = 2;
                if (req.data[3] == 1 && wrong_echo)
                    answer[3] = 4;
                break;
            case 0x1017:
                answer = {0x4b, 0x17, 0x10, 0, 0xe8, 3, 0, 0};
                break;
            case 0x6041:
                answer = status;
                break;
            case 0x6061:
                answer = mode;
                break;
            case 0x6064:
                answer = position;
                break;
            case 0x606c:
                answer = speed;
                break;
            case 0x2150:
                answer = configured_node;
                break;
            case 0x2151:
                answer = {0x4b, 0x51, 0x21, 0, 1, 0, 0, 0};
                break;
            case 0x2180:
                answer = {0x4b, 0x80, 0x21, 0, 5, 0, 0, 0};
                break;
            case 0x6085:
                answer = eds_quick_stop_deceleration;
                break;
            case 0x60fd:
                answer = digital_inputs;
                break;
            case 0x603f:
                answer = fault_code;
                break;
            case 0x6081:
                answer = velocity;
                answer[0] = 0x43;
                if (wrong_profile)
                    answer[4] ^= 0xff;
                break;
            case 0x6083:
                answer = accel;
                answer[0] = 0x43;
                break;
            case 0x6084:
                answer = decel;
                answer[0] = 0x43;
                break;
            case 0x607a:
                answer = target;
                answer[0] = 0x43;
                break;
            default:
                CHECK(false);
                break;
            }
        }
        auto frame = Frame(0x596, 8, answer);
        if (wrong_rx_flags && index == 0x6064)
            frame.extended = true;
        CHECK(can.Inject(frame));
        return Status::Ok();
    }

    unsigned Controlword(std::uint16_t word) const {
        return static_cast<unsigned>(
            std::count_if(writes.begin(), writes.end(), [word](const auto& frame) {
                return Index(frame) == 0x6040 && Word(frame) == word;
            }));
    }
};

Status Tick(Driver& driver, std::uint64_t advance_us = 25000) {
    clock_us += advance_us;
    return driver.Poll();
}

MotionPermit Permit() {
    MotionPermit p;
    p.motion_authorized = p.mechanical_profile_verified = p.halt_verified = true;
    p.expires_us = clock_us + 5000000;
    p.lower_position_raw = -100;
    p.upper_position_raw = 100;
    p.max_single_travel_raw = 50;
    p.max_total_travel_raw = 70;
    p.profile_velocity_raw = 4000;
    p.profile_accel_raw = 12000;
    p.profile_decel_raw = 11000;
    p.max_feedback_speed_raw = 120;
    p.zero_speed_tolerance_raw = 0;
    p.target_tolerance_raw = 1;
    p.stop_max_travel_raw = 10;
    p.stop_position_tolerance_raw = 1;
    p.motion_timeout_ms = 1000;
    p.stop_timeout_ms = 250;
    return p;
}

void Prime(Driver& driver) {
    CHECK(driver.Open());
    CHECK(Tick(driver));
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().fresh);
}

void ReadOnlyAndExpiry() {
    Driver invalid(Target{});
    CHECK(invalid.GetSnapshot().health == Health::Closed);
    CHECK(invalid.Open().code() == ErrorCode::EInvalidConfig);
    CHECK(!invalid.Arm(Permit()));
    CHECK(!invalid.MoveAbsolute(5));
    CHECK(!invalid.RequestStop());
    CHECK(invalid.Close());
    Driver invalid_bus(Target{"can0", 0x16, 1000000});
    CHECK(invalid_bus.Open().code() == ErrorCode::EInvalidConfig);
    Driver invalid_rate(Target{"can1", 0x16, 500000});
    CHECK(invalid_rate.Open().code() == ErrorCode::EInvalidConfig);

    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    CHECK(f.sent.empty() && !f.bus.IsOpen());
    CHECK(driver.Open() && driver.GetSnapshot().health == Health::Missing);
    CHECK(f.bus.Inject(Frame(0x716, 1, {4})));  // queued before first polling: discard
    CHECK(Tick(driver));
    const auto snapshot = driver.GetSnapshot();
    CHECK(snapshot.health == Health::Ready && snapshot.last_good.sequence == 1);
    CHECK(snapshot.nmt_state == 5 && snapshot.heartbeat_count == 1);
    CHECK(snapshot.last_good.position_raw == -2 && snapshot.last_good.statusword == 0x0237);
    CHECK(snapshot.last_good.configured_node == 0x16 && snapshot.last_good.bitrate_code == 5);
    CHECK(snapshot.last_good.drive_state == DriveState::Enabled);
    CHECK(f.sent.size() == 10);
    CHECK(WireData(f.sent.at(0)) == (Bytes{0x40, 0x18, 0x10, 0x01, 0, 0, 0, 0}));
    CHECK(WireData(f.sent.at(2)) == (Bytes{0x40, 0x41, 0x60, 0, 0, 0, 0, 0}));
    CHECK(WireData(f.sent.at(4)) == (Bytes{0x40, 0x64, 0x60, 0, 0, 0, 0, 0}));
    CHECK(!driver.Arm(Permit()));  // one coherent identity pair is insufficient
    f.speed = {0x43, 0x6c, 0x60, 0, 0x00, 0x00, 0x00, 0x80};
    f.mode[4] = 0xfd;
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().last_good.speed_raw == std::numeric_limits<std::int32_t>::min());
    CHECK(driver.GetSnapshot().last_good.mode == -3);
    clock_us += 1000000;
    CHECK(driver.GetSnapshot().health == Health::Stale && !driver.GetSnapshot().fresh);
    CHECK(driver.Close());
    CHECK(driver.Close());
    CHECK(f.writes.empty());
}

void BadTraffic() {
    Fixture f;
    Driver driver(f.bus, {10}, &FakeNow);
    Prime(driver);
    f.wrong_vendor = true;
    CHECK(Tick(driver).code() == ErrorCode::ECommandRejected);
    CHECK(driver.GetSnapshot().last_good.sequence == 2);
    CHECK(!driver.GetSnapshot().fresh && !driver.Arm(Permit()) && f.writes.empty());
    f.wrong_vendor = false;
    f.position[0] = 0x41;  // segmented upload: rejected without a protocol-abort TX
    CHECK(!Tick(driver));
    CHECK(driver.GetSnapshot().quarantined && driver.GetSnapshot().last_good.sequence == 2);
    const auto tx = f.sent.size();
    CHECK(!Tick(driver));
    CHECK(driver.Close());
    CHECK(!driver.Open());
    CHECK(f.sent.size() == tx && f.writes.empty());
}

void TimeoutAndEcho() {
    Fixture f;
    Driver driver(f.bus, {10}, &FakeNow);
    Prime(driver);
    f.wrong_echo = true;
    CHECK(Tick(driver).code() == ErrorCode::ECommandTimeout);
    CHECK(driver.GetSnapshot().quarantined && driver.GetSnapshot().health == Health::Stale);
    CHECK(f.bus.Inject(Frame(0x596, 8, {0x43, 0x18, 0x10, 1, 0xcd, 4, 0, 0})));
    const auto tx = f.sent.size();
    CHECK(!Tick(driver));
    CHECK(f.sent.size() == tx && driver.GetSnapshot().last_good.sequence == 2);
}

void MissingHeartbeatAndDriveConfiguration() {
    bool invalid_address_observed = false;
    Options options;
    options.observer_context = &invalid_address_observed;
    options.observer = [](void* context, bool tx, const CanFrame& frame, std::uint64_t) noexcept {
        if (!tx && frame.id == 0x596 && frame.dlc == 8 &&
            WireData(frame) == Bytes{0x4b, 0x50, 0x21, 0, 1, 0, 0, 0})
            *static_cast<bool*>(context) = true;
    };
    Fixture f;
    Driver driver(f.bus, options, &FakeNow);
    CHECK(driver.Open());
    f.peer_heartbeats = false;
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().health == Health::Missing && !driver.GetSnapshot().fresh);
    CHECK(driver.GetSnapshot().last_good.sequence == 0);
    CHECK(driver.GetSnapshot().last_error == ErrorCode::ECommandTimeout);
    CHECK(!driver.Arm(Permit()) && f.writes.empty());
    f.peer_heartbeats = true;
    f.configured_node[4] = 0x1;
    CHECK(Tick(driver).code() == ErrorCode::EInvalidConfig);
    CHECK(driver.GetSnapshot().last_good.sequence == 0);
    CHECK(invalid_address_observed);
    CHECK(driver.GetSnapshot().health == Health::Fault && !driver.Arm(Permit()));
    f.configured_node[4] = 0x16;
    CHECK(Tick(driver));
    const auto good = driver.GetSnapshot().last_good;
    CHECK(good.sequence == 1 && good.configured_node == 0x16);
    f.configured_node[4] = 0x01;
    f.position[4] = 0xff;
    CHECK(Tick(driver).code() == ErrorCode::EInvalidConfig);
    const auto failed = driver.GetSnapshot();
    CHECK(failed.health == Health::Fault && !failed.fresh);
    CHECK(failed.last_good.sequence == good.sequence &&
          failed.last_good.started_us == good.started_us &&
          failed.last_good.received_us == good.received_us &&
          failed.last_good.position_raw == good.position_raw &&
          failed.last_good.configured_node == good.configured_node);
    CHECK(f.writes.empty());
}

void AbortAndEmcy() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    Prime(driver);
    f.abort_index = 0x6064;
    CHECK(Tick(driver).code() == ErrorCode::ECommandRejected);
    CHECK(driver.GetSnapshot().sdo_abort == 0x06020000 && !driver.GetSnapshot().quarantined);
    f.abort_index = 0;
    f.emcy = true;
    CHECK(!Tick(driver));
    CHECK(driver.GetSnapshot().emcy_code == 0x2310 && !driver.GetSnapshot().fresh);
    CHECK(driver.GetSnapshot().last_good.sequence == 2 && f.writes.empty());
}

void HeartbeatAndLink() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    Prime(driver);
    f.peer_heartbeats = false;
    CHECK(Tick(driver, 500000));
    CHECK(Tick(driver, 500000));
    const auto good = driver.GetSnapshot().last_good;
    f.position[4] = 0xff;
    CHECK(Tick(driver, 500001));
    const auto stale = driver.GetSnapshot();
    CHECK(!stale.fresh && stale.health == Health::Stale);
    CHECK(stale.last_error == ErrorCode::ECommandTimeout);
    CHECK(stale.last_good.sequence == good.sequence &&
          stale.last_good.started_us == good.started_us &&
          stale.last_good.received_us == good.received_us &&
          stale.last_good.position_raw == good.position_raw);
    CHECK(!driver.Arm(Permit()));
    f.peer_heartbeats = true;
    f.boot = true;
    CHECK(!Tick(driver));
    CHECK(!driver.GetSnapshot().fresh);
    CHECK(f.writes.empty());
    CHECK(driver.Close());
    f.boot = false;
    Prime(driver);
    auto stats = f.bus.Stats();
    ++stats.rx_errors;
    f.bus.SetStats(stats);
    CHECK(!Tick(driver));
    CHECK(!driver.GetSnapshot().fresh && !driver.Arm(Permit()));
}

void PassiveAdmissionBeforeAnyUpload() {
    Fixture f;
    Driver driver(f.bus, {10}, &FakeNow, ReplayAdmission::PassiveHeartbeat);
    CHECK(driver.Open());
    CHECK(f.bus.Inject(Frame(0x716, 1, {5})));  // initial receive history is not fresh
    CHECK(Tick(driver));
    auto reading = driver.GetSnapshot();
    CHECK(reading.last_good.sequence == 0 && reading.heartbeat_count == 0);
    CHECK(reading.health == Health::Missing && reading.last_error == ErrorCode::ECommandTimeout);
    CHECK(f.sent.empty() && reading.bus_stats.tx_frames == 0);

    auto local = Frame(0x716, 1, {5});
    local.rx_origin = CanRxOrigin::LocalHost;
    CHECK(f.bus.Inject(local));
    CHECK(f.bus.Inject(Frame(0x701, 1, {5})));
    auto rtr = Frame(0x716, 1, {5});
    rtr.remote = true;
    CHECK(f.bus.Inject(rtr));
    CHECK(f.bus.Inject(Frame(0x716, 1, {0})));  // boot-up does not qualify
    CHECK(f.bus.Inject(Frame(0x716, 1, {4})));  // NMT Stopped does not serve SDO
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().last_error == ErrorCode::ECommandTimeout && f.sent.empty());

    // A later peer heartbeat advances evidence, but never triggers an upload in its waiting poll.
    CHECK(f.bus.Inject(Frame(0x716, 1, {0x7f})));
    CHECK(Tick(driver));
    reading = driver.GetSnapshot();
    CHECK(reading.nmt_state == 0x7f && reading.heartbeat_count == 2 &&
          reading.last_heartbeat_us != 0);
    CHECK(reading.health == Health::Missing && reading.last_error == ErrorCode::Ok &&
          f.sent.empty());
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().fresh && driver.GetSnapshot().last_good.sequence == 1);
    CHECK(f.sent.size() == 10 && f.writes.empty());

    f.peer_heartbeats = false;
    CHECK(Tick(driver, 500000));
    CHECK(Tick(driver, 500000));
    CHECK(Tick(driver, 500000));
    const auto previous = driver.GetSnapshot();
    const auto tx_count = f.sent.size();
    CHECK(Tick(driver, 1));
    reading = driver.GetSnapshot();
    CHECK(reading.health == Health::Stale && !reading.fresh && f.sent.size() == tx_count);
    CHECK(reading.last_good.sequence == previous.last_good.sequence &&
          reading.last_good.received_us == previous.last_good.received_us);
    CHECK(f.bus.Inject(Frame(0x716, 1, {5})));  // queued across long UI pause, discard again
    CHECK(Tick(driver, 1000000));
    CHECK(driver.GetSnapshot().health == Health::Stale && f.sent.size() == tx_count);
    CHECK(f.bus.Inject(Frame(0x716, 1, {5})));
    CHECK(Tick(driver) && f.sent.size() == tx_count);
    CHECK(Tick(driver) && f.sent.size() == tx_count + 10 && driver.GetSnapshot().fresh);
}

void PassiveAdmissionFailsClosedOnAlarm() {
    {
        Fixture f;
        Driver driver(f.bus, {10}, &FakeNow, ReplayAdmission::PassiveHeartbeat);
        CHECK(driver.Open() && Tick(driver));
        CHECK(f.bus.Inject(Frame(0x716, 1, {5})));
        CHECK(f.bus.Inject(Frame(0x096, 8, {0x10, 0x23, 1})));
        CHECK(Tick(driver));
        CHECK(f.sent.empty() && driver.GetSnapshot().nmt_state == 5);
        CHECK(!Tick(driver));  // alarm drained after admission, immediately before intended upload
        const auto alarm = driver.GetSnapshot();
        CHECK(f.sent.empty() && alarm.health == Health::Fault && alarm.emcy_code == 0x2310);
        CHECK(alarm.last_good.sequence == 0 && !alarm.quarantined);
        CHECK(!Tick(driver) && f.sent.empty());
    }
    {
        Fixture f;
        Driver driver(f.bus, {10}, &FakeNow, ReplayAdmission::PassiveHeartbeat);
        CHECK(driver.Open() && Tick(driver));
        CHECK(f.bus.Inject(Frame(0x716, 2, {5, 0})));
        CHECK(!Tick(driver) && f.sent.empty());
        CHECK(driver.GetSnapshot().health == Health::Fault);
    }
    {
        Fixture f;
        Options opts{10};
        opts.observer_context = &f.bus;
        opts.observer = [](void* context, bool tx, const CanFrame& frame, std::uint64_t) noexcept {
            if (tx || frame.id != 0x716)
                return;
            auto& bus = *static_cast<ReplayCan*>(context);
            auto stats = bus.Stats();
            ++stats.rx_errors;
            bus.SetStats(stats);
        };
        Driver driver(f.bus, opts, &FakeNow, ReplayAdmission::PassiveHeartbeat);
        CHECK(driver.Open() && Tick(driver));
        CHECK(f.bus.Inject(Frame(0x716, 1, {5})));
        CHECK(!Tick(driver) && f.sent.empty());  // valid heartbeat plus failed link evidence
        CHECK(driver.GetSnapshot().health == Health::Fault &&
              driver.GetSnapshot().bus_stats.rx_errors == 1);
    }
}

void RefuseMotion() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    f.nmt = 0x7f;
    Prime(driver);
    CHECK(!driver.Arm(Permit()));
    const auto good = driver.GetSnapshot().last_good;
    f.nmt = 5;
    f.status[4] = 0x38;  // CiA402 fault despite Operational heartbeat
    CHECK(!Tick(driver));
    const auto failed = driver.GetSnapshot();
    CHECK(failed.health == Health::Fault && !failed.fresh);
    CHECK(failed.last_good.sequence == good.sequence &&
          failed.last_good.received_us == good.received_us &&
          failed.last_good.statusword == good.statusword);
    CHECK(!driver.Arm(Permit()));
    f.status[4] = 0x37;
    f.status[5] = 0x0a;
    CHECK(Tick(driver) && Tick(driver));  // communication valid, motion limits not clear
    CHECK(!driver.Arm(Permit()));
    f.status[5] = 0x02;
    CHECK(Tick(driver) && Tick(driver));
    CHECK(!driver.Arm(MotionPermit{}));
    auto permit = Permit();
    permit.stop_max_travel_raw = 200;
    CHECK(!driver.Arm(permit));
    CHECK(driver.Arm(Permit()));
    CHECK(!driver.MoveAbsolute(std::numeric_limits<std::int32_t>::min()));
    CHECK(!driver.MoveAbsolute(95));
    CHECK(!driver.MoveAbsolute(-2));
    CHECK(f.writes.empty());
    CHECK(driver.RequestStop());
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::Locked);
    CHECK(!driver.MoveAbsolute(10) && f.writes.empty());
}

void ProfileAndCumulativeTravel() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    f.status[4] = 0x50;
    Prime(driver);
    CHECK(driver.Arm(Permit()));
    CHECK(driver.MoveAbsolute(-40));
    for (unsigned i = 0; i < 25 && driver.GetSnapshot().motion != Motion::Reached; ++i)
        CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::Reached);
    CHECK(driver.GetSnapshot().last_good.position_raw == -40);
    const std::vector<Bytes> expected{
        {0x2b, 0x40, 0x60, 0, 6, 0, 0, 0},
        {0x2b, 0x40, 0x60, 0, 7, 0, 0, 0},
        {0x2b, 0x40, 0x60, 0, 0x0f, 0, 0, 0},
        {0x23, 0x81, 0x60, 0, 0xa0, 0x0f, 0, 0},
        {0x23, 0x83, 0x60, 0, 0xe0, 0x2e, 0, 0},
        {0x23, 0x84, 0x60, 0, 0xf8, 0x2a, 0, 0},
        {0x23, 0x7a, 0x60, 0, 0xd8, 0xff, 0xff, 0xff},
        {0x2b, 0x40, 0x60, 0, 0x0f, 0, 0, 0},
        {0x2b, 0x40, 0x60, 0, 0x3f, 0, 0, 0},
        {0x2b, 0x40, 0x60, 0, 0x0f, 0, 0, 0},
    };
    CHECK(f.writes.size() == expected.size());
    for (std::size_t i = 0; i < std::min(f.writes.size(), expected.size()); ++i)
        CHECK(WireData(f.writes[i]) == expected[i]);
    CHECK(!driver.MoveAbsolute(-2));  // 38 + 38 exceeds approved total 70
    CHECK(driver.RequestStop());
    CHECK(Tick(driver) && driver.GetSnapshot().motion == Motion::Stopping);
    CHECK(Tick(driver));
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::StoppedByFeedback);
    CHECK(f.Controlword(0x0002) == 1);
    CHECK(driver.Close() && driver.Close());
    CHECK(f.Controlword(0x0002) == 1);
}

void StopDuringMotion() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    f.hold_motion = true;
    Prime(driver);
    CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(30));
    for (unsigned i = 0; i < 25 && driver.GetSnapshot().motion != Motion::Moving; ++i)
        CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::Moving && f.Controlword(0x003f) == 1);
    f.position = {0x43, 0x64, 0x60, 0, 0x05, 0, 0, 0};  // inside the path -2 to 30
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().last_good.position_raw == 5 &&
          driver.GetSnapshot().last_good.speed_raw == 5);
    CHECK(driver.RequestStop());
    CHECK(Tick(driver));
    CHECK(WireData(f.writes.back()) == (Bytes{0x2b, 0x40, 0x60, 0, 2, 0, 0, 0}));
    CHECK(driver.GetSnapshot().motion == Motion::Stopping);
    CHECK(Tick(driver) && driver.GetSnapshot().motion == Motion::Stopping);
    CHECK(Tick(driver));
    const auto stopped = driver.GetSnapshot();
    CHECK(stopped.motion == Motion::StoppedByFeedback && stopped.fresh);
    CHECK(stopped.last_good.statusword == 0x0217 && stopped.last_good.position_raw == 5 &&
          stopped.last_good.speed_raw == 0);
    CHECK(!driver.MoveAbsolute(10));
    CHECK(driver.Close());
    CHECK(f.Controlword(0x0002) == 1 && f.Controlword(0x003f) == 1);
}

void StopPreemptsMotion() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    Prime(driver);
    CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(30));
    f.request_stop_on_write = &driver;
    f.stop_on_index = 0x6081;
    for (unsigned i = 0; i < 10 && driver.GetSnapshot().motion != Motion::Stopping; ++i)
        CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::Stopping);
    CHECK(f.stop_requested_during_send == ErrorCode::Ok);
    CHECK(f.writes.size() == 2 && f.Controlword(0x003f) == 0 && f.Controlword(0x0002) == 1);
    CHECK(Tick(driver) && Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::StoppedByFeedback);
    CHECK(driver.Close());
}

void StopGateClosesBeforeTeardown() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    CHECK(!driver.RequestStop());
    Prime(driver);
    CHECK(driver.RequestStop());  // accepted before Close, no write was ever armed
    CHECK(driver.Close());
    CHECK(!driver.RequestStop() && f.writes.empty());
    Prime(driver);
    CHECK(driver.GetSnapshot().motion == Motion::Idle);
    CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(30));
    CHECK(Tick(driver) && Tick(driver));
    f.request_stop_on_write = &driver;
    f.stop_on_index = 0x6040;
    CHECK(!driver.Close());  // one stop/feedback pass cannot certify stationarity
    CHECK(f.Controlword(0x0002) == 1);
    CHECK(f.stop_requested_during_send == ErrorCode::ECommandRejected);
    CHECK(!driver.RequestStop() && !driver.Close());
    CHECK(f.Controlword(0x0002) == 1);
}

void StopCannotBeVerified() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    Prime(driver);
    CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(30));
    f.lose_trigger_ack = true;
    for (unsigned i = 0; i < 25; ++i) {
        if (!Tick(driver))
            break;
    }
    CHECK(driver.GetSnapshot().quarantined && driver.GetSnapshot().motion == Motion::StopUnknown);
    CHECK(f.Controlword(0x003f) == 1 && f.Controlword(0x0002) == 0);
    CHECK(!driver.Close() && !driver.Close() && !driver.Open());
    CHECK(f.Controlword(0x003f) == 1 && !driver.MoveAbsolute(20));
}

void UnansweredQuickStopAndExpiredSupervision() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    Prime(driver);
    CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(30));
    CHECK(Tick(driver) && Tick(driver));
    CHECK(!f.writes.empty());
    f.lose_stop_ack = true;
    CHECK(!Tick(driver, 101000));
    CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
    CHECK(!driver.Close() && !driver.Close() && !driver.Open());
    CHECK(f.Controlword(0x003f) == 0 && f.Controlword(0x0002) == 1);
}

void ProfileReadbackMismatch() {
    Fixture f;
    Driver driver(f.bus, {}, &FakeNow);
    Prime(driver);
    f.wrong_profile = true;
    CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(20));
    for (unsigned i = 0; i < 15; ++i)
        if (!Tick(driver))
            break;
    CHECK(driver.GetSnapshot().motion == Motion::Stopping);
    CHECK(f.Controlword(0x003f) == 0 && f.Controlword(0x0002) == 1);
    CHECK(!driver.Close());  // a single post-stop sample cannot confirm stopping
    CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
    CHECK(!driver.Open() && f.Controlword(0x0002) == 1);
}

void NoDuplicateEnableOrTrigger() {
    {
        Fixture f;
        Driver driver(f.bus, {}, &FakeNow);
        f.status[4] = 0x50;
        f.ignore_power = true;
        Prime(driver);
        auto permit = Permit();
        permit.motion_timeout_ms = 75;
        CHECK(driver.Arm(permit) && driver.MoveAbsolute(30));
        CHECK(Tick(driver) && Tick(driver));
        CHECK(!Tick(driver));
        CHECK(f.Controlword(0x06) == 1 && f.Controlword(0x07) == 0 && f.Controlword(0x003f) == 0);
        // Transition 11 is not documented from this still-disabled state.
        CHECK(f.Controlword(0x0002) == 0 && driver.GetSnapshot().motion == Motion::StopUnknown);
    }
    {
        Fixture f;
        Driver driver(f.bus, {}, &FakeNow);
        f.ignore_ack = true;
        Prime(driver);
        auto permit = Permit();
        permit.motion_timeout_ms = 500;
        CHECK(driver.Arm(permit) && driver.MoveAbsolute(30));
        for (unsigned i = 0; i < 22; ++i)
            if (!Tick(driver))
                break;
        CHECK(f.Controlword(0x003f) == 1);
        CHECK(f.Controlword(0x000f) == 1);  // no clear after absent bit 12 acknowledgement
        CHECK(driver.GetSnapshot().motion == Motion::Stopping ||
              driver.GetSnapshot().motion == Motion::StopUnknown);
    }
}

void QuickStopRequiresDocumentedFeedback() {
    // Independent fixed status variants: Enabled, Disabled, and a coarse
    // Quick Stop decode that lacks the low-ten-bit p27 state pattern.
    for (auto reported : {std::uint16_t{0x0237}, std::uint16_t{0x0250}, std::uint16_t{0x0007}}) {
        Fixture f;
        Driver driver(f.bus, {}, &FakeNow);
        f.stop_status = reported;
        f.hold_motion = true;
        Prime(driver);
        auto permit = Permit();
        permit.stop_timeout_ms = 100;
        CHECK(driver.Arm(permit) && driver.MoveAbsolute(30));
        for (unsigned i = 0; i < 25 && driver.GetSnapshot().motion != Motion::Moving; ++i)
            CHECK(Tick(driver));
        CHECK(driver.RequestStop() && Tick(driver));
        CHECK(driver.GetSnapshot().motion == Motion::Stopping);
        if (reported == 0x0237) {
            // ACK and repeated zero speed cannot confirm Quick Stop while it
            // still reports Operation Enabled. Wait boundedly, without replay.
            for (int i = 0; i < 3; ++i) {
                CHECK(Tick(driver));
                CHECK(driver.GetSnapshot().last_good.speed_raw == 0 &&
                      driver.GetSnapshot().motion == Motion::Stopping);
            }
        }
        CHECK(!Tick(driver));
        CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
        CHECK(f.Controlword(0x0002) == 1 && f.Controlword(0x003f) == 1);
        CHECK(!driver.Close() && !driver.Close() && !driver.Open());
        CHECK(f.Controlword(0x0002) == 1);
    }
}

void FieldTransientQuickStop() {
    Fixture f;
    f.hold_motion = true;
    f.position = {0x43, 0x64, 0x60, 0, 0xa7, 0x1b, 0xf1, 0xff}; // -975961
    Driver driver(f.bus, {}, &FakeNow);
    Prime(driver);
    auto permit = Permit();
    permit.lower_position_raw = -976100;
    permit.upper_position_raw = -975900;
    CHECK(driver.Arm(permit) && driver.MoveAbsolute(-975940));
    for (unsigned i = 0; i < 25 && driver.GetSnapshot().motion != Motion::Moving; ++i)
        CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::Moving);
    CHECK(driver.RequestStop() && Tick(driver));
    CHECK(f.Controlword(0x0002) == 1);
    f.speed = {0x43, 0x6c, 0x60, 0, 0x9e, 0xff, 0xff, 0xff}; // -98
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::Stopping);
    CHECK(driver.GetSnapshot().last_good.statusword == 0x0217 &&
          driver.GetSnapshot().last_good.position_raw == -975961 &&
          driver.GetSnapshot().last_good.speed_raw == -98);
    f.status[4] = 0x37;
    f.speed[4] = 0xd7; // -41
    CHECK(!Tick(driver));
    CHECK(driver.GetSnapshot().last_good.statusword == 0x0237 &&
          driver.GetSnapshot().last_good.position_raw == -975961 &&
          driver.GetSnapshot().last_good.speed_raw == -41);
    for (unsigned i = 0; i < 20 && driver.GetSnapshot().motion != Motion::StopUnknown; ++i)
        Tick(driver);
    CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
    const auto writes = f.writes.size();
    f.speed = {0x43, 0x6c, 0x60, 0, 0, 0, 0, 0};
    CHECK(!driver.MoveAbsolute(-975950));
    Tick(driver);
    CHECK(!driver.MoveAbsolute(-975950));
    CHECK(f.writes.size() == writes && f.Controlword(0x0002) == 1 &&
          f.Controlword(0x003f) == 1);
}

void QuickStopRequiresHealthyLink() {
    for (const auto ack_received : {false, true}) {
        Fixture f;
        Driver driver(f.bus, {}, &FakeNow);
        f.hold_motion = true;
        Prime(driver);
        CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(30));
        for (unsigned i = 0; i < 25 && driver.GetSnapshot().motion != Motion::Moving; ++i)
            CHECK(Tick(driver));
        CHECK(driver.RequestStop());
        if (ack_received) {
            CHECK(Tick(driver));
            CHECK(driver.GetSnapshot().motion == Motion::Stopping);
        }
        auto bad = f.bus.Stats();
        ++bad.rx_errors;
        f.bus.SetStats(bad);
        CHECK(!Tick(driver));
        CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
        CHECK(!driver.Close() && !driver.Open());
        CHECK(f.Controlword(0x0002) == (ack_received ? 1u : 0u));
    }
}

void FaultAndOutOfBounds() {
    for (const auto drop_feedback : {true, false}) {
        Fixture f;
        Driver driver(f.bus, {}, &FakeNow);
        f.hold_motion = true;
        Prime(driver);
        CHECK(driver.Arm(Permit()) && driver.MoveAbsolute(30));
        for (unsigned i = 0; i < 25 && driver.GetSnapshot().motion != Motion::Moving; ++i)
            CHECK(Tick(driver));
        if (drop_feedback) {
            f.drop_index = 0x6064;
            CHECK(!Tick(driver));
            CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
            CHECK(driver.GetSnapshot().quarantined && f.Controlword(0x0002) == 0);
        } else {
            // Opposite direction, inside the physical envelope but outside the approved path.
            f.position = {0x43, 0x64, 0x60, 0, 0xfb, 0xff, 0xff, 0xff};
            CHECK(!Tick(driver));
            CHECK(driver.GetSnapshot().motion == Motion::Stopping);
            CHECK(f.Controlword(0x0002) == 1);
            // Quick Stop ACK alone is never sufficient. Feedback shows excessive stop travel.
            f.position = {0x43, 0x64, 0x60, 0, 0x14, 0, 0, 0};
            CHECK(!Tick(driver));
            CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
        }
        CHECK(f.Controlword(0x003f) == 1 && !driver.MoveAbsolute(10));
        CHECK(!driver.Close() && !driver.Close() && !driver.Open());
    }
}

SocketCanLinkInfo GoodFieldLink() {
    SocketCanLinkInfo link{};
    link.is_can = link.up = link.has_bitrate = link.has_state = link.has_stats = true;
    link.has_interface_stats = link.has_berr_counter = true;
    link.bitrate = 1000000;
    link.state = CAN_STATE_ERROR_ACTIVE;
    return link;
}

FieldPermit FieldTicket() {
    FieldPermit p;
    p.ticket_id = 17;
    p.g5_passed = p.onsite_unloaded = p.isolated_bus_verified = true;
    p.independent_emergency_stop_verified = p.holding_protection_verified = true;
    p.approved_start_raw = -2;
    p.targets_raw = {20, -2, 15, 0, 0};
    p.target_count = 3;
    p.positive_limit_mask = 1;
    p.negative_limit_mask = 2;
    p.protection_mask = 4;
    p.unsafe_high_mask = 5;  // bit 1 is the deliberately active-low input
    return p;
}

void PrimeField(Driver& driver, Fixture& f, bool initially_disabled = true) {
    if (initially_disabled)
        f.status[4] = 0x50;
    f.bus.SetFieldLinkInfo(GoodFieldLink());
    CHECK(driver.Open());
    CHECK(Tick(driver) && f.sent.empty());  // live-style passive admission
    CHECK(f.bus.Inject(Frame(0x716, 1, {5})));
    CHECK(Tick(driver) && f.sent.empty());
    CHECK(Tick(driver) && Tick(driver));
    const auto fb = driver.GetSnapshot().last_good;
    CHECK(driver.GetSnapshot().fresh && fb.field_safety_objects_read && fb.sequence == 2);
    CHECK(fb.digital_inputs_raw == 2);
    CHECK(fb.field_fault_code_read && fb.field_fault_code == 0);
    CHECK(std::count_if(f.sent.begin(), f.sent.end(), [](const auto& frame) {
              return WireData(frame) == Bytes{0x40, 0x3f, 0x60, 0, 0, 0, 0, 0};
          }) == 2);
    CHECK(std::count_if(f.sent.begin(), f.sent.end(), [](const auto& frame) {
              return WireData(frame) == Bytes{0x40, 0xfd, 0x60, 0, 0, 0, 0, 0};
          }) == 2);
}

void FieldPermitAndReadbackRejections() {
    if (!Driver::FieldMotionBuilt()) {
        Driver field(FieldSessionTag{}, Target{"can1", 0x16, 1000000}, {40});
        CHECK(field.Open().code() == ErrorCode::ECommandRejected);
    }
    {
        Fixture f;
        Driver too_long(FieldSessionTag{}, f.bus, {51}, &FakeNow);
        CHECK(too_long.Open().code() == ErrorCode::EInvalidConfig && !f.bus.IsOpen());
        Driver no_baseline(FieldSessionTag{}, f.bus, {40}, &FakeNow);
        auto link = GoodFieldLink();
        for (int missing = 0; missing < 3; ++missing) {
            auto bad = link;
            if (missing == 0)
                bad.has_berr_counter = false;
            if (missing == 1)
                bad.has_interface_stats = false;
            if (missing == 2)
                bad.has_stats = false;
            f.bus.SetFieldLinkInfo(bad);
            CHECK(!no_baseline.Open() && f.sent.empty());
        }
    }
    Fixture f;
    Driver driver(FieldSessionTag{}, f.bus, {40}, &FakeNow);
    f.abort_index = 0x6085;  // Peer would report object absent if asked.
    PrimeField(driver, f);
    CHECK(!driver.Arm(Permit()));
    f.status[4] = 0x37;
    CHECK(Tick(driver) && Tick(driver));
    CHECK(!driver.ArmField(Permit(), FieldTicket()));  // fresh but already enabled
    f.status[4] = 0x50;
    CHECK(Tick(driver));
    CHECK(!driver.ArmField(Permit(), FieldTicket()));  // need another independent sample
    CHECK(Tick(driver));
    for (unsigned fault = 0; fault < 15; ++fault) {
        auto ticket = FieldTicket();
        switch (fault) {
        case 0:
            ticket.ticket_id = 0;
            break;
        case 1:
            ticket.g5_passed = false;
            break;
        case 2:
            ticket.onsite_unloaded = false;
            break;
        case 3:
            ticket.isolated_bus_verified = false;
            break;
        case 4:
            ticket.independent_emergency_stop_verified = false;
            break;
        case 5:
            ticket.holding_protection_verified = false;
            break;
        case 6:
            ticket.positive_limit_mask = 0;
            break;
        case 7:
            ticket.protection_mask = 2;
            break;  // overlapping meaning
        case 8:
            ticket.unsafe_high_mask.reset();
            break;
        case 9:
            ticket.unsafe_high_mask = 0x80;
            break;
        case 10:
            ticket.target_count = 0;
            break;
        case 11:
            ticket.target_count = 6;
            break;
        case 12:
            ticket.targets_raw[2] = 90;
            break;
        case 13:
            ticket.approved_start_raw.reset();
            break;
        case 14:
            ticket.approved_start_raw = 0;  // zero valid as data, wrong for this actual start
            break;
        }
        const auto reads = f.sent.size();
        CHECK(!driver.ArmField(Permit(), ticket));
        CHECK(f.sent.size() == reads && f.writes.empty());
    }
    f.digital_inputs[4] = 0;  // active-low negative limit asserted
    CHECK(Tick(driver));
    CHECK(!driver.ArmField(Permit(), FieldTicket()) && f.writes.empty());
    f.digital_inputs[4] = 2;
    CHECK(Tick(driver));
    CHECK(driver.ArmField(Permit(), FieldTicket()) && f.writes.empty());
    CHECK(driver.MoveAbsolute(20) && f.writes.empty());
    f.status[4] = 0x37;  // first actual SDO pass sees external enable
    CHECK(!Tick(driver) && f.writes.empty());
    CHECK(driver.GetSnapshot().motion == Motion::Locked);
    CHECK(!driver.MoveAbsolute(20) && !driver.ArmField(Permit(), FieldTicket()));
}

void FieldOrderedTargetsAndStop() {
    Fixture f;  // The peer would return 6085 = 0 if asked.
    Driver driver(FieldSessionTag{}, f.bus, {40}, &FakeNow);
    PrimeField(driver, f);
    CHECK(driver.ArmField(Permit(), FieldTicket()));
    CHECK(!driver.MoveAbsolute(-2) && f.writes.empty());
    for (auto target : {20, -2}) {
        const auto prior_moves = f.Controlword(0x003f);
        const auto tx_count = f.sent.size();
        CHECK(driver.MoveAbsolute(target) && f.sent.size() == tx_count);
        CHECK(!driver.MoveAbsolute(target));
        for (int pass = 0; pass < 25 && driver.GetSnapshot().motion != Motion::Reached; ++pass)
            CHECK(Tick(driver));
        CHECK(driver.GetSnapshot().motion == Motion::Reached &&
              driver.GetSnapshot().last_good.position_raw == target);
        CHECK(f.Controlword(0x003f) == prior_moves + 1);
        CHECK(Tick(driver) && f.Controlword(0x003f) == prior_moves + 1);  // no auto next step
    }
    CHECK(!driver.MoveAbsolute(20));
    f.hold_motion = true;
    CHECK(driver.MoveAbsolute(15));
    for (int pass = 0; pass < 25 && driver.GetSnapshot().motion != Motion::Moving; ++pass)
        CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::Moving);
    f.position[4] = 4;
    f.position[5] = f.position[6] = f.position[7] = 0;
    CHECK(Tick(driver));
    CHECK(driver.GetSnapshot().last_good.position_raw == 4);
    CHECK(driver.RequestStop() && Tick(driver) && Tick(driver) && Tick(driver));
    CHECK(driver.GetSnapshot().motion == Motion::StoppedByFeedback);
    CHECK(driver.GetSnapshot().last_good.position_raw == 4 && f.Controlword(0x0002) == 1);
    CHECK(!driver.MoveAbsolute(15) && !driver.ArmField(Permit(), FieldTicket()));
    CHECK(driver.Close() && driver.Close() && f.Controlword(0x0002) == 1);
}

void FieldSupervisionFailsClosed() {
    for (unsigned fault = 0; fault < 7; ++fault) {
        Fixture f;
        Driver driver(FieldSessionTag{}, f.bus, {40}, &FakeNow);
        PrimeField(driver, f);
        f.hold_motion = true;
        CHECK(driver.ArmField(Permit(), FieldTicket()) && driver.MoveAbsolute(20));
        for (int pass = 0; pass < 25 && driver.GetSnapshot().motion != Motion::Moving; ++pass)
            CHECK(Tick(driver));
        CHECK(driver.GetSnapshot().motion == Motion::Moving && f.Controlword(0x003f) == 1);
        if (fault == 0)
            f.digital_inputs[4] = 3;  // high-active positive limit
        if (fault == 1)
            f.digital_inputs[4] = 0;  // low-active negative limit
        if (fault == 2)
            f.digital_inputs[4] = 6;  // high-active protection
        if (fault == 4) {
            auto link = GoodFieldLink();
            ++link.rx_dropped;
            f.bus.SetFieldLinkInfo(link);
        }
        if (fault == 5)
            f.digital_inputs[0] = 0x4b;  // wrong expedited size for the OD
        if (fault == 6) {
            auto link = GoodFieldLink();
            link.has_berr_counter = false;
            f.bus.SetFieldLinkInfo(link);
        }
        // A STOP request cannot use a stale protection/status snapshot.
        if (fault == 3) {
            CHECK(driver.RequestStop());
            CHECK(!Tick(driver, 300000));
        } else {
            CHECK(!Tick(driver));
        }
        if (fault < 3) {
            CHECK(f.Controlword(0x0002) == 1 && driver.GetSnapshot().motion == Motion::Stopping);
            CHECK(!Tick(driver));
        } else {
            CHECK(f.Controlword(0x0002) == 0);
        }
        CHECK(driver.GetSnapshot().motion == Motion::StopUnknown);
        CHECK(!driver.MoveAbsolute(-2) && !driver.Close() && !driver.Open());
        CHECK(f.Controlword(0x003f) == 1);
    }
}

void FieldTotalWireBudget() {
    Fixture f;
    bool delay = false;
    Options options{18};
    options.observer_context = &delay;
    options.observer = [](void* context, bool tx, const CanFrame& frame, std::uint64_t) noexcept {
        // No individual response is intentionally delayed by a full SDO
        // timeout. The eleven individually fast responses cannot all fit
        // in the approved whole-round budget.
        if (!tx && frame.id == 0x596 && *static_cast<bool*>(context))
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
    };
    Driver driver(FieldSessionTag{}, f.bus, options, &FakeNow);
    PrimeField(driver, f);
    CHECK(driver.ArmField(Permit(), FieldTicket()) && driver.MoveAbsolute(20));
    const auto sent_before = f.sent.size();
    delay = true;
    const auto result = Tick(driver);
    CHECK(!result && f.sent.size() < sent_before + 11 && f.writes.empty());
    CHECK(driver.GetSnapshot().motion == Motion::Locked);
    CHECK(!driver.MoveAbsolute(20));
}

void FieldRevalidatesApprovedStartBeforeWriting() {
    for (const auto drift_seen_before_move : {false, true}) {
        Fixture f;
        Driver driver(FieldSessionTag{}, f.bus, {40}, &FakeNow);
        f.position[4] = 0xff;  // actual -1, within tolerance 1 of approved J1 -2
        PrimeField(driver, f);
        CHECK(driver.ArmField(Permit(), FieldTicket()));
        if (!drift_seen_before_move)
            CHECK(driver.MoveAbsolute(20));
        f.position = {0x43, 0x64, 0x60, 0, 0, 0, 0, 0};  // 1 from arm, 2 from J1
        if (drift_seen_before_move) {
            CHECK(Tick(driver) && driver.GetSnapshot().last_good.position_raw == 0);
            CHECK(!driver.MoveAbsolute(20));
        } else {
            CHECK(!Tick(driver) && driver.GetSnapshot().motion == Motion::Locked);
        }
        CHECK(f.writes.empty());
    }
}

void FieldFaultBeforeArmAndFirstWrite() {
    for (unsigned failure = 0; failure < 4; ++failure) {
        for (const bool before_first_write : {false, true}) {
            Fixture f;
            Driver driver(FieldSessionTag{}, f.bus, {20}, &FakeNow);
            PrimeField(driver, f);
            if (before_first_write)
                CHECK(driver.ArmField(Permit(), FieldTicket()) && driver.MoveAbsolute(20));
            if (failure == 0) {
                f.fault_code[4] = 0x34;
                f.fault_code[5] = 0x12;
            } else if (failure == 1) {
                f.abort_index = 0x603f;
            } else if (failure == 2) {
                f.fault_code[0] = 0x43;  // expedited U32 is not a U16 readback
            } else {
                f.drop_index = 0x603f;
            }
            CHECK(!Tick(driver));
            const auto failed = driver.GetSnapshot();
            CHECK(!failed.fresh && !failed.quarantined && failed.last_good.sequence == 2 &&
                  failed.motion == Motion::Locked);
            CHECK(failed.field_fault_code_observed == (failure == 0));
            CHECK(failed.field_fault_code == (failure == 0 ? 0x1234 : 0));
            CHECK(failed.field_fault_sdo_abort == (failure == 1 ? 0x06020000 : 0));
            CHECK(failed.field_fault_error == (failure == 1 ? ErrorCode::ECommandRejected
                                               : failure == 3 ? ErrorCode::ECommandTimeout
                                                              : ErrorCode::EDeviceError));
            CHECK(!driver.ArmField(Permit(), FieldTicket()) && !driver.MoveAbsolute(20));
            CHECK(!Tick(driver) && f.writes.empty());
            CHECK(driver.Close() && !driver.Open());
        }
    }
}

void FieldFaultLeavesIndependentStopLane() {
    for (unsigned failure = 0; failure < 6; ++failure) {
        Fixture f;
        Driver driver(FieldSessionTag{}, f.bus, {20}, &FakeNow);
        PrimeField(driver, f);
        f.hold_motion = true;
        CHECK(driver.ArmField(Permit(), FieldTicket()) && driver.MoveAbsolute(20));
        for (int pass = 0; pass < 25 && driver.GetSnapshot().motion != Motion::Moving; ++pass)
            CHECK(Tick(driver));
        CHECK(driver.GetSnapshot().motion == Motion::Moving);
        if (failure == 0) {
            f.fault_code[4] = 1;
        } else if (failure == 1) {
            f.abort_index = 0x603f;
        } else if (failure == 2) {
            f.fault_code[0] = 0x43;
        } else {
            f.drop_index = 0x603f;
            f.late_echo_on_stop = failure == 5 ? 0x6041 : 0x603f;
            f.lose_stop_ack = failure == 4;
        }
        CHECK(!Tick(driver));
        const auto stopped_attempt = driver.GetSnapshot();
        CHECK(f.Controlword(0x0002) == 1);
        if (failure >= 4) {
            CHECK(stopped_attempt.quarantined && stopped_attempt.motion == Motion::StopUnknown);
            CHECK(!Tick(driver) && !driver.Close());
            continue;
        }
        CHECK(!stopped_attempt.quarantined && stopped_attempt.motion == Motion::Stopping);
        const auto count_before_proof = f.sent.size();
        CHECK(Tick(driver) && Tick(driver));
        const auto proof = driver.GetSnapshot();
        CHECK(proof.motion == Motion::StoppedByFeedback && f.Controlword(0x0002) == 1);
        CHECK(proof.field_fault_error == stopped_attempt.field_fault_error &&
              proof.field_fault_code == stopped_attempt.field_fault_code &&
              !proof.last_good.field_fault_code_read);
        CHECK(std::none_of(f.sent.begin() + count_before_proof, f.sent.end(),
                           [](const auto& frame) { return Index(frame) == 0x603f; }));
        CHECK(!driver.MoveAbsolute(20) && driver.Close() && !driver.Open());
    }
}

}  // namespace

int main() {
    ReadOnlyAndExpiry();
    BadTraffic();
    TimeoutAndEcho();
    MissingHeartbeatAndDriveConfiguration();
    AbortAndEmcy();
    HeartbeatAndLink();
    PassiveAdmissionBeforeAnyUpload();
    PassiveAdmissionFailsClosedOnAlarm();
    RefuseMotion();
    ProfileAndCumulativeTravel();
    StopDuringMotion();
    StopPreemptsMotion();
    StopGateClosesBeforeTeardown();
    StopCannotBeVerified();
    UnansweredQuickStopAndExpiredSupervision();
    ProfileReadbackMismatch();
    NoDuplicateEnableOrTrigger();
    QuickStopRequiresDocumentedFeedback();
    FieldTransientQuickStop();
    QuickStopRequiresHealthyLink();
    FaultAndOutOfBounds();
    FieldPermitAndReadbackRejections();
    FieldOrderedTargetsAndStop();
    FieldSupervisionFailsClosed();
    FieldTotalWireBudget();
    FieldRevalidatesApprovedStartBeforeWriting();
    FieldFaultBeforeArmAndFirstWrite();
    FieldFaultLeavesIndependentStopLane();
    std::printf("IM57EC20: %u checks, %u failures (27 fixture scenarios)\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
