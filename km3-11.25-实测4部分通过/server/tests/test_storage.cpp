#include "km3/server/storage.hpp"
#include "test_harness.hpp"
#include <chrono>
#include <ctime>
using namespace km3::server;
namespace {
std::int64_t Utc(int year, int month, int day, int hour = 0) {
    std::tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = month - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    return static_cast<std::int64_t>(timegm(&t)) * 1000;
}
bool Bad(const std::string& s) {
    try {
        MigrationBody(s);
        return false;
    } catch (const StorageError&) {
        return true;
    }
}
}  // namespace
KM3_TEST(MigrationOuterTransactionAndFunctionBodies) {
    const auto body = MigrationBody("-- old migration\nBEGIN; CREATE TABLE x(a int); COMMIT;\n");
    KM3_CHECK(body.find("CREATE TABLE") != std::string::npos);
    KM3_CHECK(body.find("COMMIT") == std::string::npos);
    auto function = MigrationBody("BEGIN; CREATE FUNCTION x() RETURNS void AS $fn$ BEGIN PERFORM "
                                  "1; END; $fn$ LANGUAGE plpgsql; COMMIT;");
    KM3_CHECK(function.find("BEGIN PERFORM 1; END;") != std::string::npos);
    KM3_CHECK(!Bad("CREATE TABLE x(a text DEFAULT 'BEGIN; COMMIT;');"));
    KM3_CHECK(!Bad("/* /* nested */ comment */ BEGIN; SELECT $$COMMIT;$$; COMMIT;"));
    KM3_CHECK(Bad("BEGIN; CREATE TABLE x(a int);"));
    KM3_CHECK(Bad("CREATE TABLE x(a int); COMMIT;"));
    KM3_CHECK(Bad("BEGIN; SELECT 1; COMMIT; BEGIN; SELECT 2; COMMIT;"));
    KM3_CHECK(Bad("BEGIN; /* unterminated"));
    KM3_CHECK(Bad("SELECT $body$ unterminated"));
    KM3_CHECK(Bad("START TRANSACTION; SELECT 1; COMMIT;"));
    KM3_CHECK(Bad("BEGIN; COMMIT; ROLLBACK;"));
    KM3_CHECK(!Bad(R"(SELECT E'escaped\'quote';)"));
    KM3_CHECK(Bad(R"(SELECT 'ordinary\'; COMMIT;)"));
}
KM3_TEST(UtcMonthlyPartitionRollover) {
    auto november = MonthlyPartitions(Utc(2026, 11, 30, 23), 2);
    KM3_REQUIRE(november.size() == 3);
    KM3_CHECK_EQ(november[0].name, "sensor_data_2026_11");
    KM3_CHECK_EQ(november[1].name, "sensor_data_2026_12");
    KM3_CHECK_EQ(november[2].name, "sensor_data_2027_01");
    KM3_CHECK_EQ(november[1].to_utc, "2027-01-01T00:00:00+00:00");
    auto december = MonthlyPartitions(Utc(2026, 12, 1), 1);
    KM3_CHECK_EQ(december[0].name, "sensor_data_2026_12");
    auto leap = MonthlyPartitions(Utc(2028, 2, 29), 1);
    KM3_CHECK_EQ(leap[0].to_utc, "2028-03-01T00:00:00+00:00");
}
KM3_TEST(PoolRejectsInvalidAllocationBeforeConnecting) {
    DatabaseConfig config;
    config.max_connections = static_cast<std::size_t>(-1);
    bool rejected = false;
    try {
        DatabasePool pool(config);
    } catch (const StorageError& e) {
        rejected = e.Code() == StorageErrorCode::InvalidInput;
    }
    KM3_CHECK(rejected);
}
KM3_TEST_MAIN()
