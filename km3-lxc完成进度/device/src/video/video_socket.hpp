/**
 * @file video_socket.hpp
 * @brief 视频 TCP 读写的单调时钟截止时间工具。
 * @hardware Linux 网口，TCP。
 * @note 部分交织包写失败后由连接线程关闭连接；写之前先用 PendingBytes 看积压，
 *       能避免"写了一半才发现来不及"这种必须断开连接的结局。
 */
#pragma once

#include <linux/sockios.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

#include "km3/clock.hpp"

namespace km3::video {

enum class SocketIo { Ready, Deadline, Failed };

/** TCP 发送队列里还没送出去的字节数（未发出 + 已发出未确认）
 *
 *  返回 -1 表示查不到：调用方必须按"不可知"处理，不能当成 0，
 *  否则一个查不出队列深度的平台会被当成链路永远空闲。
 */
inline long PendingBytes(int fd) {
    int pending = 0;
    if (::ioctl(fd, SIOCOUTQ, &pending) != 0) {
        return -1;
    }
    return static_cast<long>(pending);
}

inline SocketIo PollSocketUntil(int fd, short events, std::uint64_t deadline_us) {
    while (true) {
        const auto now = MonotonicUs();
        if (now >= deadline_us) {
            return SocketIo::Deadline;
        }
        pollfd descriptor{fd, events, 0};
        const int remaining_ms = static_cast<int>((deadline_us - now + 999U) / 1000U);
        const int ready = ::poll(&descriptor, 1, remaining_ms);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready < 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            return SocketIo::Failed;
        }
        if (ready == 0 || MonotonicUs() >= deadline_us) {
            return SocketIo::Deadline;
        }
        return (descriptor.revents & events) != 0 ? SocketIo::Ready : SocketIo::Failed;
    }
}

inline bool WaitSocketUntil(int fd, short events, std::uint64_t deadline_us) {
    return PollSocketUntil(fd, events, deadline_us) == SocketIo::Ready;
}

struct SocketWrite {
    SocketIo outcome;
    std::size_t accepted;
};

inline SocketWrite WriteSocketRecord(int fd, const void* data, std::size_t size,
                                    std::uint64_t deadline_us) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::size_t accepted = 0;
    while (accepted < size) {
        if (MonotonicUs() >= deadline_us) {
            return {SocketIo::Deadline, accepted};
        }
        const ssize_t written = ::send(fd, bytes + accepted, size - accepted,
                                       MSG_DONTWAIT | MSG_NOSIGNAL);
        if (written > 0) {
            accepted += static_cast<std::size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (!(written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) {
            return {SocketIo::Failed, accepted};
        }
        const auto waited = PollSocketUntil(fd, POLLOUT, deadline_us);
        if (waited != SocketIo::Ready) {
            return {waited, accepted};
        }
    }
    return {SocketIo::Ready, accepted};
}

inline bool WriteSocketUntil(int fd, const void* data, std::size_t size,
                             std::uint64_t deadline_us) {
    return WriteSocketRecord(fd, data, size, deadline_us).outcome == SocketIo::Ready;
}

}  // namespace km3::video
