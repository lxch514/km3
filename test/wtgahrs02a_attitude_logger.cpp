/**
 * @file wtgahrs02a_attitude_logger.cpp
 * @brief 独立读取 WTGAHRS02A 姿态并每秒写入文本文件
 * @hardware WTGAHRS02A；站号 0x65(101)；/dev/ttyS3；9600 8N1；Modbus RTU FC03 003D..003F
 * @note 编译：g++ -std=c++17 -O2 -Wall -Wextra -pthread wtgahrs02a_attitude_logger.cpp -o wtgahrs02a_attitude_logger
 *       运行：./wtgahrs02a_attitude_logger [输出txt文件名] [--samples 次数]
 *       默认追加写入 /root/test/docs/wtgahrs02a_attitude.txt，每 1 秒一行；先停掉占用 ttyS3 的进程。
 *       多次运行共用同一个文件，只在文件为空时写一次表头；单次事务出错只记录并跳过，下一秒重新发起只读请求。
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <linux/limits.h>
#include <linux/serial.h>
#include <poll.h>
#include <sstream>
#include <string>
#include <system_error>
#include <sys/ioctl.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

// 协议常量与生产驱动保持一致。
constexpr const char* kPort = "/dev/ttyS3";
constexpr const char* kOutputDir = "/root/test/docs";
constexpr std::uint8_t kSlave = 0x65;
constexpr std::uint32_t kBaud = 9600;
constexpr int kReadTimeoutMs = 500;
constexpr int kDirectionDelayUs = 200;
constexpr std::uint16_t kAttitudeRegister = 0x003D;
constexpr std::uint16_t kRegisterCount = 3;
constexpr int kIntervalMs = 1000;
constexpr double kPi = 3.14159265358979323846;

volatile std::sig_atomic_t g_running = 1;
std::string g_port = kPort;
termios g_original{};
bool g_saved = false;

void ClosePort(int fd) {
    if (g_saved) tcsetattr(fd, TCSANOW, &g_original);
    ioctl(fd, TIOCNXCL);
    close(fd);
    g_saved = false;
}

// 收到终止信号后退出主循环。
void OnSignal(int) {
    g_running = 0;
}

// 返回本机单调时钟微秒。
std::uint64_t NowUs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

// 睡到指定的单调时刻。
void SleepUntil(std::uint64_t deadline_us) {
    while (g_running != 0) {
        const auto now = NowUs();
        if (now >= deadline_us) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(deadline_us - now));
    }
}

// 计算 Modbus RTU 的 CRC16。
std::uint16_t Crc16(const std::uint8_t* data, std::size_t size) {
    std::uint16_t crc = 0xffff;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned j = 0; j < 8; ++j) {
            crc = (crc & 1U) ? static_cast<std::uint16_t>((crc >> 1U) ^ 0xa001U)
                             : static_cast<std::uint16_t>(crc >> 1U);
        }
    }
    return crc;
}

// 给请求帧追加低位在前的 CRC。
void AppendCrc(std::vector<std::uint8_t>& frame) {
    const auto crc = Crc16(frame.data(), frame.size());
    frame.push_back(static_cast<std::uint8_t>(crc & 255U));
    frame.push_back(static_cast<std::uint8_t>(crc >> 8U));
}

// 校验含 CRC 的完整帧。
bool VerifyCrc(const std::vector<std::uint8_t>& frame) {
    if (frame.size() < 2) {
        return false;
    }
    const auto crc = Crc16(frame.data(), frame.size() - 2);
    return frame[frame.size() - 2] == static_cast<std::uint8_t>(crc & 255U) &&
           frame.back() == static_cast<std::uint8_t>(crc >> 8U);
}

// 把无符号字按二进制补码解释为有符号字。
std::int16_t ToSigned(std::uint16_t word) {
    const auto value = static_cast<std::int32_t>(word);
    return static_cast<std::int16_t>(value <= 32767 ? value : value - 65536);
}

// 返回带本地时间戳的当前时间文本。
std::string NowText() {
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &local);
    return std::string(buffer);
}

// 返回固定的输出文件路径。
std::string DefaultOutputPath() {
    return std::string(kOutputDir) + "/wtgahrs02a_attitude.txt";
}

// 把命令行给出的文件名固定到 /root/test 下。
std::string ResolveOutputPath(const std::string& given) {
    if (given.empty()) {
        return DefaultOutputPath();
    }
    if (given.front() == '/') {
        return given;
    }
    return std::string(kOutputDir) + "/" + given;
}

// 查找已经打开该串口的其他进程。
std::vector<pid_t> OtherHolders(const std::string& resolved) {
    std::vector<pid_t> holders;
    const auto self = getpid();
    DIR* root = opendir("/proc");
    if (root == nullptr) {
        return holders;
    }
    dirent* entry = nullptr;
    while ((entry = readdir(root)) != nullptr) {
        if (entry->d_type != DT_DIR || entry->d_name[0] < '0' || entry->d_name[0] > '9') {
            continue;
        }
        const pid_t pid = static_cast<pid_t>(std::atoi(entry->d_name));
        if (pid == self) {
            continue;
        }
        const std::string fd_dir = std::string("/proc/") + entry->d_name + "/fd";
        DIR* fds = opendir(fd_dir.c_str());
        if (fds == nullptr) {
            continue;
        }
        dirent* fd_entry = nullptr;
        while ((fd_entry = readdir(fds)) != nullptr) {
            const std::string link = fd_dir + "/" + fd_entry->d_name;
            char target[PATH_MAX]{};
            const auto n = readlink(link.c_str(), target, sizeof(target) - 1);
            if (n <= 0) {
                continue;
            }
            target[n] = '\0';
            std::string path(target);
            const auto suffix = path.find(" (deleted)");
            if (suffix != std::string::npos) {
                path.resize(suffix);
            }
            if (path == resolved) {
                holders.push_back(pid);
                break;
            }
        }
        closedir(fds);
    }
    closedir(root);
    std::sort(holders.begin(), holders.end());
    holders.erase(std::unique(holders.begin(), holders.end()), holders.end());
    return holders;
}

// EPC3588串口方向由内核控制；只在设备树明确声明时恢复，不能沿用旧板自动换向假设。
bool RestoreBoardRs485(int fd, const std::string& port) {
    const auto node = std::filesystem::path("/sys/class/tty") /
                      std::filesystem::path(port).filename() / "device/of_node";
    if (!std::filesystem::exists(node / "linux,rs485-enabled-at-boot-time")) return true;
    serial_rs485 current{};
    if (ioctl(fd, TIOCGRS485, &current) < 0) {
        return false;
    }
    if (current.flags & SER_RS485_ENABLED) return true;
    serial_rs485 desired{};
    desired.flags = SER_RS485_ENABLED |
        (std::filesystem::exists(node / "rs485-rts-active-low") ?
         SER_RS485_RTS_AFTER_SEND : SER_RS485_RTS_ON_SEND);
    if (std::filesystem::exists(node / "rs485-rx-during-tx"))
        desired.flags |= SER_RS485_RX_DURING_TX;
    if (std::filesystem::exists(node / "rs485-rts-delay")) {
        std::ifstream file(node / "rs485-rts-delay", std::ios::binary);
        std::array<unsigned char,8> bytes{};
        if (!file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) ||
            file.peek() != std::char_traits<char>::eof()) return false;
        auto word = [&](unsigned at) { return (std::uint32_t(bytes[at]) << 24) |
            (std::uint32_t(bytes[at+1]) << 16) | (std::uint32_t(bytes[at+2]) << 8) | bytes[at+3]; };
        desired.delay_rts_before_send = word(0);
        desired.delay_rts_after_send = word(4);
    }
    if (ioctl(fd, TIOCSRS485, &desired) < 0) return false;
    serial_rs485 after{};
    if (ioctl(fd, TIOCGRS485, &after) < 0 || after.flags != desired.flags ||
        after.delay_rts_before_send != desired.delay_rts_before_send ||
        after.delay_rts_after_send != desired.delay_rts_after_send) {
        ioctl(fd, TIOCSRS485, &current);
        return false;
    }
    std::cout << port << " 已按设备树恢复内核 RS-485 方向控制。\n";
    return true;
}

// 打开并独占配置 ttyS3。
int OpenPort() {
    char resolved[PATH_MAX]{};
    if (realpath(g_port.c_str(), resolved) == nullptr) {
        std::cerr << "找不到串口 " << g_port << "\n";
        return -1;
    }
    const auto holders = OtherHolders(resolved);
    if (!holders.empty()) {
        std::cerr << "串口已被其他进程占用，PID：";
        for (const auto pid : holders) {
            std::cerr << pid << ' ';
        }
        std::cerr << "\n请先停掉占用 ttyS3 的进程再运行。\n";
        return -1;
    }
    const int fd = open(resolved, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        std::cerr << "打开串口失败：" << std::strerror(errno) << "\n";
        return -1;
    }
    auto fail = [&]() -> int {
        ClosePort(fd);
        return -1;
    };
    if (ioctl(fd, TIOCEXCL) < 0 || !OtherHolders(resolved).empty()) {
        std::cerr << "独占串口失败或检测到并发主站\n";
        return fail();
    }
    termios attributes{};
    if (tcgetattr(fd, &attributes) < 0) {
        std::cerr << "读取串口参数失败：" << std::strerror(errno) << "\n";
        return fail();
    }
    g_original = attributes;
    g_saved = true;
    cfmakeraw(&attributes);
    attributes.c_iflag = 0;
    attributes.c_oflag = 0;
    attributes.c_lflag = 0;
    attributes.c_cflag |= CLOCAL | CREAD;
    attributes.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
    attributes.c_cflag |= CS8;
    attributes.c_cc[VMIN] = 0;
    attributes.c_cc[VTIME] = 0;
    if (cfsetispeed(&attributes, B9600) < 0 || cfsetospeed(&attributes, B9600) < 0 ||
        tcsetattr(fd, TCSANOW, &attributes) < 0) {
        std::cerr << "设置 9600 8N1 失败：" << std::strerror(errno) << "\n";
        return fail();
    }
    if (!RestoreBoardRs485(fd, resolved)) {
        std::cerr << "按设备树恢复内核 RS485 状态机失败\n";
        return fail();
    }
    if (tcflush(fd, TCIOFLUSH) < 0) {
        std::cerr << "清空串口缓冲失败：" << std::strerror(errno) << "\n";
        return fail();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    return fd;
}

// 等待串口可读或可写。
int WaitFd(int fd, short events, std::uint64_t deadline_us) {
    for (;;) {
        const auto now = NowUs();
        if (now >= deadline_us) {
            return 0;
        }
        const auto wait_ms = (deadline_us - now + 999U) / 1000U;
        pollfd item{fd, events, 0};
        const int rc = poll(&item, 1, static_cast<int>(std::min<std::uint64_t>(wait_ms, 2000U)));
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        if (rc == 0) {
            return 0;
        }
        if (rc < 0 || (item.revents & (POLLERR | POLLNVAL))) {
            return -1;
        }
        if (item.revents & events) {
            return 1;
        }
        if (item.revents & POLLHUP) {
            return -1;
        }
    }
}

// 等待发送队列排空并留出方向切换时间。
bool DrainAndDelay(int fd, std::uint64_t deadline_us) {
    for (;;) {
        int queued = 0;
        if (ioctl(fd, TIOCOUTQ, &queued) < 0) {
            if (errno == ENOTTY) {
                queued = 0;
            } else {
                return false;
            }
        }
        if (queued == 0) {
            break;
        }
        if (NowUs() >= deadline_us) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    const auto until = NowUs() + static_cast<std::uint64_t>(kDirectionDelayUs);
    while (NowUs() < until) {
        if (NowUs() >= deadline_us) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
    return true;
}

// 一次姿态采样的结果。
struct Sample {
    std::array<std::int16_t, 3> raw{};
    std::array<double, 3> rad{};
    std::array<double, 3> deg{};
    std::uint64_t round_trip_us = 0;
};

// 发起一次 FC03 只读事务。ttyS3 同一时刻只等待一个设备的回复。
bool ReadRegisters(int fd, std::uint8_t slave, std::uint16_t start,
                   std::uint8_t count, std::vector<std::uint16_t>& words,
                   std::string& error, std::uint64_t* round_trip_us = nullptr) {
    std::vector<std::uint8_t> request{slave, 0x03, static_cast<std::uint8_t>(start>>8),
                                      static_cast<std::uint8_t>(start), 0, count};
    AppendCrc(request);
    const auto bytes = static_cast<std::size_t>(count) * 2U;
    const auto response_size = bytes + 5U;

    std::this_thread::sleep_for(std::chrono::milliseconds(70));
    if (g_running == 0) { error = "采样已中断"; return false; }
    if (tcflush(fd, TCIFLUSH) < 0) { error = "清理背景接收失败"; return false; }
    const auto started = NowUs();
    const auto deadline = started + static_cast<std::uint64_t>(kReadTimeoutMs) * 1000U;

    std::size_t sent = 0;
    while (sent < request.size()) {
        const int ready = WaitFd(fd, POLLOUT, deadline);
        if (ready == 0) {
            error = "发送超时";
            return false;
        }
        if (ready < 0) {
            error = "串口写事件异常";
            return false;
        }
        const auto n = write(fd, request.data() + sent, request.size() - sent);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
        }
        if (n <= 0) {
            error = "写串口失败";
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    if (!DrainAndDelay(fd, deadline)) {
        error = "发送排空超时";
        return false;
    }

    std::vector<std::uint8_t> frame, received;
    while (frame.empty() && g_running != 0) {
        const int ready = WaitFd(fd, POLLIN, deadline);
        if (ready == 0) {
            error = "等待应答超时";
            return false;
        }
        if (ready < 0) {
            error = "串口读事件异常";
            return false;
        }
        std::uint8_t buffer[64]{};
        const auto n = read(fd, buffer, sizeof(buffer));
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
        }
        if (n <= 0) {
            error = "读串口失败";
            return false;
        }
        received.insert(received.end(), buffer, buffer + n);
        // 共享总线可有残帧/错站/坏CRC：扫描匹配帧，保留跨读取分片的尾部。
        for (std::size_t at = 0; at + 5 <= received.size(); ++at) {
            if (received[at] != slave) continue;
            std::size_t length = 0;
            if (received[at+1] == 3 && received[at+2] == bytes) length = response_size;
            else if (received[at+1] == 0x83 && received[at+2] >= 1 && received[at+2] <= 11) length = 5;
            if (!length || at + length > received.size()) continue;
            std::vector<std::uint8_t> candidate(received.begin()+at, received.begin()+at+length);
            if (VerifyCrc(candidate)) { frame = std::move(candidate); break; }
        }
        if (received.size() > 64) received.erase(received.begin(), received.end()-32);
    }
    const std::size_t expected = frame.size() >= 2 && frame[1] == 0x83 ? 5 : response_size;
    if (frame.size() != expected) {
        error = "应答长度不符";
        return false;
    }
    if (!VerifyCrc(frame)) {
        error = "CRC 校验失败";
        return false;
    }
    if (frame[0] != slave) {
        error = "站号不符";
        return false;
    }
    if ((frame[1] & 0x80U) != 0) {
        std::ostringstream text;
        text << "Modbus 异常 0x" << std::hex << static_cast<int>(frame[2]);
        error = text.str();
        return false;
    }
    if (frame[1] != 0x03 || frame[2] != bytes) {
        error = "功能码或字节数不符";
        return false;
    }

    words.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        words[i] = static_cast<std::uint16_t>((frame[3U + 2U * i] << 8U) |
                                              frame[4U + 2U * i]);
    }
    if (round_trip_us) *round_trip_us = NowUs() - started;
    return true;
}

// 姿态日志继续记录同一组寄存器和独立的往返时长。
bool ReadAttempt(int fd, Sample& sample, std::string& error) {
    std::vector<std::uint16_t> words;
    if (!ReadRegisters(fd, kSlave, kAttitudeRegister, kRegisterCount, words,
                       error, &sample.round_trip_us)) return false;
    for (std::size_t i = 0; i < kRegisterCount; ++i) {
        sample.raw[i] = ToSigned(words[i]);
        sample.rad[i] = static_cast<double>(sample.raw[i]) * kPi / 32768.0;
        sample.deg[i] = sample.rad[i] * 180.0 / kPi;
    }
    return true;
}

bool ReadAttitude(int fd, Sample& sample, std::string& error) {
    for (int attempt = 0; attempt < 2 && g_running != 0; ++attempt) {
        if (ReadAttempt(fd, sample, error)) return true;
    }
    return false;
}

// Numeric samples for WebUI. The original attitude log keeps its existing format.
void PublishSensor(const char* sensor, bool ok, const std::string& value) {
    std::cout << "KM3_SENSOR " << sensor << ' ' << NowUs()
              << (ok ? " OK " : " ERR ") << value << std::endl;
}

void ReadRange(int fd, std::uint8_t slave, const char* sensor) {
    if (!g_running) return;
    std::vector<std::uint16_t> words;
    std::string error;
    const bool ok = ReadRegisters(fd, slave, 2, 1, words, error);
    PublishSensor(sensor, ok, ok ? std::to_string(words[0]) : error);
}

void ReadPressure(int fd, std::uint8_t& preferred) {
    const auto other = static_cast<std::uint8_t>(preferred == 0x01 ? 0x38 : 0x01);
    std::string error;
    for (const auto slave : {preferred, other}) {
        if (!g_running) return;
        std::vector<std::uint16_t> words;
        if (!ReadRegisters(fd, slave, 0, 5, words, error)) continue;
        if (words[0] != slave || words[1] != 3 || words[3] > 4) {
            error = "压力传感器参数回读不符";
            continue;
        }
        preferred = slave;
        if (words[2] != 0) {
            PublishSensor("pressure", false, "压力单位码 " + std::to_string(words[2]));
            return;
        }
        unsigned divisor = 1;
        for (unsigned i = 0; i < words[3]; ++i) divisor *= 10;
        std::ostringstream value;
        value << std::fixed << std::setprecision(words[3]) << double(ToSigned(words[4])) / divisor;
        PublishSensor("pressure", true, value.str());
        return;
    }
    PublishSensor("pressure", false, error);
}

// 打印用法。
void Usage(const char* program) {
    std::cout << "用法：" << program << " [输出txt文件名] [--samples 次数] [--port 路径] [--log-file 路径] [--web-sensors]\n"
              << "默认：/root/test/docs/wtgahrs02a_attitude.txt，站号 0x65，ttyS3，9600 8N1，每秒一行\n"
              << "多次运行追加到同一个文件，只在文件为空时写表头\n"
              << "相对文件名固定写入 /root/test/docs，绝对路径按给定路径写入\n"
              << "按设备树保留/恢复内核RS485方向控制，只发送FC03读取；--samples限制采样尝试次数\n"
              << "自检：" << program << " --selftest\n";
}

// 用伪终端和既有实测帧离线校验请求、CRC 与角度解析。
int SelfTest() {
    const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) {
        std::cerr << "自检失败：无法创建伪终端\n";
        return 1;
    }
    char name[128]{};
    if (ptsname_r(master, name, sizeof(name)) != 0) {
        std::cerr << "自检失败：无法获取伪终端名\n";
        close(master);
        return 1;
    }
    const int slave = open(name, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (slave < 0) {
        std::cerr << "自检失败：无法打开伪终端从端\n";
        close(master);
        return 1;
    }
    termios attributes{};
    if (tcgetattr(slave, &attributes) == 0) {
        cfmakeraw(&attributes);
        attributes.c_cc[VMIN] = 0;
        attributes.c_cc[VTIME] = 0;
        cfsetispeed(&attributes, B9600);
        cfsetospeed(&attributes, B9600);
        tcsetattr(slave, TCSANOW, &attributes);
    }

    auto peer = std::async(std::launch::async, [master]() -> bool {
        const std::vector<std::uint8_t> expected{0x65, 0x03, 0x00, 0x3D,
                                                 0x00, 0x03, 0x9C, 0x23};
        std::vector<std::uint8_t> request;
        const auto deadline = NowUs() + 500000U;
        while (request.size() < expected.size() && NowUs() < deadline) {
            pollfd item{master, POLLIN, 0};
            if (poll(&item, 1, 5) <= 0) {
                continue;
            }
            std::uint8_t buffer[16]{};
            const auto n = read(master, buffer, expected.size() - request.size());
            if (n > 0) {
                request.insert(request.end(), buffer, buffer + n);
            }
        }
        if (request != expected) {
            return false;
        }
        const std::vector<std::uint8_t> reply{0x65, 0x03, 0x06, 0x00, 0x4A, 0xFF, 0x0E,
                                              0x00, 0x1B, 0x33, 0xA5};
        const std::array<std::uint8_t,5> background{0xD0,0x03,0x02,0x65,0xFF};
        auto bad = reply; bad.back() ^= 1;
        if (write(master, background.data(), background.size()) != static_cast<ssize_t>(background.size()) ||
            write(master, bad.data(), bad.size()) != static_cast<ssize_t>(bad.size()) ||
            write(master, reply.data(), 5) != 5) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return write(master, reply.data()+5, reply.size()-5) == static_cast<ssize_t>(reply.size()-5);
    });

    Sample sample{};
    std::string error;
    const bool ok = ReadAttitude(slave, sample, error);
    const bool peer_ok = peer.get();
    close(slave);
    close(master);

    if (!ok || !peer_ok) {
        std::cerr << "自检失败：" << (ok ? "模拟从站未收到正确请求" : error) << "\n";
        return 1;
    }
    const std::array<std::int16_t, 3> expected_raw{74, -242, 27};
    if (sample.raw != expected_raw) {
        std::cerr << "自检失败：角度解析结果不符\n";
        return 1;
    }
    std::cout << "自检通过：请求帧、背景残帧过滤、坏CRC丢弃、分片接收与有符号角度正确，Raw=74,-242,27，往返 "
              << sample.round_trip_us << "us\n";
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);

    std::string output = DefaultOutputPath();
    std::uint64_t max_samples = 0;
    bool web_sensors = false;
    std::uint8_t pressure_station = 0x01;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string key = argv[i];
            if (key == "--selftest") return SelfTest();
            if (key == "--web-sensors") { web_sensors = true; continue; }
            if (key == "--help" || key == "-h") { Usage(argv[0]); return 0; }
            if (key == "--port" || key == "--log-file" || key == "--samples") {
                if (++i >= argc) throw std::runtime_error("选项缺少参数");
                const std::string value = argv[i];
                if (key == "--port") g_port = value;
                else if (key == "--log-file") output = ResolveOutputPath(value);
                else {
                    if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
                        throw std::runtime_error("采样次数须为正整数");
                    max_samples = std::stoull(value);
                    if (!max_samples) throw std::runtime_error("采样次数须大于0");
                }
            } else if (!key.empty() && key[0] != '-') output = ResolveOutputPath(key);
            else throw std::runtime_error("未知选项");
        }
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; return 1;
    }

    const int fd = OpenPort();
    if (fd < 0) {
        return 1;
    }
    std::error_code dir_error;
    std::filesystem::create_directories(kOutputDir, dir_error);
    if (dir_error) {
        std::cerr << "无法创建输出目录：" << kOutputDir << "：" << dir_error.message() << "\n";
        ClosePort(fd);
        return 1;
    }
    std::error_code file_error;
    bool need_header = true;
    if (std::filesystem::exists(output, file_error) && !file_error) {
        need_header = std::filesystem::file_size(output, file_error) == 0 || file_error != std::error_code{};
    }
    std::ofstream file(output, std::ios::out | std::ios::app);
    if (!file.is_open()) {
        std::cerr << "无法打开输出文件：" << output << "\n";
        ClosePort(fd);
        return 1;
    }

    if (need_header) {
        file << "# 端口=" << g_port << " 站号=0x65 串口=9600 8N1 寄存器=003D..003F 周期=1000ms\n"
             << "# 时间 序号 原始Roll 原始Pitch 原始Yaw Roll度 Pitch度 Yaw度 Roll弧度 Pitch弧度 Yaw弧度 往返us 状态\n";
        file.flush();
    }
    std::cout << "输出文件：" << output << "\n";

    std::uint64_t seq = 0;
    std::uint64_t attempts = 0;
    bool all_ok = true;
    auto next_deadline = NowUs();
    while (g_running != 0) {
        Sample sample{};
        std::string error;
        const bool ok = ReadAttitude(fd, sample, error);
        all_ok = all_ok && ok;
        ++attempts;
        std::ostringstream line;
        line << NowText() << ' ';
        if (ok) {
            ++seq;
            line << seq << ' ' << sample.raw[0] << ' ' << sample.raw[1] << ' ' << sample.raw[2]
                 << ' ' << std::fixed << std::setprecision(4) << sample.deg[0] << ' '
                 << sample.deg[1] << ' ' << sample.deg[2] << ' ' << std::setprecision(6)
                 << sample.rad[0] << ' ' << sample.rad[1] << ' ' << sample.rad[2]
                 << std::defaultfloat << ' ' << sample.round_trip_us << " OK";
        } else {
            line << seq << " - - - - - - - - - - ERR " << error;
        }
        file << line.str() << std::endl;
        std::cout << line.str() << std::endl;
        if (!file) { std::cerr << "日志写入失败\n"; all_ok = false; break; }
        if (web_sensors) {
            ReadRange(fd, 0xD0, "range1");
            ReadRange(fd, 0xD2, "range2");
            ReadPressure(fd, pressure_station);
        }
        if (max_samples && attempts >= max_samples) break;

        next_deadline += static_cast<std::uint64_t>(kIntervalMs) * 1000U;
        const auto now = NowUs();
        if (next_deadline < now) {
            next_deadline = now + static_cast<std::uint64_t>(kIntervalMs) * 1000U;
        }
        SleepUntil(next_deadline);
    }

    ClosePort(fd);
    return all_ok ? 0 : 1;
}
