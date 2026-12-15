/**
 * @file    test_l7p_bench.cpp
 * @brief   L7P 台架只读门禁回归测试（PTY 夹具，不接触真实串口）
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - 证明缺开关时台架全程不产生 FC06 写帧，菜单 3/4/5/7 一律被拒。
 *   - 证明型号参数文件无权授予停止策略，未批准的实例连驱动都建不起来。
 *   - 量化一次 PollResult 的串行阻塞：host 接管后整串轮询仍只打一帧。
 */

#include "km3/clock.hpp"
#include "km3/hal/serial_rs485_device.hpp"
#include "bench_l7p_session.hpp"
#include "l7p_config.hpp"
#include "l7p_driver.hpp"
#include "port_pty_fixture.hpp"
#include "test_harness.hpp"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifndef KM3_L7P_EXAMPLE_PATH
#define KM3_L7P_EXAMPLE_PATH "device/drivers/l7p/driver/l7p.conf.example"
#endif

using namespace km3;
using namespace km3::driver;
using namespace km3::drivers::l7p;
using namespace km3test::port;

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

// 只应答 FC03 的对端：任何 FC06 都不该出现，出现了也不应答。
class ReadOnlyPeer {
public:
    ReadOnlyPeer() {
        server.Start([](const Bytes& q) {
            if (q[1] != 3) return Bytes{};
            std::vector<std::uint16_t> words(Word(q, 4), 0);
            return Registers(q[0], 3, words);
        });
    }
    std::size_t Frames() const { return server.Requests().size(); }
    std::size_t WriteFrames() const {
        std::size_t count = 0;
        for (const auto& request : server.Requests())
            if (request.size() > 1 && request[1] != 3) ++count;
        return count;
    }
    PtyServer server;
};

std::size_t Occurrences(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
        ++count;
    return count;
}

// 跑一次台架会话，返回退出码并留下输出。
int RunSession(ClimbDriver& driver, IRs485Device& serial, const L7pConfig& config,
               bench::SessionOptions options, const std::string& keys, std::string& output) {
    std::istringstream in(keys);
    std::ostringstream out;
    volatile std::sig_atomic_t quit = 0;
    bench::Session session(driver, serial, config, options, in, out, quit);
    const int rc = session.Run();
    output = out.str();
    return rc;
}

}  // namespace

KM3_TEST(bench_read_only_session_never_writes) {
    ReadOnlyPeer peer;
    SerialRs485Device serial("rs485-1", peer.server.Path(), Rs485Backend::UsbSerial, Serial(), SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    const auto config = Config();
    ClimbDriver driver(config, Boot(), serial, Now);
    const bench::SessionOptions options{};  // 两个开关都没给
    std::string output;
    KM3_CHECK_EQ(RunSession(driver, serial, config, options, "1\n2\n3\n4\n500\n5\n0\n", output), 0);
    // 菜单 3、4、5 各拒绝一次；转速那一行被当成未知选项。
    KM3_CHECK_EQ(Occurrences(output, "拒绝"), 3U);
    KM3_CHECK(output.find("只读") != std::string::npos);
    // 全程只有 FC03 读帧，没有一条 FC06。
    KM3_CHECK_EQ(peer.WriteFrames(), 0U);
    KM3_CHECK(peer.Frames() >= 3U);  // 菜单 2 的三次只读诊断
    KM3_CHECK(!driver.IsRunning());
}

KM3_TEST(bench_single_switch_still_read_only) {
    ReadOnlyPeer peer;
    SerialRs485Device serial("rs485-1", peer.server.Path(), Rs485Backend::UsbSerial, Serial(), SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    const auto config = Config();
    ClimbDriver driver(config, Boot(), serial, Now);
    for (unsigned mask = 0; mask < 2; ++mask) {
        bench::SessionOptions options;
        options.motion_enabled = mask == 0;
        options.stop_policy_approved = mask == 1;  // 只给其中一个开关
        std::string output;
        KM3_CHECK_EQ(RunSession(driver, serial, config, options, "3\n5\n0\n", output), 0);
        KM3_CHECK_EQ(Occurrences(output, "拒绝"), 2U);
        KM3_CHECK_EQ(peer.WriteFrames(), 0U);
    }
    KM3_CHECK(!driver.IsRunning());
}

KM3_TEST(bench_probe_is_refused_in_read_only_mode) {
    // 抱闸探针会置 SRV-ON，只读模式必须拒掉，否则"零写"就漏了一个口子；
    // 拒掉之后下一行也不能被当成秒数吃进去。
    ReadOnlyPeer peer;
    SerialRs485Device serial("rs485-1", peer.server.Path(), Rs485Backend::UsbSerial, Serial(), SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    const auto config = Config();
    ClimbDriver driver(config, Boot(), serial, Now);
    const bench::SessionOptions options{};
    std::string output;
    KM3_CHECK_EQ(RunSession(driver, serial, config, options, "7\n10\n5\n0\n", output), 0);
    KM3_CHECK_EQ(Occurrences(output, "拒绝"), 2U);
    KM3_CHECK(output.find("输入保持秒数") == std::string::npos);
    KM3_CHECK(output.find("抱闸探针（诊断）") == std::string::npos);
    KM3_CHECK(output.find("没有这个选项：10") != std::string::npos);
    KM3_CHECK_EQ(peer.WriteFrames(), 0U);
    KM3_CHECK(!driver.IsRunning());
}

KM3_TEST(example_config_cannot_unlock_motion) {
    // 样例文件本身不携带停止策略批准，解析出来一定是未批准。
    const auto example = LoadL7pConfigFile(KM3_L7P_EXAMPLE_PATH);
    KM3_REQUIRE(example.ok());
    KM3_CHECK(!example.value().stop_policy_approved);
    // 现场最容易犯的错：把批准位抄进型号文件，解析器必须当未知键拒绝。
    std::ifstream file(KM3_L7P_EXAMPLE_PATH, std::ios::in | std::ios::binary);
    KM3_REQUIRE(file.good());
    std::ostringstream buffer;
    buffer << file.rdbuf();
    KM3_CHECK(!ParseL7pConfig(buffer.str() + "stop_policy_approved = 1\n").ok());
}

KM3_TEST(unapproved_instance_writes_nothing) {
    ReadOnlyPeer peer;
    SerialRs485Device serial("rs485-1", peer.server.Path(), Rs485Backend::NativeSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    DriverInstance instance{};
    instance.instance_id = 7;
    instance.runtime_id = "climb.main";
    instance.model = "l7p";
    instance.bus = "rs485-1";
    instance.address = 2;
    instance.limits = {100, 2};
    instance.limits_present = true;
    instance.max_age_ms = 200;
    instance.stop_policy_approved = false;  // 未批准
    auto config = Config();
    KM3_CHECK_EQ(ApplyInstanceConfig(instance, config).code(), ErrorCode::EInvalidConfig);
    DriverFactoryContext context{};
    context.config = &instance;
    context.boot_id = Boot();
    context.can = nullptr;
    context.rs485 = &serial;
    DriverInstanceConfig descriptor{7, "climb.main", "l7p", "rs485-1", 2};
    KM3_CHECK_EQ(setenv("KM3_L7P_CONF", KM3_L7P_EXAMPLE_PATH, 1), 0);
    KM3_CHECK_EQ(Registration().factory.create(descriptor, context).code(),
                 ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(peer.Frames(), 0U);  // 建不起来，就一帧都不发
}

KM3_TEST(bench_poll_result_blocks_at_most_one_transaction) {
    // 量化串行阻塞：公共边界线程一轮会连问很多次 PollResult，
    // 只要 Tick 已经接管，一整串轮询里真正打到线上的事务仍只有一个，
    // 耗时不会随轮询次数累加。PTY 没有波特率，这里的墙钟只证明"没有连续打帧"，
    // 9600 8N1 下单帧 16.7 ms 由波特率换算，不在台架上测。
    ReadOnlyPeer peer;
    SerialRs485Device serial("rs485-1", peer.server.Path(), Rs485Backend::UsbSerial, Serial(),
                             SerialDirectionMode::PseudoTerminal);
    KM3_REQUIRE(serial.Open().ok());
    const auto config = Config();
    ClimbDriver driver(config, Boot(), serial, Now);
    driver.Tick(Now());
    const auto frames_before = peer.Frames();
    std::uint64_t worst_call_us = 0;
    for (unsigned i = 0; i < 200; ++i) {
        now_us += 100;  // 时间几乎不动，模拟同一轮里的连续轮询
        const auto started = MonotonicUs();
        driver.PollResult();
        const auto call_us = MonotonicUs() - started;
        if (call_us > worst_call_us) worst_call_us = call_us;
    }
    KM3_CHECK(peer.Frames() - frames_before <= 1U);  // 200 次轮询最多一帧
    KM3_CHECK(worst_call_us <= 50000U);              // 单次调用不超一次读超时加一帧
    // 帧额按轮补充：下一轮照样推进，不会把空闲刷新饿死。
    driver.Tick(Now());
    const auto before_progress = peer.Frames();
    for (unsigned i = 0; i < 5; ++i) {
        now_us += 1000;
        driver.PollResult();
    }
    KM3_CHECK(peer.Frames() > before_progress);
}

KM3_TEST_MAIN()
