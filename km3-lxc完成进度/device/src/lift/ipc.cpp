#include "km3/lift/ipc.hpp"
#include "ipc_protocol.hpp"
#include "ipc_trust.hpp"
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
namespace km3::lift {
namespace {
class SharedProcess {
public:
    SharedProcess(std::array<LysConfig, 2> c, std::string exe, std::string fake_mode,
                  std::array<std::string, 2> log_paths,
                  std::shared_ptr<std::atomic<int>> failure_state)
        : configs(std::move(c)), executable(std::move(exe)), fake(std::move(fake_mode)),
          logs(std::move(log_paths)), failure(std::move(failure_state)) {}
    ~SharedProcess() {
        Fail(ErrorCode::EDeviceOffline);
        if (production) CleanupOnManager();
        else Reap();
        for (int fd : fds)
            if (fd >= 0)
                ::close(fd);
        if (diagnostic_fd >= 0)
            ::close(diagnostic_fd);
    }
    Status Open(unsigned slot) noexcept {
        // Startup only: neither channel can issue frames until both handshakes
        // complete. Runtime exchanges use separate sockets without this mutex.
        std::unique_lock<std::mutex> lock(lifecycle);
        if (failure->load())
            return Status(static_cast<ErrorCode>(failure->load()));
        if (attached[slot])
            return Status(ErrorCode::EDeviceBusy);
        if (pid < 0) {
            auto status = Spawn();
            if (!status) {
                failure->store(static_cast<int>(status.code()));
                return status;
            }
            for (unsigned i = 0; i < 2; ++i) {
                Packet p;
                p.op = Op::Open;
                status = Exchange(i, p, 2000);
                if (!status) {
                    Fail(status.code(), "open_exchange", i, Op::Open);
                    lock.unlock();
                    Reap();
                    return status;
                }
            }
        }
        attached[slot] = true;
        return Status::Ok();
    }
    Status Close(unsigned slot) noexcept {
        std::unique_lock<std::mutex> lock(lifecycle);
        attached[slot] = false;
        if (attached[0] || attached[1])
            return Status::Ok();
        if (failure->load())
            return Status(static_cast<ErrorCode>(failure->load()));
        Packet p;
        p.op = Op::Close;
        // This final resource release includes both channel stops and the SDK
        // device/USB close. It runs after motor admission has ended, on the
        // worker; the 10 ms runtime Send/Receive budgets remain unchanged.
        // A slow but successful USB close must be allowed to return its result.
        auto status = Exchange(slot, p, 2000);
        // Child performs final shared Close before replying. Kill/reap once;
        // no parent lock covers the possibly unbounded kernel wait.
        Fail(status ? ErrorCode::EDeviceOffline : status.code(),
             status ? "normal_close" : "close_exchange", slot, Op::Close);
        lock.unlock();
        Reap();
        return status;
    }
    Status Exchange(unsigned slot, Packet& p, int budget_ms) noexcept {
        const int error = failure->load();
        if (error) return Status(static_cast<ErrorCode>(error));
        const auto started_us = MonotonicUs();
        p.slot = slot;
        p.request_seq = sequences[slot].fetch_add(1, std::memory_order_relaxed) + 1;
        p.deadline_us = started_us + static_cast<std::uint64_t>(budget_ms) * 1000;
        p.completed_us = 0;
        p.generation = generation;
        const int fd = fds[slot];
        const auto sent = fd < 0 ? -1 : ::send(fd, &p, sizeof(p), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent != static_cast<ssize_t>(sizeof(p))) {
            Fail(ErrorCode::EDeviceOffline, "ipc_send", slot, p.op,
                 fd < 0 ? EBADF : (sent < 0 ? errno : 0));
            return Status(static_cast<ErrorCode>(failure->load()));
        }
        for (;;) {
            if (failure->load()) return Status(static_cast<ErrorCode>(failure->load()));
            const auto now = MonotonicUs();
            bool final_check = now >= p.deadline_us;
            const char* timeout_reason = "ipc_deadline";
            int poll_error = 0, revents = 0;
            if (!final_check) {
                pollfd pf{fd, POLLIN, 0};
                const int rc = ::poll(&pf, 1, static_cast<int>((p.deadline_us - now + 999) / 1000));
                if (rc < 0 && errno == EINTR) continue;
                revents = pf.revents;
                if (rc <= 0) {
                    final_check = true;
                    timeout_reason = "ipc_poll";
                    poll_error = rc < 0 ? errno : 0;
                }
            }
            // Deadline/poll expiry gets exactly one nonblocking observation of
            // an already queued reply. Never send again, wait longer, or accept
            // a result whose helper completion exceeded the original deadline.
            Packet response;
            ssize_t received;
            int receive_error = 0;
            unsigned interrupted = 0;
            do {
                received = ::recv(fd, &response, sizeof(response), MSG_DONTWAIT | MSG_TRUNC);
                receive_error = received < 0 ? errno : 0;
            } while (received < 0 && receive_error == EINTR && ++interrupted < 8);
            if (received < 0 && receive_error == EINTR) {
                Fail(ErrorCode::ECommandTimeout, "ipc_recv_interrupted", slot, p.op, EINTR,
                     revents, received, -1, &p);
                return Status(static_cast<ErrorCode>(failure->load()));
            }
            if (final_check && received < 0 &&
                (receive_error == EAGAIN || receive_error == EWOULDBLOCK)) {
                Fail(ErrorCode::ECommandTimeout, timeout_reason, slot, p.op, poll_error, revents,
                     received, -1, &p);
                return Status(static_cast<ErrorCode>(failure->load()));
            }
            if (received != static_cast<ssize_t>(sizeof(response)) ||
                response.magic != p.magic || response.op != p.op || response.slot != slot ||
                response.request_seq != p.request_seq || response.deadline_us != p.deadline_us ||
                response.generation != p.generation) {
                Fail(ErrorCode::EDeviceOffline, "ipc_response", slot, p.op,
                     receive_error, revents, received,
                     received == static_cast<ssize_t>(sizeof(response))
                         ? static_cast<int>(response.op) : -1,
                     &p, received == static_cast<ssize_t>(sizeof(response)) ? &response : nullptr);
                return Status(static_cast<ErrorCode>(failure->load()));
            }
            PublishTrace(slot, response.trace_health);
            if (response.completed_us < started_us || response.completed_us > p.deadline_us ||
                response.completed_us > MonotonicUs()) {
                Fail(ErrorCode::ECommandTimeout, "ipc_late_completion", slot, p.op, 0, revents,
                     received, static_cast<int>(response.op), &p, &response);
                return Status(static_cast<ErrorCode>(failure->load()));
            }
            if (production && response.trace_health.io_failures != 0) {
                Fail(ErrorCode::EDeviceOffline);
                return Status(ErrorCode::EDeviceOffline);
            }
            if (failure->load()) return Status(static_cast<ErrorCode>(failure->load()));
            if (production && response.error != 0 &&
                !(response.op == Op::Receive && response.error == int(ErrorCode::ECommandTimeout))) {
                Fail(static_cast<ErrorCode>(response.error));
                return Status(static_cast<ErrorCode>(failure->load()));
            }
            p = response;
            return Status(static_cast<ErrorCode>(p.error));
        }
    }
    void Fail(ErrorCode code, const char* reason = "lifecycle", unsigned slot = 0,
              Op op = Op::Close, int error = 0, int revents = 0,
              ssize_t received = -1, int response_op = -1,
              const Packet* request = nullptr, const Packet* response = nullptr) noexcept {
        int expected = 0;
        const bool first = failure->compare_exchange_strong(expected, static_cast<int>(code));
        // Production failure publication is the entire owner-side operation. The
        // manager observes it before any shutdown/kill/log/reap work.
        if (production) return;
        const auto failure_us = first ? MonotonicUs() : 0;
        pid_t child = -1;
        {
            std::lock_guard<std::mutex> lock(cleanup);
            // Retain descriptors until workers join, but wake both immediately.
            // Isolation must precede ANY formatting or diagnostic filesystem IO.
            for (int fd : fds)
                if (fd >= 0) ::shutdown(fd, SHUT_RDWR);
            child = pid.exchange(-1);
        }
        siginfo_t before {};
        int observed = -1, killed = -1, kill_error = 0;
        std::uint64_t cleanup_us = 0;
        if (child > 0) {
            // Capture the original exit state before publishing reap_pid: the
            // other worker may immediately reap once it observes that PID.
            observed = ::waitid(P_PID, static_cast<id_t>(child), &before, WEXITED | WNOHANG | WNOWAIT);
            killed = ::kill(child, SIGKILL);
            kill_error = killed < 0 ? errno : 0;
            cleanup_us = MonotonicUs();
            reap_pid.store(child);
        }
        // Best-effort diagnostics may still block their non-RT caller on a bad
        // filesystem. They cannot postpone shutdown/SIGKILL/reap publication.
        if (first) {
            char line[768];
            const int size = std::snprintf(line, sizeof(line),
                "{\"kind\":\"first_transport_failure\",\"mono_us\":%llu,\"error\":%d,"
                "\"reason\":\"%s\",\"slot\":%u,\"op\":%u,\"errno\":%d,\"revents\":%d,"
                "\"received\":%lld,\"response_op\":%d,\"request_seq\":%llu,"
                "\"response_seq\":%llu,\"deadline_us\":%llu,\"completed_us\":%llu}\n",
                static_cast<unsigned long long>(failure_us), static_cast<int>(code),
                reason, slot, static_cast<unsigned>(op), error, revents,
                static_cast<long long>(received), response_op,
                static_cast<unsigned long long>(request ? request->request_seq : 0),
                static_cast<unsigned long long>(response ? response->request_seq : 0),
                static_cast<unsigned long long>(request ? request->deadline_us : 0),
                static_cast<unsigned long long>(response ? response->completed_us : 0));
            Diagnose(line, size);
            ReportTrace(slot, std::strcmp(reason, "normal_close") == 0);
        }
        if (child > 0) {
            char line[384];
            const int size = std::snprintf(line, sizeof(line),
                "{\"kind\":\"helper_cleanup\",\"mono_us\":%llu,\"pid\":%ld,"
                "\"preexisting_exit\":%d,\"preexisting_code\":%d,\"preexisting_status\":%d,"
                "\"sigkill_result\":%d,\"sigkill_errno\":%d}\n",
                static_cast<unsigned long long>(cleanup_us), static_cast<long>(child),
                observed == 0 && before.si_pid == child, before.si_code, before.si_status,
                killed, kill_error);
            Diagnose(line, size);
        }
    }
    void Reap() noexcept {
        const pid_t child = reap_pid.exchange(-1);
        if (child > 0) {
            // Called only after Open/Close release lifecycle, or directly from
            // the lock-free per-axis runtime. Never hold a parent mutex here.
            // Kernel uninterruptible wait can still delay this worker/destruction.
            int status = 0;
            pid_t result;
            do { result = ::waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
            const int error = result < 0 ? errno : 0;
            char line[384];
            const int size = std::snprintf(line, sizeof(line),
                "{\"kind\":\"helper_reaped\",\"mono_us\":%llu,\"pid\":%ld,"
                "\"wait_result\":%ld,\"errno\":%d,\"raw_status\":%d,\"exit_code\":%d,\"signal\":%d}\n",
                static_cast<unsigned long long>(MonotonicUs()), static_cast<long>(child),
                static_cast<long>(result), error, status,
                result == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1,
                result == child && WIFSIGNALED(status) ? WTERMSIG(status) : 0);
            Diagnose(line, size);
        }
    }

    std::array<LysConfig, 2> configs;

private:
    struct TraceCache {
        std::atomic<std::uint64_t> offered{0}, enqueued{0}, written{0}, dropped{0},
                                   queue_overflows{0}, io_failures{0};
    };
    void PublishTrace(unsigned slot, const TraceHealth& h) noexcept {
        auto& c = trace_cache[slot];
        c.offered.store(h.offered);
        c.enqueued.store(h.enqueued);
        c.written.store(h.written);
        c.dropped.store(h.dropped);
        c.queue_overflows.store(h.queue_overflows);
        c.io_failures.store(h.io_failures);
    }
public:
    TraceHealth TraceHealthFor(unsigned slot) const noexcept {
        const auto& c = trace_cache[slot];
        return {c.offered.load(), c.enqueued.load(), c.written.load(), c.dropped.load(),
                c.queue_overflows.load(), c.io_failures.load()};
    }
private:
    void ReportTrace(unsigned slot, bool final) noexcept {
        auto h = TraceHealthFor(slot);
        const auto other = TraceHealthFor(1 - slot);
        // Each reply carries cumulative module counters. Never add the two
        // snapshots (that double-counts); retain the latest known maxima.
        h.offered = std::max(h.offered, other.offered);
        h.enqueued = std::max(h.enqueued, other.enqueued);
        h.written = std::max(h.written, other.written);
        h.dropped = std::max(h.dropped, other.dropped);
        h.queue_overflows = std::max(h.queue_overflows, other.queue_overflows);
        h.io_failures = std::max(h.io_failures, other.io_failures);
        char line[768];
        const int size = std::snprintf(line, sizeof(line),
            "{\"kind\":\"raw_trace_status\",\"mono_us\":%llu,\"slot\":%u,"
            "\"scope\":\"last_known_advisory\",\"completeness\":\"unconfirmed\","
            "\"final\":%s,\"known_loss\":%s,\"incomplete\":%s,\"offered\":%llu,\"enqueued\":%llu,"
            "\"written\":%llu,\"dropped\":%llu,\"queue_overflows\":%llu,\"io_failures\":%llu}\n",
            static_cast<unsigned long long>(MonotonicUs()), slot, final ? "true" : "false",
            h.dropped != 0 || h.io_failures != 0 ? "true" : "false",
            h.dropped != 0 || h.io_failures != 0 ? "true" : "false",
            static_cast<unsigned long long>(h.offered),
            static_cast<unsigned long long>(h.enqueued), static_cast<unsigned long long>(h.written),
            static_cast<unsigned long long>(h.dropped),
            static_cast<unsigned long long>(h.queue_overflows),
            static_cast<unsigned long long>(h.io_failures));
        Diagnose(line, size);
    }
    template <std::size_t N>
    void Diagnose(const char (&line)[N], int size) noexcept {
        // Non-RT best-effort evidence only. One bounded append, no exceptions or
        // retries; an observation failure never changes the latched error.
        if (diagnostic_fd >= 0 && size > 0) {
            const auto written = ::write(diagnostic_fd, line,
                                         std::min(static_cast<std::size_t>(size), N - 1));
            (void)written;
        }
    }
    Status Spawn() noexcept {
        if (production && !test_launch) {
            auto trusted = detail::ResolveProductionHelper();
            if (!trusted) return Status(trusted.code());
            executable = trusted.value();
        }
        if (executable.empty() || executable[0] != '/')
            return Status(ErrorCode::EInvalidConfig);
        if (configs[0].capability_source != configs[1].capability_source ||
            configs[0].fixed_fd2_physical_port != configs[1].fixed_fd2_physical_port)
            return Status(ErrorCode::EInvalidConfig);
        std::string console_path;
        if (!logs[0].empty() || !logs[1].empty()) {
            const auto root = std::filesystem::path(logs[0]).parent_path().parent_path();
            if (logs[0].empty() || logs[1].empty() || !root.is_absolute() ||
                root != std::filesystem::path(logs[1]).parent_path().parent_path())
                return Status(ErrorCode::EInvalidConfig);
            console_path = (root / "helper-console.log").string();
            diagnostic_fd = ::open((root / "transport-events.jsonl").c_str(),
                                   O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
        }
#ifndef KM3_LYS_USB_IDENTITY_TEST
        else if (fake.empty() && !production) {
            // Real tool sessions must retain vendor console output off the TUI.
            // Explicit injected fake/no-log fixtures keep their existing contract.
            return Status(ErrorCode::EInvalidConfig);
        }
#endif
        int sockets[2][2]{{-1, -1}, {-1, -1}};
        for (unsigned i = 0; i < 2; ++i) {
            if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets[i]) != 0) {
                for (auto& pair : sockets)
                    for (int fd : pair)
                        if (fd >= 0)
                            ::close(fd);
                return Status(ErrorCode::EInternal);
            }
        }
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        // Reserve high source descriptors so source fds cannot collide with
        // either destination even when the parent already has many files open.
        for (unsigned i = 0; i < 2; ++i) {
            int moved = ::fcntl(sockets[i][1], F_DUPFD_CLOEXEC, kChildFd + 2);
            if (moved < 0) {
                posix_spawn_file_actions_destroy(&actions);
                for (auto& pair : sockets)
                    for (int fd : pair)
                        if (fd >= 0)
                            ::close(fd);
                return Status(ErrorCode::EInternal);
            }
            ::close(sockets[i][1]);
            sockets[i][1] = moved;
        }
        for (unsigned i = 0; i < 2; ++i) posix_spawn_file_actions_addclose(&actions, sockets[i][0]);
        for (unsigned i = 0; i < 2; ++i) {
            posix_spawn_file_actions_adddup2(&actions, sockets[i][1], kChildFd + static_cast<int>(i));
            posix_spawn_file_actions_addclose(&actions, sockets[i][1]);
        }
        if (!console_path.empty()) {
            // Open in the spawned child: failure makes posix_spawn fail before
            // helper/SDK execution. Never fall back to the curses terminal.
            const int output =
                posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, console_path.c_str(),
                                                 O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
            const int error =
                posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
            if (output != 0 || error != 0) {
                posix_spawn_file_actions_destroy(&actions);
                for (auto& pair : sockets)
                    for (int fd : pair)
                        if (fd >= 0)
                            ::close(fd);
                return Status(ErrorCode::EInternal);
            }
        }
        std::string type = std::to_string(configs[0].device_type),
                    ca = std::to_string(configs[0].channel),
                    cb = std::to_string(configs[1].channel);
        char* argv[] = {executable.data(),
                        const_cast<char*>("--helper"),
                        configs[0].serial.data(),
                        type.data(),
                        ca.data(),
                        cb.data(),
                        fake.data(),
                        configs[0].ownership_directory.data(),
                        logs[0].data(),
                        logs[1].data(),
                        configs[0].capability_source == LysCapabilitySource::UserConfiguredFd2
                            ? const_cast<char*>("--fixed-fd2-port")
                            : nullptr,
                        configs[0].fixed_fd2_physical_port.data(),
                        nullptr};
        // Set only the CHILD mask. The multi-threaded parent's signal handling
        // and process group stay unchanged. Helper main ignores these before
        // unblocking; pending terminal signals cannot kill it in the loader.
        posix_spawnattr_t attributes;
        int rc = posix_spawnattr_init(&attributes);
        const bool attributes_ready = rc == 0;
        sigset_t child_mask;
        if (rc == 0 && ::sigprocmask(SIG_SETMASK, nullptr, &child_mask) != 0)
            rc = errno;
        if (rc == 0) {
            sigaddset(&child_mask, SIGINT);
            sigaddset(&child_mask, SIGTSTP);
            rc = posix_spawnattr_setsigmask(&attributes, &child_mask);
        }
        if (rc == 0)
            rc = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK);
        pid_t spawned = -1;
        char* runtime_argv[] = {executable.data(), const_cast<char*>("--runtime"),
                                scenario.data(), evidence_path.data(), nullptr};
        char* clean_env[] = {const_cast<char*>("PATH=/usr/bin:/bin"),
                             const_cast<char*>("LANG=C"), const_cast<char*>("LC_ALL=C"),
                             const_cast<char*>("LD_BIND_NOW=1"), nullptr};
        if (production && !test_launch) runtime_argv[2] = nullptr;
        if (rc == 0)
            rc = posix_spawn(&spawned, executable.c_str(), &actions, &attributes,
                             production ? runtime_argv : argv, production ? clean_env : environ);
        if (attributes_ready)
            posix_spawnattr_destroy(&attributes);
        pid.store(spawned);
        posix_spawn_file_actions_destroy(&actions);
        for (unsigned i = 0; i < 2; ++i) {
            ::close(sockets[i][1]);
            if (rc != 0)
                ::close(sockets[i][0]);
            else
                fds[i] = sockets[i][0];
        }
        if (rc != 0) {
            pid = -1;
            return Status(ErrorCode::EInternal);
        }
        if (production) {
            Bootstrap init;
            init.generation = generation;
            init.deadline_us = MonotonicUs() + 2000000;
            std::snprintf(init.build_identity, sizeof(init.build_identity), "%s", kBuildIdentity);
            for (unsigned i = 0; i < 2; ++i) init.configs[i] = ToWireConfig(configs[i]);
            if (::send(fds[0], &init, sizeof init, MSG_NOSIGNAL | MSG_DONTWAIT) != ssize_t(sizeof init))
                return Status(ErrorCode::EDeviceOffline);
        }
        return Status::Ok();
    }
public:
    bool production = false, test_launch = false;
    IpcGeneration generation{};
    std::string scenario, evidence_path;
    void CheckOnManager() noexcept {
        const auto child = pid.load();
        if (child <= 0) return;
        siginfo_t info{};
        if (::waitid(P_PID, static_cast<id_t>(child), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == child)
            Fail(ErrorCode::EDeviceOffline);
    }
    void CleanupOnManager() noexcept {
        // No descriptor/PID mutation until every owner guard has returned.
        for (int fd : fds) if (fd >= 0) ::shutdown(fd, SHUT_RDWR);
        const auto child = pid.exchange(-1);
        if (child > 0) {
            (void)::kill(child, SIGKILL);
            reap_pid.store(child);
        }
        Reap();
        for (auto& fd : fds) { if (fd >= 0) ::close(fd); fd = -1; }
    }
private:
    std::string executable, fake;
    std::array<std::string, 2> logs;
    std::shared_ptr<std::atomic<int>> failure;
    std::array<int, 2> fds{{-1, -1}};
    int diagnostic_fd = -1;
    std::atomic<pid_t> pid{-1}, reap_pid{-1};
    std::array<std::atomic<std::uint64_t>, 2> sequences{};
    std::array<TraceCache, 2> trace_cache{};
    std::array<bool, 2> attached{{false, false}};
    std::mutex lifecycle, cleanup;
};
class IsolatedCan final : public ICanDevice {
public:
    IsolatedCan(std::shared_ptr<SharedProcess> process, unsigned slot)
        : process_(std::move(process)), slot_(slot) {}
    ~IsolatedCan() override {
        if (opened_)
            (void)Close();
    }
    const std::string& LogicalName() const noexcept override {
        return process_->configs[slot_].logical;
    }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override {
        return {process_->configs[slot_].mode == LysMode::Fd, 1000000, true, false};
    }
    bool IsOpen() const noexcept override { return opened_; }
    DeviceStatus StatusOf() const override { return {}; }
    Status Open() noexcept override {
        auto s = process_->Open(slot_);
        opened_ = s.ok();
        return s;
    }
    Status Close() noexcept override {
        opened_ = false;
        return process_->Close(slot_);
    }
    Status Send(const CanFrame& f) noexcept override {
        Packet p;
        p.op = Op::Send;
        p.frame = f;
        auto s = process_->Exchange(slot_, p, 10);
        process_->Reap();
        if (s)
            ++stats_.tx_frames;
        else
            ++stats_.tx_errors;
        return s;
    }
    Result<CanFrame> Receive(int timeout_ms) override {
        if (timeout_ms < 0)
            return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
        const auto deadline = MonotonicUs() + static_cast<std::uint64_t>(timeout_ms) * 1000;
        for (;;) {
            Packet p;
            p.op = Op::Receive;
            auto status = process_->Exchange(slot_, p, 10);
            process_->Reap();
            if (status) {
                ++stats_.rx_frames;
                return Result<CanFrame>::Ok(p.frame);
            }
            if (status.code() != ErrorCode::ECommandTimeout || timeout_ms == 0 ||
                MonotonicUs() >= deadline)
                return Result<CanFrame>::Err(status.code());
            // Driver-level wait only. Each child SDK Receive is always waitTime=0;
            // the other axis keeps its own socket and SDK access while we wait.
            SleepUntilMonotonic(MonotonicUs() + 1000);
        }
    }
    Result<LysSdkTiming> Timing() {
        Packet p;
        p.op = Op::Timing;
        auto status = process_->Exchange(slot_, p, 10);
        process_->Reap();
        return status ? Result<LysSdkTiming>::Ok(p.timing)
                      : Result<LysSdkTiming>::Err(status.code());
    }
    TraceHealth CachedTraceHealth() const noexcept { return process_->TraceHealthFor(slot_); }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return stats_; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }

private:
    std::shared_ptr<SharedProcess> process_;
    unsigned slot_;
    bool opened_ = false;
    CanBusStats stats_{};
};
}  // namespace
SharedIsolatedChannels MakeSharedIsolatedCan(std::array<LysConfig, 2> configs,
                                             std::string executable, std::string fake,
                                             std::array<std::string, 2> logs) {
    SharedIsolatedChannels result;
    result.failure = std::make_shared<std::atomic<int>>(0);
    auto process =
        std::make_shared<SharedProcess>(std::move(configs), std::move(executable), std::move(fake),
                                        std::move(logs), result.failure);
    for (unsigned i = 0; i < 2; ++i) result.channels[i] = std::make_unique<IsolatedCan>(process, i);
    return result;
}
Result<LysSdkTiming> ReadIsolatedSdkTiming(ICanDevice& channel) {
    auto* isolated = dynamic_cast<IsolatedCan*>(&channel);
    return isolated ? isolated->Timing() : Result<LysSdkTiming>::Err(ErrorCode::EInvalidRequest);
}
Result<IsolatedTraceHealth> ReadIsolatedTraceHealth(const ICanDevice& channel) noexcept {
    const auto* isolated = dynamic_cast<const IsolatedCan*>(&channel);
    return isolated ? Result<IsolatedTraceHealth>::Ok(isolated->CachedTraceHealth())
                    : Result<IsolatedTraceHealth>::Err(ErrorCode::EInvalidRequest);
}
}  // namespace km3::lift

namespace km3::lift {
struct ModuleIpc::Impl {
    std::shared_ptr<std::atomic<int>> failure = std::make_shared<std::atomic<int>>(0);
    SharedProcess process;
    std::array<std::atomic<bool>, 2> active{};
    enum class Admission { Closed, Admitted, Withdrawn };
    // One modification order makes Withdraw terminal: manager publication can
    // only CAS Closed -> Admitted, never overwrite a completed revocation.
    std::atomic<Admission> admission{Admission::Closed};
    std::atomic<unsigned>* test_owner_barrier = nullptr;
    std::atomic<unsigned>* test_publication_barrier = nullptr;
    Impl(std::array<LysConfig, 2> configs, IpcGeneration g, const IpcTestLaunch* test)
        : process(std::move(configs), test ? test->executable : "", "", {}, failure) {
        process.production = true; process.generation = g; process.test_launch = test != nullptr;
        for (const auto& config : process.configs) if (!FitsWireConfig(config)) process.Fail(ErrorCode::EInvalidConfig);
        if (test) { test_owner_barrier = test->owner_barrier; test_publication_barrier = test->publication_barrier; process.scenario = test->scenario; process.evidence_path = test->evidence_path; }
    }
    bool Enter(unsigned slot) noexcept {
        if (slot > 1 || admission.load(std::memory_order_acquire) != Admission::Admitted || failure->load()) return false;
        bool expected = false;
        if (!active[slot].compare_exchange_strong(expected, true)) return false;
        // Only an explicit C++ test launch can install the deterministic barrier.
        // Production is null; config and environment cannot select this seam.
        if (test_owner_barrier) {
            test_owner_barrier->store(1, std::memory_order_release);
            while (test_owner_barrier->load(std::memory_order_acquire) != 2) std::this_thread::yield();
        }
        if (admission.load(std::memory_order_acquire) != Admission::Admitted || failure->load()) {
            active[slot].store(false, std::memory_order_release); return false;
        }
        return true;
    }
    void Quiesce() {
        auto expected = Admission::Admitted;
        (void)admission.compare_exchange_strong(expected, Admission::Closed,
                                                std::memory_order_acq_rel);
        // Management-only wait; owner uses a single CAS and never waits here.
        while (active[0].load(std::memory_order_acquire) || active[1].load(std::memory_order_acquire))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
};
ModuleIpc::ModuleIpc(std::array<LysConfig, 2> c, IpcGeneration g, const IpcTestLaunch* test)
    : impl_(std::make_unique<Impl>(std::move(c), g, test)) {}
ModuleIpc::~ModuleIpc() = default;
Status ModuleIpc::OpenOnManager() {
    auto s = impl_->process.Open(0);
    if (s) s = impl_->process.Open(1);
    if (s && !impl_->failure->load()) {
        // Only the explicit C++ test launch can hold publication at this point.
        if (impl_->test_publication_barrier) {
            impl_->test_publication_barrier->store(1, std::memory_order_release);
            while (impl_->test_publication_barrier->load(std::memory_order_acquire) != 2)
                std::this_thread::yield();
        }
        auto expected = Impl::Admission::Closed;
        (void)impl_->admission.compare_exchange_strong(expected, Impl::Admission::Admitted,
                                                      std::memory_order_acq_rel);
    }
    return s;
}
Status ModuleIpc::CloseOnManager() {
    impl_->Quiesce();
    Status s(ErrorCode::EDeviceOffline);
    if (!impl_->failure->load()) {
        (void)impl_->process.Close(0);
        s = impl_->process.Close(1);
    }
    impl_->process.CleanupOnManager();
    return s;
}
void ModuleIpc::CheckOnManager() noexcept { impl_->process.CheckOnManager(); }
void ModuleIpc::Withdraw() noexcept {
    impl_->admission.store(Impl::Admission::Withdrawn, std::memory_order_release);
}
void ModuleIpc::Fence(ErrorCode error) noexcept { impl_->process.Fail(error); }
ErrorCode ModuleIpc::Failure() const noexcept { return static_cast<ErrorCode>(impl_->failure->load()); }
const IpcGeneration& ModuleIpc::Generation() const noexcept { return impl_->process.generation; }
IsolatedTraceHealth ModuleIpc::TraceHealth(unsigned slot) const noexcept {
    return slot < 2 ? impl_->process.TraceHealthFor(slot) : IsolatedTraceHealth{};
}
Status ModuleIpc::SendOnOwner(unsigned slot, const CanFrame& frame) noexcept {
    if (!impl_->Enter(slot)) return Status(ErrorCode::EDeviceOffline);
    Packet packet; packet.op = Op::Send; packet.frame = frame;
    auto s = impl_->process.Exchange(slot, packet, 10);
    impl_->active[slot].store(false, std::memory_order_release);
    return s;
}
Result<CanFrame> ModuleIpc::ReceiveOnOwner(unsigned slot) {
    if (!impl_->Enter(slot)) return Result<CanFrame>::Err(ErrorCode::EDeviceOffline);
    Packet packet; packet.op = Op::Receive;
    auto s = impl_->process.Exchange(slot, packet, 10);
    impl_->active[slot].store(false, std::memory_order_release);
    return s ? Result<CanFrame>::Ok(packet.frame) : Result<CanFrame>::Err(s.code());
}
}  // namespace km3::lift
