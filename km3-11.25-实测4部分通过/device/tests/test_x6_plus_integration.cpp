/**
 * @file    test_x6_plus_integration.cpp
 * @brief   推进风扇在整机 DriverHost 路径下的接入验收
 *
 * @note
 *   - 实例表直接取自 device/config/device.integration.json，只把 CAN 端点换成假设备：
 *     "两个实例共享一条逻辑总线、只用一个发射点"这件事只有经过 DriverHost 才看得见。
 *   - 不建线程、不打开真实总线；断言全落在"发了几帧、帧里是什么、哪条命令被拒"上。
 *   - 已获准上电使能：上电先走一次"双零 → 一帧 Ready → 双零"，之后长期零油门待命。
 */
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "km3/clock.hpp"
#include "km3/config.hpp"
#include "km3/driver_api.hpp"
#include "km3/driver_host.hpp"
#include "km3/hal/can_device.hpp"
#include "km3/hal/rs485_device.hpp"
#include "test_harness.hpp"
#include "x6_plus_protocol.hpp"

namespace {

using km3::BusEndpoint;
using km3::CanBackend;
using km3::CanBusStats;
using km3::CanCapabilities;
using km3::CanFilter;
using km3::CanFrame;
using km3::DeviceConfig;
using km3::DeviceStatus;
using km3::DeviceStatusEnum;
using km3::ErrorCode;
using km3::ICanDevice;
using km3::IRs485Device;
using km3::Result;
using km3::Status;
using km3::drivers::x6_plus::kChannelCount;
using km3::drivers::x6_plus::UnpackThrottle;

/** RawCommand 的 29 位标识：message type 20100 | 本端节点 0x64 */
constexpr std::uint32_t kRawCommandId = (20100U << 8U) | 0x64U;
constexpr std::uint16_t kStatus1Type = 20050U;
/** 4.4.3 Thr Ready Control(20012)：整条总线的执行器门控，未获准一帧都不许发 */
constexpr std::uint16_t kReadyControlType = 20012U;
constexpr std::uint8_t kLeftNode = 1U;
constexpr std::uint8_t kRightNode = 2U;
constexpr float kThrottlePercent = 50.0F;
/** 整机 Tick 间隔 1ms，油门周期 2.5ms：每 2.5ms 推进一格正好一帧 */
constexpr std::uint64_t kFramePeriodUs = 2500ULL;

/** 假 CAN 端点：记录发出的每一帧，按队列吐出注入的帧 */
class FakeCan final : public ICanDevice {
 public:
    const std::string& LogicalName() const noexcept override { return name_; }
    Status Open() noexcept override {
        open_ = true;
        return Status::Ok();
    }
    Status Close() noexcept override {
        open_ = false;
        return Status::Ok();
    }
    bool IsOpen() const noexcept override { return open_; }
    DeviceStatus StatusOf() const override {
        DeviceStatus status{};
        status.state = open_ ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed;
        return status;
    }
    CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
    CanCapabilities Capabilities() const override { return CanCapabilities{}; }
    Status Send(const CanFrame& frame) noexcept override {
        if (!open_) {
            return Status(ErrorCode::EDeviceOffline);
        }
        sent.push_back(frame);
        return Status::Ok();
    }
    Result<CanFrame> Receive(int /*timeout_ms*/) override {
        if (inbox.empty()) {
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        }
        CanFrame frame = inbox.front();
        inbox.pop_front();
        return Result<CanFrame>::Ok(frame);
    }
    Status SetFilters(const std::vector<CanFilter>& /*filters*/) override { return Status::Ok(); }
    CanBusStats Stats() const override { return CanBusStats{}; }
    Status RecoverFromBusOff() override { return Status::Ok(); }

    std::string name_{"can-1"};
    bool open_ = false;
    std::vector<CanFrame> sent;
    std::deque<CanFrame> inbox;
};

/** 传输工厂：为这条逻辑总线造一个假端点，并记下被调了几次 */
class FakeFactory final : public km3::driver::HostTransportFactory {
 public:
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint& /*endpoint*/) override {
        ++can_creates;
        if (can == nullptr) {
            return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EInvalidConfig);
        }
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::unique_ptr<ICanDevice>(can));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint& /*endpoint*/) override {
        ++serial_creates;
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EInvalidConfig);
    }

    FakeCan* can = nullptr;
    int can_creates = 0;
    int serial_creates = 0;
};

DeviceConfig IntegrationConfig() {
    DeviceConfig cfg{};
    auto loaded = km3::LoadConfigFile(std::string(KM3_REPO_ROOT) +
                                      "/device/config/device.integration.json");
    if (!loaded.ok()) {
        return cfg;
    }
    cfg = loaded.value();
    // 爬绳器走串口，这里只验风机：留下的是同一个 can-1 上的两条同步组实例。
    cfg.instances.erase(
        std::remove_if(cfg.instances.begin(), cfg.instances.end(),
                       [](const auto& instance) { return instance.model != "x6_plus"; }),
        cfg.instances.end());
    return cfg;
}

void PutLe16(CanFrame& frame, std::size_t offset, std::uint16_t value) {
    frame.data[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    frame.data[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

/** 29 位标识里的 message type 字段（优先级占更高位，节点号占低 8 位） */
std::uint16_t MessageTypeOf(const CanFrame& frame) {
    return static_cast<std::uint16_t>((frame.id >> 8U) & 0xFFFFU);
}

/** MSG1：转速 / 实测 PWM / 厂家状态字 */
CanFrame MakeStatus1(std::uint8_t node_id, std::uint16_t rpm, std::uint16_t pwm) {
    CanFrame frame{};
    frame.extended = true;
    frame.id = (static_cast<std::uint32_t>(kStatus1Type) << 8U) | node_id;
    frame.dlc = 7;
    PutLe16(frame, 0, rpm);
    PutLe16(frame, 2, pwm);
    PutLe16(frame, 4, 0);
    frame.data[6] = 0xC0;
    return frame;
}

/** 一次接入验收的完整现场：真实实例表 + 假端点 + 可控单调时钟 */
class Harness {
 public:
    Harness() {
        cfg_ = IntegrationConfig();
        can_ = new FakeCan();
        factory_.can = can_;
        boot_.bytes[0] = 0xA5U;
        boot_.bytes[15] = 0x5AU;
        started_ = host_.Start(cfg_, km3::driver::BuiltinDriverRegistry(), boot_, &factory_);
        base_us_ = km3::MonotonicUs() + 2000000ULL;
        now_us_ = base_us_;
    }
    ~Harness() { (void)host_.Close(); }

    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;

    const Status& started() const { return started_; }
    FakeCan& can() { return *can_; }
    const FakeCan& can() const { return *can_; }
    int can_creates() const { return factory_.can_creates; }
    int serial_creates() const { return factory_.serial_creates; }
    const std::vector<km3::driver::DriverCapability>& Capabilities() const {
        return host_.Capabilities();
    }

    /** 推进一格油门周期；时刻全用模拟值，避免测试真的等 1 秒 */
    void Advance(std::uint64_t delta_us = kFramePeriodUs) {
        now_us_ += delta_us;
        host_.Tick(now_us_);
    }

    /** 上电使能序走完再开始断言：双零 → 一帧 Ready → 双零 */
    void AdvancePastPowerOn() {
        for (int i = 0; i < 32 && !ReadySent(); ++i) {
            Advance();
        }
        for (int i = 0; i < 8; ++i) {
            Advance();
        }
    }

    /** 这一轮里已经发过使能帧没有 */
    bool ReadySent() const {
        return std::any_of(can().sent.begin(), can().sent.end(), [](const CanFrame& frame) {
            return MessageTypeOf(frame) == kReadyControlType;
        });
    }

    void FeedLeft(std::uint16_t rpm) { can_->inbox.push_back(MakeStatus1(kLeftNode, rpm, 0)); }
    void FeedBoth(std::uint16_t rpm) {
        FeedLeft(rpm);
        can_->inbox.push_back(MakeStatus1(kRightNode, rpm, 0));
    }

    Result<km3::driver::CommandTicket> Submit(km3::driver::InstanceId instance_id,
                                              float percent) {
        km3::driver::DriverCommand command{};
        command.instance_id = instance_id;
        command.operation = km3::driver::Operation::SetThrusterPercent;
        // 框架的命令没有命令号，驱动拿截止时刻当身份：每次都给不同的值，
        // 否则"同目标 + 同一截止时刻"会被当成保持重发，新命令根本不产生票据。
        command.deadline_mono_us = base_us_ + 10000000ULL + (++submit_seq_);
        command.payload = {km3::driver::PayloadKind::Percent, percent,
                           km3::driver::Direction::Up, false, 0, 0};
        return host_.Submit(command);
    }

    std::vector<km3::driver::ResultEvent> DrainEvents() {
        std::vector<km3::driver::ResultEvent> events;
        for (;;) {
            auto event = host_.PollResult();
            if (!event.ok()) {
                break;
            }
            events.push_back(event.value());
        }
        return events;
    }

 private:
    DeviceConfig cfg_{};
    FakeCan* can_ = nullptr;
    FakeFactory factory_{};
    km3::driver::BootId boot_{};
    km3::driver::DriverHost host_{};
    Status started_{};
    std::uint64_t base_us_ = 0;
    std::uint64_t now_us_ = 0;
    std::uint64_t submit_seq_ = 0;
};

bool HasPhase(const std::vector<km3::driver::ResultEvent>& events, km3::driver::Phase phase,
              ErrorCode error) {
    return std::any_of(events.begin(), events.end(), [&](const auto& event) {
        return event.phase == phase && event.error == error;
    });
}

}  // namespace

/* ==== 1. 真实集成配置：两条推进器落在同一条逻辑总线上 ==== */

KM3_TEST(integration_config_puts_both_thrusters_on_one_endpoint) {
    Harness harness;
    KM3_REQUIRE(harness.started().ok());

    // 同一条逻辑总线只建一个端点：RawCommand 是广播帧，两个端点就会各发一帧。
    KM3_CHECK_EQ(harness.can_creates(), 1);
    KM3_CHECK_EQ(harness.serial_creates(), 0);

    const auto& caps = harness.Capabilities();
    KM3_REQUIRE(caps.size() == 2U);
    const bool left = std::any_of(caps.begin(), caps.end(), [](const auto& cap) {
        return cap.runtime_id == "thruster.left" && cap.model == "x6_plus" && cap.available;
    });
    const bool right = std::any_of(caps.begin(), caps.end(), [](const auto& cap) {
        return cap.runtime_id == "thruster.right" && cap.model == "x6_plus" && cap.available;
    });
    KM3_CHECK(left);
    KM3_CHECK(right);
}

/* ==== 2. 上电闸门：一帧使能，其余全是零油门 ==== */

KM3_TEST(power_on_sequence_enables_once_then_holds_zero) {
    Harness harness;
    KM3_REQUIRE(harness.started().ok());

    // 整整一秒的周期点，没有命令：上电序走完就该长期零油门待命。
    for (int i = 0; i < 400; ++i) {
        harness.Advance();
    }
    // 挂在发射点上就会按节拍出帧：停发等于让电调失去指令流，这个阶段该有的形状是"发零"。
    KM3_REQUIRE(!harness.can().sent.empty());

    std::size_t ready_frames = 0;
    std::uint16_t channels[kChannelCount] = {};
    for (const auto& frame : harness.can().sent) {
        // 使能帧只在整机上电时补一次，之后不许再出现第二条使能路径。
        if (MessageTypeOf(frame) == kReadyControlType) {
            ++ready_frames;
            continue;
        }
        KM3_REQUIRE(MessageTypeOf(frame) == 20100U);
        UnpackThrottle(frame.data.data(), channels);
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            KM3_CHECK_EQ(channels[i], 0U);
        }
    }
    KM3_CHECK_EQ(ready_frames, 1U);
}

/* ==== 3. 周期下发：400Hz，且两路永远同值 ==== */

KM3_TEST(group_sends_400hz_frames_with_equal_channels) {
    Harness harness;
    KM3_REQUIRE(harness.started().ok());

    harness.AdvancePastPowerOn();   // 上电使能序走完，之后才是常规下发
    harness.FeedBoth(5200);
    harness.Advance();          // 遥测进快照，两路就绪
    KM3_REQUIRE(harness.Submit(1, kThrottlePercent).ok());
    harness.Advance();          // 派发命令
    (void)harness.DrainEvents();

    const std::size_t before = harness.can().sent.size();
    for (int i = 0; i < 400; ++i) {
        harness.Advance();
    }
    const std::size_t frames = harness.can().sent.size() - before;

    // 标称 400Hz：一秒 400 帧，节拍门只允许一个容差内的偏差
    KM3_CHECK(frames >= 395U);
    KM3_CHECK(frames <= 405U);

    // 每一帧都必须是同一个 RawCommand，且装桨的两路完全相等
    std::uint16_t channels[kChannelCount] = {};
    std::uint16_t peak = 0;
    for (std::size_t i = before; i < harness.can().sent.size(); ++i) {
        const CanFrame& frame = harness.can().sent[i];
        KM3_CHECK_EQ(frame.id, kRawCommandId);
        KM3_CHECK_EQ(frame.dlc, 8U);
        UnpackThrottle(frame.data.data(), channels);
        KM3_CHECK_EQ(channels[0], channels[1]);
        KM3_CHECK_EQ(channels[2], 0U);
        KM3_CHECK_EQ(channels[3], 0U);
        peak = std::max(peak, channels[0]);
    }
    // 斜坡仍在爬升没关系，但必须真的给了油门
    KM3_CHECK(peak > 0U);
}

/* ==== 4. 整组就绪门：缺一路反馈就不许给非零 ==== */

KM3_TEST(group_ready_gate_rejects_nonzero_until_both_axes_report) {
    Harness harness;
    KM3_REQUIRE(harness.started().ok());

    harness.AdvancePastPowerOn();   // 上电使能序走完，两路都还没有遥测
    harness.FeedLeft(5200);     // 只让左路有反馈
    harness.Advance();

    KM3_REQUIRE(harness.Submit(1, kThrottlePercent).ok());
    harness.Advance();          // 派发：整组未就绪
    const auto rejected = harness.DrainEvents();
    KM3_CHECK(HasPhase(rejected, km3::driver::Phase::Failed, ErrorCode::EDeviceOffline));

    // 补上右路遥测之后才允许整组给油
    harness.FeedBoth(5200);
    harness.Advance();
    harness.Advance();
    KM3_REQUIRE(harness.Submit(1, kThrottlePercent).ok());
    // 同一个 Tick 里"实例 Tick"在派发之前：先把命令派下去，再过几格才有一帧带着新目标出来，
    // 斜坡在目标落地的那一格还停在零，必须等到下一格线上值不为零才会报 Sent。
    for (int i = 0; i < 4; ++i) {
        harness.Advance();
    }
    const auto accepted = harness.DrainEvents();
    const bool advanced = std::any_of(accepted.begin(), accepted.end(), [](const auto& event) {
        return event.phase == km3::driver::Phase::Sent ||
               event.phase == km3::driver::Phase::Confirmed;
    });
    KM3_CHECK(advanced);
}

KM3_TEST_MAIN()
