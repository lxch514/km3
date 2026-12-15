#include "discovery.hpp"
#include "isolated_can.hpp"
#include "lift_bench_c.h"
#include "mock_can.hpp"
#include "p65max_s_driver.hpp"
#include "parameter_cache.hpp"
#include "pmp4010_linear.hpp"
#include "transport_handoff_c.h"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <optional>
#include <thread>

namespace km3::lift_bench {
namespace {
namespace p65 = drivers::p65max_s;
using pmp4010::LinearReview;
using pmp4010::LinearSession;
int Code(Status s) {
    return static_cast<int>(s.code());
}
enum class LinearSpeedUnit { MotorRpm, MillimetersPerSecond };
struct Request {
    std::uint32_t action = 0, confirmations = 0;
    double value = 0, speed = 0;
    std::uint64_t generation = 0;
    LinearSpeedUnit linear_speed_unit = LinearSpeedUnit::MotorRpm;
    Km3LiftNodeIdRequest node_id{};
};
class LoggedCan final : public ICanDevice {
public:
    LoggedCan(std::unique_ptr<ICanDevice> can, const std::string& dir, std::string serial)
        : can_(std::move(can)), serial_(std::move(serial)),
          log_(dir + "/frames.jsonl", std::ios::app) {
        if (!log_)
            throw std::runtime_error("无法创建逐帧日志");
    }
    const std::string& LogicalName() const noexcept override { return can_->LogicalName(); }
    CanBackend Backend() const noexcept override { return can_->Backend(); }
    CanCapabilities Capabilities() const override { return can_->Capabilities(); }
    Status Open() noexcept override { return can_->Open(); }
    Status Close() noexcept override { return can_->Close(); }
    bool IsOpen() const noexcept override { return can_->IsOpen(); }
    DeviceStatus StatusOf() const override { return can_->StatusOf(); }
    Status Send(const CanFrame& f) noexcept override {
        auto s = can_->Send(f);
        Record("TX", f, Code(s));
        if (s) {
            const auto now = MonotonicUs();
            if (last_tx_)
                max_gap_ = std::max(max_gap_, now - last_tx_);
            last_tx_ = now;
        }
        return log_ ? s
                    : Status(ErrorCode::EDeviceError);  // may have sent; driver must never retry
    }
    Result<CanFrame> Receive(int t) override {
        auto r = can_->Receive(t);
        if (r)
            Record("RX", r.value(), 0);
        if (!log_)
            return Result<CanFrame>::Err(ErrorCode::EDeviceError);
        return r;
    }
    Status SetFilters(const std::vector<CanFilter>& f) override { return can_->SetFilters(f); }
    CanBusStats Stats() const override { return can_->Stats(); }
    Status RecoverFromBusOff() override { return can_->RecoverFromBusOff(); }
    MockCan* Mock() { return dynamic_cast<MockCan*>(can_.get()); }
    std::uint64_t MaxGap() const { return max_gap_; }

private:
    void Record(const char* direction, const CanFrame& f, int error) noexcept {
        log_ << "{\"mono_us\":" << MonotonicUs() << ",\"serial\":\"" << serial_
             << "\",\"direction\":\"" << direction << "\",\"id\":" << f.id
             << ",\"dlc\":" << unsigned(f.dlc) << ",\"fd\":" << f.fd
             << ",\"brs\":" << f.bitrate_switch << ",\"extended\":" << f.extended
             << ",\"remote\":" << f.remote << ",\"error\":" << error << ",\"bytes\":\"";
        for (unsigned i = 0; i < f.dlc && i < 64; ++i)
            log_ << std::hex << std::setw(2) << std::setfill('0') << unsigned(f.data[i]);
        log_ << std::dec << "\"}\n";
        log_.flush();
    }
    std::unique_ptr<ICanDevice> can_;
    std::string serial_;
    std::ofstream log_;
    std::uint64_t last_tx_ = 0, max_gap_ = 0;
};
struct Axis {
    std::mutex mutex;
    std::optional<Request> next;
    std::atomic<bool> stop{false}, quit{false};
    std::thread worker;
    Km3LiftSnapshot snapshot{};
    Km3LiftDiagnostics diagnostics{};
    Km3LiftMotionState motion{};
    Km3LiftZeroOperation zero{};
    Km3LiftFaultStatus faults{};
    ParameterCache parameters{};
    bool reset_pending = false;
    std::atomic<bool> release_requested{false}, producer_stopped{false};
    std::array<std::uint64_t, 20> completed{};
    std::array<std::int32_t, 20> results{};
    std::unique_ptr<LoggedCan> can;
    std::unique_ptr<LinearSession> linear;
    std::unique_ptr<p65::Controller> rotary;
    LinearReview linear_review{};
    p65::Review rotary_review{};
    std::uint64_t review_us = 0, generation = 1;
    double review_anchor = 0;
    const char* review_input_speed_unit = "unknown";
    std::ofstream operations, data;
    std::uint64_t last_data_us = 0;
};
class Session {
public:
    explicit Session(const Km3LiftConfig& config, uint32_t arrival_timeout_ms = 30000,
                     SharedIsolatedChannels injected = {})
        : config_(config), target_key_(LiftTargetKey(config)) {
        if (IsLiftTargetQuarantined(target_key_, config.node_a))
            throw std::runtime_error("SDO 目标已隔离，禁止新会话重新探测");
        auto channels = std::move(injected.channels);
        shared_failure_ = std::move(injected.failure);
        if (!config.mock && !channels[0] && !channels[1]) {
            std::array<LysConfig, 2> configs;
            std::array<std::string, 2> raw;
            // Explicit standalone bench configuration; snapshot once before
            // helper/worker startup. The HAL validates topology before USB open.
            const char* fixed_port = std::getenv("KM3_LIFT_FIXED_FD2_PORT");
            const std::string fixed_fd2_port = fixed_port ? fixed_port : "";
            for (unsigned i = 0; i < 2; ++i) {
                auto& lc = configs[i];
                lc.logical = i ? "P65" : "PMMP";
                lc.serial = config.serial;
                lc.device_type = config.device_type;
                lc.channel = i ? config.channel_b : config.channel_a;
                lc.mode = i ? LysMode::Fd : LysMode::Classic;
                lc.ownership_directory = config.ownership_directory;
                if (fixed_port) {
                    lc.capability_source = LysCapabilitySource::UserConfiguredFd2;
                    lc.fixed_fd2_physical_port = fixed_fd2_port;
                    lc.serial.clear();  // This mode deliberately does not query unique IDs.
                }
                raw[i] =
                    std::string(config.log_dir) + (i ? "/B/raw-sdk.jsonl" : "/A/raw-sdk.jsonl");
            }
            auto transport = MakeSharedIsolatedCan(configs, config.helper_path, {}, raw);
            channels = std::move(transport.channels);
            shared_failure_ = std::move(transport.failure);
        }
        for (unsigned i = 0; i < 2; ++i) {
            auto& a = axes_[i];
            const auto dir = std::string(config.log_dir) + "/" + (i ? "B" : "A");
            std::filesystem::create_directories(dir);
            a.operations.open(dir + "/operations.jsonl");
            a.data.open(dir + "/data.jsonl");
            if (!a.operations || !a.data)
                throw std::runtime_error("无法创建数据日志");
            const std::string serial = config.serial;
            std::unique_ptr<ICanDevice> can;
            if (config.mock && !channels[i])
                can = std::make_unique<MockCan>(
                    i != 0, static_cast<std::uint8_t>(i ? config.joint_b : config.node_a));
            else
                can = std::move(channels[i]);
            a.can = std::make_unique<LoggedCan>(std::move(can), dir, serial);
            a.snapshot.size = sizeof(Km3LiftSnapshot);
            a.diagnostics.size = sizeof(Km3LiftDiagnostics);
            a.diagnostics.abi_version = KM3_LIFT_DIAGNOSTICS_ABI;
            a.diagnostics.axis = i;
            a.diagnostics.applicable = i;
            a.motion.size = sizeof(Km3LiftMotionState);
            a.motion.abi_version = KM3_LIFT_MOTION_ABI;
            a.motion.axis = i;
            a.motion.applicable = i;
            a.zero.size = sizeof(Km3LiftZeroOperation);
            a.zero.abi_version = KM3_LIFT_ZERO_OPERATION_ABI;
            a.zero.axis = i;
            a.zero.applicable = i;
            std::strncpy(a.snapshot.serial, serial.c_str(), 63);
            if (!i) {
                pmp4010::LinearConfig c;
                c.node_id = static_cast<std::uint8_t>(config.node_a);
                c.motion_stationary_tolerance_mm = 0.001;  // Bench-only 1 micrometre policy.
                c.zero_stationary_tolerance_mm = 0.001;
                c.acceleration_mm_s2 = c.deceleration_mm_s2 = 50;
                c.mm_per_motor_rev = config.mm_per_rev;
                c.min_mm = config.min_mm;
                c.max_mm = config.max_mm;
                a.linear = std::make_unique<LinearSession>(*a.can, c);
            } else {
                p65::Config c;
                c.native_arrival_timeout_us = uint64_t(arrival_timeout_ms) * 1000;
                c.joint_id = static_cast<std::uint8_t>(config.joint_b);
                c.lift.present = true;
                c.lift.deg.present = true;
                c.lift.deg.range_min = config.min_deg;
                c.lift.deg.range_max = config.max_deg;
                c.lift.deg.tolerance = 0.1;
                c.lift.reduction_ratio = 1;
                c.lift.direction = 1;
                c.kp = config.kp;
                c.kd = config.kd;
                c.max_speed_rad_s = config.max_speed_rad_s;
                c.torque_limit_nm = config.torque_limit_nm;
                a.diagnostics.special_reply_policy = static_cast<uint32_t>(c.special_reply_policy);
                a.rotary = std::make_unique<p65::Controller>(*a.can, c);
            }
        }
        // All construction and log validation precede thread creation.
        try {
            for (unsigned i = 0; i < 2; ++i) axes_[i].worker = std::thread([this, i] { Run(i); });
        } catch (...) {
            Shutdown();
            throw;
        }
    }
    ~Session() { Shutdown(); }
    int RequestAxis(unsigned index, const Request& r) {
        if (index == 1 && r.action == KM3_LIFT_RESET && r.confirmations != 2)
            return 2005;
        if (closed_)
            return 2001;
        if (index > 1)
            return 1001;
        if (releasing_)
            return 2005;
        if ((r.action == KM3_LIFT_ENABLE_WITH_CAPTURE ||
             r.action == KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE) &&
            (index != 1 || r.confirmations != 2)) {
            return 2005;
        }
        // Close is a one-way admission latch on the serialized UI/C ABI thread.
        // Workers never read it. Keep only stop, alarm acknowledgement and the
        // operator's separately confirmed disable available while exiting.
        if (closing_ && r.action != KM3_LIFT_STOP && r.action != KM3_LIFT_ACK_ALARM &&
            r.action != KM3_LIFT_DISABLE)
            return 2005;
        auto& a = axes_[index];
        if (r.action == KM3_LIFT_STOP) {
            a.stop = true;
            return 0;  // Request accepted; not physical stop/withdrawal of an admitted frame.
        }
        std::lock_guard<std::mutex> lock(a.mutex);
        if (a.parameters.node.controls_frozen && r.action != KM3_LIFT_DISABLE &&
            r.action != KM3_LIFT_ACK_ALARM)
            return 2005;
        if (r.action == KM3_LIFT_ACK_ALARM) {
            a.snapshot.alarm = 0;
            return 0;
        }
        if (a.next || a.snapshot.busy || a.stop.load())
            return 2002;
        if (r.action == KM3_LIFT_EXECUTE && !Admissible(a))
            return 2005;
        if ((r.action == KM3_LIFT_DISABLE || r.action == KM3_LIFT_MECHANICAL_ZERO) &&
            r.confirmations != 2)
            return 2005;
        if (r.action < KM3_LIFT_ENABLE || r.action > KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE) {
            return 1001;
        }
        if (!config_.mock &&
            (r.action == KM3_LIFT_MOCK_FAULT || r.action == KM3_LIFT_MOCK_SDO_DELAY))
            return 2005;
        if (r.action == KM3_LIFT_ZERO || r.action == KM3_LIFT_CALIBRATE ||
            r.action == KM3_LIFT_MECHANICAL_ZERO ||
            r.action == KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE || r.action == KM3_LIFT_DISABLE ||
            r.action == KM3_LIFT_RESET)
            InvalidateLocked(a);
        if (r.action == KM3_LIFT_EXECUTE)
            a.snapshot.review_ready = 0;
        a.next = r;
        a.next->generation = a.generation;
        if (r.action == KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE) {
            const auto sequence = a.zero.operation_seq + 1;
            a.zero = {};
            a.zero.size = sizeof(a.zero);
            a.zero.abi_version = KM3_LIFT_ZERO_OPERATION_ABI;
            a.zero.axis = index;
            a.zero.applicable = 1;
            a.zero.operation_seq = sequence;
            a.zero.started_us = MonotonicUs();
            a.zero.active = 1;
            a.zero.stage = static_cast<uint32_t>(p65::ZeroStage::Requested);
        }
        return 0;
    }
    int QueueParameters(unsigned i, const Km3LiftProfileConfig* profile,
                        const Km3LiftNodeIdRequest* node) {
        if (i != 0 || (profile ? !ValidProfile(profile) : !ValidNodeRequest(node, config_.node_a)))
            return 1001;
        if (closed_ || closing_)
            return 2005;
        auto& a = axes_[0];
        std::lock_guard<std::mutex> lock(a.mutex);
        if (a.parameters.node.controls_frozen)
            return 2005;
        if (a.next || a.snapshot.busy || a.stop || a.snapshot.moving)
            return 2002;
        InvalidateLocked(a);
        Request r;
        r.action = profile ? 18u : 19u;
        r.generation = a.generation;
        if (profile) {
            r.value = profile->acceleration_mm_s2;
            r.speed = profile->deceleration_mm_s2;
        } else {
            r.node_id = *node;
            QueueNodeId(a.parameters, *node);
        }
        a.next = r;
        return 0;
    }
    template <class T>
    int Parameter(unsigned i, T* out, T ParameterCache::*field, unsigned version,
                  bool linear_only = true) {
        if (i > 1 || (linear_only && i != 0) || !out || out->size != sizeof(*out) ||
            out->abi_version != version)
            return 1001;
        std::lock_guard<std::mutex> lock(axes_[i].mutex);
        *out = axes_[i].parameters.*field;
        if constexpr (std::is_same_v<T, Km3LiftProfileReview>)
            out->ready = out->ready && Admissible(axes_[i]);
        return 0;
    }
    int Both() {
        if (closed_)
            return 2001;
        if (closing_)
            return 2005;
        std::scoped_lock lock(axes_[0].mutex, axes_[1].mutex);
        if (!Admissible(axes_[0]) || !Admissible(axes_[1]))
            return 2005;
        // This is the admission barrier: neither worker can observe either queue
        // until both assignments and review consumption have completed.
        for (auto& a : axes_) {
            a.next = Request{KM3_LIFT_EXECUTE, 0, 0, 0, a.generation};
            a.snapshot.review_ready = 0;
        }
        return 0;
    }
    int InvalidateReview(unsigned i) {
        if (closed_)
            return 2001;
        if (i > 2)
            return 1001;
        if (i == 2) {
            std::scoped_lock lock(axes_[0].mutex, axes_[1].mutex);
            for (auto& a : axes_) InvalidateLocked(a);
        } else {
            std::lock_guard<std::mutex> lock(axes_[i].mutex);
            InvalidateLocked(axes_[i]);
        }
        return 0;
    }
    int StopAll() {
        std::scoped_lock lock(axes_[0].mutex, axes_[1].mutex);
        for (auto& a : axes_) {
            a.stop = true;
            CancelQueuedZeroLocked(a);
            a.next.reset();
            InvalidateLocked(a);
        }
        return 0;
    }
    int ActionResult(unsigned i, unsigned action, std::uint64_t* completion, std::int32_t* result) {
        if (i > 1 || action < 1 || action > 19 || (completion == nullptr) || (result == nullptr)) {
            return 1001;
        }
        std::lock_guard<std::mutex> lock(axes_[i].mutex);
        *completion = axes_[i].completed[action];
        *result = axes_[i].results[action];
        return 0;
    }
    int Snapshot(unsigned i, Km3LiftSnapshot* out) {
        if (i > 1 || !out || out->size != sizeof(*out))
            return 1001;
        std::lock_guard<std::mutex> lock(axes_[i].mutex);
        *out = axes_[i].snapshot;
        InvalidateShared(*out);
        out->busy = out->busy || axes_[i].stop.load() || axes_[i].next.has_value();
        const auto now = MonotonicUs();
        if (!out->feedback_us || now - out->feedback_us > (i ? 100000u : 300000u))
            out->fresh = 0;
        // Report expired review authority without mutating the stored review or queue.
        if (now - axes_[i].review_us >= 30000000)
            out->review_ready = 0;
        return 0;
    }
    int FaultStatus(unsigned i, Km3LiftFaultStatus* out) {
        if (i > 1 || !out || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_FAULT_STATUS_ABI)
            return 1001;
        std::lock_guard<std::mutex> lock(axes_[i].mutex);
        *out = axes_[i].faults;
        out->size = sizeof(*out);
        out->abi_version = KM3_LIFT_FAULT_STATUS_ABI;
        const auto now = MonotonicUs();
        if (!axes_[i].snapshot.online || !out->feedback_us || now < out->feedback_us ||
            now - out->feedback_us > (i ? 100000u : 300000u))
            out->fresh = 0;
        if (shared_failure_ && shared_failure_->load()) {
            out->fresh = 0;
            out->transport_quarantined = out->motion_blocked = 1;
        }
        return 0;
    }
    int Diagnostics(unsigned i, Km3LiftDiagnostics* out) {
        if (i > 1 || !out || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_DIAGNOSTICS_ABI)
            return 1001;
        std::lock_guard<std::mutex> lock(axes_[i].mutex);
        *out = axes_[i].diagnostics;
        return 0;
    }
    int MotionState(unsigned i, Km3LiftMotionState* out) {
        if (i > 1 || !out || out->size != sizeof(*out) || out->abi_version != KM3_LIFT_MOTION_ABI)
            return 1001;
        std::scoped_lock lock(axes_[0].mutex, axes_[1].mutex);
        *out = axes_[i].motion;
        const auto now = MonotonicUs();
        if (!axes_[i].snapshot.feedback_us || now < axes_[i].snapshot.feedback_us ||
            now - axes_[i].snapshot.feedback_us > 100000)
            out->stationary_observed = 0;
        if (now > out->disabled_exit_expires_us)
            out->disabled_exit_observed = 0;
        if (shared_failure_ && shared_failure_->load()) {
            out->stationary_observed = 0;
            out->disabled_exit_observed = 0;
        }
        out->resource_release_eligible = ReleaseEligibleLocked();
        out->resources_closed = resources_closed_.load();
        out->resource_release_unknown = resource_release_unknown_.load();
        return 0;
    }
    int ZeroOperation(unsigned i, Km3LiftZeroOperation* out) {
        if (i > 1 || (out == nullptr) || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_ZERO_OPERATION_ABI) {
            return 1001;
        }
        auto& axis = axes_.at(i);
        std::lock_guard<std::mutex> lock(axis.mutex);
        *out = axis.zero;
        return 0;
    }
    int ReleaseUnknown(unsigned confirmations) {
        if (confirmations != 2 || !closing_)
            return 2005;
        if (closed_)
            return resource_release_unknown_ ? 0 : 2005;
        {
            std::scoped_lock lock(axes_[0].mutex, axes_[1].mutex);
            if (!releasing_) {
                if (!ReleaseEligibleLocked())
                    return 2002;
                releasing_ = true;
                for (auto& a : axes_) a.release_requested = true;
            }
        }
        for (auto& a : axes_)
            if (!a.producer_stopped.load())
                return 2002;
        Shutdown();
        resource_release_unknown_ = true;
        resources_closed_ = true;
        closed_ = true;
        for (auto& a : axes_) {
            a.operations << "{\"mono_us\":" << MonotonicUs()
                         << ",\"event\":\"resource_release_unknown\",\"resources_closed\":true";
            if (a.rotary) {
                // Workers have joined; the sole mutator may read the retained
                // Controller directly. Keep the same actual-State log contract
                // as worker-published B operation records, including opt-in true.
                const auto p = a.rotary->Snapshot(MonotonicUs());
                a.operations << ",\"feedback_speed_guard_enabled\":"
                             << (p.feedback_speed_guard_enabled ? "true" : "false")
                             << ",\"feedback_velocity_rad_s\":" << p.feedback.velocity_rad_s;
            }
            a.operations << "}\n";
            a.operations.flush();
        }
        return 0;
    }
    int Close() {
        if (closed_)
            return resource_release_unknown_ ? 2004 : 0;
        if (releasing_)
            return 2004;
        if (!closing_) {
            closing_ = true;
            StopAll();
            return 2002;
        }
        for (unsigned i = 0; i < axes_.size(); ++i) {
            auto& a = axes_[i];
            std::lock_guard<std::mutex> lock(a.mutex);
            const auto now = MonotonicUs();
            const bool sealed = i && a.motion.disabled_exit_observed &&
                                now >= a.motion.disabled_exit_mono_us &&
                                now <= a.motion.disabled_exit_expires_us;
            if ((shared_failure_ && shared_failure_->load()) ||
                (!sealed &&
                 (!a.snapshot.fresh || !a.snapshot.feedback_us || now < a.snapshot.feedback_us ||
                  now - a.snapshot.feedback_us > (i ? 100000u : 300000u))))
                return 2004;
            if ((!sealed && (a.snapshot.moving || a.snapshot.velocity != 0)) || a.snapshot.busy ||
                a.next || a.stop.load() || a.motion.host_action_active)
                return 2002;
        }
        // Do not terminate the P65 hold producer while its coils are enabled.
        {
            std::lock_guard<std::mutex> lock(axes_[1].mutex);
            if (axes_[1].snapshot.enabled)
                return 2002;
        }
        Shutdown();
        resources_closed_ = true;
        closed_ = true;
        return 0;
    }

private:
    static void CancelQueuedZeroLocked(Axis& a) {
        if (a.next && (a.next->action == 18 || a.next->action == 19)) {
            const auto action = a.next->action;
            a.completed[action] = ++a.snapshot.commands_completed;
            a.results[action] = 2005;
            if (action == 19)
                CancelNodeId(a.parameters, 2005);
            return;
        }
        if (a.next && a.next->action == KM3_LIFT_RESET) {
            a.completed[KM3_LIFT_RESET] = ++a.snapshot.commands_completed;
            a.results[KM3_LIFT_RESET] = 2005;
            return;
        }
        if (!a.next || a.next->action != KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE ||
            (a.zero.active == 0U)) {
            return;
        }
        a.zero.active = 0;
        a.zero.stage = static_cast<uint32_t>(p65::ZeroStage::Finished);
        a.zero.phase = static_cast<uint32_t>(driver::Phase::Unknown);
        a.zero.error = static_cast<int32_t>(ErrorCode::ECommandRejected);
        a.zero.completed_us = MonotonicUs();
        ++a.snapshot.commands_completed;
        a.completed[KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE] = a.snapshot.commands_completed;
        a.results[KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE] = a.zero.error;
    }
    bool ReleaseEligibleLocked() const {
        const auto& a = axes_[0];
        const auto& b = axes_[1];
        return !a.snapshot.enabled && !a.snapshot.moving && !a.snapshot.busy && !a.next &&
               !a.stop.load() && b.diagnostics.disable_admitted && !b.motion.host_action_active &&
               !b.snapshot.busy && !b.next && !b.stop.load();
    }
    static bool ReviewedAction(unsigned action) {
        return action == KM3_LIFT_REVIEW_ABSOLUTE || action == KM3_LIFT_REVIEW_RELATIVE ||
               action == KM3_LIFT_EXECUTE;
    }
    static void InvalidateLocked(Axis& a) {
        ++a.generation;
        a.snapshot.review_ready = 0;
        a.parameters.review.ready = 0;
        if (a.next && ReviewedAction(a.next->action))
            a.next.reset();
    }
    void InvalidateShared(Km3LiftSnapshot& s) const {
        const int failure = shared_failure_ ? shared_failure_->load() : 0;
        if (failure) {
            s.online = s.fresh = s.review_ready = 0;
            s.alarm = 1;
            s.error = failure;
        }
    }
    bool Admissible(const Axis& a) const {
        return !a.parameters.node.controls_frozen &&
               !(shared_failure_ && shared_failure_->load()) && !a.next && !a.snapshot.busy &&
               !a.stop.load() && a.snapshot.review_ready && a.snapshot.enabled &&
               a.snapshot.fresh && !a.snapshot.fault && !a.snapshot.alarm &&
               MonotonicUs() - a.review_us < 30000000 && a.snapshot.feedback_us &&
               MonotonicUs() - a.snapshot.feedback_us < (a.linear ? 300000u : 100000u) &&
               std::abs(a.snapshot.position - a.review_anchor) < (a.linear ? 0.001 : 0.1);
    }
    void Shutdown() {
        for (auto& a : axes_) {
            a.stop = true;
            a.quit = true;
        }
        for (auto& a : axes_)
            if (a.worker.joinable())
                a.worker.join();
    }
    Status Perform(Axis& a, const Request& r) {
        if (r.action == KM3_LIFT_MOCK_FAULT) {
            a.can->Mock()->Fault(a.linear && r.value == 1);
            return Status::Ok();
        }
        if (r.action == KM3_LIFT_MOCK_SDO_DELAY) {
            if (!std::isfinite(r.value) || r.value < 0 || r.value > 500000)
                return Status(ErrorCode::EInvalidRequest);
            a.can->Mock()->Delay(static_cast<std::uint64_t>(r.value));
            return Status::Ok();
        }
        const auto now = MonotonicUs();
        if (a.linear) {
            switch (r.action) {
            case KM3_LIFT_ENABLE:
                return a.linear->Enable();
            case KM3_LIFT_STOP:
                return a.linear->Stop();
            case KM3_LIFT_DISABLE:
                return a.linear->Disable();
            case KM3_LIFT_ZERO:
                return a.linear->SetSoftwareZero();
            case KM3_LIFT_RESET:
                return a.linear->ResetFault();
            case KM3_LIFT_MECHANICAL_ZERO:
                return a.linear->SetMechanicalZero(&a.stop);
            case KM3_LIFT_CALIBRATE:
                return a.linear->Configure(r.value);
            case 18:
                return a.linear->SetProfile(r.value, r.speed);
            case 19:
                return a.linear->ConfigureNodeId(r.node_id.new_id, &a.stop);
            case KM3_LIFT_REVIEW_ABSOLUTE:
            case KM3_LIFT_REVIEW_RELATIVE: {
                // Legacy ABI retains motor rpm; the explicit entry already supplies mm/s.
                const double speed_mm_s =
                    r.linear_speed_unit == LinearSpeedUnit::MillimetersPerSecond
                        ? r.speed
                        : r.speed * a.linear->Config().mm_per_motor_rev / 60.0;
                auto review =
                    a.linear->Review(r.value, r.action == KM3_LIFT_REVIEW_RELATIVE, speed_mm_s);
                if (!review)
                    return Status(review.code());
                a.linear_review = review.value();
                return Status::Ok();
            }
            case KM3_LIFT_EXECUTE:
                return a.linear->Execute(a.linear_review);
            default:
                return Status(ErrorCode::ECommandRejected);
            }
        }
        switch (r.action) {
        case KM3_LIFT_RESET:
            return a.rotary->RecoverFault(now, r.confirmations == 2, r.confirmations == 2, &a.stop);
        case KM3_LIFT_ENABLE:
            return a.rotary->Enable(now);
        case KM3_LIFT_ENABLE_WITH_CAPTURE:
            return a.rotary->EnableWithCapture(now, r.confirmations == 2, r.confirmations == 2,
                                               &a.stop);
        case KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE:
            return a.rotary->MechanicalZeroWithCapture(now, r.confirmations == 2,
                                                       r.confirmations == 2, &a.stop);
        case KM3_LIFT_STOP: {
            // Even the already-disabled fast path must cancel capture's queued
            // FC. Run may already have consumed/reset the atomic stop request.
            const auto before = a.rotary->Snapshot(now);
            a.rotary->CancelEnableCapture();
            a.rotary->CancelMechanicalZeroCapture();
            if (before.fresh && !before.enabled && !before.fault && !before.safety_latched &&
                before.error == ErrorCode::Ok)
                return Status::Ok();  // Cancel capture first; never clear a retained error.
            return a.rotary->Stop(now);
        }
        case KM3_LIFT_DISABLE:
            return a.rotary->Disable(now, true, true);
        case KM3_LIFT_ZERO:
            return a.rotary->SetSoftwareZero(now);
        case KM3_LIFT_MECHANICAL_ZERO:
            return a.rotary->MechanicalZero(now, true, true);
        case KM3_LIFT_REVIEW_ABSOLUTE:
        case KM3_LIFT_REVIEW_RELATIVE: {
            const auto target =
                r.value +
                (r.action == KM3_LIFT_REVIEW_RELATIVE ? a.rotary->Snapshot(now).position_deg : 0);
            auto review = a.rotary->ReviewTargetDeg(target, now);
            if (!review)
                return Status(review.code());
            a.rotary_review = review.value();
            return Status::Ok();
        }
        case KM3_LIFT_EXECUTE:
            return a.rotary->SetTargetDeg(a.rotary_review.target_deg, now);
        default:
            return Status(ErrorCode::ECommandRejected);
        }
    }
    void Publish(Axis& a, Status status, Request r = {}) {
        std::unique_lock<std::mutex> lock(a.mutex);
        auto& s = a.snapshot;
        const auto now = MonotonicUs();
        auto& fault = a.faults;
        fault.size = sizeof(fault);
        fault.abi_version = KM3_LIFT_FAULT_STATUS_ABI;
        if (a.rotary) {
            const auto recovery = a.rotary->Snapshot(now);
            if (r.action == KM3_LIFT_RESET && status && recovery.recovery_active) {
                a.reset_pending = true;
                r.action = 0;
            }
            if (a.reset_pending && !recovery.recovery_active) {
                a.reset_pending = false;
                const auto terminal = recovery.recovery_phase == driver::Phase::Confirmed
                                          ? Status::Ok()
                                          : Status(recovery.recovery_error == ErrorCode::Ok
                                                       ? ErrorCode::ECommandRejected
                                                       : recovery.recovery_error);
                if (r.action && r.action != KM3_LIFT_RESET) {
                    a.completed[KM3_LIFT_RESET] = ++s.commands_completed;
                    a.results[KM3_LIFT_RESET] = Code(terminal);
                } else {
                    r.action = KM3_LIFT_RESET;
                    status = terminal;
                }
            }
        }
        bool capture_active = false;
        bool feedback_speed_guard_enabled = false;
        double feedback_velocity_rad_s = 0;
        if (a.linear) {
            const auto& p = a.linear->Snapshot();
            if (p.quarantined)
                QuarantineLiftTarget(target_key_, config_.node_a);
            s.online = p.online;
            s.enabled = p.enabled;
            s.moving = p.moving;
            s.feedback_us = p.feedback_us;
            s.fresh = p.online && now - p.feedback_us < 300000;
            s.fault = p.fault || p.quarantined;
            s.position = p.position_mm;
            s.velocity = p.velocity_mm_s;
            fault.valid = p.fault_status_valid;
            fault.device_fault = p.fault;
            fault.warning = p.warning;
            fault.active_alarm = p.active_alarm || p.fault;
            fault.motion_blocked =
                p.fault || p.active_alarm || p.quarantined || a.linear->ControlsFrozen();
            fault.transport_quarantined = p.quarantined;
            fault.statusword = p.statusword;
            fault.error_register = p.error_register;
            fault.last_device_error = p.fault_code;
            fault.fault_bits = 0;
        } else {
            const auto p = a.rotary->Snapshot(now);
            PublishTrajectoryLimit(a.parameters, p, 1);
            PublishNativePosition(a.parameters, *a.rotary, p);
            auto& m = a.motion;
            m.trajectory_active = p.trajectory_active;
            m.feedback_motion = p.feedback_motion;
            m.stationary_observed = p.stationary_observed;
            m.feedback_near_zero = p.feedback_near_zero;
            m.stable_samples = p.stable_samples;
            m.host_action_active = p.host_action_active;
            m.disabled_exit_observed = p.disabled_exit_observed;
            m.stable_since_us = p.stable_since_us;
            m.stable_last_us = p.stable_last_us;
            m.stable_window_us = p.stable_window_us;
            m.disabled_exit_mono_us = p.disabled_exit_mono_us;
            m.disabled_exit_expires_us = p.disabled_exit_expires_us;
            capture_active = p.enable_capture_active || p.zero_operation.active;
            if (p.zero_operation.active ||
                ((a.zero.active != 0U) &&
                 a.zero.stage != static_cast<uint32_t>(p65::ZeroStage::Requested))) {
                const auto& z = p.zero_operation;
                a.zero.active = static_cast<uint32_t>(z.active);
                a.zero.stage = static_cast<uint32_t>(z.stage);
                a.zero.phase = static_cast<uint32_t>(z.phase);
                a.zero.error = static_cast<int32_t>(z.error);
                a.zero.used_capture = static_cast<uint32_t>(z.used_capture);
                a.zero.fd_admitted = static_cast<uint32_t>(z.fd_admitted);
                a.zero.fd_phase = static_cast<uint32_t>(z.fd_phase);
                a.zero.fd_msgid = z.fd_msgid;
                a.zero.ef_admitted = static_cast<uint32_t>(z.ef_admitted);
                a.zero.ef_phase = static_cast<uint32_t>(z.ef_phase);
                a.zero.ef_msgid = z.ef_msgid;
                a.zero.zero_readback_confirmed = static_cast<uint32_t>(z.zero_readback_confirmed);
                a.zero.completed_us = z.completed_us;
                a.zero.fd_mono_us = z.fd_mono_us;
                a.zero.ef_mono_us = z.ef_mono_us;
            }
            feedback_speed_guard_enabled = p.feedback_speed_guard_enabled;
            feedback_velocity_rad_s = p.feedback.velocity_rad_s;
            s.online = p.has_feedback;
            s.enabled = p.enabled;
            s.moving = p.moving;
            s.feedback_us = p.feedback_mono_us;
            s.fresh = p.fresh;
            s.fault = p.fault || p.safety_latched;
            s.position = p.position_deg;
            s.velocity = p.velocity_deg_s;
            fault.valid = p.has_feedback;
            fault.device_fault = p.fault;
            fault.warning = 0;
            fault.active_alarm = p.fault;
            fault.motion_blocked = p.fault || p.safety_latched;
            fault.transport_quarantined = 0;
            fault.statusword = 0;
            fault.error_register = 0;
            fault.last_device_error = 0;
            fault.fault_bits = p.feedback.FaultBits();
            auto& d = a.diagnostics;
            d.phase = static_cast<uint32_t>(p.phase);
            d.special_command = static_cast<uint32_t>(p.special_command);
            d.special_phase = static_cast<uint32_t>(p.special_phase);
            d.capture_disable_phase = static_cast<uint32_t>(p.capture_disable_phase);
            d.observation_source = static_cast<uint32_t>(p.observation_source);
            d.special_observation_source = static_cast<uint32_t>(p.special_observation_source);
            d.pending_msgid = p.pending_msgid;
            d.special_observation_msgid = p.special_observation_msgid;
            d.disable_admitted = p.disable_admitted;
            d.sample_seq = p.sample_seq;
            d.feedback_mono_us = p.feedback_mono_us;
            d.tx_count = p.tx_count;
            d.unmatched_count = p.unmatched_count;
            d.matched_reply_count = p.matched_reply_count;
            d.matched_reply_mono_us = p.matched_reply_mono_us;
            d.special_observation_count = p.special_observation_count;
            d.special_observation_mono_us = p.special_observation_mono_us;
            if (p.error != ErrorCode::Ok && !p.recovery_active &&
                !(r.action == KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE && p.zero_operation.active)) {
                status = Status(p.error);
            }
        }
        fault.fresh = s.fresh;
        fault.feedback_us = s.feedback_us;
        if (shared_failure_ && shared_failure_->load()) {
            fault.fresh = 0;
            fault.transport_quarantined = fault.motion_blocked = 1;
        }
        if (!status) {
            s.error = Code(status);
            s.alarm = 1;
            s.review_ready = 0;
        } else
            s.error = 0;
        if (s.fault || !s.fresh) {
            if (s.online || s.feedback_us) {
                s.alarm = 1;
                s.review_ready = 0;
            }
        }
        if (r.action == KM3_LIFT_RESET && status && fault.fresh && !fault.motion_blocked &&
            !fault.transport_quarantined)
            s.alarm = 0;
        if (r.action) {
            ++s.commands_completed;
            if (r.action < a.completed.size()) {
                a.completed[r.action] = s.commands_completed;
                a.results[r.action] = Code(status);
            }
            s.busy = 0;
            if (r.action == KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE && !status &&
                (a.zero.active != 0U)) {
                a.zero.active = 0;
                a.zero.stage = static_cast<uint32_t>(p65::ZeroStage::Finished);
                a.zero.phase = static_cast<uint32_t>(driver::Phase::Failed);
                a.zero.error = Code(status);
                a.zero.completed_us = now;
            }
            if (r.action == KM3_LIFT_REVIEW_ABSOLUTE || r.action == KM3_LIFT_REVIEW_RELATIVE) {
                s.review_ready = status.ok() && r.generation == a.generation && !a.stop.load();
                a.review_us = now;
                a.review_anchor = s.position;
                s.review_input_speed = r.speed;
                a.review_input_speed_unit =
                    a.linear
                        ? (r.linear_speed_unit == LinearSpeedUnit::MillimetersPerSecond ? "mm/s"
                                                                                        : "rpm")
                        : "not_applicable_native_position";
                if (a.linear) {
                    const auto& v = a.linear_review;
                    s.review_target = v.target_mm;
                    s.review_motor_units = v.target_counts;
                    s.review_speed = v.speed_mm_s;
                    s.review_seconds = v.estimated_seconds;
                } else {
                    const auto& v = a.rotary_review;
                    s.review_target = v.target_deg;
                    s.review_motor_units = v.motor_rad;
                    s.review_speed = a.linear ? r.speed : 0;
                    s.review_seconds = v.estimated_seconds;
                }
            } else if (r.action != KM3_LIFT_ACK_ALARM && r.action != KM3_LIFT_MOCK_SDO_DELAY)
                s.review_ready = 0;
        }
        if (a.rotary)
            s.busy = static_cast<uint32_t>(capture_active);
        const auto stats = a.can->Stats();
        s.tx_count = stats.tx_frames;
        s.rx_count = stats.rx_frames;
        s.max_tx_gap_us = a.can->MaxGap();
        InvalidateShared(s);
        if (a.reset_pending)
            s.busy = 1;
        if (a.linear)
            PublishLinearParameters(a.parameters, *a.linear, a.linear_review, s.review_ready != 0,
                                    r.action, Code(status));
        const auto parameters_logged = a.parameters;
        const auto logged = s;
        const auto review_input_speed_unit = a.review_input_speed_unit;
        const auto diagnostics = a.diagnostics;
        const auto motion = a.motion;
        const auto zero = a.zero;
        const auto fault_logged = a.faults;
        lock.unlock();  // Snapshot/admission locks never cover filesystem IO.
        const auto write_diagnostics = [&](std::ostream& log) {
            LogParameterFields(log, parameters_logged);
            log << ",\"device_fault\":" << fault_logged.device_fault
                << ",\"device_warning\":" << fault_logged.warning
                << ",\"device_active_alarm\":" << fault_logged.active_alarm
                << ",\"device_error_register\":" << fault_logged.error_register
                << ",\"device_last_error\":" << fault_logged.last_device_error
                << ",\"device_statusword\":" << fault_logged.statusword
                << ",\"device_fault_bits\":" << fault_logged.fault_bits;

            if (!diagnostics.applicable)
                return;
            const auto& d = diagnostics;
            log << ",\"feedback_speed_guard_enabled\":"
                << (feedback_speed_guard_enabled ? "true" : "false")
                << ",\"feedback_velocity_rad_s\":" << feedback_velocity_rad_s
                << ",\"diagnostics_abi_version\":" << d.abi_version
                << ",\"special_reply_policy\":" << d.special_reply_policy
                << ",\"phase\":" << d.phase << ",\"special_command\":" << d.special_command
                << ",\"special_phase\":" << d.special_phase
                << ",\"capture_disable_phase\":" << d.capture_disable_phase
                << ",\"observation_source\":" << d.observation_source
                << ",\"special_observation_source\":" << d.special_observation_source
                << ",\"pending_msgid\":" << d.pending_msgid
                << ",\"special_observation_msgid\":" << d.special_observation_msgid
                << ",\"disable_admitted\":" << d.disable_admitted
                << ",\"sample_seq\":" << d.sample_seq
                << ",\"feedback_mono_us\":" << d.feedback_mono_us << ",\"tx_count\":" << d.tx_count
                << ",\"unmatched_count\":" << d.unmatched_count
                << ",\"matched_reply_count\":" << d.matched_reply_count
                << ",\"matched_reply_mono_us\":" << d.matched_reply_mono_us
                << ",\"special_observation_count\":" << d.special_observation_count
                << ",\"special_observation_mono_us\":" << d.special_observation_mono_us;
            log << ",\"trajectory_active\":" << motion.trajectory_active
                << ",\"feedback_motion\":" << motion.feedback_motion
                << ",\"stationary_observed\":" << motion.stationary_observed
                << ",\"stable_samples\":" << motion.stable_samples
                << ",\"stable_window_us\":" << motion.stable_window_us
                << ",\"disabled_exit_observed\":" << motion.disabled_exit_observed;
            log << ",\"zero_operation_seq\":" << zero.operation_seq
                << ",\"zero_active\":" << zero.active << ",\"zero_stage\":" << zero.stage
                << ",\"zero_phase\":" << zero.phase << ",\"zero_error\":" << zero.error
                << ",\"zero_used_capture\":" << zero.used_capture
                << ",\"zero_started_us\":" << zero.started_us
                << ",\"zero_completed_us\":" << zero.completed_us
                << ",\"zero_fd_admitted\":" << zero.fd_admitted
                << ",\"zero_fd_phase\":" << zero.fd_phase << ",\"zero_fd_msgid\":" << zero.fd_msgid
                << ",\"zero_fd_mono_us\":" << zero.fd_mono_us
                << ",\"zero_ef_admitted\":" << zero.ef_admitted
                << ",\"zero_ef_phase\":" << zero.ef_phase << ",\"zero_ef_msgid\":" << zero.ef_msgid
                << ",\"zero_ef_mono_us\":" << zero.ef_mono_us
                << ",\"zero_readback_confirmed\":" << zero.zero_readback_confirmed
                << ",\"zero_persistence_verified\":" << zero.persistence_verified;
        };
        if (r.action) {
            a.operations
                << "{\"mono_us\":" << now << ",\"action\":" << r.action << ",\"value\":" << r.value
                << ",\"speed\":" << r.speed << ",\"request_speed_unit\":\""
                << ((r.action == KM3_LIFT_REVIEW_ABSOLUTE || r.action == KM3_LIFT_REVIEW_RELATIVE)
                        ? (a.linear ? (r.linear_speed_unit == LinearSpeedUnit::MillimetersPerSecond
                                           ? "mm/s"
                                           : "rpm")
                                    : "not_applicable_native_position")
                        : "not_applicable")
                << "\",\"review_speed_unit\":\""
                << (a.linear ? "mm/s" : "not_applicable_native_position")
                << "\",\"review_input_speed_unit\":\"" << review_input_speed_unit
                << "\",\"review_input_speed\":" << logged.review_input_speed
                << ",\"review_speed\":" << logged.review_speed << ",\"result\":" << Code(status);
            write_diagnostics(a.operations);
            if (a.linear) {
                const auto& gate = a.linear->Snapshot();
                a.operations << ",\"stationary_samples\":" << gate.stationary_samples
                             << ",\"stationary_delta_counts\":" << gate.stationary_delta_counts
                             << ",\"stationary_deadband_mm\":" << gate.stationary_deadband_mm;
            }
            a.operations << "}\n";
            a.operations.flush();
        }
        if (!r.action && now - a.last_data_us < 20000)
            return;
        a.last_data_us = now;
        a.data << "{\"mono_us\":" << now << ",\"position\":" << logged.position
               << ",\"velocity\":" << logged.velocity << ",\"enabled\":" << logged.enabled
               << ",\"moving\":" << logged.moving << ",\"fresh\":" << logged.fresh
               << ",\"fault\":" << logged.fault << ",\"alarm\":" << logged.alarm;
        write_diagnostics(a.data);
        a.data << "}\n";
        a.data.flush();
    }
    void Run(unsigned i) noexcept {
        auto& a = axes_[i];
        try {
            auto status = a.can->IsOpen() ? Status::Ok() : a.can->Open();
            if (status && a.linear)
                status = a.linear->Open();
            Publish(a, status);
            auto next_poll = MonotonicUs();
            bool stopped_for_fault = false;
            while (!a.quit) {
                if (a.release_requested.load()) {
                    std::lock_guard<std::mutex> l(a.mutex);
                    const bool host_idle =
                        !a.next && !a.stop.load() && !a.snapshot.busy &&
                        (a.rotary ? a.rotary->Snapshot(MonotonicUs()).disable_admitted &&
                                        !a.rotary->Snapshot(MonotonicUs()).host_action_active
                                  : !a.linear->Snapshot().enabled && !a.linear->Snapshot().moving);
                    if (host_idle) {
                        a.producer_stopped = true;
                        break;  // Final owner boundary: no later Tick, Poll or cleanup Stop.
                    }
                }
                Request r;
                if (a.stop.exchange(false)) {
                    r.action = KM3_LIFT_STOP;
                    {
                        std::lock_guard<std::mutex> l(a.mutex);
                        CancelQueuedZeroLocked(a);
                        a.next.reset();
                        InvalidateLocked(a);
                        a.snapshot.busy = 1;
                    }
                } else {
                    std::lock_guard<std::mutex> l(a.mutex);
                    // Special-frame admission can wait for the existing physical
                    // transaction to finish. No SDK/wire operation is retried.
                    const bool special =
                        a.next && (a.next->action == KM3_LIFT_ENABLE ||
                                   a.next->action == KM3_LIFT_ENABLE_WITH_CAPTURE ||
                                   a.next->action == KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE ||
                                   a.next->action == KM3_LIFT_DISABLE ||
                                   a.next->action == KM3_LIFT_MECHANICAL_ZERO);
                    if (a.next &&
                        !(special && a.rotary && a.rotary->Snapshot(MonotonicUs()).pending_msgid)) {
                        r = *a.next;
                        a.next.reset();
                        a.snapshot.busy = 1;
                    }
                }
                if (r.action) {
                    // Admission is serialized with software invalidation. A
                    // subsequently invalidated review cannot launch execution.
                    bool stale = false;
                    {
                        std::lock_guard<std::mutex> lock(a.mutex);
                        stale = ReviewedAction(r.action) &&
                                (r.generation != a.generation || a.stop.load());
                    }
                    status = stale ? Status(ErrorCode::ECommandRejected) : Perform(a, r);
                    Publish(a, status, r);
                }
                const auto now = MonotonicUs();
                if (a.rotary) {
                    status = a.rotary->Tick(now);
                    Publish(a, status);
                } else if (now >= next_poll) {
                    status = a.linear->Poll();
                    next_poll = MonotonicUs() + 20000;
                    Publish(a, status);
                }
                bool unhealthy;
                {
                    std::lock_guard<std::mutex> l(a.mutex);
                    unhealthy = a.snapshot.fault || (a.snapshot.feedback_us && !a.snapshot.fresh);
                    if (a.rotary && a.rotary->Snapshot(MonotonicUs()).enable_capture_active)
                        // This explicit acquisition owns its bounded freshness
                        // deadline. Historical staleness cannot cancel its one
                        // FD; real fault bits still stop it and never permit FC.
                        unhealthy = a.snapshot.fault;
                    if (a.rotary && a.rotary->Snapshot(MonotonicUs()).recovery_active)
                        unhealthy = false;  // Explicit FC recovery owns its fresh-reply gate.
                    if (a.rotary && a.rotary->Snapshot(MonotonicUs()).zero_operation.active) {
                        // Explicit zero capture owns fresh FD/EF safety decisions.
                        // An old host stale latch must not cancel it; actual device
                        // faults and new transport errors still terminate in Tick.
                        unhealthy = (a.rotary->Snapshot(MonotonicUs()).feedback.FaultBits() != 0U);
                    }
                }
                if (unhealthy && !stopped_for_fault) {
                    stopped_for_fault = true;
                    status = Perform(a, Request{KM3_LIFT_STOP, 0, 0, 0});
                    Publish(a, status);
                }
                if (!unhealthy)
                    stopped_for_fault = false;
                SleepUntilMonotonic(MonotonicUs() + 1000);
            }
            // Destructor is a last-resort cleanup path, NOT a successful safe-exit
            // assertion. Normal UI requires confirmed disabled P65 before destroy.
            if (!a.producer_stopped.load())
                (void)Perform(a, Request{KM3_LIFT_STOP, 0, 0, 0});
            (void)a.can->Close();
        } catch (...) {
            std::lock_guard<std::mutex> l(a.mutex);
            if (a.reset_pending) {
                a.reset_pending = false;
                a.snapshot.busy = 0;
                a.completed[KM3_LIFT_RESET] = ++a.snapshot.commands_completed;
                a.results[KM3_LIFT_RESET] = 1000;
            }
            a.snapshot.error = 1000;
            a.snapshot.alarm = 1;
            a.snapshot.fresh = 0;
            a.snapshot.review_ready = 0;
            if (a.zero.active != 0U) {
                a.zero.active = 0;
                a.zero.stage = static_cast<uint32_t>(p65::ZeroStage::Finished);
                a.zero.phase = static_cast<uint32_t>(driver::Phase::Unknown);
                a.zero.error = 1000;
                a.zero.completed_us = MonotonicUs();
            }
        }
    }
    std::shared_ptr<std::atomic<int>> shared_failure_;
    Km3LiftConfig config_;
    std::string target_key_;
    std::array<Axis, 2> axes_;
    bool closing_ = false, closed_ = false;
    bool releasing_ = false;
    std::atomic<bool> resources_closed_{false}, resource_release_unknown_{false};
};
bool Valid(const Km3LiftConfig* c) {
    if (!c || c->size != sizeof(*c) || c->abi_version != KM3_LIFT_BENCH_ABI || c->node_a < 1 ||
        c->node_a > 127 || c->joint_b < 1 || c->joint_b > 6 || c->mock > 1 ||
        c->device_type != 41 || c->channel_a > 1 || c->channel_b > 1 ||
        c->channel_a == c->channel_b)
        return false;
    for (double v : {c->mm_per_rev, c->min_mm, c->max_mm, c->min_deg, c->max_deg, c->kp, c->kd,
                     c->max_speed_rad_s, c->torque_limit_nm})
        if (!std::isfinite(v))
            return false;
    if (c->mm_per_rev <= 0 || c->min_mm >= c->max_mm || c->min_deg >= c->max_deg ||
        c->min_deg < -p65::kPositionMaxRad * 180.0 / 3.141592653589793 ||
        c->max_deg > p65::kPositionMaxRad * 180.0 / 3.141592653589793 ||
        !p65::PositiveControlGains(c->kp, c->kd) || c->max_speed_rad_s <= 0 ||
        c->max_speed_rad_s > p65::kVelocityMaxRadS || c->torque_limit_nm <= 0 ||
        c->torque_limit_nm > p65::kTorqueMaxNm)
        return false;
    for (auto p : {std::make_pair(c->serial, sizeof(c->serial)),
                   std::make_pair(c->log_dir, sizeof(c->log_dir)),
                   std::make_pair(c->helper_path, sizeof(c->helper_path)),
                   std::make_pair(c->ownership_directory, sizeof(c->ownership_directory))})
        if (!std::memchr(p.first, 0, p.second))
            return false;
    if (c->log_dir[0] != '/')
        return false;
    if (!c->mock) {
        if (std::string(c->serial).find("待") != std::string::npos || c->helper_path[0] != '/' ||
            c->ownership_directory[0] != '/')
            return false;
    }
    for (const char* serial : {c->serial})
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(serial); *p; ++p)
            if (*p < 0x21 || *p > 0x7e || *p == '"' || *p == '\\')
                return false;
    return true;
}
}  // namespace
}  // namespace km3::lift_bench
extern "C" {
uint32_t km3_lift_bench_abi_version(void) {
    return KM3_LIFT_BENCH_ABI;
}
uint32_t km3_lift_bench_linear_speed_abi_version(void) {
    return KM3_LIFT_LINEAR_SPEED_ABI;
}
uint32_t km3_lift_bench_profile_abi_version(void) {
    return KM3_LIFT_PROFILE_ABI;
}
uint32_t km3_lift_bench_node_id_abi_version(void) {
    return KM3_LIFT_NODE_ID_ABI;
}
uint32_t km3_lift_bench_trajectory_limit_abi_version(void) {
    return KM3_LIFT_TRAJECTORY_LIMIT_ABI;
}
int km3_lift_bench_set_profile(void* h, uint32_t axis, const Km3LiftProfileConfig* p) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->QueueParameters(axis, p, nullptr)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_configure_node_id(void* h, uint32_t axis, const Km3LiftNodeIdRequest* p) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->QueueParameters(axis, nullptr, p)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_profile(void* h, uint32_t axis, Km3LiftProfileState* p) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Parameter(
                       axis, p, &km3::lift_bench::ParameterCache::profile, KM3_LIFT_PROFILE_ABI,
                       true)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_profile_review(void* h, uint32_t axis, Km3LiftProfileReview* p) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Parameter(
                       axis, p, &km3::lift_bench::ParameterCache::review, KM3_LIFT_PROFILE_ABI,
                       true)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_node_id_operation(void* h, uint32_t axis, Km3LiftNodeIdOperation* p) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Parameter(
                       axis, p, &km3::lift_bench::ParameterCache::node, KM3_LIFT_NODE_ID_ABI, true)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_trajectory_limit(void* h, uint32_t axis, Km3LiftTrajectoryLimitState* p) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Parameter(
                       axis, p, &km3::lift_bench::ParameterCache::limit,
                       KM3_LIFT_TRAJECTORY_LIMIT_ABI, false)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
uint32_t km3_lift_bench_native_position_abi_version(void) {
    return KM3_LIFT_NATIVE_POSITION_ABI;
}
int km3_lift_bench_native_position(void* h, uint32_t axis, Km3LiftNativePositionState* p) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Parameter(
                       axis, p, &km3::lift_bench::ParameterCache::native,
                       KM3_LIFT_NATIVE_POSITION_ABI, false)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
void* km3_lift_bench_create_native_position(const Km3LiftConfig* c, uint32_t timeout_ms) {
    try {
        if (!km3::lift_bench::Valid(c) || timeout_ms < 1000 || timeout_ms > 600000)
            return nullptr;
        return std::make_unique<km3::lift_bench::Session>(*c, timeout_ms).release();
    } catch (...) {
        return nullptr;
    }
}
void* km3_lift_bench_create_from_discovery_native_position(const Km3LiftConfig* c,
                                                           uint32_t timeout_ms, void* h) {
    try {
        if (!h || !km3::lift_bench::Valid(c) || timeout_ms < 1000 || timeout_ms > 600000)
            return nullptr;
        auto& discovery = *static_cast<km3::lift_bench::Discovery*>(h);
        Km3LiftDiscoverySnapshot s{};
        s.size = sizeof(s);
        s.abi_version = KM3_LIFT_DISCOVERY_ABI;
        if (discovery.Poll(&s) || s.error || s.phase != KM3_LIFT_DISCOVERY_COMPLETE ||
            s.nodes[c->node_a - 1].state != KM3_LIFT_DISCOVERY_PROFILE402 ||
            !s.joints[c->joint_b - 1].observed || s.b_candidates != 1)
            return nullptr;
        km3::lift_bench::SharedIsolatedChannels channels;
        if (!discovery.TakeTransport(*c, &channels))
            return nullptr;
        return std::make_unique<km3::lift_bench::Session>(*c, timeout_ms, std::move(channels))
            .release();
    } catch (...) {
        return nullptr;
    }
}
void* km3_lift_bench_create(const Km3LiftConfig* c) {
    try {
        if (!km3::lift_bench::Valid(c))
            return nullptr;
        return std::make_unique<km3::lift_bench::Session>(*c).release();
    } catch (...) {
        return nullptr;
    }
}
int km3_lift_bench_request(void* h, uint32_t axis, uint32_t action, double value, double speed,
                           uint32_t confirmations) {
    try {
        if (!h)
            return 1001;
        return static_cast<km3::lift_bench::Session*>(h)->RequestAxis(
            axis, {action, confirmations, value, speed});
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_request_linear_mm_s(void* h, uint32_t axis, uint32_t action, double value,
                                       double speed, uint32_t confirmations) {
    try {
        if (!h || axis != 0 ||
            (action != KM3_LIFT_REVIEW_ABSOLUTE && action != KM3_LIFT_REVIEW_RELATIVE) ||
            !std::isfinite(value) || !std::isfinite(speed) || speed <= 0)
            return 1001;
        km3::lift_bench::Request request{action, confirmations, value, speed};
        request.linear_speed_unit = km3::lift_bench::LinearSpeedUnit::MillimetersPerSecond;
        return static_cast<km3::lift_bench::Session*>(h)->RequestAxis(axis, request);
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_execute_both(void* h) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Both() : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_invalidate_review(void* h, uint32_t axis) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->InvalidateReview(axis) : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_stop_all(void* h) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->StopAll() : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_action_result(void* h, uint32_t i, uint32_t action, uint64_t* completion,
                                 int32_t* result) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->ActionResult(i, action, completion,
                                                                           result)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_snapshot(void* h, uint32_t i, Km3LiftSnapshot* s) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Snapshot(i, s) : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_diagnostics(void* h, uint32_t i, Km3LiftDiagnostics* d) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Diagnostics(i, d) : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_motion_state(void* h, uint32_t i, Km3LiftMotionState* s) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->MotionState(i, s) : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_zero_operation(void* session, uint32_t axis, Km3LiftZeroOperation* operation) {
    try {
        return session != nullptr
                   ? static_cast<km3::lift_bench::Session*>(session)->ZeroOperation(axis, operation)
                   : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_release_unknown(void* h, uint32_t confirmations) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->ReleaseUnknown(confirmations) : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_bench_close(void* h) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->Close() : 1001;
    } catch (...) {
        return 1000;
    }
}
void km3_lift_bench_destroy(void* h) {
    try {
        std::unique_ptr<km3::lift_bench::Session> cleanup(
            static_cast<km3::lift_bench::Session*>(h));
    } catch (...) {
    }
}
}

extern "C" uint32_t km3_lift_bench_fault_status_abi_version(void) {
    return KM3_LIFT_FAULT_STATUS_ABI;
}
extern "C" int km3_lift_bench_fault_status(void* h, uint32_t axis, Km3LiftFaultStatus* out) {
    try {
        return h ? static_cast<km3::lift_bench::Session*>(h)->FaultStatus(axis, out) : 1001;
    } catch (...) {
        return 1000;
    }
}
