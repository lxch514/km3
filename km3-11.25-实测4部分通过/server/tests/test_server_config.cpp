#include "km3/server/config.hpp"
#include "test_harness.hpp"
#include <cstdio>
#include <fstream>
#include <unistd.h>

using namespace km3::server;
namespace {
bool Reject(const Config& c) {
    try {
        c.Validate();
        return false;
    } catch (const std::exception&) {
        return true;
    }
}
bool LoadReject(const std::string& text) {
    const auto path = "/tmp/km3-server-config-test-" + std::to_string(getpid()) + ".json";
    {
        std::ofstream o(path);
        o << text;
    }
    bool rejected = false;
    try {
        Config::Load(path);
    } catch (const std::exception&) {
        rejected = true;
    }
    std::remove(path.c_str());
    return rejected;
}
}  // namespace
KM3_TEST(ExplicitListenAndBudgets) {
    Config c;
    KM3_CHECK_EQ(c.partition_maintenance_interval_ms, 3600000);
    c.Validate();
    KM3_CHECK_EQ(c.listen, "127.0.0.1");
    c.port = 0;
    KM3_CHECK(!Reject(c));
    c.listen = "172.17.0.1";
    KM3_CHECK(Reject(c));
    c.port = 8080;
    c.partition_maintenance_interval_ms = 999;
    KM3_CHECK(Reject(c));
    c.partition_maintenance_interval_ms = 86400001;
    KM3_CHECK(Reject(c));
    c.partition_maintenance_interval_ms = 1000;
    KM3_CHECK(!Reject(c));
    c.listen = "0.0.0.0";
    KM3_CHECK(Reject(c));
    c.listen = "::";
    KM3_CHECK(Reject(c));
    c.listen = "127.0.0.1";
    c.database.max_connections = 0;
    KM3_CHECK(Reject(c));
    c.database.max_connections = 4;
    c.heartbeat_timeout_ms = c.heartbeat_interval_ms;
    KM3_CHECK(Reject(c));
}
KM3_TEST(RejectUnknownSecretsAndLegacyTls) {
    KM3_CHECK(LoadReject(R"({"server":{"port":65536}})"));
    KM3_CHECK(LoadReject(R"({"server":{"port":-1}})"));
    KM3_CHECK(LoadReject(R"({"server":{"port":1.5}})"));
    KM3_CHECK(LoadReject(R"({"server":{"worker_threads":3}})"));
    KM3_CHECK(LoadReject(R"({"server":{"worker_threads":4294967300}})"));
    KM3_CHECK(LoadReject(R"({"server":{"tls":{"enabled":true}}})"));
    KM3_CHECK(LoadReject(R"({"database":{"postgres":{"password":"should-not-be-stored"}}})"));
    KM3_CHECK(LoadReject(R"({"limits":{"ignored_typo":1}})"));
    KM3_CHECK(LoadReject(R"({"database":{"postgres":{"max_connections":-1}}})"));
    KM3_CHECK(!LoadReject(
        R"({"server":{"listen":"127.0.0.1","tls":{"enabled":false}},"database":{"postgres":{"host":"/var/run/postgresql","password_env":"KM3_DB_PASSWORD"}}})"));
}
KM3_TEST(OrdinaryTimeBoundsConfiguration) {
    Config c;
    KM3_CHECK_EQ(c.timeout_max_ms, 60000U);
    KM3_CHECK_EQ(c.future_skew_ms, 30000U);
    c.timeout_max_ms = 0;
    KM3_CHECK(Reject(c));
    KM3_CHECK(LoadReject(R"({"limits":{"timeout_max_ms":0}})"));
    KM3_CHECK(LoadReject(R"({"limits":{"future_skew_ms":-1}})"));
    KM3_CHECK(LoadReject(R"({"limits":{"timeout_max_ms":4294967296}})"));
    KM3_CHECK(!LoadReject(R"({"limits":{"timeout_max_ms":60000,"future_skew_ms":30000}})"));
    KM3_CHECK(!LoadReject(R"({"limits":{"timeout_max_ms":1,"future_skew_ms":0}})"));
}
KM3_TEST_MAIN()
