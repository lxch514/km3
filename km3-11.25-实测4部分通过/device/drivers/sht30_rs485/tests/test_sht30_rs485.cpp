#include "offline_session.hpp"
#include "pty_fixture.hpp"
#include "sht30_rs485_driver.hpp"
#include "sht30_rs485_registration.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::drivers::sht30_rs485;
namespace {
std::uint64_t now = 100000;
std::uint64_t Now() {
    return now;
}
}  // namespace
KM3_TEST(literal_decode_boundaries) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-40, 125}, {0, 100}, 0.1F, 0.1F};
    (void)config;
    auto negative = Driver::Decode(10250, 500, {-40, 125}, {0, 100}, 0.1F, 0.1F);
    KM3_REQUIRE(negative.ok());
    KM3_CHECK_EQ(negative.value().temperature_c, -25.0F);
    KM3_CHECK_EQ(negative.value().humidity_rh, 50.0F);
    KM3_CHECK(Driver::Decode(10000, 0, {-40, 125}, {0, 100}, 0.1F, 0.1F).ok());
    KM3_CHECK(!Driver::Decode(9999, 0, {-40, 125}, {0, 100}, 0.1F, 0.1F).ok());
    KM3_CHECK(!Driver::Decode(0, 1001, {-40, 125}, {0, 100}, 0.1F, 0.1F).ok());
    KM3_CHECK(Driver::Decode(10400, 1000, {-40, 125}, {0, 100}, 0.1F, 0.1F).ok());
    KM3_CHECK(!Driver::Decode(10401, 500, {-40, 125}, {0, 100}, 0.1F, 0.1F).ok());
}
KM3_TEST(real_pty_sampling_host_receive_stale_and_failure) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-40, 125}, {0, 100}, 0.1F, 0.1F};
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    now = 100000;
    OfflineSession driver(OfflineSessionTag{}, hal, config, Now);
    driver::DriverSnapshot snapshot{};
    KM3_CHECK(driver.ReadSnapshot(23, snapshot).ok());
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Missing);
    KM3_CHECK_EQ(snapshot.sample_seq, 0U);
    KM3_CHECK_EQ(snapshot.measured_fields, 0U);
    KM3_CHECK(!pty.Pending());
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 2, 113, 173}, {7, 4, 4, 40, 10, 1, 244, 180, 49});
        KM3_CHECK(driver.SampleOnce().ok());
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    KM3_CHECK(driver.ReadSnapshot(23, snapshot).ok());
    KM3_CHECK(driver::ValidateSnapshot(snapshot).ok());
    KM3_CHECK_EQ(snapshot.sample_seq, 1U);
    KM3_CHECK_EQ(snapshot.timestamp_source, driver::TimestampSource::HostReceive);
    KM3_CHECK_EQ(snapshot.capture_uncertainty_us, 0U);
    KM3_CHECK_EQ(snapshot.pressure_reference, driver::PressureReference::Unknown);
    auto missing_time_source = snapshot;
    missing_time_source.timestamp_source = driver::TimestampSource::Unknown;
    KM3_CHECK(!driver::ValidateSnapshot(missing_time_source).ok());
    KM3_CHECK_EQ(snapshot.sample_mono_us, 100000U);
    KM3_CHECK_EQ(snapshot.received_mono_us, 100000U);
    auto diag = driver.ReadDiagnostics();
    KM3_CHECK_EQ(diag.validity, driver::Validity::Valid);
    KM3_CHECK_EQ(diag.sample_time_source, SampleTimeSource::HostReceive);
    KM3_CHECK_EQ(diag.last_good.humidity_rh, 50.0F);
    KM3_CHECK_EQ(snapshot.measured.temperature_c, -25.0F);
    KM3_CHECK_EQ(snapshot.measured_fields, driver::FieldMask(driver::ValueField::TemperatureC));
    now = 200000;
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Valid);
    now = 200001;
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Stale);
    driver.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Stale);
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 2, 113, 173}, {7, 4, 4, 0, 0, 3, 233, 92, 250});
        KM3_CHECK_EQ(driver.SampleOnce().code(), ErrorCode::EVerifyFailed);
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    diag = driver.ReadDiagnostics();
    KM3_CHECK_EQ(diag.validity, driver::Validity::Fault);
    driver.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.sample_seq, 1U);
    KM3_CHECK_EQ(snapshot.received_mono_us, 100000U);
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Fault);
    now = 300000;
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 2, 113, 173}, {7, 4, 4, 40, 10, 1, 244, 180, 49});
        KM3_CHECK(driver.SampleOnce().ok());
        peer.Join();
    }
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Valid);
    driver.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.sample_seq, 2U);
    now = 299999;
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Fault);
    KM3_CHECK_EQ(driver.ReadSnapshot(24, snapshot).code(), ErrorCode::ENotFound);
    KM3_CHECK_EQ(driver.Submit({}).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(driver.RequestStop({}).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(driver.PollResult().code(), ErrorCode::ENotFound);
    KM3_CHECK(!pty.Pending());
}
KM3_TEST(real_pty_crc_address_short_timeout_poison_zero_retry) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-40, 125}, {0, 100}, 0.1F, 0.1F};
    const std::vector<std::uint8_t> good = {7, 4, 4, 40, 10, 1, 244, 180, 49};
    for (int fault = 0; fault < 4; ++fault) {
        Pty pty;
        KM3_REQUIRE(!pty.path.empty());
        SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                              SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(hal.Open().ok());
        now = 100000;
        OfflineSession driver(OfflineSessionTag{}, hal, config, Now);
        auto response = good;
        if (fault == 0)
            response.back() ^= 1;
        if (fault == 1)
            response[0] = 8;
        if (fault == 2)
            response.resize(3);
        if (fault == 3)
            response.clear();
        {
            Peer peer(pty.master, {7, 4, 0, 0, 0, 2, 113, 173}, response);
            KM3_CHECK(!driver.SampleOnce().ok());
            peer.Join();
            KM3_CHECK(peer.matched);
        }
        KM3_CHECK(driver.ReadDiagnostics().validity != driver::Validity::Valid);
        KM3_CHECK_EQ(hal.Stats().tx_transactions, 1U);
        now += 100000;
        KM3_CHECK(!driver.SampleOnce().ok());
        KM3_CHECK(!pty.Pending());
        KM3_CHECK_EQ(hal.Stats().tx_transactions, 1U);
    }
}
KM3_TEST(configuration_and_static_factory_fail_closed) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-40, 125}, {0, 100}, 0.1F, 0.1F};
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    config.slave = 0;
    OfflineSession bad(OfflineSessionTag{}, hal, config, Now);
    KM3_CHECK_EQ(bad.SampleOnce().code(), ErrorCode::EInvalidConfig);
    config.slave = 7;
    config.serial.parity = 'E';
    OfflineSession mismatch(OfflineSessionTag{}, hal, config, Now);
    KM3_CHECK_EQ(mismatch.SampleOnce().code(), ErrorCode::EInvalidConfig);
    const auto registration = Registration();
    KM3_CHECK_EQ(registration.factory.api_version, std::uint32_t{2});
    KM3_CHECK_EQ(registration.factory.api_version, driver::kDriverApiVersion);
    KM3_CHECK(registration.software_only);
    KM3_CHECK_EQ(registration.operation_count, 0U);
    driver::DriverFactoryContext context{};
    KM3_CHECK_EQ(registration.factory.create({}, context).code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(!pty.Pending());
}
KM3_TEST(actual_monotonic_host_receive_time_is_inside_transaction_window) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-40, 125}, {0, 100}, 0.1F, 0.1F};
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    OfflineSession driver(OfflineSessionTag{}, hal, config);
    const auto before = MonotonicUs();
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 2, 113, 173}, {7, 4, 4, 40, 10, 1, 244, 180, 49});
        KM3_CHECK(driver.SampleOnce().ok());
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    const auto after = MonotonicUs();
    auto reading = driver.ReadDiagnostics();
    KM3_CHECK(reading.received_mono_us >= before);
    KM3_CHECK(reading.received_mono_us <= after);
    driver::DriverSnapshot snapshot{};
    driver.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.sample_mono_us, reading.received_mono_us);
    KM3_CHECK_EQ(snapshot.received_mono_us, reading.received_mono_us);
}
// Different class name in test-only header prevents macro-dependent production ODR definitions.
class SessionProbe final : public OfflineSession {
public:
    using OfflineSession::OfflineSession;
    void SetSequence(std::uint64_t value) { snapshot_.sample_seq = value; }
};
KM3_TEST(explicit_nondefault_scale_and_invalid_configuration) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-40, 125}, {0, 100}, 0.1F, 0.1F};
    auto scaled = Driver::Decode(10250, 500, {-100, 125}, {0, 100}, 0.2F, 0.05F);
    KM3_REQUIRE(scaled.ok());
    KM3_CHECK_EQ(scaled.value().temperature_c, -50.0F);
    KM3_CHECK_EQ(scaled.value().humidity_rh, 25.0F);
    for (float scale : {0.0F, -1.0F, NAN, INFINITY}) {
        KM3_CHECK_EQ(Driver::Decode(0, 0, {-40, 125}, {0, 100}, scale, 0.1F).code(),
                     ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(Driver::Decode(0, 0, {-40, 125}, {0, 100}, 0.1F, scale).code(),
                     ErrorCode::EInvalidConfig);
    }
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    config.temperature_c_per_count = 0;
    OfflineSession invalid(OfflineSessionTag{}, hal, config, Now);
    KM3_CHECK_EQ(invalid.SampleOnce().code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(!pty.Pending());
}
KM3_TEST(sequence_overflow_preserves_typed_last_good_atomically) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-40, 125}, {0, 100}, 0.1F, 0.1F};
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    now = 100000;
    SessionProbe session(OfflineSessionTag{}, hal, config, Now);
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 2, 113, 173}, {7, 4, 4, 40, 10, 1, 244, 180, 49});
        KM3_REQUIRE(session.SampleOnce().ok());
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    session.SetSequence(std::numeric_limits<std::uint64_t>::max());
    const auto before = session.ReadDiagnostics();
    KM3_CHECK_EQ(before.last_good.temperature_c, -25.0F);
    now = 200000;
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 2, 113, 173}, {7, 4, 4, 0, 250, 1, 244, 189, 162});
        KM3_CHECK_EQ(session.SampleOnce().code(), ErrorCode::EVerifyFailed);
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    const auto after = session.ReadDiagnostics();
    KM3_CHECK_EQ(after.validity, driver::Validity::Fault);
    KM3_CHECK_EQ(after.sequence, before.sequence);
    KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
    KM3_CHECK_EQ(after.last_good.temperature_c, before.last_good.temperature_c);
    KM3_CHECK_EQ(after.last_good.raw_temperature, before.last_good.raw_temperature);
    KM3_CHECK_EQ(after.last_good.raw_humidity, before.last_good.raw_humidity);
}
KM3_TEST(production_type_has_no_sampling_or_hal_constructor) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    Driver blocked(identity, Now);
    driver::DriverSnapshot snapshot{};
    KM3_REQUIRE(blocked.ReadSnapshot(23, snapshot).ok());
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Unsupported);
    KM3_CHECK_EQ(snapshot.sample_seq, 0U);
    KM3_CHECK_EQ(snapshot.measured_fields, 0U);
    static_assert(
        !std::is_constructible_v<Driver, OfflineSessionTag, IRs485Device&, Config, Clock>);
}
KM3_TEST_MAIN()
