#include "discovery.hpp"
#include "km3/clock.hpp"
#include "p65max_s_protocol.hpp"
#include "transport_handoff_c.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace km3::lift_bench {
namespace {
namespace p65 = drivers::p65max_s;
std::mutex quarantine_mutex;
std::map<std::string, std::array<bool, 128>> quarantines;
std::atomic<std::uint32_t> next_msgid{1};
bool ReserveNode(const std::string& key, unsigned node) {
    std::lock_guard<std::mutex> lock(quarantine_mutex);
    auto& quarantined = quarantines[key][node];
    if (quarantined)
        return false;
    // Mark BEFORE transmission. Timeout/cancel/error leaves it isolated even
    // when a new discovery client is constructed. No automatic recovery API.
    quarantined = true;
    return true;
}
void ResolveNode(const std::string& key, unsigned node) {
    std::lock_guard<std::mutex> lock(quarantine_mutex);
    quarantines[key][node] = false;
}
unsigned Budget(unsigned value, unsigned fallback) {
    return value ? value : fallback;
}
std::uint32_t Read32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}
// A peer used by --mock discovery; production still uses the exact same scanner.
// It only answers 1000:00 uploads, and emits independent status traffic on FD.
class DiscoveryMock final : public ICanDevice {
public:
    DiscoveryMock(bool fd, unsigned scenario) : fd_(fd), scenario_(scenario) {}
    const std::string& LogicalName() const noexcept override { return name_; }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {fd_, 1000000, true, false}; }
    Status Open() noexcept override {
        open_ = true;
        return Status::Ok();
    }
    Status Close() noexcept override {
        open_ = false;
        return Status::Ok();
    }
    bool IsOpen() const noexcept override { return open_; }
    DeviceStatus StatusOf() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return {}; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& frame) noexcept override {
        if (fd_) {
            probe_ = std::uint16_t(frame.data[0]) | (std::uint16_t(frame.data[1]) << 8);
            last_status_ = 0;
        } else if (scenario_ != 1 && (frame.id == 0x601 || (scenario_ == 2 && frame.id == 0x607))) {
            CanFrame reply;
            reply.id = frame.id - 0x80;
            reply.dlc = 8;
            reply.data = {0x43, 0, 0x10, 0, 0x92, 1, 2, 0};
            if (scenario_ == 4)
                reply.data = {0x80, 0, 0x10, 0, 0, 0, 2, 6};
            queue_.push_back(reply);
        }
        return Status::Ok();
    }
    Result<CanFrame> Receive(int) override {
        if (fd_ && scenario_ != 1 && scenario_ != 3 && MonotonicUs() - last_status_ >= 20000) {
            last_status_ = MonotonicUs();
            for (unsigned node : {1u, 4u}) {
                if (node == 4 && scenario_ != 2)
                    continue;
                CanFrame f;
                f.id = node;
                f.fd = true;
                f.dlc = 12;
                f.data = {static_cast<std::uint8_t>(probe_),
                          static_cast<std::uint8_t>(probe_ >> 8),
                          0,
                          0x80,
                          0,
                          0x80,
                          0,
                          0x80,
                          65,
                          0,
                          48,
                          0};
                queue_.push_back(f);
            }
        }
        if (queue_.empty())
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        const auto f = queue_.front();
        queue_.pop_front();
        return Result<CanFrame>::Ok(f);
    }

private:
    bool fd_, open_ = false;
    unsigned scenario_;
    std::uint16_t probe_ = 0;
    std::uint64_t last_status_ = 0;
    std::string name_ = "mock-discovery";
    std::deque<CanFrame> queue_;
};
}  // namespace

std::string LiftTargetKey(const Km3LiftConfig& c, const std::string& physical_port,
                          bool fixed_mode) {
    return std::string(c.mock ? "mock:" : "usb:") +
           (fixed_mode ? "physical:" + physical_port : "strict-config:" + std::string(c.serial)) +
           ":" + std::to_string(c.device_type) + ":" + std::to_string(c.channel_a);
}
std::string LiftTargetKey(const Km3LiftConfig& c) {
    const char* env = std::getenv("KM3_LIFT_FIXED_FD2_PORT");
    return LiftTargetKey(c, env ? env : "", env != nullptr);
}
bool IsLiftTargetQuarantined(const std::string& key, std::uint32_t node) {
    if (node < 1 || node > 127)
        return true;
    std::lock_guard<std::mutex> lock(quarantine_mutex);
    const auto found = quarantines.find(key);
    return found != quarantines.end() && found->second[node];
}
void QuarantineLiftTarget(const std::string& key, std::uint32_t node) {
    if (node < 1 || node > 127)
        return;
    std::lock_guard<std::mutex> lock(quarantine_mutex);
    quarantines[key][node] = true;
}

struct Discovery::Impl {
    explicit Impl(const Km3LiftDiscoveryConfig& c, bool automatic_fd, bool retain)
        : config(c), auto_fd(automatic_fd), retain_transport(retain) {
        const char* env = std::getenv("KM3_LIFT_FIXED_FD2_PORT");
        fixed_mode = env != nullptr;
        fixed_port = env ? env : "";
        key = LiftTargetKey(c.transport, fixed_port, fixed_mode);
        Init();
    }
    void Init() {
        snapshot.size = sizeof(snapshot);
        snapshot.abi_version = KM3_LIFT_DISCOVERY_ABI;
        snapshot.phase = KM3_LIFT_DISCOVERY_RUNNING;
        for (unsigned i = 0; i < 127; ++i) snapshot.nodes[i].node_id = i + 1;
        for (unsigned i = 0; i < 6; ++i) snapshot.joints[i].joint_id = i + 1;
        started = MonotonicUs();
    }
    ~Impl() {
        cancel = true;
        wake.notify_all();
        if (worker.joinable())
            worker.join();
        CloseTransport();
    }
    void Launch() {
        if (hooks && hooks->before_thread_start)
            hooks->before_thread_start();
        worker = std::thread([this] { Run(); });
    }
    void BuildTransport() {
        const auto& c = config.transport;
        if (lifecycle.is_open())
            return;  // Restart reuses logs and the same live physical owner.
        std::filesystem::create_directories(std::string(c.log_dir) + "/discovery");
        lifecycle.open(std::string(c.log_dir) + "/discovery/lifecycle.jsonl", std::ios::app);
        if (!lifecycle)
            throw std::runtime_error("无法创建发现资源日志");
        for (unsigned i = 0; i < 2; ++i) {
            const auto dir = std::string(c.log_dir) + "/discovery/" + (i ? "B" : "A");
            std::filesystem::create_directories(dir);
            frames[i].open(dir + "/frames.jsonl", std::ios::app);
            if (!frames[i])
                throw std::runtime_error("无法创建发现逐帧日志");
        }
        if (transport.channels[0] && transport.channels[1])
            return;
        if (c.mock) {
            for (unsigned i = 0; i < 2; ++i)
                transport.channels[i] =
                    std::make_unique<DiscoveryMock>(i != 0, config.mock_scenario);
            return;
        }
        std::array<LysConfig, 2> configs;
        std::array<std::string, 2> raw;
        for (unsigned i = 0; i < 2; ++i) {
            auto& lc = configs[i];
            lc.logical = i ? "P65-discovery" : "CANopen-discovery";
            lc.serial = c.serial;
            lc.device_type = c.device_type;
            lc.channel = i ? c.channel_b : c.channel_a;
            lc.mode = i ? LysMode::Fd : LysMode::Classic;
            lc.ownership_directory = c.ownership_directory;
            if (fixed_mode) {
                lc.capability_source = LysCapabilitySource::UserConfiguredFd2;
                lc.fixed_fd2_physical_port = fixed_port;
                lc.serial.clear();
            }
            raw[i] = std::string(c.log_dir) + "/discovery/" + (i ? "B" : "A") + "/raw-sdk.jsonl";
        }
        transport = MakeSharedIsolatedCan(configs, c.helper_path, {}, raw);
    }
    bool RecordLifecycle(const char* operation, const char* phase, int axis, int error,
                         std::uint64_t began = 0) noexcept {
        try {
            const auto now = MonotonicUs();
            lifecycle << "{\"mono_us\":" << now << ",\"operation\":\"" << operation
                      << "\",\"phase\":\"" << phase << "\",\"axis\":" << axis
                      << ",\"error\":" << error << ",\"duration_us\":"
                      << (began ? now - began : 0) << "}\n";
            lifecycle.flush();
            return static_cast<bool>(lifecycle);
        } catch (...) {
            return false;
        }
    }
    void Record(unsigned axis, const char* direction, const CanFrame& f, int error) {
        auto& log = frames[axis];
        log << "{\"mono_us\":" << MonotonicUs() << ",\"direction\":\"" << direction
            << "\",\"id\":" << f.id << ",\"dlc\":" << unsigned(f.dlc) << ",\"fd\":" << f.fd
            << ",\"brs\":" << f.bitrate_switch << ",\"extended\":" << f.extended
            << ",\"remote\":" << f.remote << ",\"error\":" << error << ",\"bytes\":\"";
        for (unsigned i = 0; i < f.dlc && i < 64; ++i)
            log << std::hex << std::setw(2) << std::setfill('0') << unsigned(f.data[i]);
        log << std::dec << "\"}\n";
        log.flush();
        if (!log)
            throw std::runtime_error("发现日志写入失败；送达状态未知");
    }
    int Send(unsigned axis, const CanFrame& f, std::uint64_t* deadline = nullptr,
             std::uint64_t cutoff = UINT64_MAX) {
        // Serialize cancellation/admission with no lock across USB. An already
        // admitted call may still finish; cancellation never fabricates delivery.
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (cancel)
                return 2005;
            const auto now = MonotonicUs();
            if (now >= cutoff)
                return 2006;  // scan cutoff, no transport invocation
            if (deadline)
                *deadline = now + Budget(config.node_timeout_ms, 50) * 1000ULL;
            in_flight = true;
            if (axis) {
                ++snapshot.tx_b;
                snapshot.probe_sent = 1;  // admitted attempt; not a delivery acknowledgement
            } else
                ++snapshot.tx_a;
        }
        const auto began = MonotonicUs();
        auto s = transport.channels[axis]->Send(f);
        {
            std::lock_guard<std::mutex> lock(mutex);
            in_flight = false;
        }
        Record(axis, "TX", f, static_cast<int>(s.code()));
        if (!s)
            (void)RecordLifecycle("Send", "Returned", axis, static_cast<int>(s.code()), began);
        return static_cast<int>(s.code());
    }
    bool Receive(unsigned axis, CanFrame& out) {
        const auto began = MonotonicUs();
        auto result = transport.channels[axis]->Receive(0);
        if (!result) {
            const int failure = transport.failure ? transport.failure->load() : 0;
            if (failure || result.code() != ErrorCode::ECommandTimeout) {
                const int error = failure ? failure : static_cast<int>(result.code());
                (void)RecordLifecycle("Receive", "Returned", axis, error, began);
                throw error;
            }
            return false;
        }
        out = result.value();
        Record(axis, "RX", out, 0);
        std::lock_guard<std::mutex> lock(mutex);
        if (axis)
            ++snapshot.rx_b;
        else
            ++snapshot.rx_a;
        return true;
    }
    void ObserveB(const CanFrame& f, bool probing) {
        if (f.id < 1 || f.id > 6)
            return;
        const auto decoded = p65::Decode(static_cast<std::uint8_t>(f.id), f);
        if (!decoded || (f.data[9] & 0x80))
            return;
        const auto& feedback = decoded.value();
        std::lock_guard<std::mutex> lock(mutex);
        auto& joint = snapshot.joints[f.id - 1];
        if (!joint.observed)
            ++snapshot.b_candidates;
        joint.observed = 1;
        const bool echo = probing && feedback.msgid && feedback.msgid == snapshot.probe_msgid;
        // Preserve the stronger matched-probe evidence against unsolicited MSGID0.
        if (joint.source != 2 || echo) {
            joint.source = echo ? 2 : 1;
            joint.msgid = feedback.msgid;
            joint.status = feedback.status;
            joint.disable_confirmed = echo && !feedback.Enabled();
            std::copy_n(f.data.begin(), 12, joint.raw);
        }
    }
    bool ObserveA(unsigned node, const CanFrame& f, std::uint64_t deadline) {
        // E06 §3.2.1/§10.1: 1000:00 is uint32. No abbreviated, segmented,
        // extended, FD, remote, wrong COB-ID/index/subindex/CS response accepted.
        if (f.id != 0x580u + node || f.fd || f.extended || f.remote || f.dlc != 8 ||
            f.data[1] != 0 || f.data[2] != 0x10 || f.data[3] != 0 ||
            (f.data[0] != 0x43 && f.data[0] != 0x80))
            return false;
        std::lock_guard<std::mutex> lock(mutex);
        if (MonotonicUs() >= deadline)
            return false;  // log late replies but never resolve timeout isolation
        auto& record = snapshot.nodes[node - 1];
        std::copy_n(f.data.begin(), 8, record.raw);
        if (f.data[0] == 0x80) {
            record.state = KM3_LIFT_DISCOVERY_SDO_ABORT;
            record.abort_code = Read32(f.data.data() + 4);
        } else {
            record.device_type = Read32(f.data.data() + 4);
            // CiA device profile number occupies low 16 bits. This establishes
            // CANopen profile compatibility, never a vendor/model identity.
            record.state = (record.device_type & 0xffff) == 402 ? KM3_LIFT_DISCOVERY_PROFILE402
                                                                : KM3_LIFT_DISCOVERY_OTHER_PROFILE;
            if (record.state == KM3_LIFT_DISCOVERY_PROFILE402)
                ++snapshot.a_candidates;
        }
        ResolveNode(key, node);
        return true;
    }
    void SendProbe() {
        const auto msgid = next_msgid.fetch_add(1);
        if (!msgid || msgid > 65535)
            throw 2005;  // never reuse MSGIDs in this process
        CanFrame probe;
        probe.fd = probe.bitrate_switch = true;
        probe.dlc = 64;
        probe.data[0] = static_cast<std::uint8_t>(msgid);
        probe.data[1] = static_cast<std::uint8_t>(msgid >> 8);
        // Manufacturer §3.3.1.2 explicitly provides all-six disable.
        // Neutral slots from EncodeSpecial are NOT disable commands.
        for (unsigned slot = 0; slot < 6; ++slot) {
            std::fill_n(probe.data.begin() + 2 + slot * 10, 9, 0xff);
            probe.data[11 + slot * 10] = 0xfd;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            snapshot.probe_msgid = msgid;
            snapshot.phase = KM3_LIFT_DISCOVERY_RUNNING;
        }
        // Send owns the atomic cancellation/admission boundary. An error or
        // timeout ends this session; it never triggers a second FD attempt.
        const int error = Send(1, probe);
        if (error)
            throw error;
    }
    void Scan() {
        const auto opened = MonotonicUs();
        const auto a_cutoff = std::min<std::uint64_t>(opened + 8000000, started + 9000000);
        auto b_deadline = opened + Budget(config.passive_ms, 500) * 1000ULL;
        std::uint64_t a_deadline = 0;
        std::array<unsigned, 127> order{};
        const unsigned preferred = config.preferred_node_a ? config.preferred_node_a : 1;
        order[0] = preferred;
        unsigned at = 1;
        for (unsigned node = 1; node <= 127; ++node)
            if (node != preferred)
                order[at++] = node;
        unsigned cursor = 0, active = 0;
        bool a_done = false, b_done = false, needs_confirmation = false, probing = false;
        if (auto_fd) {
            // Both endpoints are open. Do this before A TX or passive Receive,
            // including when B already has unsolicited feedback queued.
            SendProbe();
            probing = true;
            b_deadline = MonotonicUs() + Budget(config.probe_ms, 500) * 1000ULL;
        }
        while (!cancel) {
            if (transport.failure && transport.failure->load())
                throw transport.failure->load();
            const auto now = MonotonicUs();
            if (!a_done && now >= a_cutoff) {
                std::lock_guard<std::mutex> lock(mutex);
                if (active)
                    snapshot.nodes[active - 1].state = KM3_LIFT_DISCOVERY_INTERRUPTED;
                snapshot.active_node_a = active = 0;
                snapshot.a_complete = 1;
                a_done = true;
            }
            if (!a_done && !active) {
                while (cursor < order.size() && !active) {
                    if (MonotonicUs() >= a_cutoff)
                        break;
                    const unsigned node = order[cursor++];
                    if (!ReserveNode(key, node)) {
                        std::lock_guard<std::mutex> lock(mutex);
                        snapshot.nodes[node - 1].state = KM3_LIFT_DISCOVERY_QUARANTINED;
                        continue;
                    }
                    if (cancel)
                        break;
                    active = node;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        snapshot.active_node_a = node;
                        snapshot.nodes[node - 1].state = KM3_LIFT_DISCOVERY_PENDING;
                    }
                    CanFrame request;
                    request.id = 0x600 + node;
                    request.dlc = 8;
                    request.data = {0x40, 0, 0x10, 0, 0, 0, 0, 0};
                    const int error = Send(0, request, &a_deadline, a_cutoff);
                    if (error == 2006) {
                        ResolveNode(key, node);  // cutoff refused admission: no TX occurred
                        std::lock_guard<std::mutex> lock(mutex);
                        snapshot.nodes[node - 1].state = KM3_LIFT_DISCOVERY_UNSCANNED;
                        snapshot.active_node_a = active = 0;
                        snapshot.a_complete = 1;
                        a_done = true;
                        break;
                    }
                    if (error)
                        throw error;
                }
                if (cursor == order.size() && !active) {
                    std::lock_guard<std::mutex> lock(mutex);
                    a_done = true;
                    snapshot.a_complete = 1;
                    snapshot.active_node_a = 0;
                }
            }
            bool confirm = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                confirm = probe_requested;
                probe_requested = false;
            }
            if (confirm && needs_confirmation && !cancel) {
                SendProbe();
                probing = true;
                needs_confirmation = false;
                b_deadline = MonotonicUs() + Budget(config.probe_ms, 500) * 1000ULL;
            }
            CanFrame received;
            if (!b_done && !needs_confirmation && Receive(1, received) &&
                MonotonicUs() < b_deadline)
                ObserveB(received, probing);
            if (!a_done && active && Receive(0, received) &&
                ObserveA(active, received, std::min(a_deadline, a_cutoff)))
                active = 0;
            if (active && MonotonicUs() >= a_deadline) {
                std::lock_guard<std::mutex> lock(mutex);
                snapshot.nodes[active - 1].state = KM3_LIFT_DISCOVERY_NO_RESPONSE;
                snapshot.active_node_a = active = 0;
            }
            if (!b_done && !needs_confirmation && MonotonicUs() >= b_deadline) {
                std::lock_guard<std::mutex> lock(mutex);
                if (probing || snapshot.b_candidates) {
                    b_done = true;
                    snapshot.b_complete = 1;
                } else {
                    needs_confirmation = true;
                    snapshot.phase = KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION;
                }
            }
            if (a_done && b_done)
                return;
            std::unique_lock<std::mutex> lock(mutex);
            wake.wait_until(lock,
                            std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(needs_confirmation && a_done ? 20 : 1),
                            [this] { return cancel.load() || probe_requested; });
        }
    }
    void Run() noexcept {
        int error = 0;
        const auto record = [&](const char* operation, const char* phase, int axis, int result,
                                std::uint64_t began = 0) {
            if (!RecordLifecycle(operation, phase, axis, result, began) && !error)
                error = 1000;
        };
        try {
            BuildTransport();
            for (unsigned i = 0; i < transport.channels.size(); ++i) {
                if (cancel)
                    break;
                const auto began = MonotonicUs();
                record("Open", "Attempt", i, 0);
                if (error)
                    throw error;
                auto s =
                    transport.channels[i]->IsOpen() ? Status::Ok() : transport.channels[i]->Open();
                if (!s && !error)
                    error = static_cast<int>(s.code());
                record("Open", "Returned", i, static_cast<int>(s.code()), began);
                if (!s)
                    throw static_cast<int>(s.code());
            }
            if (!cancel && !error) {
                record("Scan", "Attempt", -1, 0);
                if (error)
                    throw error;
                Scan();
                record("Scan", "Returned", -1, 0);
            }
        } catch (int e) {
            if (!error)
                error = e;
        } catch (...) {
            if (!error)
                error = 1000;
        }
        record("Run", "Returned", -1, error);
        if (!error && !cancel && retain_transport) {
            std::lock_guard<std::mutex> lock(mutex);
            if (!cancel) {
                snapshot.active_node_a = 0;
                snapshot.phase = KM3_LIFT_DISCOVERY_COMPLETE;
                handoff_ready = true;
                return;  // Own the same live helper until transfer, restart, or close.
            }
        }
        // No stop/disable/cleanup motor frames. Only close the real helper/HAL.
        for (unsigned i = 0; i < transport.channels.size(); ++i) {
            auto& channel = transport.channels[i];
            if (channel) {
                const auto began = MonotonicUs();
                record("Close", "Attempt", i, 0);
                const auto s = channel->Close();
                if (!s && !error)
                    error = static_cast<int>(s.code());
                record("Close", "Returned", i, static_cast<int>(s.code()), began);
            }
        }
        transport.channels = {};
        record("ResourcesClosed", "Returned", -1, error);
        std::lock_guard<std::mutex> lock(mutex);
        for (auto& node : snapshot.nodes)
            if (node.state == KM3_LIFT_DISCOVERY_PENDING)
                node.state = KM3_LIFT_DISCOVERY_INTERRUPTED;
        snapshot.active_node_a = 0;
        snapshot.error = error;
        snapshot.resources_closed = 1;
        snapshot.phase = error && !cancel ? KM3_LIFT_DISCOVERY_ERROR
                         : cancel         ? KM3_LIFT_DISCOVERY_CANCELLED
                                          : KM3_LIFT_DISCOVERY_COMPLETE;
    }
    Km3LiftDiscoveryConfig config;
    const bool auto_fd;
    const bool retain_transport;
    std::shared_ptr<Discovery::TestHooks> hooks;
    bool handoff_ready = false, transferred = false;
    void CloseTransport() {
        for (auto& channel : transport.channels)
            if (channel && channel->IsOpen())
                (void)channel->Close();
        transport.channels = {};
    }
    Km3LiftDiscoverySnapshot snapshot{};
    SharedIsolatedChannels transport;
    std::array<std::ofstream, 2> frames;
    std::ofstream lifecycle;
    std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;
    std::atomic<bool> cancel{false};
    bool probe_requested = false, probe_admitted = false, fixed_mode = false, in_flight = false;
    std::string key, fixed_port;
    std::uint64_t started = 0;
};

bool Discovery::Valid(const Km3LiftDiscoveryConfig* c) {
    if (!c || c->size != sizeof(*c) || c->abi_version != KM3_LIFT_DISCOVERY_ABI ||
        c->preferred_node_a > 127 || c->node_timeout_ms > 50 || c->passive_ms > 2000 ||
        c->probe_ms > 2000 || c->mock_scenario > 4)
        return false;
    const auto& t = c->transport;
    if (t.size != sizeof(t) || t.abi_version != KM3_LIFT_BENCH_ABI || t.mock > 1 ||
        t.device_type != 41 || t.channel_a > 1 || t.channel_b > 1 || t.channel_a == t.channel_b)
        return false;
    for (auto p :
         {std::make_pair(t.serial, sizeof(t.serial)), std::make_pair(t.log_dir, sizeof(t.log_dir)),
          std::make_pair(t.helper_path, sizeof(t.helper_path)),
          std::make_pair(t.ownership_directory, sizeof(t.ownership_directory))})
        if (!std::memchr(p.first, 0, p.second))
            return false;
    return t.log_dir[0] == '/' &&
           (t.mock || (t.helper_path[0] == '/' && t.ownership_directory[0] == '/'));
}
Discovery::Discovery(const Km3LiftDiscoveryConfig& c, bool auto_fd, bool retain)
    : impl_(std::make_unique<Impl>(c, auto_fd, retain)) {
    impl_->Launch();
}
Discovery::Discovery(const Km3LiftDiscoveryConfig& c, SharedIsolatedChannels channels,
                     std::string key, bool auto_fd, bool retain, std::shared_ptr<TestHooks> hooks)
    : impl_(std::make_unique<Impl>(c, auto_fd, retain)) {
    impl_->transport = std::move(channels);
    if (hooks && !c.transport.mock)
        throw std::runtime_error("线程注入仅限离线mock传输");
    impl_->hooks = std::move(hooks);
    impl_->key = std::move(key);
    impl_->Launch();
}
Discovery::~Discovery() = default;
bool Discovery::HandoffReady() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->handoff_ready && !impl_->cancel && !impl_->transferred &&
           (!impl_->transport.failure || !impl_->transport.failure->load());
}
int Discovery::Restart() {
    if (!HandoffReady())
        return 2005;
    if (impl_->worker.joinable())
        impl_->worker.join();
    Km3LiftDiscoverySnapshot previous{};
    std::uint64_t previous_started = 0;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->cancel || impl_->transferred)
            return 2005;
        impl_->handoff_ready = false;
        previous = impl_->snapshot;
        previous_started = impl_->started;
        impl_->snapshot = {};
        impl_->probe_requested = impl_->probe_admitted = false;
        impl_->Init();
    }
    try {
        impl_->Launch();
    } catch (...) {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->snapshot = previous;
        impl_->started = previous_started;
        impl_->handoff_ready = true;
        return 1000;  // Old owner is still cancellable; no scan was launched.
    }
    return 0;
}
bool Discovery::TakeTransport(const Km3LiftConfig& c, SharedIsolatedChannels* out) {
    if (!out || !HandoffReady())
        return false;
    if (impl_->worker.joinable())
        impl_->worker.join();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto& t = impl_->config.transport;
    if (impl_->cancel || impl_->transferred || c.mock != t.mock || c.device_type != t.device_type ||
        c.channel_a != t.channel_a || c.channel_b != t.channel_b ||
        std::strcmp(c.serial, t.serial) || std::strcmp(c.helper_path, t.helper_path) ||
        std::strcmp(c.ownership_directory, t.ownership_directory) || LiftTargetKey(c) != impl_->key)
        return false;
    if (!impl_->RecordLifecycle("Handoff", "Returned", -1, 0))
        return false;
    *out = std::move(impl_->transport);
    impl_->handoff_ready = false;
    impl_->transferred = true;
    return true;
}
int Discovery::Poll(Km3LiftDiscoverySnapshot* out) {
    if (!out || out->size != sizeof(*out) || out->abi_version != KM3_LIFT_DISCOVERY_ABI)
        return 1001;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    *out = impl_->snapshot;
    out->elapsed_ms = (MonotonicUs() - impl_->started) / 1000;
    return 0;
}
int Discovery::ConfirmP65(std::uint32_t confirmations) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (confirmations != 2 || impl_->auto_fd || impl_->cancel || impl_->probe_admitted ||
        impl_->snapshot.phase != KM3_LIFT_DISCOVERY_NEEDS_LOAD_SUPPORT_CONFIRMATION)
        return 2005;
    impl_->probe_admitted = impl_->probe_requested = true;
    impl_->wake.notify_all();
    return 0;
}
int Discovery::Cancel() {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->handoff_ready && !impl_->transferred) {
            impl_->cancel = true;
            impl_->wake.notify_all();
            return impl_->in_flight ? 2002 : 0;
        }
    }
    return Close();
}
int Discovery::Close() {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    if (impl_->snapshot.resources_closed)
        return 0;
    impl_->cancel = true;
    impl_->wake.notify_all();
    if (impl_->transferred) {
        impl_->snapshot.resources_closed = 1;  // No resource remains in this scanner.
        impl_->snapshot.phase = KM3_LIFT_DISCOVERY_CANCELLED;
        return 0;
    }
    if (impl_->handoff_ready) {
        impl_->handoff_ready = false;
        const int previous_error = impl_->snapshot.error;
        lock.unlock();
        if (impl_->worker.joinable())
            impl_->worker.join();
        try {
            if (impl_->hooks && impl_->hooks->before_thread_start)
                impl_->hooks->before_thread_start();
            impl_->worker = std::thread([p = impl_.get(), previous_error] {
                int error = previous_error;
                for (unsigned i = 0; i < p->transport.channels.size(); ++i) {
                    auto& channel = p->transport.channels[i];
                    if (channel && channel->IsOpen()) {
                        const auto began = MonotonicUs();
                        p->RecordLifecycle("Close", "Attempt", i, 0);
                        const auto result = channel->Close();
                        if (!result && !error)
                            error = static_cast<int>(result.code());
                        p->RecordLifecycle("Close", "Returned", i, static_cast<int>(result.code()),
                                           began);
                    }
                }
                p->transport.channels = {};
                p->RecordLifecycle("ResourcesClosed", "Returned", -1, error);
                std::lock_guard<std::mutex> guard(p->mutex);
                p->snapshot.error = error;
                p->snapshot.resources_closed = 1;
                p->snapshot.phase = KM3_LIFT_DISCOVERY_CANCELLED;
            });
        } catch (...) {
            lock.lock();
            impl_->handoff_ready = true;  // Restore close admission, never fake closure.
            impl_->snapshot.error = 1000;
            impl_->snapshot.phase = KM3_LIFT_DISCOVERY_ERROR;
            return 1000;
        }
        return 2002;
    }
    return 2002;
}
}  // namespace km3::lift_bench

extern "C" {
uint32_t km3_lift_transport_handoff_abi_version(void) {
    return KM3_LIFT_TRANSPORT_HANDOFF_ABI;
}
void* km3_lift_discovery_create_handoff(const Km3LiftDiscoveryConfig* c) {
    try {
        if (!km3::lift_bench::Discovery::Valid(c))
            return nullptr;
        return std::make_unique<km3::lift_bench::Discovery>(*c, true, true).release();
    } catch (...) {
        return nullptr;
    }
}
int km3_lift_discovery_handoff_ready(void* h) {
    try {
        return h && static_cast<km3::lift_bench::Discovery*>(h)->HandoffReady() ? 1 : 0;
    } catch (...) {
        return 0;
    }
}
int km3_lift_discovery_restart(void* h) {
    try {
        return h ? static_cast<km3::lift_bench::Discovery*>(h)->Restart() : 1001;
    } catch (...) {
        return 1000;
    }
}
void* km3_lift_discovery_create(const Km3LiftDiscoveryConfig* c) {
    try {
        if (!km3::lift_bench::Discovery::Valid(c))
            return nullptr;
        return std::make_unique<km3::lift_bench::Discovery>(*c).release();
    } catch (...) {
        return nullptr;
    }
}
void* km3_lift_discovery_create_auto_fd(const Km3LiftDiscoveryConfig* c) {
    try {
        if (!km3::lift_bench::Discovery::Valid(c))
            return nullptr;
        return std::make_unique<km3::lift_bench::Discovery>(*c, true).release();
    } catch (...) {
        return nullptr;
    }
}
int km3_lift_discovery_poll(void* h, Km3LiftDiscoverySnapshot* out) {
    try {
        return h ? static_cast<km3::lift_bench::Discovery*>(h)->Poll(out) : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_discovery_confirm_p65(void* h, uint32_t confirmations) {
    try {
        return h ? static_cast<km3::lift_bench::Discovery*>(h)->ConfirmP65(confirmations) : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_discovery_cancel(void* h) {
    try {
        return h ? static_cast<km3::lift_bench::Discovery*>(h)->Cancel() : 1001;
    } catch (...) {
        return 1000;
    }
}
int km3_lift_discovery_close(void* h) {
    try {
        return h ? static_cast<km3::lift_bench::Discovery*>(h)->Close() : 1001;
    } catch (...) {
        return 1000;
    }
}
void km3_lift_discovery_destroy(void* h) {
    try {
        std::unique_ptr<km3::lift_bench::Discovery> cleanup(
            static_cast<km3::lift_bench::Discovery*>(h));
    } catch (...) {
    }
}
}
