#pragma once
// Linux, same-build, test-only shared memory. No production configuration/ABI.
#include "ipc_protocol.hpp"
#include <cstdint>
#include <type_traits>
#include <sys/syscall.h>
#include <unistd.h>

namespace km3::lift::pipeline_test {
constexpr std::uint64_t kMagic = 0x5046334649583031ULL;
constexpr std::uint32_t kVersion = 2;
constexpr std::uint64_t kCapacity = 65536;
enum class Kind : std::uint32_t {
    Bootstrap, Request, Reply, Open, Close, Init, Start, StopResource, Tx, Rx, Error
};
struct Event {
    Kind kind{};
    unsigned physical = 99;
    std::uint64_t at = 0, tid = 0;
    std::int64_t result = 0;
    int saved_errno = 0;
    std::uint32_t nominal_bitrate = 0, data_bitrate = 0, nominal_timing = 0, data_timing = 0;
    unsigned fd_enable = 0, iso_enable = 0;
    Packet packet{};
};
static_assert(std::is_trivially_copyable<Event>::value);
struct alignas(64) Shared {
    std::uint64_t magic = kMagic, bytes = sizeof(Shared), capacity = kCapacity;
    std::uint32_t version = kVersion, reserved = 0;
    alignas(8) std::uint64_t head = 0, tail = 0, overflow = 0, invalid = 0;
    std::uint64_t producer_tid = 0, helper_pid = 0, finished = 0;
    std::uint64_t rx_gate = 0, pulse = 0, pulse_ack = 0, fault_b = 0;
    std::uint64_t silence_a = 0, silence_b = 0, sdk_open_entered = 0;
    std::uint64_t sdk_open_returned = 0, receive_a = 0, receive_b = 0;
    Event events[kCapacity]{};
};
static_assert(__atomic_always_lock_free(sizeof(std::uint64_t), nullptr));
inline std::uint64_t Load(const std::uint64_t& v) noexcept {
    return __atomic_load_n(&v, __ATOMIC_ACQUIRE);
}
inline void Store(std::uint64_t& v, std::uint64_t x) noexcept {
    __atomic_store_n(&v, x, __ATOMIC_RELEASE);
}
inline void Add(std::uint64_t& v) noexcept { __atomic_fetch_add(&v, 1, __ATOMIC_RELAXED); }
inline bool Log(Shared& shared, const Event& event) noexcept {
    const auto tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
    const auto producer = Load(shared.producer_tid);
    if (producer && producer != tid) { Store(shared.invalid, 1); return false; }
    if (!producer) Store(shared.producer_tid, tid);
    const auto head = Load(shared.head);
    if (head - Load(shared.tail) >= kCapacity) { Store(shared.overflow, 1); return false; }
    shared.events[head % kCapacity] = event;
    Store(shared.head, head + 1);
    return true;
}
}  // namespace km3::lift::pipeline_test
