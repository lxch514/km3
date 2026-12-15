#include "test_harness.hpp"
#include "ts5009_36b_protocol.hpp"

#include <cmath>

using namespace km3;
namespace ts = km3::drivers::ts5009_36b;
namespace {
ts::OfflineConfig Config(std::uint8_t node = 1) {
    return {node,    {{1}},       node,       36,    1,       66.0 / 4096.0, 2048,
            7200000, -2147483647, 2147483647, 65535, 1000000, 1000};
}
ts::OfflineFrame Frame(std::uint32_t id, std::array<std::uint8_t, 8> bytes) {
    return {id, false, false, false, 8, bytes};
}
void Golden(const Result<ts::OfflineFrame>& result, std::array<std::uint8_t, 8> expected) {
    KM3_REQUIRE(result.ok());
    KM3_CHECK_EQ(result.value().id, 0x141U);
    KM3_CHECK_EQ(result.value().size, 8);
    KM3_CHECK(!result.value().extended && !result.value().remote && !result.value().fd &&
              !result.value().bitrate_switch);
    KM3_CHECK_EQ(result.value().bytes, expected);
}
}  // namespace

// Literal expected bytes are copied independently from the manufacturer example.
// docs/硬件手册/TS5009-36B/协议/电机命令行相关指令-摘录.md#p1
KM3_TEST(golden_manufacturer_a4_and_correct_axis_units) {
    ts::Codec codec(Config());
    Golden(codec.Position(ts::PositionMode::MultiLimited, 162000, 500, ts::Spin::Clockwise),
           {0xA4, 0, 0xF4, 0x01, 0xD0, 0x78, 0x02, 0});
    KM3_CHECK_EQ(codec.OutputDegreesToAngle(45).value(), 162000);
    KM3_CHECK_EQ(codec.OutputDegreesToAngle(1).value(), 3600);
    KM3_CHECK_EQ(codec.OutputDegreesToAngle(5).value(), 18000);
    // 162000 raw is 1620 motor degrees, not 45 motor degrees.
    KM3_CHECK_EQ(162000 * 0.01, 1620.0);
}

// There are exactly four nonzero 0x9A samples in the source, not five.
// docs/硬件手册/TS5009-36B/协议/电机命令行相关指令-摘录.md#p2
KM3_TEST(golden_four_actual_manufacturer_status1_responses) {
    struct Vector {
        std::uint8_t node;
        std::array<std::uint8_t, 8> bytes;
        int temperature, voltage, current, state, error;
    };
    // 6E 09 is little-endian 0x096E = 2414 centivolts (24.14 V).
    // The task-sheet interpretation 2350 would encode 2E 09, absent from this sample.
    const std::array<Vector, 4> vectors{
        {{1, {0x9A, 0x56, 0x3B, 0x09, 0xCD, 0, 0x30, 0}, 86, 2363, 205, 0x30, 0},
         {1, {0x9A, 0x60, 0x5B, 0x09, 0xD3, 0, 0x30, 0}, 96, 2395, 211, 0x30, 0},
         {2, {0x9A, 0x53, 0x6E, 0x09, 0, 0, 0x10, 0x08}, 83, 2414, 0, 0x10, 8},
         {1, {0x9A, 0x5B, 0x7F, 0x09, 0, 0, 0x10, 0x08}, 91, 2431, 0, 0x10, 8}}};
    for (const auto& v : vectors) {
        ts::Codec codec(Config(v.node));
        auto decoded = codec.DecodeStatus1(Frame(0x140 + v.node, v.bytes));
        KM3_REQUIRE(decoded.ok());
        KM3_CHECK_EQ(decoded.value().temperature_c, v.temperature);
        KM3_CHECK_EQ(decoded.value().voltage_centivolt, v.voltage);
        KM3_CHECK_EQ(decoded.value().current_centiamp, v.current);
        KM3_CHECK_EQ(decoded.value().motor_state, v.state);
        KM3_CHECK_EQ(decoded.value().error, v.error);
        KM3_CHECK_EQ(decoded.value().overtemperature, v.error == 8);
    }
}

// Actual A4 reply is a status2-layout vector; it is not a fifth 0x9A sample.
// docs/硬件手册/TS5009-36B/协议/电机命令行相关指令-摘录.md#p1
KM3_TEST(golden_manufacturer_a4_status_reply) {
    ts::Codec codec(Config());
    const auto decoded =
        codec.DecodeStatus2(Frame(0x141, {0xA4, 0x14, 0xFB, 0xFF, 0x18, 0, 0x55, 0x15}));
    KM3_REQUIRE(decoded.ok());
    KM3_CHECK_EQ(decoded.value().temperature_c, 20);
    KM3_CHECK_EQ(decoded.value().iq_raw, -5);
    KM3_CHECK_EQ(decoded.value().speed_dps, 24);
    KM3_CHECK_EQ(decoded.value().encoder, 5461);
}

// Hand-derived boundary vectors from the seven-byte signed and single-angle layouts.
// docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p17
KM3_TEST(golden_seven_byte_angles_and_single_turn) {
    ts::Codec codec(Config());
    KM3_CHECK_EQ(codec.DecodeMultiAngle(Frame(0x141, {0x92, 0xD0, 0x78, 0x02, 0, 0, 0, 0})).value(),
                 162000);
    KM3_CHECK_EQ(
        codec.DecodeMultiAngle(Frame(0x141, {0x92, 0x30, 0x87, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF}))
            .value(),
        -162000);
    KM3_CHECK_EQ(codec.DecodeMultiAngle(Frame(0x141, {0x92, 0, 0, 0, 0, 0, 0, 0x80})).value(),
                 -36028797018963968LL);
    KM3_CHECK_EQ(
        codec.DecodeMultiAngle(Frame(0x141, {0x92, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F}))
            .value(),
        36028797018963967LL);
    // docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p18
    KM3_CHECK_EQ(
        codec.DecodeSingleAngle(Frame(0x141, {0x94, 0, 0, 0, 0x7F, 0xC6, 0x13, 0})).value(),
        1295999U);
    KM3_CHECK(!codec.DecodeSingleAngle(Frame(0x141, {0x94, 0, 0, 0, 0x80, 0xC6, 0x13, 0})));
}

// docs/硬件手册/TS5009-36B/协议/电机CAN协议说明-V2.35-摘录.md#p8
KM3_TEST(golden_brake_read_release_apply_and_stop) {
    ts::Codec codec(Config());
    Golden(codec.Read(ts::ReadKind::Brake), {0x8C, 0x10, 0, 0, 0, 0, 0, 0});
    Golden(codec.Brake(ts::BrakeState::Released), {0x8C, 1, 0, 0, 0, 0, 0, 0});
    Golden(codec.Brake(ts::BrakeState::Applied), {0x8C, 0, 0, 0, 0, 0, 0, 0});
    Golden(codec.Stop(), {0x81, 0, 0, 0, 0, 0, 0, 0});
    Golden(codec.Run(), {0x88, 0, 0, 0, 0, 0, 0, 0});
    KM3_CHECK_EQ(codec.DecodeBrake(Frame(0x141, {0x8C, 0, 0, 0, 0, 0, 0, 0})).value(),
                 ts::BrakeState::Applied);
    KM3_CHECK_EQ(codec.DecodeBrake(Frame(0x141, {0x8C, 1, 0, 0, 0, 0, 0, 0})).value(),
                 ts::BrakeState::Released);
    KM3_CHECK(!codec.DecodeBrake(Frame(0x141, {0x8C, 0x10, 0, 0, 0, 0, 0, 0})));
}

KM3_TEST_MAIN()
