/**
 * @file    bench_serial_port.cpp
 * @brief   L7P 台架私有串口实现：只做 termios 8N1，方向交给板载收发器
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   端口：由 --port 指定，代码里不写死设备节点
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)，半双工由板载 485 收发器自动换向
 *
 * @note
 *   - 内核 485 状态机显式关掉并回读核对。ttyS3 没有 DE/RE 引脚，强开该模式会让
 *     发送停在"未发完"，第二帧起必然超时；而只"不设"也不够——上一次打开留下的
 *     状态同样会让首帧超时，所以这里主动清。
 *   - 排空发送只看 TIOCOUTQ，不查 TIOCSERGETLSR：后者同样依赖内核 485 状态机。
 *   - 事务失配后永久 poison 本对象，关闭重开不能消除迟到响应风险。
 *   - 共享 HAL 的 SerialDirectionMode::TransceiverAuto 与本文件是同一套语义。
 *     共享 HAL 的方向控制一旦改动（Open 的 ioctl、WriteAndDrain 的排空判据），
 *     必须同步本文件；两者行为不一致时，台架结论不能代表整机。
 */

#include "bench_serial_port.hpp"

#include <fcntl.h>
#include <linux/serial.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <utility>

#include "km3/clock.hpp"
#include "km3/hal/modbus_codec.hpp"

namespace km3::drivers::l7p::bench {
namespace {

speed_t BaudOf(std::uint32_t value) {
    switch (value) {
        case 1200: return B1200;
        case 2400: return B2400;
        case 4800: return B4800;
        case 9600: return B9600;
        case 19200: return B19200;
        case 38400: return B38400;
        case 57600: return B57600;
        case 115200: return B115200;
        case 230400: return B230400;
        default: return 0;
    }
}

// 带截止期限的事件等待，超时返回 ECommandTimeout，不无限等。
Status WaitEvent(int fd, short events, std::uint64_t deadline) {
    for (;;) {
        const std::uint64_t now = MonotonicUs();
        if (now >= deadline) return Status(ErrorCode::ECommandTimeout);
        const std::uint64_t ms = (deadline - now + 999U) / 1000U;
        pollfd item{fd, events, 0};
        const int rc = poll(&item, 1, static_cast<int>(ms > INT_MAX ? INT_MAX : ms));
        if (rc < 0 && errno == EINTR) continue;
        if (rc == 0) return Status(ErrorCode::ECommandTimeout);
        if (rc < 0 || (item.revents & (POLLERR | POLLNVAL))) return Status(ErrorCode::EDeviceError);
        if (item.revents & events) return Status::Ok();
        if (item.revents & POLLHUP) return Status(ErrorCode::EDeviceOffline);
    }
}

Status DelayUs(std::uint64_t us, std::uint64_t deadline) {
    const std::uint64_t end = MonotonicUs() + us;
    while (MonotonicUs() < end) {
        const std::uint64_t now = MonotonicUs();
        if (now >= deadline) return Status(ErrorCode::ECommandTimeout);
        const std::uint64_t until = end < deadline ? end : deadline;
        const std::uint64_t delay = until > now ? until - now : 0;
        timespec t{static_cast<time_t>(delay / 1000000),
                   static_cast<long>((delay % 1000000) * 1000)};
        if (nanosleep(&t, nullptr) < 0 && errno != EINTR) return Status(ErrorCode::EDeviceError);
    }
    return MonotonicUs() <= deadline ? Status::Ok() : Status(ErrorCode::ECommandTimeout);
}

// 把内核 485 状态机显式关掉并回读核对；端口没有 485 能力（ioctl 不存在）视为已满足。
bool DisableKernelRs485(int fd) {
    serial_rs485 current{};
    if (ioctl(fd, TIOCGRS485, &current) < 0) return errno == ENOTTY || errno == EINVAL;
    if (current.flags & SER_RS485_ENABLED) {
        serial_rs485 off{};
        off.flags = 0;
        if (ioctl(fd, TIOCSRS485, &off) < 0) return false;
    }
    serial_rs485 after{};
    if (ioctl(fd, TIOCGRS485, &after) < 0) return false;
    return (after.flags & SER_RS485_ENABLED) == 0;
}

}  // namespace

BenchSerialPort::BenchSerialPort(std::string logical_name, std::string path, SerialConfig config)
    : logical_(std::move(logical_name)), path_(std::move(path)), config_(config) {}

BenchSerialPort::~BenchSerialPort() {
    Close();
}

Status BenchSerialPort::Open() noexcept {
    if (poisoned_) return Status(ErrorCode::ECommandRejected);
    if (fd_ >= 0) return Status(ErrorCode::EDeviceBusy);
    const speed_t baud = BaudOf(config_.baudrate);
    if (baud == 0 || config_.read_timeout_ms <= 0 || config_.read_timeout_ms > 60000 ||
        config_.direction_delay_us < 0 || config_.direction_delay_us > 1000000 ||
        config_.data_bits < 5 || config_.data_bits > 8 ||
        (config_.stop_bits != 1 && config_.stop_bits != 2) ||
        (config_.parity != 'N' && config_.parity != 'E' && config_.parity != 'O')) {
        return Status(ErrorCode::EInvalidConfig);
    }
    char resolved[PATH_MAX]{};
    if (realpath(path_.c_str(), resolved) == nullptr) return Status(ErrorCode::ENotFound);
    fd_ = open(resolved, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd_ < 0) return Status(ErrorCode::EDeviceError);
    auto fail = [this]() {
        Close();
        return Status(ErrorCode::EDeviceError);
    };
    termios attributes{};
    if (tcgetattr(fd_, &attributes) < 0) return fail();
    cfmakeraw(&attributes);
    attributes.c_cflag |= CLOCAL | CREAD;
    attributes.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
    switch (config_.data_bits) {
        case 5: attributes.c_cflag |= CS5; break;
        case 6: attributes.c_cflag |= CS6; break;
        case 7: attributes.c_cflag |= CS7; break;
        default: attributes.c_cflag |= CS8; break;
    }
    if (config_.parity != 'N') attributes.c_cflag |= PARENB;
    if (config_.parity == 'O') attributes.c_cflag |= PARODD;
    if (config_.stop_bits == 2) attributes.c_cflag |= CSTOPB;
    attributes.c_cc[VMIN] = 0;
    attributes.c_cc[VTIME] = 0;
    if (cfsetispeed(&attributes, baud) < 0 || cfsetospeed(&attributes, baud) < 0 ||
        tcsetattr(fd_, TCSANOW, &attributes) < 0) {
        return fail();
    }
    // 方向由收发器自己换：内核 485 状态机必须是关的，残留状态在这里清掉并核对。
    if (!DisableKernelRs485(fd_)) return fail();
    if (tcflush(fd_, TCIOFLUSH) < 0 || ioctl(fd_, TIOCEXCL) < 0) return fail();
    return Status::Ok();
}

Status BenchSerialPort::Close() noexcept {
    if (fd_ >= 0) {
        ioctl(fd_, TIOCNXCL);
        close(fd_);
        fd_ = -1;
    }
    return Status::Ok();
}

DeviceStatus BenchSerialPort::StatusOf() const {
    DeviceStatus s;
    s.state = poisoned_ ? DeviceStatusEnum::Error
                        : (fd_ >= 0 ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed);
    s.last_ok_us = stats_.last_ok_us;
    s.error_count = stats_.timeouts + stats_.crc_errors + stats_.framing_errors;
    if (poisoned_) s.detail = "事务失配或超时；禁止重试，需外部确认对端清空后新建对象";
    return s;
}

Status BenchSerialPort::Poison(ErrorCode code) {
    poisoned_ = true;
    if (code == ErrorCode::ECommandTimeout) {
        ++stats_.timeouts;
    } else if (code == ErrorCode::EVerifyFailed) {
        ++stats_.crc_errors;
    } else {
        ++stats_.framing_errors;
    }
    return Status(code);
}

Status BenchSerialPort::WriteAndDrain(const std::vector<std::uint8_t>& bytes,
                                      std::uint64_t deadline) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        auto wait = WaitEvent(fd_, POLLOUT, deadline);
        if (!wait.ok()) return wait;
        const auto n = write(fd_, bytes.data() + sent, bytes.size() - sent);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return Status(ErrorCode::EDeviceError);
        sent += static_cast<std::size_t>(n);
    }
    // 有截止期限的 TX drain：只等内核队列排空，再补一段换向稳定时间。
    for (;;) {
        int queued = 0;
        if (ioctl(fd_, TIOCOUTQ, &queued) < 0) return Status(ErrorCode::EDeviceError);
        if (queued == 0) break;
        auto status = DelayUs(100, deadline);
        if (!status.ok()) return status;
    }
    return DelayUs(static_cast<std::uint64_t>(config_.direction_delay_us), deadline);
}

Result<std::vector<std::uint8_t>> BenchSerialPort::Exchange(
    const std::vector<std::uint8_t>& bytes, std::size_t length, bool modbus) {
    if (poisoned_) return Result<std::vector<std::uint8_t>>::Err(ErrorCode::ECommandRejected);
    if (fd_ < 0) return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EDeviceOffline);
    if (bytes.empty() || bytes.size() > 256 || length > 256) {
        return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
    }
    const std::uint64_t deadline =
        MonotonicUs() + static_cast<std::uint64_t>(config_.read_timeout_ms) * 1000U;
    // 未发前已有输入意味着归属不明；不 flush 后假装下一应答可信。
    pollfd prior{fd_, POLLIN, 0};
    if (poll(&prior, 1, 0) > 0 && (prior.revents & POLLIN)) {
        return Result<std::vector<std::uint8_t>>::Err(Poison(ErrorCode::EVerifyFailed).code());
    }
    ++stats_.tx_transactions;
    auto status = WriteAndDrain(bytes, deadline);
    if (!status.ok()) {
        return Result<std::vector<std::uint8_t>>::Err(Poison(status.code()).code());
    }
    std::vector<std::uint8_t> result;
    result.reserve(length);
    while (result.size() < length) {
        status = WaitEvent(fd_, POLLIN, deadline);
        if (!status.ok()) {
            return Result<std::vector<std::uint8_t>>::Err(Poison(status.code()).code());
        }
        std::uint8_t buffer[256];
        const auto n = read(fd_, buffer, length - result.size());
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) {
            return Result<std::vector<std::uint8_t>>::Err(Poison(ErrorCode::EDeviceOffline).code());
        }
        result.insert(result.end(), buffer, buffer + n);
        // 异常应答只有 5 字节，按正常长度死等会必然超时。
        if (modbus && result.size() >= 2 && (result[1] & 0x80U)) length = 5;
    }
    if (result.size() != length) {
        return Result<std::vector<std::uint8_t>>::Err(Poison(ErrorCode::EVerifyFailed).code());
    }
    if (length != 0) {
        ++stats_.rx_transactions;
        if (!modbus) stats_.last_ok_us = MonotonicUs();
    }
    return Result<std::vector<std::uint8_t>>::Ok(std::move(result));
}

Result<std::vector<std::uint8_t>> BenchSerialPort::Transact(
    const std::vector<std::uint8_t>& request, std::size_t length) {
    if (length == 0) return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
    return Exchange(request, length, false);
}

Status BenchSerialPort::WriteOnly(const std::vector<std::uint8_t>& bytes) {
    auto result = Exchange(bytes, 0, false);
    return result.ok() ? Status::Ok() : Status(result.code());
}

Result<ModbusResponse> BenchSerialPort::ModbusRead(std::uint8_t addr, ModbusFunction function,
                                                   std::uint16_t reg, std::uint16_t count) {
    auto request = modbus::EncodeRead(addr, function, reg, count);
    if (!request.ok()) return Result<ModbusResponse>::Err(request.code());
    const std::uint64_t start = MonotonicUs();
    auto response = Exchange(request.value(), 5 + 2 * count, true);
    if (!response.ok()) return Result<ModbusResponse>::Err(response.code());
    auto decoded = modbus::DecodeRead(response.value(), addr, function, count);
    if (!decoded.ok()) {
        if (decoded.code() != ErrorCode::ECommandRejected) Poison(decoded.code());
        return decoded;
    }
    stats_.last_ok_us = MonotonicUs();
    decoded.value().round_trip_us = stats_.last_ok_us - start;
    return decoded;
}

Status BenchSerialPort::ModbusWrite(std::uint8_t addr, ModbusFunction function,
                                    std::uint16_t reg,
                                    const std::vector<std::uint16_t>& values) {
    auto request = modbus::EncodeWrite(addr, function, reg, values);
    if (!request.ok()) return Status(request.code());
    auto response = Exchange(request.value(), 8, true);
    if (!response.ok()) return Status(response.code());
    auto status = modbus::VerifyWrite(response.value(), request.value());
    if (!status.ok() && status.code() != ErrorCode::ECommandRejected) Poison(status.code());
    if (status.ok()) stats_.last_ok_us = MonotonicUs();
    return status;
}

}  // namespace km3::drivers::l7p::bench
