#include "km3/core/stop_correlations.hpp"
#include "test_harness.hpp"
KM3_TEST(one_hundred_thousand_unique_stops_without_replies_have_bounded_contexts) {
    km3::core::StopCorrelations<unsigned> routes;
    unsigned lost = 0;
    size_t maximum = 0;
    for (unsigned n = 0; n < 100000; ++n) {
        routes.Insert("request-" + std::to_string(n), "command-" + std::to_string(n), n, n,
                      [&](const auto& entry) {
                          KM3_CHECK(entry.context < n);
                          ++lost;
                      });
        maximum = std::max(maximum, routes.Size());
    }
    KM3_CHECK_EQ(maximum, size_t{256});
    KM3_CHECK_EQ(lost, unsigned{99744});
    routes.Expire(2100000, [&](const auto&) { ++lost; });
    KM3_CHECK_EQ(routes.Size(), size_t{0});
    KM3_CHECK_EQ(lost, unsigned{100000});
}
KM3_TEST(retry_owns_fresh_request_outcome_and_never_consumes_ordinary_route) {
    km3::core::StopCorrelations<unsigned> stops;
    const std::string ordinary_request = "ordinary-request", same_id = "shared-command-id";
    stops.Insert("old-stop", same_id, 1, 1, [](const auto&) {});
    stops.Insert("fresh-stop", same_id, 2, 2, [](const auto&) { KM3_CHECK(false); });
    KM3_CHECK(stops.Find("old-stop") == nullptr);
    KM3_CHECK(stops.Find(ordinary_request) == nullptr);
    KM3_REQUIRE(stops.Find("fresh-stop") != nullptr);
    KM3_CHECK_EQ(stops.Find("fresh-stop")->context, unsigned{2});
    KM3_CHECK_EQ(stops.Size(), size_t{1});
}
KM3_TEST(failed_new_stop_send_cannot_route_an_old_same_id_confirmation) {
    km3::core::StopCorrelations<unsigned> stops;
    stops.Insert("old-request", "same-signed-stop", 1, 1, [](const auto&) {});
    stops.Insert("unrelated-request", "other-stop", 2, 2, [](const auto&) {});
    stops.RetireCommand("same-signed-stop");  // Production does this BEFORE IPC Send.
    // Simulate a failed send: there is deliberately no replacement insertion.
    KM3_CHECK(stops.Find("old-request") == nullptr);
    KM3_CHECK(stops.Find("unrelated-request") != nullptr);
    KM3_CHECK_EQ(stops.Size(), size_t{1});
}
KM3_TEST_MAIN()
