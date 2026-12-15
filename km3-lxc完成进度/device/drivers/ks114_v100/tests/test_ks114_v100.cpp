#include "ks114_v100_driver.hpp"
#include "ks114_v100_registration.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::drivers::ks114_v100;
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
KM3_TEST(no_echo_overrange_and_missing_are_never_zero_distance) {
    const Range range{50, 2000};  // Arbitrary offline interval, no KS114 range claim.
    KM3_CHECK_EQ(Classify(EchoState::Missing, 0, range), driver::Validity::Missing);
    KM3_CHECK_EQ(Classify(EchoState::NoEcho, 0, range), driver::Validity::Fault);
    KM3_CHECK_EQ(Classify(EchoState::OverRange, 0, range), driver::Validity::Fault);
    KM3_CHECK_EQ(Classify(EchoState::Distance, 49, range), driver::Validity::Fault);
    KM3_CHECK_EQ(Classify(EchoState::Distance, 50, range), driver::Validity::Valid);
    KM3_CHECK_EQ(Classify(EchoState::Distance, 2000, range), driver::Validity::Valid);
    KM3_CHECK_EQ(Classify(EchoState::Distance, 2001, range), driver::Validity::Fault);
    KM3_CHECK_EQ(Classify(EchoState::Distance, NAN, range), driver::Validity::Fault);
    KM3_CHECK_EQ(Classify(static_cast<EchoState>(255), 100, range), driver::Validity::Fault);
}
KM3_TEST_MAIN()
