#include "isolated_can.hpp"
#include "km3/clock.hpp"
#include "lift_bench_c.h"
#include "mock_can.hpp"
#include "p65max_s_driver.hpp"
#include "pmp4010_linear.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <optional>
#include <signal.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// Test-only instrumentation of the SAME Session/Run source. Rename both the
// class and all exports: original scenarios below must still call the real DSO.
// No production hook, mock opcode or alternative motion/protocol implementation.
#define km3_lift_bench_profile_abi_version fixture_lift_bench_profile_abi_version
#define km3_lift_bench_node_id_abi_version fixture_lift_bench_node_id_abi_version
#define km3_lift_bench_trajectory_limit_abi_version fixture_lift_bench_trajectory_limit_abi_version
#define km3_lift_bench_set_profile fixture_lift_bench_set_profile
#define km3_lift_bench_configure_node_id fixture_lift_bench_configure_node_id
#define km3_lift_bench_profile fixture_lift_bench_profile
#define km3_lift_bench_profile_review fixture_lift_bench_profile_review
#define km3_lift_bench_node_id_operation fixture_lift_bench_node_id_operation
#define km3_lift_bench_trajectory_limit fixture_lift_bench_trajectory_limit
#define km3_lift_bench_native_position_abi_version fixture_lift_bench_native_position_abi_version
#define km3_lift_bench_create_native_position fixture_lift_bench_create_native_position
#define km3_lift_bench_native_position fixture_lift_bench_native_position
#define private public
#define Session ConcurrencyProofSession
#define km3_lift_bench_fault_status_abi_version fixture_lift_bench_fault_status_abi_version
#define km3_lift_bench_fault_status fixture_lift_bench_fault_status
#define km3_lift_bench_abi_version fixture_lift_bench_abi_version
#define km3_lift_bench_linear_speed_abi_version fixture_lift_bench_linear_speed_abi_version
#define km3_lift_bench_request_linear_mm_s fixture_lift_bench_request_linear_mm_s
#define km3_lift_bench_create fixture_lift_bench_create
#define km3_lift_bench_request fixture_lift_bench_request
#define km3_lift_bench_execute_both fixture_lift_bench_execute_both
#define km3_lift_bench_stop_all fixture_lift_bench_stop_all
#define km3_lift_bench_invalidate_review fixture_lift_bench_invalidate_review
#define km3_lift_bench_snapshot fixture_lift_bench_snapshot
#define km3_lift_bench_diagnostics fixture_lift_bench_diagnostics
#define km3_lift_bench_motion_state fixture_lift_bench_motion_state
#define km3_lift_bench_zero_operation fixture_lift_bench_zero_operation
#define km3_lift_bench_release_unknown fixture_lift_bench_release_unknown
#define km3_lift_bench_action_result fixture_lift_bench_action_result
#define km3_lift_bench_close fixture_lift_bench_close
#define km3_lift_bench_destroy fixture_lift_bench_destroy
#include "../lift_bench.cpp"
#undef km3_lift_bench_destroy
#undef km3_lift_bench_close
#undef km3_lift_bench_action_result
#undef km3_lift_bench_snapshot
#undef km3_lift_bench_diagnostics
#undef km3_lift_bench_motion_state
#undef km3_lift_bench_zero_operation
#undef km3_lift_bench_release_unknown
#undef km3_lift_bench_invalidate_review
#undef km3_lift_bench_stop_all
#undef km3_lift_bench_execute_both
#undef km3_lift_bench_request
#undef km3_lift_bench_create
#undef km3_lift_bench_fault_status_abi_version
#undef km3_lift_bench_fault_status
#undef km3_lift_bench_abi_version
#undef km3_lift_bench_linear_speed_abi_version
#undef km3_lift_bench_request_linear_mm_s
#undef Session
#undef km3_lift_bench_native_position_abi_version
#undef km3_lift_bench_create_native_position
#undef km3_lift_bench_native_position
#undef private
#undef km3_lift_bench_profile_abi_version
#undef km3_lift_bench_node_id_abi_version
#undef km3_lift_bench_trajectory_limit_abi_version
#undef km3_lift_bench_set_profile
#undef km3_lift_bench_configure_node_id
#undef km3_lift_bench_profile
#undef km3_lift_bench_profile_review
#undef km3_lift_bench_node_id_operation
#undef km3_lift_bench_trajectory_limit

using namespace km3;
namespace {
unsigned checks = 0;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                   \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
Km3LiftSnapshot Snap(void* h, unsigned i) {
    Km3LiftSnapshot s{};
    s.size = sizeof(s);
    CHECK(km3_lift_bench_snapshot(h, i, &s) == 0);
    return s;
}
template <class F>
void Wait(F f, int ms = 3000) {
    const auto end = MonotonicUs() + std::uint64_t(ms) * 1000;
    while (!f() && MonotonicUs() < end) SleepUntilMonotonic(MonotonicUs() + 2000);
    CHECK(f());
}
void Request(void* h, unsigned i, unsigned action, double value = 0, double speed = 1,
             unsigned confirm = 0) {
    Wait([&] { return !Snap(h, i).busy; });
    const auto previous = Snap(h, i).commands_completed;
    CHECK(km3_lift_bench_request(h, i, action, value, speed, confirm) == 0);
    Wait([&] { return Snap(h, i).commands_completed > previous; });
}
std::uint64_t Number(const std::string& line, const char* key) {
    const auto at = line.find(std::string("\"") + key + "\":");
    CHECK(at != std::string::npos);
    return std::stoull(line.substr(at + std::strlen(key) + 3));
}
struct TraceFrame {
    std::uint64_t us;
    bool tx;
    CanFrame frame;
};
std::vector<TraceFrame> Frames(const std::string& path, bool raw = false) {
    std::ifstream input(path);
    CHECK(input.good());
    std::vector<TraceFrame> frames;
    std::string line;
    while (std::getline(input, line)) {
        // A live producer may be midway through the final line; retry on next read.
        if (line.empty() || line.back() != '}')
            continue;
        if (raw && line.find("\"phase\":\"Returned\"") == std::string::npos)
            continue;
        CanFrame f;
        f.id = static_cast<std::uint32_t>(Number(line, "id"));
        f.dlc = static_cast<std::uint8_t>(Number(line, "dlc"));
        f.fd = Number(line, "fd") != 0;
        const auto at = line.find("\"bytes\":\"");
        CHECK(at != std::string::npos && f.dlc <= 64);
        for (unsigned i = 0; i < f.dlc; ++i)
            f.data[i] =
                static_cast<std::uint8_t>(std::stoul(line.substr(at + 9 + 2 * i, 2), nullptr, 16));
        const bool tx = line.find("\"direction\":\"TX\"") != std::string::npos;
        if (tx) {
            CHECK(raw ? Number(line, "sdk_invoked") == 1 && Number(line, "sdk_result") == 1
                      : Number(line, "error") == 0);
        }
        frames.push_back({Number(line, "mono_us"), tx, f});
    }
    return frames;
}
bool Ordinary(const CanFrame& f) {
    // Joint 3's 10-byte slot follows the 2-byte MSGID and two other slots.
    return f.fd && f.dlc == 64 &&
           !std::all_of(f.data.begin() + 22, f.data.begin() + 31, [](auto b) { return b == 0xFF; });
}
std::uint16_t Msgid(const CanFrame& f) {
    return static_cast<std::uint16_t>(f.data[0] | (std::uint16_t{f.data[1]} << 8));
}
std::uint64_t StopPublished(const std::string& operations, std::uint64_t request_us) {
    std::ifstream input(operations);
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '}' && Number(line, "action") == KM3_LIFT_STOP &&
            Number(line, "mono_us") >= request_us) {
            CHECK(Number(line, "result") == 0);
            return Number(line, "mono_us");
        }
    }
    return 0;
}
struct StopEvidence {
    std::uint64_t request_us = 0, return_us = 0, processed_us = 0, hold_tx_us = 0, ack_us = 0,
                  fresh_observed_us = 0;
    std::uint16_t hold_msgid = 0;
};
bool FindHold(const std::string& trace, StopEvidence& stop, double kp = 3, double kd = 1,
              bool raw = false) {
    namespace p65 = drivers::p65max_s;
    const auto frames = Frames(trace, raw);
    const TraceFrame* anchor = nullptr;
    for (const auto& f : frames)
        if (!f.tx && f.us <= stop.processed_us && p65::Decode(3, f.frame))
            anchor = &f;
    CHECK(anchor);
    const auto feedback = p65::Decode(3, anchor->frame).value();
    CHECK(feedback.Enabled() && !feedback.FaultBits());
    const TraceFrame* hold = nullptr;
    for (const auto& f : frames) {
        if (f.tx && f.us >= stop.processed_us && Ordinary(f.frame)) {
            const auto expected =
                p65::Encode(3, Msgid(f.frame), {feedback.position_rad, 0, kp, kd, 0});
            CHECK(expected);
            // Compare the complete production-encoded HOLD, including all slots,
            // positive gains, velocity=0, MSGID and the last observed anchor.
            CHECK(f.frame.data == expected.value().data);
            hold = &f;
            break;
        }
    }
    if (!hold)
        return false;
    stop.hold_tx_us = hold->us;
    stop.hold_msgid = Msgid(hold->frame);
    CHECK(stop.hold_msgid != 0);
    for (const auto& f : frames) {
        if (f.tx || f.us < hold->us)
            continue;
        const auto decoded = p65::Decode(3, f.frame);
        if (decoded && decoded.value().msgid == stop.hold_msgid) {
            CHECK(decoded.value().Enabled() && !decoded.value().FaultBits());
            CHECK(decoded.value().velocity_rad_s == 0);
            stop.ack_us = f.us;
            return true;
        }
    }
    return false;
}
void RecordStop(std::ofstream& output, const char* name, const std::string& trace,
                const StopEvidence& stop, bool direct_controller = false) {
    CHECK(stop.request_us <= stop.return_us && stop.request_us <= stop.processed_us);
    CHECK(stop.processed_us <= stop.hold_tx_us && stop.hold_tx_us <= stop.ack_us);
    CHECK(stop.ack_us <= stop.fresh_observed_us);
    CHECK(stop.processed_us - stop.request_us < 100000);
    CHECK(stop.hold_tx_us - stop.request_us < 30000);
    CHECK(stop.ack_us - stop.request_us < 100000);
    CHECK(stop.fresh_observed_us - stop.request_us < 100000);
    output << "{\"scenario\":\"" << name << "\",\"trace\":\"" << trace
           << "\",\"window_start_us\":" << stop.request_us
           << ",\"window_end_us\":" << stop.fresh_observed_us
           << ",\"request_us\":" << stop.request_us << ",\"request_return_us\":" << stop.return_us
           << ",\"stop_processed_upper_us\":" << stop.processed_us << ",\"processing_clock\":\""
           << (direct_controller ? "Controller_Stop_return" : "Session_operation_publication")
           << "\""
           << ",\"hold_tx_us\":" << stop.hold_tx_us << ",\"hold_msgid\":" << stop.hold_msgid
           << ",\"matching_ack_us\":" << stop.ack_us
           << ",\"fresh_holding_observed_us\":" << stop.fresh_observed_us
           << ",\"hold_tx_latency_us\":" << stop.hold_tx_us - stop.request_us
           << ",\"ack_latency_us\":" << stop.ack_us - stop.request_us
           << ",\"sample_count\":1,\"tx_p50_us\":" << stop.hold_tx_us - stop.request_us
           << ",\"tx_p90_us\":" << stop.hold_tx_us - stop.request_us
           << ",\"tx_p99_us\":" << stop.hold_tx_us - stop.request_us
           << ",\"tx_max_us\":" << stop.hold_tx_us - stop.request_us
           << ",\"tx_policy_us\":30000,\"processing_and_ack_policy_us\":100000"
              ",\"scope\":\"offline measured sample; no realtime or physical brake claim\"}\n";
    output.flush();
    std::printf("stop %s processed=%llu hold_tx=%llu ack=%llu fresh_holding=%llu us msgid=%u\n",
                name, static_cast<unsigned long long>(stop.processed_us - stop.request_us),
                static_cast<unsigned long long>(stop.hold_tx_us - stop.request_us),
                static_cast<unsigned long long>(stop.ack_us - stop.request_us),
                static_cast<unsigned long long>(stop.fresh_observed_us - stop.request_us),
                stop.hold_msgid);
}
StopEvidence StopAxis(void* h, const std::string& directory, bool fixture = false) {
    const auto snapshot = [&] {
        if (!fixture)
            return Snap(h, 1);
        Km3LiftSnapshot s{};
        s.size = sizeof(s);
        CHECK(fixture_lift_bench_snapshot(h, 1, &s) == 0);
        return s;
    };
    const auto previous = snapshot().commands_completed;
    StopEvidence stop;
    stop.request_us = MonotonicUs();
    CHECK((fixture ? fixture_lift_bench_request(h, 1, KM3_LIFT_STOP, 0, 0, 0)
                   : km3_lift_bench_request(h, 1, KM3_LIFT_STOP, 0, 0, 0)) == 0);
    stop.return_us = MonotonicUs();
    Wait(
        [&] {
            stop.processed_us = StopPublished(directory + "/B/operations.jsonl", stop.request_us);
            if (!stop.processed_us || !FindHold(directory + "/B/frames.jsonl", stop))
                return false;
            const auto s = snapshot();
            return s.commands_completed > previous && s.fresh && !s.moving && s.velocity == 0 &&
                   s.enabled && !s.alarm && s.feedback_us >= stop.ack_us;
        },
        100);
    stop.fresh_observed_us = MonotonicUs();
    return stop;
}
struct SdkEntry {
    pid_t pid = -1;
    std::uint64_t us = 0, observed_us = 0;
};
SdkEntry AwaitSdkEntry(const std::string& trace, std::uint64_t launch_us,
                       const std::atomic<int>& result) {
    SdkEntry entry;
    // IsolatedCan's production timeout is only 10ms. Poll the real marker at
    // 100us instead of confusing parent-thread entry with callback entry.
    const auto deadline = launch_us + 100000;
    while (MonotonicUs() < deadline) {
        std::ifstream marker(trace + ".sdk-entered");
        std::string line;
        if (std::getline(marker, line) && line.find(" mono_us=") != std::string::npos) {
            const auto marker_us = std::stoull(line.substr(line.find("mono_us=") + 8));
            // A deliberately retained evidence directory may contain a prior
            // run's marker until this new helper overwrites it.
            if (marker_us >= launch_us) {
                entry.pid = static_cast<pid_t>(std::stol(line.substr(line.find("pid=") + 4)));
                entry.us = marker_us;
                entry.observed_us = MonotonicUs();
                break;
            }
        }
        SleepUntilMonotonic(MonotonicUs() + 100);
    }
    CHECK(entry.us >= launch_us && entry.us <= entry.observed_us);
    CHECK(entry.pid > 0 && entry.pid != ::getpid());
    CHECK(::kill(entry.pid, 0) == 0);
    CHECK(::waitpid(entry.pid, nullptr, WNOHANG) == 0);  // our live child, not stale PID
    CHECK(result.load() == -1);  // actual injected SDK invocation has not returned
    // Trace publication is asynchronous. The SDK-entry marker proves entry;
    // allow the independent writer to publish Attempt while preserving the
    // live-child/no-Returned/pending-Send barrier before requesting B stop.
    bool attempt = false;
    const auto trace_deadline = entry.us + 8000;
    do {
        std::ifstream trace_input(trace);
        std::string line;
        while (std::getline(trace_input, line)) {
            if (line.find("\"direction\":\"TX\"") == std::string::npos ||
                Number(line, "mono_us") < launch_us)
                continue;
            CHECK(line.find("\"phase\":\"Returned\"") == std::string::npos);
            attempt = attempt || line.find("\"phase\":\"Attempt\"") != std::string::npos;
        }
        if (!attempt)
            SleepUntilMonotonic(MonotonicUs() + 100);
    } while (!attempt && result.load() == -1 && MonotonicUs() < trace_deadline);
    CHECK(::kill(entry.pid, 0) == 0);
    CHECK(result.load() == -1);
    CHECK(attempt);
    return entry;
}
void LogDirectory(Km3LiftConfig& config, const std::string& directory) {
    CHECK(directory.size() < sizeof(config.log_dir));
    std::strcpy(config.log_dir, directory.c_str());
}
// A test-only decorator around the original mock peer. The production PMP
// transport/driver/Session worker blocks in its real SDO Send call. Instrument
// entry before the wait, unlike LoggedCan's TX record after Send returns.
class SdoBarrierCan final : public ICanDevice {
public:
    SdoBarrierCan(std::unique_ptr<ICanDevice> peer, const std::string& path)
        : peer_(std::move(peer)), log_(path) {}
    const std::string& LogicalName() const noexcept override { return peer_->LogicalName(); }
    CanBackend Backend() const noexcept override { return peer_->Backend(); }
    CanCapabilities Capabilities() const override { return peer_->Capabilities(); }
    Status Open() noexcept override { return peer_->Open(); }
    Status Close() noexcept override { return peer_->Close(); }
    bool IsOpen() const noexcept override { return peer_->IsOpen(); }
    DeviceStatus StatusOf() const override { return peer_->StatusOf(); }
    Status Send(const CanFrame& f) noexcept override {
        if (armed.exchange(false)) {
            valid_sdo = f.id == 0x601 && f.dlc == 8 && f.data[0] == 0x40;
            const auto entered = MonotonicUs();
            log_ << "{\"event\":\"SDO_Send_entered\",\"mono_us\":" << entered
                 << ",\"pid\":" << ::getpid() << ",\"id\":" << f.id
                 << ",\"index\":" << (unsigned(f.data[1]) | (unsigned(f.data[2]) << 8))
                 << ",\"wait_us\":150000}\n";
            log_.flush();
            entered_us.store(entered);
            SleepUntilMonotonic(entered + 150000);
            const auto result = peer_->Send(f);
            const auto returned = MonotonicUs();
            log_ << "{\"event\":\"SDO_Send_returned\",\"mono_us\":" << returned << "}\n";
            log_.flush();
            returned_us.store(returned);
            return result;
        }
        return peer_->Send(f);
    }
    Result<CanFrame> Receive(int timeout) override { return peer_->Receive(timeout); }
    Status SetFilters(const std::vector<CanFilter>& f) override { return peer_->SetFilters(f); }
    CanBusStats Stats() const override { return peer_->Stats(); }
    Status RecoverFromBusOff() override { return peer_->RecoverFromBusOff(); }
    std::atomic<bool> armed{false};
    std::atomic<bool> valid_sdo{false};
    std::atomic<std::uint64_t> entered_us{0}, returned_us{0};

private:
    std::unique_ptr<ICanDevice> peer_;
    std::ofstream log_;
};
void Metrics(std::ofstream& output, const std::string& name, const std::string& file,
             std::uint64_t start, std::uint64_t end, bool raw);
void SdoOverlap(Km3LiftConfig config, const std::string& directory, std::ofstream& stops,
                std::ofstream& metrics, const std::string& helper = {}) {
    // These are independent emulated cards, not retries of the timed-out peer
    // in main. Keep their strict-mode fixture identities distinct; never reset
    // the shared production target quarantine to reuse a test peer.
    std::strcpy(config.serial, helper.empty() ? "SDO-OVERLAP-MOCK" : "SDO-OVERLAP-HELPER");
    LogDirectory(config, directory);
    auto* session =
        static_cast<lift_bench::ConcurrencyProofSession*>(fixture_lift_bench_create(&config));
    CHECK(session);
    auto snapshot = [&](unsigned i) {
        Km3LiftSnapshot s{};
        s.size = sizeof(s);
        CHECK(fixture_lift_bench_snapshot(session, i, &s) == 0);
        return s;
    };
    Wait([&] { return snapshot(0).fresh && snapshot(1).fresh; });
    auto& a = session->axes_[0];
    // Install instrumentation only while this mock worker is joined. Its exit
    // quick-stops the peer, so use a fresh original MockCan/LinearSession rather
    // than inventing a production recovery from that changed CiA402 state.
    a.quit = true;
    a.worker.join();
    std::unique_ptr<ICanDevice> peer;
    if (helper.empty()) {
        peer = std::make_unique<lift_bench::MockCan>(false, 1);
    } else {
        auto& b = session->axes_[1];
        b.quit = true;
        b.worker.join();
        std::array<LysConfig, 2> configs;
        for (unsigned i = 0; i < 2; ++i) {
            configs[i].serial = "FAKE-SHARED";
            configs[i].device_type = 41;
            configs[i].channel = i ? 0 : 1;
            configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
        }
        auto shared = lift_bench::MakeSharedIsolatedCan(
            configs, helper, "dual",
            {directory + "/A/raw-sdk.jsonl", directory + "/B/raw-sdk.jsonl"});
        session->shared_failure_ = shared.failure;
        peer = std::move(shared.channels[0]);
        b.can->can_ = std::move(shared.channels[1]);
        drivers::p65max_s::Config pc;
        pc.lift.present = true;
        pc.lift.direction = 1;
        pc.lift.reduction_ratio = 1;
        pc.lift.deg = {true, config.min_deg, config.max_deg, .1};
        pc.kp = config.kp;
        pc.kd = config.kd;
        pc.max_speed_rad_s = config.max_speed_rad_s;
        pc.torque_limit_nm = config.torque_limit_nm;
        b.rotary = std::make_unique<drivers::p65max_s::Controller>(*b.can, pc);
        {
            std::lock_guard<std::mutex> lock(b.mutex);
            b.snapshot = {};
            b.snapshot.size = sizeof(Km3LiftSnapshot);
        }
        b.quit = false;
        b.worker = std::thread([&] { session->Run(1); });
    }
    auto barrier =
        std::make_unique<SdoBarrierCan>(std::move(peer), directory + "/sdo-barrier.jsonl");
    auto* observed = barrier.get();
    a.can->can_ = std::move(barrier);
    const auto linear_config = a.linear->Config();
    a.linear = std::make_unique<pmp4010::LinearSession>(*a.can, linear_config);
    {
        std::lock_guard<std::mutex> lock(a.mutex);
        a.snapshot.fresh = 0;
        a.snapshot.feedback_us = 0;
    }
    a.quit = false;
    a.worker = std::thread([&] { session->Run(0); });
    Wait([&] { return snapshot(0).fresh && snapshot(1).fresh; });
    auto request = [&](unsigned i, unsigned action, double value = 0, double speed = 1) {
        Wait([&] { return !snapshot(i).busy; });
        const auto completed = snapshot(i).commands_completed;
        CHECK(fixture_lift_bench_request(session, i, action, value, speed, 0) == 0);
        Wait([&] { return snapshot(i).commands_completed > completed; });
        CHECK(!snapshot(i).alarm);
    };
    request(0, KM3_LIFT_ENABLE);
    request(1, KM3_LIFT_ENABLE);
    Wait([&] { return snapshot(0).enabled && snapshot(1).enabled; });
    request(0, KM3_LIFT_REVIEW_RELATIVE, 2, 3);
    request(1, KM3_LIFT_REVIEW_RELATIVE, 10, 1);
    CHECK(fixture_lift_bench_execute_both(session) == 0);
    Wait([&] { return snapshot(0).moving && snapshot(1).position > 9; });
    const auto arm_us = MonotonicUs();
    observed->armed = true;
    Wait([&] { return observed->entered_us.load() != 0; });
    CHECK(observed->valid_sdo);
    CHECK(observed->entered_us >= arm_us && observed->returned_us == 0);
    CHECK(snapshot(1).enabled && snapshot(1).position > 9 && !snapshot(1).alarm);
    const auto stopped = StopAxis(session, directory, true);
    CHECK(observed->entered_us < stopped.request_us);
    CHECK(observed->returned_us == 0);  // ACK and fresh HOLD while A is STILL blocked
    RecordStop(stops, "A_entered_SDO_wait_B_independent_stop", directory + "/B/frames.jsonl",
               stopped);
    Wait([&] { return observed->returned_us.load() != 0 && snapshot(0).alarm; });
    CHECK(observed->returned_us - observed->entered_us >= 150000);
    CHECK(observed->returned_us > stopped.fresh_observed_us);
    CHECK(snapshot(0).fault && snapshot(0).alarm);
    CHECK(snapshot(1).enabled && !snapshot(1).moving && !snapshot(1).alarm);
    CHECK(fixture_lift_bench_close(session) != 0);
    const auto entered_us = observed->entered_us.load();
    const auto returned_us = observed->returned_us.load();
    stops << "{\"scenario\":\"A_entered_SDO_wait_B_independent_stop_barrier\",\"trace\":\""
          << directory << "/sdo-barrier.jsonl\",\"SDO_entered_us\":" << entered_us
          << ",\"SDO_returned_us\":" << returned_us
          << ",\"B_fresh_holding_observed_us\":" << stopped.fresh_observed_us
          << ",\"SDO_call_not_returned_at_HOLD_ACK\":true}\n";
    stops.flush();
    fixture_lift_bench_destroy(session);
    Metrics(metrics, "A_SDO_call_blocked_B_move_to_HOLD", directory + "/B/frames.jsonl", entered_us,
            returned_us, false);
}
void Metrics(std::ofstream& output, const std::string& name, const std::string& file,
             std::uint64_t start, std::uint64_t end, bool raw = false) {
    std::ifstream input(file);
    std::vector<std::uint64_t> timestamps, intervals;
    std::string line;
    while (std::getline(input, line)) {
        if (line.find("\"direction\":\"TX\"") == std::string::npos)
            continue;
        if (raw && line.find("\"phase\":\"Returned\"") == std::string::npos)
            continue;
        const auto b = line.find("\"bytes\":\"");
        if (b == std::string::npos)
            continue;
        const auto data = line.substr(b + 9, 128);
        if (data.size() < 64 || data.substr(44, 18) == "ffffffffffffffffff")
            continue;  // FC/FD/EF excluded
        const auto key = line.find("\"mono_us\":");
        const auto us = std::stoull(line.substr(key + 10));
        if (us >= start && us <= end)
            timestamps.push_back(us);
    }
    CHECK(timestamps.size() > 10);
    for (std::size_t i = 1; i < timestamps.size(); ++i)
        intervals.push_back(timestamps[i] - timestamps[i - 1]);
    std::sort(intervals.begin(), intervals.end());
    auto q = [&](double p) {
        return intervals[static_cast<std::size_t>(std::ceil(p * intervals.size())) - 1];
    };
    const auto maximum = intervals.back();
    std::printf("cadence %s start=%llu end=%llu count=%zu p50=%llu p90=%llu p99=%llu max=%llu "
                "policy_max=30000 us\n",
                name.c_str(), static_cast<unsigned long long>(start),
                static_cast<unsigned long long>(end), intervals.size(),
                static_cast<unsigned long long>(q(.5)), static_cast<unsigned long long>(q(.9)),
                static_cast<unsigned long long>(q(.99)), static_cast<unsigned long long>(maximum));
    output << "{\"scenario\":\"" << name << "\",\"trace\":\"" << file
           << "\",\"window_start_us\":" << start << ",\"window_end_us\":" << end
           << ",\"interval_count\":" << intervals.size() << ",\"p50_us\":" << q(.5)
           << ",\"p90_us\":" << q(.9) << ",\"p99_us\":" << q(.99) << ",\"max_us\":" << maximum
           << ",\"policy_max_us\":30000,\"startup_specials_excluded\":true}\n";
    output.flush();
    CHECK(maximum <= 30000);
}
}  // namespace
void QuarantinePublishAdmission(Km3LiftConfig config, const std::string& evidence) {
    const auto directory = evidence + "/quarantine-publish";
    LogDirectory(config, directory);
    std::strcpy(config.serial, "QUARANTINE-PUBLISH");
    lift_bench::ConcurrencyProofSession session(config);
    session.Shutdown();
    auto& axis = session.axes_[0];
    auto& snapshot = const_cast<pmp4010::LinearSnapshot&>(axis.linear->Snapshot());
    snapshot.quarantined = true;
    session.Publish(axis, Status::Ok());
    CHECK(lift_bench::IsLiftTargetQuarantined(session.target_key_, config.node_a));
    const auto bytes_before = std::filesystem::file_size(directory + "/A/frames.jsonl");
    CHECK(km3_lift_bench_create(&config) == nullptr);
    CHECK(km3_lift_bench_create(&config) == nullptr);
    CHECK(std::filesystem::file_size(directory + "/A/frames.jsonl") == bytes_before);
    Km3LiftDiscoveryConfig discovery_config{};
    discovery_config.size = sizeof(discovery_config);
    discovery_config.abi_version = KM3_LIFT_DISCOVERY_ABI;
    discovery_config.transport = config;
    discovery_config.node_timeout_ms = 1;
    discovery_config.passive_ms = 10;
    void* discovery = km3_lift_discovery_create(&discovery_config);
    CHECK(discovery);
    Km3LiftDiscoverySnapshot result{};
    result.size = sizeof(result);
    result.abi_version = KM3_LIFT_DISCOVERY_ABI;
    Wait([&] {
        CHECK(km3_lift_discovery_poll(discovery, &result) == 0);
        return result.resources_closed;
    });
    CHECK(result.nodes[config.node_a - 1].state == KM3_LIFT_DISCOVERY_QUARANTINED);
    CHECK(result.a_candidates == 0);
    const auto frames = Frames(directory + "/discovery/A/frames.jsonl");
    for (const auto& frame : frames) CHECK(!frame.tx || frame.frame.id != 0x600u + config.node_a);
    km3_lift_discovery_destroy(discovery);
}
class CaptureFloodCan final : public ICanDevice {
public:
    explicit CaptureFloodCan(std::uint8_t joint) : joint_(joint) {}
    std::vector<CanFrame> sent;
    std::deque<CanFrame> received;
    const std::string& LogicalName() const noexcept override { return name_; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {true, 1000000, true, false}; }
    Status Open() noexcept override { return Status::Ok(); }
    Status Close() noexcept override { return Status::Ok(); }
    bool IsOpen() const noexcept override { return true; }
    DeviceStatus StatusOf() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    CanBusStats Stats() const override {
        CanBusStats s;
        s.tx_frames = sent.size();
        return s;
    }
    Status Send(const CanFrame& frame) noexcept override {
        sent.push_back(frame);
        const auto* slot = frame.data.data() + 2 + 10 * (joint_ - 1);
        if (slot[0] == 0xFF && slot[9] == 0xFD) {
            CanFrame f;
            f.id = joint_;
            f.fd = true;
            f.dlc = 12;
            f.data[3] = f.data[5] = f.data[7] = 0x80;
            f.data[8] = 65;
            f.data[10] = 48;
            // Fill exactly the bounded RX budget: disabled state is fresh, FC
            // is queued, but the unobserved-empty queue still forbids its send.
            for (unsigned i = 0; i < 32; ++i) received.push_back(f);
        }
        return Status::Ok();
    }
    Result<CanFrame> Receive(int) override {
        if (received.empty())
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        auto f = received.front();
        received.pop_front();
        return Result<CanFrame>::Ok(f);
    }

private:
    std::uint8_t joint_;
    std::string name_ = "capture-flood-fake";
};
// Emulates the field's FD reply retaining the last normal MSGID. No controller
// logic is copied: the real Session::Run owns the peer and automatic fault Stop.
class OldDisableReplyCan final : public ICanDevice {
public:
    explicit OldDisableReplyCan(std::uint8_t joint, bool observe_enable = false,
                                bool quantized_velocity = false)
        : peer_(true, joint), joint_(joint), observe_enable_(observe_enable),
          quantized_velocity_(quantized_velocity) {}
    const std::string& LogicalName() const noexcept override { return peer_.LogicalName(); }
    CanBackend Backend() const noexcept override { return peer_.Backend(); }
    CanCapabilities Capabilities() const override { return peer_.Capabilities(); }
    Status Open() noexcept override { return peer_.Open(); }
    Status Close() noexcept override { return peer_.Close(); }
    bool IsOpen() const noexcept override { return peer_.IsOpen(); }
    DeviceStatus StatusOf() const override { return peer_.StatusOf(); }
    Status SetFilters(const std::vector<CanFilter>& f) override { return peer_.SetFilters(f); }
    CanBusStats Stats() const override { return peer_.Stats(); }
    Status RecoverFromBusOff() override { return peer_.RecoverFromBusOff(); }
    Status Send(const CanFrame& f) noexcept override {
        const auto* slot = f.data.data() + 2 + 10 * (joint_ - 1);
        const bool special = slot[0] == 0xFF && slot[8] == 0xFF;
        if (special && slot[9] == 0xFC && observe_enable_)
            enable_reply_ = true;
        if (special && slot[9] == 0xFD) {
            disabled_ = true;
            ++fd;
        } else if (disabled_) {
            ++after_fd;
        } else if (!special) {
            last_normal_ = f.data[0] | (std::uint16_t(f.data[1]) << 8);
            ++normal;
        }
        return peer_.Send(f);
    }
    Result<CanFrame> Receive(int t) override {
        auto r = peer_.Receive(t);
        if (r && enable_reply_) {
            r.value().data[0] = r.value().data[1] = 0;
            enable_reply_ = false;
        }
        if (r && disabled_) {
            r.value().data[0] = static_cast<std::uint8_t>(last_normal_);
            r.value().data[1] = static_cast<std::uint8_t>(last_normal_ >> 8);
        }
        if (r && quantized_velocity_) {
            r.value().data[4] = 0xFF;
            r.value().data[5] = 0x7F;
        }
        return r;
    }
    std::atomic<unsigned> fd{0}, after_fd{0}, normal{0};

private:
    lift_bench::MockCan peer_;
    std::uint8_t joint_;
    std::uint16_t last_normal_ = 0;
    bool disabled_ = false;
    bool observe_enable_ = false, enable_reply_ = false;
    bool quantized_velocity_ = false;
};
void QuantizedExitProof(Km3LiftConfig config, const std::string& evidence) {
    CHECK(sizeof(Km3LiftMotionState) == 96 && sizeof(Km3LiftConfig) == 1704 &&
          sizeof(Km3LiftSnapshot) == 200 && sizeof(Km3LiftDiagnostics) == 120);
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        const auto directory = evidence + "/quantized-exit-" + std::to_string(scenario);
        LogDirectory(config, directory);
        lift_bench::ConcurrencyProofSession session(config);
        session.Shutdown();
        auto& axis = session.axes_[1];
        auto options = axis.rotary->Configuration();
        options.feedback_speed_guard_enabled = scenario == 3;  // Log true as actual State too.
        axis.rotary.reset();
        auto peer = std::make_unique<OldDisableReplyCan>(config.joint_b, true, true);
        auto* spy = peer.get();
        axis.can = std::make_unique<lift_bench::LoggedCan>(std::move(peer), directory + "/B", "");
        axis.rotary = std::make_unique<drivers::p65max_s::Controller>(*axis.can, options);
        axis.snapshot = {};
        axis.snapshot.size = sizeof(Km3LiftSnapshot);
        for (unsigned i = 0; i < 2; ++i) {
            session.axes_[i].stop = false;
            session.axes_[i].quit = false;
            session.axes_[i].worker = std::thread([&, i] { session.Run(i); });
        }
        auto snapshot = [&](unsigned i = 1) {
            Km3LiftSnapshot s{};
            s.size = sizeof(s);
            CHECK(session.Snapshot(i, &s) == 0);
            return s;
        };
        auto motion = [&](unsigned i = 1) {
            Km3LiftMotionState m{};
            m.size = sizeof(m);
            m.abi_version = KM3_LIFT_MOTION_ABI;
            CHECK(session.MotionState(i, &m) == 0);
            return m;
        };
        auto invalid = motion();
        --invalid.size;
        const auto before = invalid;
        CHECK(session.MotionState(1, &invalid) == 1001);
        CHECK(std::memcmp(&invalid, &before, sizeof(invalid)) == 0);
        invalid = motion();
        ++invalid.abi_version;
        const auto bad_version = invalid;
        CHECK(session.MotionState(1, &invalid) == 1001);
        CHECK(std::memcmp(&invalid, &bad_version, sizeof(invalid)) == 0);
        CHECK(session.MotionState(2, &invalid) == 1001);
        CHECK(fixture_lift_bench_motion_state(nullptr, 1, &invalid) == 1001);
        CHECK(fixture_lift_bench_release_unknown(nullptr, 2) == 1001);
        CHECK(!motion(0).applicable && !motion(0).trajectory_active);
        Wait([&] { return snapshot().fresh && snapshot(0).fresh; });
        CHECK(session.ReleaseUnknown(2) == 2005);  // No closing admission.
        CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE, 0, 0, 0}) == 0);
        Wait([&] { return snapshot().enabled && motion().stationary_observed; });
        const auto stable = motion();
        CHECK(stable.stable_window_us == 400000 && stable.feedback_motion &&
              stable.feedback_near_zero && !stable.trajectory_active);
        CHECK(!snapshot().moving && snapshot().velocity < -0.11 && snapshot().velocity > -0.12);
        if (scenario == 2) {
            CHECK(session.Close() == 2002);
            Wait([&] { return !snapshot().busy && !snapshot(0).busy; });
            CHECK(!motion().resource_release_eligible);
            CHECK(session.ReleaseUnknown(2) == 2002);  // Enabled HOLD without FD is retained.
            CHECK(snapshot().enabled && spy->fd == 0);
        }
        CHECK(session.RequestAxis(1, {KM3_LIFT_DISABLE, 2, 0, 0}) == 0);
        Wait([&] { return !snapshot().enabled && motion().disabled_exit_observed; });
        const auto disabled = motion();
        CHECK(disabled.disabled_exit_expires_us - disabled.disabled_exit_mono_us == 400000);
        const auto tx = snapshot().tx_count;
        if (scenario == 0) {
            // FD has no periodic feedback. A bounded sealed observation permits
            // immediate resource close after the ordinary freshness has expired.
            SleepUntilMonotonic(disabled.disabled_exit_mono_us + 150000);
            CHECK(!snapshot().fresh && !motion().stationary_observed);
            CHECK(motion().disabled_exit_observed);
            CHECK(session.Close() == 2002);
            Wait([&] { return session.Close() == 0; });
            CHECK(motion().resources_closed && !motion().resource_release_unknown);
        } else {
            SleepUntilMonotonic(disabled.disabled_exit_expires_us + 10000);
            CHECK(!motion().disabled_exit_observed && !snapshot().fresh);
            if (scenario != 2)
                CHECK(session.Close() == 2002);
            Wait([&] { return !snapshot().busy && !snapshot(0).busy; });
            CHECK(session.Close() == 2004);
            CHECK(session.ReleaseUnknown(1) == 2005);
            CHECK(motion().resource_release_eligible);
            // Read-only concurrent cache copies cannot admit IO or erase Unknown.
            std::atomic<unsigned> failed{0};
            std::vector<std::thread> readers;
            for (unsigned i = 0; i < 4; ++i)
                readers.emplace_back([&] {
                    for (unsigned n = 0; n < 1000; ++n) {
                        Km3LiftMotionState m{};
                        m.size = sizeof(m);
                        m.abi_version = 1;
                        if (session.MotionState(1, &m) || !m.resource_release_eligible ||
                            m.resources_closed || m.resource_release_unknown)
                            ++failed;
                    }
                });
            for (auto& reader : readers) reader.join();
            CHECK(failed == 0 && snapshot().tx_count == tx);
            Wait([&] { return session.ReleaseUnknown(2) == 0; });
            CHECK(motion().resources_closed && motion().resource_release_unknown);
            CHECK(session.Close() == 2004);  // Resource release is never Close success.
            CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE, 0, 0, 0}) == 2001);
            const auto retained = axis.rotary->Snapshot(MonotonicUs());
            CHECK(retained.feedback_speed_guard_enabled == options.feedback_speed_guard_enabled);
            CHECK(std::isfinite(retained.feedback.velocity_rad_s) &&
                  retained.feedback.velocity_rad_s != 0);
            for (const char* name : {"A", "B"}) {
                std::ifstream operations(directory + "/" + name + "/operations.jsonl");
                std::string line;
                unsigned events = 0;
                while (std::getline(operations, line)) {
                    if (line.find("\"event\":\"resource_release_unknown\"") == std::string::npos)
                        continue;
                    ++events;
                    if (name[0] == 'B') {
                        const std::string policy =
                            std::string("\"feedback_speed_guard_enabled\":") +
                            (retained.feedback_speed_guard_enabled ? "true" : "false");
                        CHECK(line.find(policy) != std::string::npos);
                        const std::string key = "\"feedback_velocity_rad_s\":";
                        const auto offset = line.find(key);
                        CHECK(offset != std::string::npos);
                        const auto logged = std::stod(line.substr(offset + key.size()));
                        CHECK(std::isfinite(logged) &&
                              std::abs(logged - retained.feedback.velocity_rad_s) < 1e-8);
                    } else {
                        CHECK(line.find("feedback_speed_guard_enabled") == std::string::npos);
                        CHECK(line.find("feedback_velocity_rad_s") == std::string::npos);
                    }
                }
                CHECK(events == 1);
            }
        }
        CHECK(spy->fd == 1 && spy->after_fd == 0 && snapshot().tx_count == tx);
        Km3LiftDiagnostics d{};
        d.size = sizeof(d);
        d.abi_version = 1;
        CHECK(session.Diagnostics(1, &d) == 0 && d.special_phase == 4 && d.disable_admitted);
        CHECK(session.ReleaseUnknown(1) == 2005);
    }
    std::puts("motion ABI1: raw 7fff preserved, 400ms matched position stability, bounded FD "
              "close, stale explicit unknown release, 12000 concurrent cache reads, no post-FD TX, "
              "release event retains actual false/true speed guard and finite raw velocity");
}
void ReleaseWithConcurrentDsoQueries(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/release-dso-concurrent-queries");
    auto* h = km3_lift_bench_create(&config);
    CHECK(h);
    Wait([&] { return Snap(h, 0).fresh && Snap(h, 1).fresh; });
    Request(h, 1, KM3_LIFT_ENABLE);
    Wait([&] { return Snap(h, 1).enabled; });
    Request(h, 1, KM3_LIFT_DISABLE, 0, 0, 2);
    Wait([&] { return !Snap(h, 1).enabled; });
    CHECK(km3_lift_bench_close(h) == 2002);
    Wait([&] { return !Snap(h, 0).busy && !Snap(h, 1).busy; });
    // This real-DSO mock synthesizes MID0 periodically, unlike the documented
    // hardware. The separate injected peer proves stale feedback; here we only
    // select the explicit unknown resource-release operation after close latches.
    const auto tx = Snap(h, 1).tx_count;
    std::atomic<bool> start{false};
    std::atomic<unsigned> failed{0}, copied{0};
    std::atomic<int> released{2002};
    std::vector<std::thread> readers;
    for (unsigned i = 0; i < 4; ++i)
        readers.emplace_back([&] {
            while (!start.load()) std::this_thread::yield();
            for (unsigned n = 0; n < 1000; ++n) {
                Km3LiftMotionState m{};
                m.size = sizeof(m);
                m.abi_version = KM3_LIFT_MOTION_ABI;
                Km3LiftDiagnostics d{};
                d.size = sizeof(d);
                d.abi_version = KM3_LIFT_DIAGNOSTICS_ABI;
                Km3LiftSnapshot s{};
                s.size = sizeof(s);
                if (km3_lift_bench_motion_state(h, 1, &m) || km3_lift_bench_diagnostics(h, 1, &d) ||
                    km3_lift_bench_snapshot(h, 1, &s) || s.tx_count != tx ||
                    (m.resources_closed && !m.resource_release_unknown))
                    ++failed;
                ++copied;
            }
        });
    // Mutators are deliberately serialized on one thread, like the UI's release
    // task. Cache readers continue while native release crosses owner/join boundaries.
    std::thread releaser([&] {
        while (!start.load()) std::this_thread::yield();
        const auto deadline = MonotonicUs() + 3000000;
        int result = 2002;
        while (result == 2002 && MonotonicUs() < deadline) {
            result = km3_lift_bench_release_unknown(h, 2);
            if (result == 2002)
                SleepUntilMonotonic(MonotonicUs() + 1000);
        }
        released = result;
    });
    start = true;
    for (auto& reader : readers) reader.join();
    releaser.join();
    CHECK(released == 0 && failed == 0 && copied == 4000);
    Km3LiftMotionState m{};
    m.size = sizeof(m);
    m.abi_version = KM3_LIFT_MOTION_ABI;
    CHECK(km3_lift_bench_motion_state(h, 1, &m) == 0 && m.resources_closed &&
          m.resource_release_unknown);
    CHECK(km3_lift_bench_close(h) == 2004);
    km3_lift_bench_destroy(h);  // All readers and the sole mutator have joined.
    std::puts("real DSO release: 4000 concurrent snapshot/diagnostics/motion cache copies; "
              "serialized mutator, joined resources, no post-FD TX");
}
void DisablePriorityInProductionRun(Km3LiftConfig config, const std::string& evidence) {
    const auto directory = evidence + "/disable-priority";
    LogDirectory(config, directory);
    lift_bench::ConcurrencyProofSession session(config);
    session.Shutdown();
    auto& axis = session.axes_[1];
    auto options = axis.rotary->Configuration();
    // Retain the original strict-mode timeout regression explicitly.
    options.special_reply_policy = drivers::p65max_s::SpecialReplyPolicy::Strict;
    axis.rotary.reset();
    auto peer = std::make_unique<OldDisableReplyCan>(config.joint_b);
    auto* spy = peer.get();
    axis.can = std::make_unique<lift_bench::LoggedCan>(std::move(peer), directory + "/B", "");
    axis.rotary = std::make_unique<drivers::p65max_s::Controller>(*axis.can, options);
    axis.stop = false;
    axis.quit = false;
    axis.snapshot = {};
    axis.snapshot.size = sizeof(Km3LiftSnapshot);
    axis.worker = std::thread([&] { session.Run(1); });
    auto snapshot = [&] {
        Km3LiftSnapshot s{};
        s.size = sizeof(s);
        CHECK(session.Snapshot(1, &s) == 0);
        return s;
    };
    Wait([&] { return snapshot().fresh; });
    CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE, 0, 0, 0}) == 0);
    Wait([&] { return snapshot().enabled && spy->normal >= 2; });
    CHECK(session.RequestAxis(1, {KM3_LIFT_DISABLE, 2, 0, 0}) == 0);
    Wait([&] { return snapshot().fault && snapshot().error == 2004; });
    // Wait beyond the old freshness window while the actual Run fault callback
    // executes. Only the one explicit FD may be sent; no FC or HOLD resurrection.
    const auto end = MonotonicUs() + 120000;
    while (MonotonicUs() < end) SleepUntilMonotonic(MonotonicUs() + 2000);
    CHECK(spy->fd == 1 && spy->after_fd == 0);
    CHECK(snapshot().enabled && !snapshot().fresh && snapshot().alarm);
    CHECK(session.RequestAxis(1, {KM3_LIFT_STOP, 0, 0, 0}) == 0);
    Wait([&] { return !snapshot().busy; });
    CHECK(session.RequestAxis(1, {KM3_LIFT_STOP, 0, 0, 0}) == 0);
    Wait([&] { return !snapshot().busy; });
    CHECK(spy->after_fd == 0);
    session.Shutdown();
    CHECK(spy->after_fd == 0);  // Destructor fallback Stop is also unable to revive HOLD.
}
void DiagnosticsObservationProof(Km3LiftConfig config, const std::string& evidence) {
    const auto directory = evidence + "/diagnostics-observation";
    LogDirectory(config, directory);
    lift_bench::ConcurrencyProofSession session(config);
    session.Shutdown();
    auto& axis = session.axes_[1];
    const auto options = axis.rotary->Configuration();
    axis.rotary.reset();
    auto peer = std::make_unique<OldDisableReplyCan>(config.joint_b, true);
    auto* spy = peer.get();
    axis.can = std::make_unique<lift_bench::LoggedCan>(std::move(peer), directory + "/B", "");
    axis.rotary = std::make_unique<drivers::p65max_s::Controller>(*axis.can, options);
    axis.stop = false;
    axis.quit = false;
    axis.snapshot = {};
    axis.snapshot.size = sizeof(Km3LiftSnapshot);
    auto diagnostic = [&] {
        Km3LiftDiagnostics d{};
        d.size = sizeof(d);
        d.abi_version = KM3_LIFT_DIAGNOSTICS_ABI;
        CHECK(session.Diagnostics(1, &d) == 0);
        return d;
    };
    Km3LiftDiagnostics out{};
    out.size = sizeof(out);
    out.abi_version = KM3_LIFT_DIAGNOSTICS_ABI;
    CHECK(km3_lift_bench_diagnostics(nullptr, 1, &out) == 1001);
    CHECK(session.Diagnostics(2, &out) == 1001);
    CHECK(session.Diagnostics(1, nullptr) == 1001);
    for (unsigned bad = 0; bad < 3; ++bad) {
        auto invalid = out;
        if (bad == 0)
            --invalid.size;
        if (bad == 1)
            ++invalid.size;
        if (bad == 2)
            ++invalid.abi_version;
        const auto before = invalid;
        CHECK(session.Diagnostics(1, &invalid) == 1001);
        CHECK(std::memcmp(&before, &invalid, sizeof(invalid)) == 0);
    }
    CHECK(session.Diagnostics(0, &out) == 0);
    CHECK(!out.applicable && out.axis == 0 && out.special_observation_count == 0);
    const auto tx = axis.can->Stats().tx_frames;
    for (unsigned n = 0; n < 1000; ++n) (void)diagnostic();
    CHECK(axis.can->Stats().tx_frames == tx);  // Cache query never invokes HAL/controller.
    axis.worker = std::thread([&] { session.Run(1); });
    Wait([&] { return diagnostic().sample_seq > 0; });
    CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE, 0, 0, 0}) == 0);
    Wait([&] { return diagnostic().matched_reply_count >= 5 && diagnostic().phase == 2; });
    auto enabled = diagnostic();
    CHECK(enabled.special_reply_policy == 1 && enabled.special_command == 1);
    CHECK(enabled.special_phase == 4 && enabled.special_observation_count >= 1);
    CHECK(enabled.special_observation_source == 3 && enabled.special_observation_msgid == 0);
    CHECK(enabled.special_observation_mono_us > 0 && enabled.matched_reply_mono_us > 0);
    std::atomic<unsigned> failures{0};
    std::vector<std::thread> readers;
    for (unsigned i = 0; i < 4; ++i)
        readers.emplace_back([&] {
            std::uint64_t previous = 0;
            for (unsigned n = 0; n < 1000; ++n) {
                Km3LiftDiagnostics d{};
                d.size = sizeof(d);
                d.abi_version = 1;
                if (session.Diagnostics(1, &d) || d.sample_seq < previous || d.special_phase != 4 ||
                    d.special_command != 1 ||
                    d.special_observation_count != enabled.special_observation_count ||
                    d.special_observation_mono_us != enabled.special_observation_mono_us)
                    ++failures;
                previous = d.sample_seq;
            }
        });
    for (auto& reader : readers) reader.join();
    CHECK(failures == 0);
    CHECK(session.RequestAxis(1, {KM3_LIFT_DISABLE, 2, 0, 0}) == 0);
    Wait([&] {
        auto d = diagnostic();
        return d.special_command == 2 && d.special_phase == 4;
    });
    auto disabled = diagnostic();
    CHECK(disabled.disable_admitted &&
          disabled.special_observation_count > enabled.special_observation_count);
    CHECK(disabled.special_observation_msgid != 0 && disabled.special_observation_source == 3);
    CHECK(disabled.matched_reply_count >= 5);
    CHECK(session.RequestAxis(1, {KM3_LIFT_STOP, 0, 0, 0}) == 0);
    SleepUntilMonotonic(MonotonicUs() + 50000);
    CHECK(spy->fd == 1 && spy->after_fd == 0);
    CHECK(diagnostic().special_phase == 4 && diagnostic().disable_admitted);
    session.Shutdown();
    CHECK(spy->after_fd == 0);
    std::ifstream log(directory + "/B/data.jsonl");
    bool retained = false;
    std::string line;
    while (std::getline(log, line)) {
        CHECK(line.find("\"special_reply_policy\":1") != std::string::npos);
        CHECK(line.find("\"special_observation_source\":") != std::string::npos);
        CHECK(line.find("\"special_observation_mono_us\":") != std::string::npos);
        retained = retained || (line.find("\"phase\":2,") != std::string::npos &&
                                line.find("\"special_phase\":4,") != std::string::npos);
    }
    CHECK(retained);
    std::puts("diagnostics ABI1: boundaries, 4000 concurrent cache reads, ordinary matches retain "
              "special Unknown, FD no later TX");
}
// Independent peer injects a measured speed while the real Controller still
// builds every command. No alternate host motion/protection implementation.
class FeedbackSpeedCan final : public ICanDevice {
public:
    explicit FeedbackSpeedCan(std::uint8_t joint) : peer_(true, joint) {
        const auto frame = drivers::p65max_s::Encode(joint, 1, {0, 0.2, 0, 0, 0}).value();
        const auto offset = 2 + 10 * (joint - 1) + 2;
        velocity_[0] = frame.data[offset];
        velocity_[1] = frame.data[offset + 1];
    }
    std::atomic<bool> high{false};
    const std::string& LogicalName() const noexcept override { return peer_.LogicalName(); }
    CanBackend Backend() const noexcept override { return peer_.Backend(); }
    CanCapabilities Capabilities() const override { return peer_.Capabilities(); }
    Status Open() noexcept override { return peer_.Open(); }
    Status Close() noexcept override { return peer_.Close(); }
    bool IsOpen() const noexcept override { return peer_.IsOpen(); }
    DeviceStatus StatusOf() const override { return peer_.StatusOf(); }
    Status SetFilters(const std::vector<CanFilter>& f) override { return peer_.SetFilters(f); }
    CanBusStats Stats() const override { return peer_.Stats(); }
    Status RecoverFromBusOff() override { return peer_.RecoverFromBusOff(); }
    Status Send(const CanFrame& f) noexcept override { return peer_.Send(f); }
    Result<CanFrame> Receive(int t) override {
        auto r = peer_.Receive(t);
        if (r && high.load()) {
            r.value().data[4] = velocity_[0];
            r.value().data[5] = velocity_[1];
        }
        return r;
    }

private:
    lift_bench::MockCan peer_;
    std::array<std::uint8_t, 2> velocity_{};
};
void FeedbackSpeedGuardSessionProof(Km3LiftConfig config, const std::string& evidence) {
    CHECK(sizeof(Km3LiftConfig) == 1704 && sizeof(Km3LiftSnapshot) == 200 &&
          sizeof(Km3LiftDiagnostics) == 120);
    for (bool opt_in : {false, true}) {
        const auto directory = evidence + (opt_in ? "/feedback-speed-on" : "/feedback-speed-off");
        LogDirectory(config, directory);
        lift_bench::ConcurrencyProofSession session(config);
        session.Shutdown();
        auto& axis = session.axes_[1];
        auto options = axis.rotary->Configuration();
        CHECK(!options.feedback_speed_guard_enabled);
        if (opt_in)
            options.feedback_speed_guard_enabled = true;
        axis.rotary.reset();
        auto peer = std::make_unique<FeedbackSpeedCan>(config.joint_b);
        auto* spy = peer.get();
        spy->high = !opt_in;  // Default-off also permits Enable from this fresh measured speed.
        axis.can = std::make_unique<lift_bench::LoggedCan>(std::move(peer), directory + "/B", "");
        axis.rotary = std::make_unique<drivers::p65max_s::Controller>(*axis.can, options);
        axis.stop = false;
        axis.quit = false;
        axis.snapshot = {};
        axis.snapshot.size = sizeof(Km3LiftSnapshot);
        // Constructor workers used the normal default controller before this
        // fixture replaced it. Start a separate log segment for the actual opt-in.
        axis.data.close();
        axis.operations.close();
        axis.data.open(directory + "/B/data.jsonl", std::ios::trunc);
        axis.operations.open(directory + "/B/operations.jsonl", std::ios::trunc);
        CHECK(axis.data && axis.operations);
        auto snapshot = [&] {
            Km3LiftSnapshot s{};
            s.size = sizeof(s);
            CHECK(session.Snapshot(1, &s) == 0);
            return s;
        };
        auto diagnostic = [&] {
            Km3LiftDiagnostics d{};
            d.size = sizeof(d);
            d.abi_version = 1;
            CHECK(session.Diagnostics(1, &d) == 0);
            return d;
        };
        axis.worker = std::thread([&] { session.Run(1); });
        Wait([&] { return snapshot().fresh; });
        CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE, 0, 0, 0}) == 0);
        Wait([&] { return snapshot().enabled && diagnostic().matched_reply_count >= 2; });
        const auto baseline = diagnostic().matched_reply_count;
        spy->high = true;
        if (opt_in) {
            // The Session's automatic fault Stop can clear its transient error;
            // the retained alarm and rejected review prove the old guard fired.
            Wait([&] { return snapshot().alarm; });
            CHECK(session.RequestAxis(1, {KM3_LIFT_REVIEW_ABSOLUTE, 0, 10, 1}) == 0);
            std::uint64_t completion = 0;
            std::int32_t result = 0;
            Wait([&] {
                CHECK(session.ActionResult(1, KM3_LIFT_REVIEW_ABSOLUTE, &completion, &result) == 0);
                return completion > 0;
            });
            CHECK(result == 2005 && !snapshot().review_ready);
        } else {
            Wait([&] { return diagnostic().matched_reply_count >= baseline + 5; });
            auto s = snapshot();
            CHECK(s.enabled && s.fresh && !s.fault && !s.alarm && s.error == 0);
            CHECK(drivers::p65max_s::DegToRad(s.velocity) > config.max_speed_rad_s);
            CHECK(session.RequestAxis(1, {KM3_LIFT_REVIEW_ABSOLUTE, 0, 10, 1}) == 0);
            Wait([&] { return snapshot().review_ready; });
            s = snapshot();
            CHECK(s.review_target == 10 && s.review_speed == 0 && s.review_seconds == 0 &&
                  !s.fault && !s.alarm);
            const auto reviewed_matches = diagnostic().matched_reply_count;
            Wait([&] { return diagnostic().matched_reply_count >= reviewed_matches + 5; });
            CHECK(snapshot().review_ready && !snapshot().fault && snapshot().error == 0);
        }
        session.Shutdown();
        const auto state = axis.rotary->Snapshot(MonotonicUs());
        CHECK(state.feedback_speed_guard_enabled == opt_in);
        bool measured = false;
        unsigned operations = 0;
        for (const auto* file : {"data.jsonl", "operations.jsonl"}) {
            std::ifstream log(directory + "/B/" + file);
            std::string line;
            while (std::getline(log, line)) {
                CHECK(line.find(opt_in ? "\"feedback_speed_guard_enabled\":true"
                                       : "\"feedback_speed_guard_enabled\":false") !=
                      std::string::npos);
                const auto at = line.find("\"feedback_velocity_rad_s\":");
                CHECK(at != std::string::npos);
                const auto velocity = std::stod(line.substr(at + 26));
                measured = measured || velocity > config.max_speed_rad_s;
                if (std::strcmp(file, "operations.jsonl") == 0)
                    ++operations;
            }
        }
        CHECK(measured && operations > 0);
    }
    std::puts("feedback speed guard Session: default off retains >0.1 rad/s HOLD/matches/10deg "
              "review; explicit on rejects; actual State logged; ABI unchanged");
}
void EnableCaptureAdmissionAndCancellation(Km3LiftConfig config, const std::string& evidence) {
    for (unsigned when = 0; when < 4; ++when) {
        const auto directory = evidence + "/capture-cancel-" + std::to_string(when);
        LogDirectory(config, directory);
        lift_bench::ConcurrencyProofSession session(config);
        session.Shutdown();  // Manually step the SAME worker/controller after joining both threads.
        auto& axis = session.axes_[1];
        const auto options = axis.rotary->Configuration();
        axis.rotary.reset();
        std::filesystem::create_directories(directory + "/capture");
        axis.can = std::make_unique<lift_bench::LoggedCan>(
            std::make_unique<lift_bench::MockCan>(true, config.joint_b), directory + "/capture",
            "");
        CHECK(axis.can->Open());
        axis.rotary = std::make_unique<drivers::p65max_s::Controller>(*axis.can, options);
        axis.stop = false;
        const auto initial = axis.can->Stats().tx_frames;
        CHECK(session.RequestAxis(0, {KM3_LIFT_ENABLE_WITH_CAPTURE, 2, 0, 0}) == 2005);
        CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE_WITH_CAPTURE, 0, 0, 0}) == 2005);
        CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE_WITH_CAPTURE, 1, 0, 0}) == 2005);
        CHECK(axis.can->Stats().tx_frames == initial);
        CHECK(session.Perform(axis, {KM3_LIFT_ENABLE_WITH_CAPTURE, 2, 0, 0}));
        if (when % 2) {
            CHECK(axis.rotary->Tick(MonotonicUs()));
            CHECK(axis.can->Stats().tx_frames ==
                  initial + 1);  // Exactly one FD before cancellation.
        }
        if (when < 2)
            CHECK(session.RequestAxis(1, {KM3_LIFT_STOP, 0, 0, 0}) == 0);
        else {
            CHECK(session.Close() ==
                  2002);  // Close latches StopAll before its later status checks.
            CHECK(session.RequestAxis(1, {KM3_LIFT_ENABLE_WITH_CAPTURE, 2, 0, 0}) == 2005);
        }
        (void)axis.rotary->Tick(MonotonicUs());
        (void)axis.rotary->Tick(MonotonicUs());
        CHECK(axis.can->Stats().tx_frames == initial + (when % 2));
        CHECK(!axis.rotary->Snapshot(MonotonicUs()).enable_capture_active);
    }
    {
        const auto directory = evidence + "/capture-disabled-stop-fast-path";
        LogDirectory(config, directory);
        lift_bench::ConcurrencyProofSession session(config);
        session.Shutdown();
        auto& axis = session.axes_[1];
        const auto options = axis.rotary->Configuration();
        axis.rotary.reset();
        auto peer = std::make_unique<CaptureFloodCan>(config.joint_b);
        auto* spy = peer.get();
        axis.can = std::make_unique<lift_bench::LoggedCan>(std::move(peer), directory + "/B", "");
        axis.rotary = std::make_unique<drivers::p65max_s::Controller>(*axis.can, options);
        axis.stop = false;
        CHECK(session.Perform(axis, {KM3_LIFT_ENABLE_WITH_CAPTURE, 2, 0, 0}));
        CHECK(axis.rotary->Tick(MonotonicUs()));
        CHECK(axis.rotary->Tick(MonotonicUs()).code() == ErrorCode::EDeviceBusy);
        const auto captured = axis.rotary->Snapshot(MonotonicUs());
        CHECK(captured.fresh && !captured.enabled && captured.enable_capture_active);
        CHECK(spy->sent.size() == 1);
        CHECK(session.Perform(axis, {KM3_LIFT_STOP, 0, 0, 0}));
        CHECK(axis.rotary->Tick(MonotonicUs()));
        CHECK(!axis.rotary->Snapshot(MonotonicUs()).enable_capture_active);
        CHECK(spy->sent.size() == 1);  // Native disabled fast path cancelled the queued FC.
    }
    const auto directory = evidence + "/capture-success";
    LogDirectory(config, directory);
    void* handle = km3_lift_bench_create(&config);
    CHECK(handle != nullptr);
    CHECK(km3_lift_bench_request(handle, 1, KM3_LIFT_ENABLE_WITH_CAPTURE, 0, 0, 2) == 0);
    Wait([&] { return Snap(handle, 1).enabled != 0; });
    const auto frames = Frames(directory + "/B/frames.jsonl");
    unsigned disable = 0, enable = 0;
    for (const auto& f : frames) {
        if (!f.tx)
            continue;
        const auto* slot = f.frame.data.data() + 2 + 10 * (config.joint_b - 1);
        if (slot[0] != 0xFF || slot[8] != 0xFF)
            continue;
        disable += slot[9] == 0xFD;
        enable += slot[9] == 0xFC;
        if (slot[9] == 0xFC)
            CHECK(disable == 1);
    }
    CHECK(disable == 1 && enable == 1);
    Request(handle, 1, KM3_LIFT_DISABLE, 0, 0, 2);
    Wait([&] { return !Snap(handle, 1).enabled; });
    const auto disabled_tx = Snap(handle, 1).tx_count;
    const auto stopped = Snap(handle, 1).commands_completed;
    CHECK(km3_lift_bench_request(handle, 1, KM3_LIFT_STOP, 0, 0, 0) == 0);
    Wait([&] { return Snap(handle, 1).commands_completed > stopped; });
    CHECK(Snap(handle, 1).tx_count == disabled_tx);  // Confirmed disabled Stop stays frame-free.
    km3_lift_bench_destroy(handle);
}
void HelperConsoleIsolation(const std::string& helper, const std::string& evidence) {
    std::array<LysConfig, 2> configs;
    for (auto& c : configs) c.device_type = 41;
    configs[0].channel = 1;
    configs[1].mode = LysMode::Fd;
    const auto directory = evidence + "/console-isolation";
    std::filesystem::create_directories(directory + "/A");
    std::filesystem::create_directories(directory + "/B");
    const auto fixture = std::filesystem::canonical("/proc/self/exe").string();
    CHECK(::setenv("KM3_BENCH_TEST_CONSOLE_HELPER", helper.c_str(), 1) == 0);
    auto transport = lift_bench::MakeSharedIsolatedCan(
        configs, fixture, "mock", {directory + "/A/raw-sdk.jsonl", directory + "/B/raw-sdk.jsonl"});
    CHECK(transport.channels[0]->Open());
    CHECK(transport.channels[1]->Open());
    CHECK(transport.channels[0]->Close());
    CHECK(transport.channels[1]->Close());
    ::unsetenv("KM3_BENCH_TEST_CONSOLE_HELPER");
    std::ifstream console(directory + "/helper-console.log");
    CHECK(console.good());
    const std::string text((std::istreambuf_iterator<char>(console)),
                           std::istreambuf_iterator<char>());
    CHECK(text.find("FAKE_VENDOR_STDOUT") != std::string::npos);
    CHECK(text.find("FAKE_VENDOR_STDERR") != std::string::npos);
    auto missing = lift_bench::MakeSharedIsolatedCan(
        configs, fixture, "mock",
        {directory + "/missing/A/raw-sdk.jsonl", directory + "/missing/B/raw-sdk.jsonl"});
    CHECK(!missing.channels[0]->Open());  // No terminal fallback when console open fails.
    CHECK(!std::filesystem::exists(directory + "/missing/helper-console.log"));
    auto no_log = lift_bench::MakeSharedIsolatedCan(configs, fixture);
    CHECK(no_log.channels[0]->Open().code() == ErrorCode::EInvalidConfig);
}
volatile sig_atomic_t terminal_interrupts = 0, terminal_suspends = 0;
void TerminalSignal(int signal) {
    if (signal == SIGINT)
        ++terminal_interrupts;
    if (signal == SIGTSTP)
        ++terminal_suspends;
}
int HelperSignalFixture(const char* helper, const char* directory, const std::string& mode) {
    // A real foreground PTY drives this fixture from outside the process. Same
    // MakeSharedIsolatedCan/posix_spawn and injected SDK as the runtime tests.
    struct sigaction action {};
    action.sa_handler = TerminalSignal;
    sigemptyset(&action.sa_mask);
    CHECK(::sigaction(SIGINT, &action, nullptr) == 0);
    CHECK(::sigaction(SIGTSTP, &action, nullptr) == 0);
    std::array<LysConfig, 2> configs;
    for (unsigned i = 0; i < 2; ++i) {
        configs[i].serial = "FAKE-SHARED";
        configs[i].device_type = 41;
        configs[i].channel = i ? 0 : 1;
        configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
    }
    const std::string root = directory;
    std::filesystem::create_directories(root + "/A");
    std::filesystem::create_directories(root + "/B");
    if (mode == "helper-term-no-log")
        CHECK(::symlink("/dev/full", (root + "/transport-events.jsonl").c_str()) == 0);
    if (mode == "signals-pending") {
        CHECK(::setenv("KM3_BENCH_TEST_CONSOLE_HELPER", helper, 1) == 0);
        CHECK(::setenv("KM3_BENCH_TEST_PENDING_TERMINAL", "1", 1) == 0);
    }
    auto shared = lift_bench::MakeSharedIsolatedCan(
        configs, mode == "signals-pending" ? "/proc/self/exe" : helper, "dual",
        {root + "/A/raw-sdk.jsonl", root + "/B/raw-sdk.jsonl"});
    CHECK(shared.channels[0]->Open());
    CHECK(shared.channels[1]->Open());
    if (mode == "signals-pending") {
        CHECK(::unsetenv("KM3_BENCH_TEST_CONSOLE_HELPER") == 0);
        CHECK(::unsetenv("KM3_BENCH_TEST_PENDING_TERMINAL") == 0);
    }
    pid_t child = -1;
    std::ifstream children("/proc/self/task/" + std::to_string(::getpid()) + "/children");
    children >> child;
    CHECK(child > 0 && ::getpgid(child) == ::getpgrp());
    std::printf("READY parent=%ld helper=%ld pgid=%ld\n", long(::getpid()), long(child),
                long(::getpgrp()));
    std::fflush(stdout);
    if (mode == "wait") {
        for (;;) ::pause();  // External test checks parent-death EOF / group cleanup.
    }
    if (mode == "helper-term" || mode == "helper-term-no-log") {
        CHECK(::kill(child, SIGTERM) == 0);
        Wait([&] {
            siginfo_t before{};
            return ::waitid(P_PID, child, &before, WEXITED | WNOHANG | WNOWAIT) == 0 &&
                   before.si_pid == child;
        });
        CHECK(!lift_bench::ReadIsolatedSdkTiming(*shared.channels[0]));
        CHECK(shared.failure->load() == 2001);
        CHECK(!lift_bench::ReadIsolatedSdkTiming(*shared.channels[1]));
        CHECK(shared.failure->load() == 2001);
        CHECK(::waitpid(child, nullptr, WNOHANG) == -1 && errno == ECHILD);
        std::puts("OFFLINE original_error=2001 helper_reaped=1");
        return 0;
    }
    for (int signal : {SIGINT, SIGTSTP}) {
        Wait([&] { return signal == SIGINT ? terminal_interrupts == 1 : terminal_suspends == 1; });
        CHECK(lift_bench::ReadIsolatedSdkTiming(*shared.channels[0]));
        CHECK(lift_bench::ReadIsolatedSdkTiming(*shared.channels[1]));
        CHECK(!shared.failure->load());
        siginfo_t state{};
        CHECK(::waitid(P_PID, child, &state, WEXITED | WSTOPPED | WNOHANG | WNOWAIT) == 0);
        CHECK(state.si_pid == 0);  // Neither dead nor stopped by the terminal signal.
        std::printf("ALIVE signal=%d parent_caught=1 helper_responsive=1\n", signal);
        std::fflush(stdout);
    }
    CHECK(shared.channels[0]->Close());
    CHECK(shared.channels[1]->Close());
    CHECK(::waitpid(child, nullptr, WNOHANG) == -1 && errno == ECHILD);
    std::puts("CLOSED helper_reaped=1");
    return 0;
}
void LinearMmSpeedAbi(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/linear-mm-speed");
    void* session = km3_lift_bench_create(&config);
    CHECK(session);
    CHECK(km3_lift_bench_linear_speed_abi_version() == 1);
    CHECK(km3_lift_bench_fault_status_abi_version() == 1);
    CHECK(km3_lift_bench_request(session, 1, KM3_LIFT_RESET, 0, 0, 0) == 2005);
    CHECK(km3_lift_bench_request(session, 1, KM3_LIFT_RESET, 0, 0, 1) == 2005);
    Km3LiftFaultStatus faults{};
    faults.size = sizeof(faults);
    faults.abi_version = KM3_LIFT_FAULT_STATUS_ABI;
    CHECK(km3_lift_bench_fault_status(session, 0, &faults) == 0);
    CHECK(sizeof(faults) == 64);
    faults.size = 0;
    CHECK(km3_lift_bench_fault_status(session, 0, &faults) == 1001);
    CHECK(km3_lift_bench_request_linear_mm_s(nullptr, 0, 6, 1, 1, 0) == 1001);
    Wait([&] { return Snap(session, 0).fresh && Snap(session, 1).fresh; });
    Request(session, 0, KM3_LIFT_ENABLE);
    Request(session, 1, KM3_LIFT_ENABLE);
    const auto review = [&](unsigned action, double target, double speed) {
        Wait([&] { return !Snap(session, 0).busy; });
        const auto previous = Snap(session, 0).commands_completed;
        CHECK(km3_lift_bench_request_linear_mm_s(session, 0, action, target, speed, 0) == 0);
        Wait([&] { return Snap(session, 0).commands_completed > previous; });
    };
    const auto frames_path = evidence + "/linear-mm-speed/A/frames.jsonl";
    const auto before = Frames(frames_path);
    const auto completed = Snap(session, 0).commands_completed;
    CHECK(km3_lift_bench_request_linear_mm_s(session, 1, 6, 1, 1, 0) == 1001);
    CHECK(km3_lift_bench_request_linear_mm_s(session, 2, 6, 1, 1, 0) == 1001);
    for (unsigned action : {1u, 2u, 3u, 8u, 9u, 16u})
        CHECK(km3_lift_bench_request_linear_mm_s(session, 0, action, 1, 1, 0) == 1001);
    for (double speed : {0., -1., std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::quiet_NaN()})
        CHECK(km3_lift_bench_request_linear_mm_s(session, 0, 6, 1, speed, 0) == 1001);
    CHECK(km3_lift_bench_request_linear_mm_s(
              session, 0, 6, std::numeric_limits<double>::quiet_NaN(), 1, 0) == 1001);
    CHECK(Snap(session, 0).commands_completed == completed);
    const auto after = Frames(frames_path);
    auto writes = [](const std::vector<TraceFrame>& frames) {
        return std::count_if(frames.begin(), frames.end(), [](const auto& f) {
            return f.tx && f.frame.id >= 0x600 && f.frame.data[0] != 0x40;
        });
    };
    CHECK(writes(before) == writes(after));  // Invalid entry cannot queue control/OD writes.
    for (double scale : {4., 8.}) {
        Request(session, 0, KM3_LIFT_CALIBRATE, scale);
        review(KM3_LIFT_REVIEW_ABSOLUTE, .02, 1);
        auto state = Snap(session, 0);
        CHECK(state.review_ready && state.review_input_speed == 1 && state.review_speed == 1);
        Request(session, 0, KM3_LIFT_EXECUTE);
        Wait([&] { return !Snap(session, 0).moving; });
        const auto frames = Frames(frames_path);
        std::uint32_t wire_speed = 0;
        for (const auto& f : frames)
            if (f.tx && f.frame.data[0] != 0x40 && f.frame.data[1] == 0x81 &&
                f.frame.data[2] == 0x60)
                std::memcpy(&wire_speed, f.frame.data.data() + 4, sizeof(wire_speed));
        CHECK(wire_speed == static_cast<std::uint32_t>(131072 / scale));
        review(KM3_LIFT_REVIEW_RELATIVE, .02, 1);
        state = Snap(session, 0);
        CHECK(state.review_ready && state.review_speed == 1 && state.review_input_speed == 1);
        CHECK(std::abs(state.review_target - state.position - .02) < 1e-9);
        Request(session, 1, KM3_LIFT_REVIEW_ABSOLUTE, .02, 1);
        CHECK(km3_lift_bench_execute_both(session) == 0);
        Wait([&] {
            return !Snap(session, 0).busy && !Snap(session, 0).moving && !Snap(session, 1).busy &&
                   !Snap(session, 1).moving;
        });
    }
    review(KM3_LIFT_REVIEW_ABSOLUTE, .1, 1);
    Request(session, 0, KM3_LIFT_CALIBRATE, 4);
    CHECK(!Snap(session, 0).review_ready);
    CHECK(km3_lift_bench_request(session, 0, 8, 0, 0, 0) == 2005);
    review(KM3_LIFT_REVIEW_ABSOLUTE, .1, 1000);
    CHECK(!Snap(session, 0).review_ready);
    std::uint64_t rejected_completion = 0;
    std::int32_t rejected_result = 0;
    CHECK(km3_lift_bench_action_result(session, 0, KM3_LIFT_REVIEW_ABSOLUTE, &rejected_completion,
                                       &rejected_result) == 0);
    CHECK(rejected_completion > 0 && rejected_result != 0);
    CHECK(km3_lift_bench_request(session, 0, KM3_LIFT_ACK_ALARM, 0, 0, 0) == 0);
    Request(session, 0, KM3_LIFT_STOP);
    Request(session, 0, KM3_LIFT_DISABLE, 0, 0, 2);
    Request(session, 1, KM3_LIFT_DISABLE, 0, 0, 2);
    Wait([&] { return km3_lift_bench_close(session) == 0; });
    km3_lift_bench_destroy(session);
    std::ifstream operations(evidence + "/linear-mm-speed/A/operations.jsonl");
    std::string line;
    bool execute_unit = false, stop_unit = false;
    while (std::getline(operations, line)) {
        if (Number(line, "action") == 8 || Number(line, "action") == 2) {
            CHECK(line.find("\"request_speed_unit\":\"not_applicable\"") != std::string::npos);
            CHECK(line.find("\"review_input_speed_unit\":\"mm/s\"") != std::string::npos);
            execute_unit |= Number(line, "action") == 8;
            stop_unit |= Number(line, "action") == 2;
        }
    }
    CHECK(execute_unit && stop_unit);
    std::puts("linear mm/s ABI: absolute/relative, live scales4/8, native6081, dual execute, "
              "invalid/limit/stale review");
}
void MechanicalZeroAndSpeedAbi(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/mechanical-zero-speed");
    void* session = km3_lift_bench_create(&config);
    CHECK(session);
    Km3LiftDiagnostics diagnostics{};
    diagnostics.size = sizeof(diagnostics);
    diagnostics.abi_version = KM3_LIFT_DIAGNOSTICS_ABI;
    CHECK(km3_lift_bench_diagnostics(session, 1, &diagnostics) == 0);
    CHECK(diagnostics.applicable && diagnostics.special_reply_policy == 1);
    Wait([&] { return Snap(session, 0).fresh && Snap(session, 1).fresh; });
    Request(session, 0, KM3_LIFT_ENABLE);
    Request(session, 1, KM3_LIFT_ENABLE);
    Wait([&] { return Snap(session, 1).enabled && !Snap(session, 1).busy; });
    Request(session, 0, KM3_LIFT_REVIEW_ABSOLUTE, 1, 60);
    Request(session, 1, KM3_LIFT_REVIEW_ABSOLUTE, 1, 1);
    CHECK(Snap(session, 0).review_ready && Snap(session, 1).review_ready);
    CHECK(Snap(session, 0).review_input_speed == 60 && Snap(session, 0).review_speed == 4);
    CHECK(km3_lift_bench_invalidate_review(session, 2) == 0);
    CHECK(!Snap(session, 0).review_ready && !Snap(session, 1).review_ready);
    CHECK(km3_lift_bench_execute_both(session) == 2005);
    CHECK(km3_lift_bench_request(session, 0, KM3_LIFT_EXECUTE, 0, 0, 0) == 2005);
    CHECK(km3_lift_bench_request(session, 1, KM3_LIFT_EXECUTE, 0, 0, 0) == 2005);
    Request(session, 0, KM3_LIFT_REVIEW_ABSOLUTE, 1, 30);
    CHECK(Snap(session, 0).review_input_speed == 30 && Snap(session, 0).review_speed == 2);
    Request(session, 0, KM3_LIFT_EXECUTE);
    Wait([&] { return !Snap(session, 0).moving; });
    Request(session, 0, KM3_LIFT_STOP);
    CHECK(km3_lift_bench_request(session, 0, KM3_LIFT_MECHANICAL_ZERO, 0, 0, 1) == 2005);
    std::uint64_t completion = 0;
    std::int32_t result = 0;
    CHECK(km3_lift_bench_action_result(session, 0, KM3_LIFT_MECHANICAL_ZERO, &completion,
                                       &result) == 0);
    CHECK(completion == 0);
    Request(session, 0, KM3_LIFT_MECHANICAL_ZERO, 0, 0, 2);
    CHECK(km3_lift_bench_action_result(session, 0, KM3_LIFT_MECHANICAL_ZERO, &completion,
                                       &result) == 0);
    CHECK(completion > 0 && result == 0);
    const auto snapshot = Snap(session, 0);
    CHECK(snapshot.fresh && !snapshot.enabled && !snapshot.review_ready && snapshot.position == 0);
    Request(session, 1, KM3_LIFT_DISABLE, 0, 0, 2);
    Wait([&] { return !Snap(session, 1).enabled; });
    Wait([&] { return km3_lift_bench_close(session) == 0; });
    km3_lift_bench_destroy(session);
    for (const auto& axis :
         {std::make_pair("A", "rpm"), std::make_pair("B", "not_applicable_native_position")}) {
        std::ifstream input(evidence + "/mechanical-zero-speed/" + axis.first +
                            "/operations.jsonl");
        std::string line;
        bool found = false;
        while (std::getline(input, line))
            if (Number(line, "action") == 6 || Number(line, "action") == 8 ||
                (axis.first == std::string("A") && Number(line, "action") == 2)) {
                CHECK(line.find(std::string("\"review_input_speed_unit\":\"") + axis.second +
                                "\"") != std::string::npos);
                found = true;
            }
        CHECK(found);
    }
    std::puts(
        "mechanical method35 + speed ABI: current zero readback, disabled PP, dual invalidation");
}
Km3LiftZeroOperation ZeroOperation(void* session, unsigned axis = 1) {
    Km3LiftZeroOperation op{};
    op.size = sizeof(op);
    op.abi_version = KM3_LIFT_ZERO_OPERATION_ABI;
    CHECK(km3_lift_bench_zero_operation(session, axis, &op) == 0);
    return op;
}
void MechanicalZeroCaptureAbi(Km3LiftConfig config, const std::string& evidence) {
    const auto directory = evidence + "/zero-capture-abi";
    LogDirectory(config, directory);
    void* session = km3_lift_bench_create(&config);
    CHECK(session);
    CHECK(sizeof(Km3LiftConfig) == 1704 && sizeof(Km3LiftSnapshot) == 200);
    CHECK(sizeof(Km3LiftDiagnostics) == 120 && sizeof(Km3LiftMotionState) == 96);
    CHECK(sizeof(Km3LiftZeroOperation) == 112);
    auto empty = ZeroOperation(session, 0);
    CHECK(!empty.applicable && !empty.operation_seq && !empty.active && !empty.fd_admitted);
    auto invalid = ZeroOperation(session);
    invalid.abi_version = 2;
    const auto saved = invalid;
    CHECK(km3_lift_bench_zero_operation(session, 1, &invalid) == 1001);
    CHECK(std::memcmp(&saved, &invalid, sizeof(saved)) == 0);
    invalid = saved;
    invalid.size = 111;
    const auto wrong_size = invalid;
    CHECK(km3_lift_bench_zero_operation(session, 1, &invalid) == 1001);
    CHECK(std::memcmp(&wrong_size, &invalid, sizeof(invalid)) == 0);
    CHECK(km3_lift_bench_zero_operation(session, 2, &invalid) == 1001);
    CHECK(km3_lift_bench_zero_operation(session, 1, nullptr) == 1001);
    CHECK(km3_lift_bench_request(session, 0, KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE, 0, 0, 2) ==
          2005);
    CHECK(km3_lift_bench_request(session, 1, KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE, 0, 0, 1) ==
          2005);
    CHECK(!ZeroOperation(session).operation_seq);
    Wait([&] { return Snap(session, 0).fresh && Snap(session, 1).fresh; });
    Request(session, 1, KM3_LIFT_ENABLE);
    Wait([&] { return Snap(session, 1).enabled && !Snap(session, 1).busy; });
    const auto baseline = ZeroOperation(session).operation_seq;
    Request(session, 1, KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE, 0, 0, 2);
    Wait([&] {
        const auto op = ZeroOperation(session);
        return op.operation_seq > baseline && !op.active;
    });
    const auto op = ZeroOperation(session);
    CHECK(op.operation_seq == baseline + 1 && op.stage == 6 && op.phase == 2 && !op.error);
    CHECK(op.used_capture && op.fd_admitted && op.ef_admitted);
    CHECK(op.fd_phase == 2 && op.ef_phase == 2 && op.fd_msgid && op.ef_msgid);
    CHECK(op.zero_readback_confirmed && !op.persistence_verified);
    CHECK(op.started_us <= op.fd_mono_us && op.fd_mono_us < op.ef_mono_us);
    CHECK(op.ef_mono_us < op.completed_us);
    const auto snapshot = Snap(session, 1);
    CHECK(!snapshot.enabled && !snapshot.busy && !snapshot.review_ready && snapshot.position == 0);
    std::uint64_t completion = 0;
    std::int32_t result = -1;
    CHECK(km3_lift_bench_action_result(session, 1, KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE,
                                       &completion, &result) == 0);
    CHECK(completion && result == 0);  // Admission result; separate operation cache proved EF.
    unsigned fd = 0, ef = 0, fc = 0, control = 0;
    for (const auto& frame : Frames(directory + "/B/frames.jsonl")) {
        if (!frame.tx || frame.us < op.fd_mono_us)
            continue;
        const auto offset = 2 + 10 * (config.joint_b - 1);
        const auto* bytes = frame.frame.data.data() + offset;
        if (bytes[0] == 0xFF && bytes[8] == 0xFF) {
            fd += bytes[9] == 0xFD;
            ef += bytes[9] == 0xEF;
            fc += bytes[9] == 0xFC;
        } else
            ++control;
    }
    CHECK(fd == 1 && ef == 1 && !fc && !control);
    const auto tx_before_queries = Snap(session, 1).tx_count;
    for (unsigned i = 0; i < 100; ++i) {
        const auto retained = ZeroOperation(session);
        CHECK(std::memcmp(&op, &retained, sizeof(op)) == 0);
    }
    CHECK(Snap(session, 1).tx_count == tx_before_queries);
    // A later independently requested enable/control must not overwrite zero evidence.
    Request(session, 1, KM3_LIFT_ENABLE);
    Wait([&] { return Snap(session, 1).enabled; });
    const auto retained = ZeroOperation(session);
    CHECK(std::memcmp(&op, &retained, sizeof(op)) == 0);
    Request(session, 1, KM3_LIFT_DISABLE, 0, 0, 2);
    Wait([&] { return !Snap(session, 1).enabled && !Snap(session, 1).busy; });
    Wait([&] { return km3_lift_bench_close(session) == 0; });
    km3_lift_bench_destroy(session);
    std::ofstream proof(directory + "/zero-proof.json");
    proof << "{\"mock_only\":true,\"fd\":" << fd << ",\"ef\":" << ef << ",\"fc\":" << fc
          << ",\"control\":" << control << ",\"operation_seq\":" << op.operation_seq
          << ",\"phase\":" << op.phase << ",\"zero_readback_confirmed\":true"
          << ",\"persistence_verified\":false,\"disabled\":true}\n";
    std::puts(
        "zero action15 ABI: one FD + strict EF zero readback, no FC/control, retained result");
}
void MechanicalZeroQueuedCancellation(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/zero-queued-cancel");
    lift_bench::ConcurrencyProofSession session(config);
    session.Shutdown();
    auto& b = session.axes_[1];
    b.quit = false;
    b.stop = false;
    b.snapshot.busy = 0;
    CHECK(session.RequestAxis(1, {KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE, 2, 0, 0}) == 0);
    CHECK(b.zero.operation_seq == 1 && b.zero.active && b.zero.stage == 1);
    CHECK(session.StopAll() == 0);
    const auto tx_before = b.can->Stats().tx_frames;
    b.worker = std::thread([&] { session.Run(1); });
    Km3LiftZeroOperation op{};
    op.size = sizeof(op);
    op.abi_version = KM3_LIFT_ZERO_OPERATION_ABI;
    Wait([&] {
        CHECK(session.ZeroOperation(1, &op) == 0);
        return !op.active;
    });
    CHECK(op.operation_seq == 1 && op.stage == 6 && op.phase == 4 && op.error == 2005);
    CHECK(!op.fd_admitted && !op.ef_admitted && !op.zero_readback_confirmed);
    session.Shutdown();
    CHECK(b.can->Stats().tx_frames == tx_before);
    std::puts("zero queued cancellation: operation sequence retained, Unknown terminal, no TX");
}
void ReviewGenerationProof(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/review-generation");
    lift_bench::ConcurrencyProofSession session(config);
    session.Shutdown();  // deterministic pause at the real worker boundary
    for (auto& a : session.axes_) {
        a.quit = false;
        a.stop = false;
        a.next.reset();
        a.snapshot.busy = 0;
        a.snapshot.enabled = 1;
        a.snapshot.fresh = 1;
        a.snapshot.fault = a.snapshot.alarm = 0;
        a.snapshot.feedback_us = MonotonicUs();
        a.snapshot.review_ready = 1;
        a.review_us = MonotonicUs();
        a.review_anchor = a.snapshot.position;
    }
    const auto tx0 = session.axes_[0].can->Stats().tx_frames;
    const auto tx1 = session.axes_[1].can->Stats().tx_frames;
    // Only the returned copy loses expired review authority; B is independent
    // of A being offline. No queued request or CAN transmission is produced.
    auto& b = session.axes_[1];
    session.axes_[0].snapshot.online = 0;
    b.review_us = MonotonicUs() - 29900000;
    Km3LiftSnapshot review{};
    review.size = sizeof(review);
    CHECK(session.Snapshot(1, &review) == 0 && review.review_ready);
    b.review_us = MonotonicUs() - 30000000;
    CHECK(session.Snapshot(1, &review) == 0 && !review.review_ready);
    CHECK(b.snapshot.review_ready && !b.next);
    CHECK(session.axes_[0].can->Stats().tx_frames == tx0);
    CHECK(session.axes_[1].can->Stats().tx_frames == tx1);
    b.review_us = MonotonicUs();
    CHECK(session.Both() == 0);  // both commands queued with frozen generations
    CHECK(session.InvalidateReview(2) == 0);
    CHECK(!session.axes_[0].next && !session.axes_[1].next);
    CHECK(session.Both() == 2005);
    CHECK(session.axes_[0].can->Stats().tx_frames == tx0);
    CHECK(session.axes_[1].can->Stats().tx_frames == tx1);
    for (unsigned i = 0; i < 2; ++i) {
        auto& a = session.axes_[i];
        const auto generation = a.generation;
        lift_bench::Request old{KM3_LIFT_REVIEW_ABSOLUTE, 0, 1, 1, generation};
        CHECK(session.InvalidateReview(i) == 0);
        session.Publish(a, Status::Ok(), old);  // successful old Review completes late
        CHECK(!a.snapshot.review_ready);
        CHECK(session.RequestAxis(i, {KM3_LIFT_EXECUTE, 0, 0, 0}) == 2005);
        a.snapshot.busy = 0;
        a.next = old;
        CHECK(session.InvalidateReview(i) == 0);
        CHECK(!a.next);  // unstarted Review also cancelled
    }
    CHECK(session.InvalidateReview(3) == 1001);
    // A later fault Stop cannot replace the method35 completion's first error.
    std::uint64_t completion = 0;
    std::int32_t result = 0;
    session.Publish(session.axes_[0], Status(ErrorCode::ECommandRejected),
                    {KM3_LIFT_MECHANICAL_ZERO, 2, 0, 0});
    CHECK(session.ActionResult(0, KM3_LIFT_MECHANICAL_ZERO, &completion, &result) == 0);
    CHECK(completion > 0 && result == 2005);
    const auto mechanical_completion = completion;
    session.Publish(session.axes_[0], Status::Ok(), {KM3_LIFT_STOP, 0, 0, 0});
    CHECK(session.ActionResult(0, KM3_LIFT_MECHANICAL_ZERO, &completion, &result) == 0);
    CHECK(completion == mechanical_completion && result == 2005);
    // Parameter/origin mutation invalidates authority at admission, before IO.
    for (unsigned action : {KM3_LIFT_ZERO, KM3_LIFT_CALIBRATE, KM3_LIFT_MECHANICAL_ZERO}) {
        auto& a = session.axes_[0];
        a.snapshot.review_ready = 1;
        a.snapshot.busy = 0;
        const auto generation = a.generation;
        CHECK(session.RequestAxis(0, {action, 2, 4, 1}) == 0);
        CHECK(a.generation != generation && !a.snapshot.review_ready);
        a.next.reset();
    }
    CHECK(session.axes_[0].can->Stats().tx_frames == tx0);
    CHECK(session.axes_[1].can->Stats().tx_frames == tx1);
    std::puts("review generation: queued dual execute, in-flight publication, parameter/origin "
              "admission; no TX");
}

void NativePositionAbi(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/native-position");
    CHECK(km3_lift_bench_native_position_abi_version() == 1);
    for (uint32_t timeout : {0u, 999u, 600001u, UINT32_MAX})
        CHECK(km3_lift_bench_create_native_position(&config, timeout) == nullptr);
    config.kp = 500;
    config.kd = .2;
    void* h = km3_lift_bench_create_native_position(&config, 1200);
    CHECK(h);
    Wait([&] { return Snap(h, 1).fresh; });
    Km3LiftNativePositionState p{};
    p.size = sizeof(p);
    p.abi_version = 1;
    CHECK(sizeof(p) == 104);
    CHECK(km3_lift_bench_native_position(h, 1, &p) == 0);
    CHECK(p.applicable && p.valid && p.kp == 500 && p.kd == .2);
    CHECK(p.arrival_timeout_us == 1200000 && p.torque_limit_nm == 2.1);
    auto bad = p;
    bad.size = 0;
    bad.kp = -99;
    CHECK(km3_lift_bench_native_position(h, 1, &bad) == 1001 && bad.kp == -99);
    bad = p;
    bad.abi_version = 2;
    CHECK(km3_lift_bench_native_position(h, 1, &bad) == 1001);
    CHECK(km3_lift_bench_native_position(nullptr, 1, &p) == 1001);
    CHECK(km3_lift_bench_native_position(h, 2, &p) == 1001);
    CHECK(km3_lift_bench_native_position(h, 0, &p) == 0 && !p.applicable && !p.valid);
    Request(h, 1, 1);
    Wait([&] {
        Km3LiftDiagnostics d{};
        d.size = sizeof(d);
        d.abi_version = 1;
        return km3_lift_bench_diagnostics(h, 1, &d) == 0 && d.matched_reply_count > 0;
    });
    Request(h, 1, 6, 10, 0);
    CHECK(!Snap(h, 1).review_ready);
    CHECK(km3_lift_bench_native_position(h, 1, &p) == 0);
    CHECK(p.rejection_reason == 1 && p.predicted_nm > 87 && !p.target_sent);
    // Routine HOLD publication cannot erase the rejected target's prediction.
    SleepUntilMonotonic(MonotonicUs() + 30000);
    CHECK(km3_lift_bench_native_position(h, 1, &p) == 0 && p.predicted_nm > 87);
    CHECK(km3_lift_bench_request(h, 1, 11, 0, 0, 0) == 0);  // synchronous host ACK
    Request(h, 1, 6, .2, 0);
    CHECK(Snap(h, 1).review_ready && Snap(h, 1).review_seconds == 0);
    Request(h, 1, 8);
    Wait([&] { return !Snap(h, 1).moving; });
    CHECK(km3_lift_bench_native_position(h, 1, &p) == 0);
    CHECK(p.target_sent && p.arrival_observed && p.rejection_reason == 0);
    Request(h, 1, 7, -.2, 0);
    CHECK(Snap(h, 1).review_ready);
    Request(h, 1, 8);
    Wait([&] { return !Snap(h, 1).moving; });
    Request(h, 1, 3, 0, 0, 2);
    Wait([&] { return km3_lift_bench_close(h) == 0; });
    km3_lift_bench_destroy(h);
    std::puts("native position ABI1: frozen old PODs, actual config cache, bounded factory, "
              "final-torque rejection, relative/absolute arrival");
}

void ProfileReviewCacheGuards(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/profile-review-cache-guards");
    lift_bench::ConcurrencyProofSession session(config);
    for (auto& axis : session.axes_) {
        axis.quit = true;
        axis.worker.join();
    }
    auto& a = session.axes_[0];
    for (unsigned reason = 0; reason < 4; ++reason) {
        a.next.reset();
        a.stop = false;
        a.snapshot.busy = 0;
        a.snapshot.enabled = 1;
        a.snapshot.fresh = 1;
        a.snapshot.fault = a.snapshot.alarm = 0;
        a.snapshot.review_ready = 1;
        a.snapshot.position = a.review_anchor = 0;
        a.snapshot.feedback_us = MonotonicUs();
        a.review_us = MonotonicUs();
        a.parameters.review.ready = 1;
        if (reason == 1)
            a.review_us -= 30000001;
        if (reason == 2)
            a.snapshot.feedback_us -= 300001;
        if (reason == 3)
            a.snapshot.position = .001;
        Km3LiftProfileReview out{};
        out.size = sizeof(out);
        out.abi_version = 1;
        const auto tx = a.can->Stats().tx_frames;
        CHECK(session.Parameter(0, &out, &lift_bench::ParameterCache::review, 1) == 0);
        CHECK(out.ready == (reason == 0));
        CHECK(a.can->Stats().tx_frames == tx);
    }
}

void ProfileAndNodeIdAbi(Km3LiftConfig config, const std::string& evidence) {
    LogDirectory(config, evidence + "/profile-nodeid");
    void* h = km3_lift_bench_create(&config);
    CHECK(h);
    CHECK(km3_lift_bench_profile_abi_version() == 1);
    CHECK(km3_lift_bench_node_id_abi_version() == 1);
    CHECK(km3_lift_bench_trajectory_limit_abi_version() == 1);
    Wait([&] { return Snap(h, 0).fresh && Snap(h, 1).fresh; });
    Km3LiftProfileState p{};
    p.size = sizeof(p);
    p.abi_version = 1;
    CHECK(km3_lift_bench_profile(h, 0, &p) == 0);
    CHECK(p.source == 0 && p.calibration_valid && p.acceleration_mm_s2 == 50 &&
          p.deceleration_mm_s2 == 50);
    CHECK(p.acceleration_units_s2 == 1638400 && p.deceleration_units_s2 == 1638400 &&
          p.profile_type == 0);
    auto invalid = p;
    invalid.abi_version = 2;
    invalid.source = 999;
    CHECK(km3_lift_bench_profile(h, 0, &invalid) == 1001);
    CHECK(invalid.source == 999);
    CHECK(km3_lift_bench_profile(h, 1, &p) == 1001);
    Km3LiftTrajectoryLimitState limit{};
    limit.size = sizeof(limit);
    limit.abi_version = 1;
    CHECK(km3_lift_bench_trajectory_limit(h, 0, &limit) == 0);
    CHECK(!limit.applicable && !limit.torque_limit_count);
    CHECK(km3_lift_bench_trajectory_limit(h, 1, &limit) == 0);
    CHECK(limit.applicable && limit.axis == 1);
    Km3LiftProfileConfig c{};
    c.size = sizeof(c);
    c.abi_version = 1;
    c.acceleration_mm_s2 = 20;
    c.deceleration_mm_s2 = 30;
    for (unsigned reason = 0; reason < 5; ++reason) {
        auto bad = c;
        if (reason == 0)
            bad.acceleration_mm_s2 = 0;
        if (reason == 1)
            bad.deceleration_mm_s2 = -1;
        if (reason == 2)
            bad.acceleration_mm_s2 = std::nan("");
        if (reason == 3)
            bad.profile_type = 3;
        if (reason == 4)
            bad.reserved = 1;
        CHECK(km3_lift_bench_set_profile(h, 0, &bad) == 1001);
    }
    CHECK(km3_lift_bench_set_profile(h, 1, &c) == 1001);
    Request(h, 0, 1);
    Request(h, 0, 6, 1, 15);
    CHECK(Snap(h, 0).review_ready);
    std::atomic<bool> done{false}, query_error{false};
    std::thread reader([&] {
        while (!done) {
            Km3LiftProfileState copy{};
            copy.size = sizeof(copy);
            copy.abi_version = 1;
            if (km3_lift_bench_profile(h, 0, &copy))
                query_error = true;
        }
    });
    const auto completed = Snap(h, 0).commands_completed;
    CHECK(km3_lift_bench_set_profile(h, 0, &c) == 0);
    CHECK(!Snap(h, 0).review_ready);
    Wait([&] { return Snap(h, 0).commands_completed > completed; });
    done = true;
    reader.join();
    CHECK(!query_error);
    CHECK(km3_lift_bench_profile(h, 0, &p) == 0);
    CHECK(p.source == 1 && p.acceleration_mm_s2 == 20 && p.deceleration_mm_s2 == 30);
    CHECK(km3_lift_bench_request(h, 0, 8, 0, 0, 0) == 2005);
    Request(h, 0, 6, 1, 15);
    Km3LiftProfileReview frozen{};
    frozen.size = sizeof(frozen);
    frozen.abi_version = 1;
    CHECK(km3_lift_bench_profile_review(h, 0, &frozen) == 0);
    CHECK(frozen.ready && frozen.token && frozen.acceleration_mm_s2 == 20 &&
          frozen.deceleration_mm_s2 == 30);
    Request(h, 0, 3, 0, 0, 2);
    Km3LiftNodeIdRequest node{};
    node.size = sizeof(node);
    node.abi_version = 1;
    node.old_id = 1;
    node.new_id = 7;
    node.confirmations = 2;
    node.single_motor_confirmed = 1;
    for (unsigned reason = 0; reason < 6; ++reason) {
        auto bad = node;
        if (reason == 0)
            bad.new_id = 0;
        if (reason == 1)
            bad.new_id = 128;
        if (reason == 2)
            bad.new_id = 1;
        if (reason == 3)
            bad.old_id = 2;
        if (reason == 4)
            bad.confirmations = 1;
        if (reason == 5)
            bad.single_motor_confirmed = 0;
        CHECK(km3_lift_bench_configure_node_id(h, 0, &bad) == 1001);
    }
    CHECK(km3_lift_bench_configure_node_id(h, 1, &node) == 1001);
    CHECK(km3_lift_bench_configure_node_id(h, 0, &node) == 0);
    Km3LiftNodeIdOperation op{};
    op.size = sizeof(op);
    op.abi_version = 1;
    Wait([&] {
        CHECK(km3_lift_bench_node_id_operation(h, 0, &op) == 0);
        return op.operation_seq && op.stage == 6 && !op.active;
    });
    CHECK(op.phase == 2 && op.error == 0 && op.id_write_attempted && op.id_write_ack &&
          op.id_readback_confirmed);
    CHECK(op.save_attempted && op.save_ack && op.save_readback_valid &&
          op.save_readback_value == 1);
    CHECK(op.controls_frozen && op.reboot_required && !op.reboot_verified);
    CHECK(km3_lift_bench_configure_node_id(h, 0, &node) == 2005);
    CHECK(km3_lift_bench_set_profile(h, 0, &c) == 2005);
    CHECK(km3_lift_bench_request(h, 0, 1, 0, 0, 0) == 2005);
    std::uint64_t seq = 0;
    std::int32_t result = -1;
    CHECK(km3_lift_bench_action_result(h, 0, 19, &seq, &result) == 0);
    CHECK(seq && result == 0);
    Request(h, 0, 2);
    Request(h, 0, 3, 0, 0, 2);
    Request(h, 1, 3, 0, 0, 2);
    Wait([&] { return km3_lift_bench_close(h) == 0; });
    km3_lift_bench_destroy(h);
    unsigned id_writes = 0, save_writes = 0;
    for (const auto& f : Frames(evidence + "/profile-nodeid/A/frames.jsonl"))
        if (f.tx && f.frame.data[0] != 0x40) {
            const auto idx = f.frame.data[1] | (unsigned(f.frame.data[2]) << 8);
            id_writes += idx == 0x200c;
            save_writes += idx == 0x1010;
            CHECK(idx != 0x6085 && idx != 0x605a);
        }
    CHECK(id_writes == 1 && save_writes == 1);
    std::puts("M28 typed profile/ID ABI: independent caches, frozen review, one write/save, "
              "pending human power-cycle");
}

int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "--signal-fixture")
        return HelperSignalFixture(argv[2], argv[3], argv[4]);
    if (argc >= 2 && std::strcmp(argv[1], "--helper") == 0) {
        if (std::getenv("KM3_BENCH_TEST_PENDING_TERMINAL")) {
            sigset_t mask;
            CHECK(::sigprocmask(SIG_SETMASK, nullptr, &mask) == 0);
            CHECK(sigismember(&mask, SIGINT) == 1 && sigismember(&mask, SIGTSTP) == 1);
            CHECK(::kill(::getpid(), SIGINT) == 0);
            CHECK(::kill(::getpid(), SIGTSTP) == 0);
            std::puts("PREEXEC terminal_signals_pending=1");
        }
        std::puts("FAKE_VENDOR_STDOUT");
        std::fprintf(stderr, "FAKE_VENDOR_STDERR\n");
        std::fflush(nullptr);
        const char* helper = std::getenv("KM3_BENCH_TEST_CONSOLE_HELPER");
        if (helper)
            ::execv(helper, argv);
        return 127;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    CHECK(argc == 2);
    char path[] = "/tmp/km3-lift-bench-test-XXXXXX";
    CHECK(::mkdtemp(path) != nullptr);
    const char* configured_evidence = std::getenv("KM3_BENCH_TEST_EVIDENCE");
    const std::string evidence = configured_evidence ? configured_evidence : path;
    std::filesystem::create_directories(evidence);
    std::ofstream metrics(evidence + "/cadence.jsonl");
    std::ofstream stops(evidence + "/stop-evidence.jsonl");
    Km3LiftConfig c{};
    c.size = sizeof(c);
    c.abi_version = 2;
    c.device_type = 41;
    c.channel_a = 1;
    c.channel_b = 0;
    c.mock = 1;
    c.node_a = 1;
    c.joint_b = 3;
    c.mm_per_rev = 4;
    c.min_mm = -1000;
    c.max_mm = 1000;
    c.min_deg = -180;
    c.max_deg = 180;
    c.kp = 3;
    c.kd = 1;
    c.max_speed_rad_s = .1;
    c.torque_limit_nm = 2.1;
    std::strncpy(c.log_dir, evidence.c_str(), sizeof(c.log_dir) - 1);
    if (std::strcmp(argv[1], "--zero-fixture") == 0) {
        MechanicalZeroCaptureAbi(c, evidence);
        MechanicalZeroQueuedCancellation(c, evidence);
        std::printf("zero fixture: %u checks passed\n", checks);
        return 0;
    }
    FeedbackSpeedGuardSessionProof(c, evidence);
    QuantizedExitProof(c, evidence);
    ReleaseWithConcurrentDsoQueries(c, evidence);
    if (std::strcmp(argv[1], "--motion-exit-fixture") == 0) {
        std::printf("motion exit fixture: %u checks passed\n", checks);
        return 0;
    }
    if (std::strcmp(argv[1], "--feedback-speed-fixture") == 0) {
        std::printf("feedback speed fixture: %u checks passed\n", checks);
        return 0;
    }
    NativePositionAbi(c, evidence);
    ProfileReviewCacheGuards(c, evidence);
    ProfileAndNodeIdAbi(c, evidence);
    LinearMmSpeedAbi(c, evidence);
    MechanicalZeroAndSpeedAbi(c, evidence);
    MechanicalZeroCaptureAbi(c, evidence);
    MechanicalZeroQueuedCancellation(c, evidence);
    ReviewGenerationProof(c, evidence);
    DiagnosticsObservationProof(c, evidence);
    EnableCaptureAdmissionAndCancellation(c, evidence);
    DisablePriorityInProductionRun(c, evidence);
    HelperConsoleIsolation(argv[1], evidence);
    QuarantinePublishAdmission(c, evidence);
    CHECK(km3_lift_bench_abi_version() == 2);
    auto invalid = c;
    invalid.abi_version = 1;
    CHECK(km3_lift_bench_create(&invalid) == nullptr);
    invalid = c;
    invalid.abi_version = 3;
    CHECK(km3_lift_bench_create(&invalid) == nullptr);
    for (unsigned which = 0; which < 12; ++which) {
        invalid = c;
        const auto untouched = evidence + "/invalid-native-must-not-exist";
        LogDirectory(invalid, untouched);
        switch (which) {
        case 0:
            invalid.node_a = 0;
            break;
        case 1:
            invalid.node_a = 128;
            break;
        case 2:
            invalid.joint_b = 0;
            break;
        case 3:
            invalid.joint_b = 7;
            break;
        case 4:
            invalid.device_type = 43;
            break;
        case 5:
            invalid.device_type = 42;
            break;
        case 6:
            invalid.channel_a = 2;
            break;
        case 7:
            invalid.channel_b = 2;
            break;
        case 8:
            invalid.channel_b = invalid.channel_a;
            break;
        case 9:
            invalid.kp = std::numeric_limits<double>::quiet_NaN();
            break;
        case 10:
            invalid.max_deg = 720;
            break;
        case 11:
            invalid.mock = 2;
            break;
        }
        CHECK(km3_lift_bench_create(&invalid) == nullptr);
        CHECK(!std::filesystem::exists(untouched));
    }
    invalid = c;
    invalid.mock = 0;
    CHECK(km3_lift_bench_create(&invalid) == nullptr);
    for (unsigned which = 0; which < 3; ++which) {
        invalid = c;
        invalid.mock = 0;
        std::strcpy(invalid.serial, "FAKE-CARD");
        std::strcpy(invalid.helper_path, "/invalid/never-executed-helper");
        std::strcpy(invalid.ownership_directory, "/tmp");
        const auto untouched = evidence + "/invalid-must-not-exist";
        std::strncpy(invalid.log_dir, untouched.c_str(), sizeof(invalid.log_dir) - 1);
        if (which == 0)
            invalid.kp = 0;
        if (which == 1)
            invalid.kd = 0;
        if (which == 2)
            invalid.max_speed_rad_s = 65.01;
        CHECK(km3_lift_bench_create(&invalid) == nullptr);
        CHECK(!std::filesystem::exists(untouched));  // constructor/helper/USB never reached
    }
    invalid = c;
    invalid.max_speed_rad_s = 65;
    invalid.kp = 500;
    invalid.kd = 5;
    LogDirectory(invalid, evidence + "/protocol-range");
    void* protocol_range = km3_lift_bench_create(&invalid);
    CHECK(protocol_range);
    km3_lift_bench_destroy(protocol_range);
    const auto sdo_directory = evidence + "/sdo-timeout";
    LogDirectory(c, sdo_directory);
    void* h = km3_lift_bench_create(&c);
    CHECK(h != nullptr);
    Wait([&] { return Snap(h, 0).fresh && Snap(h, 1).fresh; });
    Request(h, 0, KM3_LIFT_ENABLE);
    Request(h, 1, KM3_LIFT_ENABLE);
    Wait([&] { return Snap(h, 0).enabled && Snap(h, 1).enabled; });
    Request(h, 0, KM3_LIFT_CALIBRATE, 8);
    Request(h, 0, KM3_LIFT_REVIEW_RELATIVE, 1, 15);
    CHECK(Snap(h, 0).review_speed == 2);  // 15 rpm * LIVE 8 mm/rev / 60, C++ only
    CHECK(Snap(h, 0).review_input_speed == 15);
    CHECK(Snap(h, 0).review_motor_units == 16384);
    Request(h, 0, KM3_LIFT_CALIBRATE, 4);
    Request(h, 0, KM3_LIFT_REVIEW_RELATIVE, 2, .2);
    CHECK(Snap(h, 0).review_ready);
    const auto before_a = Snap(h, 0).commands_completed, before_b = Snap(h, 1).commands_completed;
    CHECK(km3_lift_bench_execute_both(h) == 2005);  // one absent review: neither admitted
    SleepUntilMonotonic(MonotonicUs() + 20000);
    CHECK(Snap(h, 0).commands_completed == before_a && Snap(h, 1).commands_completed == before_b);
    Request(h, 1, KM3_LIFT_REVIEW_RELATIVE, 10, 1);
    CHECK(Snap(h, 1).review_ready);
    CHECK(km3_lift_bench_execute_both(h) == 0);
    CHECK(km3_lift_bench_execute_both(h) == 2005);
    Wait([&] { return Snap(h, 0).moving && Snap(h, 1).position > 9; });
    CHECK(Snap(h, 0).review_motor_units == 65536);
    const auto sends = Snap(h, 1).tx_count;
    const auto sdo_start = MonotonicUs();
    Request(h, 0, KM3_LIFT_MOCK_SDO_DELAY, 150000);  // independent A SDO exceeds deadline
    Wait([&] { return Snap(h, 0).alarm; });
    CHECK(Snap(h, 1).tx_count > sends);
    CHECK(Snap(h, 1).enabled && Snap(h, 1).position > 9);
    CHECK(!Snap(h, 1).alarm);
    SleepUntilMonotonic(MonotonicUs() + 200000);
    const auto sdo_end = MonotonicUs();
    const auto stop_start = MonotonicUs();
    const auto sdo_stop = StopAxis(h, sdo_directory);
    RecordStop(stops, "A_SDO_timeout_B_stop", sdo_directory + "/B/frames.jsonl", sdo_stop);
    CHECK(MonotonicUs() - stop_start < 100000);
    CHECK(Snap(h, 1).enabled);  // stop holds, never disable
    CHECK(km3_lift_bench_request(h, 1, KM3_LIFT_DISABLE, 0, 0, 1) == 2005);
    Request(h, 1, KM3_LIFT_DISABLE, 0, 1, 2);
    Wait([&] { return !Snap(h, 1).enabled; });
    CHECK(km3_lift_bench_close(h) != 0);  // A quarantined/unknown cannot claim safe close
    std::printf("P65 max_tx_gap_us (including enable startup)=%llu\n",
                static_cast<unsigned long long>(Snap(h, 1).max_tx_gap_us));
    km3_lift_bench_destroy(h);
    Metrics(metrics, "A_SDO_timeout_B_move_and_hold", sdo_directory + "/B/frames.jsonl", sdo_start,
            sdo_end);
    CHECK(km3_lift_bench_create(&c) == nullptr);  // same timed-out target stays isolated
    SdoOverlap(c, evidence + "/sdo-overlap", stops, metrics);
    SdoOverlap(c, evidence + "/shared-sdo-overlap", stops, metrics, argv[1]);
    // Fresh session for fault independence and successful safe close.
    std::strcpy(c.serial, "FAULT-INDEPENDENCE-FAKE");  // a separate emulated card
    const auto fault_directory = evidence + "/fault";
    LogDirectory(c, fault_directory);
    h = km3_lift_bench_create(&c);
    CHECK(h);
    Wait([&] { return Snap(h, 0).fresh && Snap(h, 1).fresh; });
    Request(h, 0, KM3_LIFT_ENABLE);
    Request(h, 1, KM3_LIFT_ENABLE);
    Wait([&] { return Snap(h, 1).enabled; });
    Request(h, 1, KM3_LIFT_REVIEW_RELATIVE, 10, 1);
    Request(h, 1, KM3_LIFT_EXECUTE);
    Wait([&] { return Snap(h, 1).position > 9; });
    const auto fault_position = Snap(h, 1).position;
    const auto fault_sends = Snap(h, 1).tx_count;
    const auto fault_start = MonotonicUs();
    Request(h, 0, KM3_LIFT_MOCK_FAULT);
    Wait([&] { return Snap(h, 0).alarm; });
    CHECK(!Snap(h, 1).alarm);
    CHECK(Snap(h, 1).enabled);
    CHECK(Snap(h, 1).enabled && Snap(h, 1).position > 9);
    SleepUntilMonotonic(MonotonicUs() + 400000);
    CHECK(!Snap(h, 1).moving && Snap(h, 1).position == fault_position);
    CHECK(Snap(h, 1).tx_count > fault_sends);
    CHECK(Snap(h, 0).alarm);
    const auto fault_end = MonotonicUs();
    const auto fault_stop = StopAxis(h, fault_directory);
    RecordStop(stops, "A_fault_B_moving_then_independent_stop", fault_directory + "/B/frames.jsonl",
               fault_stop);
    CHECK(Snap(h, 0).alarm);  // B Stop never acknowledges or clears A's fault
    CHECK(!Snap(h, 1).alarm && Snap(h, 1).enabled && !Snap(h, 1).moving);
    CHECK(km3_lift_bench_stop_all(h) == 0);
    Wait([&] { return !Snap(h, 0).moving && !Snap(h, 1).moving; });
    CHECK(km3_lift_bench_close(h) == 2002);
    CHECK(Snap(h, 1).enabled);
    Request(h, 1, KM3_LIFT_DISABLE, 0, 1, 2);
    Wait([&] { return !Snap(h, 1).enabled; });
    Wait([&] { return km3_lift_bench_close(h) == 0; });
    CHECK(km3_lift_bench_close(h) == 0);
    km3_lift_bench_destroy(h);
    Metrics(metrics, "A_fault_B_move_then_hold", fault_directory + "/B/frames.jsonl", fault_start,
            fault_end);
    // M14 replaces the two independent-card hang claims with one shared
    // helper, channel-correct traffic, then both channels Unknown after a hang.
    std::array<LysConfig, 2> configs;
    for (unsigned i = 0; i < 2; ++i) {
        configs[i].device_type = 41;
        configs[i].channel = i ? 0 : 1;
        configs[i].mode = i ? LysMode::Fd : LysMode::Classic;
        configs[i].serial = "FAKE-CARD";
    }
    // Force socketpair parent ends onto destination fd198; all inherited
    // parent closes must precede either dup2 or A's socket would be destroyed.
    std::vector<int> occupied_fds;
    for (;;) {
        const int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        CHECK(fd >= 0);
        occupied_fds.push_back(fd);
        if (fd >= 195)
            break;
    }
    auto shared = lift_bench::MakeSharedIsolatedCan(
        configs, argv[1], "dual",
        {evidence + "/shared-A-sdk.jsonl", evidence + "/shared-B-sdk.jsonl"});
    CHECK(shared.channels[0]->Open());
    CHECK(shared.channels[1]->Open());
    for (int fd : occupied_fds) CHECK(::close(fd) == 0);
    pmp4010::LinearConfig linear_config;
    linear_config.node_id = 1;
    linear_config.mm_per_motor_rev = 4;
    linear_config.min_mm = -50;
    linear_config.max_mm = 50;
    pmp4010::LinearSession linear(*shared.channels[0], linear_config);
    CHECK(linear.Open());
    drivers::p65max_s::Config pc;
    pc.lift.present = true;
    pc.lift.direction = 1;
    pc.lift.reduction_ratio = 1;
    pc.lift.deg = {true, -30, 30, .1};
    drivers::p65max_s::Controller controller(*shared.channels[1], pc);
    auto tick = [&] {
        (void)controller.Tick(MonotonicUs());
        SleepUntilMonotonic(MonotonicUs() + 1000);
    };
    Wait([&] {
        tick();
        return controller.Snapshot(MonotonicUs()).fresh;
    });
    CHECK(controller.Enable(MonotonicUs()));
    Wait([&] {
        tick();
        return controller.Snapshot(MonotonicUs()).enabled;
    });
    CHECK(controller.SetTargetDeg(10, MonotonicUs()));
    const auto timing_before = lift_bench::ReadIsolatedSdkTiming(*shared.channels[0]);
    CHECK(timing_before);
    const auto shared_start = MonotonicUs();
    std::atomic<bool> polling{true};
    std::thread a_poll([&] {
        while (polling) {
            (void)linear.Poll();
            SleepUntilMonotonic(MonotonicUs() + 20000);
        }
    });
    for (unsigned i = 0; i < 200; ++i) tick();
    polling = false;
    a_poll.join();
    const auto shared_end = MonotonicUs();
    const auto timing_after = lift_bench::ReadIsolatedSdkTiming(*shared.channels[0]);
    CHECK(timing_after);
    std::ofstream timing_log(evidence + "/shared-sdk-timing.jsonl");
    timing_log << "{\"scenario\":\"single_card_dual_channels\",\"window_start_us\":" << shared_start
               << ",\"window_end_us\":" << shared_end
               << ",\"scope\":\"injected SDK, child process common mutex\",\"calls\":"
               << timing_after.value().calls - timing_before.value().calls
               << ",\"max_hold_us_cumulative\":" << timing_after.value().max_hold_us
               << ",\"admission_timeouts\":"
               << timing_after.value().admission_timeouts - timing_before.value().admission_timeouts
               << ",\"overruns\":" << timing_after.value().overruns - timing_before.value().overruns
               << ",\"hold_histogram_delta\":[";
    for (unsigned i = 0; i < 8; ++i)
        timing_log << (i ? "," : "")
                   << timing_after.value().hold_histogram[i] -
                          timing_before.value().hold_histogram[i];
    timing_log << "]}\n";
    timing_log.flush();
    CHECK(controller.Snapshot(MonotonicUs()).native_target_sent);
    CHECK(controller.Snapshot(MonotonicUs()).native_arrival_observed);
    CHECK(!shared.failure->load());
    std::atomic<int> hung_result{-1};
    const auto launch = MonotonicUs();
    std::thread stuck([&] {
        CanFrame f;
        f.id = 0x7FF;
        hung_result = static_cast<int>(shared.channels[0]->Send(f).code());
    });
    const auto entered = AwaitSdkEntry(evidence + "/shared-A-sdk.jsonl", launch, hung_result);
    const auto before_hang_tx = shared.channels[1]->Stats().tx_frames;
    CHECK(controller.Stop(MonotonicUs()));
    for (unsigned i = 0; i < 30; ++i) tick();
    stuck.join();
    CHECK(shared.failure->load() == static_cast<int>(ErrorCode::ECommandTimeout));
    CHECK(hung_result == static_cast<int>(ErrorCode::ECommandTimeout));
    CHECK(!shared.channels[0]->Send(CanFrame{}));
    CHECK(!shared.channels[1]->Send(CanFrame{}));
    CHECK(shared.channels[1]->Stats().tx_frames == before_hang_tx);
    // Exact Session snapshot propagation, without adding a production test hook.
    auto failure_config = c;
    LogDirectory(failure_config, evidence + "/shared-failure-snapshot");
    lift_bench::ConcurrencyProofSession failure_session(failure_config);
    for (auto& axis : failure_session.axes_) {
        axis.quit = true;
        axis.worker.join();
    }
    failure_session.shared_failure_ = shared.failure;
    for (unsigned i = 0; i < 2; ++i) {
        Km3LiftSnapshot snapshot{};
        snapshot.size = sizeof(snapshot);
        CHECK(failure_session.Snapshot(i, &snapshot) == 0);
        CHECK(!snapshot.online && !snapshot.fresh && snapshot.alarm && !snapshot.review_ready);
        CHECK(snapshot.error == static_cast<int>(ErrorCode::ECommandTimeout));
    }
    CHECK(failure_session.Close() != 0);
    stops << "{\"scenario\":\"shared_SDK_hang_both_Unknown\",\"sdk_pid\":" << entered.pid
          << ",\"sdk_entered_us\":" << entered.us << ",\"observed_failure_us\":" << MonotonicUs()
          << ",\"B_stop_confirmed\":false,\"channels_invalidated\":2}\n";
    (void)shared.channels[0]->Close();
    (void)shared.channels[1]->Close();
    // Raw traces cannot cross channels; A never parses FD feedback and B sees
    // only FD frames. Both streams used the same one-card SDK owner.
    for (const auto& f : Frames(evidence + "/shared-A-sdk.jsonl", true)) CHECK(!f.frame.fd);
    for (const auto& f : Frames(evidence + "/shared-B-sdk.jsonl", true)) CHECK(f.frame.fd);
    Metrics(metrics, "single_card_dual_channels", evidence + "/shared-B-sdk.jsonl", shared_start,
            shared_end, true);
    CHECK(::waitpid(-1, nullptr, WNOHANG) == -1);  // no leaked helpers/zombies
    if (!configured_evidence)
        std::filesystem::remove_all(path);
    else
        std::filesystem::remove(path);
    std::printf("lift_bench: %u checks passed; dual motion, atomic admission, SDO timeout, fault, "
                "HOLD stop, shared helper failure and cleanup\n",
                checks);
}
