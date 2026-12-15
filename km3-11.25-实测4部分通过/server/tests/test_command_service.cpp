#include "km3/server/command_service.hpp"
#include "km3/server/device_service.hpp"
#include "test_harness.hpp"
using namespace km3::server;
KM3_TEST(ResultUnknownSurvivesCommandState) {
    CommandRecord c;
    c.command_id = "019c0000-0000-7000-8000-000000000001";
    c.status = "failed";
    c.result_json =
        R"({"command_id":"019c0000-0000-7000-8000-000000000001","success":false,"message":"unknown","data":{"execution_state":"unknown","completion_basis":"unconfirmed","raw_detail":"kept"}})";
    auto state = CommandService::State(c);
    KM3_CHECK_EQ(state["status"], "failed");
    KM3_CHECK_EQ(state["result"]["data"]["execution_state"], "unknown");
    KM3_CHECK_EQ(state["result"]["data"]["raw_detail"], "kept");
    KM3_CHECK(ValidDeviceResult(state["result"]));
    auto changed = state["result"];
    changed["success"] = true;
    KM3_CHECK(!ValidDeviceResult(changed));
    changed["data"]["execution_state"] = "confirmed";
    KM3_CHECK(!ValidDeviceResult(changed));
    changed["data"]["completion_basis"] = "write_ack";
    KM3_CHECK(ValidDeviceResult(changed));
}
KM3_TEST(SignatureFieldsDoNotChangeDuringParsing) {
    km3::protocol::SignedCommand command;
    command.message_id = "00000000-0000-4000-8000-000000000001";
    command.message_ts = "2026-11-06T00:00:00Z";
    command.command = {"offline-fixture",
                       "019c0000-0000-7000-8000-000000000001",
                       "climb.set_velocity",
                       {{"speed_mps", "0.2500"}, {"target_id", "mock.climb"}},
                       3,
                       UINT32_MAX,
                       "2026-11-06T08:00:00.123456+08:00",
                       "18446744073709551615",
                       std::string(64, 'a')};
    command.sig = "AQID";
    auto wire = km3::protocol::EncodeCommandEnvelope(command);
    KM3_REQUIRE(wire);
    auto parsed = km3::protocol::ParseCommandEnvelope(wire.value());
    KM3_REQUIRE(parsed);
    KM3_CHECK_EQ(parsed.value().command.command_seq, "18446744073709551615");
    KM3_CHECK_EQ(parsed.value().command.ts, "2026-11-06T08:00:00.123456+08:00");
    KM3_CHECK_EQ(parsed.value().command.params.at("speed_mps"), "0.2500");
}
KM3_TEST_MAIN()
