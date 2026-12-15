/**
 * @file    test_l7p.cpp
 * @brief   L7P 爬绳器离线契约测试（PTY 夹具，不接触真实总线）
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note    覆盖预检、启停确认、抱闸释放与咬合判据、通信异常与票据边界。
 */

#include "km3/hal/serial_rs485_device.hpp"
#include "l7p_config.hpp"
#include "l7p_driver.hpp"
#include "port_pty_fixture.hpp"
#include "test_harness.hpp"
#ifdef KM3_L7P_HOST_TEST
#include "km3/clock.hpp"
#include "km3/driver_host.hpp"
#endif
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <string>
using namespace km3;
using namespace km3::driver;
using namespace km3::drivers::l7p;
using namespace km3test::port;
namespace km3::drivers::l7p {
struct ClimbDriverFixture {
    static void SetSequence(ClimbDriver& driver, std::uint64_t sequence) {
        driver.snapshot_.sample_seq = sequence;
    }
    static bool Publish(ClimbDriver& driver, std::uint64_t start, std::int32_t raw,
                        double ratio = 0.6) {
        driver.sample_start_ = start;
        driver.speed_tenths_ = raw;
        driver.config_.metres_per_motor_revolution = ratio;
        return driver.Publish();
    }
};
}  // namespace km3::drivers::l7p
namespace {
std::atomic<std::uint64_t> now_us{1000000};
std::uint64_t Now() {
    return now_us.load();
}
BootId Boot() {
    BootId b{};
    b.bytes[0] = 1;
    return b;
}
SerialConfig Serial() {
    SerialConfig c;
    c.baudrate = 9600;
    c.read_timeout_ms = 30;
    c.direction_delay_us = 0;
    return c;
}
L7pConfig Config() {
    L7pConfig c;
    c.instance_id = 7;
    c.slave = 2;
    c.metres_per_motor_revolution = 0.6;
    c.up_sign = 1;
    c.max_rpm = 3000;
    c.servo_on_di_index = 4;
    c.limits = {100, 2};
    c.max_age_ms = 200;
    c.poll_interval_us = 1000;
    c.brake_release_margin_us = 1000;
    c.feedback_tolerance_rpm = 0.1;
    c.stopped_tolerance_rpm = 1;
    c.stop_policy_approved = true;
    return c;
}
// 型号参数文件的合法样例：12 个键全部显式给出，没有一个默认值。
std::string ConfigText() {
    return "# L7P 型号参数\n"
           "instance_id = 7\n"
           "slave = 2\n"
           "metres_per_motor_revolution = 0.6\n"
           "up_sign = 1\n"
           "max_rpm = 3000\n"
           "servo_on_di_index = 4\n"
           "max_climb_speed_mps = 2\n"
           "max_age_ms = 200\n"
           "poll_interval_us = 1000\n"
           "brake_release_margin_us = 1000\n"
           "feedback_tolerance_rpm = 0.1\n"
           "stopped_tolerance_rpm = 1\n";
}
DriverCommand Climb(Direction direction = Direction::Up) {
    return {7, Operation::Climb, Now() + 1000000, {PayloadKind::Climb, 1, direction, false, 0}};
}
class Peer {
public:
    PtyServer server;
    std::atomic<int> write_fault{0};
    std::atomic<bool> brake_stuck{false}, run_stuck{false};
    std::atomic<int> wire_fault{0};  // 注入的总线故障：1 超时，2 CRC，3 地址，4 异常帧。
    // 只让第 N 次 FC06 失败（0 表示不启用），用来造"写已发出、回显丢了"的场景。
    std::atomic<unsigned> fail_write_ordinal{0};
    std::atomic<unsigned> write_ordinal{0};
    std::atomic<bool> stop_fails{false}, no_run{false}, physical_high{false};
    std::atomic<bool> brake_dead{false};  // DO3 永不释放：模拟抱闸信号没输出
    std::atomic<unsigned> alarm{0}, mode{1}, duplicate_di{0}, other_di_function{0};
    Peer() {
        server.Start([this](const Bytes& q) {
            const auto reg = Word(q, 2);
            if (q[1] == 6) {
                const auto ordinal = ++write_ordinal;
                const auto only = fail_write_ordinal.load();
                const bool faulty = write_fault.load() != 0 && (only == 0 || only == ordinal);
                if (reg == 0x0309)
                    target_ = static_cast<std::int16_t>(
                        Word(q, 4));  // docs/硬件手册/L7P/协议/寄存器与状态.md:211
                else if (reg == 0x0035)
                    virtual_ = static_cast<std::uint16_t>(
                        Word(q, 4));  // docs/硬件手册/L7P/协议/寄存器与状态.md:191
                else
                    unexpected_write_ = true;
                if (faulty && write_fault.load() == 1)
                    return Bytes{};
                if (faulty && write_fault.load() == 2) {
                    auto echo = q;
                    echo.back() ^= 1;
                    return echo;
                }
                if (faulty && write_fault.load() == 3) {
                    Bytes r{q[0], 134, 2};  // 0x86 = FC06 异常应答，不 poison 会话
                    Crc(r);
                    return r;
                }
                return q;
            }
            const int failure = wire_fault.load();
            if (failure == 1)
                return Bytes{};
            if (failure == 4) {
                Bytes r{q[0], 131, 2};
                Crc(r);
                return r;
            }
            std::vector<std::uint16_t> words;
            for (unsigned i = 0; i < Word(q, 4); ++i) words.push_back(Value(reg + i));
            auto response = Registers(q[0], 3, words);
            if (failure == 2)
                response.back() ^= 1;
            if (failure == 3) {
                response[0] = 3;
                response.resize(response.size() - 2);
                Crc(response);
            }
            return response;
        });
    }
    bool UnexpectedWrite() const { return unexpected_write_; }

private:
    std::uint16_t Value(unsigned reg) {
        const bool enabled = (virtual_ & 16U) != 0;
        const bool running =
            (target_ != 0 && enabled && !no_run.load()) || stop_fails.load() || run_stuck.load();
        const auto speed = static_cast<std::int32_t>(stop_fails.load() ? 100 : target_) * 10;
        switch (reg) {
        case 0x0003:
            return static_cast<std::uint16_t>(
                mode.load());  // docs/硬件手册/L7P/协议/寄存器与状态.md:183
        case 0x0301:
            return 1;  // docs/硬件手册/L7P/协议/寄存器与状态.md:208
        case 0x0303:
            return 0;  // docs/硬件手册/L7P/协议/寄存器与状态.md:209
        case 0x0419:
            return 3;  // docs/硬件手册/L7P/协议/寄存器与状态.md:221
        case 0x044D:
            return 0;  // docs/硬件手册/L7P/协议/寄存器与状态.md:226
        case 0x0035:
            return virtual_;  // docs/硬件手册/L7P/协议/寄存器与状态.md:191
        case 0x0B03:
            return static_cast<std::uint16_t>(
                alarm.load());  // docs/硬件手册/L7P/协议/寄存器与状态.md:247
        case 0x0B05:
            return static_cast<std::uint16_t>(
                1U + (running ? 2U : 0U) +
                (alarm.load() ? 4U : 0U));  // docs/硬件手册/L7P/协议/寄存器与状态.md:247
        case 0x0B11:
            return physical_high.load() ? 16 : 0;  // docs/硬件手册/L7P/协议/寄存器与状态.md:248
        case 0x0B12:
            return (enabled || stop_fails.load() || brake_stuck.load()) && !brake_dead.load()
                       ? 4
                       : 0;  // docs/硬件手册/L7P/协议/寄存器与状态.md:249
        case 0x0B2C:
            return static_cast<std::uint16_t>(static_cast<std::uint32_t>(speed) >>
                                              16U);  // docs/硬件手册/L7P/协议/寄存器与状态.md:250
        case 0x0B2D:
            return static_cast<std::uint16_t>(speed);  // docs/硬件手册/L7P/协议/寄存器与状态.md:250
        default:
            if (reg >= 0x0401 && reg <= 0x040F)
                return reg == 0x0409 || (reg == 0x0401 && duplicate_di.load())
                           ? 3
                           : static_cast<std::uint16_t>(
                                 other_di_function
                                     .load());  // docs/硬件手册/L7P/协议/寄存器与状态.md:219
            return 0;
        }
    }
    std::int16_t target_ = 0;
    std::uint16_t virtual_ = 32;  // 其它虚拟输入位，清 SRV-ON 时必须保留。
    std::atomic<bool> unexpected_write_{false};
};
std::vector<ResultEvent> Pump(ClimbDriver& driver, unsigned count = 100) {
    std::vector<ResultEvent> events;
    for (unsigned i = 0; i < count; ++i) {
        now_us += 1000;
        auto event = driver.PollResult();
        if (event.ok()) {
            KM3_CHECK(ValidateResultEvent(event.value()).ok());
            events.push_back(event.value());
        } else
            KM3_CHECK_EQ(event.code(), ErrorCode::ENotFound);
    }
    return events;
}
ResultEvent Terminal(ClimbDriver& driver, CommandTicket ticket, unsigned count = 100) {
    ResultEvent result{};
    for (const auto& event : Pump(driver, count))
        if (event.ticket == ticket &&
            (event.phase == Phase::Confirmed || event.phase == Phase::Failed ||
             event.phase == Phase::Unknown))
            result = event;
    KM3_CHECK_EQ(result.ticket, ticket);
    return result;
}
}  // namespace
KM3_TEST(configuration_and_registry_fail_closed_zero_tx) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    auto c = Config();
    c.metres_per_motor_revolution = 0;
    ClimbDriver invalid(c, Boot(), serial, Now);
    KM3_CHECK_EQ(invalid.ConfigurationStatus().code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(!invalid.Submit(Climb()).ok());
    DriverFactoryContext context{};
    DriverInstanceConfig instance{};
    KM3_CHECK_EQ(Registration().factory.create(instance, context).code(),
                 ErrorCode::EInvalidConfig);
    // 真实硬件驱动：software_only 必须为 false，否则 Host 只允许它挂 mock 总线。
    KM3_CHECK(!Registration().software_only);
    // 注册值必须与编译期的驱动边界版本一致：边界升到 v3 才提供 Tick 这个有界推进口。
    KM3_CHECK_EQ(Registration().factory.api_version, driver::kDriverApiVersion);
    KM3_CHECK(driver::kDriverApiVersion >= 3U);
    auto unapproved_config = Config();
    unapproved_config.stop_policy_approved = false;
    ClimbDriver unapproved(unapproved_config, Boot(), serial, Now);
    KM3_CHECK_EQ(unapproved.Submit(Climb()).code(), ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(unapproved.RequestStop({7, StopReason::Emergency, Now() + 10000}).code(),
                 ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(serial.Stats().tx_transactions, 0U);
    KM3_CHECK(peer.server.Requests().empty());
}
KM3_TEST(idle_polling_publishes_standby_snapshot_without_any_write) {
    // 上电待命：一条命令都不发，只周期调 PollResult，也必须能读到有效快照
    // （未使能、0 速、无报警、DO3 无效），整机才有东西可显示"待命"。
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    DriverSnapshot initial{};
    KM3_CHECK(driver.ReadSnapshot(7, initial).ok());
    KM3_CHECK_EQ(initial.validity, Validity::Missing);  // 还没采过样，不能假装有效
    // 一个完整样本由四次 FC03 组成，所以至少要 4 个宿主周期。
    for (unsigned i = 0; i < 8; ++i) {
        now_us += 1000;
        const auto event = driver.PollResult();
        if (event.ok()) KM3_CHECK(ValidateResultEvent(event.value()).ok());
        else KM3_CHECK_EQ(event.code(), ErrorCode::ENotFound);
    }
    DriverSnapshot standby{};
    KM3_CHECK(driver.ReadSnapshot(7, standby).ok());
    KM3_CHECK_EQ(standby.validity, Validity::Valid);
    KM3_CHECK_EQ(standby.error, ErrorCode::Ok);
    KM3_CHECK(!standby.measured.enabled);
    KM3_CHECK_EQ(standby.measured.speed_mps, 0.0f);
    KM3_CHECK(standby.measured_fields != 0);
    KM3_CHECK(!driver.IsRunning());
    bool wrote = false;
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6) wrote = true;
    KM3_CHECK(!wrote);  // 待命轮询只读，不发任何 FC06
    KM3_CHECK(!peer.UnexpectedWrite());
}
KM3_TEST(climb_positive_negative_ratio_and_confirmed_feedback) {
    for (int sign : {1, -1})
        for (auto direction : {Direction::Up, Direction::Down}) {
            Peer peer;
            SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial,
                                     Serial(), SerialDirectionMode::PseudoTerminal);
            KM3_REQUIRE(serial.Open().ok());
            auto c = Config();
            c.up_sign = sign;
            ClimbDriver driver(c, Boot(), serial, Now);
            DriverSnapshot snapshot{};
            KM3_CHECK(driver.ReadSnapshot(7, snapshot).ok());
            KM3_CHECK_EQ(snapshot.validity, Validity::Missing);
            KM3_CHECK_EQ(snapshot.sample_seq, 0U);
            auto ticket = driver.Submit(Climb(direction));
            KM3_REQUIRE(ticket.ok());
            auto terminal = Terminal(driver, ticket.value());
            KM3_CHECK_EQ(terminal.phase, Phase::Confirmed);
            KM3_CHECK_EQ(terminal.completion_basis, CompletionBasis::FeedbackReached);
            KM3_CHECK(driver.ReadSnapshot(7, snapshot).ok());
            KM3_CHECK(ValidateSnapshot(snapshot).ok());
            KM3_CHECK_EQ(snapshot.validity, Validity::Valid);
            KM3_CHECK(std::abs(snapshot.measured.speed_mps -
                               (direction == Direction::Up ? 1.0F : -1.0F)) < 0.0001F);
            KM3_CHECK(snapshot.measured.enabled);
            const auto requests = peer.server.Requests();
            std::vector<unsigned> speeds;
            for (const auto& q : requests)
                if (q[1] == 6 && Word(q, 2) == 777)
                    speeds.push_back(Word(q, 4));
            const int expected = 100 * sign * (direction == Direction::Up ? 1 : -1);
            KM3_REQUIRE(speeds.size() == 2);
            KM3_CHECK_EQ(speeds[0], 0U);
            KM3_CHECK_EQ(speeds[1], static_cast<std::uint16_t>(expected));
            KM3_CHECK(!peer.UnexpectedWrite());
            now_us += 201000;
            driver.ReadSnapshot(7, snapshot);
            KM3_CHECK_EQ(snapshot.validity, Validity::Stale);
        }
}
KM3_TEST(start_requires_brake_off_output_before_target) {
    // DO3 不释放就不许下发转速：否则电机会拖着抱闸转，表现为尖叫、发热与低速堵转报警。
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    const auto c = Config();
    ClimbDriver driver(c, Boot(), serial, Now);
    peer.brake_dead = true;
    auto ticket = driver.Submit(Climb());
    KM3_REQUIRE(ticket.ok());
    const auto terminal = Terminal(driver, ticket.value(), 1500);
    KM3_CHECK_EQ(terminal.phase, Phase::Unknown);
    // 全程没有任何一次非零目标写入，只有使能前的清零那次。
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 777) KM3_CHECK_EQ(Word(q, 4), 0U);
    KM3_CHECK(!peer.UnexpectedWrite());
    KM3_CHECK(!driver.IsRunning());
}
KM3_TEST(stop_requires_speed_run_and_brake_output_confirmations) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto run = driver.Submit(Climb());
    KM3_REQUIRE(run.ok());
    KM3_CHECK_EQ(Terminal(driver, run.value()).phase, Phase::Confirmed);
    auto stop = driver.RequestStop({7, StopReason::Emergency, Now() + 500000});
    KM3_REQUIRE(stop.ok());
    KM3_CHECK_EQ(driver.RequestStop({7, StopReason::Emergency, Now() + 500000}).value(),
                 stop.value());
    // 正常停车要落在 500 ms 票据预算内：9600 8N1 一帧约 16.7 ms，帧数上界就是预算的硬约束。
    const auto frames_before = peer.server.Requests().size();
    ResultEvent terminal{};
    for (unsigned i = 0; i < 200 && terminal.phase != Phase::Confirmed; ++i) {
        now_us += 1000;
        const auto event = driver.PollResult();
        if (event.ok() && event.value().ticket == stop.value() &&
            (event.value().phase == Phase::Confirmed || event.value().phase == Phase::Failed ||
             event.value().phase == Phase::Unknown))
            terminal = event.value();
    }
    KM3_CHECK_EQ(terminal.phase, Phase::Confirmed);
    const auto stop_frames = peer.server.Requests().size() - frames_before;
    KM3_CHECK(stop_frames <= 20U);  // 20 × 16.7 ms ≈ 334 ms，仍在 500 ms 预算里
    DriverSnapshot snapshot{};
    driver.ReadSnapshot(7, snapshot);
    KM3_CHECK(ValidateSnapshot(snapshot).ok());
    KM3_CHECK_EQ(snapshot.measured.speed_mps, 0);
    KM3_CHECK_EQ(snapshot.timestamp_source, driver::TimestampSource::HostReceive);
    KM3_CHECK_EQ(snapshot.capture_uncertainty_us, 0U);
    KM3_CHECK_EQ(snapshot.pressure_reference, driver::PressureReference::Unknown);
    auto missing_time_source = snapshot;
    missing_time_source.timestamp_source = driver::TimestampSource::Unknown;
    KM3_CHECK(!driver::ValidateSnapshot(missing_time_source).ok());
    KM3_CHECK(!snapshot.measured.enabled);
    const auto requests = peer.server.Requests();
    std::vector<unsigned> masks;
    for (const auto& q : requests)
        if (q[1] == 6 && Word(q, 2) == 53)
            masks.push_back(Word(q, 4));
    KM3_CHECK_EQ(masks, (std::vector<unsigned>{48, 32}));
    KM3_CHECK(!peer.UnexpectedWrite());
}
KM3_TEST(stop_feedback_missing_is_unknown) {
    Peer peer;
    peer.stop_fails = true;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto stop = driver.RequestStop({7, StopReason::Emergency, Now() + 50000});
    KM3_REQUIRE(stop.ok());
    auto result = Terminal(driver, stop.value());
    KM3_CHECK_EQ(result.phase, Phase::Unknown);
    KM3_CHECK_EQ(result.error, ErrorCode::ECommandTimeout);
    // 速度一直下不来也不能把伺服留在使能态：超时前必须补一次撤使能（P00.26 清 SRV-ON 位）。
    bool cleared = false;
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 0x0035 && (Word(q, 4) & 16U) == 0) cleared = true;
    KM3_CHECK(cleared);
    KM3_CHECK(!driver.IsRunning());
    KM3_CHECK(!peer.UnexpectedWrite());
}
KM3_TEST(stop_speed_stall_disables_before_ticket_deadline) {
    // 速度降不下来时不能干等到票据预算用光：减速阶段有 2 s 独立上限，到点就补撤使能，
    // 结果仍是"未确认"，但伺服不会一直保持使能、抱闸不会一直开着。
    Peer peer;
    peer.stop_fails = true;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto stop = driver.RequestStop({7, StopReason::Watchdog, Now() + 10000000});  // 10 s 预算
    KM3_REQUIRE(stop.ok());
    const auto result = Terminal(driver, stop.value(), 2600);  // 推进 2.6 s
    KM3_CHECK_EQ(result.phase, Phase::Unknown);
    KM3_CHECK_EQ(result.error, ErrorCode::ECommandTimeout);
    bool cleared = false;
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 0x0035 && (Word(q, 4) & 16U) == 0) cleared = true;
    KM3_CHECK(cleared);
    KM3_CHECK(!driver.IsRunning());
    KM3_CHECK(!peer.UnexpectedWrite());
}
KM3_TEST(ordinary_full_stop_priority_and_cancelled_tickets_not_dropped) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    std::vector<CommandTicket> normal;
    for (unsigned i = 0; i < 4; ++i) {
        auto t = driver.Submit(Climb());
        KM3_REQUIRE(t.ok());
        normal.push_back(t.value());
    }
    KM3_CHECK_EQ(driver.Submit(Climb()).code(), ErrorCode::EDeviceBusy);
    auto stop = driver.RequestStop({7, StopReason::Watchdog, Now() + 300000});
    KM3_REQUIRE(stop.ok());
    auto events = Pump(driver);
    unsigned cancelled = 0, confirmed = 0, accepted = 0;
    for (const auto& e : events) {
        if (e.phase == Phase::Failed && e.error == ErrorCode::ECommandRejected)
            ++cancelled;
        if (e.ticket == stop.value() && e.phase == Phase::Confirmed)
            ++confirmed;
        if (e.phase == Phase::Accepted)
            ++accepted;
    }
    KM3_CHECK_EQ(cancelled, 4U);
    KM3_CHECK_EQ(confirmed, 1U);
    KM3_CHECK_EQ(accepted, 5U);
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 777)
            KM3_CHECK_EQ(Word(q, 4), 0U);
}
KM3_TEST(stop_preempts_partly_sent_climb_and_expired_stop_still_attempts_zero) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto t = driver.Submit(Climb());
    KM3_REQUIRE(t.ok());
    bool sent = false;
    for (unsigned i = 0; i < 30 && !sent; ++i) {
        now_us += 1000;
        auto e = driver.PollResult();
        sent = e.ok() && e.value().phase == Phase::Sent;
    }
    KM3_REQUIRE(sent);
    auto s = driver.RequestStop({7, StopReason::Shutdown, Now() - 1});
    KM3_REQUIRE(s.ok());
    auto events = Pump(driver);
    unsigned unknown = 0;
    for (const auto& e : events)
        if (e.phase == Phase::Unknown)
            ++unknown;
    KM3_CHECK_EQ(unknown, 2U);
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 777)
            KM3_CHECK_EQ(Word(q, 4), 0U);
}
KM3_TEST(transport_crc_address_timeout_exception_invalidates_last_good) {
    for (int failure = 1; failure <= 4; ++failure) {
        Peer peer;
        SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                                 SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(serial.Open().ok());
        ClimbDriver driver(Config(), Boot(), serial, Now);
        auto t = driver.Submit(Climb());
        KM3_REQUIRE(t.ok());
        KM3_CHECK_EQ(Terminal(driver, t.value()).phase, Phase::Confirmed);
        DriverSnapshot before{}, after{};
        driver.ReadSnapshot(7, before);
        peer.wire_fault = failure;
        Pump(driver, 10);
        driver.ReadSnapshot(7, after);
        KM3_CHECK_EQ(after.validity, Validity::Missing);
        KM3_CHECK_EQ(after.sample_seq, before.sample_seq);
        KM3_CHECK_EQ(after.measured.speed_mps, before.measured.speed_mps);
        KM3_CHECK(ValidateSnapshot(after).ok());
        if (failure != 4)
            KM3_CHECK(serial.IsPoisoned());
    }
}
KM3_TEST(preflight_rejects_mode_duplicate_di_and_high_physical_input_without_writes) {
    for (int failure = 0; failure < 4; ++failure) {
        Peer peer;
        if (failure == 0)
            peer.mode = 0;
        if (failure == 1)
            peer.duplicate_di = 1;
        if (failure == 2)
            peer.physical_high = true;
        if (failure == 3)
            peer.other_di_function = 14;
        SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                                 SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(serial.Open().ok());
        ClimbDriver driver(Config(), Boot(), serial, Now);
        auto t = driver.Submit(Climb());
        KM3_REQUIRE(t.ok());
        KM3_CHECK_EQ(Terminal(driver, t.value()).phase, Phase::Failed);
        for (const auto& q : peer.server.Requests()) KM3_CHECK_EQ(q[1], 3);
    }
}
KM3_TEST(alarm_raw_code_fault_snapshot_and_destructor_has_zero_tx) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    {
        ClimbDriver driver(Config(), Boot(), serial, Now);
        Pump(driver, 10);
        peer.alarm = 258;
        Pump(driver, 10);
        DriverSnapshot snapshot{};
        driver.ReadSnapshot(7, snapshot);
        KM3_CHECK_EQ(snapshot.validity, Validity::Fault);
        KM3_CHECK(snapshot.has_manufacturer_error);
        KM3_CHECK_EQ(snapshot.manufacturer_error, 258U);
        KM3_CHECK(ValidateSnapshot(snapshot).ok());
    }
    for (const auto& q : peer.server.Requests()) KM3_CHECK_EQ(q[1], 3);
}
KM3_TEST(write_ambiguity_is_unknown_with_no_retry_or_cleanup_writes) {
    for (int failure : {1, 2}) {
        Peer peer;
        peer.write_fault = failure;
        SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                                 SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(serial.Open().ok());
        ClimbDriver driver(Config(), Boot(), serial, Now);
        auto t = driver.Submit(Climb());
        KM3_REQUIRE(t.ok());
        auto end = Terminal(driver, t.value());
        KM3_CHECK_EQ(end.phase, Phase::Unknown);
        KM3_CHECK_EQ(end.error,
                     failure == 1 ? ErrorCode::ECommandTimeout : ErrorCode::EVerifyFailed);
        unsigned writes = 0;
        for (const auto& q : peer.server.Requests())
            if (q[1] == 6)
                ++writes;
        // 首次清零写入可能已经生效，因此只允许这一次写：不重试、不补清理写。
        KM3_CHECK_EQ(writes, 1U);
    }
}
KM3_TEST(stop_is_not_blocked_by_high_effective_input_and_still_clears_enable) {
    for (int failure = 0; failure < 3; ++failure) {
        Peer peer;
        if (failure == 0)
            peer.brake_stuck = true;
        if (failure == 1)
            peer.run_stuck = true;
        if (failure == 2)
            peer.physical_high = true;
        SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                                 SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(serial.Open().ok());
        ClimbDriver driver(Config(), Boot(), serial, Now);
        auto s = driver.RequestStop({7, StopReason::Emergency, Now() + 60000});
        KM3_REQUIRE(s.ok());
        auto end = Terminal(driver, s.value());
        // 三档都不能"拒票"：拒票会把 SRV-ON 留在使能状态，伺服一直空响、抱闸不动作。
        KM3_CHECK_EQ(end.phase, Phase::Unknown);
        KM3_CHECK_EQ(end.error, ErrorCode::ECommandTimeout);
        // P0B.17 读到使能位为高时，也必须照常把 P00.26 的使能位清下去。
        bool cleared = false;
        for (const auto& q : peer.server.Requests())
            if (q[1] == 6 && Word(q, 2) == 53 && (Word(q, 4) & 16U) == 0) cleared = true;
        KM3_CHECK(cleared);
    }
}
KM3_TEST(reject_invalid_speed_and_wrong_instance_without_ticket_or_bus_write) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto c = Climb();
    c.payload.value = 0;
    KM3_CHECK(!driver.Submit(c).ok());
    c.payload.value = std::numeric_limits<float>::quiet_NaN();
    KM3_CHECK(!driver.Submit(c).ok());
    c = Climb();
    c.instance_id = 8;
    KM3_CHECK_EQ(driver.Submit(c).code(), ErrorCode::ENotFound);
    c = Climb();
    c.deadline_mono_us = Now() - 1;
    KM3_CHECK_EQ(driver.Submit(c).code(), ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(serial.Stats().tx_transactions, 0U);
}
KM3_TEST(snapshot_sequence_clock_and_float_boundaries_fail_closed_keep_history) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    for (unsigned fault = 0; fault < 5; ++fault) {
        now_us = 1000000;
        ClimbDriver driver(Config(), Boot(), serial, Now);
        KM3_REQUIRE(ClimbDriverFixture::Publish(driver, 999999, 1000));
        if (fault == 0)
            ClimbDriverFixture::SetSequence(driver, std::numeric_limits<std::uint64_t>::max());
        DriverSnapshot before{}, after{};
        driver.ReadSnapshot(7, before);
        bool published = false;
        if (fault == 0)
            published = ClimbDriverFixture::Publish(driver, 1000000, 2000);
        if (fault == 1)
            published = ClimbDriverFixture::Publish(driver, 0, 2000);
        if (fault == 2)
            published = ClimbDriverFixture::Publish(driver, 1000001, 2000);
        if (fault == 3) {
            now_us = 999998;
            published = ClimbDriverFixture::Publish(driver, 999998, 2000);
        }
        if (fault == 4)
            published = ClimbDriverFixture::Publish(driver, 1000000, 2000,
                                                      std::numeric_limits<double>::max());
        KM3_CHECK(!published);
        driver.ReadSnapshot(7, after);
        KM3_CHECK_EQ(after.validity, Validity::Missing);
        KM3_CHECK_EQ(after.error, ErrorCode::EInternal);
        KM3_CHECK_EQ(after.sample_seq, before.sample_seq);
        KM3_CHECK_EQ(after.sample_mono_us, before.sample_mono_us);
        KM3_CHECK_EQ(after.received_mono_us, before.received_mono_us);
        KM3_CHECK_EQ(after.measured.speed_mps, before.measured.speed_mps);
        KM3_CHECK(ValidateSnapshot(after).ok());
    }
    auto c = Config();
    c.metres_per_motor_revolution = std::numeric_limits<double>::max();
    ClimbDriver invalid(c, Boot(), serial, Now);
    KM3_CHECK(!invalid.ConfigurationStatus().ok());
}
KM3_TEST(running_same_direction_speed_change_rewrites_only_the_target) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto run = driver.Submit(Climb());
    KM3_REQUIRE(run.ok());
    KM3_CHECK_EQ(Terminal(driver, run.value()).phase, Phase::Confirmed);
    KM3_CHECK(driver.IsRunning());
    const auto before = peer.server.Requests().size();
    auto faster = Climb();
    faster.payload.value = 2;
    auto ticket = driver.Submit(faster);
    KM3_REQUIRE(ticket.ok());
    KM3_CHECK_EQ(Terminal(driver, ticket.value()).phase, Phase::Confirmed);
    const auto requests = peer.server.Requests();
    unsigned target_writes = 0, virtual_writes = 0;
    for (std::size_t i = before; i < requests.size(); ++i) {
        const auto& q = requests[i];
        if (q[1] != 6) continue;
        if (Word(q, 2) == 0x0309) {
            ++target_writes;
            KM3_CHECK_EQ(Word(q, 4), 200U);
        } else if (Word(q, 2) == 0x0035) {
            ++virtual_writes;
        }
    }
    // 同向调速：只改写 P03.04，不重发 SRV-ON、不写零、不重新预检。
    KM3_CHECK_EQ(target_writes, 1U);
    KM3_CHECK_EQ(virtual_writes, 0U);
    DriverSnapshot snapshot{};
    driver.ReadSnapshot(7, snapshot);
    KM3_CHECK_EQ(snapshot.validity, Validity::Valid);
    KM3_CHECK(std::abs(snapshot.measured.speed_mps - 2.0F) < 0.0001F);
}
KM3_TEST(running_direction_change_is_rejected_before_any_bus_write) {
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto run = driver.Submit(Climb());
    KM3_REQUIRE(run.ok());
    KM3_CHECK_EQ(Terminal(driver, run.value()).phase, Phase::Confirmed);
    const auto before = peer.server.Requests().size();
    const auto rejected = driver.Submit(Climb(Direction::Down));
    KM3_CHECK_EQ(rejected.code(), ErrorCode::ECommandRejected);
    for (std::size_t i = before; i < peer.server.Requests().size(); ++i)
        KM3_CHECK_EQ(peer.server.Requests()[i][1], 3);
    // 停机之后换向才被接受。
    auto stop = driver.RequestStop({7, StopReason::Shutdown, Now() + 500000});
    KM3_REQUIRE(stop.ok());
    KM3_CHECK_EQ(Terminal(driver, stop.value()).phase, Phase::Confirmed);
    KM3_CHECK(!driver.IsRunning());
    auto down = driver.Submit(Climb(Direction::Down));
    KM3_REQUIRE(down.ok());
    KM3_CHECK_EQ(Terminal(driver, down.value()).phase, Phase::Confirmed);
}
KM3_TEST(config_text_requires_every_explicit_field_and_rejects_strays) {
    const auto valid = ParseL7pConfig(ConfigText());
    KM3_REQUIRE(valid.ok());
    KM3_CHECK_EQ(valid.value().instance_id, 7U);
    KM3_CHECK_EQ(valid.value().slave, 2U);
    KM3_CHECK_EQ(valid.value().max_rpm, 3000U);
    KM3_CHECK_EQ(valid.value().servo_on_di_index, 4U);
    const std::string base = ConfigText();
    KM3_CHECK(!ParseL7pConfig(base + "unknown_key = 1\n").ok());
    KM3_CHECK(!ParseL7pConfig(base + "slave = 2\n").ok());
    auto missing = base;
    missing.erase(missing.find("up_sign = 1\n"), 13);
    KM3_CHECK(!ParseL7pConfig(missing).ok());
    auto typo = base;
    typo.replace(typo.find("metres_per_motor_revolution"), 29, "metres_per_revolution");
    KM3_CHECK(!ParseL7pConfig(typo).ok());
    auto trailing = base;
    trailing.replace(trailing.find("0.6\n"), 4, "0.6x\n");
    KM3_CHECK(!ParseL7pConfig(trailing).ok());
    auto bad_sign = base;
    bad_sign.replace(bad_sign.find("up_sign = 1"), 12, "up_sign = 0");
    KM3_CHECK(!ParseL7pConfig(bad_sign).ok());
    auto bad_rpm = base;
    bad_rpm.replace(bad_rpm.find("max_rpm = 3000"), 14, "max_rpm = 20000");
    KM3_CHECK(!ParseL7pConfig(bad_rpm).ok());
    // 停止策略批准不写在型号文件里：出现这个键就当未知键拒绝。
    KM3_CHECK(!ParseL7pConfig(base + "stop_policy_approved = 1\n").ok());
    KM3_CHECK(!ParseL7pConfig(base + "stop_policy_approved = 0\n").ok());
    auto loose_stop = Config();
    loose_stop.stopped_tolerance_rpm = 2;
    KM3_CHECK(!ValidateL7pConfig(loose_stop).ok());
    KM3_CHECK_EQ(LoadL7pConfigFile("/tmp/km3-l7p-does-not-exist.conf").code(),
                 ErrorCode::ENotFound);
}
KM3_TEST(factory_needs_endpoint_identity_instance_approval_and_model_file) {
    Peer peer;
    SerialRs485Device serial("rs485-1", peer.server.Path(), Rs485Backend::NativeSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    km3::DriverInstance instance{};
    instance.instance_id = 7;
    instance.runtime_id = "climb.main";
    instance.model = "l7p";
    instance.bus = "rs485-1";
    instance.address = 2;
    instance.limits = {100, 2};
    instance.limits_present = true;
    instance.max_age_ms = 200;
    instance.stop_policy_approved = true;
    DriverFactoryContext context{};
    context.config = &instance;
    context.boot_id = Boot();
    context.can = nullptr;
    context.rs485 = &serial;
    DriverInstanceConfig descriptor{7, "climb.main", "l7p", "rs485-1", 2};
    const std::string path = "/tmp/km3-l7p-factory.conf";
    {
        std::ofstream file(path, std::ios::binary);
        file << ConfigText();
    }
    KM3_CHECK_EQ(setenv("KM3_L7P_CONF", "/tmp/km3-l7p-absent.conf", 1), 0);
    KM3_CHECK_EQ(Registration().factory.create(descriptor, context).code(), ErrorCode::ENotFound);
    KM3_CHECK_EQ(setenv("KM3_L7P_CONF", path.c_str(), 1), 0);
    auto created = Registration().factory.create(descriptor, context);
    KM3_REQUIRE(created.ok());
    KM3_CHECK(peer.server.Requests().empty());  // 工厂不打开端点、不发帧。
    Registration().factory.destroy(created.value());
    auto unapproved = instance;
    unapproved.stop_policy_approved = false;
    context.config = &unapproved;
    KM3_CHECK_EQ(Registration().factory.create(descriptor, context).code(),
                 ErrorCode::EInvalidConfig);
    auto limitless = instance;
    limitless.limits_present = false;
    context.config = &limitless;
    KM3_CHECK_EQ(Registration().factory.create(descriptor, context).code(),
                 ErrorCode::EInvalidConfig);
    context.config = &instance;
    SerialRs485Device wrong_endpoint("rs485-2", peer.server.Path(), Rs485Backend::NativeSerial,
                                     Serial(), SerialDirectionMode::PseudoTerminal);
    context.rs485 = &wrong_endpoint;
    KM3_CHECK_EQ(Registration().factory.create(descriptor, context).code(),
                 ErrorCode::EInvalidConfig);
    KM3_CHECK(peer.server.Requests().empty());
}
KM3_TEST(stop_with_tight_budget_disables_before_deadline) {
    // 整机给停止的预算只有 500 ms：减速窗口必须让出收尾时间，
    // 撤使能不能拖到票据快到期才发生，否则一超时就把伺服留在使能态。
    Peer peer;
    peer.stop_fails = true;  // 速度一直降不下来
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    now_us += 1000;
    const std::uint64_t start = Now();
    auto stop = driver.RequestStop({7, StopReason::Emergency, start + 500000});
    KM3_REQUIRE(stop.ok());
    std::uint64_t cleared_at = 0;
    for (unsigned i = 0; i < 900 && cleared_at == 0; ++i) {
        now_us += 1000;
        driver.PollResult();
        for (const auto& q : peer.server.Requests())
            if (q[1] == 6 && Word(q, 2) == 0x0035 && (Word(q, 4) & 16U) == 0) cleared_at = Now();
    }
    KM3_REQUIRE(cleared_at != 0);
    KM3_CHECK(cleared_at + 150000 <= start + 500000);  // 留出至少 150 ms 收尾
}
KM3_TEST(stop_confirmation_does_not_wait_for_idle_poll_interval) {
    // 空闲采样间隔拉到配置允许的上限 1 s，停止仍要在几百毫秒内给出终态：
    // 减速检测与"连续两个样本"的间隔走停止专用间隔，不被空闲刷新节奏拖慢。
    // 旧实现两次样本之间要等满一个 poll_interval_us，400 ms 内必然到不了终态。
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    auto c = Config();
    c.poll_interval_us = 1000000;
    ClimbDriver driver(c, Boot(), serial, Now);
    auto run = driver.Submit(Climb());
    KM3_REQUIRE(run.ok());
    KM3_CHECK_EQ(Terminal(driver, run.value()).phase, Phase::Confirmed);
    auto stop = driver.RequestStop({7, StopReason::Shutdown, Now() + 500000});
    KM3_REQUIRE(stop.ok());
    KM3_CHECK_EQ(Terminal(driver, stop.value(), 400).phase, Phase::Confirmed);
    KM3_CHECK(!driver.IsRunning());
}
KM3_TEST(ambiguous_srv_on_write_leaves_latched_disable_that_clears_bit) {
    // SRV-ON 的写被拒（异常应答，不 poison 会话）：不能就此收尾走人，
    // 必须留一条后路把使能位清掉。
    Peer peer;
    peer.write_fault = 3;         // 只让指定的那一次写被拒
    peer.fail_write_ordinal = 2;  // 第 2 次 FC06 就是置 SRV-ON 的那一次
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto t = driver.Submit(Climb());
    KM3_REQUIRE(t.ok());
    KM3_CHECK_EQ(Terminal(driver, t.value()).phase, Phase::Unknown);
    Pump(driver, 40);  // 空闲周期里补写撤使能
    bool cleared = false;
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 0x0035 && (Word(q, 4) & 16U) == 0) cleared = true;
    KM3_CHECK(cleared);
    KM3_CHECK(!peer.UnexpectedWrite());
}
KM3_TEST(latched_safety_disable_drops_already_queued_commands) {
    // 锁存补撤使能期间不保留任何普通动作：已排队的票要逐票按拒绝结算，
    // 否则 SRV-ON 还没清干净，排队项又会被派发出去。
    Peer peer;
    peer.write_fault = 3;         // 只让指定的那一次写被拒，不 poison 会话
    peer.fail_write_ordinal = 2;  // 第 2 次 FC06 就是置 SRV-ON 的那一次
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto first = driver.Submit(Climb());
    KM3_REQUIRE(first.ok());
    // 先弹掉 Accepted，再让第一条真正开工：否则第二条会按"同向替换"把第一条顶掉，
    // 那样锁存触发时就没有排队项可撤了。
    Pump(driver, 4);
    KM3_REQUIRE(peer.server.Requests().size() > 0U);  // 第一条已经在跑预检
    auto second = Climb();
    second.payload.value = 1.5f;
    auto queued = driver.Submit(second);
    KM3_REQUIRE(queued.ok());
    bool rejected = false;
    for (const auto& e : Pump(driver, 120))
        if (e.ticket == queued.value() && e.phase == Phase::Failed &&
            e.error == ErrorCode::ECommandRejected)
            rejected = true;
    KM3_CHECK(rejected);
    unsigned targets = 0;
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 0x0309) ++targets;
    KM3_CHECK_EQ(targets, 1U);  // 只有第一条命令的清零写，排队项一条目标都没写
}
KM3_TEST(stop_crossing_deadline_never_skips_disable_write) {
    // 正常停车已经走到撤使能那两步时票据刚好逾期：不能直接按超时收尾，
    // 必须照样把清 SRV-ON 写完。这里把票据预算逐毫秒扫一遍，任何一步逾期都不许漏。
    for (unsigned budget_ms = 1; budget_ms <= 12; ++budget_ms) {
        Peer peer;
        SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                                 SerialDirectionMode::PseudoTerminal);
        KM3_REQUIRE(serial.Open().ok());
        now_us = 1000000;
        ClimbDriver driver(Config(), Boot(), serial, Now);
        auto run = driver.Submit(Climb());
        KM3_REQUIRE(run.ok());
        KM3_CHECK_EQ(Terminal(driver, run.value()).phase, Phase::Confirmed);
        auto stop = driver.RequestStop({7, StopReason::Shutdown, Now() + budget_ms * 1000U});
        KM3_REQUIRE(stop.ok());
        Pump(driver, 200);
        bool cleared = false;
        for (const auto& q : peer.server.Requests())
            if (q[1] == 6 && Word(q, 2) == 0x0035 && (Word(q, 4) & 16U) == 0) cleared = true;
        KM3_CHECK(cleared);
    }
}
KM3_TEST(host_tick_bounds_bus_frames_per_cycle) {
    // host 一经 Tick 接管，一轮最多推一帧：公共边界线程一轮会问很多次 PollResult，
    // 不能让它变成同样多的同步串口事务，按单事务超时把其它模块的派发一起拖迟。
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    driver.Tick(Now());
    for (unsigned i = 0; i < 20; ++i) {
        now_us += 1000;
        driver.PollResult();
    }
    KM3_CHECK(peer.server.Requests().size() <= 1U);  // 20 次轮询只该产生一帧
    // 帧额按轮补充，不该把空闲刷新饿死：几轮之后快照照样有效。
    for (unsigned cycle = 0; cycle < 8; ++cycle) {
        driver.Tick(Now());
        for (unsigned i = 0; i < 5; ++i) {
            now_us += 1000;
            driver.PollResult();
        }
    }
    DriverSnapshot snapshot{};
    KM3_REQUIRE(driver.ReadSnapshot(7, snapshot).ok());
    KM3_CHECK_EQ(snapshot.validity, Validity::Valid);
}
KM3_TEST(sample_failure_does_not_claim_stopped) {
    // 一次采样失败只说明"不知道"，不能顺手把运行状态清成"已停"。
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto run = driver.Submit(Climb());
    KM3_REQUIRE(run.ok());
    KM3_CHECK_EQ(Terminal(driver, run.value()).phase, Phase::Confirmed);
    KM3_CHECK(driver.IsRunning());
    peer.wire_fault = 1;  // 读超时
    Pump(driver, 10);
    DriverSnapshot snapshot{};
    driver.ReadSnapshot(7, snapshot);
    KM3_CHECK_EQ(snapshot.validity, Validity::Missing);
    KM3_CHECK(driver.IsRunning());  // 未知不等于已停
}
KM3_TEST(queued_same_direction_speed_changes_are_replaced) {
    // 连按加速：队列里同向的旧命令被新命令替换，只有最后一条会真的下发。
    Peer peer;
    SerialRs485Device serial("offline", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    ClimbDriver driver(Config(), Boot(), serial, Now);
    auto first = Climb();
    first.payload.value = 1;
    auto second = Climb();
    second.payload.value = 1.5f;
    auto third = Climb();
    third.payload.value = 2;
    auto a = driver.Submit(first);
    auto b = driver.Submit(second);
    auto c = driver.Submit(third);
    KM3_REQUIRE(a.ok());
    KM3_REQUIRE(b.ok());
    KM3_REQUIRE(c.ok());
    unsigned replaced = 0, confirmed = 0;
    for (const auto& e : Pump(driver, 200)) {
        if ((e.ticket == a.value() || e.ticket == b.value()) && e.phase == Phase::Failed &&
            e.error == ErrorCode::ECommandRejected)
            ++replaced;
        if (e.ticket == c.value() && e.phase == Phase::Confirmed) ++confirmed;
    }
    KM3_CHECK_EQ(replaced, 2U);
    KM3_CHECK_EQ(confirmed, 1U);
    std::vector<unsigned> targets;
    for (const auto& q : peer.server.Requests())
        if (q[1] == 6 && Word(q, 2) == 0x0309) targets.push_back(Word(q, 4));
    KM3_REQUIRE(targets.size() == 2U);  // 使能前清零 + 最后一条命令的目标
    KM3_CHECK_EQ(targets[0], 0U);
    KM3_CHECK_EQ(targets[1], 200U);
    KM3_CHECK(!peer.UnexpectedWrite());
}
#ifdef KM3_L7P_HOST_TEST
// 整机形态联调：经 DriverHost 绑一条真实串口端点（PTY 假从站），用测试自己的工厂建链，
// 模拟"框架补齐 HostTransportFactory::CreateSerial 之后"的整条链路。
// 只在整棵 device 构建里编译（需要 km3_driver_host）。
namespace {
class PtySerialFactory final : public HostTransportFactory {
public:
    std::string path;
    unsigned serial_creates = 0;
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override {
        return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EInvalidConfig);
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint& endpoint) override {
        ++serial_creates;
        return Result<std::unique_ptr<IRs485Device>>::Ok(std::make_unique<SerialRs485Device>(
            endpoint.logical, path, Rs485Backend::UsbSerial, endpoint.serial,
            SerialDirectionMode::PseudoTerminal));
    }
};
DeviceConfig HostConfig(const std::string& device_path) {
    DeviceConfig c;
    c.driver_queue_capacity = 4;
    c.driver_max_pending = 4;
    BusEndpoint bus;
    bus.logical = "rs485-1";
    bus.device = device_path;
    bus.baudrate = 9600;
    bus.protocol = "modbus";
    bus.serial.baudrate = 9600;
    bus.serial.read_timeout_ms = 30;
    bus.serial.direction_delay_us = 0;
    c.rs485.push_back(bus);
    DriverInstance instance;
    instance.instance_id = 7;
    instance.runtime_id = "climb.main";
    instance.inventory_id = "climb-main-1";
    instance.model = "l7p";
    instance.bus = "rs485-1";
    instance.address = 2;
    instance.limits = {100, 2};
    instance.limits_present = true;
    instance.max_age_ms = 200;
    instance.stop_policy_approved = true;
    instance.completion_basis = CompletionBasis::FeedbackReached;
    c.instances.push_back(instance);
    return c;
}
// 整机链路用真实单调时钟：票据截止时间必须按当前时刻算，不能用夹具里的假时钟。
DriverCommand HostClimb() {
    DriverCommand command{};
    command.instance_id = 7;
    command.operation = Operation::Climb;
    command.deadline_mono_us = MonotonicUs() + 1000000;
    command.payload = {PayloadKind::Climb, 1, Direction::Up, false, 0};
    return command;
}
// 一直推到指定票据出现终态为止；驱动按 poll_interval_us 自步进，这里只负责给时间片。
ResultEvent HostTerminal(DriverHost& host, CommandTicket ticket, std::uint64_t budget_us = 4000000) {
    const auto end = MonotonicUs() + budget_us;
    while (MonotonicUs() < end) {
        host.Tick(MonotonicUs());
        const auto event = host.PollResult();
        if (event.ok()) {
            const auto& e = event.value();
            if (e.ticket == ticket &&
                (e.phase == Phase::Confirmed || e.phase == Phase::Failed ||
                 e.phase == Phase::Unknown))
                return e;
        }
        SleepUntilMonotonic(MonotonicUs() + 500);
    }
    return ResultEvent{};
}
}  // namespace
KM3_TEST(host_start_binds_serial_endpoint_and_runs_climb_then_stop) {
    const std::string path = "/tmp/km3-l7p-host.conf";
    {
        std::ofstream file(path, std::ios::binary);
        file << ConfigText();
    }
    KM3_CHECK_EQ(setenv("KM3_L7P_CONF", path.c_str(), 1), 0);
    Peer peer;
    PtySerialFactory factory;
    factory.path = peer.server.Path();
    static const DriverModelRegistration kModels[]{Registration()};
    DriverHost host;
    KM3_REQUIRE(host.Start(HostConfig(peer.server.Path()), DriverModelRegistry{kModels, 1}, Boot(),
                           &factory)
                    .ok());
    KM3_CHECK_EQ(factory.serial_creates, 1U);  // 一条 rs485-1 只建一个 owner
    const auto found = host.FindInstance("climb.main");
    KM3_REQUIRE(found.ok());
    KM3_CHECK_EQ(found.value(), InstanceId{7});
    auto ticket = host.Submit(HostClimb());
    KM3_REQUIRE(ticket.ok());
    KM3_CHECK_EQ(HostTerminal(host, ticket.value()).phase, Phase::Confirmed);
    DriverSnapshot running{};
    KM3_REQUIRE(host.ReadSnapshot(7, running).ok());
    KM3_CHECK_EQ(running.validity, Validity::Valid);
    KM3_CHECK(running.measured.enabled);
    const StopRequest request{7, StopReason::Shutdown, MonotonicUs() + 500000};
    auto stop = host.RequestStop(request);
    KM3_REQUIRE(stop.ok());
    KM3_CHECK_EQ(HostTerminal(host, stop.value()).phase, Phase::Confirmed);
    DriverSnapshot stopped{};
    KM3_REQUIRE(host.ReadSnapshot(7, stopped).ok());
    KM3_CHECK(stopped.measured.speed_mps == 0);
    KM3_CHECK(!stopped.measured.enabled);
    KM3_CHECK(host.Close().ok());
}
// 内置注册表只收 device/cmake/ProductionDriverAllowlist.txt 里的物理型号，加上各目录
// 自己的 registration.json。l7p 没有描述文件，所以在放开白名单之前，整机即使建起端点也
// 走不到工厂。本用例对两种框架状态都成立：未批准时必须整条拒绝且不触碰串口。
KM3_TEST(host_builtin_registry_decides_whether_l7p_is_reachable) {
    const std::string path = "/tmp/km3-l7p-builtin.conf";
    {
        std::ofstream file(path, std::ios::binary);
        file << ConfigText();
    }
    KM3_CHECK_EQ(setenv("KM3_L7P_CONF", path.c_str(), 1), 0);
    const auto builtin = BuiltinDriverRegistry();
    bool registered = false;
    for (std::size_t i = 0; i < builtin.count; ++i)
        if (std::string(builtin.entries[i].factory.model) == "l7p") registered = true;
    Peer peer;
    PtySerialFactory factory;
    factory.path = peer.server.Path();
    DriverHost host;
    const auto started = host.Start(HostConfig(peer.server.Path()), builtin, Boot(), &factory);
    if (registered) {
        KM3_CHECK(started.ok());
        KM3_CHECK_EQ(factory.serial_creates, 1U);
        KM3_CHECK(host.Close().ok());
    } else {
        KM3_CHECK_EQ(started.code(), ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(factory.serial_creates, 0U);  // 连端点都不建
        KM3_CHECK(peer.server.Requests().empty());  // 一条帧都不发
    }
    KM3_CHECK_EQ(unsetenv("KM3_L7P_CONF"), 0);
}
#endif  // KM3_L7P_HOST_TEST
KM3_TEST_MAIN()
