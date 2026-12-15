#include "wtgahrs02a_driver.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <future>
#include <poll.h>
#include <stdexcept>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "km3/hal/serial_rs485_device.hpp"
#include "test_harness.hpp"

namespace {
using namespace km3;
using namespace km3::drivers::wtgahrs02a;
using driver::DriverSnapshot;
using driver::Validity;
using Bytes = std::vector<std::uint8_t>;
using namespace std::chrono_literals;

// Fixed wire oracles, never produced by the codec under test. Positive frames are from
// the 2026-11-20 capture; synthetic negatives/edges have independently calculated CRC.
const Bytes kAnglesTx{0x65, 3, 0, 0x3D, 0, 3, 0x9C, 0x23};
const Bytes kVersionTx{0x65, 3, 0, 0x2E, 0, 2, 0xAC, 0x26};
const Bytes kAnglesRx{0x65, 3, 6, 0, 0x4A, 0xFF, 0x0E, 0, 0x1B, 0x33, 0xA5};
const Bytes kVersionRx{0x65, 3, 4, 0x41, 0x03, 0x89, 0xEE, 0xDC, 0x15};
const Bytes kLimitsRx{0x65, 3, 6, 0x80, 0, 0x7F, 0xFF, 0xFF, 0xFF, 0x8C, 0x23};
const Bytes kExceptionRx{0x65, 0x83, 2, 0x81, 0x2E};
const Bytes kWrongStationRx{0x50, 3, 6, 0, 0x4A, 0xFF, 0x0E, 0, 0x1B, 0x58, 0xF4};
const Bytes kWrongFunctionRx{0x65, 4, 6, 0, 0x4A, 0xFF, 0x0E, 0, 0x1B, 0x72, 0x43};
const Bytes kWrongCountRx{0x65, 3, 4, 0, 0x4A, 0xFF, 0x0E, 0, 0x1B, 0x10, 0x65};
const Bytes kWrongCrcRx{0x65, 3, 6, 0, 0x4A, 0xFF, 0x0E, 0, 0x1B, 0x33, 0xA4};

std::uint64_t now_us = 1000;
std::uint64_t FakeClock() {
    return now_us;
}

Config Target() {
    return {{17, {{42}}, 1000}, 0x65};
}

SerialConfig Line(int timeout_ms = 150) {
    SerialConfig config;
    config.baudrate = 9600;
    config.data_bits = 8;
    config.stop_bits = 1;
    config.parity = 'N';
    config.read_timeout_ms = timeout_ms;
    config.direction_delay_us = 0;
    return config;
}

// Fixture owns only a fresh PTY master. Replies are written by a helper thread;
// assertions and all Driver/SerialRs485Device calls run on the fixture owner.
class Peer {
public:
    Peer() {
        master_ = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        char name[128]{};
        if (master_ < 0 || grantpt(master_) != 0 || unlockpt(master_) != 0 ||
            ptsname_r(master_, name, sizeof(name)) != 0) {
            Disconnect();
            throw std::runtime_error("PTY allocation failed");
        }
        path = name;
    }
    ~Peer() { Disconnect(); }
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;

    Bytes ReceiveRequest() const {
        Bytes bytes;
        const auto deadline = MonotonicUs() + 500000;
        while (bytes.size() < 8 && MonotonicUs() < deadline) {
            pollfd p{master_, POLLIN, 0};
            if (poll(&p, 1, 5) <= 0)
                continue;
            std::uint8_t buf[8];
            const auto n = read(master_, buf, sizeof(buf));
            if (n > 0)
                bytes.insert(bytes.end(), buf, buf + n);
        }
        return bytes;
    }

    std::future<bool> Reply(Bytes expected, Bytes frame, std::size_t split = 0) const {
        return std::async(std::launch::async, [this, expected, frame, split] {
            if (ReceiveRequest() != expected)
                return false;
            if (split) {
                if (!Send(Bytes(frame.begin(), frame.begin() + split)))
                    return false;
                std::this_thread::sleep_for(4ms);
                return Send(Bytes(frame.begin() + split, frame.end()));
            }
            return Send(frame);
        });
    }

    bool Send(const Bytes& frame) const {
        return frame.empty() ||
               write(master_, frame.data(), frame.size()) == static_cast<ssize_t>(frame.size());
    }

    bool HasTx() const {
        pollfd p{master_, POLLIN, 0};
        return poll(&p, 1, 5) > 0 && (p.revents & POLLIN) != 0;
    }

    bool Is9600EightNOne() const {
        termios attributes{};
        return tcgetattr(master_, &attributes) == 0 && cfgetispeed(&attributes) == B9600 &&
               cfgetospeed(&attributes) == B9600 &&
               (attributes.c_cflag & (CSIZE | PARENB | CSTOPB)) == CS8;
    }

    void Disconnect() {
        if (master_ >= 0)
            close(master_);
        master_ = -1;
    }

    std::string path;

private:
    int master_ = -1;
};

SerialRs485Device Port(const Peer& peer, SerialConfig config = Line()) {
    return SerialRs485Device("offline-imu", peer.path, Rs485Backend::UsbSerial, config,
                             SerialDirectionMode::PseudoTerminal);
}

bool Near(float value, double expected) {
    return std::isfinite(value) && std::fabs(static_cast<double>(value) - expected) < 2e-7;
}

}  // namespace

KM3_TEST(pty_literal_requests_split_attitude_version_and_boundaries) {
    Peer peer;
    auto serial = Port(peer);
    KM3_REQUIRE(serial.Open().ok());
    KM3_CHECK(peer.Is9600EightNOne());
    Driver imu(serial, Target());
    KM3_CHECK(imu.IsConfigured());
    DriverSnapshot out{};
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Missing);
    KM3_CHECK_EQ(out.sample_seq, 0U);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().validity, Validity::Missing);

    const auto before = MonotonicUs();
    auto angles = peer.Reply(kAnglesTx, kAnglesRx, 2);
    KM3_REQUIRE(imu.SampleAttitude().ok());
    KM3_CHECK(angles.get());
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Valid);
    KM3_CHECK_EQ(out.error, ErrorCode::Ok);
    KM3_CHECK_EQ(out.sample_seq, 1U);
    KM3_CHECK_EQ(out.measured_fields, driver::FieldMask(driver::ValueField::Attitude));
    KM3_CHECK(driver::ValidateSnapshot(out).ok());
    KM3_CHECK_EQ(out.timestamp_source, driver::TimestampSource::HostReceive);
    KM3_CHECK_EQ(out.sample_mono_us, out.received_mono_us);
    KM3_CHECK(out.received_mono_us >= before && out.received_mono_us <= MonotonicUs());
    const auto received = out.received_mono_us;
    KM3_CHECK(imu.AttitudeRoundTripUs() > 0 && imu.AttitudeRoundTripUs() < 200000);
    KM3_CHECK_EQ(imu.AttitudeRaw(), (std::array<std::int16_t, 3>{74, -242, 27}));
    KM3_CHECK(Near(out.measured.attitude_rad[0], 0.007094661143971091));
    KM3_CHECK(Near(out.measured.attitude_rad[1], -0.023201459416770324));
    KM3_CHECK(Near(out.measured.attitude_rad[2], 0.0025885925795570194));

    auto version_reply = peer.Reply(kVersionTx, kVersionRx);
    KM3_REQUIRE(imu.ReadVersion().ok());
    KM3_CHECK(version_reply.get());
    const auto version = imu.GetVersionSnapshot();
    KM3_CHECK_EQ(version.words, (std::array<std::uint16_t, 2>{0x4103, 0x89EE}));
    KM3_CHECK_EQ(version.sample_seq, 1U);
    KM3_CHECK_EQ(version.validity, Validity::Valid);
    KM3_CHECK_EQ(version.error, ErrorCode::Ok);
    KM3_CHECK(version.received_mono_us >= received);
    KM3_CHECK(version.round_trip_us > 0 && version.round_trip_us < 200000);
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.sample_seq, 1U);
    KM3_CHECK_EQ(out.received_mono_us, received);

    auto limits = peer.Reply(kAnglesTx, kLimitsRx);
    KM3_REQUIRE(imu.SampleAttitude().ok());
    KM3_CHECK(limits.get());
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.sample_seq, 2U);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().sample_seq, 1U);
    KM3_CHECK_EQ(imu.AttitudeRaw(), (std::array<std::int16_t, 3>{-32768, 32767, -1}));
    KM3_CHECK(Near(out.measured.attitude_rad[0], -3.141592653589793));
    KM3_CHECK(Near(out.measured.attitude_rad[1], 3.1414967797905504));
    KM3_CHECK(Near(out.measured.attitude_rad[2], -0.00009587379924285257));
    KM3_CHECK_EQ(serial.Stats().tx_transactions, 3U);
    KM3_CHECK(!peer.HasTx());
}

KM3_TEST(exception_keeps_last_good_and_other_channel_independent) {
    Peer peer;
    auto serial = Port(peer);
    KM3_REQUIRE(serial.Open().ok());
    now_us = 5000;
    Driver imu(serial, Target(), FakeClock);
    auto sample = peer.Reply(kAnglesTx, kAnglesRx);
    KM3_REQUIRE(imu.SampleAttitude().ok());
    KM3_CHECK(sample.get());
    auto version_reply = peer.Reply(kVersionTx, kVersionRx);
    KM3_REQUIRE(imu.ReadVersion().ok());
    KM3_CHECK(version_reply.get());
    now_us = 6000;

    auto exception = peer.Reply(kVersionTx, kExceptionRx, 2);
    KM3_CHECK_EQ(imu.ReadVersion().code(), ErrorCode::ECommandRejected);
    KM3_CHECK(exception.get());
    KM3_CHECK(!imu.IsPoisoned());
    KM3_CHECK(!serial.IsPoisoned());
    KM3_CHECK_EQ(imu.PoisonCause(), ErrorCode::Ok);
    const auto version = imu.GetVersionSnapshot();
    KM3_CHECK_EQ(version.words, (std::array<std::uint16_t, 2>{0x4103, 0x89EE}));
    KM3_CHECK_EQ(version.sample_seq, 1U);
    KM3_CHECK_EQ(version.received_mono_us, 5000U);
    KM3_CHECK_EQ(version.validity, Validity::Fault);
    KM3_CHECK_EQ(version.error, ErrorCode::ECommandRejected);
    DriverSnapshot out{};
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Valid);
    KM3_CHECK_EQ(out.received_mono_us, 5000U);
    KM3_CHECK_EQ(out.sample_seq, 1U);

    auto version_recovery = peer.Reply(kVersionTx, kVersionRx);
    KM3_REQUIRE(imu.ReadVersion().ok());
    KM3_CHECK(version_recovery.get());
    auto angles_exception = peer.Reply(kAnglesTx, kExceptionRx);
    KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::ECommandRejected);
    KM3_CHECK(angles_exception.get());
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Fault);
    KM3_CHECK_EQ(out.error, ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(out.sample_seq, 1U);
    KM3_CHECK_EQ(out.received_mono_us, 5000U);
    KM3_CHECK_EQ(imu.AttitudeRaw(), (std::array<std::int16_t, 3>{74, -242, 27}));
    KM3_CHECK_EQ(imu.GetVersionSnapshot().validity, Validity::Valid);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().sample_seq, 2U);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().received_mono_us, 6000U);

    auto recovery = peer.Reply(kAnglesTx, kLimitsRx);
    KM3_REQUIRE(imu.SampleAttitude().ok());
    KM3_CHECK(recovery.get());
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.sample_seq, 2U);
    KM3_CHECK_EQ(out.received_mono_us, 6000U);
    KM3_CHECK_EQ(out.validity, Validity::Valid);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().error, ErrorCode::Ok);
    KM3_CHECK_EQ(serial.Stats().tx_transactions, 6U);
}

KM3_TEST(stale_and_clock_rollback_do_not_replace_last_good) {
    Peer peer;
    auto serial = Port(peer);
    KM3_REQUIRE(serial.Open().ok());
    now_us = 1000;
    Driver imu(serial, Target(), FakeClock);
    auto angles = peer.Reply(kAnglesTx, kAnglesRx);
    KM3_REQUIRE(imu.SampleAttitude().ok());
    KM3_CHECK(angles.get());
    auto version = peer.Reply(kVersionTx, kVersionRx);
    KM3_REQUIRE(imu.ReadVersion().ok());
    KM3_CHECK(version.get());

    DriverSnapshot out{};
    now_us = 1000999;
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Valid);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().validity, Validity::Valid);
    now_us += 1;
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Stale);
    KM3_CHECK_EQ(out.error, ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().validity, Validity::Stale);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().error, ErrorCode::ECommandTimeout);

    now_us = 999;
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Fault);
    KM3_CHECK_EQ(out.error, ErrorCode::EVerifyFailed);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().validity, Validity::Fault);
    auto rejected = peer.Reply(kAnglesTx, kLimitsRx);
    KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::EVerifyFailed);
    KM3_CHECK(rejected.get());
    auto rejected_version = peer.Reply(kVersionTx, kVersionRx);
    KM3_CHECK_EQ(imu.ReadVersion().code(), ErrorCode::EVerifyFailed);
    KM3_CHECK(rejected_version.get());
    KM3_CHECK(!imu.IsPoisoned());

    now_us = 1500;
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.validity, Validity::Fault);
    KM3_CHECK_EQ(out.sample_seq, 1U);
    KM3_CHECK_EQ(out.received_mono_us, 1000U);
    KM3_CHECK_EQ(imu.AttitudeRaw(), (std::array<std::int16_t, 3>{74, -242, 27}));
    KM3_CHECK_EQ(imu.GetVersionSnapshot().sample_seq, 1U);
    KM3_CHECK_EQ(imu.GetVersionSnapshot().received_mono_us, 1000U);
}

KM3_TEST(bad_crc_address_function_and_count_poison_without_retry) {
    for (const auto* frame : {&kWrongCrcRx, &kWrongStationRx, &kWrongFunctionRx, &kWrongCountRx}) {
        Peer peer;
        auto serial = Port(peer);
        KM3_REQUIRE(serial.Open().ok());
        Driver imu(serial, Target());
        auto good = peer.Reply(kAnglesTx, kAnglesRx);
        KM3_REQUIRE(imu.SampleAttitude().ok());
        KM3_CHECK(good.get());
        auto bad = peer.Reply(kAnglesTx, *frame);
        KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::EVerifyFailed);
        KM3_CHECK(bad.get());
        KM3_CHECK(imu.IsPoisoned());
        KM3_CHECK(serial.IsPoisoned());
        KM3_CHECK_EQ(imu.PoisonCause(), ErrorCode::EVerifyFailed);
        KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(imu.ReadVersion().code(), ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(serial.Stats().tx_transactions, 2U);
        KM3_CHECK(!peer.HasTx());
        DriverSnapshot out{};
        KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
        KM3_CHECK_EQ(out.validity, Validity::Fault);
        KM3_CHECK_EQ(out.error, ErrorCode::EVerifyFailed);
        KM3_CHECK_EQ(out.sample_seq, 1U);
        KM3_CHECK_EQ(imu.AttitudeRaw(), (std::array<std::int16_t, 3>{74, -242, 27}));
        const auto version = imu.GetVersionSnapshot();
        KM3_CHECK_EQ(version.sample_seq, 0U);
        KM3_CHECK_EQ(version.validity, Validity::Fault);
        KM3_CHECK_EQ(version.error, ErrorCode::EVerifyFailed);
    }
}

KM3_TEST(shared_poison_invalidates_both_previously_valid_channels) {
    for (const bool version_timeout : {false, true}) {
        Peer peer;
        auto serial = Port(peer, Line(100));
        KM3_REQUIRE(serial.Open().ok());
        now_us = 5000;
        Driver imu(serial, Target(), FakeClock);
        auto angles = peer.Reply(kAnglesTx, kAnglesRx);
        KM3_REQUIRE(imu.SampleAttitude().ok());
        KM3_CHECK(angles.get());
        const auto angles_rtt = imu.AttitudeRoundTripUs();
        now_us = 6000;
        auto version_reply = peer.Reply(kVersionTx, kVersionRx);
        KM3_REQUIRE(imu.ReadVersion().ok());
        KM3_CHECK(version_reply.get());
        const auto version_before = imu.GetVersionSnapshot();
        KM3_CHECK_EQ(version_before.validity, Validity::Valid);
        DriverSnapshot before{};
        KM3_REQUIRE(imu.ReadSnapshot(17, before).ok());
        KM3_CHECK_EQ(before.validity, Validity::Valid);
        now_us = 7000;

        auto fault =
            version_timeout ? peer.Reply(kVersionTx, {}) : peer.Reply(kAnglesTx, kWrongCrcRx);
        const auto expected =
            version_timeout ? ErrorCode::ECommandTimeout : ErrorCode::EVerifyFailed;
        const auto status = version_timeout ? imu.ReadVersion() : imu.SampleAttitude();
        KM3_CHECK_EQ(status.code(), expected);
        KM3_CHECK(fault.get());
        KM3_CHECK(imu.IsPoisoned());
        KM3_CHECK(serial.IsPoisoned());
        KM3_CHECK_EQ(imu.PoisonCause(), expected);

        for (bool after_rejected_calls : {false, true}) {
            if (after_rejected_calls) {
                // Even a rolled-back host clock must not obscure the latched transport error.
                now_us = 1;
                KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::ECommandRejected);
                KM3_CHECK_EQ(imu.ReadVersion().code(), ErrorCode::ECommandRejected);
                KM3_CHECK_EQ(imu.PoisonCause(), expected);
            }
            DriverSnapshot attitude{};
            KM3_REQUIRE(imu.ReadSnapshot(17, attitude).ok());
            KM3_CHECK_EQ(attitude.validity, Validity::Fault);
            KM3_CHECK_EQ(attitude.error, expected);
            KM3_CHECK_EQ(attitude.sample_seq, before.sample_seq);
            KM3_CHECK_EQ(attitude.received_mono_us, before.received_mono_us);
            KM3_CHECK_EQ(attitude.sample_mono_us, before.sample_mono_us);
            KM3_CHECK_EQ(attitude.measured_fields, before.measured_fields);
            for (std::size_t axis = 0; axis < 3; ++axis) {
                KM3_CHECK_EQ(attitude.measured.attitude_rad[axis],
                             before.measured.attitude_rad[axis]);
            }
            KM3_CHECK_EQ(imu.AttitudeRaw(), (std::array<std::int16_t, 3>{74, -242, 27}));
            KM3_CHECK_EQ(imu.AttitudeRoundTripUs(), angles_rtt);
            const auto version = imu.GetVersionSnapshot();
            KM3_CHECK_EQ(version.validity, Validity::Fault);
            KM3_CHECK_EQ(version.error, expected);
            KM3_CHECK_EQ(version.sample_seq, version_before.sample_seq);
            KM3_CHECK_EQ(version.received_mono_us, version_before.received_mono_us);
            KM3_CHECK_EQ(version.words, version_before.words);
            KM3_CHECK_EQ(version.round_trip_us, version_before.round_trip_us);
            KM3_CHECK_EQ(serial.Stats().tx_transactions, 3U);
            KM3_CHECK(!peer.HasTx());
        }
    }
}

KM3_TEST(first_timeout_late_reply_lockout_and_externally_clean_new_session) {
    Peer peer;
    auto serial = Port(peer, Line(35));
    KM3_REQUIRE(serial.Open().ok());
    Driver imu(serial, Target());
    auto silence = peer.Reply(kAnglesTx, {});
    const auto started = MonotonicUs();
    KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::ECommandTimeout);
    const auto elapsed = MonotonicUs() - started;
    KM3_CHECK(elapsed >= 30000 && elapsed < 200000);
    KM3_CHECK(silence.get());
    KM3_CHECK_EQ(serial.Stats().timeouts, 1U);
    KM3_CHECK(imu.IsPoisoned());
    KM3_CHECK_EQ(imu.PoisonCause(), ErrorCode::ECommandTimeout);
    DriverSnapshot out{};
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.error, ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(out.validity, Validity::Missing);
    KM3_CHECK_EQ(out.sample_seq, 0U);
    KM3_CHECK_EQ(out.received_mono_us, 0U);
    KM3_CHECK_EQ(out.measured_fields, 0U);
    const auto version = imu.GetVersionSnapshot();
    KM3_CHECK_EQ(version.validity, Validity::Missing);
    KM3_CHECK_EQ(version.error, ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(version.sample_seq, 0U);

    KM3_CHECK(peer.Send(kAnglesRx));  // A late valid frame cannot unlock the live session.
    KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(imu.ReadVersion().code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(serial.Stats().tx_transactions, 1U);
    KM3_CHECK(!peer.HasTx());
    KM3_CHECK(serial.Close().ok());
    KM3_CHECK_EQ(serial.Open().code(), ErrorCode::ECommandRejected);

    // A distinct endpoint represents an externally assured clean physical link.
    Peer clean;
    auto new_serial = Port(clean);
    KM3_REQUIRE(new_serial.Open().ok());
    Driver new_imu(new_serial, Target());
    auto good = clean.Reply(kAnglesTx, kAnglesRx);
    KM3_CHECK(new_imu.SampleAttitude().ok());
    KM3_CHECK(good.get());
}

KM3_TEST(pty_disconnect_is_not_a_sample) {
    Peer peer;
    auto serial = Port(peer);
    KM3_REQUIRE(serial.Open().ok());
    Driver imu(serial, Target());
    auto good = peer.Reply(kAnglesTx, kAnglesRx);
    KM3_REQUIRE(imu.SampleAttitude().ok());
    KM3_CHECK(good.get());
    peer.Disconnect();
    const auto error = imu.SampleAttitude().code();
    // A Linux PTY hangup can also report POLLIN before the HAL tries to write.
    // The HAL treats that pre-send indication as an untrusted stream.
    KM3_CHECK(error == ErrorCode::EDeviceError || error == ErrorCode::EDeviceOffline ||
              error == ErrorCode::EVerifyFailed);
    KM3_CHECK(imu.IsPoisoned());
    KM3_CHECK_EQ(imu.PoisonCause(), error);
    DriverSnapshot out{};
    KM3_REQUIRE(imu.ReadSnapshot(17, out).ok());
    KM3_CHECK_EQ(out.sample_seq, 1U);
    KM3_CHECK_EQ(out.validity, Validity::Fault);
    KM3_CHECK_EQ(out.error, error);
}

KM3_TEST(invalid_target_and_configuration_issue_no_frames) {
    Peer peer;
    auto serial = Port(peer);
    KM3_REQUIRE(serial.Open().ok());
    auto config = Target();
    const auto check_invalid = [](IRs485Device& port, Config target) {
        Driver imu(port, target);
        KM3_CHECK(!imu.IsConfigured());
        KM3_CHECK_EQ(imu.SampleAttitude().code(), ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(imu.ReadVersion().code(), ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(imu.GetVersionSnapshot().validity, Validity::Fault);
        KM3_CHECK_EQ(imu.Submit({}).code(), ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(imu.RequestStop({}).code(), ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(port.Stats().tx_transactions, 0U);
    };
    for (const std::uint8_t station : {0, 0x50, 248}) {
        config.slave_address = station;
        check_invalid(serial, config);
    }
    config = Target();
    config.identity.max_age_ms = 1001;
    check_invalid(serial, config);
    config = Target();
    config.identity.boot_id = {};
    check_invalid(serial, config);
    KM3_CHECK(serial.IsOpen());
    KM3_CHECK(!peer.HasTx());

    std::array<SerialConfig, 6> wrong;
    wrong.fill(Line());
    wrong[0].baudrate = 115200;
    wrong[1].data_bits = 7;
    wrong[2].stop_bits = 2;
    wrong[3].parity = 'E';
    wrong[4].read_timeout_ms = 0;
    wrong[5].read_timeout_ms = 201;
    for (const auto& cfg : wrong) {
        auto unusable = Port(peer, cfg);
        check_invalid(unusable, Target());
        KM3_CHECK(!unusable.IsOpen());
    }
}

KM3_TEST_MAIN()
