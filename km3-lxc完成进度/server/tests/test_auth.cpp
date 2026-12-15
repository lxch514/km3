#include "km3/server/auth.hpp"
#include "km3/server/device_service.hpp"
#include "test_harness.hpp"
#include <set>
#include <thread>
#include <atomic>
#include <stdexcept>
using namespace km3::server;
KM3_TEST(Argon2idPasswordVerification) {
    const auto encoded = HashPassword("offline-fixture-password");
    KM3_CHECK(encoded.rfind("$argon2id$", 0) == 0);
    KM3_CHECK(VerifyPassword("offline-fixture-password", encoded));
    KM3_CHECK(!VerifyPassword("wrong", encoded));
    KM3_CHECK(!VerifyPassword("offline-fixture-password", "$argon2i$bad"));
    KM3_CHECK(encoded != HashPassword("offline-fixture-password"));
}
KM3_TEST(RandomBearerAndStrictHeader) {
    std::set<std::string> tokens;
    for (int n = 0; n < 50; ++n) tokens.insert(RandomToken());
    KM3_CHECK_EQ(tokens.size(), 50u);
    auto token = *tokens.begin();
    KM3_CHECK_EQ(TokenHash(token).size(), 64u);
    KM3_CHECK(TokenHash(token) != token);
    KM3_CHECK(BearerToken("Bearer " + token).has_value());
    KM3_CHECK(!BearerToken("bearer " + token));
    KM3_CHECK(!BearerToken("Bearer " + token + " "));
    KM3_CHECK(!BearerToken("Bearer " + std::string(64, 'G')));
}
KM3_TEST(OriginalTimestampDeadlineParsing) {
    KM3_CHECK_EQ(*ParseTimestampMs("2026-11-06T08:00:00.123456+08:00"),
                 *ParseTimestampMs("2026-11-06T00:00:00.123Z"));
    KM3_CHECK_EQ(*ParseTimestampMs("2026-11-05t19:00:00.123-05:00"),
                 *ParseTimestampMs("2026-11-06T00:00:00.123Z"));
    KM3_CHECK(!ParseTimestampMs("2026-02-30T00:00:00Z"));
    KM3_CHECK_EQ(*ParseTimestampMs(Timestamp(WallTimeMs())) / 1000, WallTimeMs() / 1000);
}
KM3_TEST(EnvelopeAndHeartbeatValidation) {
    auto valid = Envelope("heartbeat", {{"sequence", std::uint32_t(3)}});
    auto parsed = ParseEnvelope(valid);
    KM3_CHECK(ValidHeartbeat(parsed["payload"]));
    KM3_CHECK(!ValidHeartbeat(nlohmann::json{{"sequence", -1}}));
    KM3_CHECK(!ValidHeartbeat(nlohmann::json{{"sequence", UINT64_MAX}}));
    KM3_CHECK(!ValidHeartbeat(nlohmann::json{{"sequence", 1}, {"fake", true}}));
    bool rejected = false;
    try {
        ParseEnvelope("{\"type\":\"heartbeat\",\"type\":\"hello\"}");
    } catch (const std::exception&) {
        rejected = true;
    }
    KM3_CHECK(rejected);
}
KM3_TEST(MonotonicUsernameBackoffAndCancelledLeases) {
    std::int64_t now = 10000;
    AuthAdmission gate(120, [&] { return now; });
    {
        auto first = gate.Login("alice");
        KM3_REQUIRE(first);
        KM3_CHECK(!gate.Hello());
        KM3_CHECK(!gate.Login("bob"));
        first.Finish(false);
    }
    KM3_CHECK(!gate.Login("alice"));
    now += 999;
    KM3_CHECK(!gate.Login("alice"));
    ++now;
    auto next = gate.Login("alice");
    KM3_REQUIRE(next);
    next.Finish(false);
    now += 1000;
    KM3_CHECK(!gate.Login("alice"));
    now -= 2000;  // Injected clock rollback cannot release a backoff early.
    KM3_CHECK(!gate.Login("alice"));
    now += 3000;
    auto success = gate.Login("alice");
    KM3_REQUIRE(success);
    success.Finish(true);
    KM3_CHECK(bool(gate.Login("alice")));
    try {
        auto cancelled = gate.Hello();
        KM3_REQUIRE(cancelled);
        throw std::runtime_error("synthetic cancellation");
    } catch (const std::runtime_error&) {}
    KM3_CHECK(bool(gate.Hello()));
}
KM3_TEST(ConfiguredGlobalRateAndBoundedExpiringNames) {
    std::int64_t now = 0;
    AuthAdmission gate(2, [&] { return now; }, 2);
    KM3_CHECK(bool(gate.Login("a")));
    KM3_CHECK(bool(gate.Login("b")));
    KM3_CHECK(!gate.Hello());
    now = 30000;
    KM3_CHECK(bool(gate.Hello()));
    now = 60000;
    KM3_CHECK(!gate.Login("c"));
    KM3_CHECK_EQ(gate.UsernameCount(), 2U);
    KM3_CHECK(bool(gate.Login("a")));
    KM3_CHECK(!gate.Login(std::string(129, 'a')));
    now = 960000;
    KM3_CHECK(bool(gate.Login("c")));
    KM3_CHECK_EQ(gate.UsernameCount(), 1U);
    KM3_CHECK(!gate.Login(""));
}
KM3_TEST(AuthenticationConcurrencyIsNonblockingAndLeaseMovesRelease) {
    AuthAdmission gate(120);
    auto held = gate.Hello();
    KM3_REQUIRE(held);
    std::atomic<int> refused{0};
    std::vector<std::thread> threads;
    for (int n = 0; n < 8; ++n)
        threads.emplace_back([&] { if (!gate.Login("synthetic")) ++refused; });
    for (auto& thread : threads) thread.join();
    KM3_CHECK_EQ(refused.load(), 8);
    auto moved = std::move(held);
    KM3_CHECK(!held);
    KM3_CHECK(bool(moved));
    moved = AuthAdmission::Lease{};
    KM3_CHECK(bool(gate.Hello()));
}
KM3_TEST(PublicDummyHashUsesInteractiveArgon2Work) {
    KM3_CHECK(DummyPasswordHash().rfind("$argon2id$v=19$m=65536,t=2,p=1$", 0) == 0);
    KM3_CHECK(VerifyPassword("km3-public-dummy-password-fixture-v1", DummyPasswordHash()));
    KM3_CHECK(!VerifyPassword("wrong-synthetic-password", DummyPasswordHash()));
}
KM3_TEST_MAIN()
