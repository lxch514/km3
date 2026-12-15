/**
 * @file relay_brush.cpp
 * @brief 独立继电器毛刷测试，提取自 km3 ZS-DI0-R-10A-10-R-485 的协议与动作语义。
 * @hardware ZS-DI0-R-10A-10-R-485 继电器模块；/dev/ttyUSB1；9600 8N1；Modbus RTU 站号18（0x12）；通道3、5正转，通道4、6反转
 * @note 编译：g++ -std=c++17 -Wall -Wextra -Wpedantic -O2 relay_brush.cpp -o relay_brush；运行：./relay_brush [--port 串口路径]
 */
// 线圈地址=通道-1；FC01读10路，FC0F成组通断，FC05用于故障停机时断开。

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <string>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
volatile std::sig_atomic_t g_exit = 0;
void OnSignal(int) { g_exit = 1; }
constexpr std::uint16_t kForward = (1U << 2) | (1U << 4);
constexpr std::uint16_t kReverse = (1U << 3) | (1U << 5);
constexpr std::uint16_t kBrush = kForward | kReverse;

bool ValidBrushState(std::uint16_t bits) {
    const auto brush = bits & kBrush;
    return brush == 0 || brush == kForward || brush == kReverse;
}

void ReportOutputs(std::uint16_t bits) {
    std::cout << "\nRELAY_OUTPUT " << bits << '\n';
}

bool OtherOwner(const std::string& port) {
    struct stat target {};
    if (stat(port.c_str(), &target) != 0) return false;
    DIR* processes = opendir("/proc");
    if (!processes) { std::cerr << "无法检查串口占用。\n"; return true; }
    bool busy = false;
    while (auto* process = readdir(processes)) {
        if (process->d_name[0] < '0' || process->d_name[0] > '9' ||
            std::to_string(getpid()) == process->d_name) continue;
        const auto path = std::string("/proc/") + process->d_name + "/fd";
        DIR* descriptors = opendir(path.c_str());
        if (!descriptors) continue;
        while (auto* entry = readdir(descriptors)) {
            struct stat opened {};
            const auto name = path + "/" + entry->d_name;
            if (stat(name.c_str(), &opened) == 0 && S_ISCHR(opened.st_mode) &&
                opened.st_rdev == target.st_rdev) {
                std::cerr << "串口正被进程 " << process->d_name
                          << " 占用，请先退出该程序或停止相应服务。\n";
                busy = true;
                break;
            }
        }
        closedir(descriptors);
        if (busy) break;
    }
    closedir(processes);
    return busy;
}

std::uint16_t Crc(const std::vector<std::uint8_t>& bytes, std::size_t count) {
    std::uint16_t crc = 0xffff;
    for (std::size_t i = 0; i < count; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1U) ? (crc >> 1U) ^ 0xa001U : crc >> 1U;
    }
    return crc;
}

class Relay {
public:
    ~Relay() {
        if (fd_ >= 0) {
            if (saved_) tcsetattr(fd_, TCSANOW, &original_);
            ioctl(fd_, TIOCNXCL);
            close(fd_);
        }
    }
    bool Open(const std::string& path) {
        if (OtherOwner(path)) return false;
        fd_ = open(path.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) return Error("打开串口失败");
        if (flock(fd_, LOCK_EX | LOCK_NB) != 0 || ioctl(fd_, TIOCEXCL) != 0)
            return Error("串口独占失败");
        // 独占设置之后再检查一次已打开的句柄，拒绝与现有主站并发。
        if (OtherOwner(path)) return false;
        if (tcgetattr(fd_, &original_) != 0) return Error("读取串口参数失败");
        saved_ = true;
        termios settings = original_;
        cfmakeraw(&settings);
        cfsetispeed(&settings, B9600);
        cfsetospeed(&settings, B9600);
        settings.c_cflag &= ~(CSIZE | PARENB | CSTOPB | CRTSCTS);
        settings.c_cflag |= CS8 | CLOCAL | CREAD;
        settings.c_cc[VMIN] = 0;
        settings.c_cc[VTIME] = 0;
        if (tcsetattr(fd_, TCSANOW, &settings) != 0) return Error("设置9600 8N1失败");
        return tcflush(fd_, TCIOFLUSH) == 0;
    }

    bool Read(std::uint16_t& bits) {
        std::vector<std::uint8_t> response;
        if (!Exchange({18, 1, 0, 0, 0, 10}, response)) return false;
        if (response.size() != 7 || response[2] != 2 || (response[4] & 0xfcU))
            return ProtocolError("线圈回读格式错误");
        bits = response[3] | (static_cast<std::uint16_t>(response[4]) << 8U);
        return true;
    }

    bool Stop() {
        std::uint16_t bits = 0;
        const bool known = Read(bits);
        if (known && bits == 0) {
            ReportStopped();
            return true;
        }
        if (WriteCoils(0, 10, 0) && ConfirmStopped()) return true;

        // 批量断开失败时，仍尽力逐路断开。逐路写入仅用于断开。
        const bool have_recent_state = Read(bits);
        constexpr unsigned channels[] = {3, 5, 4, 6, 1, 2, 7, 8, 9, 10};
        for (unsigned channel : channels) {
            if (!have_recent_state || (bits & (1U << (channel - 1)))) {
                std::vector<std::uint8_t> response;
                Exchange({18, 5, 0, static_cast<std::uint8_t>(channel - 1), 0, 0}, response);
            }
        }
        if (ConfirmStopped()) return true;
        std::cerr << "停止未确认！输出状态未知，请在现场检查。\n";
        return false;
    }

    bool Run(bool forward) {
        std::uint16_t bits = 0;
        if (!Read(bits)) return false;
        if (!ValidBrushState(bits)) return ProtocolError("输出组合异常，拒绝启动");
        const auto target = forward ? kForward : kReverse;
        if ((bits & kBrush) != target) {
            if ((bits & kBrush) != 0 && !WriteCoils(2, 4, 0)) return false;
            if (!Confirm(0, bits)) return false;
            ReportOutputs(bits);
            const auto ready = Clock::now() + 250ms;
            while (Clock::now() < ready) {
                if (g_exit) return false;
                std::this_thread::sleep_for(5ms);
            }
            if (g_exit || !Confirm(0, bits)) return false;
            if (!WriteCoils(2, 4, static_cast<std::uint16_t>(target >> 2))) return false;
        }
        if (!Confirm(target, bits)) return false;
        ReportOutputs(bits);
        std::cout << (forward ? "正转：3、5 路吸合，4、6 路断开，回读确认。\n"
                              : "反转：4、6 路吸合，3、5 路断开，回读确认。\n");
        return true;
    }

private:
    bool Error(const char* message) {
        std::cerr << message << "：" << std::strerror(errno) << '\n';
        return false;
    }
    bool ProtocolError(const char* message) {
        poisoned_ = true;
        std::cerr << message << "，禁止继续吸合。\n";
        return false;
    }
    static void ReportStopped() {
        ReportOutputs(0);
        std::cout << "停止：十路线圈已回读确认全部断开。\n";
    }

    bool ConfirmStopped() {
        for (int attempt = 0; attempt < 3; ++attempt) {
            std::uint16_t bits = 0;
            if (Read(bits) && bits == 0) {
                ReportStopped();
                return true;
            }
            std::this_thread::sleep_for(20ms);
        }
        return false;
    }

    bool Confirm(std::uint16_t target, std::uint16_t& bits) {
        for (int i = 0; i < 3; ++i) {
            if (!Read(bits)) return false;
            if (!ValidBrushState(bits)) return ProtocolError("输出组合异常");
            if ((bits & kBrush) == target) return true;
            std::this_thread::sleep_for(20ms);
        }
        return ProtocolError("3 至 6 路未达到目标状态");
    }

    bool WriteCoils(std::uint8_t start, std::uint8_t count, std::uint16_t bits) {
        const std::uint8_t bytes = count > 8 ? 2 : 1;
        std::vector<std::uint8_t> request{18, 0x0f, 0, start, 0, count, bytes,
                                          static_cast<std::uint8_t>(bits)};
        if (bytes == 2) request.push_back(static_cast<std::uint8_t>(bits >> 8));
        std::vector<std::uint8_t> response;
        return Exchange(request, response, bits != 0);
    }

    bool Exchange(std::vector<std::uint8_t> request, std::vector<std::uint8_t>& response,
                  bool energizing = false) {
        const auto function = request[1];
        // 通信失配后的会话只许读或断开。
        if (energizing && (poisoned_ || g_exit)) return false;
        std::this_thread::sleep_for(poisoned_ ? 300ms : 5ms);
        if (tcflush(fd_, TCIFLUSH) != 0) return ProtocolError("清理串口失败");
        const auto crc = Crc(request, request.size());
        request.push_back(crc & 255U);
        request.push_back(crc >> 8U);
        auto deadline = Clock::now() + 100ms;
        std::size_t sent = 0;
        while (sent < request.size() && Clock::now() < deadline) {
            if (energizing && g_exit) return false;
            pollfd descriptor{fd_, POLLOUT, 0};
            if (poll(&descriptor, 1, 10) < 0) { if (errno == EINTR) continue; break; }
            if (energizing && g_exit) return false;
            const auto count = write(fd_, request.data() + sent, request.size() - sent);
            if (count > 0) sent += static_cast<std::size_t>(count);
            else if (count < 0 && errno != EINTR && errno != EAGAIN) break;
        }
        if (sent != request.size()) return ProtocolError("发送超时或失败");
        // 每字节 10 位，按请求长度留足 9600 8N1 的发送和换向时间。
        std::this_thread::sleep_for(std::chrono::microseconds(1042 * request.size() + 250));
        deadline = Clock::now() + 100ms;
        std::size_t expected = function == 1 ? 7 : 8;
        while (response.size() < expected && Clock::now() < deadline) {
            pollfd descriptor{fd_, POLLIN, 0};
            const int result = poll(&descriptor, 1, 10);
            if (result < 0) { if (errno == EINTR) continue; break; }
            if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
            if (!(descriptor.revents & POLLIN)) continue;
            std::uint8_t byte = 0;
            if (read(fd_, &byte, 1) == 1) response.push_back(byte);
            if (response.size() >= 2 && (response[1] & 0x80U)) expected = 5;
        }
        if (response.size() != expected || expected < 5) return ProtocolError("串口应答超时或长度错误");
        const auto check = Crc(response, response.size() - 2);
        if (response[response.size() - 2] != (check & 255U) || response.back() != (check >> 8U))
            return ProtocolError("Modbus CRC错误");
        if (response[0] != 18 || response[1] != function)
            return ProtocolError("Modbus站号、功能码或异常应答错误");
        if (function == 5 && response != request) return ProtocolError("写线圈回显不匹配");
        if (function == 0x0f && !std::equal(response.begin(), response.begin() + 6, request.begin()))
            return ProtocolError("批量写线圈的起始地址或数量回显不匹配");
        return true;
    }
    int fd_ = -1;
    termios original_{};
    bool saved_ = false;
    bool poisoned_ = false;
};

void Menu() {
    std::cout << "\n1 正转（通道3、5）\n2 反转（通道4、6）\n3 停止（十路全断）\n0 停止并退出\n请输入数字并回车：" << std::flush;
}
}  // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::string port = "/dev/ttyUSB1";
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h") {
            std::cout << "用法：./relay_brush [--port 串口路径]\n"
                         "默认 /dev/ttyUSB1，9600 8N1，站号18（0x12），通道3、5正转，通道4、6反转。\n"
                         "1正转，2反转，3停止，0退出；均需回车。\n"
                         "启动只读；退出、Ctrl+C、SIGTERM、输入结束时尽力停止。\n"
                         "独占串口，请先退出同串口上的整机服务和其它测试程序。\n"
                         "回读仅证明线圈状态；失联后无法保证继电器断开。\n";
            return 0;
        }
        if (argument == "--port" && i + 1 < argc) port = argv[++i];
        else { std::cerr << "参数错误，请使用 --help。\n"; return 2; }
    }
    struct sigaction handler {};
    handler.sa_handler = OnSignal;
    sigemptyset(&handler.sa_mask);
    sigaction(SIGINT, &handler, nullptr);
    sigaction(SIGTERM, &handler, nullptr);
    sigaction(SIGHUP, &handler, nullptr);
    // 输出管道断开也必须留在主循环完成有界停止。
    signal(SIGPIPE, SIG_IGN);
    Relay relay;
    if (!relay.Open(port)) return 1;
    std::cout << "继电器毛刷测试：" << port << "，9600 8N1，ID=18（0x12）。\n";
    std::uint16_t bits = 0;
    if (!relay.Read(bits)) { relay.Stop(); return 1; }
    if (!ValidBrushState(bits)) {
        std::cerr << "启动发现输出组合异常，执行停止并退出。\n";
        relay.Stop(); return 1;
    }
    ReportOutputs(bits);
    Menu();
    bool healthy = true;
    std::string input;
    auto next_poll = Clock::now() + 200ms;
    while (!g_exit && healthy) {
        pollfd descriptor{STDIN_FILENO, POLLIN, 0};
        const int result = poll(&descriptor, 1, 20);
        if (result < 0 && errno != EINTR) { healthy = false; break; }
        if (g_exit) break;
        if (result > 0 && (descriptor.revents & (POLLIN | POLLHUP))) {
            char byte;
            const auto count = read(STDIN_FILENO, &byte, 1);
            if (count == 0) break;
            if (count < 0) { if (errno == EINTR || errno == EAGAIN) continue; healthy = false; break; }
            if (byte == '\n') {
                if (input == "0") break;
                if (input == "1" || input == "2") healthy = relay.Run(input == "1");
                else if (input == "3") healthy = relay.Stop();
                else std::cout << "输入无效，请输入0、1、2或3。\n";
                input.clear();
                if (healthy && !g_exit) Menu();
            } else if (byte != '\r') {
                if (input.size() < 80) input += byte;
                else { std::cerr << "输入过长，执行停止退出。\n"; healthy = false; }
            }
        }
        if (Clock::now() >= next_poll && healthy && !g_exit) {
            const auto previous = bits;
            healthy = relay.Read(bits);
            if (healthy && !ValidBrushState(bits)) {
                std::cerr << "巡检发现输出组合异常，停止退出。\n";
                healthy = false;
            }
            if (healthy && bits != previous) ReportOutputs(bits);
            next_poll = Clock::now() + 200ms;
        }
    }
    std::cout << "\n正在停止并退出……\n";
    const bool stopped = relay.Stop();
    return healthy && stopped ? 0 : 1;
}
