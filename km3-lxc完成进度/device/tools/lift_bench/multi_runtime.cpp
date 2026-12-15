#include "multi_runtime.hpp"
#include "discovery.hpp"
#include "multi_bus.hpp"
#include "multi_joint_bus.hpp"
#include "multi_mock_can.hpp"
#include "p65max_s_driver.hpp"
#include "parameter_cache.hpp"
#include "pmp4010_linear.hpp"
#include "transport_handoff_c.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

namespace km3::lift_bench {
namespace {
namespace p65 = drivers::p65max_s;
constexpr int kInvalid = 1001, kRejected = 2005, kBusy = 2002, kUnknown = 2004;
constexpr double kPi = 3.14159265358979323846;
int Code(Status status) {
    return static_cast<int>(status.code());
}
// Owner-supplied POD snapshots only. Logging never consults a Controller from
// a query/caller thread, and all file IO remains outside admission/cache locks.
void LogDiagnosticFields(std::ostream& out, const Km3LiftMultiMemberSnapshot& snapshot,
                         bool carry_authorized, std::uint64_t carry_checked_us,
                         const Km3LiftFaultStatus& fault) {
    out << ",\"device_fault\":" << fault.device_fault << ",\"device_warning\":" << fault.warning
        << ",\"device_active_alarm\":" << fault.active_alarm
        << ",\"device_error_register\":" << fault.error_register
        << ",\"device_last_error\":" << fault.last_device_error
        << ",\"device_statusword\":" << fault.statusword
        << ",\"device_fault_bits\":" << fault.fault_bits;
    const auto& d = snapshot.diagnostics;
    const auto& m = snapshot.motion;
    out << ",\"pending_msgid\":" << d.pending_msgid
        << ",\"matched_reply_count\":" << d.matched_reply_count
        << ",\"matched_reply_mono_us\":" << d.matched_reply_mono_us
        << ",\"stable_samples\":" << m.stable_samples
        << ",\"stable_since_us\":" << m.stable_since_us
        << ",\"stable_last_us\":" << m.stable_last_us
        << ",\"stable_window_us\":" << m.stable_window_us
        << ",\"host_action_active\":" << m.host_action_active
        << ",\"carry_authorized\":" << carry_authorized
        << ",\"carry_checked_us\":" << carry_checked_us;
}
Status Rejected() {
    return Status(ErrorCode::ECommandRejected);
}
bool Finite(double value) {
    return std::isfinite(value);
}
bool ValidTuning(double kp, double kd, double torque) {
    if (!Finite(kp) || kp <= 0 || kp > p65::kKpMax || !Finite(kd) || kd <= 0 || kd > p65::kKdMax ||
        !Finite(torque) || torque <= 0 || torque > p65::kTorqueMaxNm)
        return false;
    return p65::PositiveControlGains(kp, kd);
}
bool Valid(const Km3LiftMultiConfig* c) {
    if (!c || c->size != sizeof(*c) || c->abi_version != KM3_LIFT_MULTI_ABI || c->a_count > 8 ||
        c->b_count > 6 || !(c->a_count + c->b_count))
        return false;
    const auto& t = c->transport;
    if (t.size != sizeof(t) || t.abi_version != KM3_LIFT_BENCH_ABI || t.mock > 1 ||
        t.device_type != 41 || t.channel_a > 1 || t.channel_b > 1 || t.channel_a == t.channel_b)
        return false;
    for (auto pair :
         {std::make_pair(t.serial, sizeof(t.serial)), std::make_pair(t.log_dir, sizeof(t.log_dir)),
          std::make_pair(t.helper_path, sizeof(t.helper_path)),
          std::make_pair(t.ownership_directory, sizeof(t.ownership_directory))})
        if (!std::memchr(pair.first, 0, pair.second))
            return false;
    if (t.log_dir[0] != '/' ||
        (!t.mock && (t.helper_path[0] != '/' || t.ownership_directory[0] != '/')))
        return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(t.serial); *p; ++p)
        if (*p < 0x21 || *p > 0x7e || *p == '"' || *p == '\\')
            return false;
    if (!ValidTuning(t.kp, t.kd, t.torque_limit_nm))
        return false;
    if (!Finite(t.kp) || t.kp <= 0 || t.kp > p65::kKpMax || !Finite(t.kd) || t.kd <= 0 ||
        t.kd > p65::kKdMax || !Finite(t.max_speed_rad_s) || t.max_speed_rad_s <= 0 ||
        t.max_speed_rad_s > p65::kVelocityMaxRadS || !Finite(t.torque_limit_nm) ||
        t.torque_limit_nm <= 0 || t.torque_limit_nm > p65::kTorqueMaxNm)
        return false;
    unsigned mask = 0;
    for (unsigned model = 0; model < 2; ++model) {
        std::set<unsigned> ids;
        const auto count = model ? c->b_count : c->a_count;
        for (unsigned i = 0; i < count; ++i) {
            const auto& m = model ? c->b[i] : c->a[i];
            if (!m.id || m.id > (model ? 6u : 127u) || !ids.insert(m.id).second ||
                !Finite(m.scale) || m.scale <= 0 || !Finite(m.minimum) || !Finite(m.maximum) ||
                m.minimum >= m.maximum)
                return false;
            if (model) {
                mask |= 1u << (m.id - 1);
                if (m.minimum * m.scale < -p65::kPositionMaxRad * 180 / kPi ||
                    m.maximum * m.scale > p65::kPositionMaxRad * 180 / kPi)
                    return false;
            }
        }
    }
    return mask == c->powered_b_mask;
}
bool ValidInitial(const Km3LiftMultiConfig* config, const Km3LiftMultiInitialOptions* initial) {
    if (!initial)
        return true;
    if (!config || initial->size != sizeof(*initial) ||
        initial->abi_version != KM3_LIFT_MULTI_INITIAL_ABI || initial->count > 14 ||
        initial->reserved)
        return false;
    std::set<std::pair<unsigned, unsigned>> ids;
    for (unsigned i = 0; i < initial->count; ++i) {
        const auto& row = initial->members[i];
        if (row.model > 1 || !ids.emplace(row.model, row.id).second)
            return false;
        bool found = false;
        const auto count = row.model ? config->b_count : config->a_count;
        for (unsigned n = 0; n < count; ++n)
            found |= (row.model ? config->b[n].id : config->a[n].id) == row.id;
        if (!found)
            return false;
        if (!row.model) {
            if (!Finite(row.acceleration_mm_s2) || row.acceleration_mm_s2 <= 0 ||
                !Finite(row.deceleration_mm_s2) || row.deceleration_mm_s2 <= 0 || row.kp != 0 ||
                row.kd != 0 || row.torque_limit_nm != 0)
                return false;
        } else if (row.acceleration_mm_s2 != 0 || row.deceleration_mm_s2 != 0 || !Finite(row.kp) ||
                   row.kp <= 0 || row.kp > p65::kKpMax || !Finite(row.kd) || row.kd <= 0 ||
                   row.kd > p65::kKdMax || !Finite(row.torque_limit_nm) ||
                   row.torque_limit_nm <= 0 || row.torque_limit_nm > p65::kTorqueMaxNm ||
                   !ValidTuning(row.kp, row.kd, row.torque_limit_nm))
            return false;
    }
    return true;
}
const Km3LiftMultiInitialMember* InitialMember(const Km3LiftMultiInitialOptions* initial,
                                               unsigned model, unsigned id) {
    if (initial)
        for (unsigned i = 0; i < initial->count; ++i)
            if (initial->members[i].model == model && initial->members[i].id == id)
                return &initial->members[i];
    return nullptr;
}
class WireLog final : public ICanDevice {
public:
    WireLog(std::unique_ptr<ICanDevice> can, const std::string& dir, unsigned model,
            const std::string& serial)
        : can_(std::move(can)), model_(model), serial_(serial),
          frames_(dir + "/frames.jsonl", std::ios::app) {
        if (!can_ || !frames_)
            throw std::runtime_error("无法建立总线日志");
    }
    const std::string& LogicalName() const noexcept override { return can_->LogicalName(); }
    CanBackend Backend() const noexcept override { return can_->Backend(); }
    CanCapabilities Capabilities() const override { return can_->Capabilities(); }
    Status Open() noexcept override { return can_->Open(); }
    Status Close() noexcept override { return can_->Close(); }
    bool IsOpen() const noexcept override { return can_->IsOpen(); }
    DeviceStatus StatusOf() const override { return can_->StatusOf(); }
    Status SetFilters(const std::vector<CanFilter>& f) override { return can_->SetFilters(f); }
    CanBusStats Stats() const override { return can_->Stats(); }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& f) noexcept override {
        const auto begin = MonotonicUs();
        ++send_attempts_;  // Failure may have reached the wire; successful stats are insufficient.
        const auto result = can_->Send(f);
        if (!model_ && f.id > 0x600 && f.id <= 0x67f && f.data[0] != 0x40 && f.data[1] == 0x40 &&
            f.data[2] == 0x60 && (f.data[4] == 31 || f.data[4] == 0x3f))
            start_us_[f.id - 0x600] = begin;
        if (!model_ && f.id > 0x600 && f.id <= 0x67f && f.data[0] != 0x40 && f.data[1] == 0x40 &&
            f.data[2] == 0x60 && f.data[4] == 2)
            stop_us_[f.id - 0x600] = begin;
        if (last_tx_)
            max_gap_ = std::max(max_gap_, begin - last_tx_);
        last_tx_ = begin;
        Record("TX", f, Code(result), begin);
        return frames_ && !log_failed_ ? result : Status(ErrorCode::EDeviceError);
    }
    Result<CanFrame> Receive(int timeout) override {
        auto result = can_->Receive(timeout);
        if (result)
            Record("RX", result.value(), 0, MonotonicUs());
        if (!frames_ || log_failed_)
            return Result<CanFrame>::Err(ErrorCode::EDeviceError);
        return result;
    }
    std::uint64_t StartUs(unsigned id) const { return start_us_[id]; }
    std::uint64_t StopUs(unsigned id) const { return stop_us_[id]; }
    std::uint64_t MaxGap() const { return max_gap_; }
    std::uint64_t SendAttempts() const { return send_attempts_.load(); }
    MultiMockCan* Mock() { return dynamic_cast<MultiMockCan*>(can_.get()); }

private:
    void Record(const char* direction, const CanFrame& f, int error, std::uint64_t now) noexcept {
        try {
            frames_ << "{\"mono_us\":" << now << ",\"model\":" << model_ << ",\"serial\":\""
                    << serial_ << "\",\"direction\":\"" << direction << "\",\"can_id\":" << f.id
                    << ",\"fd\":" << f.fd << ",\"brs\":" << f.bitrate_switch
                    << ",\"dlc\":" << unsigned(f.dlc) << ",\"error\":" << error << ",\"bytes\":\"";
            for (unsigned i = 0; i < f.dlc && i < 64; ++i)
                frames_ << std::hex << std::setw(2) << std::setfill('0') << unsigned(f.data[i]);
            frames_ << std::dec << "\"}\n";
            frames_.flush();
        } catch (...) {
            log_failed_ = true;
        }
    }
    bool log_failed_ = false;
    std::unique_ptr<ICanDevice> can_;
    unsigned model_;
    std::string serial_;
    std::ofstream frames_;
    std::array<std::uint64_t, 128> start_us_{}, stop_us_{};
    std::uint64_t last_tx_ = 0, max_gap_ = 0;
    std::atomic<std::uint64_t> send_attempts_{0};
};
enum class LinearSpeedUnit { MotorRpm, MillimetersPerSecond };
struct Command {
    unsigned action = 0, id = 0, confirmations = 0;
    double value = 0, speed = 0;
    std::uint64_t generation = 0, ticket = 0;
    Km3LiftMultiReviewRequest review{};
    LinearSpeedUnit linear_speed_unit = LinearSpeedUnit::MotorRpm;
    Km3LiftNodeIdRequest node_id{};
    Km3LiftP65Tuning tuning{};
    Km3LiftBMotionModeRequest motion_mode{};
    std::uint64_t mode_queued_us = 0;
};
struct Member {
    unsigned id = 0;
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> stop_sequence{0};
    std::atomic<bool> fd_admitted{false};
    std::unique_ptr<ICanDevice> endpoint;
    std::unique_ptr<pmp4010::LinearSession> linear;
    std::unique_ptr<p65::Controller> rotary;
    pmp4010::LinearReview linear_review{};
    const char* review_input_speed_unit = "unknown";
    p65::Review rotary_review{};
    Km3LiftMultiMemberSnapshot cache{};
    Km3LiftMultiEffectiveConfig effective{};
    Km3LiftMultiMemberExecution execution{};
    Km3LiftP65TuningState tuning{};
    Km3LiftFaultStatus faults{};
    ParameterCache parameters{};
    bool reset_pending = false;
    std::array<std::uint64_t, 21> completions{};
    std::array<int32_t, 21> results{};
    bool selected = false, pending = false, fail_stopped = false;
    // Last actual owner-side carry gate, never read by public cache queries.
    bool carry_authorized = false;
    std::uint64_t carry_checked_us = 0;
    double review_anchor = 0, input_speed = 0;
    std::uint64_t prior_start_us = 0, acquire_seq = 0, last_data_us = 0;
    std::uint64_t arrival_deadline_us = 0, review_matched_count = 0;
    std::uint32_t arrival_budget_ms = 0;
    std::ofstream operations, data;
};
struct Group {
    unsigned model = 0;
    mutable std::mutex mutex;
    std::atomic<bool> stop{false}, quit{false};
    std::atomic<std::uint64_t> stop_sequence{0};
    std::atomic<int> runtime_failure{0}, cleanup_error{0};
    std::atomic<bool> owner_finished{false};
    std::atomic<std::uint64_t> stop_requested_us{0};
    std::thread worker;
    std::vector<std::unique_ptr<Member>> members;
    std::unique_ptr<WireLog> wire;
    std::unique_ptr<MultiNodeBus> node_bus;
    std::unique_ptr<MultiP65Slots> slots;
    std::unique_ptr<MultiJointBus> joint_bus;
    std::optional<Command> next;
    Km3LiftMultiGroupSnapshot cache{};
    std::uint64_t generation = 1, review_us = 0, active_generation = 0;
    std::uint64_t acquire_started_us = 0, cancelled_execution_ticket = 0;
    bool processing = false, acquisition = false;
    std::atomic<bool> execution_started{false};
    std::deque<Command> audits;
    bool opened = false, pump_failure_handled = false, owner_exiting = false, owner_faulted = false;
    bool exception_cleanup_finished = false;
};
class MultiRuntime {
public:
    MultiRuntime(const Km3LiftMultiConfig& config, SharedIsolatedChannels injected = {},
                 std::shared_ptr<MultiRuntimeTestHooks> hooks = {}, bool offline_test = false,
                 uint32_t arrival_timeout_ms = 30000,
                 const Km3LiftMultiInitialOptions* initial = nullptr, bool b_debug = false)
        : config_(config), target_key_(LiftTargetKey(config.transport)), hooks_(std::move(hooks)),
          offline_test_(offline_test && config.transport.mock), b_debug_(b_debug) {
        for (unsigned model = 0; model < 2; ++model) {
            auto& g = groups_[model];
            g.model = model;
            g.cache.size = sizeof(g.cache);
            g.cache.abi_version = KM3_LIFT_MULTI_ABI;
            g.cache.model = model;
            const auto count = model ? config.b_count : config.a_count;
            g.cache.member_count = count;
            if (!count)
                g.owner_finished = true;
            const auto base = std::string(config.transport.log_dir) + (model ? "/B" : "/A");
            std::filesystem::create_directories(base);
            for (unsigned i = 0; i < count; ++i) {
                const auto& mc = model ? config.b[i] : config.a[i];
                if (!model && IsLiftTargetQuarantined(target_key_, mc.id))
                    throw std::runtime_error("SDO目标已隔离");
                auto m = std::make_unique<Member>();
                m->id = mc.id;
                InitCache(*m, model, mc);
                const auto dir = base + "/id-" + std::to_string(mc.id);
                std::filesystem::create_directories(dir);
                m->operations.open(dir + "/operations.jsonl", std::ios::app);
                m->data.open(dir + "/data.jsonl", std::ios::app);
                if (!m->operations || !m->data)
                    throw std::runtime_error("无法创建逐机日志");
                m->operations << "{\"event\":\"配置\",\"source\":\"multi_runtime ABI1\","
                              << "\"model\":" << model << ",\"id\":" << mc.id
                              << ",\"mock\":" << config.transport.mock << ",\"scale\":" << mc.scale
                              << ",\"minimum\":" << mc.minimum << ",\"maximum\":" << mc.maximum
                              << "}\n";
                m->operations.flush();
                if (!m->operations)
                    throw std::runtime_error("配置日志写入失败");
                g.members.push_back(std::move(m));
            }
        }
        if (!injected.channels[0] && !injected.channels[1]) {
            if (config.transport.mock) {
                for (unsigned model = 0; model < 2; ++model) {
                    std::vector<std::uint8_t> ids;
                    for (const auto& m : groups_[model].members) ids.push_back(m->id);
                    if (!ids.empty()) {
                        auto mock = std::make_unique<MultiMockCan>(model != 0, ids);
                        if (model)
                            mock->Silent(true);
                        injected.channels[model] = std::move(mock);
                    }
                }
            } else {
                std::array<LysConfig, 2> configs;
                std::array<std::string, 2> raw;
                const char* fixed = std::getenv("KM3_LIFT_FIXED_FD2_PORT");
                for (unsigned model = 0; model < 2; ++model) {
                    auto& lc = configs[model];
                    lc.logical = model ? "P65多机" : "PMMP多机";
                    lc.serial = config.transport.serial;
                    lc.device_type = config.transport.device_type;
                    lc.channel = model ? config.transport.channel_b : config.transport.channel_a;
                    lc.mode = model ? LysMode::Fd : LysMode::Classic;
                    lc.ownership_directory = config.transport.ownership_directory;
                    if (fixed) {
                        lc.capability_source = LysCapabilitySource::UserConfiguredFd2;
                        lc.fixed_fd2_physical_port = fixed;
                        lc.serial.clear();
                    }
                    raw[model] = std::string(config.transport.log_dir) +
                                 (model ? "/B/raw-sdk.jsonl" : "/A/raw-sdk.jsonl");
                }
                injected = MakeSharedIsolatedCan(configs, config.transport.helper_path, {}, raw);
            }
        }
        shared_failure_ = injected.failure;
        for (unsigned model = 0; model < 2; ++model) {
            auto& g = groups_[model];
            if (g.members.empty()) {
                // Handoff includes both already-attached logical channels. The
                // unselected side releases only its attachment; the selected
                // side keeps the one physical helper/device alive.
                if (injected.channels[model] && injected.channels[model]->IsOpen())
                    (void)injected.channels[model]->Close();
                continue;
            }
            const auto dir = std::string(config.transport.log_dir) + (model ? "/B" : "/A");
            g.wire = std::make_unique<WireLog>(std::move(injected.channels[model]), dir, model,
                                               config.transport.serial);
            if (model) {
                g.slots = std::make_unique<MultiP65Slots>(config.powered_b_mask);
                g.joint_bus = std::make_unique<MultiJointBus>(*g.wire, *g.slots);
            } else
                g.node_bus = std::make_unique<MultiNodeBus>(*g.wire);
            for (auto& m : g.members) {
                m->endpoint = model ? g.joint_bus->Endpoint(m->id) : g.node_bus->Endpoint(m->id);
                const auto* row = InitialMember(initial, model, m->id);
                if (!model) {
                    pmp4010::LinearConfig c;
                    c.node_id = m->id;
                    c.motion_stationary_tolerance_mm = 0.001;  // Bench-only 1 micrometre policy.
                    c.zero_stationary_tolerance_mm = 0.001;
                    c.acceleration_mm_s2 = row ? row->acceleration_mm_s2 : 50;
                    c.deceleration_mm_s2 = row ? row->deceleration_mm_s2 : 50;
                    c.mm_per_motor_rev = m->effective.scale;
                    c.min_mm = m->effective.minimum;
                    c.max_mm = m->effective.maximum;
                    m->linear = std::make_unique<pmp4010::LinearSession>(*m->endpoint, c);
                    // Host configuration is immediately queryable. No encoder,
                    // stationary or wire-effective calibration claim exists yet.
                    m->parameters.profile.acceleration_mm_s2 = c.acceleration_mm_s2;
                    m->parameters.profile.deceleration_mm_s2 = c.deceleration_mm_s2;
                    m->parameters.profile.calibration_valid = 0;
                    m->parameters.profile.source = row != nullptr;
                } else {
                    p65::Config c;
                    c.software_position_limits_enabled = !b_debug_;
                    c.host_torque_limit_enabled = !b_debug_;
                    c.native_arrival_timeout_us = uint64_t(arrival_timeout_ms) * 1000;
                    c.joint_id = m->id;
                    c.lift.present = c.lift.deg.present = true;
                    c.lift.deg.range_min = m->effective.minimum;
                    c.lift.deg.range_max = m->effective.maximum;
                    c.lift.deg.tolerance = 0.1;
                    c.lift.reduction_ratio = m->effective.scale;
                    c.lift.direction = 1;
                    c.kp = row ? row->kp : config.transport.kp;
                    c.kd = row ? row->kd : config.transport.kd;
                    c.max_speed_rad_s = config.transport.max_speed_rad_s;
                    c.torque_limit_nm =
                        row ? row->torque_limit_nm : config.transport.torque_limit_nm;
                    m->rotary = std::make_unique<p65::Controller>(*m->endpoint, c);
                    PublishNativePosition(m->parameters, *m->rotary,
                                          m->rotary->Snapshot(MonotonicUs()));
                    m->tuning.size = sizeof(m->tuning);
                    m->tuning.abi_version = KM3_LIFT_P65_TUNING_ABI;
                    m->tuning.kp = c.kp;
                    m->tuning.kd = c.kd;
                    m->tuning.torque_limit_nm = c.torque_limit_nm;
                    const auto encoded = p65::Encode(m->id, 1, {0, 0, c.kp, c.kd, 0}).value();
                    const auto* slot = encoded.data.data() + 2 + 10 * (m->id - 1);
                    m->tuning.effective_kp =
                        (slot[4] | (unsigned(slot[5]) << 8)) / 65535.0 * p65::kKpMax;
                    m->tuning.effective_kd =
                        (slot[6] | (unsigned(slot[7]) << 8)) / 65535.0 * p65::kKdMax;
                }
            }
        }
        try {
            for (auto& g : groups_)
                if (!g.members.empty())
                    g.worker = std::thread([this, &g] { Run(g); });
        } catch (...) {
            Shutdown();
            throw;
        }
    }
    ~MultiRuntime() { Shutdown(); }
    int DebugPolicy(Km3LiftBDebugPolicyState* state) const {
        if (!state || state->size != sizeof(*state) ||
            state->abi_version != KM3_LIFT_B_DEBUG_POLICY_ABI)
            return kInvalid;
        state->software_position_limits_enabled = !b_debug_;
        state->host_torque_limit_enabled = !b_debug_;
        return 0;
    }
    int Request(unsigned model, unsigned id, unsigned action, double value, double speed,
                unsigned confirmations) {
        auto* m = Find(model, id);
        if (model == 1 && action == 5 && confirmations != 2)
            return kRejected;
        if (!m || !Finite(value) || !Finite(speed) || action < 1 || action > 15)
            return kInvalid;
        if (closed_)
            return 2001;
        if (cleanup_requested_)
            return kBusy;
        if (releasing_ || (closing_ && action != KM3_LIFT_STOP && action != KM3_LIFT_DISABLE &&
                           action != KM3_LIFT_ACK_ALARM))
            return kRejected;
        auto& g = groups_[model];
        if (action == KM3_LIFT_STOP) {
            std::lock_guard<std::mutex> lock(g.mutex);
            if (const auto error = MutationErrorLocked(g))
                return error;
            if (g.cache.execute_active || g.stop)
                RequestStopLocked(g);
            else {
                g.stop_requested_us = MonotonicUs();
                ++m->stop_sequence;
                m->stop = true;
            }
            return 0;
        }
        if ((action == KM3_LIFT_DISABLE || action == KM3_LIFT_MECHANICAL_ZERO ||
             action == KM3_LIFT_ENABLE_WITH_CAPTURE ||
             action == KM3_LIFT_MECHANICAL_ZERO_WITH_CAPTURE) &&
            confirmations != 2)
            return kRejected;
        if ((action == 14 || action == 15) && !model)
            return kRejected;
        // Explicit group tickets are the sole multi-motion authority.
        if (action == 6 || action == 7 || action == 8)
            return kRejected;
        if ((action == 12 || action == 13) && !config_.transport.mock)
            return kRejected;
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        if (m->parameters.node.controls_frozen && action != KM3_LIFT_DISABLE &&
            action != KM3_LIFT_ACK_ALARM)
            return kRejected;
        if (action == KM3_LIFT_ACK_ALARM) {
            if (g.audits.size() >= 16)
                return kBusy;
            m->cache.state.alarm = 0;
            ++m->cache.state.commands_completed;
            m->completions[11] = m->cache.state.commands_completed;
            m->results[11] = 0;
            g.audits.push_back(Command{11, id});
            return 0;
        }
        if (g.next || g.processing || g.stop || m->stop || m->pending || m->cache.state.busy ||
            g.cache.execute_active)
            return kBusy;
        InvalidateLocked(g);
        g.next = Command{action, id, confirmations, value, speed, g.generation};
        m->pending = true;
        m->cache.state.busy = 1;
        if (action == 15) {
            auto& z = m->cache.zero_operation;
            const auto seq = z.operation_seq + 1;
            z = {};
            z.size = sizeof(z);
            z.abi_version = KM3_LIFT_ZERO_OPERATION_ABI;
            z.axis = model;
            z.applicable = 1;
            z.operation_seq = seq;
            z.started_us = MonotonicUs();
            z.active = 1;
            z.stage = static_cast<unsigned>(p65::ZeroStage::Requested);
        }
        return 0;
    }
    int QueueParameters(unsigned model, unsigned id, const Km3LiftProfileConfig* profile,
                        const Km3LiftNodeIdRequest* node) {
        auto* m = Find(model, id);
        if (model != 0 || !m || (profile ? !ValidProfile(profile) : !ValidNodeRequest(node, id)))
            return kInvalid;
        if (closed_ || closing_ || releasing_ || cleanup_requested_)
            return kRejected;
        auto& g = groups_[model];
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        if (m->parameters.node.controls_frozen)
            return kRejected;
        if (node && Find(0, node->new_id))
            return kRejected;
        if (g.next || g.processing || g.stop || m->stop || m->pending || m->cache.state.busy ||
            g.cache.execute_active)
            return kBusy;
        InvalidateLocked(g);
        Command c;
        c.action = profile ? 18u : 19u;
        c.id = id;
        c.generation = g.generation;
        if (profile) {
            c.value = profile->acceleration_mm_s2;
            c.speed = profile->deceleration_mm_s2;
        } else {
            c.node_id = *node;
            QueueNodeId(m->parameters, *node);
        }
        g.next = c;
        m->pending = true;
        m->cache.state.busy = 1;
        return 0;
    }
    template <class T>
    int Parameter(unsigned model, unsigned id, T* out, T ParameterCache::*field, unsigned version,
                  bool linear_only = true) {
        auto* m = Find(model, id);
        if (!m || (linear_only && model != 0) || !out || out->size != sizeof(*out) ||
            out->abi_version != version)
            return kInvalid;
        std::lock_guard<std::mutex> lock(groups_[model].mutex);
        *out = m->parameters.*field;
        if constexpr (std::is_same_v<T, Km3LiftProfileReview>)
            out->ready =
                out->ready && m->cache.state.review_ready && AdmissibleLocked(groups_[model]);
        return 0;
    }
    int SetTuning(unsigned model, unsigned id, const Km3LiftP65Tuning* tuning) {
        auto* m = Find(model, id);
        if (model != 1 || !m || !tuning || tuning->size != sizeof(*tuning) ||
            tuning->abi_version != KM3_LIFT_P65_TUNING_ABI || !Finite(tuning->kp) ||
            tuning->kp <= 0 || tuning->kp > p65::kKpMax || !Finite(tuning->kd) || tuning->kd <= 0 ||
            tuning->kd > p65::kKdMax || !Finite(tuning->torque_limit_nm) ||
            tuning->torque_limit_nm <= 0 || tuning->torque_limit_nm > p65::kTorqueMaxNm ||
            !ValidTuning(tuning->kp, tuning->kd, tuning->torque_limit_nm))
            return kInvalid;
        if (closed_ || closing_ || releasing_ || cleanup_requested_)
            return kRejected;
        auto& g = groups_[model];
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        if (g.next || g.processing || g.stop || g.cache.execute_active || g.cache.review_ready)
            return kBusy;
        for (const auto& member : g.members)
            if (member->pending || member->stop || member->cache.state.busy ||
                member->cache.motion.trajectory_active)
                return kBusy;
        InvalidateLocked(g);
        g.next = Command{20, id, 0, 0, 0, g.generation};
        g.next->tuning = *tuning;
        m->pending = true;
        m->tuning.pending = 1;
        m->cache.state.busy = 1;
        return 0;
    }
    int SetMotionMode(const Km3LiftBMotionModeRequest* request) {
        if (!request || request->size != sizeof(*request) ||
            request->abi_version != KM3_LIFT_B_MOTION_MODE_ABI || request->reserved ||
            !request->count || request->count > 6)
            return kInvalid;
        if (!b_debug_ || closed_ || closing_ || releasing_ || cleanup_requested_)
            return kRejected;
        unsigned mask = 0;
        for (unsigned i = 0; i < request->count; ++i) {
            const auto& r = request->members[i];
            if (!Find(1, r.id) || r.mode > 1 || (mask & (1u << (r.id - 1))) ||
                !Finite(r.speed_deg_s) || p65::DegToRad(r.speed_deg_s) <= 0 ||
                p65::DegToRad(r.speed_deg_s) > config_.transport.max_speed_rad_s ||
                !Finite(r.max_step_deg) ||
                p65::DegToRad(r.max_step_deg) < p65::kPositionMaxRad / 32767 ||
                p65::DegToRad(r.max_step_deg) > p65::kPositionMaxRad)
                return kInvalid;
            mask |= 1u << (r.id - 1);
        }
        auto& g = groups_[1];
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        // Acquire sets execute_active under this lock before it queues work.
        // The owner-only acquisition flag distinguishes Monitor paths and may
        // be cleared after completion; it is neither needed nor safe to read here.
        if (g.next || g.processing || g.stop || g.cache.execute_active)
            return kBusy;
        for (const auto& m : g.members)
            if (m->pending || m->stop || m->cache.state.busy ||
                m->cache.motion.trajectory_active)
                return kBusy;
        // Revokes any old ready review. Queued/processing reviews were rejected
        // above, and the common generation prevents delayed execution reuse.
        InvalidateLocked(g);
        Command c;
        c.action = 103;
        c.generation = g.generation;
        c.motion_mode = *request;
        c.mode_queued_us = MonotonicUs();
        g.next = c;
        for (unsigned i = 0; i < request->count; ++i) {
            auto& m = *Find(1, request->members[i].id);
            m.pending = true;
            m.cache.state.busy = 1;
            m.parameters.motion_mode.pending = 1;
        }
        return 0;
    }
    int MotionMode(unsigned id, Km3LiftBMotionModeState* out) {
        return Parameter(1, id, out, &ParameterCache::motion_mode,
                         KM3_LIFT_B_MOTION_MODE_ABI, false);
    }
    int Tuning(unsigned model, unsigned id, Km3LiftP65TuningState* out) {
        auto* m = Find(model, id);
        if (model != 1 || !m || !out || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_P65_TUNING_ABI)
            return kInvalid;
        std::lock_guard<std::mutex> lock(groups_[model].mutex);
        *out = m->tuning;
        return 0;
    }
    int SetRange(unsigned model, unsigned id, double minimum, double maximum) {
        auto* m = Find(model, id);
        if (!m || !Finite(minimum) || !Finite(maximum) || minimum >= maximum)
            return kInvalid;
        if (closed_ || closing_ || releasing_ || cleanup_requested_)
            return kRejected;
        auto& g = groups_[model];
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        if (g.next || g.processing || g.stop || m->stop || m->pending || m->cache.state.busy ||
            g.cache.execute_active)
            return kBusy;
        if (m->parameters.node.controls_frozen)
            return kRejected;
        InvalidateLocked(g);
        g.next = Command{16, id, 0, minimum, maximum, g.generation};
        m->pending = true;
        m->cache.state.busy = 1;
        return 0;
    }
    int Review(const Km3LiftMultiReviewRequest* request,
               LinearSpeedUnit unit = LinearSpeedUnit::MotorRpm) {
        if (!request || request->size != sizeof(*request) ||
            request->abi_version != KM3_LIFT_MULTI_ABI || request->model > 1 ||
            (unit == LinearSpeedUnit::MillimetersPerSecond &&
             request->model != KM3_LIFT_MULTI_PMMP) ||
            !request->ticket || !request->count || request->count > 8)
            return kInvalid;
        if (closed_ || closing_ || releasing_ || cleanup_requested_)
            return kRejected;
        auto& g = groups_[request->model];
        std::set<unsigned> ids;
        for (unsigned i = 0; i < request->count; ++i) {
            const auto& t = request->targets[i];
            if (!Find(request->model, t.id) || !ids.insert(t.id).second || t.relative > 1 ||
                !Finite(t.value) || !Finite(t.speed) || (!request->model && t.speed <= 0))
                return kInvalid;
        }
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        for (unsigned i = 0; i < request->count; ++i)
            if (Find(request->model, request->targets[i].id)->parameters.node.controls_frozen)
                return kRejected;
        if (g.members.empty() || g.next || g.processing || g.stop || g.cache.execute_active)
            return kBusy;
        for (const auto& m : g.members)
            if (m->pending || m->cache.state.busy)
                return kBusy;
        if (!used_tickets_.insert(request->ticket).second)
            return kRejected;
        InvalidateLocked(g);
        for (auto& member : g.members) {
            auto& e = member->execution;
            e = {};
            e.size = sizeof(e);
            e.abi_version = KM3_LIFT_MULTI_EXECUTION_ABI;
            e.model = g.model;
            e.id = member->id;
        }
        g.cache.review_ticket = request->ticket;
        g.cache.completed_ticket = 0;
        g.cache.error = 0;
        g.cache.selected_count = request->count;
        g.next = Command{};
        g.next->action = 100;
        g.next->review = *request;
        g.next->linear_speed_unit = unit;
        g.next->ticket = request->ticket;
        g.next->generation = g.generation;
        for (auto& m : g.members) m->selected = ids.count(m->id);
        return 0;
    }
    int Execute(unsigned model, std::uint64_t ticket) {
        if (model > 1 || !ticket)
            return kInvalid;
        if (closed_ || closing_ || releasing_ || cleanup_requested_)
            return kRejected;
        auto& g = groups_[model];
        std::lock_guard<std::mutex> lock(g.mutex);
        if (MutationErrorLocked(g) || g.next || g.processing || g.stop || !g.cache.review_ready ||
            g.cache.review_ticket != ticket || !AdmissibleLocked(g))
            return kRejected;
        g.cache.review_ready = 0;
        g.cache.execute_active = 1;
        g.cache.completed_ticket = 0;
        g.cache.error = 0;
        g.cache.first_start_tx_us = g.cache.last_start_tx_us = g.cache.start_send_skew_us = 0;
        g.active_generation = g.generation;
        g.execution_started = false;
        g.next = Command{};
        g.next->action = 101;
        g.next->ticket = ticket;
        g.next->generation = g.generation;
        for (auto& m : g.members)
            if (m->selected) {
                m->cache.phase = 0;
                m->execution.ticket = ticket;
                m->cache.admitted = m->cache.start_observed = 0;
                m->cache.first_start_tx_us = 0;
                m->arrival_deadline_us = 0;
                m->review_matched_count = m->cache.diagnostics.matched_reply_count;
                m->cache.state.review_ready = 0;
                m->fail_stopped = false;
            }
        return 0;
    }
    int Acquire(std::uint64_t ticket, unsigned confirmations) {
        if (!ticket || confirmations != 2 || closed_ || releasing_ || cleanup_requested_)
            return kRejected;
        auto& g = groups_[1];
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        if (g.members.empty() || g.next || g.processing || g.stop || g.cache.execute_active)
            return kBusy;
        for (const auto& m : g.members)
            if (m->pending || m->cache.state.busy)
                return kBusy;
        if (!used_tickets_.insert(ticket).second)
            return kRejected;
        InvalidateLocked(g);
        g.cache.review_ticket = ticket;
        g.cache.completed_ticket = 0;
        g.cache.error = 0;
        g.cache.execute_active = 1;
        g.cache.selected_count = g.members.size();
        g.active_generation = g.generation;
        g.next = Command{};
        g.next->action = 102;
        g.next->ticket = ticket;
        g.next->generation = g.generation;
        for (auto& m : g.members) m->selected = true;
        return 0;
    }
    int Invalidate(unsigned model) {
        if (model > 1)
            return kInvalid;
        if (closed_)
            return 2001;
        if (cleanup_requested_)
            return kBusy;
        auto& g = groups_[model];
        std::lock_guard<std::mutex> lock(g.mutex);
        if (const auto error = MutationErrorLocked(g))
            return error;
        InvalidateLocked(g);
        return 0;
    }
    int StopAll() {
        if (closed_)
            return 2001;
        if (cleanup_requested_)
            return kBusy;
        int result = 0;
        for (auto& g : groups_) {
            std::lock_guard<std::mutex> lock(g.mutex);
            if (g.members.empty())
                continue;
            if (const auto error = MutationErrorLocked(g))
                result = error;
            else
                RequestStopLocked(g);
        }
        return result;
    }
    int MemberSnapshot(unsigned model, unsigned id, Km3LiftMultiMemberSnapshot* out) {
        auto* m = Find(model, id);
        if (!m || !out || out->size != sizeof(*out) || out->abi_version != KM3_LIFT_MULTI_ABI)
            return kInvalid;
        auto& g = groups_[model];
        std::lock_guard<std::mutex> lock(g.mutex);
        *out = m->cache;
        AgeSnapshot(*out);
        out->state.busy |= m->pending || m->stop.load() || g.stop.load() || g.processing ||
                           g.next.has_value() ||
                           (cleanup_requested_.load() && !resources_closed_.load());
        out->motion.resources_closed = resources_closed_.load();
        out->motion.resource_release_unknown = released_unknown_.load();
        out->motion.resource_release_eligible = !g.next && !g.processing && !g.stop && !m->stop &&
                                                !m->pending && !g.cache.execute_active &&
                                                MemberReleaseEligible(*out);
        return 0;
    }
    int FaultStatus(unsigned model, unsigned id, Km3LiftFaultStatus* out) {
        auto* m = Find(model, id);
        if (!m || !out || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_FAULT_STATUS_ABI)
            return kInvalid;
        std::lock_guard<std::mutex> lock(groups_[model].mutex);
        *out = m->faults;
        out->size = sizeof(*out);
        out->abi_version = KM3_LIFT_FAULT_STATUS_ABI;
        const auto now = MonotonicUs();
        if (!m->cache.state.online || !out->feedback_us || now < out->feedback_us ||
            now - out->feedback_us > (model ? 100000u : 300000u))
            out->fresh = 0;
        if (SharedFailure()) {
            out->fresh = 0;
            out->transport_quarantined = out->motion_blocked = 1;
        }
        return 0;
    }
    int GroupSnapshot(unsigned model, Km3LiftMultiGroupSnapshot* out) {
        if (model > 1 || !out || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_MULTI_ABI)
            return kInvalid;
        auto& g = groups_[model];
        std::lock_guard<std::mutex> lock(g.mutex);
        *out = g.cache;
        out->resources_closed = resources_closed_.load();
        const auto now = MonotonicUs();
        for (const auto& m : g.members) {
            const auto feedback = m->cache.state.feedback_us;
            out->max_feedback_age_us = std::max(out->max_feedback_age_us,
                                                feedback && now >= feedback ? now - feedback : now);
        }
        if (!AdmissibleLocked(g))
            out->review_ready = 0;
        if (SharedFailure() || g.runtime_failure) {
            out->review_ready = 0;
            out->error = SharedFailure() ? SharedFailure() : g.runtime_failure.load();
        }
        return 0;
    }
    int Effective(unsigned model, unsigned id, Km3LiftMultiEffectiveConfig* out) {
        auto* m = Find(model, id);
        if (!m || !out || out->size != sizeof(*out) || out->abi_version != KM3_LIFT_MULTI_ABI)
            return kInvalid;
        std::lock_guard<std::mutex> lock(groups_[model].mutex);
        *out = m->effective;
        return 0;
    }
    int ActionResult(unsigned model, unsigned id, unsigned action, std::uint64_t* seq,
                     int32_t* rc) {
        auto* m = Find(model, id);
        if (!m || !seq || !rc || action < 1 || action > 20)
            return kInvalid;
        std::lock_guard<std::mutex> lock(groups_[model].mutex);
        *seq = m->completions[action];
        *rc = m->results[action];
        return 0;
    }
    int MemberExecution(unsigned model, unsigned id, Km3LiftMultiMemberExecution* out) {
        auto* m = Find(model, id);
        if (!m || !out || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_MULTI_EXECUTION_ABI)
            return kInvalid;
        std::lock_guard<std::mutex> lock(groups_[model].mutex);
        *out = m->execution;
        return 0;
    }
    int CloseStatus(Km3LiftMultiCloseStatus* out) {
        if (!out || out->size != sizeof(*out) ||
            out->abi_version != KM3_LIFT_MULTI_CLOSE_STATUS_ABI)
            return kInvalid;
        std::scoped_lock<std::mutex, std::mutex> locks(groups_[0].mutex, groups_[1].mutex);
        *out = {};
        out->size = sizeof(*out);
        out->abi_version = KM3_LIFT_MULTI_CLOSE_STATUS_ABI;
        out->closing = closing_;
        out->cleanup_active = cleanup_requested_ && !resources_closed_;
        out->resources_closed = resources_closed_;
        out->release_unknown = released_unknown_ || releasing_;
        if (out->resources_closed) {
            out->result = out->release_unknown ? kUnknown : 0;
            return 0;
        }
        if (cleanup_requested_) {
            out->guard = KM3_LIFT_CLOSE_CLEANUP;
            out->result = kBusy;
            return 0;
        }
        unsigned unknown_model = 0, unknown_id = 0;
        bool unknown = false;
        for (const auto& g : groups_) {
            out->model = g.model;
            out->id = 0;
            if (g.next || g.processing || g.stop || g.cache.execute_active || !g.audits.empty()) {
                out->guard = KM3_LIFT_CLOSE_QUEUED_WORK;
                break;
            }
            for (const auto& m : g.members) {
                auto c = m->cache;
                AgeSnapshot(c);
                out->id = m->id;
                if (m->stop || m->pending || c.state.busy || c.motion.host_action_active)
                    out->guard = KM3_LIFT_CLOSE_HOST_WORK;
                else if (g.exception_cleanup_finished) {
                    if (!unknown) {
                        unknown = true;
                        unknown_model = g.model;
                        unknown_id = m->id;
                    }
                } else if (g.model && c.state.enabled)
                    out->guard = KM3_LIFT_CLOSE_ENABLED_B;
                else {
                    const auto now = MonotonicUs();
                    const bool sealed = g.model && c.motion.disabled_exit_observed &&
                                        now >= c.motion.disabled_exit_mono_us &&
                                        now <= c.motion.disabled_exit_expires_us;
                    if (!sealed && (!c.state.fresh || SharedFailure())) {
                        if (!unknown) {
                            unknown = true;
                            unknown_model = g.model;
                            unknown_id = m->id;
                        }
                    } else if (!sealed &&
                               (c.state.moving ||
                                (g.model ? !c.motion.stationary_observed : c.state.velocity != 0)))
                        out->guard = KM3_LIFT_CLOSE_MOVING;
                }
                if (out->guard)
                    break;
            }
            if (out->guard)
                break;
        }
        if (!out->guard && unknown) {
            out->guard = KM3_LIFT_CLOSE_STALE;
            out->model = unknown_model;
            out->id = unknown_id;
        }
        out->result = out->guard == KM3_LIFT_CLOSE_STALE ? kUnknown : out->guard ? kBusy : 0;
        if (!out->guard)
            out->model = out->id = 0;
        return 0;
    }
    int Close() {
        if (closed_)
            return released_unknown_ ? kUnknown : 0;
        if (cleanup_requested_) {
            for (const auto& g : groups_)
                if (!g.owner_finished)
                    return kBusy;
            // Every SDK Close, worker log flush and owner cleanup has ended.
            // Joining already-finished threads cannot wait on an IO operation.
            for (auto& g : groups_)
                if (g.worker.joinable())
                    g.worker.join();
            int error = 0;
            for (const auto& g : groups_)
                if (g.cleanup_error)
                    error = g.cleanup_error;
            resources_closed_ = true;
            closed_ = true;
            if (error || releasing_) {
                released_unknown_ = true;
                return kUnknown;
            }
            return 0;
        }
        if (!closing_) {
            closing_ = true;
            StopAll();
            return kBusy;
        }
        bool unknown = false;
        // Stop publication and cleanup admission share these locks. A STOP
        // either remains visible here or is rejected after quit is committed.
        std::scoped_lock<std::mutex, std::mutex> locks(groups_[0].mutex, groups_[1].mutex);
        for (auto& g : groups_) {
            if (g.next || g.processing || g.stop || g.cache.execute_active || !g.audits.empty())
                return kBusy;
            for (auto& m : g.members) {
                auto s = m->cache;
                AgeSnapshot(s);
                if (m->stop || m->pending || s.state.busy || s.motion.host_action_active)
                    return kBusy;
                if (g.exception_cleanup_finished) {
                    unknown = true;
                    continue;
                }
                if (g.model && s.state.enabled)
                    return kBusy;  // HOLD owner must remain alive.
                const auto now = MonotonicUs();
                const bool sealed = g.model && s.motion.disabled_exit_observed &&
                                    now >= s.motion.disabled_exit_mono_us &&
                                    now <= s.motion.disabled_exit_expires_us;
                if (!sealed && (!s.state.fresh || SharedFailure()))
                    unknown = true;
                else if (!sealed && (s.state.moving || (g.model ? !s.motion.stationary_observed
                                                                : s.state.velocity != 0)))
                    return kBusy;
            }
        }
        if (unknown)
            return kUnknown;
        cleanup_requested_ = true;
        for (auto& g : groups_) g.quit = true;
        return kBusy;
    }
    int ReleaseUnknown(unsigned confirmations) {
        if (confirmations != 2 || !closing_)
            return kRejected;
        if (cleanup_requested_ && !closed_) {
            const auto rc = Close();
            return closed_ ? (released_unknown_ ? 0 : kRejected) : rc;
        }
        if (closed_)
            return released_unknown_ ? 0 : kRejected;
        {
            // Share Close/STOP's final admission boundary here too. Releasing
            // the locks before latching quit could otherwise accept a late STOP
            // whose owner has just been told to leave.
            std::scoped_lock<std::mutex, std::mutex> locks(groups_[0].mutex, groups_[1].mutex);
            for (auto& g : groups_) {
                if ((g.owner_exiting && !g.owner_finished) || g.next || g.processing || g.stop ||
                    g.cache.execute_active || !g.audits.empty())
                    return kBusy;
                for (const auto& m : g.members)
                    if (m->pending || m->stop || !MemberReleaseEligible(m->cache))
                        return kBusy;
            }
            releasing_ = true;
            cleanup_requested_ = true;
            for (auto& g : groups_) g.quit = true;
        }
        return kBusy;
    }
    bool ResourcesClosed() const { return resources_closed_; }
    bool OfflineTest() const { return offline_test_; }

private:
    Member* Find(unsigned model, unsigned id) {
        if (model > 1)
            return nullptr;
        for (auto& m : groups_[model].members)
            if (m->id == id)
                return m.get();
        return nullptr;
    }
    void InitCache(Member& m, unsigned model, const Km3LiftMultiMemberConfig& config) {
        auto& c = m.cache;
        c.size = sizeof(c);
        c.abi_version = KM3_LIFT_MULTI_ABI;
        c.model = model;
        m.execution.size = sizeof(m.execution);
        m.execution.abi_version = KM3_LIFT_MULTI_EXECUTION_ABI;
        m.execution.model = model;
        m.execution.id = m.id;
        c.id = m.id;
        c.state.size = sizeof(c.state);
        std::strncpy(c.state.serial, config_.transport.serial, sizeof(c.state.serial) - 1);
        c.diagnostics.size = sizeof(c.diagnostics);
        c.diagnostics.abi_version = KM3_LIFT_DIAGNOSTICS_ABI;
        c.diagnostics.axis = model;
        c.diagnostics.applicable = model;
        c.motion.size = sizeof(c.motion);
        c.motion.abi_version = KM3_LIFT_MOTION_ABI;
        c.motion.axis = model;
        c.motion.applicable = model;
        c.zero_operation.size = sizeof(c.zero_operation);
        c.zero_operation.abi_version = KM3_LIFT_ZERO_OPERATION_ABI;
        c.zero_operation.axis = model;
        c.zero_operation.applicable = model;
        auto& e = m.effective;
        e.size = sizeof(e);
        e.abi_version = KM3_LIFT_MULTI_ABI;
        e.model = model;
        e.id = m.id;
        e.scale = config.scale;
        e.minimum = config.minimum;
        e.maximum = config.maximum;
    }
    int SharedFailure() const { return shared_failure_ ? shared_failure_->load() : 0; }
    bool MemberReleaseEligible(const Km3LiftMultiMemberSnapshot& c) const {
        if (c.state.busy || c.motion.host_action_active)
            return false;
        const auto& g = groups_[c.model];
        if (g.exception_cleanup_finished && g.owner_finished && !g.next && !g.processing &&
            !g.stop && !g.cache.execute_active && g.audits.empty())
            return true;  // Exception cleanup returned: release objects only.
        if (c.model)
            return c.diagnostics.disable_admitted || groups_[1].wire->SendAttempts() == 0;
        // This exception is transport evidence, never an arbitrary alarm/range
        // error. The joined owner releases communication only, not a motor stop.
        return c.transport_uncertain || SharedFailure() || (!c.state.enabled && !c.state.moving);
    }
    void AgeSnapshot(Km3LiftMultiMemberSnapshot& c) const {
        const auto now = MonotonicUs();
        if (!c.state.feedback_us || now < c.state.feedback_us ||
            now - c.state.feedback_us > (c.model ? 100000u : 300000u)) {
            c.state.fresh = 0;
            c.state.review_ready = 0;
            c.motion.stationary_observed = 0;
        }
        if (now > c.motion.disabled_exit_expires_us)
            c.motion.disabled_exit_observed = 0;
        if (SharedFailure()) {
            c.transport_uncertain = 1;
            c.state.online = c.state.fresh = c.state.review_ready = 0;
            c.state.error = SharedFailure();
            c.state.alarm = 1;
            c.motion.stationary_observed = c.motion.disabled_exit_observed = 0;
        }
    }
    bool AdmissibleLocked(const Group& g) const {
        if (g.stop || g.runtime_failure || SharedFailure() || !g.cache.review_ready ||
            !g.review_us || MonotonicUs() - g.review_us >= 30000000 || g.cache.working_set_invalid)
            return false;
        for (const auto& m : g.members)
            if (m->selected) {
                auto c = m->cache;
                AgeSnapshot(c);
                if (m->stop || !c.state.fresh || !c.state.enabled || c.state.fault ||
                    c.state.alarm || c.state.busy ||
                    std::abs(c.state.position - m->review_anchor) >= (g.model ? 0.1 : 0.001))
                    return false;
            }
        return true;
    }
    void CompleteActionLocked(Member& m, unsigned action, int result) {
        ++m.cache.state.commands_completed;
        m.completions[action] = m.cache.state.commands_completed;
        m.results[action] = result;
        m.pending = false;
        if (action == 20) {
            m.tuning.completion = m.completions[action];
            m.tuning.result = result;
            m.tuning.pending = 0;
        }
        if (action == 19 && result)
            CancelNodeId(m.parameters, result);
        if (action == 15 && result && m.cache.zero_operation.active) {
            auto& z = m.cache.zero_operation;
            z.active = 0;
            z.stage = 6;
            z.phase = 4;
            z.error = result;
            z.completed_us = MonotonicUs();
        }
    }
    void InvalidateLocked(Group& g, bool force = false) {
        if (g.cache.execute_active && !force) {
            g.cache.review_ready = 0;
            for (auto& m : g.members) {
                m->cache.state.review_ready = 0;
                m->parameters.review.ready = 0;
            }
            return;
        }
        const bool was_ready = g.cache.review_ready;
        ++g.generation;
        const auto old = g.cache.review_ticket;
        g.cache.review_ready = 0;
        if (old && (was_ready || !g.cache.completed_ticket || g.cache.execute_active)) {
            g.cache.completed_ticket = old;
            g.cache.error = kRejected;
        }
        g.cache.execute_active = 0;
        for (auto& m : g.members) {
            m->cache.state.review_ready = 0;
            m->parameters.review.ready = 0;
        }
        if (g.next && g.next->action == 103)
            CompleteMotionModeLocked(g, *g.next, kRejected);
        if (g.next && g.next->action >= 100)
            g.next.reset();
    }
    int MutationErrorLocked(const Group& g) const {
        if (cleanup_requested_ || g.quit)
            return kBusy;
        if (g.runtime_failure)
            return g.runtime_failure;
        if (g.owner_exiting || g.owner_finished)
            return kUnknown;
        return 0;
    }
    void RequestStopLocked(Group& g) {
        // Caller holds the same lock as owner termination and Close admission.
        g.stop_requested_us = MonotonicUs();
        if (g.cache.execute_active)
            g.cancelled_execution_ticket = g.cache.review_ticket;
        ++g.stop_sequence;
        g.stop = true;
        for (auto& m : g.members) {
            ++m->stop_sequence;
            m->stop = true;
        }
        if (g.next && g.next->action < 100) {
            auto* m = Find(g.model, g.next->id);
            if (m)
                CompleteActionLocked(*m, g.next->action, kRejected);
        }
        if (g.next && g.next->action == 103)
            CompleteMotionModeLocked(g, *g.next, kRejected);
        g.next.reset();
        InvalidateLocked(g, true);
    }
    Status Perform(Group& g, Member& m, const Command& c) {
        const auto now = MonotonicUs();
        if (c.action == 13) {
            if (c.value < 0 || c.value > 500000 || !g.wire->Mock())
                return Rejected();
            g.wire->Mock()->DelayNode(m.id, static_cast<std::uint64_t>(c.value));
            return Status::Ok();
        }
        if (c.action == 12) {
            if (!g.wire->Mock())
                return Rejected();
            g.wire->Mock()->FaultNode(m.id, !g.model && c.value == 1);
            return Status::Ok();
        }
        if (m.linear) {
            switch (c.action) {
            case 1:
                return m.linear->Enable();
            case 2:
                return m.linear->Stop();
            case 3:
                return m.linear->Disable();
            case 4:
                return m.linear->SetSoftwareZero();
            case 5:
                return m.linear->ResetFault();
            case 9:
                return m.linear->Configure(c.value);
            case 10:
                return m.linear->SetMechanicalZero(&m.stop);
            case 16:
                return m.linear->SetRange(c.value, c.speed);
            case 18:
                return m.linear->SetProfile(c.value, c.speed);
            case 19:
                return m.linear->ConfigureNodeId(c.node_id.new_id, &m.stop);
            default:
                return Rejected();
            }
        }
        switch (c.action) {
        case 20:
            return m.rotary->SetTuning(c.tuning.kp, c.tuning.kd, c.tuning.torque_limit_nm, now);
        case 5:
            return m.rotary->RecoverFault(now, c.confirmations == 2, c.confirmations == 2, &m.stop);
        case 1:
            return m.rotary->Enable(now);
        case 2: {
            const auto s = m.rotary->Snapshot(now);
            m.rotary->CancelEnableCapture();
            m.rotary->CancelMechanicalZeroCapture();
            if (s.fresh && !s.enabled && !s.fault && !s.safety_latched && s.error == ErrorCode::Ok)
                return Status::Ok();
            return m.rotary->Stop(now);
        }
        case 3:
            return m.rotary->Disable(now, true, true);
        case 4:
            return m.rotary->SetSoftwareZero(now);
        case 10:
            return m.rotary->MechanicalZero(now, true, true);
        case 14:
            return m.rotary->EnableWithCapture(now, true, true, &m.stop);
        case 15:
            return m.rotary->MechanicalZeroWithCapture(now, true, true, &m.stop);
        case 16:
            return m.rotary->SetRange(c.value, c.speed, now);
        default:
            return Rejected();
        }
    }
    void Publish(Group& g, Member& m, Status status, Command command = {}) {
        const auto now = MonotonicUs();
        Km3LiftMultiMemberSnapshot logged;
        Km3LiftMultiEffectiveConfig effective;
        ParameterCache parameters_logged;
        Km3LiftP65TuningState tuning_logged;
        Km3LiftFaultStatus fault_logged{};
        std::uint64_t arrival_deadline = 0;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            auto& c = m.cache;
            auto& s = c.state;
            auto& fault = m.faults;
            fault.size = sizeof(fault);
            fault.abi_version = KM3_LIFT_FAULT_STATUS_ABI;
            if (m.rotary) {
                const auto recovery = m.rotary->Snapshot(now);
                if (command.action == 5 && status && recovery.recovery_active) {
                    m.reset_pending = true;
                    command.action = 0;
                }
                if (m.reset_pending && !recovery.recovery_active) {
                    m.reset_pending = false;
                    const auto terminal = recovery.recovery_phase == driver::Phase::Confirmed
                                              ? Status::Ok()
                                              : Status(recovery.recovery_error == ErrorCode::Ok
                                                           ? ErrorCode::ECommandRejected
                                                           : recovery.recovery_error);
                    if (command.action && command.action != 5)
                        CompleteActionLocked(m, 5, Code(terminal));
                    else {
                        command.action = 5;
                        command.id = m.id;
                        status = terminal;
                    }
                }
            }
            if (m.linear) {
                const auto& p = m.linear->Snapshot();
                s.online = p.online;
                s.enabled = p.enabled;
                s.moving = p.moving;
                s.fresh = p.online && p.feedback_us && now >= p.feedback_us &&
                          now - p.feedback_us < 300000;
                s.fault = p.fault || p.quarantined;
                c.transport_uncertain = p.quarantined || SharedFailure();
                s.feedback_us = p.feedback_us;
                s.position = p.position_mm;
                s.velocity = p.velocity_mm_s;
                fault.valid = p.fault_status_valid;
                fault.device_fault = p.fault;
                fault.warning = p.warning;
                fault.active_alarm = p.active_alarm || p.fault;
                fault.motion_blocked =
                    p.fault || p.active_alarm || p.quarantined || m.linear->ControlsFrozen();
                fault.transport_quarantined = p.quarantined;
                fault.statusword = p.statusword;
                fault.error_register = p.error_register;
                fault.last_device_error = p.fault_code;
                fault.fault_bits = 0;
                if (p.quarantined) {
                    g.node_bus->Quarantine(m.id);
                    QuarantineLiftTarget(target_key_, m.id);
                }
                const auto& cfg = m.linear->Config();
                m.effective.scale = cfg.mm_per_motor_rev;
                m.effective.minimum = cfg.min_mm;
                m.effective.maximum = cfg.max_mm;
                m.effective.motion_timed_out = p.motion_timed_out;
                m.effective.motion_stop_error = static_cast<int>(p.motion_stop_error);
                if (p.last_error != ErrorCode::Ok)
                    status = Status(p.last_error);
            } else {
                const auto p = m.rotary->Snapshot(now);
                PublishTrajectoryLimit(m.parameters, p, g.model);
                PublishNativePosition(m.parameters, *m.rotary, p);
                s.online = p.has_feedback;
                s.enabled = p.enabled;
                s.moving = p.moving;
                s.fresh = p.fresh;
                s.fault = p.fault || p.safety_latched;
                s.feedback_us = p.feedback_mono_us;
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
                auto& d = c.diagnostics;
                d.special_reply_policy =
                    static_cast<unsigned>(m.rotary->Configuration().special_reply_policy);
                d.phase = static_cast<unsigned>(p.phase);
                d.special_command = static_cast<unsigned>(p.special_command);
                d.special_phase = static_cast<unsigned>(p.special_phase);
                d.capture_disable_phase = static_cast<unsigned>(p.capture_disable_phase);
                d.observation_source = static_cast<unsigned>(p.observation_source);
                d.special_observation_source = static_cast<unsigned>(p.special_observation_source);
                d.pending_msgid = p.pending_msgid;
                d.special_observation_msgid = p.special_observation_msgid;
                d.disable_admitted = m.fd_admitted.load();
                d.sample_seq = p.sample_seq;
                d.feedback_mono_us = p.feedback_mono_us;
                d.tx_count = p.tx_count;
                d.unmatched_count = p.unmatched_count;
                d.matched_reply_count = p.matched_reply_count;
                d.matched_reply_mono_us = p.matched_reply_mono_us;
                d.special_observation_count = p.special_observation_count;
                d.special_observation_mono_us = p.special_observation_mono_us;
                auto& motion = c.motion;
                motion.trajectory_active = p.trajectory_active;
                motion.feedback_motion = p.feedback_motion;
                motion.stationary_observed = p.stationary_observed;
                motion.feedback_near_zero = p.feedback_near_zero;
                motion.stable_samples = p.stable_samples;
                motion.host_action_active = p.host_action_active;
                motion.disabled_exit_observed = p.disabled_exit_observed;
                motion.stable_since_us = p.stable_since_us;
                motion.stable_last_us = p.stable_last_us;
                motion.stable_window_us = p.stable_window_us;
                motion.disabled_exit_mono_us = p.disabled_exit_mono_us;
                motion.disabled_exit_expires_us = p.disabled_exit_expires_us;
                s.busy = p.enable_capture_active || p.zero_operation.active;
                const auto& z = p.zero_operation;
                if (z.active ||
                    (c.zero_operation.active &&
                     c.zero_operation.stage != static_cast<unsigned>(p65::ZeroStage::Requested))) {
                    auto& out = c.zero_operation;
                    out.active = z.active;
                    out.stage = static_cast<unsigned>(z.stage);
                    out.phase = static_cast<unsigned>(z.phase);
                    out.error = static_cast<int>(z.error);
                    // C ABI identity is allocated at queue admission. Native sequence
                    // only counts started operations; a queued cancellation must not roll it back.
                    out.started_us = z.started_us;
                    out.completed_us = z.completed_us;
                    out.used_capture = z.used_capture;
                    out.fd_admitted = z.fd_admitted;
                    out.fd_phase = static_cast<unsigned>(z.fd_phase);
                    out.fd_msgid = z.fd_msgid;
                    out.fd_mono_us = z.fd_mono_us;
                    out.ef_admitted = z.ef_admitted;
                    out.ef_phase = static_cast<unsigned>(z.ef_phase);
                    out.ef_msgid = z.ef_msgid;
                    out.ef_mono_us = z.ef_mono_us;
                    out.zero_readback_confirmed = z.zero_readback_confirmed;
                }
                const auto& cfg = m.rotary->Configuration();
                m.tuning.size = sizeof(m.tuning);
                m.tuning.abi_version = KM3_LIFT_P65_TUNING_ABI;
                m.tuning.kp = cfg.kp;
                m.tuning.kd = cfg.kd;
                m.tuning.torque_limit_nm = cfg.torque_limit_nm;
                const auto encoded = p65::Encode(m.id, 1, {0, 0, cfg.kp, cfg.kd, 0});
                if (encoded) {
                    const auto* slot = encoded.value().data.data() + 2 + 10 * (m.id - 1);
                    m.tuning.effective_kp =
                        (slot[4] | (unsigned(slot[5]) << 8)) / 65535.0 * p65::kKpMax;
                    m.tuning.effective_kd =
                        (slot[6] | (unsigned(slot[7]) << 8)) / 65535.0 * p65::kKdMax;
                }
                m.effective.scale = cfg.lift.reduction_ratio;
                m.effective.minimum = cfg.lift.deg.range_min;
                m.effective.maximum = cfg.lift.deg.range_max;
                if (p.error != ErrorCode::Ok && !p.zero_operation.active && !p.recovery_active)
                    status = Status(p.error);
            }
            fault.fresh = s.fresh;
            fault.feedback_us = s.feedback_us;
            if (SharedFailure()) {
                fault.fresh = 0;
                fault.transport_quarantined = fault.motion_blocked = 1;
            }
            if (!status) {
                s.error = Code(status);
                s.alarm = 1;
                s.review_ready = 0;
            } else
                s.error = 0;
            if ((s.fault || !s.fresh) && s.feedback_us) {
                s.alarm = 1;
                s.review_ready = 0;
            }
            if (command.action == 5 && status && fault.fresh && !fault.motion_blocked &&
                !fault.transport_quarantined)
                s.alarm = 0;
            if (command.action && command.action < 21) {
                CompleteActionLocked(m, command.action, Code(status));
                if (!m.rotary)
                    s.busy = 0;
            }
            if (m.pending)
                s.busy = 1;
            s.tx_count = g.wire->Stats().tx_frames;
            s.rx_count = g.wire->Stats().rx_frames;
            s.max_tx_gap_us = g.wire->MaxGap();
            if (g.pump_failure_handled) {
                // The owner is permanently fenced and will never Prepare/Tick
                // again. A retained wire reply ledger is Unknown, not a future
                // host producer; keep its MSGID and last physical state visible.
                c.motion.host_action_active = 0;
                s.busy = 0;
                c.diagnostics.phase = 4;
                if (c.diagnostics.special_phase == 1)
                    c.diagnostics.special_phase = 4;
                if (c.phase != 2)
                    c.phase = 4;
            }
            if (g.runtime_failure) {
                s.error = g.runtime_failure;
                s.alarm = 1;
                s.review_ready = 0;
            }
            if (SharedFailure()) {
                s.online = s.fresh = s.review_ready = 0;
                s.error = SharedFailure();
                s.alarm = 1;
            }
            if (m.linear)
                PublishLinearParameters(m.parameters, *m.linear, m.linear_review,
                                        s.review_ready != 0, command.action, Code(status));
            ObserveArrivalLocked(g, m);
            logged = c;
            effective = m.effective;
            parameters_logged = m.parameters;
            tuning_logged = m.tuning;
            fault_logged = m.faults;
            arrival_deadline = m.arrival_deadline_us;
        }
        // Both owners are SCHED_OTHER; no file IO occurs under admission/cache locks.
        if (command.action)
            LogOperation(g, m, command, Code(status), logged);
        if (command.action || now - m.last_data_us >= 20000) {
            m.last_data_us = now;
            if (hooks_ && hooks_->before_data_logging)
                hooks_->before_data_logging(g.model, m.id, now);
            const auto& s = logged.state;
            m.data << "{\"mono_us\":" << now << ",\"model\":" << g.model << ",\"id\":" << m.id
                   << ",\"arrival_deadline_us\":" << arrival_deadline
                   << ",\"review_target\":" << s.review_target
                   << ",\"target_error\":" << (s.position - s.review_target)
                   << ",\"position\":" << s.position << ",\"velocity\":" << s.velocity
                   << ",\"fresh\":" << s.fresh
                   << ",\"feedback_age_us\":" << (s.feedback_us ? now - s.feedback_us : now)
                   << ",\"enabled\":" << s.enabled << ",\"moving\":" << s.moving
                   << ",\"fault\":" << s.fault << ",\"alarm\":" << s.alarm
                   << ",\"error\":" << s.error << ",\"scale\":" << effective.scale
                   << ",\"minimum\":" << effective.minimum << ",\"maximum\":" << effective.maximum
                   << ",\"motion_timed_out\":" << effective.motion_timed_out
                   << ",\"phase\":" << logged.phase
                   << ",\"native_phase\":" << logged.diagnostics.phase
                   << ",\"special_phase\":" << logged.diagnostics.special_phase
                   << ",\"sample_seq\":" << logged.diagnostics.sample_seq
                   << ",\"zero_operation_seq\":" << logged.zero_operation.operation_seq
                   << ",\"zero_stage\":" << logged.zero_operation.stage
                   << ",\"zero_phase\":" << logged.zero_operation.phase
                   << ",\"zero_error\":" << logged.zero_operation.error
                   << ",\"zero_readback_confirmed\":"
                   << logged.zero_operation.zero_readback_confirmed;
            // Mutators may queue parameters after the cache lock is released.
            // Format only the captured PODs, without extending the IO lock scope.
            if (g.model)
                m.data << ",\"kp\":" << tuning_logged.kp << ",\"kd\":" << tuning_logged.kd
                       << ",\"torque_limit_nm\":" << tuning_logged.torque_limit_nm
                       << ",\"effective_kp\":" << tuning_logged.effective_kp
                       << ",\"effective_kd\":" << tuning_logged.effective_kd;
            LogParameterFields(m.data, parameters_logged);
            LogDiagnosticFields(m.data, logged, m.carry_authorized, m.carry_checked_us,
                                fault_logged);
            m.data << "}\n";
            m.data.flush();
        }
        if (!m.data || !m.operations)
            LogFailure(g, m, command);
    }
    void LogFailure(Group& g, Member& m, const Command& command) {
        g.runtime_failure = static_cast<int>(ErrorCode::EDeviceError);
        std::lock_guard<std::mutex> lock(g.mutex);
        m.cache.state.error = g.runtime_failure;
        m.cache.state.alarm = 1;
        m.cache.state.review_ready = 0;
        if (command.action && command.action < 21)
            m.results[command.action] = g.runtime_failure;
        if (g.cache.execute_active) {
            ++g.stop_sequence;
            g.stop = true;
            for (auto& member : g.members) member->stop = true;
            FinishGroupLocked(g, g.runtime_failure);
        } else {
            g.cache.error = g.runtime_failure;
            g.cache.review_ready = 0;
        }
    }
    void LogOperation(Group& g, Member& m, const Command& command, int result,
                      const Km3LiftMultiMemberSnapshot& s, bool paused_warning_blocked = false) {
        const auto now = MonotonicUs();
        ParameterCache parameters_logged;
        Km3LiftMultiGroupSnapshot group;
        Km3LiftMultiMemberExecution execution_logged;
        Km3LiftP65TuningState tuning_logged;
        std::uint64_t arrival_deadline = 0;
        const char* review_input_speed_unit = "unknown";
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            group = g.cache;
            execution_logged = m.execution;
            tuning_logged = m.tuning;
            parameters_logged = m.parameters;
            arrival_deadline = m.arrival_deadline_us;
            review_input_speed_unit = m.review_input_speed_unit;
        }
        m.operations
            << "{\"mono_us\":" << now << ",\"event\":\"操作完成或阶段观测\","
            << "\"model\":" << g.model << ",\"id\":" << m.id << ",\"action\":" << command.action
            << ",\"ticket\":" << command.ticket
            << ",\"start_send_skew_us\":" << group.start_send_skew_us
            << ",\"arrival_deadline_us\":" << arrival_deadline
            << ",\"actual_position\":" << s.state.position
            << ",\"target_error\":" << (s.state.position - s.state.review_target)
            << ",\"resolved_target\":" << s.state.review_target
            << ",\"review_motor_units\":" << s.state.review_motor_units
            << ",\"review_speed\":" << s.state.review_speed << ",\"review_speed_unit\":\""
            << (g.model ? (parameters_logged.motion_mode.mode ? "host_step_deg/s" :
                                 "not_applicable_native_position") : "mm/s")
            << "\",\"review_input_speed\":" << s.state.review_input_speed
            << ",\"review_input_speed_unit\":\"" << review_input_speed_unit
            << "\",\"request_speed_unit\":\""
            << (command.action == 100
                    ? (g.model ? "not_applicable_native_position"
                               : (command.linear_speed_unit == LinearSpeedUnit::MillimetersPerSecond
                                      ? "mm/s"
                                      : "rpm"))
                    : "not_applicable")
            << "\""
            << ",\"generation\":" << command.generation << ",\"value\":" << command.value
            << ",\"speed\":" << command.speed << ",\"result\":" << result
            << ",\"actual_enabled\":" << s.state.enabled << ",\"actual_moving\":" << s.state.moving
            << ",\"group_error\":" << group.error
            << ",\"paused_warning_blocked\":" << paused_warning_blocked
            << ",\"execution_cause\":" << execution_logged.cause
            << ",\"trigger_id\":" << execution_logged.trigger_id
            << ",\"stop_attempted\":" << execution_logged.stop_attempted
            << ",\"stop_result\":" << execution_logged.stop_result << ",\"admitted\":" << s.admitted
            << ",\"phase\":" << s.phase << ",\"first_start_tx_us\":" << s.first_start_tx_us
            << ",\"feedback_age_us\":" << (s.state.feedback_us ? now - s.state.feedback_us : now)
            << ",\"stop_requested_us\":" << g.stop_requested_us.load()
            << ",\"first_stop_tx_us\":" << (g.model ? 0 : g.wire->StopUs(m.id))
            << ",\"special_phase\":" << s.diagnostics.special_phase
            << ",\"special_command\":" << s.diagnostics.special_command
            << ",\"zero_operation_seq\":" << s.zero_operation.operation_seq
            << ",\"zero_stage\":" << s.zero_operation.stage
            << ",\"zero_phase\":" << s.zero_operation.phase
            << ",\"fd_admitted\":" << s.zero_operation.fd_admitted
            << ",\"fd_phase\":" << s.zero_operation.fd_phase
            << ",\"ef_admitted\":" << s.zero_operation.ef_admitted
            << ",\"ef_phase\":" << s.zero_operation.ef_phase;
        if (g.model)
            m.operations << ",\"kp\":" << tuning_logged.kp << ",\"kd\":" << tuning_logged.kd
                         << ",\"torque_limit_nm\":" << tuning_logged.torque_limit_nm
                         << ",\"effective_kp\":" << tuning_logged.effective_kp
                         << ",\"effective_kd\":" << tuning_logged.effective_kd;
        LogParameterFields(m.operations, parameters_logged);
        LogDiagnosticFields(m.operations, s, m.carry_authorized, m.carry_checked_us, m.faults);
        if (m.linear) {
            const auto& gate = m.linear->Snapshot();
            m.operations << ",\"stationary_samples\":" << gate.stationary_samples
                         << ",\"stationary_delta_counts\":" << gate.stationary_delta_counts
                         << ",\"stationary_deadband_mm\":" << gate.stationary_deadband_mm;
        }
        m.operations << "}\n";
        m.operations.flush();
        if (!m.operations)
            LogFailure(g, m, command);
    }
    bool Current(Group& g, const Command& c) {
        std::lock_guard<std::mutex> lock(g.mutex);
        return !g.stop && !g.runtime_failure && c.generation == g.generation && !SharedFailure() &&
               (!c.id || !Find(g.model, c.id)->stop.load());
    }
    void FinishGroupLocked(Group& g, int result) {
        for (auto& member : g.members) {
            auto& e = member->execution;
            if (!member->selected || !e.ticket || e.ticket != g.cache.review_ticket)
                continue;
            e.group_error = result;
            if (result && e.phase != 2) {
                if (member->cache.phase < 2)
                    member->cache.phase = member->cache.admitted ? 4 : 3;
                e.phase = member->cache.phase;
                e.result = result;
            }
            if (result && !e.cause)
                e.cause = g.stop                                   ? KM3_LIFT_EXEC_CANCELLED
                          : (SharedFailure() || g.runtime_failure) ? KM3_LIFT_EXEC_TRANSPORT
                                                                   : KM3_LIFT_EXEC_START_FAILED;
            if (!e.completed_us)
                e.completed_us = MonotonicUs();
        }
        g.cache.completed_ticket = g.cache.review_ticket;
        g.cache.error = result;
        g.cache.execute_active = 0;
        g.cache.review_ready = 0;
        g.execution_started = false;
    }
    void ReviewGroup(Group& g, const Command& c) {
        Status result = Status::Ok();
        for (unsigned i = 0; i < c.review.count; ++i) {
            if (!Current(g, c)) {
                result = Rejected();
                break;
            }
            const auto& t = c.review.targets[i];
            auto& m = *Find(g.model, t.id);
            bool paused_warning_blocked = false;
            if (m.linear) {
                // The additive mm/s entry bypasses only legacy rpm conversion; all live
                // calibration, profile bounds and execution validation remain native.
                const double speed = c.linear_speed_unit == LinearSpeedUnit::MillimetersPerSecond
                                         ? t.speed
                                         : t.speed * m.linear->Config().mm_per_motor_rev / 60.0;
                auto review = m.linear->Review(t.value, t.relative != 0, speed);
                if (review) {
                    const auto& observation = m.linear->Snapshot();
                    const auto now = MonotonicUs();
                    // Bench readiness policy, E06 9.1 table9-1 / 9.2:
                    // reaction3 can pause/lock without the CiA402 Fault bit.
                    // 603F alone is historical and never blocks readiness.
                    // A fresh current Warning together with LAST error2312
                    // is ambiguous about the exact active alarm, but cannot
                    // establish readiness after the observed paused cases.
                    // Reject this review only: no automatic stop/reset/retry.
                    paused_warning_blocked =
                        observation.online && observation.feedback_us &&
                        now >= observation.feedback_us && now - observation.feedback_us < 300000 &&
                        observation.warning && observation.fault_code == 0x2312;
                    if (paused_warning_blocked)
                        result = Rejected();
                    else
                        m.linear_review = review.value();
                } else
                    result = Status(review.code());
            } else {
                const auto now = MonotonicUs();
                auto review = m.rotary->ReviewTargetDeg(
                    t.value + (t.relative ? m.rotary->Snapshot(now).position_deg : 0), now);
                if (review) {
                    m.rotary_review = review.value();
                    m.arrival_budget_ms = static_cast<uint32_t>(
                        (m.rotary->ArrivalBudgetUs(review.value()) + 999) / 1000);
                } else
                    result = Status(review.code());
            }
            Publish(g, m, result);
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                m.input_speed = t.speed;
                m.review_anchor = m.cache.state.position;
                auto& s = m.cache.state;
                if (m.linear) {
                    const auto& r = m.linear_review;
                    s.review_target = r.target_mm;
                    s.review_motor_units = r.target_counts;
                    s.review_speed = r.speed_mm_s;
                    s.review_seconds = r.estimated_seconds;
                } else {
                    const auto& r = m.rotary_review;
                    s.review_target = r.target_deg;
                    s.review_motor_units = r.motor_rad;
                    s.review_speed = 0;
                    s.review_seconds = r.estimated_seconds;
                }
                s.review_input_speed = t.speed;
                m.review_input_speed_unit =
                    m.linear
                        ? (c.linear_speed_unit == LinearSpeedUnit::MillimetersPerSecond ? "mm/s"
                                                                                        : "rpm")
                        : "legacy_B_speed_ignored";
            }
            Command record = c;
            record.id = m.id;
            record.value = t.value;
            record.speed = t.speed;
            Km3LiftMultiMemberSnapshot snap;
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                snap = m.cache;
            }
            LogOperation(g, m, record, Code(result), snap, paused_warning_blocked);
            if (!result)
                break;
        }
        std::lock_guard<std::mutex> lock(g.mutex);
        if (c.generation != g.generation || g.stop)
            result = Rejected();
        g.processing = false;  // ready and executable become visible at the same cache boundary.
        if (result) {
            g.review_us = MonotonicUs();
            g.cache.review_ready = 1;
            if (!AdmissibleLocked(g))
                result = Rejected();
        }
        if (!result)
            FinishGroupLocked(g, Code(result));
        else {
            g.cache.review_ready = 1;
            g.cache.error = 0;
            g.cache.completed_ticket = c.ticket;
            for (auto& m : g.members)
                if (m->selected) {
                    m->cache.state.review_ready = 1;
                    m->parameters.review.ready = m->linear != nullptr;
                }
        }
    }
    void MarkStart(Group& g, Member& m, std::uint64_t at) {
        if (!at)
            return;
        std::lock_guard<std::mutex> lock(g.mutex);
        if (m.cache.first_start_tx_us)
            return;
        m.cache.admitted = m.cache.start_observed = 1;
        m.cache.first_start_tx_us = at;
        if (g.model)
            m.arrival_deadline_us = at + std::uint64_t(m.arrival_budget_ms) * 1000;
        m.cache.phase = m.execution.phase = 1;
        auto& c = g.cache;
        if (!c.first_start_tx_us || at < c.first_start_tx_us)
            c.first_start_tx_us = at;
        c.last_start_tx_us = std::max(c.last_start_tx_us, at);
        c.start_send_skew_us = c.last_start_tx_us - c.first_start_tx_us;
    }
    void ObserveArrivalLocked(Group& /*g*/, Member& m) {
        auto c = m.cache;
        AgeSnapshot(c);
        if (!m.selected || !c.admitted || !m.execution.ticket || m.execution.phase != 1 ||
            m.cache.phase != 1 || c.state.error || c.state.fault || !c.state.fresh ||
            c.state.moving)
            return;
        bool arrived = false;
        if (m.linear) {
            // LinearSession alone clears moving after the PP target-reached,
            // exact-zero velocity and target-tolerance checks. Require a sample
            // taken after this execute's start, never the preflight stationary read.
            const auto& p = m.linear->Snapshot();
            arrived = c.state.feedback_us >= c.first_start_tx_us && c.state.enabled &&
                      !p.motion_timed_out && !p.active_alarm &&
                      std::abs(c.state.position - m.linear_review.target_mm) <=
                          m.linear->Config().position_tolerance_mm;
        } else {
            arrived = c.diagnostics.matched_reply_count > m.review_matched_count &&
                      c.diagnostics.matched_reply_mono_us >= c.first_start_tx_us &&
                      std::abs(c.state.position - m.parameters.native.quantized_final_deg) <=
                          m.rotary->Configuration().lift.deg.tolerance &&
                      !c.motion.trajectory_active && c.motion.stationary_observed;
        }
        if (arrived) {
            m.cache.phase = m.execution.phase = 2;
            m.execution.result = 0;
            m.execution.completed_us = MonotonicUs();
        }
    }
    void CompleteExecution(Group& g, int result, bool /*confirmed*/) {
        std::array<Member*, 8> members{};
        std::array<Km3LiftMultiMemberSnapshot, 8> snapshots{};
        std::size_t count = 0;
        Command completion;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            FinishGroupLocked(g, result);
            completion.action = 101;
            completion.ticket = g.cache.completed_ticket;
            completion.generation = g.active_generation;
            for (auto& member : g.members)
                if (member->selected) {
                    ObserveArrivalLocked(g, *member);
                    auto& e = member->execution;
                    e.phase = member->cache.phase;
                    e.group_error = result;
                    if (e.phase != 2)
                        e.result = result;
                    if (!e.completed_us)
                        e.completed_us = MonotonicUs();
                    members[count] = member.get();
                    snapshots[count++] = member->cache;
                }
        }
        for (std::size_t i = 0; i < count; ++i)
            LogOperation(g, *members[i], completion, snapshots[i].phase == 2 ? 0 : result,
                         snapshots[i]);
    }
    void FailStop(Group& g, int result, unsigned cause = KM3_LIFT_EXEC_START_FAILED,
                  unsigned trigger_id = 0) {
        for (auto& member : g.members) {
            auto& m = *member;
            bool admitted;
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                admitted = m.selected && m.cache.admitted;
                if (m.selected) {
                    ObserveArrivalLocked(g, m);
                    if (m.cache.phase != 2)
                        m.cache.phase = admitted ? 4 : 3;
                    m.execution.phase = m.cache.phase;
                    m.execution.cause = cause;
                    m.execution.trigger_id = trigger_id;
                }
            }
            if (!admitted || m.fail_stopped || g.stop.load())
                continue;
            m.fail_stopped = true;
            if (m.linear) {
                const auto p = m.linear->Snapshot();
                if (p.motion_timed_out || p.active_alarm || p.fault) {
                    std::lock_guard<std::mutex> lock(g.mutex);
                    m.execution.stop_attempted = 1;
                    m.execution.stop_result =
                        p.motion_timed_out ? Code(Status(p.motion_stop_error)) : kUnknown;
                }
                // Linear's live alarm/fault guard already attempted this axis's
                // stop. Do not retry it; stop each other started healthy member.
                if (p.online && !p.quarantined && !p.motion_timed_out && !p.active_alarm &&
                    !p.fault) {
                    const auto stop = m.linear->Stop();
                    {
                        std::lock_guard<std::mutex> lock(g.mutex);
                        m.execution.stop_attempted = 1;
                        m.execution.stop_result = Code(stop);
                    }
                    Publish(g, m, stop, Command{2, m.id});
                }
            } else {
                const auto p = m.rotary->Snapshot(MonotonicUs());
                if (p.fresh && p.enabled && !p.safety_latched) {
                    const auto stop = m.rotary->Stop(MonotonicUs());
                    {
                        std::lock_guard<std::mutex> lock(g.mutex);
                        m.execution.stop_attempted = 1;
                        m.execution.stop_result = Code(stop);
                    }
                    Publish(g, m, stop, Command{2, m.id});
                }
            }
        }
        CompleteExecution(g, result, false);
    }
    Status StartedAHealth(Group& g) {
        std::lock_guard<std::mutex> lock(g.mutex);
        for (const auto& m : g.members)
            if (m->selected && m->cache.admitted) {
                auto snapshot = m->cache;
                AgeSnapshot(snapshot);
                if (snapshot.state.error || snapshot.state.fault || !snapshot.state.fresh)
                    return Status(static_cast<ErrorCode>(snapshot.state.error ? snapshot.state.error
                                                                              : kUnknown));
            }
        return Status::Ok();
    }
    Status MaintainStartedA(Group& g, const Command& c) {
        // A complete native Execute cannot be preempted. At each transaction
        // boundary, check actual ages BEFORE refreshing anything: a genuinely
        // overlong transaction must still fail the fixed 300ms freshness gate.
        // Poll every started peer here so a later member's preflight/SDOs do not
        // starve earlier members until the whole group has started. SDO access
        // remains on this one owner, and pending unstarted reviews are untouched.
        std::array<Member*, 8> started{};
        std::size_t count = 0;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            for (auto& m : g.members)
                if (m->selected && m->cache.admitted)
                    started[count++] = m.get();
            std::sort(started.begin(), started.begin() + count, [](const auto* a, const auto* b) {
                return a->cache.state.feedback_us < b->cache.state.feedback_us;
            });
        }
        for (std::size_t i = 0; i < count; ++i) {
            if (!Current(g, c))
                return Rejected();
            auto healthy = StartedAHealth(g);
            if (!healthy)
                return healthy;
            auto& m = *started[i];
            const auto result = m.linear->Poll();
            Publish(g, m, result);
            if (!result)
                return result;
        }
        return StartedAHealth(g);
    }
    void ExecuteGroup(Group& g, const Command& c) {
        Status result = Status::Ok();
        unsigned trigger_id = 0;
        for (auto& member : g.members) {
            auto& m = *member;
            if (!m.selected)
                continue;
            if (!Current(g, c)) {
                result = Rejected();
                break;
            }
            trigger_id = m.id;
            if (m.linear) {
                m.prior_start_us = g.wire->StartUs(m.id);
                // Execute is one bounded, non-preemptible native transaction.
                // Stop is sampled again before the following member is allowed.
                result = m.linear->Execute(m.linear_review);
                const auto at = g.wire->StartUs(m.id);
                if (at != m.prior_start_us)
                    MarkStart(g, m, at);
            } else
                result = m.rotary->SetTargetDeg(m.rotary_review.target_deg, MonotonicUs());
            Publish(g, m, result, c);
            if (result && m.linear)
                result = MaintainStartedA(g, c);
            if (!result)
                break;
        }
        if (!result || !Current(g, c)) {
            unsigned cause = g.stop ? KM3_LIFT_EXEC_CANCELLED : KM3_LIFT_EXEC_START_FAILED;
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                for (const auto& member : g.members) {
                    auto state = member->cache;
                    AgeSnapshot(state);
                    if (!member->selected || (!state.admitted && member->id != trigger_id))
                        continue;
                    if (state.transport_uncertain || state.state.fault || state.state.error ||
                        !state.state.fresh) {
                        trigger_id = member->id;
                        cause = state.transport_uncertain            ? KM3_LIFT_EXEC_TRANSPORT
                                : member->effective.motion_timed_out ? KM3_LIFT_EXEC_ARRIVAL_TIMEOUT
                                : member->faults.device_fault        ? KM3_LIFT_EXEC_DEVICE_FAULT
                                : member->faults.active_alarm        ? KM3_LIFT_EXEC_ACTIVE_ALARM
                                : !state.state.fresh                 ? KM3_LIFT_EXEC_STALE
                                                                     : KM3_LIFT_EXEC_START_FAILED;
                        break;
                    }
                }
            }
            FailStop(g, result ? kRejected : Code(result), cause, trigger_id);
            return;
        }
        std::lock_guard<std::mutex> lock(g.mutex);
        g.execution_started = true;
    }
    void AcquireGroup(Group& g, const Command& c) {
        Status result = Status::Ok();
        for (auto& m : g.members) {
            if (!Current(g, c)) {
                result = Rejected();
                break;
            }
            m->acquire_seq = m->rotary->Snapshot(MonotonicUs()).sample_seq;
            result = m->rotary->Disable(MonotonicUs(), true, true);
            if (!result)
                break;
        }
        if (!result) {
            // Cancel every unadmitted FD; none may leak out as a partial group.
            for (auto& m : g.members) {
                m->rotary->CancelEnableCapture();
                m->rotary->Stop(MonotonicUs());
                Publish(g, *m, result, Command{17, m->id});
            }
            std::lock_guard<std::mutex> lock(g.mutex);
            FinishGroupLocked(g, Code(result));
            return;
        }
        std::lock_guard<std::mutex> lock(g.mutex);
        g.acquisition = true;
        g.acquire_started_us = MonotonicUs();
    }
    void CompleteMotionModeLocked(Group& g, const Command& command, int result) {
        for (unsigned i = 0; i < command.motion_mode.count; ++i) {
            auto& m = *Find(1, command.motion_mode.members[i].id);
            auto& out = m.parameters.motion_mode;
            out.pending = 0;
            out.result = result;
            out.generation = g.generation;
            ++out.completion;
            m.pending = false;
            m.cache.state.busy = 0;
        }
    }
    // Called after ALL Prepare and before ANY admission. While a configuration
    // waits, no fresh normal HOLD is sent: outstanding replies can drain. The
    // bound is 150ms; Stop/quit still run on every owner iteration. A proposal is
    // cancelled before changing modes, preserving setpoint and fractional credit.
    bool ApplyMotionModeBoundary(Group& g,
                                 std::array<p65::PreparedTransmission, 6>& prepared,
                                 const std::array<Status, 6>& statuses) {
        Command command;
        Status status = Status::Ok();
        bool waiting = false;
        if (hooks_ && hooks_->before_b_motion_mode)
            hooks_->before_b_motion_mode();
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            if (!g.next || g.next->action != 103)
                return false;
            command = *g.next;
            for (std::size_t i = 0; i < g.members.size(); ++i) {
                if (prepared[i].token)
                    (void)g.members[i]->rotary->CancelPrepared(prepared[i].token);
                if (!statuses[i] && statuses[i].code() != ErrorCode::EDeviceBusy)
                    status = statuses[i];
            }
            const auto now = MonotonicUs();
            if (g.stop || command.generation != g.generation || SharedFailure())
                status = Rejected();
            for (const auto& member : g.members) {
                waiting |= member->rotary->Snapshot(now).pending_msgid != 0;
                if (member->stop || !member->rotary->MotionModeHoldOnly())
                    status = Rejected();
            }
            // Absolute queue deadline, including time without usable Pump RX.
            if (now - command.mode_queued_us >= 150000)
                status = Status(ErrorCode::ECommandTimeout);
            if (waiting && status)
                return true;
            // Validate the complete frozen set before mutation, under the same
            // admission lock that fences Stop/generation. SetMotionMode repeats
            // those pure checks with the identical timestamp, so cannot partly
            // fail after preflight. Neither function touches HAL or HOLD target.
            if (status)
                for (unsigned i = 0; i < command.motion_mode.count; ++i) {
                    const auto& r = command.motion_mode.members[i];
                    status = Find(1, r.id)->rotary->ValidateMotionMode(
                        static_cast<p65::MotionMode>(r.mode), r.speed_deg_s, r.max_step_deg, now);
                    if (!status)
                        break;
                }
            if (status)
                for (unsigned i = 0; i < command.motion_mode.count; ++i) {
                    const auto& r = command.motion_mode.members[i];
                    auto& m = *Find(1, r.id);
                    (void)m.rotary->SetMotionMode(static_cast<p65::MotionMode>(r.mode),
                                                 r.speed_deg_s, r.max_step_deg, now);
                    PublishNativePosition(m.parameters, *m.rotary, m.rotary->Snapshot(now));
                }
            CompleteMotionModeLocked(g, command, Code(status));
            g.next.reset();
        }
        // Existing per-member logs carry mode/reference/goal fields. No new
        // sampling or precision report, and no file IO inside the cache lock.
        for (unsigned i = 0; i < command.motion_mode.count; ++i) {
            auto record = command;
            record.id = command.motion_mode.members[i].id;
            auto& m = *Find(1, record.id);
            // A failed HOST edit is not a new motor alarm. Log its actual result
            // separately from publishing the unchanged controller observation.
            Publish(g, m, Status::Ok());
            Km3LiftMultiMemberSnapshot snapshot;
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                snapshot = m.cache;
            }
            LogOperation(g, m, record, Code(status), snapshot);
        }
        return true;
    }
    void TickB(Group& g) {
        auto pumped = g.joint_bus->Pump();
        std::optional<Command> rejected_mode;
        int mode_result = 0;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            if (g.next && g.next->action == 103) {
                const bool expired = MonotonicUs() - g.next->mode_queued_us >= 150000;
                bool ordinary_hold_only = true;
                for (const auto& m : g.members)
                    ordinary_hold_only &= m->rotary->MotionModeHoldOnly() && !m->stop;
                if (g.joint_bus->Failure() != ErrorCode::Ok)
                    mode_result = kUnknown;
                else if (expired)
                    mode_result = static_cast<int>(ErrorCode::ECommandTimeout);
                else if (!ordinary_hold_only || g.stop)
                    mode_result = kRejected;
                if (mode_result) {
                    rejected_mode = *g.next;
                    CompleteMotionModeLocked(g, *g.next, mode_result);
                    g.next.reset();
                }
            }
        }
        if (rejected_mode)
            for (unsigned i = 0; i < rejected_mode->motion_mode.count; ++i) {
                auto record = *rejected_mode;
                record.id = record.motion_mode.members[i].id;
                auto& m = *Find(1, record.id);
                Km3LiftMultiMemberSnapshot snapshot;
                {
                    std::lock_guard<std::mutex> lock(g.mutex);
                    snapshot = m.cache;
                }
                LogOperation(g, m, record, mode_result, snapshot);
            }
        if (!pumped) {
            if (g.joint_bus->Failure() != ErrorCode::Ok && !g.pump_failure_handled) {
                // A permanent demux failure cannot make further protocol progress.
                // Cancel locally once: no Tick, FD, Send, retry or implicit recovery.
                g.pump_failure_handled = true;
                g.runtime_failure = kUnknown;
                {
                    std::lock_guard<std::mutex> lock(g.mutex);
                    if (g.next && g.next->action < 21) {
                        auto* member = Find(g.model, g.next->id);
                        if (member)
                            CompleteActionLocked(*member, g.next->action, kUnknown);
                    }
                    if (g.next && g.next->action == 103)
                        CompleteMotionModeLocked(g, *g.next, kUnknown);
                    g.next.reset();
                    g.cache.working_set_invalid = g.slots->WorkingSetInvalid();
                    g.cache.error = kUnknown;
                }
                for (auto& m : g.members) {
                    const auto before = m->rotary->Snapshot(MonotonicUs());
                    m->rotary->CancelEnableCapture();
                    m->rotary->CancelMechanicalZeroCapture();
                    (void)m->rotary->Stop(MonotonicUs());
                    Command terminal;
                    if (before.zero_operation.active)
                        terminal = Command{15, m->id};
                    else if (before.enable_capture_active)
                        terminal = Command{14, m->id};
                    Publish(g, *m, Status(ErrorCode::ECommandTimeout), terminal);
                    std::lock_guard<std::mutex> lock(g.mutex);
                    if (m->cache.phase != 2)
                        m->cache.phase = 4;
                    if (terminal.action)
                        m->results[terminal.action] = kUnknown;
                }
                std::lock_guard<std::mutex> lock(g.mutex);
                g.cache.working_set_invalid = g.slots->WorkingSetInvalid();
                if (g.cache.execute_active || g.cache.review_ready)
                    FinishGroupLocked(g, kUnknown);
                else
                    g.cache.error = kUnknown;
            } else if (g.joint_bus->Failure() == ErrorCode::Ok) {
                // The bounded flood budget is temporary backpressure; it does
                // not erase host actions or turn a future batch into a send.
                for (auto& m : g.members) Publish(g, *m, pumped);
            }
            return;
        }
        std::array<p65::PreparedTransmission, 6> prepared{};
        std::array<MultiP65Candidate, 6> candidates{};
        std::array<Member*, 6> senders{};
        std::array<Status, 6> statuses{};
        std::size_t count = 0;
        const auto now = MonotonicUs();
        for (std::size_t i = 0; i < g.members.size(); ++i) {
            auto& m = *g.members[i];
            statuses[i] = m.rotary->PrepareTick(now, g.slots->NextMsgid(), &prepared[i]);
            if (prepared[i].token) {
                candidates[count] = {static_cast<std::uint8_t>(m.id), prepared[i].token,
                                     prepared[i].frame};
                senders[count++] = &m;
            }
        }
        if (ApplyMotionModeBoundary(g, prepared, statuses)) {
            for (auto& m : g.members)
                Publish(g, *m, Status::Ok());
            return;
        }
        if (count) {
            std::array<p65::CarryPermit, 6> carry{};
            for (const auto& m : g.members) {
                carry[m->id - 1] = m->rotary->CarryAuthorization(now);
                m->carry_authorized = carry[m->id - 1].allowed;
                m->carry_checked_us = now;
            }
            auto batch = g.slots->Build(candidates.data(), count, carry);
            bool admit = bool(batch);
            if (batch && hooks_ && hooks_->before_b_admission)
                hooks_->before_b_admission(batch.value().frame);
            const auto admission_us = MonotonicUs();
            bool prepare_failed = false;
            for (std::size_t i = 0; i < g.members.size(); ++i)
                if (!statuses[i])
                    prepare_failed = true;
            {
                // ONE final whole-frame admission gate. No IO/logging under this
                // mutex. After this point Stop cannot retract a physical batch.
                std::lock_guard<std::mutex> lock(g.mutex);
                if (g.stop || SharedFailure() || g.cache.working_set_invalid ||
                    (g.cache.execute_active && prepare_failed))
                    admit = false;
                for (const auto& p : prepared)
                    if (p.token && admission_us > p.valid_until_us)
                        admit = false;
                for (const auto& m : g.members)
                    if (m->stop)
                        admit = false;
                if (g.acquisition && count != g.members.size())
                    admit = false;
                // A carried slot is a physical command too. Recheck every
                // noncandidate powered joint at the final batch timestamp;
                // old ramp/unknown/stale slots never borrow another joint's TX.
                if (batch) {
                    for (const auto& m : g.members) {
                        carry[m->id - 1] = m->rotary->CarryAuthorization(admission_us);
                        m->carry_authorized = carry[m->id - 1].allowed;
                        m->carry_checked_us = admission_us;
                    }
                    if (!g.slots->ValidateCarry(batch.value(), carry))
                        admit = false;
                }
                // Validate every controller before admitting the first token. The
                // owner cannot receive/mutate any axis between this preflight and
                // the immediately following commit at the same timestamp.
                if (admit) {
                    for (std::size_t i = 0; i < count; ++i)
                        if (!senders[i]->rotary->ValidatePrepared(candidates[i].token,
                                                                  admission_us))
                            admit = false;
                }
                if (admit) {
                    for (std::size_t i = 0; i < count; ++i) {
                        const auto status =
                            senders[i]->rotary->AdmitPrepared(candidates[i].token, admission_us);
                        if (!status) {
                            admit = false;
                            break;
                        }
                        const auto* slot =
                            candidates[i].frame.data.data() + 2 + 10 * (senders[i]->id - 1);
                        const bool special = slot[0] == 0xff && slot[1] == 0xff && slot[8] == 0xff;
                        if (special && slot[9] == 0xfd)
                            senders[i]->fd_admitted = true;
                        if (special && slot[9] == 0xfc)
                            senders[i]->fd_admitted = false;
                    }
                }
            }
            if (admit) {
                const auto sent = g.wire->Send(batch.value().frame);
                (void)g.slots->Complete(batch.value(), sent);
                for (std::size_t i = 0; i < count; ++i) {
                    const auto status =
                        senders[i]->rotary->CompletePrepared(candidates[i].token, sent);
                    bool records_start;
                    {
                        std::lock_guard<std::mutex> lock(g.mutex);
                        records_start =
                            g.cache.execute_active && g.execution_started && senders[i]->selected;
                    }
                    if (records_start)
                        MarkStart(g, *senders[i], admission_us);
                    if (!status) {
                        std::lock_guard<std::mutex> lock(g.mutex);
                        senders[i]->cache.phase = 4;
                    }
                }
                if (!sent) {
                    g.runtime_failure = Code(sent);
                    std::lock_guard<std::mutex> lock(g.mutex);
                    if (g.cache.execute_active)
                        FinishGroupLocked(g, Code(sent));
                }
            } else {
                if (batch)
                    (void)g.slots->Cancel(batch.value());
                for (std::size_t i = 0; i < count; ++i)
                    (void)senders[i]->rotary->CancelPrepared(candidates[i].token);
                // A preparation rejected by a closed gate never becomes Sent.
                if (!g.stop && !batch && batch.code() != ErrorCode::EDeviceBusy) {
                    const auto failure = Status(batch.code());
                    for (auto& m : g.members) Publish(g, *m, failure);
                }
            }
        }
        for (std::size_t i = 0; i < g.members.size(); ++i) Publish(g, *g.members[i], statuses[i]);
        std::lock_guard<std::mutex> lock(g.mutex);
        g.cache.working_set_invalid = g.slots->WorkingSetInvalid();
    }
    void Monitor(Group& g) {
        bool active, acquisition;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            active = g.cache.execute_active;
            acquisition = g.acquisition;
        }
        if (!active) {
            g.acquisition = false;
            return;
        }
        if (acquisition) {
            bool complete = true;
            for (const auto& m : g.members) {
                const auto p = m->rotary->Snapshot(MonotonicUs());
                if (p.sample_seq <= m->acquire_seq || !p.fresh || p.enabled || p.fault ||
                    p.feedback_mono_us < g.acquire_started_us || p.host_action_active)
                    complete = false;
            }
            if (complete || MonotonicUs() - g.acquire_started_us > 150000) {
                const auto result = complete ? 0 : kUnknown;
                for (auto& m : g.members)
                    Publish(g, *m, Status(static_cast<ErrorCode>(result)), Command{17, m->id});
                std::lock_guard<std::mutex> lock(g.mutex);
                FinishGroupLocked(g, result);
                g.acquisition = false;
            }
            return;
        }
        if (!g.execution_started)
            return;
        bool finished = true;
        int failure = 0;
        unsigned cause = KM3_LIFT_EXEC_NONE, trigger_id = 0;
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            for (auto& m : g.members)
                if (m->selected) {
                    ObserveArrivalLocked(g, *m);
                    auto c = m->cache;
                    AgeSnapshot(c);
                    if (!failure && (c.state.error || c.state.fault || !c.state.fresh)) {
                        failure = c.state.error ? c.state.error : kUnknown;
                        trigger_id = m->id;
                        cause = c.transport_uncertain           ? KM3_LIFT_EXEC_TRANSPORT
                                : m->effective.motion_timed_out ? KM3_LIFT_EXEC_ARRIVAL_TIMEOUT
                                : m->faults.device_fault        ? KM3_LIFT_EXEC_DEVICE_FAULT
                                : m->faults.active_alarm        ? KM3_LIFT_EXEC_ACTIVE_ALARM
                                : !c.state.fresh                ? KM3_LIFT_EXEC_STALE
                                                                : KM3_LIFT_EXEC_START_FAILED;
                    }
                    if (m->execution.phase != 2)
                        finished = false;
                    if (g.model) {
                        const auto now = MonotonicUs();
                        const bool strict_new_reply =
                            c.diagnostics.matched_reply_count > m->review_matched_count &&
                            c.diagnostics.matched_reply_mono_us >= c.first_start_tx_us;
                        const double tolerance = m->rotary->Configuration().lift.deg.tolerance;
                        const bool arrived =
                            strict_new_reply && c.state.fresh &&
                            std::abs(c.state.position - m->parameters.native.quantized_final_deg) <=
                                tolerance &&
                            !c.motion.trajectory_active && c.motion.stationary_observed;
                        if (!arrived) {
                            finished = false;
                            if (!failure && m->arrival_deadline_us &&
                                now >= m->arrival_deadline_us) {
                                failure = kUnknown;
                                cause = KM3_LIFT_EXEC_ARRIVAL_TIMEOUT;
                                trigger_id = m->id;
                            }
                        }
                    }
                }
        }
        if (failure) {
            FailStop(g, failure, cause, trigger_id);
            return;
        }
        if (finished)
            CompleteExecution(g, 0, true);
    }
    void StopGroup(Group& g) {
        const auto requested = g.stop_sequence.load();
        // Keep the flag set while cancelling native future actions; capture
        // callbacks also see it until every member has crossed the owner boundary.
        for (auto& m : g.members) {
            const auto member_stop_sequence = m->stop_sequence.load();
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                if (m->selected && m->cache.phase < 2)
                    m->cache.phase = m->cache.admitted ? 4 : 3;
            }
            const auto status = Perform(g, *m, Command{2, m->id});
            Publish(g, *m, status, Command{2, m->id});
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                if (m->selected && m->execution.ticket &&
                    m->execution.ticket == g.cancelled_execution_ticket) {
                    auto& e = m->execution;
                    e.phase = m->cache.phase;
                    e.result = e.phase == 2 ? 0 : kRejected;
                    e.group_error = kRejected;
                    e.cause = KM3_LIFT_EXEC_CANCELLED;
                    e.trigger_id = 0;
                    e.stop_attempted = 1;
                    e.stop_result = Code(status);
                    if (!e.completed_us)
                        e.completed_us = MonotonicUs();
                }
            }
            m->stop = false;
            if (member_stop_sequence != m->stop_sequence.load())
                m->stop = true;
            std::lock_guard<std::mutex> lock(g.mutex);
            if (m->selected && m->cache.phase < 2)
                m->cache.phase = m->cache.admitted ? 4 : 3;
        }
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            g.cancelled_execution_ticket = 0;
        }
        g.acquisition = false;
        g.execution_started = false;
        if (hooks_ && hooks_->before_stop_clear)
            hooks_->before_stop_clear(g.model);
        // Clear first, then recheck the sequence. A concurrent new request
        // either changes the sequence before this check or sets stop after it.
        g.stop = false;
        if (requested != g.stop_sequence.load())
            g.stop = true;
    }
    void Run(Group& g) noexcept {
        Command in_flight;
        try {
            if (hooks_ && hooks_->before_owner_open)
                hooks_->before_owner_open(g.model);
            auto opened = g.wire->IsOpen() ? Status::Ok() : g.wire->Open();
            g.opened = bool(opened);
            for (auto& m : g.members) {
                auto status = opened;
                if (status && m->linear)
                    status = m->linear->Open();
                Publish(g, *m, status);
            }
            std::size_t poll_index = 0;
            auto next_poll = MonotonicUs();
            while (!g.quit) {
                if (g.stop)
                    StopGroup(g);
                for (auto& m : g.members) {
                    std::uint64_t sequence = 0;
                    {
                        std::lock_guard<std::mutex> lock(g.mutex);
                        if (!m->stop)
                            continue;
                        sequence = m->stop_sequence;
                        g.processing = true;
                        if (g.next && g.next->id == m->id) {
                            CompleteActionLocked(*m, g.next->action, kRejected);
                            g.next.reset();
                        }
                        InvalidateLocked(g);
                    }
                    if (hooks_ && hooks_->before_member_stop)
                        hooks_->before_member_stop(g.model, m->id);
                    Publish(g, *m, Perform(g, *m, Command{2, m->id}), Command{2, m->id});
                    std::lock_guard<std::mutex> lock(g.mutex);
                    m->stop = sequence != m->stop_sequence.load();
                    g.processing = false;
                }
                std::optional<Command> audit;
                Km3LiftMultiMemberSnapshot audit_snapshot{};
                {
                    std::lock_guard<std::mutex> lock(g.mutex);
                    if (!g.audits.empty()) {
                        audit = g.audits.front();
                        g.audits.pop_front();
                        audit_snapshot = Find(g.model, audit->id)->cache;
                    }
                }
                if (audit) {
                    in_flight = *audit;
                    LogOperation(g, *Find(g.model, audit->id), *audit, 0, audit_snapshot);
                    in_flight = {};
                }
                Command c;
                {
                    std::lock_guard<std::mutex> lock(g.mutex);
                    if (g.next && !g.stop && g.next->action != 103) {
                        // Specials cannot overwrite a native pending transaction.
                        auto* m = Find(g.model, g.next->id);
                        bool pending =
                            m && m->rotary && m->rotary->Snapshot(MonotonicUs()).pending_msgid;
                        if (g.next->action == 102)
                            for (const auto& member : g.members)
                                pending |=
                                    member->rotary->Snapshot(MonotonicUs()).pending_msgid != 0;
                        if (!pending) {
                            c = *g.next;
                            g.next.reset();
                            g.processing = true;
                        }
                    }
                }
                if (c.action) {
                    in_flight = c;
                    if (c.action == 100)
                        ReviewGroup(g, c);
                    else if (c.action == 101)
                        ExecuteGroup(g, c);
                    else if (c.action == 102)
                        AcquireGroup(g, c);
                    else {
                        auto& m = *Find(g.model, c.id);
                        if (hooks_ && hooks_->before_member_action)
                            hooks_->before_member_action(g.model, m.id, c.action);
                        const auto result = Current(g, c) ? Perform(g, m, c) : Rejected();
                        Publish(g, m, result, c);
                        if (hooks_ && hooks_->after_action_publication)
                            hooks_->after_action_publication(g.model, m.id, c.action);
                    }
                    std::lock_guard<std::mutex> lock(g.mutex);
                    g.processing = false;
                    in_flight = {};
                }
                if (g.stop)
                    continue;
                if (g.model)
                    TickB(g);
                else if (MonotonicUs() >= next_poll) {
                    auto& m = *g.members[poll_index++ % g.members.size()];
                    const auto result = m.linear->Poll();
                    Publish(g, m, result);
                    // A single physical owner interleaves one node per turn;
                    // 300ms freshness remains fixed regardless of node count.
                    next_poll = MonotonicUs() + 1000;
                }
                Monitor(g);
                SleepUntilMonotonic(MonotonicUs() + 1000);
            }
        } catch (...) {
            // No IO here: even a logging exception must reach common HAL cleanup.
            // Controller cancellation is local; no Tick/FD/retry is permitted.
            {
                std::lock_guard<std::mutex> lock(g.mutex);
                g.owner_exiting = g.owner_faulted = true;
                g.runtime_failure = kUnknown;
                if (g.next && g.next->action == 103) {
                    CompleteMotionModeLocked(g, *g.next, kUnknown);
                    g.next.reset();
                }
            }
            for (auto& m : g.members)
                if (m->rotary) {
                    try {
                        m->rotary->CancelEnableCapture();
                        m->rotary->CancelMechanicalZeroCapture();
                        (void)m->rotary->Stop(MonotonicUs());
                    } catch (...) {
                        // The owner is fenced; cache termination below remains
                        // authoritative even if local cancellation itself fails.
                    }
                }
            std::lock_guard<std::mutex> lock(g.mutex);
            FinishGroupLocked(g, kUnknown);
            for (const auto& audit : g.audits)
                if (auto* m = Find(g.model, audit.id))
                    m->results[audit.action] = kUnknown;  // Retain admission sequence.
            g.audits.clear();
            for (auto& m : g.members) {
                auto& c = m->cache;
                c.state.online = c.state.fresh = c.state.busy = 0;
                c.state.alarm = 1;
                c.state.error = kUnknown;
                if (c.phase != 2)
                    c.phase = 4;
                if (m->reset_pending) {
                    m->reset_pending = false;
                    CompleteActionLocked(*m, 5, kUnknown);
                }
                if (m->pending) {
                    if (in_flight.action && in_flight.id == m->id)
                        CompleteActionLocked(*m, in_flight.action, kUnknown);
                    else if (g.next && g.next->id == m->id)
                        CompleteActionLocked(*m, g.next->action, kUnknown);
                    m->pending = false;
                }
                // A dead owner has no future host producer. Retain admitted FD,
                // MSGID, physical enabled/moving and C ABI operation identity.
                c.motion.host_action_active = c.motion.trajectory_active = 0;
                c.diagnostics.phase = 4;
                if (c.diagnostics.special_phase == 1)
                    c.diagnostics.special_phase = 4;
                if (c.zero_operation.active) {
                    c.zero_operation.active = 0;
                    c.zero_operation.stage = static_cast<unsigned>(p65::ZeroStage::Finished);
                    c.zero_operation.phase = 4;
                    c.zero_operation.error = kUnknown;
                    c.zero_operation.completed_us = MonotonicUs();
                }
                if (m->stop)
                    CompleteActionLocked(*m, KM3_LIFT_STOP, kUnknown);
                if (in_flight.action == KM3_LIFT_ACK_ALARM && in_flight.id == m->id)
                    m->results[KM3_LIFT_ACK_ALARM] = kUnknown;
                m->stop = false;
            }
            g.processing = g.acquisition = false;
            g.execution_started = false;
            if (g.next && g.next->action == 103)
                CompleteMotionModeLocked(g, *g.next, kUnknown);
            g.next.reset();
            g.stop = false;
        }
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            g.owner_exiting = true;
        }
        // Exactly one owner-side HAL Close on every exit, including Open/log/RX
        // exceptions. No API caller or destructor performs a second Close.
        const auto closed = g.wire->Close();
        {
            std::lock_guard<std::mutex> lock(g.mutex);
            if (!closed) {
                g.cleanup_error = Code(closed);
                g.runtime_failure = kUnknown;
                g.cache.error = kUnknown;
                for (auto& m : g.members) {
                    if (m->cache.phase != 2)
                        m->cache.phase = 4;
                    if (!m->cache.state.error)
                        m->cache.state.error = Code(closed);
                    m->cache.state.alarm = 1;
                }
            }
            // No physical close/stop/FD inference. This sealed exception owner can
            // never send again; explicit Unknown release only reclaims objects.
            g.exception_cleanup_finished = g.owner_faulted;
            g.owner_finished = true;
        }
    }
    void Shutdown() {
        for (auto& g : groups_) g.quit = true;
        for (auto& g : groups_)
            if (g.worker.joinable())
                g.worker.join();
    }
    Km3LiftMultiConfig config_;
    std::string target_key_;
    std::array<Group, 2> groups_;
    std::shared_ptr<std::atomic<int>> shared_failure_;
    std::set<std::uint64_t> used_tickets_;  // serialized mutator only
    std::shared_ptr<MultiRuntimeTestHooks> hooks_;
    bool offline_test_ = false;
    const bool b_debug_;
    std::atomic<bool> closing_{false}, closed_{false}, releasing_{false};
    std::atomic<bool> resources_closed_{false}, released_unknown_{false}, cleanup_requested_{false};
};
}  // namespace
void* CreateMultiRuntimeForTestWithInitial(const Km3LiftMultiConfig& config,
                                           SharedIsolatedChannels channels,
                                           std::shared_ptr<MultiRuntimeTestHooks> hooks,
                                           uint32_t arrival_timeout_ms,
                                           const Km3LiftMultiInitialOptions* initial,
                                           bool b_debug) {
    if (!Valid(&config) || !ValidInitial(&config, initial) || arrival_timeout_ms < 1000 ||
        arrival_timeout_ms > 600000)
        return nullptr;
    return std::make_unique<MultiRuntime>(config, std::move(channels), std::move(hooks), true,
                                          arrival_timeout_ms, initial, b_debug)
        .release();
}
void* CreateMultiRuntimeForTest(const Km3LiftMultiConfig& config, SharedIsolatedChannels channels,
                                std::shared_ptr<MultiRuntimeTestHooks> hooks,
                                uint32_t arrival_timeout_ms) {
    return CreateMultiRuntimeForTestWithInitial(config, std::move(channels), std::move(hooks),
                                                arrival_timeout_ms, nullptr);
}
bool DestroyMultiRuntimeForTest(void* handle) {
    auto* runtime = static_cast<MultiRuntime*>(handle);
    if (!runtime || !runtime->OfflineTest())
        return false;
    delete runtime;
    return true;
}
}  // namespace km3::lift_bench

extern "C" {
uint32_t km3_lift_b_debug_policy_abi_version(void) {
    return KM3_LIFT_B_DEBUG_POLICY_ABI;
}
int km3_lift_multi_b_debug_policy(void* session, Km3LiftBDebugPolicyState* state) {
    return session ? static_cast<km3::lift_bench::MultiRuntime*>(session)->DebugPolicy(state)
                   : 1001;
}
void* km3_lift_multi_create_with_b_debug_policy(const Km3LiftMultiConfig* c, uint32_t timeout_ms,
                                                void* h, const Km3LiftMultiInitialOptions* initial,
                                                const Km3LiftBDebugPolicy* policy) {
    try {
        if (!policy || policy->size != sizeof(*policy) ||
            policy->abi_version != KM3_LIFT_B_DEBUG_POLICY_ABI || policy->b_debug > 1 ||
            policy->reserved || !km3::lift_bench::Valid(c) ||
            !km3::lift_bench::ValidInitial(c, initial) || timeout_ms < 1000 || timeout_ms > 600000)
            return nullptr;
        km3::lift_bench::SharedIsolatedChannels channels;
        if (h) {
            auto& discovery = *static_cast<km3::lift_bench::Discovery*>(h);
            Km3LiftDiscoverySnapshot snapshot{};
            snapshot.size = sizeof(snapshot);
            snapshot.abi_version = KM3_LIFT_DISCOVERY_ABI;
            if (discovery.Poll(&snapshot) || snapshot.error ||
                snapshot.phase != KM3_LIFT_DISCOVERY_COMPLETE)
                return nullptr;
            uint32_t mask = 0;
            for (const auto& joint : snapshot.joints)
                if (joint.observed)
                    mask |= 1u << (joint.joint_id - 1);
            if (mask != c->powered_b_mask)
                return nullptr;
            for (unsigned i = 0; i < c->a_count; ++i)
                if (snapshot.nodes[c->a[i].id - 1].state != KM3_LIFT_DISCOVERY_PROFILE402)
                    return nullptr;
            if (!discovery.TakeTransport(c->transport, &channels))
                return nullptr;
        }
        return std::make_unique<km3::lift_bench::MultiRuntime>(*c, std::move(channels), nullptr,
                                                               false, timeout_ms, initial,
                                                               policy->b_debug != 0)
            .release();
    } catch (...) {
        return nullptr;
    }
}
uint32_t km3_lift_multi_abi_version(void) {
    return KM3_LIFT_MULTI_ABI;
}
void* km3_lift_multi_create_from_discovery_native_position(const Km3LiftMultiConfig* c,
                                                           uint32_t timeout_ms, void* h) {
    return km3_lift_multi_create_from_discovery_native_position_with_initial(c, timeout_ms, h,
                                                                             nullptr);
}
void* km3_lift_multi_create_from_discovery_native_position_with_initial(
    const Km3LiftMultiConfig* c, uint32_t timeout_ms, void* h,
    const Km3LiftMultiInitialOptions* initial) {
    try {
        if (!h || !km3::lift_bench::Valid(c) || !km3::lift_bench::ValidInitial(c, initial) ||
            timeout_ms < 1000 || timeout_ms > 600000)
            return nullptr;
        auto& discovery = *static_cast<km3::lift_bench::Discovery*>(h);
        Km3LiftDiscoverySnapshot s{};
        s.size = sizeof(s);
        s.abi_version = KM3_LIFT_DISCOVERY_ABI;
        if (discovery.Poll(&s) || s.error || s.phase != KM3_LIFT_DISCOVERY_COMPLETE)
            return nullptr;
        uint32_t mask = 0;
        for (const auto& joint : s.joints)
            if (joint.observed)
                mask |= 1u << (joint.joint_id - 1);
        if (mask != c->powered_b_mask)
            return nullptr;
        for (unsigned i = 0; i < c->a_count; ++i)
            if (s.nodes[c->a[i].id - 1].state != KM3_LIFT_DISCOVERY_PROFILE402)
                return nullptr;
        km3::lift_bench::SharedIsolatedChannels channels;
        if (!discovery.TakeTransport(c->transport, &channels))
            return nullptr;
        return std::make_unique<km3::lift_bench::MultiRuntime>(*c, std::move(channels), nullptr,
                                                               false, timeout_ms, initial)
            .release();
    } catch (...) {
        return nullptr;
    }
}
void* km3_lift_multi_create_native_position(const Km3LiftMultiConfig* c, uint32_t timeout_ms) {
    return km3_lift_multi_create_native_position_with_initial(c, timeout_ms, nullptr);
}
void* km3_lift_multi_create_native_position_with_initial(
    const Km3LiftMultiConfig* c, uint32_t timeout_ms, const Km3LiftMultiInitialOptions* initial) {
    try {
        if (!km3::lift_bench::Valid(c) || !km3::lift_bench::ValidInitial(c, initial) ||
            timeout_ms < 1000 || timeout_ms > 600000)
            return nullptr;
        return std::make_unique<km3::lift_bench::MultiRuntime>(
                   *c, km3::lift_bench::SharedIsolatedChannels{}, nullptr, false, timeout_ms,
                   initial)
            .release();
    } catch (...) {
        return nullptr;
    }
}
int km3_lift_multi_native_position(void* session, uint32_t model, uint32_t id,
                                   Km3LiftNativePositionState* p) {
    try {
        return session ? static_cast<km3::lift_bench::MultiRuntime*>(session)->Parameter(
                             model, id, p, &km3::lift_bench::ParameterCache::native,
                             KM3_LIFT_NATIVE_POSITION_ABI, false)
                       : 1001;
    } catch (...) {
        return 1000;
    }
}
void* km3_lift_multi_create(const Km3LiftMultiConfig* c) {
    try {
        if (!km3::lift_bench::Valid(c))
            return nullptr;
        return std::make_unique<km3::lift_bench::MultiRuntime>(*c).release();
    } catch (...) {
        return nullptr;
    }
}
#define KM3_MULTI_CALL(expr)                                                                       \
    try {                                                                                          \
        if (!session)                                                                              \
            return 1001;                                                                           \
        return static_cast<km3::lift_bench::MultiRuntime*>(session)->expr;                         \
    } catch (...) {                                                                                \
        return 2004;                                                                               \
    }
int km3_lift_multi_set_profile(void* session, uint32_t model, uint32_t id,
                               const Km3LiftProfileConfig* p) {
    KM3_MULTI_CALL(QueueParameters(model, id, p, nullptr))
}
int km3_lift_multi_configure_node_id(void* session, uint32_t model, uint32_t id,
                                     const Km3LiftNodeIdRequest* p) {
    KM3_MULTI_CALL(QueueParameters(model, id, nullptr, p))
}
int km3_lift_multi_profile(void* session, uint32_t model, uint32_t id, Km3LiftProfileState* p) {
    KM3_MULTI_CALL(Parameter(model, id, p, &km3::lift_bench::ParameterCache::profile,
                             KM3_LIFT_PROFILE_ABI, true))
}
int km3_lift_multi_profile_review(void* session, uint32_t model, uint32_t id,
                                  Km3LiftProfileReview* p) {
    KM3_MULTI_CALL(Parameter(model, id, p, &km3::lift_bench::ParameterCache::review,
                             KM3_LIFT_PROFILE_ABI, true))
}
int km3_lift_multi_node_id_operation(void* session, uint32_t model, uint32_t id,
                                     Km3LiftNodeIdOperation* p) {
    KM3_MULTI_CALL(
        Parameter(model, id, p, &km3::lift_bench::ParameterCache::node, KM3_LIFT_NODE_ID_ABI, true))
}
int km3_lift_multi_trajectory_limit(void* session, uint32_t model, uint32_t id,
                                    Km3LiftTrajectoryLimitState* p) {
    KM3_MULTI_CALL(Parameter(model, id, p, &km3::lift_bench::ParameterCache::limit,
                             KM3_LIFT_TRAJECTORY_LIMIT_ABI, false))
}
int km3_lift_multi_request(void* session, uint32_t model, uint32_t id, uint32_t action,
                           double value, double speed, uint32_t confirmations) {
    KM3_MULTI_CALL(Request(model, id, action, value, speed, confirmations))
}
int km3_lift_multi_set_range(void* session, uint32_t model, uint32_t id, double minimum,
                             double maximum) {
    KM3_MULTI_CALL(SetRange(model, id, minimum, maximum))
}
int km3_lift_multi_effective_config(void* session, uint32_t model, uint32_t id,
                                    Km3LiftMultiEffectiveConfig* config) {
    KM3_MULTI_CALL(Effective(model, id, config))
}
int km3_lift_multi_action_result(void* session, uint32_t model, uint32_t id, uint32_t action,
                                 uint64_t* completion, int32_t* result) {
    KM3_MULTI_CALL(ActionResult(model, id, action, completion, result))
}
int km3_lift_multi_review(void* session, const Km3LiftMultiReviewRequest* request) {
    KM3_MULTI_CALL(Review(request))
}
int km3_lift_multi_review_linear_mm_s(void* session, const Km3LiftMultiReviewRequest* request) {
    KM3_MULTI_CALL(Review(request, km3::lift_bench::LinearSpeedUnit::MillimetersPerSecond))
}
int km3_lift_multi_execute(void* session, uint32_t model, uint64_t ticket) {
    KM3_MULTI_CALL(Execute(model, ticket))
}
int km3_lift_multi_invalidate(void* session, uint32_t model) {
    KM3_MULTI_CALL(Invalidate(model))
}
int km3_lift_multi_stop_all(void* session) {
    KM3_MULTI_CALL(StopAll())
}
int km3_lift_multi_acquire_p65_disabled(void* session, uint64_t ticket, uint32_t confirmations) {
    KM3_MULTI_CALL(Acquire(ticket, confirmations))
}
int km3_lift_multi_member_snapshot(void* session, uint32_t model, uint32_t id,
                                   Km3LiftMultiMemberSnapshot* snapshot) {
    KM3_MULTI_CALL(MemberSnapshot(model, id, snapshot))
}
int km3_lift_multi_group_snapshot(void* session, uint32_t model,
                                  Km3LiftMultiGroupSnapshot* snapshot) {
    KM3_MULTI_CALL(GroupSnapshot(model, snapshot))
}
uint32_t km3_lift_b_motion_mode_abi_version(void) { return KM3_LIFT_B_MOTION_MODE_ABI; }
int km3_lift_multi_set_b_motion_mode(void* session, const Km3LiftBMotionModeRequest* request) {
    KM3_MULTI_CALL(SetMotionMode(request))
}
int km3_lift_multi_b_motion_mode(void* session, uint32_t id, Km3LiftBMotionModeState* out) {
    KM3_MULTI_CALL(MotionMode(id, out))
}
int km3_lift_multi_set_p65_tuning(void* session, uint32_t model, uint32_t id,
                                  const Km3LiftP65Tuning* tuning) {
    KM3_MULTI_CALL(SetTuning(model, id, tuning))
}
int km3_lift_multi_p65_tuning(void* session, uint32_t model, uint32_t id,
                              Km3LiftP65TuningState* tuning) {
    KM3_MULTI_CALL(Tuning(model, id, tuning))
}
int km3_lift_multi_member_execution(void* session, uint32_t model, uint32_t id,
                                    Km3LiftMultiMemberExecution* execution) {
    KM3_MULTI_CALL(MemberExecution(model, id, execution))
}
int km3_lift_multi_close_status(void* session, Km3LiftMultiCloseStatus* status) {
    KM3_MULTI_CALL(CloseStatus(status))
}
int km3_lift_multi_close(void* session) {
    KM3_MULTI_CALL(Close())
}
int km3_lift_multi_release_unknown(void* session, uint32_t confirmations) {
    KM3_MULTI_CALL(ReleaseUnknown(confirmations))
}
void km3_lift_multi_destroy(void* session) {
    try {
        auto* runtime = static_cast<km3::lift_bench::MultiRuntime*>(session);
        // Contract requires all readers finished and resources_closed. Do not
        // silently terminate a still-enabled HOLD producer on a mistaken destroy.
        if (runtime && runtime->ResourcesClosed())
            delete runtime;
    } catch (...) {
    }
}
#undef KM3_MULTI_CALL
}

extern "C" int km3_lift_multi_fault_status(void* h, uint32_t model, uint32_t id,
                                           Km3LiftFaultStatus* out) {
    try {
        return h ? static_cast<km3::lift_bench::MultiRuntime*>(h)->FaultStatus(model, id, out)
                 : 1001;
    } catch (...) {
        return 1000;
    }
}
