#include "lift_p3g_fixture.hpp"
#include "km3/lift/ipc.hpp"
#include "km3/clock.hpp"
#include <new>
#include <cstdlib>
#include <cstdarg>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/wait.h>
#include <sys/syscall.h>
#include <fstream>
#include <cstring>
#include <type_traits>
#include <thread>
namespace km3::lift::p3g {
thread_local bool binding_guard = false;
std::atomic<std::uint64_t> forbidden_calls{0}, guarded_calls{0};
static void Observe() noexcept { if (binding_guard) forbidden_calls.fetch_add(1); }
}
using namespace km3::lift::p3g;
void* operator new(std::size_t n) { Observe(); if (void* p = std::malloc(n ? n : 1)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { return ::operator new(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { Observe(); return std::malloc(n ? n : 1); }
void* operator new[](std::size_t n, const std::nothrow_t& t) noexcept { return ::operator new(n, t); }
void* operator new(std::size_t n, std::align_val_t a) {
    Observe(); void* p = nullptr;
    if (::posix_memalign(&p, static_cast<std::size_t>(a), n ? n : 1) == 0) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n, std::align_val_t a) { return ::operator new(n, a); }
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    Observe(); void* p = nullptr;
    return ::posix_memalign(&p, static_cast<std::size_t>(a), n ? n : 1) == 0 ? p : nullptr;
}
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t& t) noexcept { return ::operator new(n, a, t); }
void operator delete(void* p) noexcept { Observe(); std::free(p); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { ::operator delete(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { ::operator delete(p); }
extern "C" {
int __real_poll(pollfd*, nfds_t, int);
int __wrap_poll(pollfd* p, nfds_t n, int t) { Observe(); return __real_poll(p, n, t); }
ssize_t __real_send(int, const void*, size_t, int);
ssize_t __wrap_send(int f, const void* p, size_t n, int flags) { Observe(); return __real_send(f, p, n, flags); }
ssize_t __real_recv(int, void*, size_t, int);
ssize_t __wrap_recv(int f, void* p, size_t n, int flags) { Observe(); return __real_recv(f, p, n, flags); }
int __real_pthread_mutex_lock(pthread_mutex_t*);
int __wrap_pthread_mutex_lock(pthread_mutex_t* p) { Observe(); return __real_pthread_mutex_lock(p); }
int __real_nanosleep(const timespec*, timespec*);
int __wrap_nanosleep(const timespec* a, timespec* b) { Observe(); return __real_nanosleep(a, b); }
pid_t __real_waitpid(pid_t, int*, int);
pid_t __wrap_waitpid(pid_t p, int* s, int o) { Observe(); return __real_waitpid(p, s, o); }
ssize_t __real_readlink(const char*, char*, size_t);
ssize_t __wrap_readlink(const char* p, char* b, size_t n) { Observe(); return __real_readlink(p, b, n); }
int __real_open(const char*, int, ...);
int __wrap_open(const char* p, int flags, ...) {
    Observe(); mode_t mode = 0;
    if (flags & O_CREAT) { va_list args; va_start(args, flags); mode = va_arg(args, mode_t); va_end(args); }
    return __real_open(p, flags, mode);
}
}

namespace km3::lift::p3g {
namespace {
struct Ring {
    std::array<ModuleEvent, 65536> events{};
    std::atomic<std::uint64_t> head{0}, tail{0}, tid{0}, overflow{0};
    void Push(ModuleEvent e) noexcept {
        e.at = MonotonicUs(); e.tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
        auto producer = tid.load();
        if (!producer) tid.store(e.tid);
        else if (producer != e.tid) { ++overflow; return; }
        const auto h = head.load(std::memory_order_relaxed);
        if (h - tail.load(std::memory_order_acquire) == events.size()) { ++overflow; return; }
        events[h % events.size()] = e;
        head.store(h + 1, std::memory_order_release);
    }
} rings[2];
P65Probe* p65_probes[2]{};
std::uint64_t module_sequences[2]{};
void ParkBeforeReceive(P65Probe& p) noexcept {
    if (!p.park_rx.exchange(false)) return;
    p.park_at = MonotonicUs(); p.rx_parked = true;
    const auto deadline = p.park_at.load() + 300000;
    while (!p.release_rx.load() && !p.abort.load() && MonotonicUs() < deadline)
        std::this_thread::yield();
    if (!p.release_rx.load() && !p.abort.load()) p.timed_out = true;
}

// Only RtIpcServer's owning non-RT boundary thread produces these records.
// Main consumes before producer retirement, which happens after boundary join.
static_assert(std::is_trivially_copyable_v<ReplyCopy>);
struct ReplyRing {
    // Shutdown retains replies to a disconnected peer for its original 200ms,
    // retrying after each 1ms sleep while main waits in join. Keep the complete
    // failure-attempt records too; 1024 records bound that observed retry burst.
    std::array<ReplyCopy, 1024> records{};
    std::atomic<std::uint64_t> head{0}, tail{0}, tid{0}, overflow{0}, hits{0};
    void Push(const std::string& route, const km3::ipc::Reply& reply,
              int error, int saved_errno) noexcept {
        ++hits;
        const auto producer = static_cast<std::uint64_t>(::syscall(SYS_gettid));
        const auto previous = tid.load();
        if (!previous) tid.store(producer);
        else if (previous != producer) { ++overflow; return; }
        if (!reply.has_message() || (!reply.message().has_command_ack() &&
                                    !reply.message().has_command_result())) return;
        ReplyCopy e{};
        const auto size = reply.ByteSizeLong();
        if (size > e.data.size() || route.size() > e.route.size()) { ++overflow; return; }
        e.at = MonotonicUs(); e.tid = producer; e.error = error; e.saved_errno = saved_errno;
        e.bytes = static_cast<std::uint32_t>(size);
        e.route_bytes = static_cast<std::uint32_t>(route.size());
        if (!reply.SerializeToArray(e.data.data(), static_cast<int>(size))) { ++overflow; return; }
        std::memcpy(e.route.data(), route.data(), route.size());
        const auto h = head.load(std::memory_order_relaxed);
        if (h - tail.load(std::memory_order_acquire) == records.size()) { ++overflow; return; }
        records[h % records.size()] = e;
        head.store(h + 1, std::memory_order_release);
    }
} reply_ring;
// Multiple Admit callers may publish concurrently. Each fetch_add reservation
// owns one never-reused slot; release/acquire publishes the entire POD copy.
// No producer identity, slot or error counter is reset between fixtures. Main
// drains before final retirement after all Core/persistence producers joined.
static_assert(std::is_trivially_copyable_v<AdmissionClockCopy>);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);
struct AdmissionSlot {
    AdmissionClockCopy record{};
    std::atomic<bool> ready{false};
};
struct AdmissionRecords {
    std::array<AdmissionSlot, 2048> slots{};
    std::atomic<std::uint64_t> reserved{0}, consumed{0}, hits{0}, overflow{0};
    void Push(const AdmissionClockCopy& record) noexcept {
        const auto index = reserved.fetch_add(1, std::memory_order_relaxed);
        if (index >= slots.size()) { ++overflow; return; }
        slots[index].record = record;
        slots[index].ready.store(true, std::memory_order_release);
    }
} admission_records;
// Only the calling thread accesses its active stack record. Clock wrappers do
// not read a shared pointer or call another clock to timestamp their records.
thread_local AdmissionClockCopy* admission_scope = nullptr;
std::atomic<std::uint64_t> method_calls[4]{}, method_max[4]{};
}
Guard::Guard(unsigned m) : method(m), start(MonotonicUs()) { ++guarded_calls; binding_guard = true; }
Guard::~Guard() {
    binding_guard = false;
    ++method_calls[method];
    const auto elapsed = MonotonicUs() - start;
    auto old = method_max[method].load();
    while (old < elapsed && !method_max[method].compare_exchange_weak(old, elapsed)) {}
}
void InstallP65Probe(unsigned slot, P65Probe* p) {
    if (slot < 2) p65_probes[slot] = p;
}
bool TakeModule(unsigned slot, ModuleEvent& e) {
    if (slot > 1) return false;
    auto& r = rings[slot]; const auto t = r.tail.load(std::memory_order_relaxed);
    if (t == r.head.load(std::memory_order_acquire)) return false;
    e = r.events[t % r.events.size()]; r.tail.store(t + 1, std::memory_order_release); return true;
}
void RetireModuleProducers() {
    for (auto& r : rings) {
        KM3_CHECK_EQ(r.head.load(), r.tail.load());
        // Called with no live producers; never clears errors or guard counters.
        r.tid.store(0);
    }
}
bool TakeReply(ReplyCopy& e) {
    const auto t = reply_ring.tail.load(std::memory_order_relaxed);
    if (t == reply_ring.head.load(std::memory_order_acquire)) return false;
    e = reply_ring.records[t % reply_ring.records.size()];
    reply_ring.tail.store(t + 1, std::memory_order_release); return true;
}
std::uint64_t ReplyHits() { return reply_ring.hits.load(); }
std::uint64_t ReplyOverflow() { return reply_ring.overflow.load(); }
void RetireReplyProducer() {
    KM3_CHECK_EQ(reply_ring.head.load(), reply_ring.tail.load());
    reply_ring.tid.store(0); // All producers joined; cumulative errors/hits stay intact.
}
bool TakeAdmissionClock(AdmissionClockCopy& record) {
    const auto index = admission_records.consumed.load(std::memory_order_relaxed);
    if (index >= admission_records.slots.size() ||
        !admission_records.slots[index].ready.load(std::memory_order_acquire)) return false;
    record = admission_records.slots[index].record;
    admission_records.consumed.store(index + 1, std::memory_order_release);
    return true;
}
std::uint64_t AdmissionClockHits() { return admission_records.hits.load(); }
std::uint64_t AdmissionClockOverflow() { return admission_records.overflow.load(); }
void RetireAdmissionClockProducers() {
    KM3_CHECK_EQ(admission_records.reserved.load(), admission_records.consumed.load());
    KM3_CHECK_EQ(AdmissionClockOverflow(), std::uint64_t{0});
}
std::uint64_t ModuleOverflow() { return rings[0].overflow.load() + rings[1].overflow.load(); }
void ProbeSummary(const std::string& output) {
    std::ofstream out(output + "/probe.tsv");
    for (unsigned i = 0; i < 4; ++i) {
        out << i << '\t' << method_calls[i].load() << '\t' << method_max[i].load() << '\n';
        KM3_CHECK(method_calls[i] > 0);
    }
    KM3_CHECK_EQ(forbidden_calls.load(), std::uint64_t{0});
    KM3_CHECK_EQ(ModuleOverflow(), std::uint64_t{0});
    KM3_CHECK(ReplyHits() > 0);
    KM3_CHECK_EQ(ReplyOverflow(), std::uint64_t{0});
    std::printf("rt_reply_wrap_hits=%llu rt_reply_overflow=%llu\n",
        (unsigned long long)ReplyHits(), (unsigned long long)ReplyOverflow());
    std::printf("guarded=%llu forbidden=%llu module_overflow=%llu\n",
        (unsigned long long)guarded_calls.load(), (unsigned long long)forbidden_calls.load(),
        (unsigned long long)ModuleOverflow());
    KM3_CHECK_EQ(AdmissionClockOverflow(), std::uint64_t{0});
    std::printf("admit_wrap_hits=%llu admit_observer_overflow=%llu\n",
        (unsigned long long)AdmissionClockHits(), (unsigned long long)AdmissionClockOverflow());
}
void AllocationPositive() {
    using New = void* (*)(std::size_t);
    using NewN = void* (*)(std::size_t, const std::nothrow_t&) noexcept;
    using NewA = void* (*)(std::size_t, std::align_val_t);
    using NewAN = void* (*)(std::size_t, std::align_val_t, const std::nothrow_t&) noexcept;
    using Del = void (*)(void*) noexcept;
    using DelS = void (*)(void*, std::size_t) noexcept;
    using DelN = void (*)(void*, const std::nothrow_t&) noexcept;
    using DelA = void (*)(void*, std::align_val_t) noexcept;
    using DelSA = void (*)(void*, std::size_t, std::align_val_t) noexcept;
    using DelAN = void (*)(void*, std::align_val_t, const std::nothrow_t&) noexcept;
    New ns = &::operator new, na = &::operator new[];
    NewN nns = &::operator new, nna = &::operator new[];
    NewA nas = &::operator new, naa = &::operator new[];
    NewAN nans = &::operator new, nana = &::operator new[];
    Del ds = &::operator delete, da = &::operator delete[];
    DelS dss = &::operator delete, dsa = &::operator delete[];
    DelN dns = &::operator delete, dna = &::operator delete[];
    DelA das = &::operator delete, daa = &::operator delete[];
    DelSA dsas = &::operator delete, dsaa = &::operator delete[];
    DelAN dans = &::operator delete, dana = &::operator delete[];
    constexpr auto align = std::align_val_t{64};
    void* p[8]{}; bool valid = true;
    const auto before = forbidden_calls.load();
    {
        Guard guard(0);
        p[0]=ns(0); p[1]=na(1); p[2]=nns(0, std::nothrow); p[3]=nna(1, std::nothrow);
        p[4]=nas(0, align); p[5]=naa(1, align);
        p[6]=nans(0, align, std::nothrow); p[7]=nana(1, align, std::nothrow);
        for (auto q : p) valid = valid && q != nullptr;
        for (unsigned i=4; i<8; ++i) valid = valid && (reinterpret_cast<std::uintptr_t>(p[i]) % 64 == 0);
        ds(p[0]); da(p[1]); dns(p[2], std::nothrow); dna(p[3], std::nothrow);
        dsas(p[4], 1, align); dsaa(p[5], 1, align);
        dans(p[6], align, std::nothrow); dana(p[7], align, std::nothrow);
        ds(nullptr); da(nullptr); dss(nullptr, 0); dsa(nullptr, 0);
        dns(nullptr, std::nothrow); dna(nullptr, std::nothrow);
        das(nullptr, align); daa(nullptr, align); dsas(nullptr, 0, align); dsaa(nullptr, 0, align);
        dans(nullptr, align, std::nothrow); dana(nullptr, align, std::nothrow);
    }
    const auto after = forbidden_calls.fetch_sub(28);
    KM3_CHECK(valid);
    KM3_CHECK_EQ(after - before, std::uint64_t{28});
}
}

using km3::lift::ModuleIpc;
using km3::CanFrame;
using km3::Status;
using km3::Result;
using km3::core::Admission;
using km3::core::Channel;
using km3::core::CommandProcessor;
extern Admission AdmitReal(CommandProcessor*, const km3::protocol::SignedCommand&, Channel)
    asm("__real__ZN3km34core16CommandProcessor5AdmitERKNS_8protocol13SignedCommandENS0_7ChannelE");
extern Admission AdmitWrap(CommandProcessor*, const km3::protocol::SignedCommand&, Channel)
    asm("__wrap__ZN3km34core16CommandProcessor5AdmitERKNS_8protocol13SignedCommandENS0_7ChannelE");
Admission AdmitWrap(CommandProcessor* self, const km3::protocol::SignedCommand& command, Channel channel) {
    const int previous_errno = errno;
    AdmissionClockCopy record{};
    record.call = admission_records.hits.fetch_add(1) + 1;
    record.tid = static_cast<std::uint64_t>(::syscall(SYS_gettid));
    record.admit_caller = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
    const auto& input = command.command;
    record.timeout_ms = input.timeout_ms;
    record.input_fits = input.command_id.size() < record.command_id.size() &&
                        input.ts.size() < record.timestamp.size();
    if (record.input_fits) {
        record.id_bytes = static_cast<std::uint32_t>(input.command_id.size());
        record.timestamp_bytes = static_cast<std::uint32_t>(input.ts.size());
        std::memcpy(record.command_id.data(), input.command_id.data(), record.id_bytes);
        std::memcpy(record.timestamp.data(), input.ts.data(), record.timestamp_bytes);
    }
    auto* const outer = admission_scope;
    if (outer) { outer->ambiguous = true; record.ambiguous = true; }
    admission_scope = &record;
    errno = previous_errno;
    // Nothing modifies the real input, return value, clock order or clock values.
    // RAII restores thread-local scope even if production throws unexpectedly.
    struct RestoreScope {
        AdmissionClockCopy* outer;
        ~RestoreScope() { admission_scope = outer; }
    } restore{outer};
    auto result = AdmitReal(self, command, channel);
    const int saved_errno = errno;
    record.accepted = result.ack.has_command_ack() && result.ack.command_ack().accepted();
    record.dispatch = result.dispatch;
    record.deadline_us = result.deadline_mono_us;
    admission_records.Push(record);
    errno = saved_errno;
    return result;
}
extern Result<std::uint64_t> ParseTimestampReal(const std::string&)
    asm("__real__ZN3km34core16ParseTimestampUsERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
extern Result<std::uint64_t> ParseTimestampWrap(const std::string&)
    asm("__wrap__ZN3km34core16ParseTimestampUsERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
Result<std::uint64_t> ParseTimestampWrap(const std::string& timestamp) {
    auto result = ParseTimestampReal(timestamp);
    const int saved_errno = errno;
    auto* const scope = admission_scope;
    if (scope && scope->input_fits && timestamp.size() == scope->timestamp_bytes &&
        std::memcmp(timestamp.data(), scope->timestamp.data(), timestamp.size()) == 0) {
        ++scope->parse_matches;
        if (scope->parse_matches != 1 || scope->phase) scope->ambiguous = true;
        if (result) {
            scope->parsed_us = result.value();
            scope->parse_caller = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
            scope->phase = 1; // Arm only after the actual matching successful parse.
        }
    }
    errno = saved_errno;
    return result;
}
extern std::uint64_t WallClockReal() noexcept asm("__real__ZN3km311WallClockUsEv");
extern std::uint64_t WallClockWrap() noexcept asm("__wrap__ZN3km311WallClockUsEv");
std::uint64_t WallClockWrap() noexcept {
    const auto value = WallClockReal();
    const int saved_errno = errno;
    auto* const scope = admission_scope;
    if (scope && scope->phase == 1) {
        scope->wall_us = value;
        scope->wall_caller = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
        ++scope->pair_wall_hits;
        scope->phase = 2;
    } else if (scope && scope->phase == 2) scope->ambiguous = true;
    errno = saved_errno;
    return value;
}
extern std::uint64_t MonotonicReal() noexcept asm("__real__ZN3km311MonotonicUsEv");
extern std::uint64_t MonotonicWrap() noexcept asm("__wrap__ZN3km311MonotonicUsEv");
std::uint64_t MonotonicWrap() noexcept {
    const auto value = MonotonicReal();
    const int saved_errno = errno;
    auto* const scope = admission_scope;
    if (scope && scope->phase == 2) {
        scope->mono_us = value;
        scope->mono_caller = reinterpret_cast<std::uintptr_t>(__builtin_return_address(0));
        ++scope->pair_mono_hits;
        scope->phase = 3; // Subsequent Prune wall reads are outside this pair.
    } else if (scope && scope->phase == 1) scope->ambiguous = true;
    errno = saved_errno;
    return value;
}
extern Status ModuleRealSend(ModuleIpc*, unsigned, const CanFrame&) noexcept
    asm("__real__ZN3km34lift9ModuleIpc11SendOnOwnerEjRKNS_8CanFrameE");
extern Status ModuleWrapSend(ModuleIpc*, unsigned, const CanFrame&) noexcept
    asm("__wrap__ZN3km34lift9ModuleIpc11SendOnOwnerEjRKNS_8CanFrameE");
Status ModuleWrapSend(ModuleIpc* self, unsigned slot, const CanFrame& frame) noexcept {
    const int previous = errno;
    const auto call = slot < 2 ? ++module_sequences[slot] : 0;
    ModuleEvent e{0,0,slot,true,true,true,0,previous,frame};
    e.call_id = call; e.module_identity = reinterpret_cast<std::uintptr_t>(self);
    e.generation = self->Generation();
    if (slot < 2) rings[slot].Push(e);
    errno = previous;
    const auto result = ModuleRealSend(self, slot, frame); const int saved = errno;
    e.enter = false; e.phase = 1; e.error = int(result.code()); e.saved_errno = saved;
    if (slot < 2) rings[slot].Push(e);
    auto* p = slot < 2 ? p65_probes[slot] : nullptr;
    if (p) {
        const auto ordinal = ++p->sends;
        if (ordinal == p->post_send_ordinal.load()) {
            // Outside the actual 10ms IPC transaction, and outside every Guard.
            const auto due = km3::MonotonicUs() + 35000;
            while (!p->abort.load() && km3::MonotonicUs() < due) std::this_thread::yield();
        }
        e.phase = 2; rings[slot].Push(e);
    }
    errno = saved; return result;
}
extern Result<CanFrame> ModuleRealReceive(ModuleIpc*, unsigned)
    asm("__real__ZN3km34lift9ModuleIpc14ReceiveOnOwnerEj");
extern Result<CanFrame> ModuleWrapReceive(ModuleIpc*, unsigned)
    asm("__wrap__ZN3km34lift9ModuleIpc14ReceiveOnOwnerEj");
Result<CanFrame> ModuleWrapReceive(ModuleIpc* self, unsigned slot) {
    const int previous = errno;
    auto* p = slot < 2 ? p65_probes[slot] : nullptr;
    if (p) ParkBeforeReceive(*p);
    const auto call = slot < 2 ? ++module_sequences[slot] : 0;
    ModuleEvent e{0,0,slot,false,true,false,0,previous,{}};
    e.call_id = call; e.module_identity = reinterpret_cast<std::uintptr_t>(self);
    e.generation = self->Generation();
    if (slot < 2) rings[slot].Push(e);
    if (p && p->pair_rx.load() && p->pair_success.load() == 1 && !p->pair_delay_done.exchange(true)) {
        p->pair_e2 = km3::MonotonicUs();
        const auto until = p->pair_e2.load() + 8000;
        while (!p->abort.load() && km3::MonotonicUs() < until) std::this_thread::yield();
    }
    errno = previous;
    auto result = ModuleRealReceive(self, slot); const int saved = errno;
    e.enter = false; e.phase = 1; e.has_frame = result.ok(); e.error = int(result.code());
    e.saved_errno = saved; e.frame = result ? result.value() : CanFrame{};
    if (slot < 2) rings[slot].Push(e);
    if (p) {
        if (p->pair_rx.load() && result) {
            const auto n = ++p->pair_success;
            if (n == 1) p->pair_r1 = km3::MonotonicUs();
            if (n == 2) p->pair_r2 = km3::MonotonicUs();
        }
        e.phase = 2; rings[slot].Push(e);
    }
    errno = saved; return result;
}

// Exact symbol verified in actual runtime_pipeline.cpp.o (U) and ipc.cpp.o (T).
using km3::middleware::RtIpcServer;
extern Status RtReplyReal(RtIpcServer*, const std::string&, const km3::ipc::Reply&)
    asm("__real__ZN3km310middleware11RtIpcServer9SendReplyERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKNS_3ipc5ReplyE");
extern Status RtReplyWrap(RtIpcServer*, const std::string&, const km3::ipc::Reply&)
    asm("__wrap__ZN3km310middleware11RtIpcServer9SendReplyERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKNS_3ipc5ReplyE");
Status RtReplyWrap(RtIpcServer* self, const std::string& route, const km3::ipc::Reply& reply) {
    const auto result = RtReplyReal(self, route, reply);
    const int saved = errno;
    reply_ring.Push(route, reply, int(result.code()), saved);
    errno = saved; return result;
}
