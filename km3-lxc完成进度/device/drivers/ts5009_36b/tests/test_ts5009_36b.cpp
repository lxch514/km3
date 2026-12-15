#include "test_harness.hpp"
#include "ts5009_36b_driver.hpp"
#include "ts5009_36b_registration.hpp"
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>

using namespace km3;
namespace ts = km3::drivers::ts5009_36b;
namespace km3::drivers::ts5009_36b {
// Test-only access to reach the sequence boundary without changing the public API.
struct OfflineDriverTestAccess {
    static void SetSequence(OfflineDriver& driver, std::uint64_t sequence) {
        driver.sample_seq_ = sequence;
    }
};
}  // namespace km3::drivers::ts5009_36b
namespace {
ts::OfflineConfig Config(std::uint8_t node = 1) {
    return {node,      {{1}},    node, 2.0,     -1, 66.0 / 4096.0, 2048, 2000000,
            -20000000, 20000000, 720,  1000000, 100};
}
ts::OfflineFrame Frame(std::uint32_t id, std::array<std::uint8_t, 8> bytes) {
    return {id, false, false, false, 8, bytes};
}
// Test-only backend: it only stores value objects, with no physical HAL implementation.
struct SimulatedCan {
    std::vector<ts::OfflineFrame> captured;
    void Capture(const Result<ts::OfflineFrame>& frame) {
        if (frame)
            captured.push_back(frame.value());
    }
};
}  // namespace

KM3_TEST(legacy_write_apis_are_always_rejected) {
    ts::Codec c(Config());
    for (unsigned storage = 0; storage <= 255; ++storage)
        KM3_CHECK_EQ(c.WritePid(static_cast<ts::Storage>(storage), {{1, 2, 3, 4, 5, 6}}).code(),
                     ErrorCode::ECommandRejected);
    for (auto value : {std::int64_t(0), std::int64_t(-1), std::numeric_limits<std::int64_t>::max()})
        KM3_CHECK_EQ(c.WriteAcceleration(value).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(c.SetCurrentZero().code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(c.WriteZeroOffset(0).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(c.WriteZeroOffset(65535).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(c.DecodeZero({}).code(), ErrorCode::ECommandRejected);
}
KM3_TEST(status_units_signs_faults_and_unknown_bits) {
    ts::Codec c(Config());
    auto a = c.DecodeStatus1(Frame(0x141, {0x9A, 0xF6, 0x1C, 0x0C, 0x84, 0, 0x10, 9}));
    KM3_REQUIRE(a.ok());
    KM3_CHECK_EQ(a.value().temperature_c, -10);
    KM3_CHECK_EQ(a.value().voltage_centivolt, 3100);
    KM3_CHECK_EQ(a.value().current_centiamp, 132);
    KM3_CHECK(a.value().undervoltage && a.value().overtemperature);
    KM3_CHECK_EQ(a.value().unknown_error_bits, 0);
    auto b = c.DecodeStatus2(Frame(0x141, {0x9C, 0x80, 0, 0xF8, 0x98, 0xFD, 0xFF, 0xFF}));
    KM3_REQUIRE(b.ok());
    KM3_CHECK_EQ(b.value().temperature_c, -128);
    KM3_CHECK_EQ(b.value().iq_raw, -2048);
    KM3_CHECK_EQ(b.value().speed_dps, -616);
    KM3_CHECK_EQ(b.value().encoder, 65535);
    for (unsigned bit = 0; bit < 8; ++bit) {
        auto fault = c.DecodeStatus1(
            Frame(0x141, {0x9A, 1, 0, 0, 0, 0, 0, static_cast<std::uint8_t>(1U << bit)}));
        KM3_REQUIRE(fault.ok());
        KM3_CHECK_EQ(fault.value().undervoltage, bit == 0);
        KM3_CHECK_EQ(fault.value().overtemperature, bit == 3);
        KM3_CHECK_EQ(fault.value().unknown_error_bits, bit == 0 || bit == 3 ? 0 : (1U << bit));
    }
    for (unsigned command = 0xA1; command <= 0xA8; ++command)
        KM3_CHECK(
            c.DecodeStatus2(Frame(0x141, {static_cast<std::uint8_t>(command), 0, 0, 0, 0, 0, 0, 0}))
                .ok());
}
KM3_TEST(encoder_and_seven_byte_signed_angle_boundaries) {
    ts::Codec c(Config());
    auto e = c.DecodeEncoder(Frame(0x141, {0x90, 0, 0x34, 0x12, 0x78, 0x56, 0xBC, 0x9A}));
    KM3_REQUIRE(e.ok());
    KM3_CHECK_EQ(e.value().position, 0x1234);
    KM3_CHECK_EQ(e.value().raw, 0x5678);
    KM3_CHECK_EQ(e.value().offset, 0x9ABC);
    KM3_CHECK_EQ(
        c.DecodeMultiAngle(Frame(0x141, {0x92, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF})).value(),
        -1);
    KM3_CHECK_EQ(c.DecodeMultiAngle(Frame(0x141, {0x92, 0, 0, 0, 0, 0, 0, 0x80})).value(),
                 -36028797018963968LL);
    KM3_CHECK_EQ(
        c.DecodeMultiAngle(Frame(0x141, {0x92, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F})).value(),
        36028797018963967LL);
    KM3_CHECK_EQ(c.DecodeSingleAngle(Frame(0x141, {0x94, 0, 0, 0, 0xA0, 0x8C, 0, 0})).value(),
                 36000U);
}
KM3_TEST(config_drives_conversion_and_node_without_defaults) {
    auto config = Config(17);
    ts::Codec c(config);
    auto read = c.Read(ts::ReadKind::Status1);
    KM3_REQUIRE(read.ok());
    KM3_CHECK_EQ(read.value().id, 0x151U);
    KM3_CHECK_EQ(c.OutputRpmToSpeed(10).value(), -12000);
    KM3_CHECK_EQ(c.OutputDegreesToAngle(1.5).value(), -300);
    config.direction = 1;
    config.reduction_ratio = 3;
    ts::Codec d(config);
    KM3_CHECK_EQ(d.OutputRpmToSpeed(10).value(), 18000);
    KM3_CHECK_EQ(d.OutputDegreesToAngle(1.5).value(), 450);
    KM3_CHECK(!d.OutputRpmToSpeed(std::numeric_limits<double>::infinity()));
    KM3_CHECK(!d.OutputDegreesToAngle(std::numeric_limits<double>::quiet_NaN()));
    KM3_CHECK(!d.OutputDegreesToAngle(1e200));
    KM3_CHECK(!ts::ValidateConfig({}).ok());
    config.node_id = 33;
    KM3_CHECK(!ts::ValidateConfig(config).ok());
    config = Config();
    config.direction = 0;
    KM3_CHECK(!ts::ValidateConfig(config).ok());
    config = Config();
    config.reduction_ratio = 0;
    KM3_CHECK(!ts::ValidateConfig(config).ok());
    config = Config();
    config.max_age_ms = 0;
    KM3_CHECK(!ts::ValidateConfig(config).ok());
    config = Config();
    config.iq_amp_per_raw = std::numeric_limits<double>::max();
    KM3_CHECK(!ts::ValidateConfig(config).ok());
}
KM3_TEST(range_invalid_enum_and_malformed_frames_rejected) {
    ts::Codec c(Config());
    KM3_CHECK(!c.Torque(-2049));
    KM3_CHECK(!c.Torque(2049));
    KM3_CHECK(!c.Speed(std::numeric_limits<std::int64_t>::min()));
    KM3_CHECK(!c.Position(ts::PositionMode::Single, 72000, 0, ts::Spin::Clockwise));
    KM3_CHECK(!c.Position(ts::PositionMode::Single, -1, 0, ts::Spin::Clockwise));
    KM3_CHECK(!c.Position(ts::PositionMode::Multi, 0, 1, ts::Spin::Clockwise));
    KM3_CHECK(!c.Position(ts::PositionMode::MultiLimited, 0, 0, ts::Spin::Clockwise));
    KM3_CHECK(!c.Position(ts::PositionMode::MultiLimited, 0, 721, ts::Spin::Clockwise));
    KM3_CHECK(!c.Position(ts::PositionMode::Multi, 0, 0, ts::Spin::Counterclockwise));
    KM3_CHECK(!c.Position(static_cast<ts::PositionMode>(99), 0, 0, ts::Spin::Clockwise));
    KM3_CHECK(!c.Read(static_cast<ts::ReadKind>(99)));
    KM3_CHECK(!c.WritePid(static_cast<ts::Storage>(99), {}));
    KM3_CHECK(!c.WriteAcceleration(-1));
    KM3_CHECK(!c.WriteAcceleration(1000001));
    for (int bad = 0; bad < 6; ++bad) {
        auto f = Frame(0x141, {0x9A, 0, 0, 0, 0, 0, 0, 0});
        if (bad == 0)
            f.extended = true;
        if (bad == 1)
            f.remote = true;
        if (bad == 2)
            f.fd = true;
        if (bad == 3)
            f.size = 7;
        if (bad == 4)
            f.size = 9;
        if (bad == 5)
            f.id = 0x142;
        KM3_CHECK(!c.DecodeStatus1(f));
        KM3_CHECK(!c.DecodeStatus2(f));
    }
}
KM3_TEST(missing_stale_fault_last_good_and_timestamp_rules) {
    std::uint64_t now = 1000;
    ts::OfflineDriver d(Config(), now);
    driver::DriverSnapshot s{};
    KM3_CHECK(d.ReadSnapshot(1, s).ok());
    KM3_CHECK_EQ(s.validity, driver::Validity::Missing);
    KM3_CHECK(driver::ValidateSnapshot(s).ok());
    KM3_CHECK_EQ(s.measured_fields, 0U);
    KM3_CHECK(d.Ingest(Frame(0x141, {0x9A, 20, 0x1C, 0x0C, 0x84, 0, 0, 0}), 1000).ok());
    now = 2000;
    KM3_CHECK(d.Ingest(Frame(0x141, {0x9C, 21, 0, 8, 120, 0, 1, 0}), 2000).ok());
    KM3_CHECK(d.ReadSnapshot(1, s).ok());
    KM3_CHECK(driver::ValidateSnapshot(s).ok());
    KM3_CHECK_EQ(s.validity, driver::Validity::Valid);
    KM3_CHECK_EQ(s.timestamp_source, driver::TimestampSource::HostReceive);
    KM3_CHECK_EQ(s.capture_uncertainty_us, 0U);
    KM3_CHECK_EQ(s.pressure_reference, driver::PressureReference::Unknown);
    auto missing_time_source = s;
    missing_time_source.timestamp_source = driver::TimestampSource::Unknown;
    KM3_CHECK(!driver::ValidateSnapshot(missing_time_source).ok());
    KM3_CHECK_EQ(s.sample_mono_us, 1000U);
    KM3_CHECK_EQ(s.measured.current_a, 33);
    KM3_CHECK(s.measured.enabled);
    auto diag = d.ReadDiagnostics();
    KM3_CHECK_EQ(diag.voltage_v, 31.0);
    KM3_CHECK(std::abs(diag.bus_current_a - 1.32) < 1e-12);
    KM3_CHECK_EQ(diag.output_rpm, -10);
    KM3_CHECK_EQ(s.measured_fields, driver::FieldMask(driver::ValueField::TemperatureC) |
                                        driver::FieldMask(driver::ValueField::CurrentA) |
                                        driver::FieldMask(driver::ValueField::Enabled));
    now = 101000;
    d.ReadSnapshot(1, s);
    KM3_CHECK_EQ(s.validity, driver::Validity::Valid);
    now = 101001;
    d.ReadSnapshot(1, s);
    KM3_CHECK_EQ(s.validity, driver::Validity::Stale);
    KM3_CHECK_EQ(s.measured.current_a, 33);
    KM3_CHECK(!driver::IsSnapshotFresh(s, now));
    KM3_CHECK(d.Ingest(Frame(0x141, {0x9C, 22, 0, 8, 0, 0, 0, 0}), now).ok());
    d.ReadSnapshot(1, s);
    KM3_CHECK_EQ(s.validity, driver::Validity::Stale);  // old status1 remains stale
    ++now;
    KM3_CHECK(d.Ingest(Frame(0x141, {0x9A, 22, 0, 0, 0, 0, 0, 1}), now).ok());
    d.ReadSnapshot(1, s);
    KM3_CHECK_EQ(s.validity, driver::Validity::Fault);
    KM3_CHECK_EQ(s.manufacturer_error, 1U);
    KM3_CHECK(driver::ValidateSnapshot(s).ok());
    auto bad = Frame(0x141, {0x9A, 0, 0, 0, 0, 0, 0, 0});
    bad.size = 7;
    KM3_CHECK(!d.Ingest(bad, ++now).ok());
    KM3_CHECK(!d.Ingest(Frame(0x141, {0x9C, 0, 0, 0, 0, 0, 0, 0}), now + 1).ok());
    KM3_CHECK(!d.Ingest(Frame(0x141, {0x9C, 0, 0, 0, 0, 0, 0, 0}), 2000).ok());
    KM3_CHECK(!d.ReadSnapshot(2, s).ok());
    ++now;
    d.Ingest(Frame(0x141, {0x9A, 22, 0, 0, 0, 0, 0x10, 0}), now);
    d.ReadSnapshot(1, s);
    KM3_CHECK_EQ(s.validity, driver::Validity::Fault);  // needs both after invalid local time
    ++now;
    d.Ingest(Frame(0x141, {0x9C, 22, 0, 0, 0, 0, 0, 0}), now);
    d.ReadSnapshot(1, s);
    KM3_CHECK_EQ(s.validity, driver::Validity::Valid);
    KM3_CHECK(!s.measured.enabled);
    ++now;
    d.Ingest(Frame(0x141, {0x9A, 22, 0, 0, 0, 0, 0x7F, 0}), now);
    d.ReadSnapshot(1, s);
    KM3_CHECK_EQ(s.validity, driver::Validity::Fault);
    KM3_CHECK_EQ(s.measured_fields & driver::FieldMask(driver::ValueField::Enabled), 0U);
}
KM3_TEST(offline_actions_and_factory_without_runtime_binding_are_unavailable) {
    std::uint64_t now = 1000;
    SimulatedCan bus;
    {
        ts::OfflineDriver d(Config(), now);
        for (unsigned op = 0; op <= 255; ++op) {
            driver::DriverCommand cmd{};
            cmd.instance_id = 1;
            cmd.operation = static_cast<driver::Operation>(op);
            auto result = d.Submit(cmd);
            KM3_CHECK_EQ(result.code(), ErrorCode::ECommandRejected);
        }
        for (auto reason : {driver::StopReason::Shutdown, driver::StopReason::Emergency,
                            driver::StopReason::Watchdog})
            KM3_CHECK_EQ(d.RequestStop({1, reason, 1000}).code(), ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(d.PollResult().code(), ErrorCode::ENotFound);
        auto reg = ts::Registration();
        KM3_CHECK_EQ(reg.factory.api_version, std::uint32_t{3});
        KM3_CHECK_EQ(reg.factory.api_version, driver::kDriverApiVersion);
        KM3_CHECK(!reg.software_only);
        KM3_REQUIRE(reg.operation_count == 2U);
        KM3_CHECK_EQ(reg.operations[0], driver::Operation::SetLiftPositionMm);
        KM3_CHECK_EQ(reg.operations[1], driver::Operation::StopLift);
        driver::DriverFactoryContext context{};
        driver::DriverInstanceConfig config{};
        KM3_CHECK_EQ(reg.factory.create(config, context).code(), ErrorCode::EInvalidConfig);
    }
    KM3_CHECK(bus.captured.empty());
}
KM3_TEST(four_concurrent_instances_independent_state_and_capture) {
    std::array<std::atomic<bool>, 4> good{};
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 4; ++i)
        threads.emplace_back([&, i] {
            auto config = Config(static_cast<std::uint8_t>(i + 1));
            std::uint64_t now = 1;
            ts::OfflineDriver d(config, now);
            ts::Codec c(config);
            SimulatedCan bus;
            bool ok = true;
            for (unsigned round = 1; round <= 1000; ++round) {
                now = round;
                bus.Capture(c.Read(ts::ReadKind::Status1));
                const auto id = 0x141U + i;
                ok = d.Ingest(Frame(id, {0x9A, static_cast<std::uint8_t>(20 + i), 0, 0, 0, 0, 0,
                                         static_cast<std::uint8_t>(i == 2 ? 8 : 0)}),
                              now)
                         .ok() &&
                     ok;
                ok = d.Ingest(Frame(id, {0x9C, static_cast<std::uint8_t>(20 + i), 0, 0, 0, 0,
                                         static_cast<std::uint8_t>(i), 0}),
                              now)
                         .ok() &&
                     ok;
                ok = d.Ingest(Frame(0x141U + (i + 1) % 4, {0x9A, 0, 0, 0, 0, 0, 0, 0}), now)
                             .code() == ErrorCode::ENotFound &&
                     ok;
                driver::DriverSnapshot s{};
                ok = d.ReadSnapshot(config.instance_id, s).ok() && ok;
                ok = s.measured.temperature_c == static_cast<float>(20 + i) &&
                     s.sample_seq == 2 * round - 1 &&
                     s.validity == (i == 2 ? driver::Validity::Fault : driver::Validity::Valid) &&
                     ok;
            }
            for (const auto& frame : bus.captured)
                ok = (frame.id == 0x141U + i && frame.bytes[0] == 0x9A) && ok;
            good[i] = ok && bus.captured.size() == 1000;
        });
    for (auto& thread : threads) thread.join();
    for (auto& result : good) KM3_CHECK(result.load());
}
KM3_TEST(invalid_local_time_revokes_current_but_preserves_last_good) {
    for (unsigned fault = 0; fault < 3; ++fault) {
        std::uint64_t now = 100;
        ts::OfflineDriver d(Config(), now);
        KM3_REQUIRE(d.Ingest(Frame(0x141, {0x9A, 20, 0, 0, 0, 0, 0, 0}), 90).ok());
        KM3_REQUIRE(d.Ingest(Frame(0x141, {0x9C, 21, 0, 8, 0, 0, 1, 0}), 100).ok());
        driver::DriverSnapshot before{}, after{};
        KM3_REQUIRE(d.ReadSnapshot(1, before).ok());
        KM3_CHECK_EQ(before.validity, driver::Validity::Valid);
        const std::uint64_t invalid_time = fault == 0 ? 0 : fault == 1 ? 101 : 99;
        KM3_CHECK_EQ(d.Ingest(Frame(0x141, {0x9C, 90, 0, 0, 0, 0, 0, 0}), invalid_time).code(),
                     ErrorCode::EInvalidRequest);
        KM3_REQUIRE(d.ReadSnapshot(1, after).ok());
        KM3_CHECK_EQ(after.validity, driver::Validity::Fault);
        KM3_CHECK_EQ(after.sample_seq, before.sample_seq);
        KM3_CHECK_EQ(after.sample_mono_us, before.sample_mono_us);
        KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
        KM3_CHECK_EQ(after.measured.temperature_c, 21);
        KM3_CHECK_EQ(after.measured.current_a, 33);
        KM3_CHECK(!driver::IsSnapshotFresh(after, now));
        now = 102;
        KM3_CHECK(d.Ingest(Frame(0x141, {0x9C, 22, 0, 0, 0, 0, 0, 0}), now).ok());
        d.ReadSnapshot(1, after);
        KM3_CHECK_EQ(after.validity, driver::Validity::Fault);
        ++now;
        KM3_CHECK(d.Ingest(Frame(0x141, {0x9A, 22, 0, 0, 0, 0, 0, 0}), now).ok());
        d.ReadSnapshot(1, after);
        KM3_CHECK_EQ(after.validity, driver::Validity::Valid);
    }
}
KM3_TEST(sequence_saturation_latches_fault_without_rollover_or_value_replacement) {
    std::uint64_t now = 100;
    ts::OfflineDriver d(Config(), now);
    KM3_REQUIRE(d.Ingest(Frame(0x141, {0x9A, 20, 0, 0, 0, 0, 0, 0}), 90).ok());
    KM3_REQUIRE(d.Ingest(Frame(0x141, {0x9C, 21, 0, 8, 0, 0, 1, 0}), 100).ok());
    ts::OfflineDriverTestAccess::SetSequence(d, std::numeric_limits<std::uint64_t>::max() - 1);
    ++now;
    KM3_CHECK(d.Ingest(Frame(0x141, {0x9C, 22, 0, 8, 0, 0, 1, 0}), now).ok());
    driver::DriverSnapshot before{}, after{};
    d.ReadSnapshot(1, before);
    KM3_CHECK_EQ(before.sample_seq, std::numeric_limits<std::uint64_t>::max());
    KM3_CHECK_EQ(before.validity, driver::Validity::Valid);
    ++now;
    KM3_CHECK_EQ(d.Ingest(Frame(0x141, {0x9C, 99, 0, 0, 0, 0, 0, 0}), now).code(),
                 ErrorCode::EDeviceError);
    d.ReadSnapshot(1, after);
    KM3_CHECK_EQ(after.validity, driver::Validity::Fault);
    KM3_CHECK_EQ(after.sample_seq, before.sample_seq);
    KM3_CHECK_EQ(after.measured.temperature_c, before.measured.temperature_c);
    KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
    KM3_CHECK(driver::ValidateSnapshot(after).ok());
    ++now;
    KM3_CHECK_EQ(d.Ingest(Frame(0x141, {0x9A, 22, 0, 0, 0, 0, 0, 0}), now).code(),
                 ErrorCode::EDeviceError);
}
KM3_TEST(rejected_frames_preserve_all_last_good_observations) {
    for (int bad = 0; bad < 9; ++bad) {
        std::uint64_t now = 100;
        ts::OfflineDriver d(Config(), now);
        KM3_REQUIRE(d.Ingest(Frame(0x141, {0x9A, 20, 1, 0, 0, 0, 0, 0}), 99).ok());
        KM3_REQUIRE(d.Ingest(Frame(0x141, {0x9C, 20, 1, 0, 0, 0, 1, 0}), 100).ok());
        driver::DriverSnapshot before{}, after{};
        KM3_REQUIRE(d.ReadSnapshot(1, before).ok());
        auto f = Frame(0x141, {0x9A, 99, 255, 255, 255, 255, 16, 255});
        if (bad == 0)
            f.id++;
        if (bad == 1)
            f.extended = true;
        if (bad == 2)
            f.remote = true;
        if (bad == 3)
            f.fd = true;
        if (bad == 4)
            f.bitrate_switch = true;
        if (bad == 5)
            f.size = 7;
        if (bad == 6)
            f.size = 9;
        if (bad == 7)
            f.bytes[0] = 0x9B;
        if (bad == 8)
            f.bytes[0] = 0xA4;
        KM3_CHECK(!d.Ingest(f, 100));
        KM3_REQUIRE(d.ReadSnapshot(1, after).ok());
        KM3_CHECK_EQ(after.sample_seq, before.sample_seq);
        KM3_CHECK_EQ(after.validity, before.validity);
        KM3_CHECK_EQ(after.sample_mono_us, before.sample_mono_us);
        KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
        KM3_CHECK_EQ(after.measured.temperature_c, before.measured.temperature_c);
        KM3_CHECK_EQ(after.manufacturer_error, before.manufacturer_error);
    }
}
KM3_TEST(all_public_encodings_exclude_every_prohibited_command) {
    ts::Codec c(Config());
    auto check = [](const Result<ts::OfflineFrame>& f) {
        if (!f)
            return;
        for (auto prohibited : {0x19, 0x91, 0x31, 0x32, 0x34, 0x38, 0x95, 0x80, 0x9B})
            KM3_CHECK(f.value().bytes[0] != prohibited);
    };
    for (unsigned value = 0; value <= 255; ++value) {
        check(c.Read(static_cast<ts::ReadKind>(value)));
        check(c.Brake(static_cast<ts::BrakeState>(value)));
        check(c.WritePid(static_cast<ts::Storage>(value), {}));
        for (unsigned spin = 0; spin <= 255; ++spin) {
            check(c.Position(static_cast<ts::PositionMode>(value), 1, 0,
                             static_cast<ts::Spin>(spin)));
            check(c.Position(static_cast<ts::PositionMode>(value), 1, 1,
                             static_cast<ts::Spin>(spin)));
        }
    }
    check(c.Torque(1));
    check(c.Speed(1));
    check(c.Run());
    check(c.Stop());
    check(c.WriteAcceleration(1));
    check(c.WriteZeroOffset(1));
    check(c.SetCurrentZero());
    KM3_CHECK(!c.Position(ts::PositionMode::MultiLimited, 1, 65536, ts::Spin::Clockwise));
    KM3_CHECK(!c.Position(ts::PositionMode::MultiLimited, 1, 72000, ts::Spin::Clockwise));
}
KM3_TEST_MAIN()
