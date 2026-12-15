#pragma once
#include "km3/clock.hpp"
#include "km3/hal/serial_rs485_device.hpp"
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <thread>
#include <unistd.h>
// Real PTY; no physical-node discovery and no software HAL replacement.
struct Pty {
    int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    std::string path;
    Pty() {
        if (master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0) {
            const char* p = ptsname(master);
            if (p)
                path = p;
        }
    }
    ~Pty() {
        if (master >= 0)
            close(master);
    }
    bool Pending() const {
        pollfd p{master, POLLIN, 0};
        return poll(&p, 1, 0) > 0 && (p.revents & POLLIN);
    }
};
struct Peer {
    std::atomic<bool> matched{false};
    std::thread thread;
    Peer(int fd, std::vector<std::uint8_t> request, std::vector<std::uint8_t> reply)
        : thread([this, fd, request, reply] {
              std::vector<std::uint8_t> got;
              const auto deadline = km3::MonotonicUs() + 1000000;
              while (got.size() < request.size() && km3::MonotonicUs() < deadline) {
                  pollfd p{fd, POLLIN, 0};
                  if (poll(&p, 1, 10) <= 0)
                      continue;
                  std::uint8_t bytes[64];
                  const auto n = read(fd, bytes, sizeof(bytes));
                  if (n > 0)
                      got.insert(got.end(), bytes, bytes + n);
              }
              matched = got == request;
              // Deliberately split inside the receive deadline; this exercises the real HAL
              // accumulator.
              if (matched && !reply.empty()) {
                  const auto first = reply.size() / 2;
                  const auto first_written = write(fd, reply.data(), first);
                  if (first_written != static_cast<ssize_t>(first)) {
                      matched = false;
                      return;
                  }
                  std::this_thread::sleep_for(std::chrono::milliseconds(2));
                  const auto rest = reply.size() - first;
                  const auto rest_written = write(fd, reply.data() + first, rest);
                  if (rest_written != static_cast<ssize_t>(rest))
                      matched = false;
              }
          }) {}
    ~Peer() {
        if (thread.joinable())
            thread.join();
    }
    void Join() {
        if (thread.joinable())
            thread.join();
    }
};
