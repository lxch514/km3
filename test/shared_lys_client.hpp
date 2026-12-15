#pragma once

#include "lyscan.h"

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace shared_lys {

inline constexpr char kSocketPath[] = "/run/km3-lys-test/can.sock";
enum class Role : unsigned { Idle, P65, Pmp, Im57 };
enum class Op : unsigned { Probe, Open, Send, Receive };
enum class Status : int { Ok, Empty, Busy, Invalid, IoError };

struct Packet {
    std::uint64_t sequence{};
    std::int64_t expires_ms{};
    Op op{};
    Role role{};
    Status status{};
    LCAN_CAN_OBJ classic{};
    LCAN_CANFD_OBJ fd{};
};

inline sockaddr_un Address(const std::string& path) {
    sockaddr_un addr{};
    if (path.empty() || path.size() >= sizeof(addr.sun_path))
        throw std::runtime_error("共享六叶树套接字路径无效");
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return addr;
}

inline std::int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline bool Expired(const Packet& packet) { return NowMs() >= packet.expires_ms; }

class Client {
public:
    Client() = default;
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    ~Client() { if (fd_ >= 0) ::close(fd_); }

    static bool Requested() {
        struct stat info{};
        return std::getenv("KM3_LYS_CAN_SOCKET") || ::lstat(kSocketPath, &info) == 0;
    }

    bool OpenIfRequested(Role role, bool default_options) {
        if (!Requested()) return false;
        if (!default_options) throw std::runtime_error("共享六叶树模式要求默认 SDK、设备索引、通道和节点");
        const char* path = std::getenv("KM3_LYS_CAN_SOCKET");
        Connect(path ? path : kSocketPath);
        Invoke(Op::Open, role);
        return true;
    }

    bool Active() const { return fd_ >= 0; }

    bool Probe(const std::string& path) {
        Connect(path);
        Invoke(Op::Probe);
        return true;
    }

    void Send(const LCAN_CAN_OBJ& frame) {
        Packet packet{};
        packet.classic = frame;
        Invoke(Op::Send, Role::Idle, packet);
    }

    void Send(const LCAN_CANFD_OBJ& frame) {
        Packet packet{};
        packet.fd = frame;
        Invoke(Op::Send, Role::Idle, packet);
    }

    bool Receive(LCAN_CAN_OBJ& frame) {
        const auto reply = Invoke(Op::Receive);
        if (reply.status == Status::Empty) return false;
        frame = reply.classic;
        return true;
    }

    unsigned Receive(LCAN_CANFD_OBJ* frames, unsigned capacity) {
        unsigned count = 0;
        while (count < capacity) {
            const auto reply = Invoke(Op::Receive);
            if (reply.status == Status::Empty) break;
            frames[count++] = reply.fd;
        }
        return count;
    }

private:
    void Connect(const std::string& path) {
        const auto addr = Address(path);
        fd_ = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd_ < 0 || ::connect(fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0)
            throw std::runtime_error("无法连接共享六叶树后台: " + std::string(std::strerror(errno)));
    }

    Packet Invoke(Op op, Role role = Role::Idle, Packet packet = {}) {
        packet.op = op;
        packet.role = role;
        packet.sequence = ++sequence_;
        packet.expires_ms = NowMs() + 500;
        if (::send(fd_, &packet, sizeof(packet), MSG_NOSIGNAL) != sizeof(packet))
            throw std::runtime_error("共享六叶树请求失败，不自动重发");
        Packet reply{};
        do {
            const auto remaining = packet.expires_ms - NowMs();
            pollfd descriptor{fd_, POLLIN, 0};
            if (remaining <= 0)
                throw std::runtime_error("共享六叶树无响应，发送结果未确认，不自动重发");
            const int ready = ::poll(&descriptor, 1, static_cast<int>(remaining));
            if (ready < 0 && errno == EINTR) continue;
            if (ready != 1 || !(descriptor.revents & POLLIN))
                throw std::runtime_error("共享六叶树无响应，发送结果未确认，不自动重发");
            if (::recv(fd_, &reply, sizeof(reply), MSG_TRUNC) != sizeof(reply))
                throw std::runtime_error("共享六叶树连接中断或回复无效，不自动重发");
        } while (reply.sequence < packet.sequence);
        if (reply.sequence != packet.sequence || reply.op != op)
            throw std::runtime_error("共享六叶树回复不匹配，不自动重发");
        if (reply.status == Status::Busy) throw std::runtime_error("此测试模块已有一个共享会话");
        if (reply.status == Status::Invalid) throw std::runtime_error("共享六叶树拒绝越过通道或节点权限的请求");
        if (reply.status == Status::IoError) throw std::runtime_error("共享六叶树收发失败，不自动重发");
        return reply;
    }

    int fd_ = -1;
    std::uint64_t sequence_ = 0;
};

} // namespace shared_lys
