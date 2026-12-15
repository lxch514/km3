#include "isolated_can.hpp"
#include "mock_can.hpp"
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

thread_local unsigned ipc_recv_interrupts = 0, ipc_recv_calls = 0;
ssize_t IpcTestRecv(int fd, void* buffer, size_t size, int flags) {
    ++ipc_recv_calls;
    if (ipc_recv_interrupts) {
        --ipc_recv_interrupts;
        errno = EINTR;
        return -1;
    }
    return ::recv(fd, buffer, size, flags);
}
// Compile the SAME implementation with only its exports renamed. Access to the
// internal packet/ring avoids a public test API or a second protocol model.
namespace km3 {
thread_local unsigned ipc_clock_calls = 0, ipc_clock_hook_at = 0;
thread_local std::function<void()> ipc_clock_hook;
std::uint64_t IpcTestMonotonicUs() noexcept {
    if (++ipc_clock_calls == ipc_clock_hook_at && ipc_clock_hook)
        ipc_clock_hook();
    return MonotonicUs();
}
}  // namespace km3
#define recv IpcTestRecv
#define private public
#define MonotonicUs IpcTestMonotonicUs
#define MakeSharedIsolatedCan FixtureMakeSharedIsolatedCan
#define ReadIsolatedSdkTiming FixtureReadIsolatedSdkTiming
#define ReadIsolatedTraceHealth FixtureReadIsolatedTraceHealth
#define RunCanHelper FixtureRunCanHelper
#include "../../../src/lift/ipc.cpp"
#include "../../../src/lift/helper_backend.cpp"
#include "../../../src/lift/helper_legacy.cpp"
#undef recv
#undef ReadIsolatedTraceHealth
#undef RunCanHelper
#undef ReadIsolatedSdkTiming
#undef MakeSharedIsolatedCan
#undef MonotonicUs
#undef private

using namespace km3;
using namespace km3::lift_bench;
using namespace km3::lift;
namespace {
std::atomic<unsigned> checks{0};
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                   \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
std::array<LysConfig, 2> Configs() {
    std::array<LysConfig, 2> c;
    for (unsigned i = 0; i < 2; ++i) {
        c[i].serial = "FAKE-IPC";
        c[i].device_type = 41;
        c[i].channel = i;
        c[i].mode = i ? LysMode::Fd : LysMode::Classic;
    }
    return c;
}
CanFrame ReadRequest() {
    CanFrame f;
    f.id = 0x601;
    f.dlc = 8;
    f.data[0] = 0x40;
    f.data[1] = 0x91;
    f.data[2] = 0x60;
    f.data[3] = 2;
    return f;
}
std::string Contents(const std::string& path) {
    std::ifstream in(path);
    return {(std::istreambuf_iterator<char>(in)), {}};
}
void ExchangeCase(const std::string& name, const std::string& root,
                  std::function<void(Packet&)> mutate, ErrorCode expected, bool late_parent = false,
                  unsigned interrupts = 0) {
    auto failure = std::make_shared<std::atomic<int>>(0);
    SharedProcess process(Configs(), "", "", {}, failure);
    int pair[2];
    CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
    process.fds[0] = pair[0];
    const auto log = root + "/" + name + ".jsonl";
    process.diagnostic_fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(process.diagnostic_fd >= 0);
    std::atomic<bool> ready{false};
    std::thread responder([&] {
        Packet p;
        CHECK(::recv(pair[1], &p, sizeof p, 0) == ssize_t(sizeof p));
        CHECK(p.request_seq == 1 && p.deadline_us > MonotonicUs());
        p.completed_us = MonotonicUs();
        p.error = 0;
        mutate(p);
        CHECK(::send(pair[1], &p, sizeof p, MSG_NOSIGNAL) == ssize_t(sizeof p));
        ready.store(true, std::memory_order_release);
    });
    ipc_recv_calls = 0;
    ipc_recv_interrupts = interrupts;
    ipc_clock_calls = 0;
    ipc_clock_hook_at = late_parent ? 2 : 0;
    ipc_clock_hook = [&] {
        while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        Packet peek;
        CHECK(::recv(pair[0], &peek, sizeof peek, MSG_PEEK | MSG_DONTWAIT) == ssize_t(sizeof peek));
    };
    Packet request;
    request.op = Op::Send;
    request.frame = ReadRequest();
    const auto start = MonotonicUs();
    const auto status = process.Exchange(0, request, 10);
    const auto elapsed = MonotonicUs() - start;
    ipc_clock_hook = {};
    ipc_clock_hook_at = 0;
    const auto receive_calls = ipc_recv_calls;
    ipc_recv_interrupts = 0;
    if (interrupts)
        CHECK(receive_calls == (interrupts >= 8 ? 8 : interrupts + 1));
    responder.join();
    ::close(pair[1]);
    CHECK(status.code() == expected);
    if (name == "trace-health") {
        const auto cached = process.TraceHealthFor(0);
        CHECK(cached.dropped == 2 && cached.io_failures == 1);
        CHECK(Contents(log).empty());  // Exchange performed no parent file IO.
    }
    CHECK(failure->load() == (expected == ErrorCode::Ok ? 0 : int(expected)));
    if (late_parent)
        CHECK(elapsed >= 25000);
    if (expected != ErrorCode::Ok) {
        const auto before = process.sequences[0].load();
        Packet again;
        again.op = Op::Send;
        CHECK(!process.Exchange(0, again, 10));
        CHECK(process.sequences[0].load() == before);
    }
    std::printf("%s code=%d elapsed_us=%llu\n", name.c_str(), int(status.code()),
                (unsigned long long)elapsed);
}
void AsyncTraceCases(const std::string& root) {
    auto trace = std::make_unique<AsyncRawTrace>();
    LysTraceRecord r;
    r.direction = LysTraceDirection::Tx;
    r.phase = LysTracePhase::Returned;
    r.sdk_invoked = true;
    r.sdk_result = 1;
    for (unsigned i = 0; i < AsyncRawTrace::kCapacity + 17; ++i) trace->Push(i % 2, r);
    auto h = trace->Health();
    CHECK(h.offered == AsyncRawTrace::kCapacity + 17);
    CHECK(h.enqueued == AsyncRawTrace::kCapacity);
    CHECK(h.dropped == 17 && h.queue_overflows == 17);
    // Begin consuming only after proving bounded overflow. No IO took place on
    // the producer, and an incomplete normal summary must say so explicitly.
    std::array<std::string, 2> paths{root + "/queue-A.jsonl", root + "/queue-B.jsonl"};
    CHECK(trace->Start(paths, Configs()));
    trace->Stop({});
    h = trace->Health();
    CHECK(h.written == AsyncRawTrace::kCapacity && h.dropped == 17);
    CHECK(Contents(paths[0]).find("\"complete\":false") != std::string::npos);
    CHECK(Contents(paths[1]).find("\"complete\":false") != std::string::npos);
    // Runtime IO failure after successful startup: only the writer touches its
    // stream. Before publishing its first record the test injects a bad stream
    // state; counters must survive independently of that failed raw file.
    auto failed = std::make_unique<AsyncRawTrace>();
    paths = {root + "/io-A.jsonl", root + "/io-B.jsonl"};
    CHECK(failed->Start(paths, Configs()));
    failed->streams_[0].setstate(std::ios::badbit);  // writer idle, no records yet
    failed->Push(0, r);
    const auto limit = MonotonicUs() + 1000000;
    while (failed->Health().io_failures == 0 && MonotonicUs() < limit) std::this_thread::yield();
    CHECK(failed->Health().io_failures == 1);
    failed->Push(0, r);
    failed->Push(1, r);
    failed->Stop({});
    h = failed->Health();
    CHECK(h.offered == 3 && h.written == 1 && h.dropped == 2 && h.io_failures == 1);
    CHECK(Contents(paths[1]).find("\"complete\":true") != std::string::npos);
    // The same health is propagated through a real parent Exchange packet,
    // independently from the broken raw file.
    ExchangeCase(
        "trace-health", root, [&](Packet& p) { p.trace_health = h; }, ErrorCode::Ok);
    const auto diagnostic = Contents(root + "/trace-health.jsonl");
    CHECK(diagnostic.find("\"incomplete\":true") != std::string::npos);
    CHECK(diagnostic.find("\"scope\":\"last_known_advisory\"") != std::string::npos);
    CHECK(diagnostic.find("\"completeness\":\"unconfirmed\"") != std::string::npos);
    CHECK(diagnostic.find("\"final\":false") != std::string::npos);
    CHECK(diagnostic.find("\"io_failures\":1") != std::string::npos);
    CHECK(diagnostic.find("\"dropped\":2") != std::string::npos);
}
void ExpiredDispatch(const std::string& root) {
    int pairs[2][2];
    for (auto& p : pairs) CHECK(::socketpair(AF_UNIX, SOCK_SEQPACKET, 0, p) == 0);
    std::array<std::string, 2> paths{root + "/expired-A.jsonl", root + "/expired-B.jsonl"};
    int result = -1;
    std::thread helper([&] {
        ipc_recv_interrupts = 2;
        result = FixtureRunCanHelper({pairs[0][1], pairs[1][1]}, Configs(), "ok", paths);
    });
    Packet p;
    p.op = Op::Send;
    p.frame = ReadRequest();
    p.request_seq = 1;
    p.deadline_us = MonotonicUs() - 1;
    CHECK(::send(pairs[0][0], &p, sizeof p, MSG_NOSIGNAL) == ssize_t(sizeof p));
    CHECK(::recv(pairs[0][0], &p, sizeof p, 0) == ssize_t(sizeof p));
    CHECK(p.error == int(ErrorCode::ECommandTimeout));
    CHECK(p.trace_health.offered == 0);  // no Attempt, therefore no SDK TX
    p = Packet{};
    p.op = Op::Close;
    p.request_seq = 2;
    p.deadline_us = MonotonicUs() + 2000000;
    CHECK(::send(pairs[0][0], &p, sizeof p, MSG_NOSIGNAL) == ssize_t(sizeof p));
    CHECK(::recv(pairs[0][0], &p, sizeof p, 0) == ssize_t(sizeof p));
    CHECK(p.error == 0);
    helper.join();
    CHECK(result == 0);
    for (auto& pair : pairs) ::close(pair[0]);
    CHECK(Contents(paths[0]).find("\"direction\"") == std::string::npos);
    CHECK(Contents(paths[0]).find("\"complete\":true") != std::string::npos);
}
void ProductionHelper(const std::string& helper, const std::string& root) {
    std::filesystem::create_directories(root + "/A");
    std::filesystem::create_directories(root + "/B");
    auto s = km3::lift_bench::MakeSharedIsolatedCan(
        Configs(), helper, "ok", {root + "/A/raw-sdk.jsonl", root + "/B/raw-sdk.jsonl"});
    CHECK(s.channels[0]->Open());
    CHECK(s.channels[1]->Open());
    CHECK(s.channels[0]->Send(ReadRequest()));
    CHECK(!s.failure->load());
    CHECK(km3::lift_bench::ReadIsolatedSdkTiming(*s.channels[1]));
    const auto health = km3::lift_bench::ReadIsolatedTraceHealth(*s.channels[0]);
    CHECK(health && health.value().offered == 2);
    CHECK(s.channels[0]->Close());
    CHECK(s.channels[1]->Close());
    CHECK(Contents(root + "/A/raw-sdk.jsonl").find("\"complete\":true") != std::string::npos);
}
}  // namespace
int main(int argc, char** argv) {
    CHECK(argc == 3);
    std::filesystem::create_directories(argv[2]);
    const std::string root = argv[2];
    ExchangeCase(
        "normal", root, [](Packet&) {}, ErrorCode::Ok);
    ExchangeCase(
        "timely-queued-late-parent", root, [](Packet&) {}, ErrorCode::Ok, true);
    ExchangeCase(
        "late-completion", root, [](Packet& p) { p.completed_us = p.deadline_us + 1; },
        ErrorCode::ECommandTimeout, true);
    ExchangeCase(
        "wrong-sequence", root, [](Packet& p) { ++p.request_seq; }, ErrorCode::EDeviceOffline);
    ExchangeCase(
        "wrong-magic", root, [](Packet& p) { ++p.magic; }, ErrorCode::EDeviceOffline);
    ExchangeCase(
        "wrong-op", root, [](Packet& p) { p.op = Op::Receive; }, ErrorCode::EDeviceOffline);
    ExchangeCase(
        "wrong-slot", root, [](Packet& p) { p.slot = 1; }, ErrorCode::EDeviceOffline);
    ExchangeCase(
        "wrong-deadline", root, [](Packet& p) { ++p.deadline_us; }, ErrorCode::EDeviceOffline);
    ExchangeCase(
        "future-completion", root, [](Packet& p) { p.completed_us = p.deadline_us; },
        ErrorCode::ECommandTimeout);
    ExchangeCase(
        "final-recv-eintr-recovered", root, [](Packet&) {}, ErrorCode::Ok, true, 3);
    ExchangeCase(
        "final-recv-eintr-exhausted", root, [](Packet&) {}, ErrorCode::ECommandTimeout, true, 8);
    AsyncTraceCases(root);
    ExpiredDispatch(root);
    ProductionHelper(argv[1], root + "/production");
    std::printf("helper IPC checks=%u passed\n", checks.load());
}
