/**
 * @file    test_x6_plus.cpp
 * @brief   推进风扇 ESC 驱动离线测试：编解码、左右不串路、边界值、非法帧、停止语义、反馈确认
 *
 * @note
 *   - 全部用例只验证软件逻辑；虚拟 CAN 不产生任何物理证据，不能替代实机验收。
 *   - 用例按任务书步骤 4 的十类要求组织。
 */
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "bus_issuer.hpp"
#include "km3/config.hpp"
#include "test_harness.hpp"
#include "x6_plus_driver.hpp"
#include "x6_plus_registration.hpp"

namespace {

using km3::CanFrame;
using km3::DriverInstance;
using km3::driver::CommandTicket;
using km3::driver::CompletionBasis;
using km3::driver::DriverCommand;
using km3::driver::DriverFactoryContext;
using km3::driver::DriverInstanceConfig;
using km3::driver::DriverModelRegistration;
using km3::driver::DriverSnapshot;
using km3::driver::Operation;
using km3::driver::PayloadKind;
using km3::driver::Phase;
using km3::driver::ResultEvent;
using km3::driver::StopReason;
using km3::driver::StopRequest;
using km3::driver::Validity;
using km3::drivers::x6_plus::EncodeRawCommand;
using km3::drivers::x6_plus::kMsgStatus1;
using km3::drivers::x6_plus::kMsgStatus2;
using km3::drivers::x6_plus::kMsgStatus3;
using km3::drivers::x6_plus::kMsgThrReadyControl;
using km3::drivers::x6_plus::kThrottleMax;
using km3::drivers::x6_plus::PackThrottle;
using km3::drivers::x6_plus::PercentToRaw;
using km3::drivers::x6_plus::PropulsionFanDriver;
using km3::drivers::x6_plus::TailByte;
using km3::drivers::x6_plus::UnpackThrottle;

constexpr std::uint8_t kLeftNode = 0x01;
constexpr std::uint8_t kRightNode = 0x02;
constexpr std::uint32_t kLeftAddress = (1U << 8U) | kLeftNode;
constexpr std::uint32_t kRightAddress = (2U << 8U) | kRightNode;

/** 百分比经 0..8191 往返后的比较容差：一个量化步约 0.0122% */
bool Near(float left, float right) {
    return std::fabs(left - right) < 0.02F;
}

class FakeCan final : public km3::ICanDevice {
public:
    const std::string& LogicalName() const noexcept override { return name_; }
    km3::Status Open() noexcept override { return km3::Status::Ok(); }
    km3::Status Close() noexcept override { return km3::Status::Ok(); }
    bool IsOpen() const noexcept override { return true; }
    km3::DeviceStatus StatusOf() const override { return {}; }
    km3::CanBackend Backend() const noexcept override { return km3::CanBackend::SocketCan; }
    km3::CanCapabilities Capabilities() const override { return {}; }
    km3::Result<CanFrame> Receive(int) override {
        return km3::Result<CanFrame>::Err(km3::ErrorCode::ECommandTimeout);
    }
    km3::Status SetFilters(const std::vector<km3::CanFilter>& value) override {
        filters = value;
        return km3::Status::Ok();
    }
    km3::CanBusStats Stats() const override { return {}; }
    km3::Status RecoverFromBusOff() override { return km3::Status::Ok(); }

    km3::Status Send(const CanFrame& frame) noexcept override {
        if (fail_send) {
            return km3::Status(km3::ErrorCode::EDeviceOffline);
        }
        last = frame;
        ++sent;
        return km3::Status::Ok();
    }

    std::string name_{"can-test"};
    bool fail_send = false;
    int sent = 0;
    CanFrame last{};
    std::vector<km3::CanFilter> filters;
};

struct Bench {
    Bench(std::uint16_t instance_id, std::uint32_t address, CompletionBasis basis,
          const char* bus = "can-test")
        : now(1000000) {
        config.instance_id = instance_id;
        config.runtime_id = "thruster.test";
        config.inventory_id = "km3.test.thruster";
        config.model = "x6_plus";
        config.bus = bus;
        config.address = address;
        config.limits.max_percent = 100.0F;
        config.limits.max_climb_speed_mps = 1.0F;
        config.limits_present = true;
        config.stop_policy_approved = true;
        config.max_age_ms = 200;
        config.completion_basis = basis;
        for (std::size_t i = 0; i < sizeof(boot.bytes); ++i) {
            boot.bytes[i] = static_cast<std::uint8_t>(i + 1U);
        }
        context.config = &config;
        context.boot_id = boot;
        context.can = &can;
        context.rs485 = nullptr;
        context.now_mono_us = &now;
    }

    ~Bench() {
        if (driver != nullptr) {
            registration.factory.destroy(driver);
        }
    }

    Bench(const Bench&) = delete;
    Bench& operator=(const Bench&) = delete;

    bool Create() {
        request = DriverInstanceConfig{config.instance_id, config.runtime_id.c_str(),
                                       config.model.c_str(), config.bus.c_str(), config.address};
        auto created = registration.factory.create(request, context);
        if (!created.ok()) {
            return false;
        }
        driver = created.value();
        return true;
    }

    PropulsionFanDriver& Driver() { return static_cast<PropulsionFanDriver&>(*driver); }

    DriverSnapshot Snapshot() {
        DriverSnapshot snapshot{};
        if (driver == nullptr) {
            return snapshot;
        }
        driver->ReadSnapshot(config.instance_id, snapshot);
        return snapshot;
    }

    std::vector<ResultEvent> Drain() {
        std::vector<ResultEvent> events;
        if (driver == nullptr) {
            return events;
        }
        for (;;) {
            auto event = driver->PollResult();
            if (!event.ok()) {
                break;
            }
            events.push_back(event.value());
        }
        return events;
    }

    km3::Result<CommandTicket> SubmitPercent(float percent) {
        return SubmitPercentWith(percent, now + 500000);
    }

    /** 指定截止时刻的下发：上层按固定周期重下同一目标时，截止时刻不变，驱动应按"保持"处理 */
    km3::Result<CommandTicket> SubmitPercentWith(float percent, std::uint64_t deadline) {
        DriverCommand command{};
        command.instance_id = config.instance_id;
        command.operation = Operation::SetThrusterPercent;
        command.deadline_mono_us = deadline;
        // channel 与 raw_throttle 在百分比命令里必须为零，写全是为了不留隐式补零
        command.payload = {PayloadKind::Percent, percent, 0.0F, km3::driver::Direction::Up, false,
                           0, 0};
        return driver->Submit(command);
    }

    km3::Result<CommandTicket> Stop() {
        StopRequest request_stop{};
        request_stop.instance_id = config.instance_id;
        request_stop.reason = StopReason::Emergency;
        request_stop.deadline_mono_us = now + 500000;
        return driver->RequestStop(request_stop);
    }

    void Inject(const CanFrame& frame) { Driver().OnFrame(frame); }

    /** 整机一轮：Tick 只补帧额，PollResult 才推进总线（本驱动唯一的 I/O 点） */
    void TickRound(std::uint64_t now_us) {
        now = now_us;
        Driver().Tick(now_us);
        (void)Driver().PollResult();
    }

    DriverInstance config{};
    km3::driver::BootId boot{};
    FakeCan can;
    std::uint64_t now = 0;
    DriverFactoryContext context{};
    DriverInstanceConfig request{};
    DriverModelRegistration registration{km3::drivers::x6_plus::Registration()};
    km3::driver::IDriver* driver = nullptr;
};

CanFrame MakeFrame(std::uint16_t type, std::uint8_t node_id, std::uint8_t dlc) {
    CanFrame frame{};
    frame.extended = true;
    frame.id = (static_cast<std::uint32_t>(type) << 8U) | static_cast<std::uint32_t>(node_id);
    frame.dlc = dlc;
    return frame;
}

void PutLe16(CanFrame& frame, std::size_t offset, std::uint16_t value) {
    frame.data[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    frame.data[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

CanFrame MakeStatus1(std::uint8_t node_id, std::uint16_t rpm, std::uint16_t pwm,
                     std::uint16_t status) {
    CanFrame frame = MakeFrame(kMsgStatus1, node_id, 7);
    PutLe16(frame, 0, rpm);
    PutLe16(frame, 2, pwm);
    PutLe16(frame, 4, status);
    frame.data[6] = 0xC0;
    return frame;
}

CanFrame MakeStatus2(std::uint8_t node_id, std::uint16_t voltage_0_1v, std::uint16_t current_0_1a,
                     std::uint8_t temperature_c) {
    CanFrame frame = MakeFrame(kMsgStatus2, node_id, 6);
    PutLe16(frame, 0, voltage_0_1v);
    PutLe16(frame, 2, current_0_1a);
    frame.data[4] = temperature_c;
    frame.data[5] = 0xC0;
    return frame;
}

CanFrame MakeStatus3(std::uint8_t node_id, std::uint8_t mos_c, std::uint8_t cap_c,
                     std::uint8_t motor_c) {
    CanFrame frame = MakeFrame(kMsgStatus3, node_id, 8);
    frame.data[0] = mos_c;
    frame.data[1] = cap_c;
    frame.data[2] = motor_c;
    frame.data[7] = 0xC0;
    return frame;
}

std::vector<std::uint16_t> LastChannels(const FakeCan& can) {
    std::vector<std::uint16_t> channels(4, 0);
    UnpackThrottle(can.last.data.data(), channels.data());
    return channels;
}

}  // namespace

/* ==== 1. 字节向量：与手册 P19 示例交叉核对 ==== */

KM3_TEST(pack_golden_vector_matches_manual) {
    const std::uint16_t channels[4] = {1000, 1000, 1000, 1000};
    std::uint8_t packed[7] = {};
    PackThrottle(channels, packed);
    const std::uint8_t expected[7] = {0xE8, 0x0F, 0xA0, 0x3E, 0x80, 0xFA, 0x03};
    for (std::size_t i = 0; i < 7; ++i) {
        KM3_CHECK_EQ(packed[i], expected[i]);
    }
}

KM3_TEST(raw_command_id_tail_and_packing_roundtrip) {
    const std::uint16_t channels[4] = {0, 1, 4096, kThrottleMax};
    const auto frame = EncodeRawCommand(0x64, 0, channels);
    KM3_CHECK_EQ(frame.id, 0x004E8464U);
    KM3_CHECK_EQ(frame.size, 8);
    KM3_CHECK_EQ(frame.data[7], 0xC0);
    KM3_CHECK_EQ(TailByte(0x1F), 0xDF);

    std::uint16_t back[4] = {};
    UnpackThrottle(frame.data, back);
    for (std::size_t i = 0; i < 4; ++i) {
        KM3_CHECK_EQ(back[i], channels[i]);
    }
}

/* ==== 2. 左右通道映射不串路 ==== */

KM3_TEST(direct_path_drives_the_whole_group_in_one_frame) {
    Bench left(11, kLeftAddress, CompletionBasis::WriteAck, "bus-pair");
    Bench right(12, kRightAddress, CompletionBasis::WriteAck, "bus-pair");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());
    KM3_CHECK_EQ(left.Driver().ChannelIndex(), 0);
    KM3_CHECK_EQ(right.Driver().ChannelIndex(), 1);

    // 直发路径也只认整组：一帧就是广播帧，只改自己那一路等于让另一台按旧值继续转。
    // 未装桨的 CH3/CH4 不参与本组，保持原值（这里就是 0）。
    KM3_REQUIRE(left.SubmitPercent(50.0F).ok());
    auto channels = LastChannels(left.can);
    KM3_CHECK_EQ(channels[0], PercentToRaw(50.0F));
    KM3_CHECK_EQ(channels[1], PercentToRaw(50.0F));
    KM3_CHECK_EQ(channels[2], 0U);
    KM3_CHECK_EQ(channels[3], 0U);

    // 从另一侧下发，同样作用于整组，不留一侧还在 50%
    KM3_REQUIRE(right.SubmitPercent(30.0F).ok());
    channels = LastChannels(right.can);
    KM3_CHECK_EQ(channels[0], PercentToRaw(30.0F));
    KM3_CHECK_EQ(channels[1], PercentToRaw(30.0F));

    // v2 的快照规则：没有样本（sample_seq==0）时不携带 target 有效位，
    // 所以先各收一帧 MSG1 再读目标值。两侧报的是同一个整组目标。
    left.Inject(MakeStatus1(kLeftNode, 5200, PercentToRaw(30.0F), 0));
    right.Inject(MakeStatus1(kRightNode, 5200, PercentToRaw(30.0F), 0));
    KM3_CHECK(Near(left.Snapshot().target.percent, 30.0F));
    KM3_CHECK(Near(right.Snapshot().target.percent, 30.0F));
}

/* ==== 3. 百分比边界与非法值 ==== */

KM3_TEST(percent_bounds_and_invalid_values) {
    Bench bench(21, kLeftAddress, CompletionBasis::Unconfirmed, "bus-bounds");
    bench.config.limits.max_percent = 80.0F;
    KM3_REQUIRE(bench.Create());

    KM3_CHECK(bench.SubmitPercent(0.0F).ok());
    KM3_CHECK(bench.SubmitPercent(80.0F).ok());
    KM3_CHECK_EQ(bench.SubmitPercent(-1.0F).code(), km3::ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(bench.SubmitPercent(80.5F).code(), km3::ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(bench.SubmitPercent(101.0F).code(), km3::ErrorCode::EInvalidRequest);

    const float nan_value = std::numeric_limits<float>::quiet_NaN();
    const float inf_value = std::numeric_limits<float>::infinity();
    KM3_CHECK_EQ(bench.SubmitPercent(nan_value).code(), km3::ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(bench.SubmitPercent(inf_value).code(), km3::ErrorCode::EInvalidRequest);
    KM3_CHECK_EQ(bench.SubmitPercent(-inf_value).code(), km3::ErrorCode::EInvalidRequest);

    // 端点映射不得被截断成 8190 或 1
    KM3_CHECK_EQ(PercentToRaw(100.0F), kThrottleMax);
    KM3_CHECK_EQ(PercentToRaw(0.0F), 0);
}

/* ==== 4. 非法帧、未知来源与长度错误 ==== */

KM3_TEST(rejects_malformed_and_foreign_frames) {
    Bench bench(31, kLeftAddress, CompletionBasis::Unconfirmed, "bus-frames");
    KM3_REQUIRE(bench.Create());
    const std::uint32_t before = bench.Driver().RejectedFrames();

    CanFrame standard = MakeStatus1(kLeftNode, 100, 0, 0);
    standard.extended = false;
    bench.Inject(standard);

    bench.Inject(MakeStatus1(kRightNode, 100, 0, 0));
    bench.Inject(MakeFrame(kMsgThrReadyControl, kLeftNode, 2));

    CanFrame bad_dlc = MakeStatus1(kLeftNode, 100, 0, 0);
    bad_dlc.dlc = 8;
    bench.Inject(bad_dlc);

    CanFrame bad_tail = MakeStatus1(kLeftNode, 100, 0, 0);
    bad_tail.data[6] = 0x00;
    bench.Inject(bad_tail);

    CanFrame overshoot = MakeStatus1(kLeftNode, 100, 0, 0);
    overshoot.data[2] = 0x00;
    overshoot.data[3] = 0x20;
    bench.Inject(overshoot);

    KM3_CHECK(bench.Driver().RejectedFrames() >= before + 6U);
    const auto snapshot = bench.Snapshot();
    KM3_CHECK_EQ(snapshot.validity, Validity::Missing);
    KM3_CHECK_EQ(snapshot.sample_seq, std::uint64_t{0});
}

/* ==== 5. 遥测解码、validity 与 freshness ==== */

KM3_TEST(status_frames_decode_and_flag_fault) {
    Bench bench(41, kLeftAddress, CompletionBasis::Unconfirmed, "bus-tel");
    KM3_REQUIRE(bench.Create());
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Missing);

    bench.Inject(MakeStatus1(kLeftNode, 5200, PercentToRaw(40.0F), 0));
    auto snapshot = bench.Snapshot();
    KM3_CHECK_EQ(snapshot.validity, Validity::Valid);
    KM3_CHECK_EQ(snapshot.sample_seq, std::uint64_t{1});
    KM3_CHECK(Near(snapshot.measured.percent, 40.0F));
    KM3_CHECK(snapshot.has_manufacturer_error);
    KM3_CHECK_EQ(snapshot.manufacturer_error, 0U);

    bench.Inject(MakeStatus2(kLeftNode, 252, 184, 41));
    bench.Inject(MakeStatus3(kLeftNode, 55, 44, 33));
    snapshot = bench.Snapshot();
    KM3_CHECK(Near(snapshot.measured.current_a, 18.4F));
    KM3_CHECK(Near(snapshot.measured.temperature_c, 41.0F));
    KM3_CHECK((snapshot.measured_fields &
               km3::driver::FieldMask(km3::driver::ValueField::CurrentA)) != 0U);
    // MSG2/MSG3 各自也是样本，样本序号随每条遥测帧递增。
    KM3_CHECK_EQ(snapshot.sample_seq, std::uint64_t{3});

    bench.Inject(MakeStatus1(kLeftNode, 0, 0, km3::drivers::x6_plus::kStatusMosOverTemp));
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Fault);

    // 故障消失后回到有效，再让数据过期以验证显式降级
    bench.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Valid);
    bench.now += 1000000;
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Stale);
}

/* 只发 MSG2 的 ESC：温流仍必须可见，否则整机看不到电调温度 */
KM3_TEST(status2_only_telemetry_is_still_a_sample) {
    Bench bench(42, kLeftAddress, CompletionBasis::WriteAck, "bus-msg2");
    KM3_REQUIRE(bench.Create());

    bench.Inject(MakeStatus2(kLeftNode, 475, 0, 27));
    const auto snapshot = bench.Snapshot();
    KM3_CHECK(km3::driver::ValidateSnapshot(snapshot).ok());
    KM3_CHECK(snapshot.sample_seq != 0U);
    KM3_CHECK_EQ(snapshot.validity, Validity::Valid);
    KM3_CHECK(Near(snapshot.measured.temperature_c, 27.0F));
    KM3_CHECK(Near(snapshot.measured.current_a, 0.0F));
    // 没有 MSG1 就没有转速/实测油门，也没有厂家状态字
    KM3_CHECK_EQ(
        snapshot.measured_fields & km3::driver::FieldMask(km3::driver::ValueField::Percent), 0U);
    KM3_CHECK(!snapshot.has_manufacturer_error);
}

/* ==== 6. 提交、无传输与确认语义 ==== */

KM3_TEST(send_failure_is_reported_and_not_confirmed) {
    Bench bench(51, kLeftAddress, CompletionBasis::WriteAck, "bus-sendfail");
    KM3_REQUIRE(bench.Create());
    bench.can.fail_send = true;
    const auto result = bench.SubmitPercent(20.0F);
    KM3_CHECK(!result.ok());
    KM3_CHECK_EQ(result.code(), km3::ErrorCode::EDeviceOffline);
    for (const auto& event : bench.Drain()) {
        KM3_CHECK(event.phase != Phase::Confirmed);
    }
}

KM3_TEST(write_ack_confirms_immediately) {
    Bench bench(52, kLeftAddress, CompletionBasis::WriteAck, "bus-writeack");
    KM3_REQUIRE(bench.Create());
    const auto result = bench.SubmitPercent(20.0F);
    KM3_REQUIRE(result.ok());
    const auto events = bench.Drain();
    KM3_REQUIRE(events.size() == 2U);
    KM3_CHECK_EQ(events[0].phase, Phase::Sent);
    KM3_CHECK_EQ(events[1].phase, Phase::Confirmed);
    KM3_CHECK_EQ(events[1].completion_basis, CompletionBasis::WriteAck);
    KM3_CHECK_EQ(events[1].ticket, result.value());
}

KM3_TEST(feedback_confirms_only_after_esc_reports_target) {
    Bench bench(53, kLeftAddress, CompletionBasis::FeedbackReached, "bus-feedback");
    KM3_REQUIRE(bench.Create());
    const std::uint16_t target = PercentToRaw(60.0F);
    const auto result = bench.SubmitPercent(60.0F);
    KM3_REQUIRE(result.ok());

    auto events = bench.Drain();
    KM3_REQUIRE(events.size() == 1U);
    KM3_CHECK_EQ(events[0].phase, Phase::Sent);

    // ESC 仍报 0 油门：发送成功不等于已执行，不得确认
    bench.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
    KM3_CHECK(bench.Drain().empty());

    bench.Inject(MakeStatus1(kLeftNode, 5100, target, 0));
    events = bench.Drain();
    KM3_REQUIRE(events.size() == 1U);
    KM3_CHECK_EQ(events[0].phase, Phase::Confirmed);
    KM3_CHECK_EQ(events[0].completion_basis, CompletionBasis::FeedbackReached);
    KM3_CHECK_EQ(events[0].ticket, result.value());
}

/* ==== 7. 停止语义：单侧请求即整组归零，不使用广播失能 ==== */

KM3_TEST(stop_from_one_side_zeroes_whole_frame) {
    Bench left(61, kLeftAddress, CompletionBasis::WriteAck, "bus-stop");
    Bench right(62, kRightAddress, CompletionBasis::WriteAck, "bus-stop");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());
    KM3_REQUIRE(left.SubmitPercent(45.0F).ok());
    KM3_REQUIRE(right.SubmitPercent(35.0F).ok());

    // 成对的推进单元不存在"只停一台"：一帧本来就是广播帧，两侧必须一起归零
    const auto stop = left.Stop();
    KM3_REQUIRE(stop.ok());
    const auto channels = LastChannels(left.can);
    KM3_CHECK_EQ(channels[0], 0);
    KM3_CHECK_EQ(channels[1], 0);
    // 关掉的只是通道值，帧 ID 仍是 RawCommand，绝不出现 Ready=0x55
    KM3_CHECK_EQ(left.can.last.id, 0x004E8464U);
    // 对侧快照跟着报零：不能出现"一边说停了、一边还在报 35%"
    left.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
    right.Inject(MakeStatus1(kRightNode, 0, 0, 0));
    KM3_CHECK(Near(right.Snapshot().target.percent, 0.0F));
}

KM3_TEST(repeated_stop_returns_same_ticket_until_confirmed) {
    Bench bench(64, kLeftAddress, CompletionBasis::FeedbackReached, "bus-stop2");
    KM3_REQUIRE(bench.Create());
    const auto first = bench.Stop();
    KM3_REQUIRE(first.ok());
    const auto second = bench.Stop();
    KM3_REQUIRE(second.ok());
    KM3_CHECK_EQ(second.value(), first.value());
    KM3_CHECK_EQ(bench.can.sent, 1);

    bench.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
    const auto events = bench.Drain();
    KM3_REQUIRE(events.size() == 2U);
    KM3_CHECK_EQ(events[1].phase, Phase::Confirmed);

    // 确认之后再次停机必须是新的票据
    const auto third = bench.Stop();
    KM3_REQUIRE(third.ok());
    KM3_CHECK(third.value() != first.value());
}

KM3_TEST(stop_requires_approved_policy) {
    Bench bench(63, kLeftAddress, CompletionBasis::WriteAck, "bus-nostop");
    bench.config.stop_policy_approved = false;
    KM3_REQUIRE(bench.Create());
    KM3_CHECK_EQ(bench.Stop().code(), km3::ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(bench.can.sent, 0);
}

/* ==== 8. 不自动使能、不自动开风扇、过滤器正确 ==== */

KM3_TEST(construction_sends_no_frame) {
    Bench bench(71, kLeftAddress, CompletionBasis::WriteAck, "bus-quiet");
    KM3_REQUIRE(bench.Create());
    KM3_CHECK_EQ(bench.can.sent, 0);
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Missing);

    const auto filters = bench.Driver().Filters();
    KM3_REQUIRE(filters.size() == 3U);
    KM3_CHECK_EQ(filters[0].id, (static_cast<std::uint32_t>(kMsgStatus1) << 8U) |
                                    static_cast<std::uint32_t>(kLeftNode));
    KM3_CHECK_EQ(filters[0].mask, 0x00FFFF7FU);
}

/* ==== 8.5 现场故障回归：ESC 卡死后以约 3000fps 重发恒定遥测 ==== */

KM3_TEST(constant_telemetry_flood_marks_fault) {
    Bench bench(72, kLeftAddress, CompletionBasis::Unconfirmed, "bus-flood");
    KM3_REQUIRE(bench.Create());

    // 3000fps ≈ 333us 一帧，载荷完全不变（固件卡死的特征）
    const CanFrame frozen = MakeStatus1(kLeftNode, 5200, PercentToRaw(40.0F), 0);
    for (int i = 0; i < 60; ++i) {
        bench.Inject(frozen);
        bench.now += 333;
    }
    KM3_CHECK(bench.Driver().IsTelemetryFrozen());
    KM3_CHECK(bench.Driver().FrozenFrames() > 0U);
    KM3_CHECK_EQ(bench.Driver().RejectedFrames(), 0U);

    auto snapshot = bench.Snapshot();
    // 帧还在来，但不能再被当成健康数据
    KM3_CHECK_EQ(snapshot.validity, Validity::Fault);
    KM3_CHECK(snapshot.has_quality);
    KM3_CHECK_EQ(snapshot.quality, std::uint8_t{0});
    const std::uint64_t frozen_sample_us = snapshot.sample_mono_us;
    KM3_CHECK(frozen_sample_us > 0U);

    // 继续以 3000fps 灌 1 秒：有效样本时刻不得推进，否则上层永远看不到过期
    for (int i = 0; i < 100; ++i) {
        bench.Inject(frozen);
        bench.now += 333;
    }
    snapshot = bench.Snapshot();
    KM3_CHECK_EQ(snapshot.sample_mono_us, frozen_sample_us);
    KM3_CHECK_EQ(snapshot.validity, Validity::Fault);
}

KM3_TEST(steady_state_at_normal_rate_is_not_mistaken_for_frozen) {
    Bench bench(73, kLeftAddress, CompletionBasis::Unconfirmed, "bus-steady");
    KM3_REQUIRE(bench.Create());

    // 稳态恒定转速下油门与转速本来就不变，按 10Hz 正常上报不得判成卡死
    const CanFrame steady = MakeStatus1(kLeftNode, 5200, PercentToRaw(40.0F), 0);
    for (int i = 0; i < 100; ++i) {
        bench.Inject(steady);
        bench.now += 100000;
    }
    KM3_CHECK(!bench.Driver().IsTelemetryFrozen());
    KM3_CHECK_EQ(bench.Driver().FrozenFrames(), 0U);
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Valid);
}

KM3_TEST(legal_max_report_rate_is_not_frozen) {
    Bench bench(77, kLeftAddress, CompletionBasis::Unconfirmed, "bus-maxrate");
    KM3_REQUIRE(bench.Create());

    // 手册允许把上报频率设到 250Hz（4ms）；合法最高速率下载荷恒定属于正常，不得误判
    const CanFrame fast = MakeStatus1(kLeftNode, 5200, PercentToRaw(40.0F), 0);
    for (int i = 0; i < 200; ++i) {
        bench.Inject(fast);
        bench.now += 4000;
    }
    KM3_CHECK(!bench.Driver().IsTelemetryFrozen());
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Valid);
}

KM3_TEST(frozen_telemetry_recovers_after_rate_returns_to_normal) {
    Bench bench(74, kLeftAddress, CompletionBasis::Unconfirmed, "bus-recover");
    KM3_REQUIRE(bench.Create());

    const CanFrame frozen = MakeStatus1(kLeftNode, 5200, PercentToRaw(40.0F), 0);
    for (int i = 0; i < 60; ++i) {
        bench.Inject(frozen);
        bench.now += 333;
    }
    KM3_REQUIRE(bench.Driver().IsTelemetryFrozen());

    // 帧率回到 10Hz 且载荷推进：撤销冻结判定
    bench.now += 100000;
    bench.Inject(MakeStatus1(kLeftNode, 5300, PercentToRaw(42.0F), 0));
    KM3_CHECK(!bench.Driver().IsTelemetryFrozen());
    const auto snapshot = bench.Snapshot();
    KM3_CHECK_EQ(snapshot.validity, Validity::Valid);
    KM3_CHECK(!(snapshot.has_quality && snapshot.quality == 0U));
}

KM3_TEST(same_target_holds_only_within_one_command) {
    Bench bench(75, kLeftAddress, CompletionBasis::WriteAck, "bus-hold");
    KM3_REQUIRE(bench.Create());

    const auto first = bench.SubmitPercent(40.0F);
    KM3_REQUIRE(first.ok());
    KM3_CHECK_EQ(bench.Drain().size(), 2U);
    const auto sent_before = bench.can.sent;

    // 同一条命令的重复投递（同一截止时刻）算保持：照发帧，不产生新票据与新事件
    for (int i = 0; i < 8; ++i) {
        const auto held = bench.SubmitPercent(40.0F);
        KM3_REQUIRE(held.ok());
        KM3_CHECK_EQ(held.value(), first.value());
    }
    KM3_CHECK(bench.Drain().empty());
    KM3_CHECK_EQ(bench.can.sent, sent_before + 8);

    // 同油门、新截止时刻＝新授权的业务命令：必须拿自己的票据和自己的终态，
    // 不能把上一张已经结清的票还回去（那样新命令永远等不到结果）
    bench.now += 20000;
    const auto renewed = bench.SubmitPercent(40.0F);
    KM3_REQUIRE(renewed.ok());
    KM3_CHECK(renewed.value() != first.value());
    const auto events = bench.Drain();
    KM3_CHECK_EQ(events.size(), 2U);
    if (events.size() == 2U) {
        KM3_CHECK_EQ(events[0].ticket, renewed.value());
        KM3_CHECK_EQ(events[0].phase, Phase::Sent);
        KM3_CHECK_EQ(events[1].phase, Phase::Confirmed);
    }

    // 换目标当然也是一次新命令
    const auto changed = bench.SubmitPercent(55.0F);
    KM3_REQUIRE(changed.ok());
    KM3_CHECK(changed.value() != renewed.value());
    KM3_CHECK(!bench.Drain().empty());
    KM3_CHECK_EQ(LastChannels(bench.can)[0], PercentToRaw(55.0F));
}

KM3_TEST(foreign_frame_flood_does_not_block_submit) {
    Bench bench(76, kLeftAddress, CompletionBasis::WriteAck, "bus-flood-foreign");
    KM3_REQUIRE(bench.Create());

    // 邻机或错 ID 的帧洪水不得拖住本实例下发
    for (int i = 0; i < 500; ++i) {
        bench.Inject(MakeStatus1(kRightNode, 1, 1, 0));
    }
    KM3_CHECK_EQ(bench.Driver().RejectedFrames(), std::uint32_t{500});
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Missing);
    KM3_REQUIRE(bench.SubmitPercent(25.0F).ok());
    KM3_CHECK_EQ(LastChannels(bench.can)[0], PercentToRaw(25.0F));
}

/* ==== 9. 配置校验与并发 ==== */

KM3_TEST(rejects_incomplete_address_mapping) {
    Bench no_channel(81, kLeftNode, CompletionBasis::WriteAck, "bus-cfg1");
    KM3_CHECK(!no_channel.Create());

    Bench bad_channel(82, (5U << 8U) | kLeftNode, CompletionBasis::WriteAck, "bus-cfg2");
    KM3_CHECK(!bad_channel.Create());

    Bench bad_node(83, (1U << 8U) | 0U, CompletionBasis::WriteAck, "bus-cfg3");
    KM3_CHECK(!bad_node.Create());

    Bench no_can(84, kLeftAddress, CompletionBasis::WriteAck, "bus-cfg4");
    no_can.context.can = nullptr;
    KM3_CHECK(!no_can.Create());
}

KM3_TEST(concurrent_submit_and_snapshot_stay_consistent) {
    Bench bench(91, kLeftAddress, CompletionBasis::FeedbackReached, "bus-race");
    KM3_REQUIRE(bench.Create());

    std::atomic<int> violations{0};
    std::thread producer([&bench, &violations] {
        for (int i = 0; i < 400; ++i) {
            // 队列满时拒绝是设计行为（EDeviceBusy）；上一次 Stop 置了组级停止锁存时，
            // 非零命令被安全策略拒绝（ECommandRejected）同样是设计行为。其余错误码才是缺陷。
            const auto submitted = bench.SubmitPercent(static_cast<float>(i % 70));
            if (!submitted.ok() && submitted.code() != km3::ErrorCode::EDeviceBusy &&
                submitted.code() != km3::ErrorCode::ECommandRejected) {
                ++violations;
            }
            bench.Stop();
            bench.Drain();
        }
    });
    std::thread consumer([&bench, &violations] {
        for (int i = 0; i < 400; ++i) {
            const auto snapshot = bench.Snapshot();
            if (snapshot.instance_id != bench.config.instance_id ||
                !(snapshot.measured.percent >= 0.0F) || !(snapshot.measured.percent <= 100.0F)) {
                ++violations;
            }
            bench.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
        }
    });
    producer.join();
    consumer.join();
    KM3_CHECK_EQ(violations.load(), 0);

    for (const auto channel : LastChannels(bench.can)) {
        KM3_CHECK(channel <= kThrottleMax);
    }
}

/* ==== 快照元数据符合驱动边界 v2 ==== */

KM3_TEST(snapshot_metadata_satisfies_v2_validation) {
    Bench bench(81, kLeftAddress, CompletionBasis::Unconfirmed, "bus-v2");
    KM3_REQUIRE(bench.Create());

    // 还没有样本：样本序号为 0，因此不得携带目标/测量有效位，时间来源保持 Unknown。
    const auto empty = bench.Snapshot();
    KM3_CHECK(km3::driver::ValidateSnapshot(empty).ok());
    KM3_CHECK_EQ(empty.sample_seq, 0U);
    KM3_CHECK_EQ(empty.target_fields, 0U);
    KM3_CHECK_EQ(empty.measured_fields, 0U);
    KM3_CHECK(empty.timestamp_source == km3::driver::TimestampSource::Unknown);

    // 已下发但电调还没上报：仍然没有样本，结论同上。
    KM3_REQUIRE(bench.SubmitPercent(20.0F).ok());
    const auto commanded = bench.Snapshot();
    KM3_CHECK(km3::driver::ValidateSnapshot(commanded).ok());
    KM3_CHECK_EQ(commanded.sample_seq, 0U);
    KM3_CHECK_EQ(commanded.target_fields, 0U);

    // 收到上报后：来源必须是本机接收时刻，整体通过 v2 校验。
    bench.Inject(MakeStatus1(kLeftNode, 5200, PercentToRaw(20.0F), 0));
    const auto sampled = bench.Snapshot();
    KM3_CHECK(km3::driver::ValidateSnapshot(sampled).ok());
    KM3_CHECK(sampled.sample_seq != 0U);
    KM3_CHECK(sampled.timestamp_source == km3::driver::TimestampSource::HostReceive);
    KM3_CHECK_EQ(sampled.capture_uncertainty_us, 0U);
    KM3_CHECK(sampled.pressure_reference == km3::driver::PressureReference::Unknown);
    KM3_CHECK(Near(sampled.target.percent, 20.0F));
}

/* ==== 结果事件与等待队列的有界性：不丢事件、不丢票据、拒绝时不发帧 ==== */

KM3_TEST(result_ring_full_rejects_before_send) {
    Bench bench(101, kLeftAddress, CompletionBasis::WriteAck, "bus-ring");
    KM3_REQUIRE(bench.Create());

    // WriteAck 每条命令占两条事件；普通命令最多用到"容量 - 停止预留"个位置。
    int accepted = 0;
    for (int i = 1; i <= 6; ++i) {
        if (bench.SubmitPercent(static_cast<float>(i)).ok()) {
            ++accepted;
        }
    }
    KM3_CHECK(accepted > 0);
    KM3_CHECK_EQ(bench.can.sent, accepted);

    // 环满时必须是"拒绝且一帧都不发"，不能先发再发现没地方报。
    const int sent_before = bench.can.sent;
    const auto rejected = bench.SubmitPercent(50.0F);
    KM3_CHECK_EQ(rejected.code(), km3::ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(bench.can.sent, sent_before);

    // 取空之后每条命令的 Sent 与 Confirmed 都在，一条不少、票据成对。
    const auto events = bench.Drain();
    KM3_CHECK_EQ(static_cast<int>(events.size()), accepted * 2);
    std::size_t confirmed = 0;
    for (const auto& event : events) {
        KM3_CHECK(km3::driver::ValidateResultEvent(event).ok());
        if (event.phase == Phase::Confirmed) {
            ++confirmed;
        }
    }
    KM3_CHECK_EQ(static_cast<int>(confirmed), accepted);
    KM3_CHECK_EQ(bench.Driver().EventOverflow(), 0U);

    // 腾出位置后又能下发，证明确实是容量控制而不是永久卡死。
    KM3_CHECK(bench.SubmitPercent(50.0F).ok());
}

KM3_TEST(stop_is_sent_even_when_result_ring_is_full) {
    Bench bench(102, kLeftAddress, CompletionBasis::WriteAck, "bus-ringstop");
    KM3_REQUIRE(bench.Create());
    for (int i = 1; i <= 6; ++i) {
        if (!bench.SubmitPercent(static_cast<float>(i)).ok()) {
            break;
        }
    }
    const int sent_before = bench.can.sent;

    // 框架明确要求"普通队列满不能拒绝停止"：停止路径有独立预留位。
    const auto stop = bench.Stop();
    KM3_REQUIRE(stop.ok());
    KM3_CHECK_EQ(bench.can.sent, sent_before + 1);
    KM3_CHECK_EQ(LastChannels(bench.can)[0], 0);

    bool saw_stop_sent = false;
    bool saw_stop_confirmed = false;
    for (const auto& event : bench.Drain()) {
        KM3_CHECK(km3::driver::ValidateResultEvent(event).ok());
        if (event.ticket != stop.value()) {
            continue;
        }
        saw_stop_sent = saw_stop_sent || event.phase == Phase::Sent;
        saw_stop_confirmed = saw_stop_confirmed || event.phase == Phase::Confirmed;
    }
    KM3_CHECK(saw_stop_sent);
    KM3_CHECK(saw_stop_confirmed);
    KM3_CHECK_EQ(bench.Driver().EventOverflow(), 0U);
}

KM3_TEST(feedback_confirmation_survives_ring_pressure) {
    Bench bench(103, kLeftAddress, CompletionBasis::FeedbackReached, "bus-ringfb");
    KM3_REQUIRE(bench.Create());

    std::vector<CommandTicket> tickets;
    for (int i = 1; i <= 3; ++i) {
        const auto submitted = bench.SubmitPercent(static_cast<float>(i * 10));
        KM3_REQUIRE(submitted.ok());
        tickets.push_back(submitted.value());
    }
    // 三条 Sent 加三条终态预留已经占满可用位置，下一条必须被拒。
    KM3_CHECK_EQ(bench.SubmitPercent(45.0F).code(), km3::ErrorCode::EDeviceBusy);
    const int sent_before = bench.can.sent;

    // 第二条的反馈到达：预留位保证这条确认有地方放，票据不会悬着。
    bench.Inject(MakeStatus1(kLeftNode, 4000, PercentToRaw(20.0F), 0));
    bool confirmed = false;
    for (const auto& event : bench.Drain()) {
        KM3_CHECK(km3::driver::ValidateResultEvent(event).ok());
        if (event.phase == Phase::Confirmed && event.ticket == tickets[1]) {
            confirmed = true;
        }
    }
    KM3_CHECK(confirmed);
    KM3_CHECK_EQ(bench.Driver().EventOverflow(), 0U);
    KM3_CHECK_EQ(bench.can.sent, sent_before);
}

KM3_TEST(waiting_queue_keeps_a_slot_for_stop) {
    Bench bench(104, kLeftAddress, CompletionBasis::FeedbackReached, "bus-wait");
    KM3_REQUIRE(bench.Create());

    int accepted = 0;
    for (int i = 1; i <= 5; ++i) {
        if (bench.SubmitPercent(static_cast<float>(i * 10)).ok()) {
            ++accepted;
        }
    }
    KM3_CHECK_EQ(accepted, 3);
    // 等待位用尽后必须拒绝且不发帧，而不是悄悄把最早的票据挤掉。
    KM3_CHECK_EQ(bench.can.sent, accepted);
    const auto drained = bench.Drain();
    KM3_CHECK_EQ(static_cast<int>(drained.size()), accepted);

    // 停止仍然能发：等待队列同样为停止路径留了位置。
    const auto stop = bench.Stop();
    KM3_REQUIRE(stop.ok());
    KM3_CHECK_EQ(bench.can.sent, accepted + 1);
    KM3_CHECK_EQ(bench.Driver().EventOverflow(), 0U);
}

/* ==== 冻结期间：接收时刻推进，样本时刻不动 ==== */

KM3_TEST(frozen_telemetry_advances_received_not_sample) {
    Bench bench(105, kLeftAddress, CompletionBasis::Unconfirmed, "bus-frozen-rx");
    KM3_REQUIRE(bench.Create());

    const CanFrame frozen = MakeStatus1(kLeftNode, 5200, PercentToRaw(40.0F), 0);
    for (int i = 0; i < 60; ++i) {
        bench.Inject(frozen);
        bench.now += 333;
    }
    KM3_REQUIRE(bench.Driver().IsTelemetryFrozen());
    const auto first = bench.Snapshot();
    KM3_CHECK_EQ(first.validity, Validity::Fault);

    for (int i = 0; i < 20; ++i) {
        bench.Inject(frozen);
        bench.now += 333;
    }
    const auto second = bench.Snapshot();
    // 帧还在到达：接收时刻必须往前走。
    KM3_CHECK(second.received_mono_us > first.received_mono_us);
    // 内容不再推进：样本时刻钉在判定那一刻。
    KM3_CHECK_EQ(second.sample_mono_us, first.sample_mono_us);
    KM3_CHECK_EQ(second.sample_seq, first.sample_seq);
    KM3_CHECK_EQ(second.validity, Validity::Fault);
    KM3_CHECK_EQ(second.quality, 0U);
    // 仍在收帧时快照就应当过期：不能靠"接收时刻在动"把卡死包装成新鲜。
    KM3_CHECK(!km3::driver::IsSnapshotFresh(second, bench.now));

    // 停止来帧后依然过期，且有效性不得回升。
    bench.now += 5000000;
    const auto third = bench.Snapshot();
    KM3_CHECK_EQ(third.received_mono_us, second.received_mono_us);
    KM3_CHECK(!km3::driver::IsSnapshotFresh(third, bench.now));
    KM3_CHECK(third.validity != Validity::Valid);
}

KM3_TEST(diagnostic_getters_are_safe_while_frames_arrive) {
    Bench bench(106, kLeftAddress, CompletionBasis::Unconfirmed, "bus-getter");
    KM3_REQUIRE(bench.Create());

    std::atomic<bool> done{false};
    std::thread receiver([&bench, &done] {
        const CanFrame frozen = MakeStatus1(kLeftNode, 5200, PercentToRaw(40.0F), 0);
        for (int i = 0; i < 600; ++i) {
            bench.now += 333;
            bench.Inject(frozen);
        }
        done.store(true);
    });
    // 诊断侧只读原子 getter，与接收回调并发；TSan 构建下用来证明没有数据竞争。
    while (!done.load()) {
        (void)bench.Driver().IsTelemetryFrozen();
        (void)bench.Driver().FrozenFrames();
        (void)bench.Driver().RejectedFrames();
        (void)bench.Driver().EventOverflow();
    }
    receiver.join();
    KM3_CHECK(bench.Driver().IsTelemetryFrozen());
    KM3_CHECK_EQ(bench.Driver().RejectedFrames(), 0U);
    KM3_CHECK_EQ(bench.Driver().EventOverflow(), 0U);
}

/* ==== 单侧发送失败不得污染共享油门 ==== */

KM3_TEST(failed_target_never_leaks_into_peer_broadcast) {
    Bench left(120, kLeftAddress, CompletionBasis::WriteAck, "bus-leak");
    Bench right(121, kRightAddress, CompletionBasis::WriteAck, "bus-leak");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    // 左侧先成功下发 20%，整组就是 1638
    KM3_REQUIRE(left.SubmitPercent(20.0F).ok());

    // 再下一次 60% 但发送失败：这一帧根本没上总线
    left.can.fail_send = true;
    const auto failed = left.SubmitPercent(60.0F);
    KM3_CHECK(!failed.ok());
    left.can.fail_send = false;

    // 失败之后线上仍是那次成功的 20%：没送出去的 60% 不许顺带广播出去
    // （否则就是"报错说没成功，风扇却转了"）
    std::uint16_t channels[km3::drivers::x6_plus::kChannelCount] = {};
    km3::drivers::x6_plus::UnpackThrottle(left.can.last.data.data(), channels);
    KM3_CHECK_EQ(channels[0], PercentToRaw(20.0F));
    KM3_CHECK_EQ(channels[1], PercentToRaw(20.0F));
    // 目标也没被改写：失败的命令不算数
    KM3_CHECK_EQ(left.Driver().TargetRaw(), PercentToRaw(20.0F));

    // 对侧再下发时是全新组帧，同样不会带出那个 60%
    KM3_REQUIRE(right.SubmitPercent(30.0F).ok());
    km3::drivers::x6_plus::UnpackThrottle(right.can.last.data.data(), channels);
    KM3_CHECK_EQ(channels[0], PercentToRaw(30.0F));
    KM3_CHECK_EQ(channels[1], PercentToRaw(30.0F));
}

KM3_TEST(failed_stop_does_not_claim_stopped_and_retry_sends_zero) {
    Bench left(122, kLeftAddress, CompletionBasis::WriteAck, "bus-stop-fail");
    Bench right(123, kRightAddress, CompletionBasis::WriteAck, "bus-stop-fail");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    KM3_REQUIRE(left.SubmitPercent(50.0F).ok());
    const auto old_target = PercentToRaw(50.0F);

    // 停止帧发不出去：不能声称已停，共享状态也不许被写成零
    left.can.fail_send = true;
    KM3_CHECK(!left.Stop().ok());
    left.can.fail_send = false;
    // 旧目标已被撤销：本实例目标记零，重下同一数值算新命令而不是"保持"
    KM3_CHECK_EQ(left.Driver().TargetRaw(), 0U);
    // 线上仍是 50%：没送达的零不生效
    std::uint16_t channels[km3::drivers::x6_plus::kChannelCount] = {};
    km3::drivers::x6_plus::UnpackThrottle(left.can.last.data.data(), channels);
    KM3_CHECK_EQ(channels[0], old_target);
    KM3_CHECK_EQ(channels[1], old_target);

    // 重试停止要真的发零，且是一次新票据（失败的停止没有留下可复用的票据）
    const auto retry = left.Stop();
    KM3_REQUIRE(retry.ok());
    km3::drivers::x6_plus::UnpackThrottle(left.can.last.data.data(), channels);
    KM3_CHECK_EQ(channels[0], 0U);
    KM3_CHECK_EQ(channels[1], 0U);
}

/* ==== 周期发射：两侧落在同一帧 ==== */

KM3_TEST(periodic_issuer_lands_both_sides_in_one_frame) {
    Bench left(124, kLeftAddress, CompletionBasis::WriteAck, "bus-pair");
    Bench right(125, kRightAddress, CompletionBasis::WriteAck, "bus-pair");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-pair", &left.can, config);
    KM3_REQUIRE(issuer.Attached());
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    // 登记阶段：两侧都只产生业务目标，一帧都不发
    KM3_REQUIRE(left.SubmitPercent(40.0F).ok());
    KM3_REQUIRE(right.SubmitPercent(40.0F).ok());
    KM3_CHECK_EQ(left.can.sent, 0);
    KM3_CHECK(left.Drain().empty());

    // 第一个周期只负责把斜坡起点锚在此刻，下发值仍为零
    issuer.Pump(left.now);
    KM3_CHECK_EQ(left.can.sent, 1);

    // 之后每个周期只发一帧，且这一帧同时带着两侧的值
    left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
    const auto report = issuer.Pump(left.now);
    KM3_CHECK(report.sent);
    KM3_CHECK_EQ(left.can.sent, 2);
    std::uint16_t channels[km3::drivers::x6_plus::kChannelCount] = {};
    km3::drivers::x6_plus::UnpackThrottle(left.can.last.data.data(), channels);
    KM3_CHECK(channels[0] != 0);
    KM3_CHECK_EQ(channels[0], channels[1]);
    KM3_CHECK_EQ(channels[0], report.wire[0]);

    // 承载它的那一帧发出之后才有 Sent：票据与真实帧一一对应
    const auto left_events = left.Drain();
    KM3_CHECK_EQ(left_events.size(), 2U);
    KM3_CHECK_EQ(left_events[0].phase, Phase::Sent);
    KM3_CHECK_EQ(left_events[1].phase, Phase::Confirmed);

    // 按斜率走满：两侧同时到目标
    issuer.Pump(left.now + 40000000);
    km3::drivers::x6_plus::UnpackThrottle(left.can.last.data.data(), channels);
    KM3_CHECK_EQ(channels[0], PercentToRaw(40.0F));
    KM3_CHECK_EQ(channels[1], PercentToRaw(40.0F));
}

KM3_TEST(periodic_issuer_drop_freezes_and_reanchors) {
    Bench left(126, kLeftAddress, CompletionBasis::WriteAck, "bus-drop");
    Bench right(127, kRightAddress, CompletionBasis::WriteAck, "bus-drop");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-drop", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    KM3_REQUIRE(left.SubmitPercent(60.0F).ok());
    KM3_REQUIRE(right.SubmitPercent(60.0F).ok());
    issuer.Pump(left.now);  // 锚定斜坡起点
    left.now += 3000000;
    const auto travelled = issuer.Pump(left.now);
    KM3_CHECK(travelled.sent);
    const std::uint16_t on_wire = travelled.wire[0];
    KM3_CHECK(on_wire > 0);

    // 发送失败：候选值不提交，整形值锚回线上值，下一帧从那里接着走，不跳变
    left.can.fail_send = true;
    left.now += 3000000;
    const auto dropped = issuer.Pump(left.now);
    KM3_CHECK(!dropped.status.ok());
    KM3_CHECK(issuer.FramesRejected() == 1);
    left.can.fail_send = false;
    left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
    const auto resumed = issuer.Pump(left.now);
    KM3_CHECK(resumed.sent);
    KM3_CHECK(resumed.wire[0] >= on_wire);
    // 失败期间没走过的距离不会一次性补上：一帧只推进一个周期的量
    KM3_CHECK(resumed.wire[0] - on_wire <= 8);
}

KM3_TEST(periodic_issuer_power_on_is_gated_and_ordered) {
    // 未获准：一帧 Ready 都不发
    {
        Bench bench(128, kLeftAddress, CompletionBasis::WriteAck, "bus-power-deny");
        KM3_REQUIRE(bench.Create());
        km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
        km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-power-deny", &bench.can, config);
        KM3_REQUIRE(issuer.Bind(bench.Driver()).ok());
        KM3_CHECK_EQ(issuer.BeginPowerOn().code(), km3::ErrorCode::ECommandRejected);
        // 拒绝要拒绝到底：一帧都不许发，尤其不许偷发 Ready
        KM3_CHECK(bench.can.sent == 0);
        issuer.Pump(bench.now);
        KM3_CHECK_EQ(static_cast<std::uint16_t>((bench.can.last.id >> 8U) & 0xFFFFU),
                     km3::drivers::x6_plus::kMsgRawCommand);
    }

    // 获批：双零 → 一次 Ready → 连续双零待命
    {
        Bench bench(129, kLeftAddress, CompletionBasis::WriteAck, "bus-power-allow");
        KM3_REQUIRE(bench.Create());
        km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
        config.ready_enable_approved = true;
        km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-power-allow", &bench.can, config);
        KM3_REQUIRE(issuer.Bind(bench.Driver()).ok());
        KM3_REQUIRE(issuer.BeginPowerOn().ok());
        KM3_CHECK_EQ(issuer.CurrentPhase(),
                     km3::drivers::x6_plus::runtime::BusIssuer::Phase::ZeroBeforeReady);

        std::vector<std::uint16_t> types;
        for (int i = 0; i < 3 + 1 + 3; ++i) {
            bench.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
            const auto report = issuer.Pump(bench.now);
            KM3_CHECK(report.sent);
            types.push_back(static_cast<std::uint16_t>((bench.can.last.id >> 8U) & 0xFFFFU));
            if (i < 3) {
                // 使能前必须是零油门：ESC 在零油门下收到 Ready 才不会带着旧油门起飞
                KM3_CHECK_EQ(report.wire[0], 0U);
            }
        }
        KM3_CHECK_EQ(types[3], km3::drivers::x6_plus::kMsgThrReadyControl);
        KM3_CHECK_EQ(types[0], km3::drivers::x6_plus::kMsgRawCommand);
        KM3_CHECK_EQ(types[6], km3::drivers::x6_plus::kMsgRawCommand);
        KM3_CHECK_EQ(issuer.CurrentPhase(),
                     km3::drivers::x6_plus::runtime::BusIssuer::Phase::Enabled);
    }
}

KM3_TEST(hard_stop_requires_approval_and_writes_zero_at_once) {
    // 未批准：停止策略不存在，不能自己发明一个
    {
        Bench bench(130, kLeftAddress, CompletionBasis::WriteAck, "bus-estop-deny");
        KM3_REQUIRE(bench.Create());
        km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
        km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-estop-deny", &bench.can, config);
        KM3_REQUIRE(issuer.Bind(bench.Driver()).ok());
        KM3_REQUIRE(bench.SubmitPercent(80.0F).ok());
        issuer.Pump(bench.now);  // 锚定起点
        bench.now += 10000000;
        issuer.Pump(bench.now);
        KM3_CHECK(issuer.WireRaw(0) > 0);
        KM3_CHECK_EQ(issuer.RequestHardStop().code(), km3::ErrorCode::ECommandRejected);
    }

    // 已批准：不进缓降，下一帧就是零油门
    {
        Bench bench(131, kLeftAddress, CompletionBasis::WriteAck, "bus-estop-allow");
        KM3_REQUIRE(bench.Create());
        km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
        config.ready_enable_approved = true;
        km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-estop-allow", &bench.can, config);
        KM3_REQUIRE(issuer.Bind(bench.Driver()).ok());
        KM3_REQUIRE(bench.SubmitPercent(80.0F).ok());
        issuer.Pump(bench.now);  // 锚定起点
        bench.now += 10000000;
        issuer.Pump(bench.now);
        KM3_CHECK(issuer.WireRaw(0) > 0);

        KM3_REQUIRE(issuer.RequestHardStop().ok());
        KM3_CHECK(issuer.AllStopped());
        bench.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
        const auto report = issuer.Pump(bench.now);
        KM3_CHECK(report.sent);
        KM3_CHECK_EQ(report.wire[0], 0U);
    }
}

/* ==== 同步组：同一目标、同一斜率、同时到零 ==== */
KM3_TEST(one_command_drives_the_whole_group) {
    Bench left(150, kLeftAddress, CompletionBasis::WriteAck, "bus-group");
    Bench right(151, kRightAddress, CompletionBasis::WriteAck, "bus-group");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-group", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    // 只给左侧下发 40%：右侧必须跟着走，否则推进方向会偏
    KM3_REQUIRE(left.SubmitPercent(40.0F).ok());
    issuer.Pump(left.now);  // 锚定起点
    left.now += 40000000;
    auto report = issuer.Pump(left.now);
    KM3_CHECK(report.sent);
    KM3_CHECK_EQ(report.wire[0], PercentToRaw(40.0F));
    KM3_CHECK_EQ(report.wire[1], PercentToRaw(40.0F));
    KM3_CHECK_EQ(issuer.CommandRaw(0), issuer.CommandRaw(1));

    // 再只给右侧下发 20%：整组一起降到 20%，不留一侧还在 40%
    KM3_REQUIRE(right.SubmitPercent(20.0F).ok());
    // 换目标要先锚定起点：同刻再 Pump 会被节拍门挡掉，必须推进一个周期
    left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
    issuer.Pump(left.now);
    left.now += 40000000;
    report = issuer.Pump(left.now);
    KM3_CHECK(report.sent);
    KM3_CHECK_EQ(report.wire[0], PercentToRaw(20.0F));
    KM3_CHECK_EQ(report.wire[1], PercentToRaw(20.0F));
}

KM3_TEST(stop_from_one_side_stops_the_whole_group_together) {
    Bench left(152, kLeftAddress, CompletionBasis::WriteAck, "bus-group-stop");
    Bench right(153, kRightAddress, CompletionBasis::WriteAck, "bus-group-stop");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-group-stop", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    // 先把整组推到 40%
    KM3_REQUIRE(left.SubmitPercent(40.0F).ok());
    issuer.Pump(left.now);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    KM3_CHECK_EQ(issuer.WireRaw(1), PercentToRaw(40.0F));

    // 只对左侧请求停止：整组必须一起降，且任何一帧都不许"一台零、另一台还在转"
    const auto stop = left.Stop();
    KM3_REQUIRE(stop.ok());
    bool split = false;
    std::uint64_t steps = 0;
    while (!issuer.AllStopped() && steps < 20000) {
        left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
        const auto report = issuer.Pump(left.now);
        KM3_REQUIRE(report.sent);
        if ((report.wire[0] == 0) != (report.wire[1] == 0)) {
            split = true;
        }
        ++steps;
    }
    KM3_CHECK(issuer.AllStopped());
    KM3_CHECK(!split);
    // 40% 按默认 500/s 降到底约 6.6 秒；两侧同一条时间轴，步数不会翻倍
    KM3_CHECK(steps < 4000);
}

KM3_TEST(periodic_hold_resend_does_not_cancel_peer_stop) {
    Bench left(156, kLeftAddress, CompletionBasis::WriteAck, "bus-group-hold");
    Bench right(157, kRightAddress, CompletionBasis::WriteAck, "bus-group-hold");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-group-hold", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    // 上层按固定周期重下同一目标时截止时刻不变，驱动应视为"保持"而不是新命令
    const std::uint64_t hold_deadline = left.now + 3600000000ULL;
    KM3_REQUIRE(left.SubmitPercentWith(40.0F, hold_deadline).ok());
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(40.0F));
    KM3_CHECK_EQ(issuer.WireRaw(1), PercentToRaw(40.0F));

    // 右侧请求停止，同时左侧继续按 400Hz 重下同一个 40%
    KM3_REQUIRE(right.Stop().ok());
    const std::uint64_t step = km3::drivers::x6_plus::kRawCommandPeriodUs;
    std::uint64_t steps = 0;
    while (!issuer.AllStopped() && steps < 20000) {
        left.now += step;
        // 组级停止锁存：连"保持重发"都被拒。停车不可能被另一侧的命令冲掉，
        // 这正是"一台停了另一台又被带起来"的那条路。
        KM3_CHECK_EQ(left.SubmitPercentWith(40.0F, hold_deadline).code(),
                     km3::ErrorCode::ECommandRejected);
        KM3_REQUIRE(issuer.Pump(left.now).sent);
        ++steps;
    }
    // 整组一起降到零，且锁存生效
    KM3_CHECK(issuer.AllStopped());
    KM3_CHECK_EQ(issuer.WireRaw(0), 0U);
    KM3_CHECK_EQ(issuer.WireRaw(1), 0U);
    KM3_CHECK(left.Driver().GroupStopLatched());

    // 新命令（新的截止时刻）也不能解除锁存：必须显式做一次组级复位
    KM3_CHECK_EQ(left.SubmitPercent(25.0F).code(), km3::ErrorCode::ECommandRejected);
    KM3_REQUIRE(left.Driver().ReleaseGroupStopLatch().ok());
    KM3_CHECK(!left.Driver().GroupStopLatched());

    // 复位之后才允许重新起转，且整组同值
    KM3_REQUIRE(left.SubmitPercent(25.0F).ok());
    left.now += step;  // 锚定起点；同刻再 Pump 会被节拍门挡掉
    issuer.Pump(left.now);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(25.0F));
    KM3_CHECK_EQ(issuer.WireRaw(1), PercentToRaw(25.0F));
}

KM3_TEST(late_joined_side_still_lands_with_the_group) {
    Bench left(154, kLeftAddress, CompletionBasis::WriteAck, "bus-group-late");
    Bench right(155, kRightAddress, CompletionBasis::WriteAck, "bus-group-late");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    // 斜率在本用例里钉死：考的是"中途挂上的那路按自己起点追、停车时同时到零"，
    // 不随生产默认值（现为 500/s）漂移。下行也钉成 4000/s——下面"最多晚一帧"的容差
    // 是按这条下行斜率算出来的，折算误差与斜坡时长成正比，换慢斜率就不再是一帧。
    config.axes[0].up_per_s = 600;
    config.axes[1].up_per_s = 600;
    config.axes[0].down_per_s = 4000;
    config.axes[1].down_per_s = 4000;
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-group-late", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(left.SubmitPercent(40.0F).ok());
    issuer.Pump(left.now);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(40.0F));

    // 右侧中途才挂上：它从零按同一斜率往上追，于是停车时两路起点必然不同
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());
    const std::uint64_t step = km3::drivers::x6_plus::kRawCommandPeriodUs;
    for (int i = 0; i < 400; ++i) {
        left.now += step;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    const std::uint16_t from_left = issuer.WireRaw(0);
    const std::uint16_t from_right = issuer.WireRaw(1);
    KM3_CHECK_EQ(from_left, PercentToRaw(40.0F));
    KM3_CHECK(from_right > 0);
    KM3_CHECK(from_right < from_left);

    // 起点不同也必须同一刻到零：下行斜率按"自己起点 / 峰值起点"折算
    KM3_REQUIRE(issuer.RequestRampDown().ok());
    std::uint64_t split_frames = 0;
    std::uint64_t both_moving = 0;
    std::uint64_t steps = 0;
    while (!issuer.AllStopped() && steps < 20000) {
        left.now += step;
        const auto report = issuer.Pump(left.now);
        KM3_REQUIRE(report.sent);
        const bool left_zero = report.wire[0] == 0;
        const bool right_zero = report.wire[1] == 0;
        if (left_zero != right_zero) {
            ++split_frames;
        }
        if (!left_zero && !right_zero) {
            ++both_moving;
        }
        ++steps;
    }
    KM3_CHECK(issuer.AllStopped());
    // 两路确实是一起在降，不是"一路早就归零、另一路还在走"
    KM3_CHECK(both_moving > 100U);
    // 整数折算最多让慢的那路晚一帧到零；再多就是真的没同步
    KM3_CHECK(split_frames <= 2U);
}

KM3_TEST(reconnect_clears_nonzero_targets) {
    Bench bench(133, kLeftAddress, CompletionBasis::WriteAck, "bus-reconnect");
    KM3_REQUIRE(bench.Create());
    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-reconnect", &bench.can, config);
    KM3_REQUIRE(issuer.Bind(bench.Driver()).ok());

    KM3_REQUIRE(bench.SubmitPercent(70.0F).ok());
    issuer.Pump(bench.now);  // 锚定起点
    bench.now += 20000000;
    issuer.Pump(bench.now);
    KM3_CHECK(issuer.WireRaw(0) > 0);

    bench.Driver().ClearTargets();
    KM3_CHECK_EQ(bench.Driver().TargetRaw(), 0U);
    issuer.ResetAfterReconnect();
    KM3_CHECK_EQ(issuer.CurrentPhase(),
                 km3::drivers::x6_plus::runtime::BusIssuer::Phase::Idle);
    // 重连后不自动再使能，且下发值已归零
    bench.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
    const auto report = issuer.Pump(bench.now);
    KM3_CHECK(report.sent);
    KM3_CHECK_EQ(report.wire[0], 0U);
}

/* ==== 整机路径：Tick 挂上总线唯一发射点 ==== */

KM3_TEST(tick_path_issues_one_frame_per_period_and_carries_both) {
    Bench left(140, kLeftAddress, CompletionBasis::WriteAck, "bus-tick");
    Bench right(141, kRightAddress, CompletionBasis::WriteAck, "bus-tick");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    // 整机路径没有外部发射点：第一次 Tick 才把总线发射点挂上
    std::uint64_t now = left.now;
    const std::uint64_t end = now + 1000000;
    left.now = now;
    right.now = now;
    left.TickRound(now);
    right.TickRound(now);
    KM3_CHECK(left.Driver().HasBusIssuer());
    // 两侧共用同一个发射点：第二个实例不会另起一路
    KM3_CHECK(right.Driver().HasBusIssuer());
    KM3_CHECK_EQ(left.Driver().GroupBoundMask(), 0x03U);

    // 生产口径：两路都绑定还不够，两路都得有新鲜反馈才允许非零油门
    KM3_CHECK_EQ(left.SubmitPercent(30.0F).code(), km3::ErrorCode::EDeviceOffline);
    left.Inject(MakeStatus1(kLeftNode, 5200, 0, 0));
    left.Inject(MakeStatus2(kLeftNode, 500, 0, 30));
    right.Inject(MakeStatus1(kRightNode, 5200, 0, 0));
    right.Inject(MakeStatus2(kRightNode, 500, 0, 30));
    KM3_CHECK_EQ(left.Driver().GroupReadyMask(), 0x03U);

    const auto baseline = left.can.sent;

    // 有了发射点之后 Submit 只登记业务目标，不再由实例自己发帧
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());
    KM3_REQUIRE(right.SubmitPercent(30.0F).ok());
    KM3_CHECK_EQ(left.can.sent, baseline);

    // 边界线程节奏：1ms 一跳，两侧各 Tick 一次；帧率由发射点按 2.5ms 自己卡
    while (now < end) {
        left.now = now;
        right.now = now;
        if (now % 100000 == 0) {
            // 每 100ms 一帧 MSG1（10Hz 的正常上报）：不续它就等于让这一路掉线
            left.Inject(MakeStatus1(kLeftNode, 5200, 0, 0));
            right.Inject(MakeStatus1(kRightNode, 5200, 0, 0));
        }
        left.TickRound(now);
        right.TickRound(now);
        now += 1000;
    }
    // 400Hz 标称值：1 秒 400 帧，1ms 的调用粒度只许差几帧
    const auto frames = left.can.sent - baseline;
    KM3_CHECK(frames >= 396);
    KM3_CHECK(frames <= 404);

    // 每一帧都同时带两侧：不存在"先送左新右旧、再送左新右新"
    std::uint16_t channels[km3::drivers::x6_plus::kChannelCount] = {};
    km3::drivers::x6_plus::UnpackThrottle(left.can.last.data.data(), channels);
    KM3_CHECK(channels[0] != 0);
    KM3_CHECK_EQ(channels[0], channels[1]);
}

KM3_TEST(tick_leaves_the_bus_alone_when_a_bench_owns_it) {
    Bench left(146, kLeftAddress, CompletionBasis::WriteAck, "bus-tick-owned");
    Bench right(147, kRightAddress, CompletionBasis::WriteAck, "bus-tick-owned");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    // 台架/测试先建了发射点并绑好两侧：此后 Tick 不许再抢总线
    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-tick-owned", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());
    const auto before = left.can.sent;

    left.TickRound(left.now);
    right.TickRound(left.now);
    // 一帧都没多发，也没另起一路：推进权仍在调用方
    KM3_CHECK_EQ(left.can.sent, before);
    KM3_CHECK(!left.Driver().HasBusIssuer());
    KM3_CHECK(!right.Driver().HasBusIssuer());
    // 调用方自己 Pump 仍然正常
    left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
    KM3_CHECK(issuer.Pump(left.now).sent);
}

/* ==== 单侧发送失败：不许出现"两路按不同油门出帧"，也不许绕过停车锁存 ==== */

KM3_TEST(left_send_failure_never_makes_the_group_diverge) {
    Bench left(142, kLeftAddress, CompletionBasis::WriteAck, "bus-peer-adjust");
    Bench right(143, kRightAddress, CompletionBasis::WriteAck, "bus-peer-adjust");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    KM3_REQUIRE(left.SubmitPercent(20.0F).ok());
    KM3_CHECK_EQ(LastChannels(left.can)[0], PercentToRaw(20.0F));
    KM3_CHECK_EQ(LastChannels(left.can)[1], PercentToRaw(20.0F));

    // 一侧发送失败：线上保持上一次成功送达的整组值，目标也不动
    left.can.fail_send = true;
    KM3_CHECK(!left.SubmitPercent(70.0F).ok());
    left.can.fail_send = false;
    KM3_CHECK_EQ(left.Driver().TargetRaw(), PercentToRaw(20.0F));
    KM3_CHECK_EQ(LastChannels(left.can)[0], PercentToRaw(20.0F));
    KM3_CHECK_EQ(LastChannels(left.can)[1], PercentToRaw(20.0F));

    // 对侧照常调速，但落地的仍是**整组同一个值**：
    // 不存在"左侧 20%、右侧 30%"这种一帧两值的形态。
    KM3_REQUIRE(right.SubmitPercent(30.0F).ok());
    KM3_CHECK_EQ(LastChannels(right.can)[0], PercentToRaw(30.0F));
    KM3_CHECK_EQ(LastChannels(right.can)[1], PercentToRaw(30.0F));
    KM3_REQUIRE(right.SubmitPercent(45.0F).ok());
    KM3_CHECK_EQ(LastChannels(right.can)[0], PercentToRaw(45.0F));
    KM3_CHECK_EQ(LastChannels(right.can)[1], PercentToRaw(45.0F));
}

KM3_TEST(stop_latch_blocks_peer_throttle_until_group_release) {
    Bench left(144, kLeftAddress, CompletionBasis::WriteAck, "bus-peer-stop");
    Bench right(145, kRightAddress, CompletionBasis::WriteAck, "bus-peer-stop");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    KM3_REQUIRE(left.SubmitPercent(40.0F).ok());
    // 停止帧发不出去：本侧目标撤销、整组锁存，但线上仍是 40%
    left.can.fail_send = true;
    KM3_CHECK(!left.Stop().ok());
    left.can.fail_send = false;
    KM3_CHECK_EQ(left.Driver().TargetRaw(), 0U);
    KM3_CHECK(left.Driver().GroupStopLatched());

    // 对侧不能"因为这次失败就接着给油"：整组处于停止锁存，非零命令一律被拒
    KM3_CHECK_EQ(right.SubmitPercent(25.0F).code(), km3::ErrorCode::ECommandRejected);
    // 还在非零油门上，复位必须被拒（复位不等于给油，但也不许在没停住时放开）
    KM3_CHECK_EQ(left.Driver().ReleaseGroupStopLatch().code(), km3::ErrorCode::EDeviceBusy);

    // 重试停止真的把整组清零
    KM3_REQUIRE(left.Stop().ok());
    KM3_CHECK_EQ(LastChannels(left.can)[0], 0U);
    KM3_CHECK_EQ(LastChannels(left.can)[1], 0U);

    // 停稳之后才允许复位；复位只是"允许"，不会自己给油
    KM3_REQUIRE(left.Driver().ReleaseGroupStopLatch().ok());
    KM3_CHECK(!left.Driver().GroupStopLatched());
    KM3_CHECK_EQ(left.Driver().TargetRaw(), 0U);

    // 复位之后对侧重新起转，整组同值
    KM3_REQUIRE(right.SubmitPercent(25.0F).ok());
    KM3_CHECK_EQ(LastChannels(right.can)[0], PercentToRaw(25.0F));
    KM3_CHECK_EQ(LastChannels(right.can)[1], PercentToRaw(25.0F));
}

/* ==== 生产实例的门槛：缺一路、没反馈、挂不上，都不许给油 ==== */

KM3_TEST(production_gate_requires_both_sides_and_fresh_feedback) {
    Bench left(160, kLeftAddress, CompletionBasis::WriteAck, "bus-gate");
    Bench right(161, kRightAddress, CompletionBasis::WriteAck, "bus-gate");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    // 走整机路径：第一次 Tick 把总线发射点挂上，此后按生产口径判
    const std::uint64_t now = left.now;
    left.now = now;
    right.now = now;
    left.TickRound(now);
    right.TickRound(now);
    KM3_REQUIRE(left.Driver().HasBusIssuer());
    KM3_CHECK_EQ(left.Driver().GroupBoundMask(), 0x03U);

    // 两路都绑定，但一路都没反馈：不给油（缺反馈等于不知道该不该转）
    KM3_CHECK_EQ(left.SubmitPercent(30.0F).code(), km3::ErrorCode::EDeviceOffline);
    left.Inject(MakeStatus1(kLeftNode, 5200, 0, 0));
    left.Inject(MakeStatus2(kLeftNode, 500, 0, 30));
    KM3_CHECK_EQ(left.Driver().GroupReadyMask(), 0x01U);
    // 只有一侧就绪还不够
    KM3_CHECK_EQ(left.SubmitPercent(30.0F).code(), km3::ErrorCode::EDeviceOffline);

    right.Inject(MakeStatus1(kRightNode, 5200, 0, 0));
    right.Inject(MakeStatus2(kRightNode, 500, 0, 30));
    KM3_CHECK_EQ(left.Driver().GroupReadyMask(), 0x03U);
    // 两路都就绪才允许非零
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());

    // 零油门不需要这道门：停的方向永远允许
    KM3_REQUIRE(left.SubmitPercent(0.0F).ok());
}

KM3_TEST(tick_bind_failure_blocks_motion_instead_of_direct_fallback) {
    // 两个实例抢同一个通道：第二个必然绑不上
    Bench first(162, kLeftAddress, CompletionBasis::WriteAck, "bus-bind-fail");
    Bench second(163, kLeftAddress, CompletionBasis::WriteAck, "bus-bind-fail");
    KM3_REQUIRE(first.Create());
    KM3_REQUIRE(second.Create());

    const std::uint64_t now = first.now;
    first.now = now;
    second.now = now;
    first.TickRound(now);
    second.TickRound(now);
    KM3_CHECK(first.Driver().HasBusIssuer());
    // 该挂却挂不上：不许退回直发去单侧给油
    KM3_CHECK(!second.Driver().HasBusIssuer());

    KM3_CHECK_EQ(second.SubmitPercent(30.0F).code(), km3::ErrorCode::ECommandRejected);
    // 一帧都没多发：证明确实没有走直发
    KM3_CHECK_EQ(second.can.sent, 0);
    // 零油门仍然允许
    KM3_REQUIRE(second.SubmitPercent(0.0F).ok());
}

/* ==== 契约：I/O 归唯一总线 owner，Tick 自己一帧都不发 ==== */

KM3_TEST(tick_never_sends_frames_or_attaches_the_bus) {
    Bench left(166, kLeftAddress, CompletionBasis::WriteAck, "bus-tick-io");
    Bench right(167, kRightAddress, CompletionBasis::WriteAck, "bus-tick-io");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    // 连着 50 个周期只调 Tick：一帧都不许出去，也不许在这里挂发射点
    for (int i = 0; i < 50; ++i) {
        left.now += 1000;
        right.now = left.now;
        left.Driver().Tick(left.now);
        right.Driver().Tick(left.now);
    }
    KM3_CHECK_EQ(left.can.sent, 0);
    KM3_CHECK(!left.Driver().HasBusIssuer());

    // 同一轮的 PollResult 才推进总线：这里挂发射点，并发出这一帧
    (void)left.Driver().PollResult();
    KM3_CHECK(left.Driver().HasBusIssuer());
    KM3_CHECK(left.can.sent > 0);

    // 帧额由 Tick 补：不补额时再问多少次 PollResult 都不多发包
    const int before = left.can.sent;
    for (int i = 0; i < 20; ++i) {
        (void)left.Driver().PollResult();
    }
    KM3_CHECK_EQ(left.can.sent, before);
}

/* ==== 单侧失转 / 掉线：整组一起停 ==== */

KM3_TEST(stall_on_one_side_trips_group_fault_stop) {
    Bench left(164, kLeftAddress, CompletionBasis::WriteAck, "bus-stall");
    Bench right(165, kRightAddress, CompletionBasis::WriteAck, "bus-stall");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-stall", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    KM3_REQUIRE(left.SubmitPercent(50.0F).ok());
    issuer.Pump(left.now);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(50.0F));

    // 只有左侧失转：给了 50% 而转速一直是 0。先一帧正常样本，再连续报失转。
    const std::uint64_t t0 = left.now;
    auto feed_stalled = [&](std::uint64_t at) {
        left.now = at;
        right.now = at;
        left.Inject(MakeStatus1(kLeftNode, 0, PercentToRaw(50.0F), 0));
        right.Inject(MakeStatus1(kRightNode, 5000, PercentToRaw(50.0F), 0));
    };

    // 先来一帧正常转速：确立这台电调的转速是可上报的，否则驱动不会拿转速判失转。
    left.now = t0 - 1000;
    right.now = left.now;
    left.Inject(MakeStatus1(kLeftNode, 5000, PercentToRaw(50.0F), 0));

    feed_stalled(t0);
    KM3_CHECK(!left.Driver().GroupStopLatched());
    feed_stalled(t0 + 300000);
    KM3_CHECK(!left.Driver().GroupStopLatched());
    // 确认窗口一到就动作：失转不需要另一侧同意，也不需要两侧都异常
    feed_stalled(t0 + 600000);
    KM3_CHECK(left.Driver().GroupStopLatched());
    KM3_CHECK_EQ(left.Driver().GroupStopLatchReason(),
                 km3::drivers::x6_plus::GroupStopReason::Stall);
    // 整组一起停：不是"停失转的那一台"
    KM3_CHECK(right.Driver().GroupStopLatched());
    KM3_CHECK_EQ(issuer.GroupTarget(), 0U);

    // 锁存之后任何一侧都不许把整组重新带起来
    KM3_CHECK_EQ(left.SubmitPercent(30.0F).code(), km3::ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(right.SubmitPercent(30.0F).code(), km3::ErrorCode::ECommandRejected);

    // 整组按缓降斜率一起到零
    std::uint64_t steps = 0;
    while (!issuer.AllStopped() && steps < 20000) {
        left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
        issuer.Pump(left.now);
        ++steps;
    }
    KM3_CHECK(issuer.AllStopped());
    KM3_CHECK_EQ(issuer.WireRaw(0), 0U);
    KM3_CHECK_EQ(issuer.WireRaw(1), 0U);
}

KM3_TEST(stall_below_min_throttle_does_not_trip) {
    Bench left(166, kLeftAddress, CompletionBasis::WriteAck, "bus-stall-low");
    Bench right(167, kRightAddress, CompletionBasis::WriteAck, "bus-stall-low");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-stall-low", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    // 油门只到 3%（低于 kStallMinRaw）：这时候不转是正常的，不能判失转
    KM3_REQUIRE(left.SubmitPercent(3.0F).ok());
    issuer.Pump(left.now);
    for (int i = 0; i < 20; ++i) {
        left.now += 100000;
        left.Inject(MakeStatus1(kLeftNode, 0, PercentToRaw(3.0F), 0));
        right.Inject(MakeStatus1(kRightNode, 5000, PercentToRaw(3.0F), 0));
    }
    KM3_CHECK(!left.Driver().GroupStopLatched());
    KM3_CHECK_EQ(left.Driver().GroupStopLatchReason(),
                 km3::drivers::x6_plus::GroupStopReason::None);
}

KM3_TEST(single_side_telemetry_loss_trips_group_fault_stop) {
    Bench left(168, kLeftAddress, CompletionBasis::WriteAck, "bus-offline");
    Bench right(169, kRightAddress, CompletionBasis::WriteAck, "bus-offline");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-offline", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    KM3_REQUIRE(left.SubmitPercent(40.0F).ok());
    issuer.Pump(left.now);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);

    // 左侧先报一帧，然后彻底没消息；右侧一直健康
    left.now += 100000;
    left.Inject(MakeStatus1(kLeftNode, 5000, PercentToRaw(40.0F), 0));
    right.Inject(MakeStatus1(kRightNode, 5000, PercentToRaw(40.0F), 0));
    KM3_CHECK(!left.Driver().GroupStopLatched());

    // 左路断流超过 kAxisOfflineUs：整组一起停，不是让右侧带着偏转推力继续转。
    // 判据在统一发送点的周期点上做——只靠收帧永远判不出"一路彻底没帧了"。
    left.now += km3::drivers::x6_plus::kAxisOfflineUs + 1;
    right.Inject(MakeStatus1(kRightNode, 5000, PercentToRaw(40.0F), 0));
    issuer.Pump(left.now);
    KM3_CHECK(left.Driver().GroupStopLatched());
    KM3_CHECK_EQ(left.Driver().GroupStopLatchReason(),
                 km3::drivers::x6_plus::GroupStopReason::Offline);
    KM3_CHECK(right.Driver().GroupStopLatched());
}

KM3_TEST(stall_detection_latency_is_bounded) {
    Bench left(174, kLeftAddress, CompletionBasis::WriteAck, "bus-stall-lat");
    Bench right(175, kRightAddress, CompletionBasis::WriteAck, "bus-stall-lat");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-stall-lat", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    KM3_REQUIRE(left.SubmitPercent(50.0F).ok());
    issuer.Pump(left.now);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);

    // 两路共用同一个单调时钟：判据里的时刻全来自统一发送点。
    auto feed = [&](std::uint64_t at, std::uint16_t left_rpm) {
        left.now = at;
        right.now = at;
        left.Inject(MakeStatus1(kLeftNode, left_rpm, PercentToRaw(50.0F), 0));
        right.Inject(MakeStatus1(kRightNode, 5200, PercentToRaw(50.0F), 0));
    };

    // 失转前最后一帧两路都健康：确认窗的起点必须落在"转速真的掉了"之后。
    const std::uint64_t t0 = left.now;
    feed(t0, 5200);
    issuer.Pump(t0);
    KM3_CHECK(!left.Driver().GroupStopLatched());
    // 两路遥测都新鲜，说明接下来量到的停机只可能来自失转，不是掉线
    KM3_CHECK_EQ(left.Driver().GroupReadyMask(), 0x03U);

    // 失转从 t0 开始，但 MSG1 只按 10Hz 上报：第一帧"有油门、转速为 0"的样本
    // 最坏要等满一个上报周期才到；确认窗从周期点真正看到这帧样本起算。
    constexpr std::uint64_t kMsg1PeriodUs = 100000;
    std::uint64_t next_report = t0 + kMsg1PeriodUs;
    std::uint64_t latch_at = 0;
    for (std::uint64_t elapsed = km3::drivers::x6_plus::kRawCommandPeriodUs;
         elapsed <= 5000000; elapsed += km3::drivers::x6_plus::kRawCommandPeriodUs) {
        const std::uint64_t at = t0 + elapsed;
        if (at >= next_report) {
            feed(at, 0);
            next_report = at + kMsg1PeriodUs;
        } else {
            left.now = at;
            right.now = at;
        }
        issuer.Pump(at);
        if (left.Driver().GroupStopLatched()) {
            latch_at = at;
            break;
        }
    }
    KM3_REQUIRE(left.Driver().GroupStopLatched());

    const std::uint64_t latency = latch_at - t0;
    const std::uint64_t worst = km3::drivers::x6_plus::kStallConfirmUs + kMsg1PeriodUs +
                                km3::drivers::x6_plus::kRawCommandPeriodUs;
    // 不可能快过确认窗
    KM3_CHECK(latency >= km3::drivers::x6_plus::kStallConfirmUs);
    // 最坏上界 = 确认窗 + 一个上报周期 + 一个发送周期
    KM3_CHECK(latency <= worst);
    // 量到的就是最坏形态：第一帧失转样本落在窗口旁，而不是一有样本就立刻停
    KM3_CHECK(latency >= km3::drivers::x6_plus::kStallConfirmUs + kMsg1PeriodUs);
    KM3_CHECK_EQ(left.Driver().GroupStopLatchReason(),
                 km3::drivers::x6_plus::GroupStopReason::Stall);
    // 停的是整组：右侧一路健康也一起停
    KM3_CHECK(right.Driver().GroupStopLatched());
}

/* ==== 票据结算必须核对该帧真正承载了什么 ==== */

KM3_TEST(stop_ticket_is_not_confirmed_by_a_nonzero_frame) {
    Bench left(170, kLeftAddress, CompletionBasis::WriteAck, "bus-settle");
    Bench right(171, kRightAddress, CompletionBasis::WriteAck, "bus-settle");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-settle", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    KM3_REQUIRE(left.SubmitPercent(50.0F).ok());
    issuer.Pump(left.now);
    left.now += 40000000;
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(50.0F));
    left.Drain();

    // 请求停止后斜坡还在路上：这一段里发出的帧**不是**零，不能拿来结清停止票据
    const auto stop = left.Stop();
    KM3_REQUIRE(stop.ok());
    left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
    KM3_REQUIRE(issuer.Pump(left.now).sent);
    KM3_CHECK(issuer.WireRaw(0) > 0);
    for (const auto& event : left.Drain()) {
        // 只能说"发出去了"，不能说"已停稳"
        KM3_CHECK(event.ticket != stop.value() || event.phase != Phase::Confirmed);
    }

    // 一路降到零并按住：这时才算真的停稳
    std::uint64_t steps = 0;
    bool confirmed = false;
    while (steps < 20000 && !confirmed) {
        left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
        issuer.Pump(left.now);
        for (const auto& event : left.Drain()) {
            if (event.ticket == stop.value() && event.phase == Phase::Confirmed) {
                confirmed = true;
                // 结清它的那一帧必须真的是双零
                KM3_CHECK_EQ(issuer.WireRaw(0), 0U);
                KM3_CHECK_EQ(issuer.WireRaw(1), 0U);
            }
        }
        ++steps;
    }
    KM3_CHECK(confirmed);
}

KM3_TEST(superseded_target_fails_instead_of_confirming) {
    Bench left(172, kLeftAddress, CompletionBasis::WriteAck, "bus-supersede");
    Bench right(173, kRightAddress, CompletionBasis::WriteAck, "bus-supersede");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-supersede", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    // 40% 那张票还没落地，就被 20% 的新命令取代
    const auto first = left.SubmitPercentWith(40.0F, left.now + 500000);
    KM3_REQUIRE(first.ok());
    const auto second = right.SubmitPercentWith(20.0F, right.now + 500000);
    KM3_REQUIRE(second.ok());

    // 票据的下场在下一帧落地时定：跨实例改目标也要如实判失败，不能悄悄当成已确认
    left.now += km3::drivers::x6_plus::kRawCommandPeriodUs;
    KM3_REQUIRE(issuer.Pump(left.now).sent);

    bool first_failed = false;
    for (const auto& event : left.Drain()) {
        if (event.ticket == first.value() && event.phase == Phase::Failed) {
            first_failed = true;
        }
        // 被取代的那张票绝不能报成"已确认"
        KM3_CHECK(event.ticket != first.value() || event.phase != Phase::Confirmed);
    }
    KM3_CHECK(first_failed);
}

/* ==== 13. 交付评审回归：等待票到期回收、冻结判据要"载荷也不变" ==== */

KM3_TEST(stale_feedback_waiters_are_recycled_at_deadline) {
    Bench bench(180, kLeftAddress, CompletionBasis::FeedbackReached, "bus-expire");
    KM3_REQUIRE(bench.Create());

    // 三条运动命令占满普通等待位（第 4 位留给停止路径）
    std::vector<CommandTicket> tickets;
    for (int i = 1; i <= 3; ++i) {
        const auto submitted = bench.SubmitPercent(static_cast<float>(i * 10));
        KM3_REQUIRE(submitted.ok());
        tickets.push_back(submitted.value());
    }
    KM3_CHECK_EQ(bench.SubmitPercent(45.0F).code(), km3::ErrorCode::EDeviceBusy);
    bench.Drain();

    // ESC 一直不回报：越过命令截止时刻后这些票必须自己收回来，不能永久占住等待位
    bench.now += 600000;
    int expired = 0;
    for (const auto& event : bench.Drain()) {
        KM3_CHECK(km3::driver::ValidateResultEvent(event).ok());
        if (event.phase == Phase::Unknown && event.error == km3::ErrorCode::ECommandTimeout) {
            ++expired;
            KM3_CHECK(event.ticket != 0);
        }
    }
    KM3_CHECK_EQ(expired, 3);
    // 收回来之后新命令要能重新进来：否则等待位被占死，整机就再也给不出油门
    KM3_CHECK(bench.SubmitPercent(45.0F).ok());
    KM3_CHECK_EQ(bench.Driver().EventOverflow(), 0U);
}

KM3_TEST(stop_waiter_is_not_recycled_by_deadline) {
    Bench bench(181, kLeftAddress, CompletionBasis::FeedbackReached, "bus-expire-stop");
    KM3_REQUIRE(bench.Create());

    const auto stop = bench.Stop();
    KM3_REQUIRE(stop.ok());
    bench.Drain();

    // 缓降到零要几秒，命令截止时刻早就过了：停车票的终态必须继续等，不能被判成超时
    bench.now += 5000000;
    for (const auto& event : bench.Drain()) {
        KM3_CHECK(event.ticket != stop.value() || event.phase != Phase::Unknown);
    }
    bench.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
    bool confirmed = false;
    for (const auto& event : bench.Drain()) {
        if (event.ticket == stop.value() && event.phase == Phase::Confirmed) {
            confirmed = true;
        }
    }
    KM3_CHECK(confirmed);
}

KM3_TEST(high_rate_with_varying_payload_is_not_frozen) {
    Bench bench(182, kLeftAddress, CompletionBasis::Unconfirmed, "bus-fast-varying");
    KM3_REQUIRE(bench.Create());

    // 帧率一直异常快，但载荷每帧都在变：这是"帧密"，不是"固件卡死"
    for (int i = 0; i < 60; ++i) {
        bench.Inject(MakeStatus1(kLeftNode, static_cast<std::uint16_t>(5000 + i),
                                 PercentToRaw(40.0F), 0));
        bench.now += 333;
    }
    // 再补两帧完全相同的：只按"最后一帧与上一帧相同"就会误判成冻结
    const CanFrame held = MakeStatus1(kLeftNode, 6000, PercentToRaw(40.0F), 0);
    bench.Inject(held);
    bench.now += 333;
    bench.Inject(held);
    KM3_CHECK(!bench.Driver().IsTelemetryFrozen());
    KM3_CHECK_EQ(bench.Driver().FrozenFrames(), 0U);
    KM3_CHECK_EQ(bench.Snapshot().validity, Validity::Valid);
}

// 现场现象之一：回零停车之后再给油一律被拒，必须重启程序才恢复。
// 普通停车只能停在"零位待命"，整组在零位确认之后必须允许下一次启动。
KM3_TEST(return_to_zero_then_restart_is_accepted) {
    Bench left(190, kLeftAddress, CompletionBasis::WriteAck, "bus-standby");
    Bench right(191, kRightAddress, CompletionBasis::WriteAck, "bus-standby");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-standby", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    const std::uint64_t step = km3::drivers::x6_plus::kRawCommandPeriodUs;
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());
    // 30% 按默认 500/s 要 4.9 秒才爬到，故推进 2200 帧（5.5 秒）再断言到顶
    for (int i = 0; i < 2200; ++i) {
        left.now += step;
        right.now = left.now;  // 整机是同一个单调时钟，两侧共用一个时间轴
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(30.0F));

    // 整机停车路径：缓降 + 组级锁存
    KM3_REQUIRE(issuer.RequestRampDown().ok());
    std::uint64_t steps = 0;
    while (!issuer.AllStopped() && steps < 20000) {
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
        ++steps;
    }
    KM3_REQUIRE(issuer.AllStopped());

    // 零位待命确认窗过去之后，锁存必须自己解除
    for (int i = 0; i < 200; ++i) {
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_CHECK(!left.Driver().GroupStopLatched());
    // 放开锁存时旧目标已被作废：不许自己按旧油门重新带起来
    KM3_CHECK_EQ(issuer.CommandRaw(0), 0U);
    for (int i = 0; i < 40; ++i) {
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_CHECK_EQ(issuer.WireRaw(0), 0U);

    // 第二次启动必须被接受，而且真的转起来
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());
    for (int i = 0; i < 2200; ++i) {
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(30.0F));
    KM3_CHECK_EQ(issuer.WireRaw(1), PercentToRaw(30.0F));
}

// 急停与普通停车不是一回事：急停锁存只能由显式复位解除，停在零位多久都不自解。
KM3_TEST(emergency_stop_latch_survives_any_zero_idle) {
    Bench left(192, kLeftAddress, CompletionBasis::WriteAck, "bus-estop-idle");
    Bench right(193, kRightAddress, CompletionBasis::WriteAck, "bus-estop-idle");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-estop-idle", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    const std::uint64_t step = km3::drivers::x6_plus::kRawCommandPeriodUs;
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());
    // 先把整组推到 30%（默认 500/s 约 4.9 秒），再验急停锁存不会自己放开
    for (int i = 0; i < 2200; ++i) {
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_REQUIRE(left.Stop().ok());
    for (int i = 0; i < 4000; ++i) {
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_CHECK_EQ(issuer.WireRaw(0), 0U);
    // 零位待了很久也不许自己放开
    KM3_CHECK(left.Driver().GroupStopLatched());
    KM3_CHECK_EQ(left.SubmitPercent(30.0F).code(), km3::ErrorCode::ECommandRejected);
    // 只有显式复位这一条路
    KM3_REQUIRE(left.Driver().ReleaseGroupStopLatch().ok());
    KM3_CHECK(!left.Driver().GroupStopLatched());
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());
}

// 现场现象之二：第一次能转，第二次起势半秒后被锁停。
// 判据必须每次启动都重新开宽限；曾经转过不能成为"跳过宽限"的理由。
KM3_TEST(second_start_gets_the_same_start_grace_as_the_first) {
    Bench left(194, kLeftAddress, CompletionBasis::WriteAck, "bus-regrace");
    Bench right(195, kRightAddress, CompletionBasis::WriteAck, "bus-regrace");
    KM3_REQUIRE(left.Create());
    KM3_REQUIRE(right.Create());

    km3::drivers::x6_plus::runtime::BusIssuer::Config config{};
    // 斜率在本用例里钉死 4000/s：考的是"启动宽限对每次启动一视同仁"这条时间关系，
    // 不考斜率。按生产默认 500/s，30% 要 4.9 秒才爬到，1.5 秒宽限内根本到不了目标，
    // 宽限与斜率的关系就被混进来了。
    config.axes[0].up_per_s = 4000;
    config.axes[1].up_per_s = 4000;
    config.axes[0].down_per_s = 4000;
    config.axes[1].down_per_s = 4000;
    km3::drivers::x6_plus::runtime::BusIssuer issuer("bus-regrace", &left.can, config);
    KM3_REQUIRE(issuer.Bind(left.Driver()).ok());
    KM3_REQUIRE(issuer.Bind(right.Driver()).ok());

    const std::uint64_t step = km3::drivers::x6_plus::kRawCommandPeriodUs;
    // 第一次启动：电调报出过高转速，历史最高转速因此被记住
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());
    for (int i = 0; i < 480; ++i) {
        left.Inject(MakeStatus1(kLeftNode, 5200, PercentToRaw(30.0F), 0));
        right.Inject(MakeStatus1(kRightNode, 5200, PercentToRaw(30.0F), 0));
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_CHECK_EQ(left.Driver().MaxRpmSeen(), 5200U);

    KM3_REQUIRE(issuer.RequestRampDown().ok());
    std::uint64_t steps = 0;
    while (!issuer.AllStopped() && steps < 20000) {
        left.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
        right.Inject(MakeStatus1(kRightNode, 0, 0, 0));
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
        ++steps;
    }
    for (int i = 0; i < 200; ++i) {
        left.Inject(MakeStatus1(kLeftNode, 0, 0, 0));
        right.Inject(MakeStatus1(kRightNode, 0, 0, 0));
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_REQUIRE(!left.Driver().GroupStopLatched());

    // 第二次启动：电调这一轮还没报转速（pwm 已经跟上），启动宽限内不许判失转
    KM3_REQUIRE(left.SubmitPercent(30.0F).ok());
    for (int i = 0; i < 400; ++i) {  // 1 秒，仍在 12 秒宽限内
        left.Inject(MakeStatus1(kLeftNode, 0, PercentToRaw(30.0F), 0));
        right.Inject(MakeStatus1(kRightNode, 5200, PercentToRaw(30.0F), 0));
        left.now += step;
        right.now = left.now;
        KM3_REQUIRE(issuer.Pump(left.now).sent);
    }
    KM3_CHECK(!left.Driver().GroupStopLatched());
    KM3_CHECK_EQ(issuer.WireRaw(0), PercentToRaw(30.0F));

    // 宽限过去之后仍然一点转速都没有：这才是真失转，必须停。
    // 推进 15 秒，跨过 12 秒宽限加 600ms 确认窗。
    // 判"停过"要在过程里抓：失转锁存属回零待命那一类，缓降到零并保持 kStandbyConfirmUs
    // 之后会自己放开，跑完再问锁存位一定是 false。
    bool tripped = false;
    for (int i = 0; i < 6000; ++i) {
        left.Inject(MakeStatus1(kLeftNode, 0, PercentToRaw(30.0F), 0));
        right.Inject(MakeStatus1(kRightNode, 5200, PercentToRaw(30.0F), 0));
        left.now += step;
        right.now = left.now;
        (void)issuer.Pump(left.now);
        tripped = tripped || left.Driver().GroupStopLatched();
    }
    KM3_CHECK(tripped);
}

// 台架与单测里关掉专用发帧线程：帧额与发送时刻必须完全由调用方决定，否则帧数不可复现。
int main() {
    km3::drivers::x6_plus::runtime::SetDedicatedSenderEnabled(false);
    return km3test::RunAll();
}
