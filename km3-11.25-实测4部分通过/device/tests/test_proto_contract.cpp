// M1 schema/编解码结构契约：不运行验签、总线或生产路由。
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <google/protobuf/descriptor.h>
#include <google/protobuf/util/json_util.h>
#include "km3.pb.h"
#include "km3/frame.hpp"
#include "test_harness.hpp"

namespace p = km3::protocol;
namespace {
void CheckFields(const google::protobuf::Descriptor* descriptor,
                 std::initializer_list<std::pair<const char*, int>> fields) {
    for (const auto& field : fields) {
        const auto* found = descriptor->FindFieldByName(field.first);
        KM3_REQUIRE(found != nullptr); KM3_CHECK_EQ(found->number(), field.second);
    }
}
p::Command SignedFixture() {
    p::Command c; c.set_command_id("019c0000-0000-7000-8000-000000000001");
    c.set_device_id("offline-fixture-001"); c.set_type(p::CMD_CLIMB);
    (*c.mutable_params())["target_id"] = "climb.main";
    (*c.mutable_params())["speed_mps"] = "0.25";
    (*c.mutable_params())["direction"] = "up";
    c.set_priority(2); c.set_timeout_ms(1000); c.set_ts_us(1793923200123456ULL);
    c.set_signature("AQID");  // 结构 fixture，非有效 DER 签名，不宣称验签通过。
    c.set_command_seq(std::numeric_limits<std::uint64_t>::max());
    c.set_key_id(std::string(64, 'a')); c.set_sig_alg("ECDSA_P256_SHA256_DER");
    c.set_ts("2026-11-06T08:00:00.123456+08:00"); return c;
}
std::string Hex(const std::vector<std::uint8_t>& bytes) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string result;
    for (auto byte : bytes) { result += digits[byte >> 4U]; result += digits[byte & 15U]; }
    return result;
}
}

KM3_TEST(all_legacy_field_numbers_are_preserved) {
    CheckFields(p::FrameHeader::descriptor(), {{"length",1},{"type",2},{"seq_num",3},{"crc16",4}});
    CheckFields(p::Heartbeat::descriptor(), {{"sequence",1}});
    CheckFields(p::Command::descriptor(), {{"command_id",1},{"device_id",2},{"type",3},{"params",4},{"priority",5},{"timeout_ms",6},{"ts_us",7},{"signature",8}});
    CheckFields(p::CommandAck::descriptor(), {{"command_id",1},{"accepted",2},{"error_code",3}});
    CheckFields(p::CommandResult::descriptor(), {{"command_id",1},{"success",2},{"error_code",3},{"message",4},{"data",5}});
    CheckFields(p::StatusReport::descriptor(), {{"device_id",1},{"firmware_version",2},{"mode",3},{"position_mm",4},{"speed_mps",5},{"voltage_24v",6},{"voltage_48v",7},{"battery_percent",8},{"temperature_c",9},{"uptime_s",10}});
    CheckFields(p::ImuData::descriptor(), {{"roll",1},{"pitch",2},{"yaw",3},{"acc_x",4},{"acc_y",5},{"acc_z",6},{"gyro_x",7},{"gyro_y",8},{"gyro_z",9}});
    CheckFields(p::ScalarSample::descriptor(), {{"sensor_id",1},{"value",2},{"quality",3},{"unit",4}});
    CheckFields(p::SensorData::descriptor(), {{"ts_us",1},{"imu",2},{"ultrasonics",3},{"pressures",4},{"analog",5},{"temperature_c",6},{"humidity_pct",7},{"schema_version",15}});
    CheckFields(p::ConfigGet::descriptor(), {{"config_key",1}});
    CheckFields(p::ConfigSet::descriptor(), {{"config_key",1},{"value_json",2}});
    CheckFields(p::ConfigResponse::descriptor(), {{"config_key",1},{"success",2},{"value_json",3},{"error_code",4}});
    CheckFields(p::OtaOffer::descriptor(), {{"deployment_id",1},{"kind",2},{"version",3},{"url",4},{"size",5},{"sha256",6},{"signature",7}});
    CheckFields(p::OtaProgress::descriptor(), {{"deployment_id",1},{"progress",2},{"status",3}});
    CheckFields(p::OtaReport::descriptor(), {{"deployment_id",1},{"status",2},{"error_code",3}});
    CheckFields(p::OtaRollback::descriptor(), {{"target_version",1}});
    CheckFields(p::TunnelOpen::descriptor(), {{"tunnel_id",1},{"target",2},{"protocol_version",3}});
    CheckFields(p::TunnelData::descriptor(), {{"tunnel_id",1},{"payload",2}});
    CheckFields(p::TunnelClose::descriptor(), {{"tunnel_id",1},{"reason",2}});
    CheckFields(p::LogEntry::descriptor(), {{"ts_us",1},{"level",2},{"module",3},{"message",4},{"fields",5}});
    CheckFields(p::LogBatch::descriptor(), {{"entries",1}});
    CheckFields(p::ErrorMessage::descriptor(), {{"error_code",1},{"message",2},{"context",3}});
    CheckFields(p::Message::descriptor(), {{"type",1},{"id",2},{"ts_us",3},{"seq_num",4},{"heartbeat",10},{"command",11},{"command_ack",12},{"command_result",13},{"status",14},{"sensor_data",15},{"config_get",16},{"config_set",17},{"config_response",18},{"ota_offer",19},{"ota_progress",20},{"ota_report",21},{"tunnel_open",22},{"tunnel_data",23},{"tunnel_close",24},{"log_batch",25},{"error",26}});
}
KM3_TEST(signature_extension_numbers_types_and_algorithm_are_frozen) {
    const auto* d = p::Command::descriptor();
    CheckFields(d, {{"command_seq",9},{"key_id",10},{"sig_alg",11},{"ts",12}});
    KM3_CHECK(d->FindFieldByName("command_seq")->type() == google::protobuf::FieldDescriptor::TYPE_UINT64);
    for (const char* name : {"key_id","sig_alg","ts","signature"}) {
        KM3_CHECK(d->FindFieldByName(name)->type() == google::protobuf::FieldDescriptor::TYPE_STRING);
    }
    KM3_CHECK_EQ(p::CMD_CLIMB, 1); KM3_CHECK_EQ(p::CMD_STOP, 2); KM3_CHECK_EQ(p::CMD_SET_POSITION, 3);
    KM3_CHECK_EQ(p::CMD_SET_THRUSTER, 4); KM3_CHECK_EQ(p::CMD_SET_LIFT, 5); KM3_CHECK_EQ(p::CMD_SET_BRUSH, 6);
    KM3_CHECK_EQ(p::CMD_SET_SUCTION, 7); KM3_CHECK_EQ(p::CMD_SET_AIR_KNIFE, 8); KM3_CHECK_EQ(p::CMD_ESTOP, 9);
    KM3_CHECK_EQ(p::CMD_CONFIG_UPDATE, 10); KM3_CHECK_EQ(p::CMD_REBOOT, 30);
    auto c = SignedFixture(); KM3_CHECK_EQ(c.sig_alg(), std::string("ECDSA_P256_SHA256_DER"));
    KM3_CHECK(d->FindFieldByName("params")->is_map());
    KM3_CHECK(d->FindFieldByName("params")->message_type()->FindFieldByName("value")->type() == google::protobuf::FieldDescriptor::TYPE_STRING);
}
KM3_TEST(full_message_roundtrip_preserves_original_timestamp_and_uint64_sequence) {
    p::Message source; source.set_type(p::COMMAND); source.set_id("transport-fixture"); source.set_seq_num(7);
    *source.mutable_command() = SignedFixture();
    const std::string payload = source.SerializeAsString();
    auto frame = km3::EncodeFrame(km3::FrameType::Command, 7,
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    KM3_CHECK_EQ(frame.size(), payload.size() + std::size_t{10});
    auto decoded = km3::DecodeFrame(frame.data() + 4, frame.size() - 4); KM3_REQUIRE(decoded.ok());
    p::Message result; KM3_REQUIRE(result.ParseFromArray(decoded.value().payload.data(), static_cast<int>(decoded.value().payload.size())));
    KM3_CHECK(result.has_command()); KM3_CHECK_EQ(result.command().command_seq(), std::numeric_limits<std::uint64_t>::max());
    KM3_CHECK_EQ(result.command().ts(), source.command().ts()); KM3_CHECK_EQ(result.command().signature(), source.command().signature());
    KM3_CHECK_EQ(result.command().params().at("speed_mps"), std::string("0.25"));
    std::string json; KM3_REQUIRE(google::protobuf::util::MessageToJsonString(result, &json).ok());
    KM3_CHECK(json.find("\"commandSeq\":\"18446744073709551615\"") != std::string::npos);
    p::Message from_json; KM3_REQUIRE(google::protobuf::util::JsonStringToMessage(json, &from_json).ok());
    KM3_CHECK_EQ(from_json.command().command_seq(), source.command().command_seq());
    KM3_CHECK_EQ(from_json.command().ts(), source.command().ts());
    // 官方 ProtoJSON camelCase 仅用于本结构往返；不是 canonical 签名 JSON。
}
KM3_TEST(estop_has_a_complete_signed_command_in_its_own_oneof_branch) {
    CheckFields(p::Estop::descriptor(), {{"command",1}}); CheckFields(p::Message::descriptor(), {{"estop",27}});
    const auto* f = p::Message::descriptor()->FindFieldByName("estop");
    KM3_CHECK(f->containing_oneof() != nullptr);
    p::Message message; message.set_type(p::ESTOP); *message.mutable_estop()->mutable_command() = SignedFixture();
    auto* command = message.mutable_estop()->mutable_command(); command->set_type(p::CMD_ESTOP); command->set_priority(1);
    auto payload = message.SerializeAsString();
    auto wire = km3::EncodeFrame(km3::FrameType::Estop, 2, reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    auto frame = km3::DecodeFrame(wire.data() + 4, wire.size() - 4); KM3_REQUIRE(frame.ok());
    p::Message decoded; KM3_REQUIRE(decoded.ParseFromArray(frame.value().payload.data(), static_cast<int>(frame.value().payload.size())));
    KM3_REQUIRE(decoded.has_estop()); KM3_REQUIRE(decoded.estop().has_command()); KM3_CHECK(!decoded.has_command());
    KM3_CHECK(decoded.estop().command().type() == p::CMD_ESTOP); KM3_CHECK_EQ(decoded.estop().command().priority(), std::uint32_t{1});
    KM3_CHECK_EQ(decoded.estop().command().key_id(), std::string(64, 'a'));
    KM3_CHECK_EQ(decoded.estop().command().ts(), SignedFixture().ts());
    KM3_CHECK_EQ(decoded.estop().command().signature(), SignedFixture().signature());
    // proto3 允许缺少业务必需字段；M2 验签/封装校验必须拒绝，schema 不冒充准入器。
    p::Estop incomplete; KM3_CHECK(!incomplete.has_command());
}
KM3_TEST(existing_ten_byte_golden_frames_are_unchanged) {
    KM3_CHECK_EQ(km3::kFrameHeaderSize, std::size_t{10});
    KM3_CHECK_EQ(Hex(km3::EncodeFrame(km3::FrameType::Heartbeat, 1, nullptr, 0)), std::string("0000000A00010001A3D1"));
    KM3_CHECK_EQ(Hex(km3::EncodeFrame(km3::FrameType::Estop, 2, nullptr, 0)), std::string("0000000A010300028B66"));
    const std::uint8_t bytes[]{0xDE,0xAD,0xBE};
    KM3_CHECK_EQ(Hex(km3::EncodeFrame(km3::FrameType::Command, 3, bytes, 3)), std::string("0000000D0100000381D1DEADBE"));
}
KM3_TEST(result_data_preserves_unknown_separately_from_server_failed_state) {
    p::CommandResult result; result.set_command_id("fixture"); result.set_success(false); result.set_error_code("ECOMMAND_TIMEOUT");
    (*result.mutable_data())["execution_state"] = "unknown"; (*result.mutable_data())["completion_basis"] = "unconfirmed";
    (*result.mutable_data())["target_id"] = "climb.main";
    p::CommandResult decoded; KM3_REQUIRE(decoded.ParseFromString(result.SerializeAsString()));
    KM3_CHECK(!decoded.success()); KM3_CHECK_EQ(decoded.data().at("execution_state"), std::string("unknown"));
    KM3_CHECK_EQ(decoded.data().at("completion_basis"), std::string("unconfirmed"));
    KM3_CHECK(p::CommandResult::descriptor()->FindFieldByName("execution_state") == nullptr); // 单一来源。
}
KM3_TEST(capability_discovery_and_sample_presence_are_explicit) {
    p::StatusReport report; report.set_boot_id("00000001-0000-4000-8000-000000000000");
    report.set_schema_version(1); report.set_sample_seq(1); report.set_sample_mono_us(1000);
    report.set_received_mono_us(1100); report.set_clock_domain("device_monotonic");
    auto* caps = report.mutable_capabilities(); caps->set_protocol_version("1.0"); caps->set_dictionary_version(1);
    auto* target = caps->add_targets(); target->set_target_id("thruster.left"); target->set_kind("mock_thruster");
    target->add_supported_commands(p::CMD_SET_THRUSTER); target->set_available(false); target->set_reason("offline fixture");
    auto* sensor = caps->add_sensors(); sensor->set_sensor_id("fixture.encoder"); sensor->set_per_sample_time(true);
    caps->add_cameras()->set_camera_id("fixture.camera");
    auto* state = report.add_targets(); state->set_target_id("thruster.left"); state->set_validity(p::VALIDITY_MISSING);
    (*state->mutable_target())["output_percent"] = "50"; state->add_valid_fields("target.output_percent");
    p::StatusReport decoded; KM3_REQUIRE(decoded.ParseFromString(report.SerializeAsString()));
    KM3_CHECK_EQ(decoded.capabilities().protocol_version(), std::string("1.0"));
    caps->set_protocol_version("1.1");
    p::StatusReport minor; KM3_REQUIRE(minor.ParseFromString(report.SerializeAsString()));
    KM3_CHECK_EQ(minor.capabilities().protocol_version(), std::string("1.1"));
    KM3_CHECK_EQ(decoded.capabilities().targets_size(), 1); KM3_CHECK_EQ(decoded.capabilities().sensors_size(), 1);
    KM3_CHECK_EQ(decoded.capabilities().cameras_size(), 1); KM3_CHECK(!decoded.capabilities().targets(0).available());
    KM3_CHECK(decoded.targets(0).measured().empty()); KM3_CHECK(decoded.targets(0).validity() == p::VALIDITY_MISSING);
    p::ScalarSample missing; KM3_CHECK(!missing.has_value()); KM3_CHECK(!missing.has_quality());
    KM3_CHECK(missing.validity() == p::VALIDITY_UNKNOWN);
    missing.set_raw_count("-9223372036854775808"); missing.set_has_value(false);
    p::ScalarSample exact; KM3_REQUIRE(exact.ParseFromString(missing.SerializeAsString()));
    KM3_CHECK_EQ(exact.raw_count(), std::string("-9223372036854775808")); KM3_CHECK(!exact.has_value());
}

KM3_TEST(v2_additive_wire_fields_and_enums_are_frozen) {
    KM3_CHECK_EQ(p::CMD_SET_RELAY,12);KM3_CHECK_EQ(p::CMD_ESTOP_CLEAR,11);
    CheckFields(p::CommandAck::descriptor(),{{"message",4}});
    CheckFields(p::TargetCapability::descriptor(),{{"channels",8},{"position_units",9},{"deprecated_brush_channel",10}});
    CheckFields(p::TargetState::descriptor(),{{"timestamp_source",16},{"capture_uncertainty_us",17},{"pressure_reference",18}});
    KM3_CHECK_EQ(p::TS_UNKNOWN,0);KM3_CHECK_EQ(p::TS_DEVICE,1);KM3_CHECK_EQ(p::TS_HOST_RECEIVE,2);
    KM3_CHECK_EQ(p::PRESSURE_UNKNOWN,0);KM3_CHECK_EQ(p::PRESSURE_GAUGE,1);
    KM3_CHECK_EQ(p::PRESSURE_ABSOLUTE,2);KM3_CHECK_EQ(p::PRESSURE_DIFFERENTIAL,3);
    p::TargetCapability cap;
    KM3_CHECK(cap.deprecated_brush_channel_presence_case()==p::TargetCapability::DEPRECATED_BRUSH_CHANNEL_PRESENCE_NOT_SET);
    cap.set_deprecated_brush_channel(23);p::TargetCapability decoded;
    KM3_REQUIRE(decoded.ParseFromString(cap.SerializeAsString()));
    KM3_CHECK(decoded.deprecated_brush_channel_presence_case()==p::TargetCapability::kDeprecatedBrushChannel);
    KM3_CHECK_EQ(decoded.deprecated_brush_channel(),23U);
}
KM3_TEST(clear_blockers_append_field_26_and_roundtrip_without_changing_supported) {
    CheckFields(p::StatusReport::descriptor(),{{"valid_fields",21},{"estop_latched",22},
        {"estop_state_known",23},{"estop_reasons",24},{"estop_clear_supported",25},{"estop_clear_blockers",26}});
    const auto* field=p::StatusReport::descriptor()->FindFieldByName("estop_clear_blockers");
    KM3_CHECK(field->is_repeated());KM3_CHECK(field->type()==google::protobuf::FieldDescriptor::TYPE_STRING);
    p::StatusReport omitted;KM3_REQUIRE(omitted.ParseFromString(""));
    KM3_CHECK(omitted.estop_clear_blockers().empty());
    p::StatusReport report;report.set_estop_clear_supported(true);
    report.add_estop_clear_blockers("lift.extra:no_stop_predicate");
    report.add_estop_clear_blockers("relay.extra:no_stop_predicate");
    p::StatusReport decoded;KM3_REQUIRE(decoded.ParseFromString(report.SerializeAsString()));
    KM3_CHECK(decoded.estop_clear_supported());KM3_REQUIRE(decoded.estop_clear_blockers_size()==2);
    KM3_CHECK_EQ(decoded.estop_clear_blockers(0),std::string("lift.extra:no_stop_predicate"));
    KM3_CHECK_EQ(decoded.estop_clear_blockers(1),std::string("relay.extra:no_stop_predicate"));
}
KM3_TEST_MAIN()
