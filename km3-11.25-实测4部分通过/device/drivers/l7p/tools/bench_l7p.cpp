/**
 * @file    bench_l7p.cpp
 * @brief   L7P 爬绳器单模块台架入口：开串口、构造驱动、交给会话
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   端口：由 --port 指定，代码里不写死设备节点
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - 默认只读：缺 --allow-motion 或 --stop-policy-approved 时，整场只有 FC03 读。
 *   - 停止策略批准来自命令行开关，不接受型号参数文件自授。
 *   - 不发参数写入、不清报警、不复位、不改波特率；诊断只读寄存器。
 *   - 串口用台架私有的 BenchSerialPort，内核 485 状态机显式关掉并回读核对（不靠
 *     "设置失败就退回"）。共享 HAL 的 KernelRs485 档在 ttyS3 上会从第二帧起失去
 *     应答；详见 docs/协作开发/主框架/T02-爬绳器驱动-交付报告.md 的框架待办一节。
 */

#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

#include "bench_l7p_session.hpp"
#include "bench_serial_port.hpp"
#include "km3/error_code.hpp"
#include "l7p_config.hpp"
#include "l7p_driver.hpp"

namespace {

volatile std::sig_atomic_t g_quit = 0;

void OnSignal(int) {
    g_quit = 1;
}

std::uint64_t NowUs() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

struct Options {
    std::string port;
    std::string conf;
    std::uint32_t baud = 9600;
    std::uint8_t stop_bits = 1;
    bool allow_motion = false;
    bool stop_policy_approved = false;
    std::uint32_t deadline_ms = 5000;
};

bool ParseOptions(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&](std::string& out) {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        std::string text;
        if (arg == "--port") {
            if (!next(options.port)) return false;
        } else if (arg == "--conf") {
            if (!next(options.conf)) return false;
        } else if (arg == "--baud") {
            if (!next(text)) return false;
            options.baud = static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 10));
        } else if (arg == "--stop-bits") {
            if (!next(text)) return false;
            options.stop_bits = static_cast<std::uint8_t>(std::strtoul(text.c_str(), nullptr, 10));
        } else if (arg == "--deadline-ms") {
            if (!next(text)) return false;
            options.deadline_ms = static_cast<std::uint32_t>(std::strtoul(text.c_str(), nullptr, 10));
        } else if (arg == "--allow-motion") {
            options.allow_motion = true;
        } else if (arg == "--stop-policy-approved") {
            options.stop_policy_approved = true;
        } else if (arg == "--help" || arg == "-h") {
            return false;
        } else {
            std::fprintf(stderr, "无法识别的参数: %s\n", arg.c_str());
            return false;
        }
    }
    if (options.conf.empty()) options.conf = km3::drivers::l7p::L7pConfigPath();
    return !options.port.empty();
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    Options options;
    if (!ParseOptions(argc, argv, options)) {
        std::printf(
            "L7P 爬绳器单模块台架\n"
            "  --port <设备节点>          必填，串口设备节点由命令行给出，代码里不写死\n"
            "  --conf <型号参数文件>      缺省取环境变量 KM3_L7P_CONF 或 /etc/km3/l7p.conf\n"
            "  --baud <波特率>            缺省 9600\n"
            "  --stop-bits <1|2>          缺省 1（8N1）\n"
            "  --deadline-ms <毫秒>       每条命令的确认预算，缺省 5000\n"
            "  --allow-motion             允许发运动命令（还需要 --stop-policy-approved）\n"
            "  --stop-policy-approved     声明停止策略已获负责人批准；缺任一个都只读\n"
            "  --help                     显示本帮助\n");
        return 1;
    }
    auto loaded = km3::drivers::l7p::LoadL7pConfigFile(options.conf);
    if (!loaded.ok()) {
        std::fprintf(stderr, "型号参数文件不可用: %s（错误码 %d %s）\n", options.conf.c_str(),
                     static_cast<int>(loaded.code()), km3::ToString(loaded.code()));
        return 1;
    }
    km3::drivers::l7p::L7pConfig config = loaded.value();
    // 停止批准只认命令行开关；型号参数文件里的同名键已被解析器拒绝。
    config.stop_policy_approved = options.allow_motion && options.stop_policy_approved;

    km3::SerialConfig serial_config;
    serial_config.baudrate = options.baud;
    serial_config.data_bits = 8;
    serial_config.stop_bits = options.stop_bits;
    serial_config.parity = 'N';
    // 9600 8N1 下实测单块往返约 29 ms（3 字应答），50 ms 预算过于贴边：
    // 一次超时就会 poison modbus 客户端，此后整场都因 ECommandRejected 失败。
    serial_config.read_timeout_ms = 300;
    serial_config.direction_delay_us = 200;
    km3::drivers::l7p::bench::BenchSerialPort serial("rs485-l7p-bench", options.port,
                                                    serial_config);
    const auto opened = serial.Open();
    if (!opened.ok()) {
        std::fprintf(stderr, "打开串口失败: %s（错误码 %d %s）\n", options.port.c_str(),
                     static_cast<int>(opened.code()), km3::ToString(opened.code()));
        return 1;
    }

    km3::driver::BootId boot{};
    for (auto& byte : boot.bytes) byte = static_cast<std::uint8_t>(std::rand() & 0xFF);
    boot.bytes[0] |= 1U;
    km3::drivers::l7p::ClimbDriver driver(config, boot, serial, NowUs);
    if (!driver.ConfigurationStatus().ok()) {
        std::fprintf(stderr, "配置未通过校验：检查型号参数文件与串口格式（错误码 %d %s）\n",
                     static_cast<int>(driver.ConfigurationStatus().code()),
                     km3::ToString(driver.ConfigurationStatus().code()));
        return 1;
    }

    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    std::printf("L7P 台架已就绪：%s %u 8N%u 站号 %u，实例 %u\n", options.port.c_str(), options.baud,
                options.stop_bits, static_cast<unsigned>(config.slave),
                static_cast<unsigned>(config.instance_id));
    // 两个上限取小者才是真正能被受理的转速，把换算过程一起打出来，免得对着 100 猜。
    const double by_speed =
        static_cast<double>(config.limits.max_climb_speed_mps) * 60.0 /
        config.metres_per_motor_revolution;
    const double effective_rpm =
        by_speed < static_cast<double>(config.max_rpm) ? by_speed : static_cast<double>(config.max_rpm);
    std::printf("转速上限：max_rpm=%u，每转 %.4f m、max_climb_speed_mps=%.2f 换算得 %.0f rpm，"
                "实际受理 %.0f rpm\n",
                static_cast<unsigned>(config.max_rpm), config.metres_per_motor_revolution,
                static_cast<double>(config.limits.max_climb_speed_mps), by_speed, effective_rpm);
    std::printf("方向控制：台架私有串口，内核 485 状态机已关闭；整机侧用 TransceiverAuto 同法\n");

    km3::drivers::l7p::bench::SessionOptions session_options;
    session_options.motion_enabled = options.allow_motion;
    session_options.stop_policy_approved = options.stop_policy_approved;
    session_options.deadline_us = static_cast<std::uint64_t>(options.deadline_ms) * 1000U;
    km3::drivers::l7p::bench::Session session(driver, serial, config, session_options, std::cin,
                                              std::cout, g_quit);
    const int code = session.Run();
    // 退出时把总线计数留下：超时与 CRC 错误分别计数，便于判断是哪一类故障。
    const auto stats = serial.Stats();
    std::printf("总线统计：发送 %llu 接收 %llu 超时 %llu CRC错误 %llu 封帧错误 %llu\n",
                static_cast<unsigned long long>(stats.tx_transactions),
                static_cast<unsigned long long>(stats.rx_transactions),
                static_cast<unsigned long long>(stats.timeouts),
                static_cast<unsigned long long>(stats.crc_errors),
                static_cast<unsigned long long>(stats.framing_errors));
    if (serial.IsPoisoned()) std::printf("串口已被 poison：事务失配后不再复用\n");
    return code;
}
