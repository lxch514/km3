#include "jc102_rs485_driver.hpp"
#include "jc102_rs485_registration.hpp"
#include "offline_session.hpp"
#include "pty_fixture.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::drivers::jc102_rs485;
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
    Config config{identity, serial, 7, {-100, 1000}, PressureReference::Gauge, 1.0F};
    (void)config;
    auto negative = Driver::Decode(65535, {-100, 1000}, 1.0F);
    KM3_REQUIRE(negative.ok());
    KM3_CHECK_EQ(negative.value(), -1.0F);
    KM3_CHECK_EQ(Driver::Decode(32768, {-100, 1000}, 1.0F).code(), ErrorCode::EVerifyFailed);
    KM3_CHECK(Driver::Decode(0, {-100, 1000}, 1.0F).ok());
    KM3_CHECK(Driver::Decode(1000, {-100, 1000}, 1.0F).ok());
    KM3_CHECK(!Driver::Decode(1001, {-100, 1000}, 1.0F).ok());
}
KM3_TEST(real_pty_sampling_host_receive_stale_and_failure) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-100, 1000}, PressureReference::Gauge, 1.0F};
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
        Peer peer(pty.master, {7, 4, 0, 1, 0, 1, 96, 108}, {7, 4, 2, 255, 156, 112, 169});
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
    KM3_CHECK_EQ(diag.pressure_kpa, -100.0F);
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Unsupported);
    KM3_CHECK_EQ(snapshot.measured_fields, 0U);
    now = 200000;
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Valid);
    now = 200001;
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Stale);
    driver.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Unsupported);
    {
        Peer peer(pty.master, {7, 4, 0, 1, 0, 1, 96, 108}, {7, 4, 2, 3, 233, 240, 78});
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
        Peer peer(pty.master, {7, 4, 0, 1, 0, 1, 96, 108}, {7, 4, 2, 255, 156, 112, 169});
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
    Config config{identity, serial, 7, {-100, 1000}, PressureReference::Gauge, 1.0F};
    const std::vector<std::uint8_t> good = {7, 4, 2, 255, 156, 112, 169};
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
            Peer peer(pty.master, {7, 4, 0, 1, 0, 1, 96, 108}, response);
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
    Config config{identity, serial, 7, {-100, 1000}, PressureReference::Gauge, 1.0F};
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
class StateProbe final : public SensorState {
public:
    using SensorState::Commit;
    using SensorState::SensorState;
    void SetSequence(std::uint64_t value) { snapshot_.sample_seq = value; }
};
KM3_TEST(state_timestamp_sequence_and_configuration_boundaries) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    StateProbe state(identity, Now);
    driver::DriverValues values{};
    values.temperature_c = 12;
    now = 100;
    const auto fields = driver::FieldMask(driver::ValueField::TemperatureC);
    KM3_CHECK_EQ(state.Commit(0, fields, values).code(), ErrorCode::EVerifyFailed);
    KM3_REQUIRE(state.Commit(100, fields, values).ok());
    KM3_CHECK_EQ(state.Commit(99, fields, values).code(), ErrorCode::EVerifyFailed);
    driver::DriverSnapshot snapshot{};
    state.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Fault);
    KM3_CHECK_EQ(snapshot.sample_seq, 1U);
    KM3_CHECK_EQ(snapshot.measured.temperature_c, 12.0F);
    KM3_CHECK_EQ(snapshot.received_mono_us, 100U);
    state.SetSequence(std::numeric_limits<std::uint64_t>::max());
    KM3_CHECK_EQ(state.Commit(101, fields, values).code(), ErrorCode::EVerifyFailed);
    state.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.sample_seq, std::numeric_limits<std::uint64_t>::max());
    identity.max_age_ms = 0;
    StateProbe invalid(identity, Now);
    KM3_CHECK_EQ(invalid.Commit(100, fields, values).code(), ErrorCode::EInvalidConfig);
    invalid.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.sample_seq, 0U);
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Fault);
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
    Config config{identity, serial, 7, {-100, 1000}, PressureReference::Gauge, 1.0F};
    KM3_CHECK_EQ(Driver::Decode(100, {-100, 1000}, 0.5F).value(), 50.0F);
    for (float scale : {0.0F, -1.0F, NAN, INFINITY})
        KM3_CHECK_EQ(Driver::Decode(100, {-100, 1000}, scale).code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(!Driver::Decode(65535, {-100, 1000}, std::numeric_limits<float>::max()).ok());
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    config.kpa_per_count = 0;
    OfflineSession invalid(OfflineSessionTag{}, hal, config, Now);
    KM3_CHECK_EQ(invalid.SampleOnce().code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(!pty.Pending());
}
KM3_TEST(sequence_overflow_preserves_typed_last_good_atomically) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7, {-100, 1000}, PressureReference::Gauge, 1.0F};
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    now = 100000;
    SessionProbe session(OfflineSessionTag{}, hal, config, Now);
    {
        Peer peer(pty.master, {7, 4, 0, 1, 0, 1, 96, 108}, {7, 4, 2, 255, 156, 112, 169});
        KM3_REQUIRE(session.SampleOnce().ok());
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    session.SetSequence(std::numeric_limits<std::uint64_t>::max());
    const auto before = session.ReadDiagnostics();
    KM3_CHECK_EQ(before.pressure_kpa, -100.0F);
    now = 200000;
    {
        Peer peer(pty.master, {7, 4, 0, 1, 0, 1, 96, 108}, {7, 4, 2, 0, 100, 48, 219});
        KM3_CHECK_EQ(session.SampleOnce().code(), ErrorCode::EVerifyFailed);
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    const auto after = session.ReadDiagnostics();
    KM3_CHECK_EQ(after.validity, driver::Validity::Fault);
    KM3_CHECK_EQ(after.sequence, before.sequence);
    KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
    KM3_CHECK_EQ(after.pressure_kpa, before.pressure_kpa);
    KM3_CHECK_EQ(after.raw_counts, before.raw_counts);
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
