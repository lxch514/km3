/**
 * @file    bench_relay.cpp
 * @brief   继电器毛刷单模块中文台架：默认只读巡检，显式动作模式下才发写帧
 *
 * @hardware
 *   型号：ZS-DI0-R-10A-10-R-485
 *   ID  ：0x12（站号 18，可用 --slave 覆盖）
 *   端口：--port 指定的物理节点；代码里不写死设备名
 *   波特率：9600，8N1（可用 --baud 覆盖）
 *   通信协议：Modbus RTU（FC01 读线圈 / FC05 写单线圈），半双工由板载收发器自动换向
 *
 * @note
 *   - 台架独占整个串口：整机服务占着同一个口时打开会失败，本工具拒绝运行，
 *     由操作者自己退出服务，不自行杀进程、不停止生产服务。
 *   - 默认只读：启动、巡检、退出、Ctrl+C 全路径零写帧。
 *   - 动作模式要求 --action 与 --stop-policy-approved 同时给出，退出时走有界停止；
 *     停止未确认如实显示 Unknown，不打印“退出安全完成”。
 *   - 复用同一个 RelayDriver 与共享 HAL 串口实现，不重写 Modbus、互锁或毛刷动作。
 */

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "km3/clock.hpp"
#include "km3/driver_api.hpp"
#include "km3/hal/serial_rs485_device.hpp"
#include "relay_config.hpp"
#include "relay_driver.hpp"

namespace {

using namespace km3::drivers::zs_di0_r_10a_10_r_485;
using km3::driver::Phase;

std::atomic<bool> g_running{true};

void OnSignal(int) { g_running = false; }

struct Options {
    std::string port;
    std::string relay_conf;
    std::uint32_t baud = 9600;
    long timeout_ms = 100;
    long direction_delay_us = 200;
    long slave = -1;
    long forward = -1;
    long reverse = -1;
    long channel_count = -1;
    long poll_ms = -1;
    long gap_ms = -1;
    long instance = -1;
    long duration_ms = 0;
    bool action = false;
    bool stop_policy_approved = false;
    bool help = false;
};

void PrintHelp() {
    std::printf(
        "继电器毛刷台架（ZS-DI0-R-10A-10-R-485）\n"
        "\n"
        "用法：bench_relay --port <物理节点> [选项]\n"
        "\n"
        "必填\n"
        "  --port PATH              串口节点；代码里不写死设备名\n"
        "  --relay-conf PATH        型号参数文件，默认取 KM3_RELAY_CONF，否则 /etc/km3/relay.conf\n"
        "\n"
        "串口与设备\n"
        "  --baud N                 波特率，默认 9600；本型号要求 9600/8N1\n"
        "  --slave N                从站站号，默认取型号参数文件的 slave\n"
        "  --timeout-ms N           单事务读超时，默认 100\n"
        "  --direction-delay-us N   收发切换稳定时间，默认 200\n"
        "\n"
        "通道与节拍\n"
        "  --channel-count N        板载输出路数，默认取型号参数文件（10）\n"
        "  --forward N              毛刷正转通道，默认取型号参数文件（3）\n"
        "  --reverse N              毛刷反转通道，默认取型号参数文件（4）\n"
        "  --poll-ms N              空闲巡检间隔，默认取型号参数文件（500）\n"
        "  --gap-ms N               换向断开间隔，默认取型号参数文件\n"
        "  --instance N             实例号，默认取型号参数文件\n"
        "\n"
        "运行方式\n"
        "  默认只读：打印十路输出、3/4 方向、有效性、样本年龄、错误与事务统计，全程零写帧\n"
        "  --duration-ms N          只读模式运行时长，0 表示直到 Ctrl+C\n"
        "  --action                 进入动作模式（正转/反转/停止/只读巡检）\n"
        "  --stop-policy-approved   动作许可：明确声明本次操作已获停止策略批准\n"
        "  --help                   打印本说明\n"
        "\n"
        "退出行为\n"
        "  只读模式：Ctrl+C 或到期直接退出，不发任何写帧\n"
        "  动作模式：退出/Ctrl+C/到期先走有界停止，停止未确认显示 Unknown\n"
        "\n"
        "注意：台架独占串口。整机服务占用同一个口时本工具拒绝运行，\n"
        "      请自行停止服务后再测，工具不会杀进程。\n");
}

bool Number(const char* text, long& out) {
    if (text == nullptr || *text == '\0') return false;
    char* end = nullptr;
    const long value = std::strtol(text, &end, 10);
    if (end == nullptr || *end != '\0') return false;
    out = value;
    return true;
}

bool Parse(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        const auto take = [&](std::string& out) {
            if (i + 1 >= argc) return false;
            out = argv[++i];
            return true;
        };
        const auto take_number = [&](long& out) {
            if (i + 1 >= argc) return false;
            return Number(argv[++i], out);
        };
        if (key == "--help" || key == "-h") {
            options.help = true;
        } else if (key == "--port") {
            if (!take(options.port)) return false;
        } else if (key == "--relay-conf") {
            if (!take(options.relay_conf)) return false;
        } else if (key == "--baud") {
            long value = 0;
            if (!take_number(value) || value <= 0) return false;
            options.baud = static_cast<std::uint32_t>(value);
        } else if (key == "--timeout-ms") {
            if (!take_number(options.timeout_ms) || options.timeout_ms <= 0) return false;
        } else if (key == "--direction-delay-us") {
            if (!take_number(options.direction_delay_us) || options.direction_delay_us < 0)
                return false;
        } else if (key == "--slave") {
            if (!take_number(options.slave)) return false;
        } else if (key == "--forward") {
            if (!take_number(options.forward)) return false;
        } else if (key == "--reverse") {
            if (!take_number(options.reverse)) return false;
        } else if (key == "--channel-count") {
            if (!take_number(options.channel_count)) return false;
        } else if (key == "--poll-ms") {
            if (!take_number(options.poll_ms) || options.poll_ms <= 0) return false;
        } else if (key == "--gap-ms") {
            if (!take_number(options.gap_ms) || options.gap_ms <= 0) return false;
        } else if (key == "--instance") {
            if (!take_number(options.instance)) return false;
        } else if (key == "--duration-ms") {
            if (!take_number(options.duration_ms) || options.duration_ms < 0) return false;
        } else if (key == "--action") {
            options.action = true;
        } else if (key == "--stop-policy-approved") {
            options.stop_policy_approved = true;
        } else {
            std::printf("未知参数：%s（用 --help 看用法）\n", key.c_str());
            return false;
        }
    }
    return true;
}

const char* DirectionText(BrushDirection direction) {
    switch (direction) {
    case BrushDirection::Forward: return "正转";
    case BrushDirection::Reverse: return "反转";
    default: return "停止";
    }
}

const char* PhaseText(Phase phase) {
    switch (phase) {
    case Phase::Accepted: return "已受理";
    case Phase::Sent: return "已发送";
    case Phase::Confirmed: return "已确认";
    case Phase::Failed: return "失败";
    default: return "未知";
    }
}

// 有效性必须看快照自己声明的 validity：ReadSnapshot 成功只代表实例号对得上，
// 不代表已经有可信样本。台架不能把“没有样本”显示成“有效”。
const char* ValidityText(km3::driver::Validity validity) {
    switch (validity) {
    case km3::driver::Validity::Valid: return "有效";
    case km3::driver::Validity::Stale: return "过期";
    case km3::driver::Validity::Missing: return "无样本";
    case km3::driver::Validity::Fault: return "故障";
    case km3::driver::Validity::Unsupported: return "不支持";
    default: return "未知";
    }
}

struct Bench {
    km3::SerialRs485Device& device;
    RelayDriver& driver;
    RelayConfig config;

    // 驱动的事件队列只在这里被排空；没有票据时它只推进空闲巡检（纯读）。
    void PumpFor(std::uint64_t microseconds) {
        const auto until = km3::MonotonicUs() + microseconds;
        while (g_running.load() && km3::MonotonicUs() < until) {
            while (driver.PollResult().ok()) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    void PrintState() {
        const auto diagnostics = driver.Diagnostics();
        km3::driver::DriverSnapshot snapshot{};
        const auto status = driver.ReadSnapshot(config.instance_id, snapshot);
        const auto stats = device.Stats();
        std::uint64_t age_ms = 0;
        const auto now = km3::MonotonicUs();
        if (snapshot.sample_mono_us != 0 && now > snapshot.sample_mono_us)
            age_ms = (now - snapshot.sample_mono_us) / 1000U;
        std::printf(
            "输出位图=0x%04x 正转组%d+%d=%s 反转组%d+%d=%s 方向=%s 有效性=%s 样本年龄=%llums 错误=%s\n"
            "  事务 发/收=%llu/%llu 超时=%llu CRC错=%llu 帧错=%llu 已恢复=%llu 互锁故障=%s\n",
            static_cast<unsigned>(diagnostics.outputs),
            static_cast<int>(config.forward_channel),
            static_cast<int>(config.forward_pair_channel),
            diagnostics.forward_on ? "吸合" : "断开",
            static_cast<int>(config.reverse_channel),
            static_cast<int>(config.reverse_pair_channel),
            diagnostics.reverse_on ? "吸合" : "断开",
            DirectionText(driver.Direction()),
            status.ok() ? ValidityText(snapshot.validity) : "读取失败",
            static_cast<unsigned long long>(age_ms),
            km3::ToString(snapshot.error),
            static_cast<unsigned long long>(stats.tx_transactions),
            static_cast<unsigned long long>(stats.rx_transactions),
            static_cast<unsigned long long>(stats.timeouts),
            static_cast<unsigned long long>(stats.crc_errors),
            static_cast<unsigned long long>(stats.framing_errors),
            static_cast<unsigned long long>(stats.sessions_recovered),
            diagnostics.interlock_fault ? "是" : "否");
    }

    // 下一条命令并等它终态；预算用完按 Unknown 报，不宣称已执行或已停止。
    Phase Issue(const char* label, std::uint16_t channel, bool enabled,
                std::uint64_t budget_us) {
        km3::driver::DriverCommand command{};
        command.instance_id = config.instance_id;
        command.operation = km3::driver::Operation::SetRelayChannel;
        command.deadline_mono_us = km3::MonotonicUs() + budget_us;
        command.payload.kind = km3::driver::PayloadKind::Channel;
        command.payload.channel = channel;
        command.payload.enabled = enabled;
        const auto ticket = driver.Submit(command);
        if (!ticket.ok()) {
            std::printf("  %s：被拒绝（%s）\n", label, km3::ToString(ticket.code()));
            return Phase::Failed;
        }
        std::printf("  %s：票据=%llu，等回读确认…\n", label,
                    static_cast<unsigned long long>(ticket.value()));
        const auto until = km3::MonotonicUs() + budget_us;
        while (km3::MonotonicUs() < until) {
            for (;;) {
                auto event = driver.PollResult();
                if (!event.ok()) break;
                if (event.value().ticket != ticket.value()) continue;
                if (event.value().phase == Phase::Accepted ||
                    event.value().phase == Phase::Sent)
                    continue;
                std::printf("  %s：%s（%s）\n", label, PhaseText(event.value().phase),
                            km3::ToString(event.value().error));
                return event.value().phase;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::printf("  %s：票据超时，结果未知（Unknown）\n", label);
        return Phase::Unknown;
    }

    Phase Stop(std::uint64_t budget_us) {
        km3::driver::StopRequest request{};
        request.instance_id = config.instance_id;
        request.reason = km3::driver::StopReason::Shutdown;
        request.deadline_mono_us = km3::MonotonicUs() + budget_us;
        const auto ticket = driver.RequestStop(request);
        if (!ticket.ok()) {
            std::printf("  停止：被拒绝（%s）\n", km3::ToString(ticket.code()));
            return Phase::Failed;
        }
        std::printf("  停止：票据=%llu，等回读确认…\n",
                    static_cast<unsigned long long>(ticket.value()));
        const auto until = km3::MonotonicUs() + budget_us;
        while (km3::MonotonicUs() < until) {
            for (;;) {
                auto event = driver.PollResult();
                if (!event.ok()) break;
                if (event.value().phase == Phase::Accepted ||
                    event.value().phase == Phase::Sent)
                    continue;
                std::printf("  停止：%s（%s）\n", PhaseText(event.value().phase),
                            km3::ToString(event.value().error));
                return event.value().phase;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::printf("  停止：回读超时，输出状态未知（Unknown）\n");
        return Phase::Unknown;
    }

    // 有界停止：最多两轮，每轮有票据预算；不确认就打 Unknown，不装作已安全停止。
    void BoundedStop() {
        for (int attempt = 0; attempt < 2; ++attempt) {
            const auto phase = Stop(3000000);
            if (phase == Phase::Confirmed) return;
        }
        std::printf("  停止未确认：继电器输出状态未知，请人工确认毛刷已断。\n");
    }
};

}  // namespace

int main(int argc, char** argv) {
    Options options;
    if (!Parse(argc, argv, options)) return 2;
    if (options.help) {
        PrintHelp();
        return 0;
    }
    if (options.port.empty()) {
        std::printf("缺少 --port。台架不猜设备名，请显式给出物理节点（--help 看用法）。\n");
        return 2;
    }
    if (options.action && !options.stop_policy_approved) {
        std::printf("动作模式需要同时给出 --stop-policy-approved：\n"
                    "  只有在本次操作已获停止策略批准时才加这个开关。\n");
        return 2;
    }

    // 型号参数：先读文件，再让命令行覆盖；命令行只覆盖，不提供物理默认值。
    const std::string conf_path =
        options.relay_conf.empty() ? RelayConfigPath() : options.relay_conf;
    auto loaded = LoadRelayConfigFile(conf_path);
    if (!loaded.ok()) {
        std::printf("读型号参数文件失败：%s（%s）。先用 --relay-conf 指到 relay.conf。\n",
                    conf_path.c_str(), km3::ToString(loaded.code()));
        return 2;
    }
    RelayConfig config = loaded.value();
    if (options.slave > 0) config.slave = static_cast<std::uint8_t>(options.slave);
    if (options.forward > 0) config.forward_channel = static_cast<std::uint16_t>(options.forward);
    if (options.reverse > 0) config.reverse_channel = static_cast<std::uint16_t>(options.reverse);
    if (options.channel_count > 0)
        config.channel_count = static_cast<std::uint16_t>(options.channel_count);
    if (options.poll_ms > 0) config.poll_interval_us = static_cast<std::uint32_t>(options.poll_ms * 1000);
    if (options.gap_ms > 0) config.reversal_gap_ms = static_cast<std::uint32_t>(options.gap_ms);
    if (options.instance > 0) config.instance_id = static_cast<km3::driver::InstanceId>(options.instance);
    config.stop_policy_approved = options.stop_policy_approved;
    const auto valid = ValidateRelayConfig(config);
    if (!valid.ok()) {
        std::printf("型号参数不合法（%s）：检查站号、通道归属与换向间隔。\n",
                    km3::ToString(valid.code()));
        return 2;
    }

    km3::SerialConfig serial{};
    serial.baudrate = options.baud;
    serial.data_bits = 8;
    serial.stop_bits = 1;
    serial.parity = 'N';
    serial.read_timeout_ms = static_cast<int>(options.timeout_ms);
    serial.direction_delay_us = static_cast<int>(options.direction_delay_us);

    // 独占打开：TIOCEXCL 失败就是“口已被别的进程占着”，由操作者自己处理。
    km3::SerialRs485Device device("rs485-1", options.port, km3::Rs485Backend::NativeSerial, serial,
                                  km3::SerialDirectionMode::TransceiverAuto);
    const auto opened = device.Open();
    if (!opened.ok()) {
        std::printf(
            "打开 %s 失败（%s）。\n"
            "  若整机服务正占用同一个串口，请自行停止该服务后再测；本工具不会杀进程。\n",
            options.port.c_str(), km3::ToString(opened.code()));
        return 1;
    }
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);

    km3::driver::BootId boot{};
    for (std::size_t i = 0; i < sizeof(boot.bytes); ++i)
        boot.bytes[i] = static_cast<std::uint8_t>(0x11U + i);
    RelayDriver driver(config, boot, device);
    if (!driver.ConfigurationStatus().ok()) {
        std::printf("驱动配置未通过校验，台架不启动。\n");
        return 2;
    }

    std::printf("继电器台架：端点=%s 站号=%d 路数=%d 正转=%d 反转=%d 巡检=%dms 换向间隔=%dms\n",
                options.port.c_str(), static_cast<int>(config.slave),
                static_cast<int>(config.channel_count),
                static_cast<int>(config.forward_channel),
                static_cast<int>(config.reverse_channel),
                static_cast<int>(config.poll_interval_us / 1000),
                static_cast<int>(config.reversal_gap_ms));
    Bench bench{device, driver, config};

    if (!options.action) {
        // 只读：不发任何写帧，到期或 Ctrl+C 直接退出，析构也不发帧。
        std::printf("只读模式：只发 FC01 读线圈，零写帧。Ctrl+C 退出。\n");
        const auto until = options.duration_ms == 0
                               ? UINT64_MAX
                               : km3::MonotonicUs() +
                                     static_cast<std::uint64_t>(options.duration_ms) * 1000U;
        while (g_running.load() && km3::MonotonicUs() < until) {
            while (driver.PollResult().ok()) {
            }
            bench.PrintState();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        std::printf("只读模式退出：本轮没有发出任何写帧。\n");
        return 0;
    }

    std::printf("动作模式：危险写入，确认毛刷周围无人、无缠绕物后继续。\n");
    std::printf("  1 正转  2 反转  3 停止  4 只读巡检  0 退出\n");
    char line[32];
    while (g_running.load()) {
        std::printf("请选择> ");
        std::fflush(stdout);
        if (std::fgets(line, sizeof(line), stdin) == nullptr) break;
        const char choice = line[0];
        if (choice == '0') break;
        if (choice == '1') {
            bench.Issue("正转", config.forward_channel, true, 3000000);
        } else if (choice == '2') {
            bench.Issue("反转", config.reverse_channel, true, 3000000);
        } else if (choice == '3') {
            bench.Stop(3000000);
        } else if (choice == '4') {
            bench.PumpFor(2000000);
            bench.PrintState();
        } else {
            std::printf("  只认 1/2/3/4/0。\n");
            continue;
        }
        bench.PrintState();
    }
    // 退出/Ctrl+C/到期：走有界显式停止，未确认如实报 Unknown。
    std::printf("退出前执行有界停止…\n");
    bench.BoundedStop();
    return 0;
}
