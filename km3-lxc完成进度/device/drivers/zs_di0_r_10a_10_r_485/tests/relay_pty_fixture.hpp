#pragma once
// Offline fixture: owns only a newly allocated /dev/pts slave. Never opens hardware paths.
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <mutex>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace km3test::port {
using Bytes = std::vector<std::uint8_t>;
// Test oracle, separate from km3's codec. Golden manual bytes test this oracle as well.
inline void Crc(Bytes& bytes) {
    unsigned remainder = 65535;
    for (auto byte : bytes) {
        remainder ^= byte;
        for (unsigned i = 0; i < 8; ++i) {
            const bool bit = remainder % 2 != 0;
            remainder /= 2;
            if (bit)
                remainder ^= 40961;
        }
    }
    bytes.push_back(static_cast<std::uint8_t>(remainder));
    bytes.push_back(static_cast<std::uint8_t>(remainder / 256));
}
inline unsigned Word(const Bytes& bytes, std::size_t i) {
    return bytes[i] * 256U + bytes[i + 1];
}
inline Bytes Registers(std::uint8_t slave, std::uint8_t function,
                       const std::vector<std::uint16_t>& words) {
    Bytes bytes{slave, function, static_cast<std::uint8_t>(words.size() * 2)};
    for (const auto word : words) {
        bytes.push_back(static_cast<std::uint8_t>(word >> 8U));
        bytes.push_back(static_cast<std::uint8_t>(word));
    }
    Crc(bytes);
    return bytes;
}
class PtyServer {
public:
    using Handler = std::function<Bytes(const Bytes&)>;
    PtyServer() {
        master_ = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (master_ < 0 || grantpt(master_) || unlockpt(master_))
            throw std::runtime_error("PTY allocation failed");
        char name[128]{};
        if (ptsname_r(master_, name, sizeof(name)))
            throw std::runtime_error("PTY slave path failed");
        path_ = name;
        slave_guard_ = open(name, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        termios attributes{};
        if (slave_guard_ < 0 || tcgetattr(slave_guard_, &attributes))
            throw std::runtime_error("PTY slave failed");
        cfmakeraw(&attributes);
        if (tcsetattr(slave_guard_, TCSANOW, &attributes))
            throw std::runtime_error("PTY raw failed");
    }
    ~PtyServer() {
        running_ = false;
        if (worker_.joinable())
            worker_.join();
        if (slave_guard_ >= 0)
            close(slave_guard_);
        if (master_ >= 0)
            close(master_);
    }
    PtyServer(const PtyServer&) = delete;
    PtyServer& operator=(const PtyServer&) = delete;
    const std::string& Path() const { return path_; }
    bool Healthy() const { return healthy_; }
    std::vector<Bytes> Requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }
    void Start(Handler handler) {
        worker_ = std::thread([this, handler = std::move(handler)] {
            Bytes pending;
            while (running_) {
                pollfd item{master_, POLLIN, 0};
                if (poll(&item, 1, 5) <= 0)
                    continue;
                std::uint8_t buffer[256];
                const auto n = read(master_, buffer, sizeof(buffer));
                if (n < 0 && (errno == EAGAIN || errno == EINTR))
                    continue;
                if (n <= 0) {
                    healthy_ = false;
                    break;
                }
                pending.insert(pending.end(), buffer, buffer + n);
                for (;;) {
                    if (pending.size() < 8)
                        break;
                    const std::size_t length = (pending[1] == 16 || pending[1] == 15) ? 9U + pending[6] : 8U;
                    if (pending.size() < length)
                        break;
                    Bytes request(pending.begin(),
                                  pending.begin() + static_cast<std::ptrdiff_t>(length));
                    pending.erase(pending.begin(),
                                  pending.begin() + static_cast<std::ptrdiff_t>(length));
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        requests_.push_back(request);
                    }
                    auto response = handler(request);
                    std::size_t written = 0;
                    while (written < response.size() && running_) {
                        const auto count =
                            write(master_, response.data() + written, response.size() - written);
                        if (count < 0 && (errno == EAGAIN || errno == EINTR))
                            continue;
                        if (count <= 0) {
                            healthy_ = false;
                            break;
                        }
                        written += static_cast<std::size_t>(count);
                    }
                }
            }
        });
    }
    speed_t Baud() const {
        termios attributes{};
        if (tcgetattr(slave_guard_, &attributes))
            return 0;
        return cfgetispeed(&attributes);
    }

private:
    int master_ = -1, slave_guard_ = -1;
    std::string path_;
    std::atomic<bool> running_{true}, healthy_{true};
    std::thread worker_;
    mutable std::mutex mutex_;
    std::vector<Bytes> requests_;
};
}  // namespace km3test::port
