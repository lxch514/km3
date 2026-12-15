#include "test_harness.hpp"
#include "wtgahrs02a_reference_driver.hpp"
#include "wtgahrs02a_reference_registration.hpp"
using namespace km3;
using namespace km3::drivers::wtgahrs02a_reference;
KM3_TEST(blocked_factory_snapshot_and_no_command_support) {
    Identity identity{23, {}, 100};
    identity.boot_id.bytes[0] = 1;
    Driver driver(identity);
    driver::DriverSnapshot snapshot{};
    KM3_CHECK(driver.ReadSnapshot(23, snapshot).ok());
    KM3_CHECK_EQ(snapshot.validity, driver::Validity::Unsupported);
    KM3_CHECK_EQ(snapshot.sample_seq, 0U);
    KM3_CHECK_EQ(snapshot.timestamp_source, driver::TimestampSource::Unknown);
    KM3_CHECK_EQ(snapshot.pressure_reference, driver::PressureReference::Unknown);
    KM3_CHECK_EQ(snapshot.measured_fields, 0U);
    KM3_CHECK(driver::ValidateSnapshot(snapshot).ok());
    KM3_CHECK_EQ(driver.ReadSnapshot(24, snapshot).code(), ErrorCode::ENotFound);
    KM3_CHECK_EQ(driver.Submit({}).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(driver.RequestStop({}).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(driver.PollResult().code(), ErrorCode::ENotFound);
    const auto registration = Registration();
    KM3_CHECK_EQ(registration.factory.api_version, std::uint32_t{2});
    KM3_CHECK_EQ(registration.factory.api_version, driver::kDriverApiVersion);
    KM3_CHECK(registration.software_only);
    driver::DriverFactoryContext context{};
    KM3_CHECK_EQ(registration.factory.create({}, context).code(), ErrorCode::EInvalidConfig);
}
KM3_TEST(clean_room_attitude_candidate_signed_boundaries) {
    const AttitudeConfig config{{-180, 180}, {-40, 125}, 180.0F / 32768.0F, 0.01F};
    auto reading = DecodeAttitude({16384, 32768, 65535, 2500}, config);
    KM3_REQUIRE(reading.ok());
    KM3_CHECK_EQ(reading.value().angle_deg[0], 90.0F);
    KM3_CHECK_EQ(reading.value().angle_deg[1], -180.0F);
    KM3_CHECK_EQ(reading.value().angle_deg[2], -0.0054931640625F);
    KM3_CHECK_EQ(reading.value().temperature_c, 25.0F);
    KM3_CHECK_EQ(DecodeAttitude({0, 0, 0, 65535}, config).value().temperature_c, -0.01F);
    KM3_CHECK(!DecodeAttitude({0, 0, 0}, config).ok());
    KM3_CHECK(!DecodeAttitude({0, 0, 0, 13000}, config).ok());
    KM3_CHECK(
        !DecodeAttitude({16384, 0, 0, 2500}, {{-45, 45}, {-40, 125}, 180.0F / 32768.0F, 0.01F})
             .ok());
}
KM3_TEST(explicit_attitude_scales_and_invalid_scale_rejection) {
    AttitudeConfig config{{-180, 180}, {-40, 125}, 0.01F, 0.02F};
    auto scaled = DecodeAttitude({1000, 0, 0, 1000}, config);
    KM3_REQUIRE(scaled.ok());
    KM3_CHECK_EQ(scaled.value().angle_deg[0], 10.0F);
    KM3_CHECK_EQ(scaled.value().temperature_c, 20.0F);
    for (float scale : {0.0F, -1.0F, NAN, INFINITY}) {
        config.angle_deg_per_count = scale;
        KM3_CHECK_EQ(DecodeAttitude({0, 0, 0, 0}, config).code(), ErrorCode::EInvalidConfig);
        config.angle_deg_per_count = 0.01F;
        config.temperature_c_per_count = scale;
        KM3_CHECK_EQ(DecodeAttitude({0, 0, 0, 0}, config).code(), ErrorCode::EInvalidConfig);
        config.temperature_c_per_count = 0.02F;
    }
}
KM3_TEST_MAIN()
