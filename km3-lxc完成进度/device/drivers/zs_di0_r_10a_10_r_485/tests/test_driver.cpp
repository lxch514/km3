/**
 * @file    test_driver.cpp
 * @brief   继电器板型号离线测试：伪终端模拟一台十路继电器从站，直接驱动真实驱动
 *
 * @hardware
 *   型号：ZS-DI0-R-10A-10-R-485
 *   ID  ：0x12（站号 18，用户确认）
 *   端口：伪终端代替逻辑总线 rs485-1，不触碰任何物理串口
 *   波特率：9600，8N1
 *   通信协议：Modbus RTU（FC01 读线圈 / FC05 写单线圈）
 *
 * @note
 *   - 只证明协议顺序、互锁、写后回读、票证与故障隔离；不代表电气或机械验收。
 *   - 静默从站（未上电）必须只算设备级故障，共用的物理口不得被毒化。
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "km3/clock.hpp"
#include "km3/hal/serial_rs485_device.hpp"
#include "relay_pty_fixture.hpp"
#include "relay_config.hpp"
#include "relay_driver.hpp"
#include "test_harness.hpp"

using namespace km3;
namespace relay = km3::drivers::zs_di0_r_10a_10_r_485;
namespace fixture = km3test::port;

namespace {

constexpr std::uint8_t kSlave = 18;      // 用户确认的站号 0x12
constexpr std::uint16_t kForward = 3;    // 通道 3 吸合＝正转
constexpr std::uint16_t kReverse = 4;    // 通道 4 吸合＝反转
constexpr std::uint16_t kForwardBit = (1U << (kForward - 1)) | (1U << 4);
constexpr std::uint16_t kReverseBit = (1U << (kReverse - 1)) | (1U << 5);

// 从站模拟器：只实现 FC01 读线圈与 FC05 写单线圈，故障注入靠四个开关。
// 目录里没有真实串口：PtyServer 只分配一对 /dev/pts，用完即弃。
struct Simulator {
    mutable std::mutex mutex;
    std::uint16_t coils = 0;
    std::atomic<bool> silent{false};         // 完全不应答：模拟继电器没上电
    std::atomic<bool> ignore_on{false};      // 回显成功但吸合未生效
    std::atomic<bool> ignore_off{false};     // 回显成功但断开未生效（触点粘死）
    std::atomic<bool> stuck_both{false};     // 回读恒为 3、4 同时吸合：模拟互锁失效
    std::atomic<bool> reject_batch{false};
    std::atomic<bool> corrupt_batch{false};
    std::atomic<int> wrong_batch_field{0};
    std::atomic<bool> drop_on_reply{false};
    std::atomic<int> bad_crc{0};             // 主站发来的帧 CRC 不符的次数

    std::uint16_t Coils() const {
        std::lock_guard<std::mutex> lock(mutex);
        return coils;
    }
    void SetCoils(std::uint16_t value) {
        std::lock_guard<std::mutex> lock(mutex);
        coils = value;
    }
};

bool CrcMatches(const fixture::Bytes& request) {
    if (request.size() < 4) return false;
    fixture::Bytes body(request.begin(), request.end() - 2);
    fixture::Crc(body);
    return body == request;
}

fixture::Bytes Handle(Simulator& simulator, const fixture::Bytes& request) {
    if (simulator.silent.load()) return {};
    if (request.size() < 8 || request[0] != kSlave) return {};
    if (!CrcMatches(request)) ++simulator.bad_crc;
    const auto function = request[1];
    if (function == 0x01) {
        const unsigned count = request[5];
        const std::size_t bytes = (count + 7U) / 8U;
        const auto bits = simulator.stuck_both.load()
                              ? static_cast<std::uint16_t>(kForwardBit | kReverseBit)
                              : simulator.Coils();
        fixture::Bytes reply{kSlave, 0x01, static_cast<std::uint8_t>(bytes)};
        for (std::size_t i = 0; i < bytes; ++i)
            reply.push_back(static_cast<std::uint8_t>((bits >> (8U * i)) & 0xffU));
        fixture::Crc(reply);
        return reply;
    }
    if (function == 0x0f) {
        if (simulator.reject_batch.load()) {
            fixture::Bytes error{kSlave, 0x8f, 0x01};
            fixture::Crc(error);
            return error;
        }
        if (request.size() != 10 || request[2] != 0 || request[3] != 2 ||
            request[4] != 0 || request[5] != 4 || request[6] != 1) {
            ++simulator.bad_crc;
            return {};
        }
        const auto desired = static_cast<std::uint16_t>(request[7] << 2U);
        std::lock_guard<std::mutex> lock(simulator.mutex);
        const auto previous = simulator.coils;
        const auto next = static_cast<std::uint16_t>((previous & ~0x3cU) | desired);
        const auto keep_on = simulator.ignore_off.load() ? previous : 0;
        const auto allowed_on = simulator.ignore_on.load() ? previous : 0x3ffU;
        simulator.coils = static_cast<std::uint16_t>((next & allowed_on) | keep_on);
        fixture::Bytes reply{kSlave, 0x0f, 0, 2, 0, 4};
        const auto wrong = simulator.wrong_batch_field.load();
        if (wrong > 0 && wrong <= 4) reply[wrong == 1 ? 0 : wrong == 2 ? 1 : wrong == 3 ? 3 : 5] ^= 1;
        fixture::Crc(reply);
        if (simulator.corrupt_batch.load()) reply.back() ^= 0x01;
        if (simulator.drop_on_reply.load() && desired != 0) return {};
        return reply;
    }
    if (function == 0x05) {
        const unsigned address = static_cast<unsigned>(request[2]) * 256U + request[3];
        const bool on = request[4] == 0xffU;
        const bool ignored = on ? simulator.ignore_on.load() : simulator.ignore_off.load();
        if (!ignored && address < 16U) {
            std::lock_guard<std::mutex> lock(simulator.mutex);
            if (on) simulator.coils = static_cast<std::uint16_t>(simulator.coils | (1U << address));
            else simulator.coils = static_cast<std::uint16_t>(simulator.coils & ~(1U << address));
        }
        return request;  // FC05 回显
    }
    return {};
}

relay::RelayConfig Config(std::uint32_t gap_ms = 5, std::uint32_t poll_us = 1000) {
    relay::RelayConfig config;
    config.instance_id = 30;
    config.slave = kSlave;
    config.channel_count = 10;
    config.forward_channel = kForward;
    config.reverse_channel = kReverse;
    config.forward_pair_channel = 5;
    config.reverse_pair_channel = 6;
    config.max_age_ms = 1000;
    config.poll_interval_us = poll_us;
    config.reversal_gap_ms = gap_ms;
    config.stop_policy_approved = true;
    return config;
}

driver::BootId Boot() {
    driver::BootId boot{};
    boot.bytes[0] = 0x5a;
    boot.bytes[15] = 0x01;
    return boot;
}

// 一套完整的离线环境：模拟从站 + 共享 HAL 串口（伪终端模式）+ 真实驱动。
struct Rig {
    Simulator simulator;
    fixture::PtyServer server;
    std::unique_ptr<SerialRs485Device> device;
    std::unique_ptr<relay::RelayDriver> driver;

    explicit Rig(relay::RelayConfig config = Config(), int read_timeout_ms = 100) {
        server.Start([this](const fixture::Bytes& request) { return Handle(simulator, request); });
        SerialConfig serial{};
        serial.baudrate = 9600;
        serial.data_bits = 8;
        serial.stop_bits = 1;
        serial.parity = 'N';
        serial.read_timeout_ms = read_timeout_ms;
        serial.direction_delay_us = 0;
        device = std::make_unique<SerialRs485Device>("rs485-1", server.Path(),
                                                     Rs485Backend::NativeSerial, serial,
                                                     SerialDirectionMode::PseudoTerminal);
        KM3_CHECK(device->Open().ok());
        driver = std::make_unique<relay::RelayDriver>(config, Boot(), *device);
        KM3_CHECK(driver->ConfigurationStatus().ok());
    }

    // 排空到票据终态；单测没有 host 的 Tick，每次 PollResult 推进一个状态。
    driver::Phase Run(driver::CommandTicket ticket, int loops = 20000) {
        for (int i = 0; i < loops; ++i) {
            for (;;) {
                auto event = driver->PollResult();
                if (!event.ok()) break;
                const auto item = event.value();
                if (item.ticket != ticket) continue;
                if (item.phase == driver::Phase::Confirmed ||
                    item.phase == driver::Phase::Failed || item.phase == driver::Phase::Unknown) {
                    last_error = item.error;
                    return item.phase;
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return driver::Phase::Unknown;
    }

    // 只推进驱动自己的状态机（空闲时就是纯读巡检），不提交任何票据。
    void Pump(int rounds) {
        for (int i = 0; i < rounds; ++i) {
            while (driver->PollResult().ok()) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    driver::Phase Submit(std::uint16_t channel, bool enabled,
                         std::uint64_t budget_us = 2000000) {
        driver::DriverCommand command{};
        command.instance_id = 30;
        command.operation = driver::Operation::SetRelayChannel;
        command.deadline_mono_us = MonotonicUs() + budget_us;
        command.payload.kind = driver::PayloadKind::Channel;
        command.payload.channel = channel;
        command.payload.enabled = enabled;
        const auto ticket = driver->Submit(command);
        if (!ticket.ok()) {
            last_submit_code = ticket.code();
            return driver::Phase::Failed;
        }
        return Run(ticket.value());
    }

    driver::Phase Stop(std::uint64_t budget_us = 2000000) {
        driver::StopRequest request{};
        request.instance_id = 30;
        request.reason = driver::StopReason::Shutdown;
        request.deadline_mono_us = MonotonicUs() + budget_us;
        const auto ticket = driver->RequestStop(request);
        if (!ticket.ok()) {
            last_submit_code = ticket.code();
            return driver::Phase::Failed;
        }
        return Run(ticket.value());
    }

    ErrorCode last_error = ErrorCode::Ok;
    ErrorCode last_submit_code = ErrorCode::Ok;
};

// 把请求日志压成“功能码 + 地址 + 值”的可读序列，用于顺序断言。
struct Step {
    std::uint8_t function;
    unsigned address;
    bool on;
};
std::vector<Step> Steps(const std::vector<fixture::Bytes>& requests) {
    std::vector<Step> steps;
    for (const auto& request : requests) {
        if (request.size() < 8) continue;
        const unsigned address = static_cast<unsigned>(request[2]) * 256U + request[3];
        if (request[1] == 0x0f && request.size() == 10) {
            for (unsigned bit = 0; bit < 4; ++bit)
                steps.push_back({0x05, address + bit, (request[7] & (1U << bit)) != 0});
        } else steps.push_back({request[1], address, request[4] == 0xffU});
    }
    return steps;
}

}  // namespace

KM3_TEST(config_rejects_inconsistent_channels_and_missing_keys) {
    auto config = Config();
    KM3_CHECK(relay::ValidateRelayConfig(config).ok());
    config.forward_channel = config.reverse_channel;
    KM3_CHECK(!relay::ValidateRelayConfig(config).ok());
    config = Config();
    config.reversal_gap_ms = 0;
    KM3_CHECK(!relay::ValidateRelayConfig(config).ok());
    config = Config();
    config.slave = 0;
    KM3_CHECK(!relay::ValidateRelayConfig(config).ok());
    config = Config();
    config.forward_channel = 11;
    KM3_CHECK(!relay::ValidateRelayConfig(config).ok());
    // 新鲜度窗口不大于一个巡检间隔：正常在线也会周期性判陈旧，必须拒绝。
    config = Config();
    config.max_age_ms = 500;
    config.poll_interval_us = 500000;
    KM3_CHECK(!relay::ValidateRelayConfig(config).ok());

    const std::string good =
        "instance_id=30\nslave=18\nchannel_count=10\nforward_channel=3\nreverse_channel=4\nforward_pair_channel=5\nreverse_pair_channel=6\n"
        "max_age_ms=500\npoll_interval_us=200000\nreversal_gap_ms=250\n";
    const auto parsed = relay::ParseRelayConfig(good);
    KM3_CHECK(parsed.ok());
    KM3_CHECK_EQ(parsed.value().slave, 18U);
    KM3_CHECK_EQ(parsed.value().forward_channel, 3U);
    KM3_CHECK_EQ(parsed.value().channel_count, 10U);
    // 停止策略批准位不能写在型号文件里。
    KM3_CHECK(!relay::ParseRelayConfig(good + "stop_policy_approved=1\n").ok());
    // 缺一条就拒绝，不静默用默认值。
    KM3_CHECK(!relay::ParseRelayConfig(
                  "instance_id=30\nslave=18\nchannel_count=10\nforward_channel=3\n"
                  "reverse_channel=4\nmax_age_ms=500\npoll_interval_us=200000\n")
                  .ok());
}

KM3_TEST(forward_engages_only_forward_channel) {
    Rig rig;
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.simulator.Coils(), kForwardBit);
    KM3_CHECK(rig.driver->Direction() == relay::BrushDirection::Forward);
    // 只允许写通道 3，且每一帧 CRC 都必须正确。
    for (const auto& step : Steps(rig.server.Requests()))
        if (step.function == 0x05 && step.on) KM3_CHECK(step.address == 2U || step.address == 4U);
    KM3_CHECK_EQ(rig.simulator.bad_crc.load(), 0);
}

KM3_TEST(reverse_after_forward_breaks_then_waits_then_engages) {
    Rig rig(Config(200));  // 换向间隔 200 ms，便于验证等待确实发生
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    const auto started = MonotonicUs();
    KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
    const auto elapsed_us = MonotonicUs() - started;
    KM3_CHECK_EQ(rig.simulator.Coils(), kReverseBit);
    // 换向必须先断开、回读确认、等过间隔，再吸合另一路。
    const auto steps = Steps(rig.server.Requests());
    std::size_t off = steps.size(), read = steps.size(), on = steps.size();
    for (std::size_t i = 0; i < steps.size(); ++i) {
        if (off == steps.size() && steps[i].function == 0x05 &&
            steps[i].address == static_cast<unsigned>(kForward - 1) && !steps[i].on)
            off = i;
        if (off != steps.size() && read == steps.size() && i > off && steps[i].function == 0x01)
            read = i;
        if (read != steps.size() && on == steps.size() && i > read && steps[i].function == 0x05 &&
            steps[i].address == static_cast<unsigned>(kReverse - 1) && steps[i].on)
            on = i;
    }
    KM3_CHECK(off != steps.size());
    KM3_CHECK(read != steps.size());
    KM3_CHECK(on != steps.size());
    // 换向间隔是可配置的正值，必须真的等过。
    KM3_CHECK(elapsed_us >= 200000U);
}

KM3_TEST(reverse_after_stop_waits_the_reversal_gap) {
    Rig rig(Config(200));  // 换向间隔 200 ms，便于验证等待确实发生
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    KM3_CHECK(rig.Stop() == driver::Phase::Confirmed);
    const auto started = MonotonicUs();
    KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
    const auto elapsed_us = MonotonicUs() - started;
    KM3_CHECK_EQ(rig.simulator.Coils(), kReverseBit);
    // 跨票据换向也要等满间隔：不能因为上一张停止票已经把通道3断开就直接吸合通道4。
    KM3_CHECK(elapsed_us >= 150000U);
}

KM3_TEST(same_direction_restart_after_stop_is_not_delayed) {
    Rig rig(Config(200));
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    KM3_CHECK(rig.Stop() == driver::Phase::Confirmed);
    const auto started = MonotonicUs();
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    // 同向重启不套换向间隔，保持原有手感。
    KM3_CHECK(MonotonicUs() - started < 150000U);
    KM3_CHECK_EQ(rig.simulator.Coils(), kForwardBit);
}

KM3_TEST(stop_opens_every_channel_and_confirms_by_readback) {
    Rig rig;
    rig.simulator.SetCoils(0x0016);  // 预先吸合通道 2、3：停止必须把这些输出都清掉
    KM3_CHECK(rig.Stop() == driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.simulator.Coils(), static_cast<std::uint16_t>(0));
    KM3_CHECK(rig.driver->Direction() == relay::BrushDirection::Idle);
    KM3_CHECK_EQ(rig.simulator.bad_crc.load(), 0);
}

KM3_TEST(expired_stop_opens_the_brush_channel_first_and_finishes_afterwards) {
    Rig rig;
    rig.simulator.SetCoils(kForwardBit);  // 只有毛刷正转这一路真的吸合
    // 预算 0：票据一进场就已逾期，只能盲写。旧实现会先写通道1然后按超时收尾，把通道3 留在吸合。
    KM3_CHECK(rig.Stop(0) == driver::Phase::Unknown);
    // 第一笔写帧必须是通道3：毛刷两路排在无关通道前面。
    for (const auto& step : Steps(rig.server.Requests())) {
        if (step.function != 0x05) continue;
        KM3_CHECK_EQ(step.address, static_cast<unsigned>(kForward - 1));
        KM3_CHECK(!step.on);
        break;
    }
    // 票据已经以 Unknown 收尾，但没写完的 OFF 不能跟着丢：转成空闲收尾继续做。
    // 批量OFF可能已一次清完毛刷组；其余通道仍由空闲收尾清理。
    rig.Pump(12);
    KM3_CHECK_EQ(rig.simulator.Coils(), static_cast<std::uint16_t>(0));
    // 收尾做完就重新开放吸合，不留下永久阻塞。
    KM3_CHECK_EQ(rig.driver->Diagnostics().forced_off, static_cast<std::uint16_t>(0));
    KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
}

KM3_TEST(stop_on_an_already_open_relay_does_not_arm_a_cleanup) {
    Rig rig;
    KM3_CHECK(rig.Stop() == driver::Phase::Confirmed);
    // 本来就全断：不许排出十路重写，也不许因此挡住后面的正常吸合。
    KM3_CHECK_EQ(rig.driver->Diagnostics().forced_off, static_cast<std::uint16_t>(0));
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
}

KM3_TEST(other_channels_are_rejected_without_any_frame) {
    Rig rig;
    for (unsigned channel : {1U, 2U, 5U, 6U, 7U, 8U, 9U, 10U}) {
        driver::DriverCommand command{};
        command.instance_id = 30;
        command.operation = driver::Operation::SetRelayChannel;
        command.deadline_mono_us = MonotonicUs() + 1000000;
        command.payload.kind = driver::PayloadKind::Channel;
        command.payload.channel = static_cast<std::uint16_t>(channel);
        command.payload.enabled = true;
        const auto rejected = rig.driver->Submit(command);
        KM3_CHECK(!rejected.ok());
        KM3_CHECK_EQ(rejected.code(), ErrorCode::ECommandRejected);
    }
    KM3_CHECK(rig.server.Requests().empty());
}

KM3_TEST(interlock_fault_blocks_engagement_until_both_off_read_back) {
    Rig rig;
    rig.simulator.stuck_both.store(true);  // 回读恒为 3、4 同时吸合
    rig.Pump(4);
    KM3_CHECK(rig.driver->Diagnostics().interlock_fault);

    driver::DriverCommand command{};
    command.instance_id = 30;
    command.operation = driver::Operation::SetRelayChannel;
    command.deadline_mono_us = MonotonicUs() + 1000000;
    command.payload.kind = driver::PayloadKind::Channel;
    command.payload.channel = kForward;
    command.payload.enabled = true;
    const auto rejected = rig.driver->Submit(command);
    KM3_CHECK(!rejected.ok());
    KM3_CHECK_EQ(rejected.code(), ErrorCode::ECommandRejected);

    // 回读证明两路都断了之后才重新开放吸合。
    rig.simulator.stuck_both.store(false);
    rig.simulator.SetCoils(0);
    rig.Pump(4);
    KM3_CHECK(!rig.driver->Diagnostics().interlock_fault);
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
}

KM3_TEST(both_on_read_is_opened_at_once_without_waiting_for_a_ticket) {
    Rig rig;
    // 通道3、4 任何时刻都不许同时吸合：一读到就立刻把两路断开，
    // 既不宽限到下一次回读，也不等新票据来收尾。
    rig.simulator.SetCoils(static_cast<std::uint16_t>(kForwardBit | kReverseBit));
    rig.Pump(3);
    KM3_CHECK_EQ(rig.simulator.Coils(), static_cast<std::uint16_t>(0));
    // 回读证明两路都断之后自愈，可以重新吸合。
    rig.Pump(3);
    KM3_CHECK(!rig.driver->Diagnostics().interlock_fault);
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
}

KM3_TEST(write_echo_without_readback_change_reports_unknown) {
    Rig rig;
    rig.simulator.ignore_on.store(true);  // 回显成功但线圈不动
    const auto phase = rig.Submit(kForward, true);
    // 写了却没读到：只能报未知，绝不报“已吸合”。
    KM3_CHECK(phase == driver::Phase::Unknown);
    KM3_CHECK_EQ(rig.last_error, ErrorCode::EVerifyFailed);
}

KM3_TEST(silent_slave_session_is_rebuilt_then_probed_slowly) {
    Rig rig(Config(), 20);  // 短读超时：让“失败 -> 重建”的节奏在测试时间内跑完
    rig.simulator.silent.store(true);
    // 半双工没有事务标识：从站不答时 HAL 必然毒化共用口（迟到应答不能与新请求区分）。
    // 本驱动的责任是把口重建出来交还给同口的爬绳器，并把离线探测降频。
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Failed);

    // 前几次失败按 1s/2s 退避探测，每次都要重建一次共用口。
    const auto deadline = MonotonicUs() + 4000000;
    while (MonotonicUs() < deadline && rig.device->Stats().sessions_recovered < 3U) {
        rig.Pump(2);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    KM3_REQUIRE(rig.device->Stats().sessions_recovered >= 3U);

    // 到达离线阈值后进入低频巡检：口被交还出去，且短时间内不再反复重建。
    const auto stable = rig.device->Stats().sessions_recovered;
    for (int i = 0; i < 10; ++i) {
        rig.Pump(2);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    KM3_CHECK_EQ(rig.device->Stats().sessions_recovered, stable);
    KM3_CHECK(!rig.device->IsPoisoned());

    // 从站恢复后仍能重新动作，不需要换对象或重启进程。
    rig.simulator.silent.store(false);
    driver::Phase recovered = driver::Phase::Unknown;
    for (int attempt = 0; attempt < 6 && recovered != driver::Phase::Confirmed; ++attempt) {
        recovered = rig.Submit(kForward, true);
        if (recovered != driver::Phase::Confirmed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            rig.Pump(2);
        }
    }
    KM3_CHECK(recovered == driver::Phase::Confirmed);
}

KM3_TEST(idle_polling_is_read_only) {
    Rig rig;
    rig.Pump(8);
    const auto requests = rig.server.Requests();
    KM3_CHECK(!requests.empty());
    for (const auto& step : Steps(requests)) KM3_CHECK_EQ(step.function, 0x01);
}

KM3_TEST(repeated_forward_stop_forward_never_leaks_tickets) {
    Rig rig;
    for (int round = 0; round < 100; ++round) {
        KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
        KM3_CHECK(rig.Stop() == driver::Phase::Confirmed);
    }
    KM3_CHECK_EQ(rig.simulator.Coils(), static_cast<std::uint16_t>(0));
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.simulator.Coils(), kForwardBit);
}

KM3_TEST(repeated_reverse_stop_reverse_never_leaks_tickets) {
    Rig rig;
    for (int round = 0; round < 100; ++round) {
        KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
        KM3_CHECK(rig.Stop() == driver::Phase::Confirmed);
    }
    KM3_CHECK_EQ(rig.simulator.Coils(), static_cast<std::uint16_t>(0));
    KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.simulator.Coils(), kReverseBit);
}

KM3_TEST(stuck_contact_stop_does_not_claim_stopped) {
    Rig rig;
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    rig.simulator.ignore_off.store(true);  // 触点粘死：写断开无效
    const auto phase = rig.Stop();
    // 回读不成立就只能报未知，不能宣称已停。
    KM3_CHECK(phase == driver::Phase::Unknown || phase == driver::Phase::Failed);
    KM3_CHECK(rig.driver->Direction() != relay::BrushDirection::Idle);
}

KM3_TEST(stop_keeps_trying_until_its_budget_when_the_read_fails) {
    // 停止是安全方向：第一次回读失败就把停止票据丢掉，等于毛刷继续转。
    // 这里要求停止在预算内反复重试，只有预算用尽才下结论（届时按十路全断盲写）。
    Rig rig(Config(), 20);
    rig.simulator.SetCoils(kForwardBit);
    rig.simulator.silent.store(true);
    const auto started = MonotonicUs();
    const auto phase = rig.Stop(600000);
    const auto elapsed = MonotonicUs() - started;
    KM3_CHECK(phase != driver::Phase::Confirmed);
    KM3_CHECK(elapsed >= 400000);
    KM3_CHECK(elapsed < 1500000);
    // 从站恢复后仍能把十路真正断掉，不需要换对象或重启进程。
    rig.simulator.silent.store(false);
    driver::Phase stopped = driver::Phase::Unknown;
    for (int attempt = 0; attempt < 6 && stopped != driver::Phase::Confirmed; ++attempt) {
        stopped = rig.Stop();
        if (stopped != driver::Phase::Confirmed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            rig.Pump(2);
        }
    }
    KM3_CHECK(stopped == driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.simulator.Coils(), static_cast<std::uint16_t>(0));
}

// 逐路回读位图：界面据此显示方向，未回读就不声明，避免把“没读到”显示成“停止”。
KM3_TEST(snapshot_publishes_per_channel_readback_bitmap) {
    Rig rig;
    driver::DriverSnapshot snapshot{};
    KM3_CHECK(rig.driver->ReadSnapshot(30, snapshot).ok());
    KM3_CHECK((snapshot.measured_fields &
               driver::FieldMask(driver::ValueField::OutputBitmap)) == 0);
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    KM3_CHECK(rig.driver->ReadSnapshot(30, snapshot).ok());
    KM3_CHECK((snapshot.measured_fields &
               driver::FieldMask(driver::ValueField::OutputBitmap)) != 0);
    KM3_CHECK_EQ(snapshot.measured.output_bitmap, static_cast<std::uint32_t>(kForwardBit));
    KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
    KM3_CHECK(rig.driver->ReadSnapshot(30, snapshot).ok());
    KM3_CHECK_EQ(snapshot.measured.output_bitmap, static_cast<std::uint32_t>(kReverseBit));
    KM3_CHECK(rig.Stop() == driver::Phase::Confirmed);
    KM3_CHECK(rig.driver->ReadSnapshot(30, snapshot).ok());
    KM3_CHECK_EQ(snapshot.measured.output_bitmap, static_cast<std::uint32_t>(0));
}

KM3_TEST(pair_missing_or_crossed_is_not_a_valid_direction) {
    for (const auto bits : {0x04U, 0x10U, 0x08U, 0x20U, 0x24U, 0x18U}) {
        Rig rig;
        rig.simulator.SetCoils(static_cast<std::uint16_t>(bits));
        rig.Pump(1);
        KM3_CHECK(rig.driver->Diagnostics().interlock_fault);
        KM3_CHECK(rig.driver->Direction() == relay::BrushDirection::Idle);
        rig.Pump(4);
        KM3_CHECK_EQ(rig.simulator.Coils(), 0U);
    }
}
KM3_TEST(off_opens_the_entire_requested_pair) {
    Rig rig;
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    KM3_CHECK(rig.Submit(kReverse, false) == driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.simulator.Coils(), kForwardBit);
    KM3_CHECK(rig.Submit(kForward, false) == driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.simulator.Coils(), 0U);
}
KM3_TEST(batch_frame_updates_only_owned_four_coils) {
    Rig rig;
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Confirmed);
    bool found = false;
    for (const auto& frame : rig.server.Requests()) {
        if (frame[1] != 0x0f) continue;
        KM3_CHECK_EQ(frame.size(), 10U);
        KM3_CHECK_EQ(frame[3], 2U);
        KM3_CHECK_EQ(frame[5], 4U);
        KM3_CHECK_EQ(frame[6], 1U);
        KM3_CHECK_EQ(frame[7], 5U);
        KM3_CHECK(CrcMatches(frame));
        found = true;
    }
    KM3_CHECK(found);
}
KM3_TEST(batch_exception_is_rejected_without_poisoning_shared_bus) {
    Rig rig;
    rig.simulator.reject_batch.store(true);
    KM3_CHECK(rig.Submit(kForward, true) != driver::Phase::Confirmed);
    KM3_CHECK_EQ(rig.last_error, ErrorCode::ECommandRejected);
    KM3_CHECK(!rig.device->IsPoisoned());
    KM3_CHECK_EQ(rig.device->Stats().timeouts, 0U);
    rig.simulator.reject_batch.store(false);
    rig.Pump(4);
    KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
}
KM3_TEST(batch_bad_crc_never_confirms_and_leaves_off_cleanup) {
    Rig rig;
    rig.simulator.corrupt_batch.store(true);
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Unknown);
    KM3_CHECK_EQ(rig.last_error, ErrorCode::EVerifyFailed);
    KM3_CHECK(rig.driver->Diagnostics().forced_off != 0);
    KM3_CHECK(rig.device->IsPoisoned());
    rig.simulator.corrupt_batch.store(false);
    rig.Pump(200);
    KM3_CHECK(rig.device->Stats().sessions_recovered >= 1U);
    KM3_CHECK_EQ(rig.simulator.Coils(), 0U);
    unsigned on_frames = 0;
    for (const auto& request : rig.server.Requests())
        if (request[1] == 0x0f && request[7] != 0) ++on_frames;
    KM3_CHECK_EQ(on_frames, 1U);
}
KM3_TEST(on_timeout_does_not_replay_on_and_cleans_up_after_recovery) {
    Rig rig(Config(), 20);
    rig.simulator.drop_on_reply.store(true);
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Unknown);
    KM3_CHECK_EQ(rig.simulator.Coils(), kForwardBit);
    rig.Pump(200);
    KM3_CHECK_EQ(rig.simulator.Coils(), 0U);
    unsigned on_frames = 0;
    for (const auto& request : rig.server.Requests())
        if (request[1] == 0x0f && request[7] != 0) ++on_frames;
    KM3_CHECK_EQ(on_frames, 1U);
}
KM3_TEST(batch_mismatched_identity_function_address_count_are_never_confirmed) {
    for (int field = 1; field <= 4; ++field) {
        Rig rig;
        rig.simulator.wrong_batch_field.store(field);
        KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Unknown);
        KM3_CHECK_EQ(rig.last_error, ErrorCode::EVerifyFailed);
        KM3_CHECK(rig.device->IsPoisoned());
        rig.simulator.wrong_batch_field.store(0);
        rig.Pump(200);
        KM3_CHECK(rig.device->Stats().sessions_recovered >= 1U);
        KM3_CHECK_EQ(rig.simulator.Coils(), 0U);
        unsigned on_frames = 0;
        for (const auto& request : rig.server.Requests())
            if (request[1] == 0x0f && request[7] != 0) ++on_frames;
        KM3_CHECK_EQ(on_frames, 1U);
    }
}
KM3_TEST(uncertain_on_still_requires_gap_after_off_cleanup) {
    Rig rig(Config(1000), 20);
    rig.simulator.drop_on_reply.store(true);
    KM3_CHECK(rig.Submit(kForward, true) == driver::Phase::Unknown);
    rig.Pump(200);
    rig.simulator.drop_on_reply.store(false);
    KM3_CHECK_EQ(rig.simulator.Coils(), 0U);
    const auto started = MonotonicUs();
    KM3_CHECK(rig.Submit(kReverse, true) == driver::Phase::Confirmed);
    KM3_CHECK(MonotonicUs() - started >= 500000U);
}
KM3_TEST(off_cleanup_precedes_previously_queued_normal_ticket) {
    Rig rig(Config(), 20);
    auto enqueue = [&]() {
        driver::DriverCommand command{};
        command.instance_id = 30;
        command.operation = driver::Operation::SetRelayChannel;
        command.deadline_mono_us = MonotonicUs() + 2000000;
        command.payload.kind = driver::PayloadKind::Channel;
        command.payload.channel = kForward;
        command.payload.enabled = true;
        return rig.driver->Submit(command);
    };
    const auto first = enqueue();
    KM3_REQUIRE(first.ok());
    rig.driver->PollResult(); // Accepted
    rig.driver->PollResult(); // PreRead: 第一张已在途，第二张不会替换它
    const auto second = enqueue();
    KM3_REQUIRE(second.ok());
    rig.simulator.drop_on_reply.store(true);
    KM3_CHECK(rig.Run(first.value()) == driver::Phase::Unknown);
    rig.simulator.drop_on_reply.store(false);
    KM3_CHECK(rig.Run(second.value()) == driver::Phase::Confirmed);
    rig.Pump(4);
    KM3_CHECK_EQ(rig.simulator.Coils(), kForwardBit);
    std::vector<unsigned> writes;
    for (const auto& request : rig.server.Requests())
        if (request[1] == 0x0f) writes.push_back(request[7]);
    KM3_REQUIRE(writes.size() == 3U);
    KM3_CHECK_EQ(writes[0], 5U);
    KM3_CHECK_EQ(writes[1], 0U);
    KM3_CHECK_EQ(writes[2], 5U);
}
KM3_TEST_MAIN()
