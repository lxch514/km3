#include "hydraulic_reference_driver.hpp"
#include "hydraulic_reference_registration.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::drivers::hydraulic_reference;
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
KM3_TEST(signed_decimal_boundaries_and_unknown_units) {
    ConversionConfig config{Unit::Kpa, PressureReference::Gauge, {-40000, 40000}};
    KM3_REQUIRE(DecodeSignedDecimal(65535, 0, config).ok());
    KM3_CHECK_EQ(DecodeSignedDecimal(65535, 0, config).value(), -1.0F);
    KM3_CHECK_EQ(DecodeSignedDecimal(32768, 0, config).value(), -32768.0F);
    KM3_CHECK_EQ(DecodeSignedDecimal(12345, 2, config).value(), 123.45F);
    KM3_CHECK_EQ(DecodeSignedDecimal(10000, 4, config).value(), 1.0F);
    KM3_CHECK(DecodeSignedDecimal(0, 3, config).ok());
    KM3_CHECK_EQ(DecodeSignedDecimal(1, 5, config).code(), ErrorCode::EInvalidConfig);
    config.unit = Unit::Unknown;
    KM3_CHECK(!DecodeSignedDecimal(1, 0, config).ok());
    config.unit = Unit::Kpa;
    config.reference = PressureReference::Unknown;
    KM3_CHECK(!DecodeSignedDecimal(1, 0, config).ok());
    config.reference = PressureReference::Gauge;
    config.range = {-1, 1};
    KM3_CHECK(!DecodeSignedDecimal(2, 0, config).ok());
}
KM3_TEST_MAIN()
