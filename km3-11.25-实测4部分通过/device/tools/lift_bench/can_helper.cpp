#include "isolated_can.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <signal.h>
#include <unistd.h>

namespace {
std::string JsonString(const char* value) {
    std::string result = "\"";
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(value); *p; ++p) {
        if (*p == '"' || *p == '\\') {
            result += '\\';
            result += static_cast<char>(*p);
        } else if (*p < 0x20) {
            char escape[7];
            std::snprintf(escape, sizeof(escape), "\\u%04x", unsigned(*p));
            result += escape;
        } else {
            result += static_cast<char>(*p);
        }
    }
    return result + '"';
}

void PrintEnumerationFailure(int code, const km3::LysEnumerationDiagnostic& d) {
    const auto& u = d.usb;
    std::fprintf(stderr,
                 "列出模块失败，错误码 %d；阶段：%s；设备类型=%u 下标=%u；"
                 "阶段调用=%s 原始状态=%u (0x%08x)\n",
                 code, km3::LysEnumerationStageName(d.stage), d.device_type, d.device_index,
                 d.invoked ? "是" : "否", d.raw_status, d.raw_status);
    if (d.open_invoked || d.close_invoked)
        std::fprintf(stderr, "Open 调用=%s 状态=%u (0x%08x)；Close 调用=%s 状态=%u (0x%08x)\n",
                     d.open_invoked ? "是" : "否", d.open_status, d.open_status,
                     d.close_invoked ? "是" : "否", d.close_status, d.close_status);
    if (u.valid || u.failure != km3::LysUsbIdentityFailure::None || u.sdk_open_invoked ||
        u.usb_open_invoked || u.open_attempts || u.open_successes || u.other_thread_opens) {
        std::fprintf(stderr,
                     "USB 捕获：有效=%s 失败=%s 尝试=%u 成功=%u 其他线程打开=%u；"
                     "SDK Open 调用=%s 原始状态=%u (0x%08x)；"
                     "USB Open 调用=%s 状态=%d；句柄已移交=%s\n",
                     u.valid ? "是" : "否", km3::LysUsbIdentityFailureName(u.failure),
                     u.open_attempts, u.open_successes, u.other_thread_opens,
                     u.sdk_open_invoked ? "是" : "否", u.sdk_open_status, u.sdk_open_status,
                     u.usb_open_invoked ? "是" : "否", u.usb_open_status,
                     u.handed_off ? "是" : "否");
    }
    const auto stage = JsonString(km3::LysEnumerationStageName(d.stage));
    const auto usb_failure = JsonString(km3::LysUsbIdentityFailureName(u.failure));
    std::fprintf(stderr,
                 "list_diagnostic_json={\"error_code\":%d,\"stage\":%u,\"stage_name\":%s,"
                 "\"device_type\":%u,\"device_index\":%u,\"invoked\":%s,\"raw_status\":%u,"
                 "\"open_invoked\":%s,\"open_status\":%u,\"close_invoked\":%s,\"close_status\":%u,"
                 "\"usb_valid\":%s,\"usb_failure\":%u,\"usb_failure_name\":%s,"
                 "\"usb_open_attempts\":%u,\"usb_open_successes\":%u,\"usb_other_thread_opens\":%u,"
                 "\"sdk_open_invoked\":%s,\"sdk_open_status\":%u,\"usb_open_invoked\":%s,"
                 "\"usb_open_status\":%d,\"usb_handed_off\":%s}\n",
                 code, unsigned(d.stage), stage.c_str(), d.device_type, d.device_index,
                 d.invoked ? "true" : "false", d.raw_status, d.open_invoked ? "true" : "false",
                 d.open_status, d.close_invoked ? "true" : "false", d.close_status,
                 u.valid ? "true" : "false", unsigned(u.failure), usb_failure.c_str(),
                 u.open_attempts, u.open_successes, u.other_thread_opens,
                 u.sdk_open_invoked ? "true" : "false", u.sdk_open_status,
                 u.usb_open_invoked ? "true" : "false", u.usb_open_status,
                 u.handed_off ? "true" : "false");
}
}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--helper") == 0) {
        // Only the IPC helper delegates terminal Ctrl-C/Ctrl-Z to its TUI
        // parent. Spawn blocks these before exec, including the loader window;
        // ignore before unblocking. SIG_IGN survives the binding re-exec below.
        // Keep the parent's process group and TERM/KILL/EOF cleanup unchanged.
        struct sigaction ignored {};
        ignored.sa_handler = SIG_IGN;
        sigemptyset(&ignored.sa_mask);
        sigset_t terminal_signals;
        sigemptyset(&terminal_signals);
        sigaddset(&terminal_signals, SIGINT);
        sigaddset(&terminal_signals, SIGTSTP);
        if (::sigaction(SIGINT, &ignored, nullptr) != 0 ||
            ::sigaction(SIGTSTP, &ignored, nullptr) != 0 ||
            ::sigprocmask(SIG_UNBLOCK, &terminal_signals, nullptr) != 0) {
            std::perror("辅助进程终端信号初始化失败");
            return 1;
        }
    }
#if defined(__aarch64__) || defined(KM3_LYS_USB_IDENTITY_TEST)
    // Resolving an already startup-lazy SDK with dlopen(NOW) is insufficient on
    // the supported glibc. Re-exec BEFORE any SDK API/IPC work so ld.so resolves
    // its imports eagerly. exec preserves PID, argv and inherited non-CLOEXEC
    // IPC fd198. The bridge still checks the actual slot; env is not authority.
    const char* bind_now = std::getenv("LD_BIND_NOW");
    if (!bind_now || std::strcmp(bind_now, "1") != 0) {
        if (::setenv("LD_BIND_NOW", "1", 1) == 0)
            ::execv("/proc/self/exe", argv);
        std::perror("辅助进程即时绑定重启失败");
        return 1;
    }
#endif
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::puts("LYS 隔离传输辅助进程（仅由台架库启动，无运动协议）");
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "--list-modules") {
        km3::LysConfig c;
        c.device_type = 41;
        c.ownership_directory = "/data/km3/hwtools/lys-ownership";
        if (const char* port = std::getenv("KM3_LIFT_FIXED_FD2_PORT")) {
            c.capability_source = km3::LysCapabilitySource::UserConfiguredFd2;
            c.fixed_fd2_physical_port = port;
        }
        int next = 2;
        if (next < argc && std::string(argv[next]) != "--fixed-fd2-port")
            c.ownership_directory = argv[next++];
        if (next < argc) {
            if (argc - next != 2 || std::string(argv[next]) != "--fixed-fd2-port")
                return 2;
            c.capability_source = km3::LysCapabilitySource::UserConfiguredFd2;
            c.fixed_fd2_physical_port = argv[next + 1];
        }
        km3::LysEnumerationDiagnostic diagnostic;
        auto r = km3::EnumerateLysModules(c, km3::RealLysSdk(), &diagnostic);
        if (!r) {
            PrintEnumerationFailure(static_cast<int>(r.code()), diagnostic);
            return 1;
        }
        std::printf("模块数量：%zu\n", r.value().size());
        for (const auto& m : r.value()) {
            const auto count = m.board_info_invoked && m.board_info_status == 1
                                   ? std::to_string(m.channel_count)
                                   : "未知";
            std::printf("devIndex=%u 类型=%u SDK通道数=%s 序列号=%s 身份来源=%s 能力来源=%s；"
                        "BoardInfo调用=%s 原始状态=%u\n",
                        m.index, m.device_type, count.c_str(),
                        m.serial.empty() ? "未知" : m.serial.c_str(),
                        km3::LysIdentitySourceName(m.source),
                        km3::LysCapabilitySourceName(m.capability_source),
                        m.board_info_invoked ? "是" : "否", m.board_info_status);
        }
        // List-time observations cover completed calls only; they are not a
        // hard bound on real adapter TX/RX or calls that remain hung.
        const auto timing = km3::GetLysSdkTiming();
        std::printf("sdk_timing_json={\"calls\":%llu,\"admission_timeouts\":%llu,"
                    "\"overruns\":%llu,\"max_hold_us\":%llu,\"hold_histogram\":["
                    "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu]}\n",
                    static_cast<unsigned long long>(timing.calls),
                    static_cast<unsigned long long>(timing.admission_timeouts),
                    static_cast<unsigned long long>(timing.overruns),
                    static_cast<unsigned long long>(timing.max_hold_us),
                    static_cast<unsigned long long>(timing.hold_histogram[0]),
                    static_cast<unsigned long long>(timing.hold_histogram[1]),
                    static_cast<unsigned long long>(timing.hold_histogram[2]),
                    static_cast<unsigned long long>(timing.hold_histogram[3]),
                    static_cast<unsigned long long>(timing.hold_histogram[4]),
                    static_cast<unsigned long long>(timing.hold_histogram[5]),
                    static_cast<unsigned long long>(timing.hold_histogram[6]),
                    static_cast<unsigned long long>(timing.hold_histogram[7]));
        return 0;
    }
    if ((argc != 10 && argc != 12) || std::string(argv[1]) != "--helper" ||
        (argc == 12 && std::string(argv[10]) != "--fixed-fd2-port"))
        return 2;
    std::array<km3::LysConfig, 2> configs;
    for (unsigned i = 0; i < 2; ++i) {
        auto& c = configs[i];
        c.serial = argv[2];
        c.device_type = static_cast<std::uint32_t>(std::stoul(argv[3]));
        c.mode = i ? km3::LysMode::Fd : km3::LysMode::Classic;
        c.channel = static_cast<std::uint32_t>(std::stoul(argv[4 + i]));
        c.logical = i ? "P65" : "PMMP";
        c.ownership_directory = argv[7];
        if (argc == 12) {
            c.capability_source = km3::LysCapabilitySource::UserConfiguredFd2;
            c.fixed_fd2_physical_port = argv[11];
        }
    }
    return km3::lift_bench::RunCanHelper({198, 199}, configs, argv[6], {argv[8], argv[9]});
}
