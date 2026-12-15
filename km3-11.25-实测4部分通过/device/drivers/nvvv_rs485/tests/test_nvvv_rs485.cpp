#include "nvvv_rs485_driver.hpp"
#include "nvvv_rs485_registration.hpp"
#include "offline_session.hpp"
#include "pty_fixture.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::drivers::nvvv_rs485;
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
    Config config{identity, serial, 7,     {0, 60}, {0, 10}, {0, 600},
                  {0, 100}, 0.01F,  0.01F, 0.01F,   0.1F,    50};
    (void)config;
    auto values = std::vector<std::uint16_t>{2400, 125, 3000, 253, 2, 1, 7, 1, 7, 7};
    KM3_REQUIRE(Driver::Decode(values, config).ok());
    const auto reading = Driver::Decode(values, config).value();
    KM3_CHECK_EQ(reading.voltage_v, 24.0F);
    KM3_CHECK_EQ(reading.current_a, 1.25F);
    KM3_CHECK_EQ(reading.power_w, 30.0F);
    KM3_CHECK(std::abs(reading.temperature_c - 25.3F) < 0.00001F);
    for (const auto index : {4, 5, 6, 7, 8, 9}) {
        auto bad = values;
        bad[index] = 65535;
        KM3_CHECK(!Driver::Decode(bad, config).ok());
    }
    values[6] = 8;
    KM3_CHECK(!Driver::Decode(values, config).ok());
    KM3_CHECK(!Driver::Decode({}, config).ok());
}
KM3_TEST(real_pty_sampling_host_receive_stale_and_failure) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7,     {0, 60}, {0, 10}, {0, 600},
                  {0, 100}, 0.01F,  0.01F, 0.01F,   0.1F,    50};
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
        Peer peer(
            pty.master, {7, 4, 0, 0, 0, 10, 112, 107},
            {7, 4, 20, 9, 96, 0, 125, 11, 184, 0, 253, 0, 2, 0, 1, 0, 7, 0, 1, 0, 7, 0, 7, 220, 1});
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
    KM3_CHECK_EQ(diag.last_good.voltage_v, 24.0F);
    KM3_CHECK_EQ(snapshot.measured.current_a, 1.25F);
    KM3_CHECK(snapshot.measured.enabled);
    KM3_CHECK_EQ(snapshot.measured.percent, 0.0F);
    KM3_CHECK_EQ(snapshot.measured_fields, driver::FieldMask(driver::ValueField::CurrentA) |
                                               driver::FieldMask(driver::ValueField::TemperatureC) |
                                               driver::FieldMask(driver::ValueField::Enabled));
    now = 200000;
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Valid);
    now = 200001;
    KM3_CHECK_EQ(driver.ReadDiagnostics().validity, driver::Validity::Stale);
    driver.ReadSnapshot(23, snapshot);
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Stale);
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 10, 112, 107},
                  {7, 4, 20, 9, 96, 0, 125, 11, 184, 0, 253, 0,  3,
                   0, 1, 0,  7, 0,  1, 0,   7,  0,   7, 216, 253});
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
        Peer peer(
            pty.master, {7, 4, 0, 0, 0, 10, 112, 107},
            {7, 4, 20, 9, 96, 0, 125, 11, 184, 0, 253, 0, 2, 0, 1, 0, 7, 0, 1, 0, 7, 0, 7, 220, 1});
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
    Config config{identity, serial, 7,     {0, 60}, {0, 10}, {0, 600},
                  {0, 100}, 0.01F,  0.01F, 0.01F,   0.1F,    50};
    const std::vector<std::uint8_t> good = {7, 4, 20, 9, 96, 0, 125, 11, 184, 0, 253, 0, 2,
                                            0, 1, 0,  7, 0,  1, 0,   7,  0,   7, 220, 1};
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
            Peer peer(pty.master, {7, 4, 0, 0, 0, 10, 112, 107}, response);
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
    Config config{identity, serial, 7,     {0, 60}, {0, 10}, {0, 600},
                  {0, 100}, 0.01F,  0.01F, 0.01F,   0.1F,    50};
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
KM3_TEST(request_period_is_explicit_and_never_sleeps_or_writes) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7,     {0, 60}, {0, 10}, {0, 600},
                  {0, 100}, 0.01F,  0.01F, 0.01F,   0.1F,    50};
    Pty pty;
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    now = 100000;
    OfflineSession driver(OfflineSessionTag{}, hal, config, Now);
    {
        Peer peer(
            pty.master, {7, 4, 0, 0, 0, 10, 112, 107},
            {7, 4, 20, 9, 96, 0, 125, 11, 184, 0, 253, 0, 2, 0, 1, 0, 7, 0, 1, 0, 7, 0, 7, 220, 1});
        KM3_CHECK(driver.SampleOnce().ok());
        peer.Join();
    }
    now = 149999;
    KM3_CHECK_EQ(driver.SampleOnce().code(), ErrorCode::ERateLimit);
    KM3_CHECK(!pty.Pending());
    now = 150000;
    {
        Peer peer(
            pty.master, {7, 4, 0, 0, 0, 10, 112, 107},
            {7, 4, 20, 9, 96, 0, 125, 11, 184, 0, 253, 0, 2, 0, 1, 0, 7, 0, 1, 0, 7, 0, 7, 220, 1});
        KM3_CHECK(driver.SampleOnce().ok());
        peer.Join();
    }
    KM3_CHECK_EQ(hal.Stats().tx_transactions, 2U);
    config.minimum_interval_ms = 49;
    OfflineSession invalid(OfflineSessionTag{}, hal, config, Now);
    KM3_CHECK_EQ(invalid.SampleOnce().code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(!pty.Pending());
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
    Config config{identity, serial, 7,     {0, 60}, {0, 10}, {0, 600},
                  {0, 100}, 0.01F,  0.01F, 0.01F,   0.1F,    50};
    auto changed = config;
    changed.voltage_v_per_count = 0.02F;
    changed.current_a_per_count = 0.02F;
    changed.power_w_per_count = 0.005F;
    changed.temperature_c_per_count = 0.25F;
    const std::vector<std::uint16_t> words{2400, 125, 3000, 253, 2, 1, 7, 1, 7, 7};
    auto scaled = Driver::Decode(words, changed);
    KM3_REQUIRE(scaled.ok());
    KM3_CHECK_EQ(scaled.value().voltage_v, 48.0F);
    KM3_CHECK_EQ(scaled.value().current_a, 2.5F);
    KM3_CHECK_EQ(scaled.value().power_w, 15.0F);
    KM3_CHECK_EQ(scaled.value().temperature_c, 63.25F);
    float Config::*fields[] = {&Config::voltage_v_per_count, &Config::current_a_per_count,
                               &Config::power_w_per_count, &Config::temperature_c_per_count};
    for (auto field : fields)
        for (float scale : {0.0F, -1.0F, NAN, INFINITY}) {
            changed = config;
            changed.*field = scale;
            KM3_CHECK_EQ(Driver::Decode(words, changed).code(), ErrorCode::EInvalidConfig);
        }
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    config.voltage_v_per_count = 0;
    OfflineSession invalid(OfflineSessionTag{}, hal, config, Now);
    KM3_CHECK_EQ(invalid.SampleOnce().code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(!pty.Pending());
}
KM3_TEST(sequence_overflow_preserves_typed_last_good_atomically) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    SerialConfig serial{9600, 8, 1, 'N', 35, 0};
    Config config{identity, serial, 7,     {0, 60}, {0, 10}, {0, 600},
                  {0, 100}, 0.01F,  0.01F, 0.01F,   0.1F,    50};
    Pty pty;
    KM3_REQUIRE(!pty.path.empty());
    SerialRs485Device hal("offline-pty", pty.path, Rs485Backend::UsbSerial, serial,
                          SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(hal.Open().ok());
    now = 100000;
    SessionProbe session(OfflineSessionTag{}, hal, config, Now);
    {
        Peer peer(
            pty.master, {7, 4, 0, 0, 0, 10, 112, 107},
            {7, 4, 20, 9, 96, 0, 125, 11, 184, 0, 253, 0, 2, 0, 1, 0, 7, 0, 1, 0, 7, 0, 7, 220, 1});
        KM3_REQUIRE(session.SampleOnce().ok());
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    session.SetSequence(std::numeric_limits<std::uint64_t>::max());
    const auto before = session.ReadDiagnostics();
    KM3_CHECK_EQ(before.last_good.voltage_v, 24.0F);
    now = 200000;
    {
        Peer peer(pty.master, {7, 4, 0, 0, 0, 10, 112, 107},
                  {7, 4, 20, 18, 192, 0, 125, 11, 184, 0, 253, 0,  2,
                   0, 1, 0,  7,  0,   1, 0,   7,  0,   7, 25,  241});
        KM3_CHECK_EQ(session.SampleOnce().code(), ErrorCode::EVerifyFailed);
        peer.Join();
        KM3_CHECK(peer.matched);
    }
    const auto after = session.ReadDiagnostics();
    KM3_CHECK_EQ(after.validity, driver::Validity::Fault);
    KM3_CHECK_EQ(after.sequence, before.sequence);
    KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
    KM3_CHECK_EQ(after.last_good.voltage_v, before.last_good.voltage_v);
    KM3_CHECK_EQ(after.last_good.raw, before.last_good.raw);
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
