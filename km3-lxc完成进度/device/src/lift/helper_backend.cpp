#include "km3/lift/ipc.hpp"
#include "ipc_protocol.hpp"
#include "km3/clock.hpp"
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
extern char** environ;
#include "helper_backend.hpp"
namespace km3::lift {
namespace {
// Only RunCanHelper's dispatch thread invokes the HAL trace producer; vendor
// SDK background-thread callbacks are NOT supported. Only the writer consumes and
// touches streams. A slow/full filesystem never holds a producer lock or delays
// an IPC reply. Allocation and file opening happen before SDK startup.
class AsyncRawTrace {
public:
    static constexpr std::size_t kCapacity = 4096;
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free &&
                  std::atomic<bool>::is_always_lock_free,
                  "trace producer requires lock-free atomics");
    struct Context { AsyncRawTrace* owner = nullptr; unsigned slot = 0; };
    AsyncRawTrace() {
        for (unsigned i = 0; i < 2; ++i) contexts_[i] = {this, i};
    }
    ~AsyncRawTrace() { Stop({}); }
    bool Start(const std::array<std::string, 2>& paths,
               const std::array<LysConfig, 2>& configs) {
        bool enabled = false;
        for (unsigned i = 0; i < 2; ++i) {
            if (paths[i].empty()) continue;
            enabled = true;
            streams_[i].open(paths[i], std::ios::app);
            if (!streams_[i]) return false;
            if (configs[i].capability_source == LysCapabilitySource::UserConfiguredFd2)
                streams_[i] << "{\"kind\":\"capability\",\"source\":\"UserConfiguredFD2\","
                               "\"sdk_channel_count\":null,\"board_info_invoked\":false,"
                               "\"usb_serial_queried\":false}\n";
            streams_[i].flush();
            if (!streams_[i]) return false;
            enabled_[i] = true;
        }
        if (enabled) writer_ = std::thread([this] { WriteLoop(); });
        return true;
    }
    Context* ContextFor(unsigned slot) { return &contexts_[slot]; }
    static void Observe(void* context, const LysTraceRecord& record) noexcept {
        auto& c = *static_cast<Context*>(context);
        c.owner->Push(c.slot, record);
    }
    void Push(unsigned slot, const LysTraceRecord& record) noexcept {
        auto& counts = counts_[slot];
        counts.offered.fetch_add(1, std::memory_order_relaxed);
        if (failed_[slot].load(std::memory_order_acquire)) {
            counts.dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const auto head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) >= kCapacity) {
            counts.queue_overflows.fetch_add(1, std::memory_order_relaxed);
            counts.dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        entries_[head % kCapacity] = {slot, record};
        counts.enqueued.fetch_add(1, std::memory_order_relaxed);
        head_.store(head + 1, std::memory_order_release);
    }
    TraceHealth Health() const noexcept {
        TraceHealth result;
        for (unsigned i = 0; i < 2; ++i) {
            const auto h = Snapshot(i);
            result.offered += h.offered;
            result.enqueued += h.enqueued;
            result.written += h.written;
            result.dropped += h.dropped;
            result.queue_overflows += h.queue_overflows;
            result.io_failures += h.io_failures;
        }
        return result;
    }
    void Stop(LysSdkTiming timing) {
        if (!writer_.joinable()) return;
        final_timing_ = timing;
        stopping_.store(true, std::memory_order_release);
        // Final Close only, inside its existing 2 s parent budget. If IO never
        // returns the parent still kills/reaps the whole helper, once.
        writer_.join();
    }
private:
    struct Entry { unsigned slot = 0; LysTraceRecord record{}; };
    struct Counters {
        std::atomic<std::uint64_t> offered{0}, enqueued{0}, written{0}, dropped{0},
                                   queue_overflows{0}, io_failures{0};
    };
    TraceHealth Snapshot(unsigned slot) const noexcept {
        const auto& c = counts_[slot];
        return {c.offered.load(), c.enqueued.load(), c.written.load(), c.dropped.load(),
                c.queue_overflows.load(), c.io_failures.load()};
    }
    void IoFailed(unsigned slot) noexcept {
        if (!failed_[slot].exchange(true, std::memory_order_acq_rel))
            counts_[slot].io_failures.fetch_add(1, std::memory_order_relaxed);
    }
    void Write(const Entry& entry) {
        const unsigned slot = entry.slot;
        if (failed_[slot].load(std::memory_order_relaxed)) {
            counts_[slot].dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const auto& r = entry.record;
        auto& out = streams_[slot];
        out << "{\"mono_us\":" << r.monotonic_us << ",\"serial\":\"" << r.serial.data()
            << "\",\"index\":" << r.device_index << ",\"direction\":\""
            << (r.direction == LysTraceDirection::Tx ? "TX" : "RX") << "\",\"phase\":\""
            << (r.phase == LysTracePhase::Attempt ? "Attempt" : "Returned") << "\",\"id\":" << r.id
            << ",\"dlc\":" << unsigned(r.dlc) << ",\"raw_flags\":" << unsigned(r.raw_flags)
            << ",\"fd\":" << r.fd << ",\"extended\":" << unsigned(r.extended)
            << ",\"remote\":" << unsigned(r.remote) << ",\"sdk_invoked\":" << r.sdk_invoked
            << ",\"sdk_result\":" << r.sdk_result << ",\"overrun\":" << r.overrun << ",\"bytes\":\"";
        for (unsigned i = 0; i < r.dlc && i < 64; ++i)
            out << std::hex << std::setw(2) << std::setfill('0') << unsigned(r.data[i]);
        out << std::dec << "\"}\n";
        out.flush();
        if (out) counts_[slot].written.fetch_add(1, std::memory_order_relaxed);
        else {
            IoFailed(slot);
            counts_[slot].dropped.fetch_add(1, std::memory_order_relaxed);
        }
    }
    void WriteLoop() noexcept {
        for (;;) {
            const auto tail = tail_.load(std::memory_order_relaxed);
            if (tail == head_.load(std::memory_order_acquire)) {
                if (stopping_.load(std::memory_order_acquire) &&
                    tail == head_.load(std::memory_order_acquire)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            try { Write(entries_[tail % kCapacity]); }
            catch (...) {
                const unsigned slot = entries_[tail % kCapacity].slot;
                IoFailed(slot);
                counts_[slot].dropped.fetch_add(1, std::memory_order_relaxed);
            }
            tail_.store(tail + 1, std::memory_order_release);
        }
        for (unsigned slot = 0; slot < 2; ++slot) {
            if (!enabled_[slot]) continue;
            auto& out = streams_[slot];
            try {
                const auto& t = final_timing_;
                out << "{\"kind\":\"sdk_timing\",\"calls\":" << t.calls
                    << ",\"admission_timeouts\":" << t.admission_timeouts
                    << ",\"overruns\":" << t.overruns << ",\"max_hold_us\":" << t.max_hold_us
                    << ",\"hold_histogram\":[";
                for (unsigned i = 0; i < 8; ++i) out << (i ? "," : "") << t.hold_histogram[i];
                out << "]}\n";
                out.flush();
                if (!out) IoFailed(slot);
                const auto h = Snapshot(slot);
                out << "{\"kind\":\"trace_summary\",\"slot\":" << slot
                    << ",\"complete\":" << (h.dropped == 0 && h.io_failures == 0 &&
                                                h.offered == h.written ? "true" : "false")
                    << ",\"offered\":" << h.offered << ",\"enqueued\":" << h.enqueued
                    << ",\"written\":" << h.written << ",\"dropped\":" << h.dropped
                    << ",\"queue_overflows\":" << h.queue_overflows
                    << ",\"io_failures\":" << h.io_failures << "}\n";
                out.flush();
                if (!out) IoFailed(slot);
            } catch (...) { IoFailed(slot); }
        }
    }
    std::array<Entry, kCapacity> entries_{};
    std::array<Context, 2> contexts_{};
    std::array<Counters, 2> counts_{};
    std::array<std::atomic<bool>, 2> failed_{};
    std::array<std::ofstream, 2> streams_;
    std::array<bool, 2> enabled_{};
    std::atomic<std::uint64_t> head_{0}, tail_{0};
    std::atomic<bool> stopping_{false};
    LysSdkTiming final_timing_{};
    std::thread writer_;
};
}
int RunHelper(std::array<int, 2> fds, std::array<LysConfig, 2> configs, const LysSdk& sdk,
                 const std::array<std::string, 2>& paths, IpcGeneration generation) {
    auto raw = std::make_unique<AsyncRawTrace>();
    if (!raw->Start(paths, configs)) return 3;
    for (unsigned i = 0; i < 2; ++i)
        if (!paths[i].empty()) {
            configs[i].trace_context = raw->ContextFor(i);
            configs[i].trace_callback = AsyncRawTrace::Observe;
        }
    auto channels = MakeSharedLysChannels(
        configs, sdk);
    // Legacy bench startup keeps its original eager paired Open. Production
    // must validate the first actual Open packet before entering the SDK; a
    // valid Bootstrap alone does not authorize resource actions.
    bool started = !generation.HasBoot();
    auto startup = Status::Ok();
    if (started) {
        startup = channels[0]->Open();
        if (startup) startup = channels[1]->Open();
    }
    bool timing_recorded = false;
    unsigned turn = 0;
    bool done = false;
    std::array<std::uint64_t, 2> last_sequence{};
    while (!done) {
        pollfd pollers[2]{{fds[0], POLLIN, 0}, {fds[1], POLLIN, 0}};
        const int rc = ::poll(pollers, 2, -1);
        if (rc < 0 && errno == EINTR)
            continue;
        if (rc <= 0)
            break;
        for (unsigned n = 0; n < 2 && !done; ++n) {
            const unsigned i = (turn + n) % 2;
            if (!pollers[i].revents)
                continue;
            Packet p;
            ssize_t received;
            unsigned interrupted = 0;
            do {
                received = ::recv(fds[i], &p, sizeof(p), MSG_TRUNC | MSG_DONTWAIT);
            } while (received < 0 && errno == EINTR && ++interrupted < 8);
            if (received != static_cast<ssize_t>(sizeof(p)) || p.magic != kMagic || p.slot != i ||
                p.generation != generation ||
                (generation.HasBoot() && (p.request_seq <= last_sequence[i] || static_cast<unsigned>(p.op) > static_cast<unsigned>(Op::Timing)))) {
                done = true;
                break;
            }
            if (!started && p.op != Op::Open) {
                done = true;
                break;
            }
            last_sequence[i] = p.request_seq;
            // Check the deadline before paired Open as well as ordinary SDK
            // dispatch. Invalid initial packets cannot Open/Init/Send either port.
            const bool expired = p.request_seq == 0 || p.deadline_us == 0 ||
                                 MonotonicUs() >= p.deadline_us;
            if (!expired && !started) {
                started = true;
                startup = channels[0]->Open();
                if (startup) startup = channels[1]->Open();
            }
            Status s = startup;
            // An expired queued request must never newly enter the SDK.
            if (expired)
                s = Status(ErrorCode::ECommandTimeout);
            else if (startup) {
                if (p.op == Op::Open)
                    s = Status::Ok();
                else if (p.op == Op::Timing)
                    p.timing = GetLysSdkTiming();
                else if (p.op == Op::Close) {
                    s = channels[0]->Close();
                    auto second = channels[1]->Close();
                    if (s)
                        s = second;
                    // Parent may reap immediately after receiving this reply.
                    // Preserve the completed Close evidence before that ACK.
                    raw->Stop(GetLysSdkTiming());
                    timing_recorded = true;
                    done = true;
                } else if (p.op == Op::Send)
                    s = channels[i]->Send(p.frame);
                else if (p.op == Op::Receive) {
                    auto frame = channels[i]->Receive(0);
                    s = Status(frame.code());
                    if (frame)
                        p.frame = frame.value();
                } else
                    s = Status(ErrorCode::EInvalidRequest);
            }
            p.error = static_cast<int>(s.code());
            p.trace_health = raw->Health();
            p.completed_us = MonotonicUs();
            if (::send(fds[i], &p, sizeof(p), MSG_NOSIGNAL) != static_cast<ssize_t>(sizeof(p)))
                done = true;
        }
        turn = 1 - turn;  // At most one request per ready channel before polling again.
    }
    (void)channels[0]->Close();
    (void)channels[1]->Close();
    if (!timing_recorded)
        raw->Stop(GetLysSdkTiming());
    for (int fd : fds) ::close(fd);
    return 0;
}
}  // namespace km3::lift
