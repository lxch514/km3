#include "multi_mock_can.hpp"
#include "multi_runtime.hpp"
#include "p65max_s_protocol.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <km3/canopen.hpp>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>

using namespace km3;
using namespace km3::lift_bench;
namespace {
bool Wait(const std::function<bool()>& predicate, std::uint64_t budget = 3000000) {
    const auto until = MonotonicUs() + budget;
    do {
        if (predicate())
            return true;
        SleepUntilMonotonic(MonotonicUs() + 1000);
    } while (MonotonicUs() < until);
    return predicate();
}
Km3LiftMultiMemberSnapshot MemberState(void* h, unsigned model, unsigned id) {
    Km3LiftMultiMemberSnapshot s{};
    s.size = sizeof(s);
    s.abi_version = KM3_LIFT_MULTI_ABI;
    if (km3_lift_multi_member_snapshot(h, model, id, &s))
        s.state.error = 1001;
    return s;
}
Km3LiftMultiGroupSnapshot GroupState(void* h, unsigned model) {
    Km3LiftMultiGroupSnapshot s{};
    s.size = sizeof(s);
    s.abi_version = KM3_LIFT_MULTI_ABI;
    if (km3_lift_multi_group_snapshot(h, model, &s))
        s.error = 1001;
    return s;
}
Km3LiftMultiEffectiveConfig Effective(void* h, unsigned model, unsigned id) {
    Km3LiftMultiEffectiveConfig c{};
    c.size = sizeof(c);
    c.abi_version = KM3_LIFT_MULTI_ABI;
    km3_lift_multi_effective_config(h, model, id, &c);
    return c;
}
class ScriptedCan final : public ICanDevice {
public:
    ScriptedCan(bool fd, const std::vector<uint8_t>& ids) : peer_(fd, ids), fd_(fd) {
        peer_.Silent(fd);
    }
    const std::string& LogicalName() const noexcept override { return peer_.LogicalName(); }
    CanBackend Backend() const noexcept override { return peer_.Backend(); }
    CanCapabilities Capabilities() const override { return peer_.Capabilities(); }
    Status Open() noexcept override { return peer_.Open(); }
    Status Close() noexcept override {
        ++close_count;
        ++*external_close_count;
        close_entered = true;
        const auto until = MonotonicUs() + 3000000;
        while (close_block && MonotonicUs() < until) SleepUntilMonotonic(MonotonicUs() + 1000);
        auto result = peer_.Close();
        return close_error ? Status(ErrorCode::EDeviceError) : result;
    }
    bool IsOpen() const noexcept override { return peer_.IsOpen(); }
    DeviceStatus StatusOf() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return peer_.Stats(); }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& f) noexcept override {
        // Delay the long preflight/profile/feedback work, isolating group
        // scheduling from MoveTo's separate 50ms control-word ACK budget.
        if (!fd_ && a_send_delay_us.load() &&
            !((f.data[1] == 0x40 || f.data[1] == 0x41) && f.data[2] == 0x60))
            SleepUntilMonotonic(MonotonicUs() + a_send_delay_us.load());
        if (fd_ && clear_fault_on_fc) {
            for (unsigned id = 1; id <= 6; ++id)
                if (f.data[2 + 10 * (id - 1)] == 0xFF && f.data[11 + 10 * (id - 1)] == 0xFC)
                    fault_mask.fetch_and(~(1u << id));
        }
        const unsigned index = f.data[1] | (unsigned(f.data[2]) << 8);
        if (!fd_ && index >= 0x6081 && index <= 0x6084 && a_profile_sdo_delay_us.load())
            SleepUntilMonotonic(MonotonicUs() + a_profile_sdo_delay_us.load());
        if (!fd_ && index == 0x6040 && f.data[0] != 0x40 && f.data[4] == 31)
            a_start_seen_ = true;
        // Native Execute does not read calibration again after its PP start
        // handshake. Inject on the first maintenance Poll, never at review.
        if (!fd_ && a_start_seen_ && index == 0x608f) {
            const auto injection = a_startup_injection.exchange(0);
            if (injection == 1)
                drop_mask.fetch_or(uint64_t{1} << 2);
            if (injection == 2) {
                a_true_fault = true;
                alarm_node = 2;
            }
        }
        if (!fd_ && f.data[0] != 0x40 && index == 0x6081 && delay_execute.exchange(false)) {
            execute_entered = true;
            SleepUntilMonotonic(MonotonicUs() + 30000);
        }
        if (!fd_ && a_zero_noise_before_trigger && index == 0x6040 && f.data[0] != 0x40 &&
            f.data[4] == 31)
            a_position_span = 0;
        constexpr std::array<uint8_t, 10> neutral{0, 0x80, 0, 0x80, 0, 0, 0, 0, 0, 0x80};
        for (unsigned id = 1; id <= (fd_ ? 6u : 127u); ++id) {
            const bool silent_neutral =
                fd_ && (neutral_silent_mask.load() & (1u << id)) &&
                std::equal(neutral.begin(), neutral.end(), f.data.begin() + 2 + 10 * (id - 1));
            peer_.DropReplies(id, silent_neutral ||
                                      (drop_mask.load() & (uint64_t{1} << (id % 64))) != 0);
        }
        if (fail_before_peer.exchange(false)) {
            std::lock_guard<std::mutex> lock(mutex_);
            sent_.push_back(f);
            return Status(ErrorCode::EDeviceError);
        }
        if (fd_ && reset_danger.load()) {
            const unsigned id = 6;
            const auto* slot = f.data.data() + 2 + 10 * (id - 1);
            if (slot[0] == 0xff && slot[9] == 0xfc)
                recovery_fc_seen_ = true;
            else if (recovery_fc_seen_ && slot[0] != 0xff)
                first_recovery_hold_ =
                    static_cast<std::uint16_t>(f.data[0] | (std::uint16_t(f.data[1]) << 8));
        }
        if (!fd_ && index == 0x6040 && f.data[0] != 0x40 && f.data[4] == 31)
            a_zero_edge_seen_ = true;
        if (!fd_ && a_zero_edge_seen_ && index == 0x6060 && f.data[0] != 0x40 && f.data[4] == 1)
            a_zero_restore_seen_ = true;
        const auto result = peer_.Send(f);
        if (!fd_ && f.id == 0x600u + a_paused_warning_node.load() && index == 0x6040 &&
            f.data[0] != 0x40 && f.data[4] == 128) {
            a_paused_warning_current = false;
            a_paused_warning_history = false;
        }
        if (!fd_ && a_field_reset_mode && f.data[0] != 0x40 && index == 0x6040) {
            if (f.data[4] == 128)
                a_field_reset_edge_ = true;
            if (a_field_reset_edge_ && f.data[4] == 0)
                a_field_reset_mode = 2;
        }
        if (throw_on_index.load() == index && !fd_) {
            throw_on_index = 0;
            throw_receive = true;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            sent_.push_back(f);
        }
        if (fail_next.exchange(false) ||
            (!fd_ && f.id == 0x600u + fail_start_node.load() && f.data[0] != 0x40 &&
             index == 0x6040 && (f.data[4] == 31 || f.data[4] == 0x3f)))
            return Status(ErrorCode::EDeviceError);
        return result;
    }
    Result<CanFrame> Receive(int timeout) override {
        if (inject_unknown.exchange(false)) {
            CanFrame frame;
            frame.id = 1;
            frame.fd = true;
            frame.dlc = 12;
            frame.data[3] = frame.data[5] = frame.data[7] = 0x80;
            return Result<CanFrame>::Ok(frame);
        }
        if (inject_known.exchange(false)) {
            CanFrame frame;
            frame.id = 6;
            frame.fd = true;
            frame.dlc = 12;
            frame.data[3] = frame.data[5] = frame.data[7] = 0x80;
            return Result<CanFrame>::Ok(frame);
        }
        if (throw_receive.exchange(false))
            throw std::runtime_error("本地接收异常注入");
        if (pause_receive)
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        auto received =
            deferred_reply_ ? Result<CanFrame>::Ok(*deferred_reply_) : peer_.Receive(timeout);
        if (deferred_reply_)
            deferred_reply_.reset();
        if (received && fd_ && reset_danger.load() && first_recovery_hold_ &&
            (received.value().data[0] | (unsigned(received.value().data[1]) << 8)) ==
                first_recovery_hold_) {
            deferred_reply_ = received.value();
            auto unsafe = received.value();
            unsafe.data[0] = unsafe.data[1] = 0;
            if (reset_danger == 1)
                unsafe.data[9] |= 2;
            else
                unsafe.data[9] &= ~1u;
            reset_danger = 0;
            recovery_fc_seen_ = false;
            first_recovery_hold_ = 0;
            return Result<CanFrame>::Ok(unsafe);
        }
        if (received && !fd_ && a_paused_warning_node.load() &&
            received.value().id == 0x580u + a_paused_warning_node.load() &&
            received.value().data[0] != 0x60) {
            auto frame = received.value();
            const auto index = frame.data[1] | (unsigned(frame.data[2]) << 8);
            if (index == 0x6041) {
                if (a_paused_warning_current)
                    frame.data[4] |= 0x80;
                else
                    frame.data[4] &= ~0x80;
            }
            if (index == 0x1001)
                frame.data[4] = 0;
            if (index == 0x603f)
                canopen::Encode32(frame.data.data() + 4,
                                  a_paused_warning_history ? a_paused_warning_code.load() : 0);
            received = Result<CanFrame>::Ok(frame);
        }
        if (received && !fd_ && a_external_disabled_node.load() &&
            received.value().id == 0x580u + a_external_disabled_node.load() &&
            received.value().data[0] != 0x60 && received.value().data[1] == 0x41 &&
            received.value().data[2] == 0x60) {
            auto frame = received.value();
            frame.data[4] = 0x40;
            frame.data[5] = 2;
            received = Result<CanFrame>::Ok(frame);
        }
        if (received && !fd_ && a_no_motion_node.load() &&
            received.value().id == 0x580u + a_no_motion_node.load() &&
            received.value().data[0] != 0x60) {
            auto frame = received.value();
            const auto index = frame.data[1] | (unsigned(frame.data[2]) << 8);
            if (index == 0x6064 || index == 0x606c)
                canopen::Encode32(frame.data.data() + 4, 0);
            if (index == 0x6041) {
                frame.data[4] |= 0x80;
                frame.data[5] |= 4;
            }
            if (index == 0x1001)
                frame.data[4] = 0;
            if (index == 0x603f) {
                frame.data[4] = 0x12;
                frame.data[5] = 0x23;
            }
            received = Result<CanFrame>::Ok(frame);
        }
        if (received && !fd_ && alarm_node.load() &&
            received.value().id == 0x580u + alarm_node.load() && received.value().data[0] != 0x60) {
            auto frame = received.value();
            const auto index = frame.data[1] | (unsigned(frame.data[2]) << 8);
            if (index == 0x6041) {
                if (a_true_fault) {
                    frame.data[4] = 8;
                    frame.data[5] = 0;
                } else
                    frame.data[4] |= 0x80;
            }
            if (index == 0x1001)
                frame.data[4] = 1;
            if (index == 0x603f) {
                frame.data[4] = 0x12;
                frame.data[5] = 0x23;
            }
            received = Result<CanFrame>::Ok(frame);
        }
        if (received && fd_ && (fault_mask.load() & (1u << received.value().id))) {
            auto frame = received.value();
            frame.data[9] |= 2;
            received = Result<CanFrame>::Ok(frame);
        }
        if (received && !fd_ && a_position_span && received.value().id == 0x581 &&
            received.value().data[0] != 0x60 && received.value().data[1] == 0x64 &&
            received.value().data[2] == 0x60) {
            auto frame = received.value();
            a_position_high_ = !a_position_high_;
            canopen::Encode32(frame.data.data() + 4,
                              1000 + (a_position_high_ ? a_position_span.load() : 0));
            received = Result<CanFrame>::Ok(frame);
        }
        if (received && !fd_ && a_zero_final_offset && a_zero_restore_seen_ &&
            received.value().id == 0x581 && received.value().data[0] != 0x60 &&
            received.value().data[1] == 0x64 && received.value().data[2] == 0x60) {
            auto frame = received.value();
            canopen::Encode32(frame.data.data() + 4,
                              static_cast<std::uint32_t>(a_zero_final_offset.load()));
            received = Result<CanFrame>::Ok(frame);
        }
        if (received && !fd_ && a_field_reset_mode && received.value().id == 0x581 &&
            received.value().data[0] != 0x60) {
            auto frame = received.value();
            const auto index = frame.data[1] | (unsigned(frame.data[2]) << 8);
            const bool reset_done = a_field_reset_mode == 2;
            if (index == 0x6041) {
                frame.data[4] = reset_done ? 0x60 : 0xe0;
                frame.data[5] = 2;
            }
            if (index == 0x1001)
                frame.data[4] = 17;  // Actual read-only retained register, never a download.
            if (index == 0x603f) {
                frame.data[4] = reset_done && !a_field_keep_history ? 0 : 0x12;
                frame.data[5] = reset_done && !a_field_keep_history ? 0 : 0x23;
            }
            received = Result<CanFrame>::Ok(frame);
        }
        if (fd_ && received && feedback_velocity_code) {
            auto frame = received.value();
            const auto code = feedback_velocity_code.load();
            frame.data[4] = code & 255;
            frame.data[5] = code >> 8;
            received = Result<CanFrame>::Ok(frame);
        }
        if (freeze_feedback_position && fd_ && received) {
            auto frame = received.value();
            frame.data[2] = 0;
            frame.data[3] = 0x80;
            return Result<CanFrame>::Ok(frame);
        }
        return received;
    }
    std::vector<CanFrame> Frames() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return sent_;
    }
    void Inject(const CanFrame& f) { peer_.Inject(f); }  // before ownership starts only
    std::atomic<bool> fail_next{false}, delay_execute{false}, execute_entered{false},
        fail_before_peer{false};
    std::atomic<bool> close_block{false}, close_entered{false}, close_error{false};
    std::atomic<bool> pause_receive{false}, throw_receive{false}, inject_unknown{false},
        inject_known{false}, freeze_feedback_position{false};
    std::atomic<unsigned> feedback_velocity_code{0};
    std::atomic<unsigned> throw_on_index{0}, fail_start_node{0}, close_count{0};
    std::atomic<std::uint64_t> drop_mask{0};
    std::atomic<unsigned> fault_mask{0}, neutral_silent_mask{0};
    std::atomic<bool> clear_fault_on_fc{false};
    std::atomic<unsigned> reset_danger{0}, alarm_node{0};
    std::atomic<bool> a_true_fault{false};
    std::atomic<unsigned> a_no_motion_node{0}, a_external_disabled_node{0};
    std::atomic<unsigned> a_paused_warning_node{0}, a_paused_warning_code{0x2312};
    std::atomic<bool> a_paused_warning_current{false}, a_paused_warning_history{false};
    // Per-SDO turnaround, enabled after review in startup scheduling tests.
    std::atomic<unsigned> a_send_delay_us{0};
    std::atomic<unsigned> a_profile_sdo_delay_us{0};
    std::atomic<unsigned> a_startup_injection{0};
    std::atomic<unsigned> a_field_reset_mode{0};
    std::atomic<bool> a_field_keep_history{false};
    std::atomic<unsigned> a_position_span{0};
    std::atomic<bool> a_zero_noise_before_trigger{false};
    std::atomic<std::int32_t> a_zero_final_offset{0};
    std::shared_ptr<std::atomic<unsigned>> external_close_count =
        std::make_shared<std::atomic<unsigned>>(0);

private:
    bool a_start_seen_ = false;
    bool a_position_high_ = false;
    bool a_zero_edge_seen_ = false, a_zero_restore_seen_ = false;
    bool a_field_reset_edge_ = false;
    bool recovery_fc_seen_ = false;
    std::uint16_t first_recovery_hold_ = 0;
    std::optional<CanFrame> deferred_reply_;
    MultiMockCan peer_;
    bool fd_;
    mutable std::mutex mutex_;
    std::vector<CanFrame> sent_;
};
struct Fixture {
    Km3LiftMultiConfig config{};
    void* handle = nullptr;
    ScriptedCan* a = nullptr;
    ScriptedCan* b = nullptr;
    std::string directory;
    bool force_test_cleanup = false;
    Fixture(unsigned na, unsigned nb, bool injection = false,
            std::shared_ptr<MultiRuntimeTestHooks> hooks = {},
            const std::vector<uint8_t>& configured_b_ids = {},
            const std::vector<uint8_t>& configured_a_ids = {}, uint32_t arrival_timeout_ms = 30000,
            const Km3LiftMultiInitialOptions* initial = nullptr, bool b_debug = false) {
        char path[] = "/tmp/km3-multi-runtime-XXXXXX";
        directory = mkdtemp(path);
        if (const char* evidence = std::getenv("KM3_LIFT_MULTI_RUNTIME_EVIDENCE")) {
            const auto name = std::filesystem::path(directory).filename();
            std::filesystem::remove(directory);
            directory = (std::filesystem::path(evidence) / name).string();
            std::filesystem::create_directories(directory);
        }
        config.size = sizeof(config);
        config.abi_version = KM3_LIFT_MULTI_ABI;
        config.a_count = na;
        config.b_count = nb;
        auto& t = config.transport;
        t.size = sizeof(t);
        t.abi_version = KM3_LIFT_BENCH_ABI;
        t.mock = 1;
        t.device_type = 41;
        t.channel_a = 1;
        t.channel_b = 0;
        t.kp = 3;
        t.kd = 1;
        t.max_speed_rad_s = .1;
        t.torque_limit_nm = 2.1;
        std::strncpy(t.serial, ("OFFLINE-" + directory.substr(directory.size() - 6)).c_str(),
                     sizeof(t.serial) - 1);
        std::strncpy(t.log_dir, directory.c_str(), sizeof(t.log_dir) - 1);
        std::vector<uint8_t> aids, bids;
        for (unsigned i = 0; i < na; ++i) {
            // Nonconsecutive IDs ensure runtime never infers node from array index.
            config.a[i] = {configured_a_ids.empty() ? i * 3 + 2 : configured_a_ids.at(i), 0, 4. + i,
                           -10., 10.};
            aids.push_back(config.a[i].id);
        }
        for (unsigned i = 0; i < nb; ++i) {
            config.b[i] = {configured_b_ids.empty() ? 6 - i : configured_b_ids.at(i), 0, 1., -90.,
                           90.};
            config.powered_b_mask |= 1u << (config.b[i].id - 1);
            bids.push_back(config.b[i].id);
        }
        if (injection) {
            SharedIsolatedChannels channels;
            if (na) {
                auto bus = std::make_unique<ScriptedCan>(false, aids);
                a = bus.get();
                channels.channels[0] = std::move(bus);
            }
            if (nb) {
                auto bus = std::make_unique<ScriptedCan>(true, bids);
                b = bus.get();
                channels.channels[1] = std::move(bus);
            }
            if (initial || b_debug)
                handle = CreateMultiRuntimeForTestWithInitial(config, std::move(channels),
                                                              std::move(hooks), arrival_timeout_ms,
                                                              initial, b_debug);
            else
                handle = CreateMultiRuntimeForTest(config, std::move(channels), std::move(hooks),
                                                   arrival_timeout_ms);
        } else
            handle = km3_lift_multi_create_native_position(&config, arrival_timeout_ms);
    }
    ~Fixture() {
        if (!handle)
            return;
        if (force_test_cleanup) {
            const bool destroyed = DestroyMultiRuntimeForTest(handle);
            if (!destroyed)
                std::fprintf(stderr, "offline cleanup rejected\n");
            if (destroyed && !std::getenv("KM3_LIFT_MULTI_RUNTIME_EVIDENCE"))
                std::filesystem::remove_all(directory);
            return;
        }
        (void)km3_lift_multi_stop_all(handle);
        Wait([&] {
            return !GroupState(handle, 0).execute_active && !GroupState(handle, 1).execute_active;
        });
        for (unsigned model = 0; model < 2; ++model) {
            const auto count = model ? config.b_count : config.a_count;
            for (unsigned i = 0; i < count; ++i) {
                const auto id = model ? config.b[i].id : config.a[i].id;
                uint64_t baseline = 0, seq = 0;
                int32_t result = 0;
                km3_lift_multi_action_result(handle, model, id, 3, &baseline, &result);
                const bool accepted =
                    Wait([&] { return km3_lift_multi_request(handle, model, id, 3, 0, 0, 2) == 0; },
                         200000);
                if (accepted)
                    Wait(
                        [&] {
                            km3_lift_multi_action_result(handle, model, id, 3, &seq, &result);
                            return seq > baseline;
                        },
                        200000);
                Wait([&] { return !MemberState(handle, model, id).motion.host_action_active; },
                     200000);
            }
        }
        (void)km3_lift_multi_close(handle);
        const bool closed = Wait([&] {
            const auto rc = km3_lift_multi_close(handle);
            return rc == 0 || km3_lift_multi_release_unknown(handle, 2) == 0;
        });
        if (!closed)
            std::fprintf(stderr, "fixture close failed %s\n", directory.c_str());
        km3_lift_multi_destroy(handle);
        if (closed && !std::getenv("KM3_LIFT_MULTI_RUNTIME_EVIDENCE"))
            std::filesystem::remove_all(directory);
    }
    bool ReadyA() {
        return Wait([&] {
            for (unsigned i = 0; i < config.a_count; ++i)
                if (!MemberState(handle, 0, config.a[i].id).state.fresh)
                    return false;
            return true;
        });
    }
    bool Action(unsigned model, unsigned id, unsigned action, double value = 0, double speed = 0,
                unsigned confirmations = 0, int expected = 0) {
        uint64_t baseline = 0, seq = 0;
        int32_t result = 0;
        km3_lift_multi_action_result(handle, model, id, action, &baseline, &result);
        if (!Wait([&] {
                return km3_lift_multi_request(handle, model, id, action, value, speed,
                                              confirmations) == 0;
            }))
            return false;
        if (!Wait([&] {
                km3_lift_multi_action_result(handle, model, id, action, &seq, &result);
                return seq > baseline;
            }))
            return false;
        if (result != expected)
            std::fprintf(stderr, "action model%u id%u action%u result%d expected%d\n", model, id,
                         action, result, expected);
        return result == expected;
    }
    bool Acquire(uint64_t ticket = 1) {
        if (km3_lift_multi_acquire_p65_disabled(handle, ticket, 2))
            return false;
        if (!Wait([&] {
                auto s = GroupState(handle, 1);
                return s.completed_ticket == ticket && !s.execute_active;
            }))
            return false;
        const auto g = GroupState(handle, 1);
        if (g.error)
            std::fprintf(stderr, "acquire error%d\n", g.error);
        return g.error == 0;
    }
    bool EnableAll(unsigned model) {
        const auto count = model ? config.b_count : config.a_count;
        for (unsigned i = 0; i < count; ++i) {
            const auto id = model ? config.b[i].id : config.a[i].id;
            if (!Action(model, id, 11) || !Action(model, id, 1))
                return false;
            if (!Wait([&] {
                    auto s = MemberState(handle, model, id);
                    return s.state.enabled && s.state.fresh && !s.state.busy;
                }))
                return false;
        }
        return true;
    }
    Km3LiftMultiReviewRequest ReviewRequest(unsigned model, uint64_t ticket, double target = .01,
                                            double speed = 1.) const {
        Km3LiftMultiReviewRequest r{};
        r.size = sizeof(r);
        r.abi_version = KM3_LIFT_MULTI_ABI;
        r.model = model;
        r.ticket = ticket;
        r.count = model ? config.b_count : config.a_count;
        for (unsigned i = 0; i < r.count; ++i)
            r.targets[i] = {model ? config.b[i].id : config.a[i].id, 0, target, speed};
        return r;
    }
    bool ReviewReady(const Km3LiftMultiReviewRequest& r) {
        int admission = 2002;
        if (!Wait([&] {
                admission = km3_lift_multi_review(handle, &r);
                return admission != 2002;
            }) ||
            admission)
            return false;
        if (!Wait([&] { return GroupState(handle, r.model).completed_ticket == r.ticket; }))
            return false;
        const auto g = GroupState(handle, r.model);
        if (!g.review_ready)
            std::fprintf(stderr, "review model%u error%d\n", r.model, g.error);
        return g.review_ready;
    }
};
unsigned CountStarts(const std::vector<CanFrame>& frames, unsigned node) {
    unsigned result = 0;
    for (const auto& f : frames)
        if (f.id == 0x600 + node && f.data[0] != 0x40 && f.data[1] == 0x40 && f.data[2] == 0x60 &&
            (f.data[4] == 31 || f.data[4] == 0x3f))
            ++result;
    return result;
}
unsigned CountSpecial(const std::vector<CanFrame>& frames, unsigned joint, unsigned opcode) {
    unsigned result = 0;
    for (const auto& f : frames)
        if (f.fd && f.dlc == 64) {
            const auto* p = f.data.data() + 2 + 10 * (joint - 1);
            if (p[0] == 255 && p[1] == 255 && p[8] == 255 && p[9] == opcode)
                ++result;
        }
    return result;
}
}  // namespace
KM3_TEST(multi_rejects_empty_duplicate_ids_bad_powered_set_and_bad_abi) {
    Fixture f(1, 1);
    KM3_REQUIRE(f.handle);
    auto c = f.config;
    c.a_count = c.b_count = 0;
    c.powered_b_mask = 0;
    KM3_CHECK(!km3_lift_multi_create(&c));
    c = f.config;
    c.a_count = 2;
    c.a[1] = c.a[0];
    KM3_CHECK(!km3_lift_multi_create(&c));
    c = f.config;
    c.powered_b_mask = 0;
    KM3_CHECK(!km3_lift_multi_create(&c));
    auto s = MemberState(f.handle, 0, 2);
    s.size--;
    const auto old = s;
    KM3_CHECK_EQ(km3_lift_multi_member_snapshot(f.handle, 0, 2, &s), 1001);
    KM3_CHECK(std::memcmp(&s, &old, sizeof(s)) == 0);
    KM3_CHECK_EQ(km3_lift_multi_abi_version(), 1u);
    KM3_CHECK(!DestroyMultiRuntimeForTest(f.handle));
    KM3_CHECK_EQ(MemberState(f.handle, 0, 2).id, 2u);
}
void ExplicitMmGroup(unsigned members) {
    Fixture f(members, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.Action(0, 5, 9, 8.));
    KM3_REQUIRE(f.EnableAll(0));
    // Action completion may precede the owner releasing its busy tail; preserve
    // the production gate and retry only explicit transient busy admission.
    const auto admit = [&](const Km3LiftMultiReviewRequest& request) {
        int result = 2002;
        return Wait([&] {
                   result = km3_lift_multi_review_linear_mm_s(f.handle, &request);
                   return result != 2002;
               }) &&
               result == 0;
    };
    auto r = f.ReviewRequest(0, 800, .02, 1.);
    r.targets[1].relative = 1;
    const auto before = f.a->Frames();
    KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(nullptr, &r), 1001);
    KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(f.handle, nullptr), 1001);
    auto invalid = r;
    invalid.model = 1;
    KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(f.handle, &invalid), 1001);
    invalid = r;
    invalid.abi_version = 2;
    KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(f.handle, &invalid), 1001);
    invalid = r;
    invalid.size--;
    KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(f.handle, &invalid), 1001);
    for (double speed : {0., -1., std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::quiet_NaN()}) {
        invalid = r;
        invalid.targets[1].speed = speed;
        KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(f.handle, &invalid), 1001);
    }
    invalid = r;
    invalid.targets[0].value = std::numeric_limits<double>::quiet_NaN();
    KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(f.handle, &invalid), 1001);
    const auto after = f.a->Frames();
    auto writes = [](const std::vector<CanFrame>& frames) {
        return std::count_if(frames.begin(), frames.end(),
                             [](const auto& f) { return f.id >= 0x600 && f.data[0] != 0x40; });
    };
    KM3_CHECK_EQ(writes(before), writes(after));
    KM3_REQUIRE(admit(r));
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 0).completed_ticket == r.ticket; }));
    KM3_REQUIRE(GroupState(f.handle, 0).review_ready);
    for (unsigned i = 0; i < r.count; ++i) {
        const auto s = MemberState(f.handle, 0, r.targets[i].id).state;
        KM3_CHECK_EQ(s.review_input_speed, 1.);
        KM3_CHECK_EQ(s.review_speed, 1.);
    }
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, r.ticket) == 0);
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 0).execute_active; }));
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 0);
    const auto frames = f.a->Frames();
    for (unsigned i = 0; i < r.count; ++i) {
        const auto id = r.targets[i].id;
        std::uint32_t wire_speed = 0;
        for (const auto& frame : frames)
            if (frame.id == 0x600 + id && frame.data[0] != 0x40 && frame.data[1] == 0x81 &&
                frame.data[2] == 0x60)
                std::memcpy(&wire_speed, frame.data.data() + 4, sizeof(wire_speed));
        const auto expected =
            static_cast<unsigned>(std::llround(131072. / Effective(f.handle, 0, id).scale));
        KM3_CHECK_EQ(wire_speed, expected);
    }
    for (unsigned i = 0; i < r.count; ++i) {
        std::ifstream input(f.directory + "/A/id-" + std::to_string(r.targets[i].id) +
                            "/operations.jsonl");
        std::string line;
        bool saw_execute = false;
        while (std::getline(input, line))
            if (line.find("\"action\":101,") != std::string::npos) {
                KM3_CHECK(line.find("\"request_speed_unit\":\"not_applicable\"") !=
                          std::string::npos);
                KM3_CHECK(line.find("\"review_input_speed_unit\":\"mm/s\"") != std::string::npos);
                saw_execute = true;
            }
        KM3_CHECK(saw_execute);
    }
    KM3_CHECK(km3_lift_multi_execute(f.handle, 0, r.ticket) != 0);
    KM3_CHECK(km3_lift_multi_review_linear_mm_s(f.handle, &r) != 0);
    r.ticket++;
    KM3_REQUIRE(admit(r));
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 0).review_ready; }));
    KM3_REQUIRE(f.Action(0, 2, 9, 8.));
    KM3_CHECK(!GroupState(f.handle, 0).review_ready);
    KM3_CHECK(km3_lift_multi_execute(f.handle, 0, r.ticket) != 0);
    r.ticket++;
    r.targets[0].speed = 1000.;
    KM3_REQUIRE(admit(r));
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 0).completed_ticket == r.ticket; }));
    KM3_CHECK(!GroupState(f.handle, 0).review_ready);
    KM3_CHECK(GroupState(f.handle, 0).error != 0);
}
KM3_TEST(explicit_mm_s_pair_and_group_preserve_speed_across_live_scales) {
    ExplicitMmGroup(2);
    ExplicitMmGroup(3);
}
KM3_TEST(eight_a_independent_config_range_rpm_group_and_action_results) {
    Fixture f(8, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    for (unsigned i = 0; i < 8; ++i)
        KM3_CHECK_EQ(Effective(f.handle, 0, f.config.a[i].id).scale, 4. + i);
    KM3_REQUIRE(f.Action(0, 2, 9, 8.));
    KM3_CHECK_EQ(Effective(f.handle, 0, 2).scale, 8.);
    uint64_t baseline = 0, seq = 0;
    int32_t result = 0;
    km3_lift_multi_action_result(f.handle, 0, 2, 16, &baseline, &result);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_set_range(f.handle, 0, 2, -2., 2.) == 0; }));
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 0, 2, 16, &seq, &result);
        return seq > baseline;
    }));
    KM3_CHECK_EQ(result, 0);
    KM3_CHECK_EQ(Effective(f.handle, 0, 2).minimum, -2.);
    KM3_CHECK_EQ(Effective(f.handle, 0, 5).minimum, -10.);
    KM3_REQUIRE(f.EnableAll(0));
    auto review = f.ReviewRequest(0, 10, .02, 6.);
    const auto before = f.a->Frames();
    KM3_REQUIRE(f.ReviewReady(review));
    const auto after = f.a->Frames();
    for (const auto& member : f.config.a)
        KM3_CHECK_EQ(CountStarts(before, member.id), CountStarts(after, member.id));
    const auto s = MemberState(f.handle, 0, 2);
    KM3_CHECK(std::abs(s.state.review_speed - .8) < 1e-9);  // 6rpm * live 8mm/rev / 60
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, 10) == 0);
    KM3_CHECK(km3_lift_multi_execute(f.handle, 0, 10) != 0);
    KM3_REQUIRE(Wait([&] {
        const auto g = GroupState(f.handle, 0);
        return g.completed_ticket == 10 && !g.execute_active;
    }));
    auto g = GroupState(f.handle, 0);
    KM3_CHECK_EQ(g.error, 0);
    KM3_CHECK(g.first_start_tx_us > 0);
    KM3_CHECK(g.last_start_tx_us >= g.first_start_tx_us);
    for (unsigned i = 0; i < 8; ++i) {
        const auto m = MemberState(f.handle, 0, f.config.a[i].id);
        KM3_CHECK_EQ(m.phase, 2u);
        KM3_CHECK(m.admitted);
        KM3_CHECK(m.start_observed);
    }
    KM3_CHECK(km3_lift_multi_review(f.handle, &review) != 0);
    auto old = f.ReviewRequest(0, 11, .03, 6.);
    KM3_REQUIRE(f.ReviewReady(old));
    KM3_REQUIRE(km3_lift_multi_invalidate(f.handle, 0) == 0);
    KM3_CHECK(km3_lift_multi_execute(f.handle, 0, 11) != 0);
    uint64_t ack0 = 0, ack1 = 0;
    int32_t ackresult = 99;
    km3_lift_multi_action_result(f.handle, 0, 2, 11, &ack0, &ackresult);
    KM3_REQUIRE(f.Action(0, 2, 11));
    km3_lift_multi_action_result(f.handle, 0, 2, 11, &ack1, &ackresult);
    KM3_CHECK(ack1 > ack0);
    KM3_CHECK_EQ(ackresult, 0);
    SleepUntilMonotonic(MonotonicUs() + 30000);
    uint64_t ack2 = 0;
    km3_lift_multi_action_result(f.handle, 0, 2, 11, &ack2, &ackresult);
    KM3_CHECK_EQ(ack2, ack1);
}
KM3_TEST(four_a_startup_maintains_feedback_between_realistic_sdo_transactions) {
    Fixture f(4, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.EnableAll(0));
    const auto review = f.ReviewRequest(0, 3301, 1., 60.);
    KM3_REQUIRE(f.ReviewReady(review));
    f.a->a_send_delay_us = 2000;
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, review.ticket) == 0);
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 0).execute_active; }, 6000000));
    f.a->a_send_delay_us = 0;
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 0);
    KM3_CHECK(GroupState(f.handle, 0).start_send_skew_us > 300000);
    const auto frames = f.a->Frames();
    for (unsigned i = 0; i < 4; ++i) {
        const auto id = f.config.a[i].id;
        const auto state = MemberState(f.handle, 0, id);
        KM3_CHECK_EQ(CountStarts(frames, id), 1u);
        KM3_CHECK_EQ(state.phase, 2u);
        KM3_CHECK(state.admitted && state.state.fresh && !state.state.moving);
        KM3_CHECK(std::abs(state.state.position - 1.) <= .01);
    }
}
KM3_TEST(a_overlong_native_transaction_stays_stale_and_cancels_later_starts) {
    Fixture f(4, 0, true);
    f.force_test_cleanup = true;
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.EnableAll(0));
    const auto review = f.ReviewRequest(0, 3302, 1., 60.);
    KM3_REQUIRE(f.ReviewReady(review));
    // Every SDO is below its 50ms deadline, but the eight profile transfers
    // after the last feedback sample exceed 300ms as a complete transaction.
    f.a->a_profile_sdo_delay_us = 40000;
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, review.ticket) == 0);
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 0).execute_active; }, 6000000));
    f.a->a_profile_sdo_delay_us = 0;
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 2004);
    const auto first = MemberState(f.handle, 0, f.config.a[0].id);
    KM3_CHECK(!first.transport_uncertain);  // Arrival/freshness, not an SDO timeout.
    const auto frames = f.a->Frames();
    KM3_CHECK_EQ(CountStarts(frames, f.config.a[0].id), 1u);
    KM3_CHECK_EQ(std::count_if(frames.begin(), frames.end(),
                               [](const CanFrame& frame) {
                                   return frame.id == 0x602 && frame.data[0] != 0x40 &&
                                          frame.data[1] == 0x40 && frame.data[2] == 0x60 &&
                                          frame.data[4] == 2;
                               }),
                 1);
    for (unsigned i = 1; i < 4; ++i) KM3_CHECK_EQ(CountStarts(frames, f.config.a[i].id), 0u);
}
KM3_TEST(a_startup_maintenance_lost_reply_or_fault_never_starts_later_nodes) {
    for (unsigned injection : {1u, 2u}) {
        Fixture f(4, 0, true);
        f.force_test_cleanup = true;
        KM3_REQUIRE(f.handle);
        KM3_REQUIRE(f.ReadyA());
        KM3_REQUIRE(f.EnableAll(0));
        const auto review = f.ReviewRequest(0, 3303 + injection, 1., 60.);
        KM3_REQUIRE(f.ReviewReady(review));
        f.a->a_startup_injection = injection;
        KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, review.ticket) == 0);
        KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 0).execute_active; }));
        KM3_CHECK(GroupState(f.handle, 0).error != 0);
        const auto state = MemberState(f.handle, 0, f.config.a[0].id);
        KM3_CHECK(injection == 1 ? bool(state.transport_uncertain) : bool(state.state.fault));
        const auto frames = f.a->Frames();
        KM3_CHECK_EQ(CountStarts(frames, f.config.a[0].id), 1u);
        KM3_CHECK_EQ(std::count_if(frames.begin(), frames.end(),
                                   [](const CanFrame& frame) {
                                       return frame.id == 0x602 && frame.data[0] != 0x40 &&
                                              frame.data[1] == 0x40 && frame.data[2] == 0x60 &&
                                              frame.data[4] == 2;
                                   }),
                     injection == 1 ? 0 : 1);
        for (unsigned i = 1; i < 4; ++i) KM3_CHECK_EQ(CountStarts(frames, f.config.a[i].id), 0u);
    }
}
KM3_TEST(six_b_silent_explicit_one_fd_then_group_movement_and_no_auto_zero_enable) {
    Fixture f(0, 6, true);
    KM3_REQUIRE(f.handle);
    SleepUntilMonotonic(MonotonicUs() + 30000);
    KM3_CHECK(f.b->Frames().empty());
    KM3_CHECK(!MemberState(f.handle, 1, 6).state.fresh);
    KM3_CHECK(km3_lift_multi_acquire_p65_disabled(f.handle, 1, 1) != 0);
    KM3_CHECK(f.b->Frames().empty());
    KM3_REQUIRE(f.Acquire(1));
    auto frames = f.b->Frames();
    KM3_CHECK_EQ(frames.size(), 1u);
    for (unsigned i = 1; i <= 6; ++i) KM3_CHECK_EQ(CountSpecial(frames, i, 0xfd), 1u);
    KM3_REQUIRE(f.EnableAll(1));
    auto r = f.ReviewRequest(1, 2, .5, 1.);
    KM3_REQUIRE(f.ReviewReady(r));
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 1, 2) == 0);
    KM3_REQUIRE(km3_lift_multi_invalidate(f.handle, 1) == 0);
    KM3_CHECK(km3_lift_multi_set_range(f.handle, 1, 6, -80, 80) != 0);
    KM3_REQUIRE(Wait([&] {
        auto g = GroupState(f.handle, 1);
        return !g.execute_active && g.completed_ticket == 2;
    }));
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 0);
    auto g = GroupState(f.handle, 1);
    KM3_CHECK_EQ(g.start_send_skew_us, 0u);
    for (unsigned i = 1; i <= 6; ++i) {
        const auto actual = MemberState(f.handle, 1, i);
        KM3_CHECK(actual.admitted);
        KM3_CHECK(std::abs(actual.state.position - .5) <= .1);
        KM3_CHECK(std::abs(actual.state.position) > .2);
    }
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_acquire_p65_disabled(f.handle, 3, 2) == 0; }));
    KM3_REQUIRE(Wait([&] {
        auto s = GroupState(f.handle, 1);
        return s.completed_ticket == 3 && !s.execute_active;
    }));
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 0);
    KM3_REQUIRE(f.Action(1, 6, 15, 0, 0, 2));
    KM3_REQUIRE(Wait([&] {
        auto z = MemberState(f.handle, 1, 6).zero_operation;
        return z.operation_seq && z.stage == 6 && !z.active;
    }));
    auto z = MemberState(f.handle, 1, 6).zero_operation;
    KM3_CHECK_EQ(z.phase, 2u);
    KM3_CHECK(z.zero_readback_confirmed);
    KM3_CHECK(!z.persistence_verified);
    frames = f.b->Frames();
    KM3_CHECK_EQ(CountSpecial(frames, 6, 0xfc), 1u);
    KM3_CHECK_EQ(CountSpecial(frames, 6, 0xef), 1u);
}
KM3_TEST(a_review_failure_is_terminal_no_partial_start_and_stop_cancels_future_members) {
    Fixture f(3, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.EnableAll(0));
    auto bad = f.ReviewRequest(0, 1);
    bad.targets[2].value = 1000;
    KM3_REQUIRE(km3_lift_multi_review(f.handle, &bad) == 0);
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 0).completed_ticket == 1; }));
    KM3_CHECK(!GroupState(f.handle, 0).review_ready);
    KM3_CHECK(GroupState(f.handle, 0).error != 0);
    KM3_CHECK(km3_lift_multi_execute(f.handle, 0, 1) != 0);
    for (unsigned i = 0; i < 3; ++i) KM3_CHECK_EQ(CountStarts(f.a->Frames(), f.config.a[i].id), 0u);
    // Failed review does not silently acknowledge its alarm.
    for (unsigned i = 0; i < 3; ++i) KM3_REQUIRE(f.Action(0, f.config.a[i].id, 11));
    auto r = f.ReviewRequest(0, 2, 1., 1.);
    KM3_REQUIRE(f.ReviewReady(r));
    f.a->delay_execute = true;
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, 2) == 0);
    KM3_REQUIRE(Wait([&] { return f.a->execute_entered.load(); }));
    uint64_t stop_baseline = 0, stop_seq = 0;
    int32_t stop_result = 0;
    km3_lift_multi_action_result(f.handle, 0, 2, 2, &stop_baseline, &stop_result);
    const auto requested = MonotonicUs();
    KM3_REQUIRE(km3_lift_multi_stop_all(f.handle) == 0);
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 0, 2, 2, &stop_seq, &stop_result);
        return stop_seq > stop_baseline && !MemberState(f.handle, 0, 2).state.moving;
    }));
    KM3_CHECK(MonotonicUs() - requested < 1000000);
    const auto frames = f.a->Frames();
    KM3_CHECK_EQ(CountStarts(frames, 2), 1u);
    KM3_CHECK_EQ(CountStarts(frames, 5), 0u);
    KM3_CHECK_EQ(CountStarts(frames, 8), 0u);
    KM3_CHECK(!GroupState(f.handle, 0).execute_active);
}
KM3_TEST(b_silent_direct_close_explicit_fd_no_reply_unknown_release) {
    Fixture f(0, 2, true);
    KM3_REQUIRE(f.handle);
    f.b->drop_mask = (uint64_t{1} << 6) | (uint64_t{1} << 5);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_acquire_p65_disabled(f.handle, 7, 2) == 0; }));
    KM3_REQUIRE(Wait([&] {
        auto g = GroupState(f.handle, 1);
        return g.completed_ticket == 7 && !g.execute_active;
    }));
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 2004);
    const auto frames = f.b->Frames();
    KM3_CHECK_EQ(CountSpecial(frames, 6, 0xfd), 1u);
    KM3_CHECK_EQ(CountSpecial(frames, 5, 0xfd), 1u);
    KM3_CHECK(MemberState(f.handle, 1, 6).diagnostics.disable_admitted);
    KM3_CHECK(MemberState(f.handle, 1, 6).motion.resource_release_eligible);
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 1), 2005);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    KM3_CHECK(GroupState(f.handle, 1).resources_closed);
}
KM3_TEST(concurrent_cache_queries_and_only_a_clean_lifecycle) {
    Fixture f(2, 0);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    std::atomic<bool> done{false};
    std::atomic<unsigned> reads{0}, errors{0};
    std::thread reader([&] {
        while (!done) {
            auto a = MemberState(f.handle, 0, 2);
            auto g = GroupState(f.handle, 0);
            auto e = Effective(f.handle, 0, 5);
            if (a.id != 2 || g.member_count != 2 || e.id != 5)
                ++errors;
            ++reads;
        }
    });
    for (unsigned i = 0; i < 10; ++i) KM3_CHECK(f.Action(0, 2, 11));
    km3_lift_multi_close(f.handle);
    KM3_CHECK(Wait([&] { return km3_lift_multi_close(f.handle) == 0; }));
    done = true;
    reader.join();
    KM3_CHECK(reads > 0);
    KM3_CHECK_EQ(errors.load(), 0u);
    KM3_CHECK(GroupState(f.handle, 0).resources_closed);
}
KM3_TEST(b_uncertain_aggregate_send_is_never_retried_and_partial_reply_unknown) {
    Fixture f(0, 2, true);
    KM3_REQUIRE(f.handle);
    f.b->fail_next = true;
    KM3_REQUIRE(km3_lift_multi_acquire_p65_disabled(f.handle, 1, 2) == 0);
    KM3_REQUIRE(Wait([&] {
        auto g = GroupState(f.handle, 1);
        return !g.execute_active && g.completed_ticket == 1;
    }));
    KM3_CHECK(GroupState(f.handle, 1).error != 0);
    SleepUntilMonotonic(MonotonicUs() + 200000);
    auto frames = f.b->Frames();
    KM3_CHECK_EQ(CountSpecial(frames, 6, 0xfd), 1u);
    KM3_CHECK_EQ(CountSpecial(frames, 5, 0xfd), 1u);
    KM3_CHECK(km3_lift_multi_execute(f.handle, 1, 1) != 0);
}
KM3_TEST(second_stop_at_owner_completion_cannot_be_lost) {
    std::atomic<unsigned> boundaries{0};
    std::atomic<bool> release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_stop_clear = [&](unsigned model) {
        if (model == 0 && boundaries.fetch_add(1) == 0)
            Wait([&] { return release.load(); });
    };
    Fixture f(1, 0, true, hooks);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    uint64_t base = 0, seq = 0;
    int32_t rc = 0;
    km3_lift_multi_action_result(f.handle, 0, 2, 2, &base, &rc);
    KM3_REQUIRE(km3_lift_multi_stop_all(f.handle) == 0);
    KM3_REQUIRE(Wait([&] { return boundaries.load() == 1; }));
    KM3_REQUIRE(km3_lift_multi_stop_all(f.handle) == 0);
    release = true;
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 0, 2, 2, &seq, &rc);
        return seq >= base + 2;
    }));
    KM3_CHECK(Wait([&] { return boundaries >= 2; }));
}
KM3_TEST(single_member_stop_preserves_other_members_and_action_slots) {
    Fixture f(2, 0);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.EnableAll(0));
    uint64_t other0 = 0, other1 = 0, base = 0, seq = 0;
    int32_t rc = 0;
    km3_lift_multi_action_result(f.handle, 0, 5, 2, &other0, &rc);
    km3_lift_multi_action_result(f.handle, 0, 2, 2, &base, &rc);
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 0, 2, 2, 0, 0, 0) == 0);
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 0, 2, 2, &seq, &rc);
        return seq > base;
    }));
    km3_lift_multi_action_result(f.handle, 0, 5, 2, &other1, &rc);
    KM3_CHECK_EQ(other1, other0);
    KM3_CHECK(MemberState(f.handle, 0, 5).state.enabled);
}
KM3_TEST(repeated_zero_requested_does_not_inherit_previous_ef_readback) {
    Fixture f(0, 1, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.Action(1, 6, 15, 0, 0, 2));
    KM3_REQUIRE(Wait([&] {
        auto z = MemberState(f.handle, 1, 6).zero_operation;
        return z.operation_seq == 1 && z.stage == 6;
    }));
    KM3_REQUIRE(f.Action(1, 6, 11));
    KM3_REQUIRE(f.Action(1, 6, 1));
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).state.enabled; }));
    f.b->pause_receive = true;
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).diagnostics.pending_msgid != 0; }));
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, 6, 15, 0, 0, 2) == 0);
    SleepUntilMonotonic(MonotonicUs() + 5000);
    auto z = MemberState(f.handle, 1, 6).zero_operation;
    KM3_CHECK_EQ(z.operation_seq, 2u);
    KM3_CHECK(z.active);
    KM3_CHECK_EQ(z.stage, 1u);
    KM3_CHECK(!z.zero_readback_confirmed);
    KM3_CHECK(!z.ef_admitted);
    f.b->pause_receive = false;
    KM3_REQUIRE(Wait([&] {
        auto z2 = MemberState(f.handle, 1, 6).zero_operation;
        return z2.operation_seq == 2 && z2.stage == 6 && !z2.active;
    }));
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xef), 2u);
}
KM3_TEST(native_exception_finishes_inflight_action_unknown) {
    Fixture f(1, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    uint64_t seq = 0;
    int32_t result = 0;
    f.a->throw_on_index = 0x607d;
    KM3_REQUIRE(km3_lift_multi_set_range(f.handle, 0, 2, -5, 5) == 0);
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 0, 2, 16, &seq, &result);
        return seq != 0;
    }));
    KM3_CHECK_EQ(result, 2004);
    KM3_CHECK(!MemberState(f.handle, 0, 2).state.busy);
    KM3_CHECK(km3_lift_multi_request(f.handle, 0, 2, 1, 0, 0, 0) != 0);
}
KM3_TEST(member_log_write_failure_is_visible_and_fences_new_motion) {
    Fixture f(1, 0);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    rlimit original{};
    KM3_REQUIRE(getrlimit(RLIMIT_FSIZE, &original) == 0);
    const auto previous = std::signal(SIGXFSZ, SIG_IGN);
    auto limited = original;
    limited.rlim_cur = 0;
    KM3_REQUIRE(setrlimit(RLIMIT_FSIZE, &limited) == 0);
    const auto accepted = km3_lift_multi_request(f.handle, 0, 2, 11, 0, 0, 0);
    const bool observed = Wait([&] { return GroupState(f.handle, 0).error != 0; }, 200000);
    const auto restored = setrlimit(RLIMIT_FSIZE, &original);
    std::signal(SIGXFSZ, previous);
    KM3_CHECK_EQ(accepted, 0);
    KM3_CHECK_EQ(restored, 0);
    KM3_CHECK(observed);
    KM3_CHECK(MemberState(f.handle, 0, 2).state.alarm);
    KM3_CHECK(km3_lift_multi_request(f.handle, 0, 2, 1, 0, 0, 0) != 0);
}
KM3_TEST(a_partial_start_failure_never_starts_later_nodes_and_unknown_release_keeps_state) {
    Fixture f(3, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.EnableAll(0));
    auto r = f.ReviewRequest(0, 1, 1., 6.);
    KM3_REQUIRE(f.ReviewReady(r));
    f.a->fail_start_node = 5;
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, 1) == 0);
    KM3_REQUIRE(Wait([&] {
        auto g = GroupState(f.handle, 0);
        return g.completed_ticket == 1 && !g.execute_active;
    }));
    SleepUntilMonotonic(MonotonicUs() + 30000);
    const auto frames = f.a->Frames();
    KM3_CHECK_EQ(CountStarts(frames, 2), 1u);
    KM3_CHECK_EQ(CountStarts(frames, 5), 1u);
    KM3_CHECK_EQ(CountStarts(frames, 8), 0u);
    const auto uncertain = MemberState(f.handle, 0, 5);
    KM3_CHECK(uncertain.transport_uncertain);
    KM3_CHECK(uncertain.state.enabled);
    KM3_CHECK_EQ(uncertain.phase, 4u);
    KM3_CHECK(uncertain.admitted);
    KM3_REQUIRE(f.Action(0, 2, 3, 0, 0, 2));
    KM3_REQUIRE(f.Action(0, 8, 3, 0, 0, 2));
    km3_lift_multi_close(f.handle);
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 0, 5).motion.resource_release_eligible; }));
    const auto count_quarantined = [&] {
        unsigned count = 0;
        for (const auto& frame : f.a->Frames())
            if (frame.id == 0x605)
                ++count;
        return count;
    };
    const auto before = count_quarantined();
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 1), 2005);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    KM3_CHECK_EQ(count_quarantined(), before);
    const auto retained = MemberState(f.handle, 0, 5);
    KM3_CHECK(retained.state.enabled);
    KM3_CHECK(retained.transport_uncertain);
    KM3_CHECK_EQ(retained.phase, 4u);
    KM3_CHECK(retained.motion.resource_release_unknown);
    // The process-wide node quarantine survives this resource release.
    KM3_CHECK(!km3_lift_multi_create(&f.config));
}
KM3_TEST(healthy_enabled_a_cannot_use_unknown_release_exception) {
    std::atomic<bool> enabled_tail{false}, release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->after_action_publication = [&](unsigned model, unsigned id, unsigned action) {
        if (model == 0 && id == 2 && action == 1) {
            enabled_tail = true;
            Wait([&] { return release.load(); });
        }
    };
    Fixture f(1, 1, true, hooks);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.Action(0, 2, 1));
    KM3_REQUIRE(Wait([&] { return enabled_tail.load(); }));
    KM3_CHECK(MemberState(f.handle, 0, 2).state.enabled);
    KM3_CHECK(!MemberState(f.handle, 0, 2).transport_uncertain);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 2), 2002);
    KM3_CHECK(!MemberState(f.handle, 0, 2).motion.resource_release_eligible);
    release = true;
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 0, 2).state.busy; }));
    KM3_REQUIRE(f.Action(0, 2, 3, 0, 0, 2));
    KM3_REQUIRE(Wait([&] {
        return MemberState(f.handle, 0, 2).motion.resource_release_eligible &&
               MemberState(f.handle, 1, 6).motion.resource_release_eligible;
    }));
    KM3_CHECK(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
}
KM3_TEST(enabled_b_fd_no_reply_retains_enabled_cache_but_allows_confirmed_unknown_exit) {
    Fixture f(0, 2, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    f.b->drop_mask = (uint64_t{1} << 6) | (uint64_t{1} << 5);
    km3_lift_multi_close(f.handle);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_acquire_p65_disabled(f.handle, 2, 2) == 0; }));
    KM3_REQUIRE(Wait([&] {
        auto g = GroupState(f.handle, 1);
        return g.completed_ticket == 2 && !g.execute_active;
    }));
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).motion.resource_release_eligible; }));
    auto state = MemberState(f.handle, 1, 6);
    KM3_CHECK(state.state.enabled);
    const auto before = f.b->Frames().size();
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    KM3_CHECK_EQ(f.b->Frames().size(), before);
    KM3_CHECK(MemberState(f.handle, 1, 6).state.enabled);
}
KM3_TEST(partial_p65_disabled_reply_is_terminal_unknown_without_retry) {
    Fixture f(0, 2, true);
    KM3_REQUIRE(f.handle);
    f.b->drop_mask = (uint64_t{1} << 5);
    KM3_REQUIRE(km3_lift_multi_acquire_p65_disabled(f.handle, 1, 2) == 0);
    KM3_REQUIRE(Wait([&] {
        auto g = GroupState(f.handle, 1);
        return g.completed_ticket == 1 && !g.execute_active;
    }));
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 2004);
    KM3_CHECK(MemberState(f.handle, 1, 6).diagnostics.sample_seq > 0);
    KM3_CHECK_EQ(MemberState(f.handle, 1, 5).diagnostics.sample_seq, 0u);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 1u);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 5, 0xfd), 1u);
}
KM3_TEST(per_member_stop_at_final_b_gate_cancels_ef_without_disabling_other_hold) {
    std::atomic<bool> armed{false}, at_gate{false}, release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_b_admission = [&](const CanFrame& frame) {
        const auto* p = frame.data.data() + 2 + 10 * 5;
        if (armed && p[0] == 255 && p[8] == 255 && p[9] == 0xef) {
            at_gate = true;
            Wait([&] { return release.load(); });
        }
    };
    Fixture f(0, 2, true, hooks);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.Action(1, 5, 1));
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 5).state.enabled; }));
    armed = true;
    KM3_REQUIRE(f.Action(1, 6, 15, 0, 0, 2));
    KM3_REQUIRE(Wait([&] { return at_gate.load(); }));
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, 6, 2, 0, 0, 0) == 0);
    release = true;
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 1, 6).zero_operation.active; }));
    const auto frames = f.b->Frames();
    KM3_CHECK_EQ(CountSpecial(frames, 6, 0xef), 0u);
    KM3_CHECK_EQ(CountSpecial(frames, 5, 0xfd), 1u);  // initial explicit D only
    KM3_CHECK(MemberState(f.handle, 1, 5).state.enabled);
}
KM3_TEST(single_quarantined_a_release_has_zero_additional_transmissions) {
    Fixture f(1, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.EnableAll(0));
    auto r = f.ReviewRequest(0, 1, 1., 6.);
    KM3_REQUIRE(f.ReviewReady(r));
    f.a->fail_start_node = 2;
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, 1) == 0);
    KM3_REQUIRE(Wait([&] {
        auto g = GroupState(f.handle, 0);
        return g.completed_ticket == 1 && !g.execute_active;
    }));
    km3_lift_multi_close(f.handle);
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 0, 2).motion.resource_release_eligible; }));
    const auto before = f.a->Frames().size();
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 1), 2005);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    KM3_CHECK_EQ(f.a->Frames().size(), before);
    const auto state = MemberState(f.handle, 0, 2);
    KM3_CHECK(state.state.enabled);
    KM3_CHECK(state.transport_uncertain);
    KM3_CHECK_EQ(state.phase, 4u);
    KM3_CHECK(state.motion.resources_closed);
}
KM3_TEST(action_completion_tail_remains_visibly_busy_until_next_admission_is_available) {
    std::atomic<bool> tail{false}, release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->after_action_publication = [&](unsigned model, unsigned id, unsigned action) {
        if (model == 0 && id == 2 && action == 9) {
            tail = true;
            Wait([&] { return release.load(); });
        }
    };
    Fixture f(1, 0, true, hooks);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 0, 2, 9, 8., 0, 0) == 0);
    KM3_REQUIRE(Wait([&] { return tail.load(); }));
    uint64_t seq = 0;
    int32_t result = 99;
    KM3_CHECK_EQ(km3_lift_multi_action_result(f.handle, 0, 2, 9, &seq, &result), 0);
    KM3_CHECK(seq > 0);
    KM3_CHECK_EQ(result, 0);
    KM3_CHECK(MemberState(f.handle, 0, 2).state.busy);
    KM3_CHECK_EQ(km3_lift_multi_set_range(f.handle, 0, 2, -5, 5), 2002);
    release = true;
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 0, 2).state.busy; }));
    KM3_REQUIRE(km3_lift_multi_set_range(f.handle, 0, 2, -5, 5) == 0);
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 0, 2, 16, &seq, &result);
        return seq > 0;
    }));
    KM3_CHECK_EQ(result, 0);
    KM3_CHECK_EQ(Effective(f.handle, 0, 2).scale, 8.);
}
KM3_TEST(permanent_unknown_joint_cancels_queued_zero_once_without_transmission) {
    std::atomic<bool> queued{false}, release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->after_action_publication = [&](unsigned model, unsigned id, unsigned action) {
        if (model == 1 && id == 6 && action == 15) {
            queued = true;
            Wait([&] { return release.load(); });
        }
    };
    Fixture f(0, 1, true, hooks);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, 6, 15, 0, 0, 2) == 0);
    KM3_REQUIRE(Wait([&] { return queued.load(); }));
    const auto before = MemberState(f.handle, 1, 6).zero_operation;
    KM3_CHECK(before.active);
    KM3_CHECK_EQ(before.operation_seq, 1u);
    const auto tx = f.b->Frames().size();
    f.b->inject_unknown = true;
    release = true;
    KM3_REQUIRE(Wait([&] {
        auto z = MemberState(f.handle, 1, 6).zero_operation;
        return z.operation_seq == before.operation_seq && z.stage == 6 && !z.active;
    }));
    const auto member = MemberState(f.handle, 1, 6);
    KM3_CHECK_EQ(member.zero_operation.phase, 4u);
    KM3_CHECK(!member.state.busy);
    KM3_CHECK(GroupState(f.handle, 1).working_set_invalid);
    KM3_CHECK_EQ(f.b->Frames().size(), tx);
    KM3_CHECK(km3_lift_multi_request(f.handle, 1, 6, 1, 0, 0, 0) != 0);
    uint64_t seq = 0;
    int32_t result = 0;
    km3_lift_multi_action_result(f.handle, 1, 6, 15, &seq, &result);
    KM3_CHECK(seq > 0);
    KM3_CHECK_EQ(result, 2004);
    SleepUntilMonotonic(MonotonicUs() + 50000);
    KM3_CHECK_EQ(f.b->Frames().size(), tx);
    KM3_CHECK_EQ(MemberState(f.handle, 1, 6).zero_operation.operation_seq, before.operation_seq);
}
KM3_TEST(close_cleanup_is_two_phase_and_never_waits_for_blocked_hal_close) {
    Fixture f(1, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    f.a->close_block = true;
    std::uint64_t maximum_call_us = 0;
    const auto close = [&] {
        const auto before = MonotonicUs();
        const auto rc = km3_lift_multi_close(f.handle);
        maximum_call_us = std::max(maximum_call_us, MonotonicUs() - before);
        return rc;
    };
    KM3_CHECK_EQ(close(), 2002);
    const bool entered = Wait([&] {
        close();
        return f.a->close_entered.load();
    });
    KM3_CHECK(entered);
    KM3_CHECK(!GroupState(f.handle, 0).resources_closed);
    for (unsigned i = 0; i < 100; ++i) {
        KM3_CHECK_EQ(close(), 2002);
        KM3_CHECK(!GroupState(f.handle, 0).resources_closed);
        KM3_CHECK_EQ(MemberState(f.handle, 0, 2).id, 2u);
    }
    KM3_CHECK_EQ(km3_lift_multi_request(f.handle, 0, 2, 1, 0, 0, 0), 2002);
    KM3_CHECK_EQ(km3_lift_multi_stop_all(f.handle), 2002);
    KM3_CHECK_EQ(km3_lift_multi_invalidate(f.handle, 0), 2002);
    f.a->close_block = false;
    KM3_REQUIRE(Wait([&] { return close() == 0; }));
    KM3_CHECK(maximum_call_us < 100000);
    KM3_CHECK(GroupState(f.handle, 0).resources_closed);
}
KM3_TEST(hal_close_error_finishes_resources_with_unknown_instead_of_success) {
    Fixture f(1, 0, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.ReadyA());
    f.a->close_error = true;
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    int terminal = 2002;
    KM3_REQUIRE(Wait([&] {
        terminal = km3_lift_multi_close(f.handle);
        return terminal != 2002;
    }));
    KM3_CHECK_EQ(terminal, 2004);
    KM3_CHECK(GroupState(f.handle, 0).resources_closed);
    KM3_CHECK(MemberState(f.handle, 0, 2).motion.resource_release_unknown);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2004);
}
KM3_TEST(zero_attempt_observation_b_can_release_unknown_without_fd_or_transmission) {
    Fixture f(0, 2, true);
    KM3_REQUIRE(f.handle);
    KM3_CHECK(f.b->Frames().empty());
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_REQUIRE(Wait([&] {
        return MemberState(f.handle, 1, 6).motion.resource_release_eligible &&
               MemberState(f.handle, 1, 5).motion.resource_release_eligible;
    }));
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 1), 2005);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    KM3_CHECK(f.b->Frames().empty());
    const auto s = MemberState(f.handle, 1, 6);
    KM3_CHECK(!s.diagnostics.disable_admitted);
    KM3_CHECK(s.motion.resource_release_unknown);
    KM3_CHECK(!s.state.fresh);
    KM3_CHECK(s.motion.resources_closed);
}
KM3_TEST(failed_fc_attempt_with_zero_success_stats_cannot_borrow_observation_exit) {
    Fixture f(0, 1, true);
    KM3_REQUIRE(f.handle);
    f.force_test_cleanup = true;
    f.b->inject_known = true;
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).state.fresh; }));
    f.b->fail_before_peer = true;
    KM3_REQUIRE(f.Action(1, 6, 1));
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 1).error != 0; }));
    const auto s = MemberState(f.handle, 1, 6);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfc), 1u);
    KM3_CHECK_EQ(s.state.tx_count, 0u);          // HAL reports failure before successful peer send.
    KM3_CHECK(!s.diagnostics.disable_admitted);  // Unknown FC is not a real FD.
    KM3_CHECK(!s.motion.resource_release_eligible);
    km3_lift_multi_close(f.handle);
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 1, 6).state.busy; }));
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 2), 2002);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 0u);
    KM3_CHECK(!GroupState(f.handle, 1).resources_closed);
    // Only the separately marked offline factory has a teardown for this
    // deliberately unreleasable mock fault; production C ABI stays fenced.
}
KM3_TEST(healthy_enabled_b_with_own_hold_and_no_fd_requires_explicit_disable) {
    Fixture f(0, 1, true);
    KM3_REQUIRE(f.handle);
    f.b->inject_known = true;
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).state.fresh; }));
    KM3_REQUIRE(f.EnableAll(1));
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 0u);
    km3_lift_multi_close(f.handle);
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 1, 6).state.busy; }));
    KM3_CHECK(MemberState(f.handle, 1, 6).state.enabled);
    KM3_CHECK(!MemberState(f.handle, 1, 6).motion.resource_release_eligible);
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 2), 2002);
    KM3_REQUIRE(f.Action(1, 6, 3, 0, 0, 2));
    KM3_REQUIRE(Wait([&] {
        return MemberState(f.handle, 1, 6).diagnostics.disable_admitted &&
               !MemberState(f.handle, 1, 6).motion.host_action_active;
    }));
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 1u);
}
KM3_TEST(p65_stable_wrong_position_is_not_arrival_and_times_out_without_fd_retry) {
    Fixture f(0, 1, true, {}, {}, {}, 1000);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    f.b->freeze_feedback_position = true;
    auto review = f.ReviewRequest(1, 2, .5, 1.);
    KM3_REQUIRE(f.ReviewReady(review));
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 1, 2) == 0);
    KM3_REQUIRE(Wait(
        [&] {
            auto m = MemberState(f.handle, 1, 6);
            return m.admitted && m.motion.trajectory_active && !m.motion.stationary_observed &&
                   m.diagnostics.matched_reply_mono_us >= m.first_start_tx_us;
        },
        2000000));
    auto state = MemberState(f.handle, 1, 6);
    KM3_CHECK(std::abs(state.state.position) < .01);
    KM3_CHECK(std::abs(state.state.review_target - .5) < 1e-6);
    KM3_CHECK(state.diagnostics.matched_reply_mono_us >= state.first_start_tx_us);
    KM3_CHECK(GroupState(f.handle, 1).execute_active);
    KM3_CHECK_EQ(state.phase, 1u);
    KM3_REQUIRE(Wait(
        [&] {
            auto g = GroupState(f.handle, 1);
            return g.completed_ticket == 2 && !g.execute_active;
        },
        5000000));
    state = MemberState(f.handle, 1, 6);
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 2004);
    KM3_CHECK_EQ(state.phase, 4u);
    KM3_CHECK(state.state.enabled);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 1u);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfc), 1u);
}
KM3_TEST(native_position_multi_cache_factories_rejection_and_near_zero_group_arrival) {
    Fixture f(0, 2, true, {}, {}, {}, 1300);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    for (uint32_t timeout : {0u, 999u, 600001u, UINT32_MAX})
        KM3_CHECK(km3_lift_multi_create_native_position(&f.config, timeout) == nullptr);
    Km3LiftNativePositionState native{};
    native.size = sizeof(native);
    native.abi_version = 1;
    KM3_CHECK_EQ(km3_lift_multi_native_position(f.handle, 1, 6, &native), 0);
    KM3_CHECK(native.valid && native.applicable && native.kp == 3 && native.kd == 1);
    KM3_CHECK_EQ(native.arrival_timeout_us, 1300000u);
    auto invalid = native;
    invalid.size = 0;
    invalid.kp = -99;
    KM3_CHECK_EQ(km3_lift_multi_native_position(f.handle, 1, 6, &invalid), 1001);
    KM3_CHECK_EQ(invalid.kp, -99.);
    KM3_CHECK_EQ(km3_lift_multi_native_position(nullptr, 1, 6, &native), 1001);
    KM3_CHECK_EQ(km3_lift_multi_native_position(f.handle, 1, 0, &native), 1001);
    auto rejected = f.ReviewRequest(1, 2, 80, 0);
    KM3_REQUIRE(km3_lift_multi_review(f.handle, &rejected) == 0);
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 1).completed_ticket == 2; }));
    KM3_CHECK(!GroupState(f.handle, 1).review_ready);
    KM3_CHECK_EQ(km3_lift_multi_execute(f.handle, 1, 2), 2005);
    KM3_CHECK_EQ(km3_lift_multi_native_position(f.handle, 1, 6, &native), 0);
    KM3_CHECK(native.rejection_reason == 1 && native.predicted_nm > 2.1 && !native.target_sent);
    for (unsigned id : {6u, 5u}) KM3_REQUIRE(f.Action(1, id, 11));
    for (unsigned code : {0x7FFFu, 0x8000u, 0x8001u}) {
        f.b->feedback_velocity_code = code;
        auto request = f.ReviewRequest(1, 10 + code, .5, 0);
        KM3_REQUIRE(f.ReviewReady(request));
        KM3_REQUIRE(km3_lift_multi_execute(f.handle, 1, request.ticket) == 0);
        KM3_REQUIRE(Wait([&] {
            const auto g = GroupState(f.handle, 1);
            return g.completed_ticket == request.ticket && !g.execute_active;
        }));
        KM3_CHECK_EQ(GroupState(f.handle, 1).error, 0);
        for (unsigned id : {6u, 5u}) {
            const auto m = MemberState(f.handle, 1, id);
            KM3_CHECK(m.motion.stationary_observed && !m.state.moving && m.phase == 2);
            KM3_CHECK_EQ(m.motion.feedback_motion, code != 0x8000);
        }
    }
}
KM3_TEST(p65_review_ignores_legacy_speed_and_never_claims_profile_eta) {
    Fixture f(0, 1, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    auto review = f.ReviewRequest(1, 2, .5, .0001);
    KM3_REQUIRE(km3_lift_multi_review(f.handle, &review) == 0);
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 1).completed_ticket == 2; }));
    KM3_CHECK(GroupState(f.handle, 1).review_ready);
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 0);
    const auto state = MemberState(f.handle, 1, 6);
    KM3_CHECK_EQ(state.state.review_seconds, 0.);
    KM3_CHECK_EQ(state.state.review_speed, 0.);
    Km3LiftNativePositionState native{};
    native.size = sizeof(native);
    native.abi_version = 1;
    KM3_CHECK_EQ(km3_lift_multi_native_position(f.handle, 1, 6, &native), 0);
    KM3_CHECK_EQ(native.arrival_timeout_us, 30000000u);
    KM3_CHECK(std::abs(MemberState(f.handle, 1, 6).state.position) < .01);
}
KM3_TEST(queued_zero_cancel_then_new_zero_preserves_monotonic_cabi_identity) {
    Fixture f(0, 1, true);
    KM3_REQUIRE(f.handle);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    f.b->pause_receive = true;
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).diagnostics.pending_msgid != 0; }));
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, 6, 15, 0, 0, 2) == 0);
    const auto requested = MemberState(f.handle, 1, 6).zero_operation;
    KM3_CHECK_EQ(requested.operation_seq, 1u);
    KM3_CHECK(requested.active);
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, 6, 2, 0, 0, 0) == 0);
    KM3_REQUIRE(Wait([&] {
        auto z = MemberState(f.handle, 1, 6).zero_operation;
        return z.operation_seq == 1 && z.stage == 6 && !z.active;
    }));
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xef), 0u);
    f.b->pause_receive = false;
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 1, 6).diagnostics.pending_msgid; }));
    KM3_REQUIRE(f.Action(1, 6, 15, 0, 0, 2));
    KM3_REQUIRE(Wait([&] {
        auto z = MemberState(f.handle, 1, 6).zero_operation;
        return z.operation_seq == 2 && z.stage == 6 && !z.active;
    }));
    const auto terminal = MemberState(f.handle, 1, 6).zero_operation;
    KM3_CHECK_EQ(terminal.operation_seq, 2u);
    KM3_CHECK_EQ(terminal.phase, 2u);
    KM3_CHECK(terminal.zero_readback_confirmed);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xef), 1u);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 2u);  // explicit D + second actual m15 only
}
KM3_TEST(exception_owner_closes_once_and_rejects_ack_stop_while_cleanup_blocked) {
    Fixture f(1, 0, true);
    f.force_test_cleanup = true;
    KM3_REQUIRE(f.ReadyA());
    f.a->close_block = true;
    f.a->throw_receive = true;
    const bool entered = Wait([&] { return f.a->close_entered.load(); }, 200000);
    KM3_CHECK(entered);
    KM3_CHECK_EQ(f.a->close_count.load(), 1u);
    KM3_CHECK(km3_lift_multi_request(f.handle, 0, 2, 11, 0, 0, 0) != 0);
    KM3_CHECK(km3_lift_multi_request(f.handle, 0, 2, 2, 0, 0, 0) != 0);
    KM3_CHECK(!GroupState(f.handle, 0).resources_closed);
    const auto before = MonotonicUs();
    (void)km3_lift_multi_close(f.handle);
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 2), 2002);
    KM3_CHECK(MonotonicUs() - before < 100000);
    f.a->close_block = false;
    KM3_CHECK(Wait([&] { return !MemberState(f.handle, 0, 2).state.busy; }));
    KM3_CHECK_EQ(f.a->close_count.load(), 1u);
}
KM3_TEST(exception_terminates_queued_ack_without_losing_its_sequence) {
    std::atomic<bool> entered{false}, release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->after_action_publication = [&](unsigned, unsigned, unsigned action) {
        if (action == 12) {
            entered = true;
            Wait([&] { return release.load(); });
            throw std::runtime_error("publication failure");
        }
    };
    Fixture f(1, 0, true, hooks);
    f.force_test_cleanup = true;
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 0, 2, 12, 0, 0, 0) == 0);
    KM3_REQUIRE(Wait([&] { return entered.load(); }));
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 0, 2, 11, 0, 0, 0) == 0);
    uint64_t admitted = 0, seq = 0;
    int32_t rc = 0;
    km3_lift_multi_action_result(f.handle, 0, 2, 11, &admitted, &rc);
    release = true;
    KM3_REQUIRE(Wait([&] { return f.a->close_entered.load(); }));
    km3_lift_multi_action_result(f.handle, 0, 2, 11, &seq, &rc);
    KM3_CHECK_EQ(seq, admitted);
    KM3_CHECK_EQ(rc, 2004);
    KM3_CHECK(km3_lift_multi_request(f.handle, 0, 2, 11, 0, 0, 0) != 0);
    KM3_CHECK(km3_lift_multi_request(f.handle, 0, 2, 2, 0, 0, 0) != 0);
    (void)km3_lift_multi_close(f.handle);
    KM3_CHECK(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    KM3_CHECK_EQ(f.a->close_count.load(), 1u);
}
KM3_TEST(accepted_member_stop_remains_busy_through_close_admission) {
    std::atomic<bool> entered{false}, release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_member_stop = [&](unsigned, unsigned) {
        entered = true;
        Wait([&] { return release.load(); });
    };
    Fixture f(1, 0, true, hooks);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 0, 2, 2, 0, 0, 0) == 0);
    KM3_REQUIRE(Wait([&] { return entered.load(); }));
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_CHECK(!f.a->close_entered);
    release = true;
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_close(f.handle) == 0; }));
    uint64_t seq = 0;
    int32_t rc = 0;
    km3_lift_multi_action_result(f.handle, 0, 2, 2, &seq, &rc);
    KM3_CHECK(seq != 0);
    KM3_CHECK_EQ(rc, 0);
    KM3_CHECK_EQ(f.a->close_count.load(), 1u);
}
KM3_TEST(exception_finishes_active_zero_keeps_fd_and_unknown_identity) {
    Fixture f(0, 1, true);
    f.force_test_cleanup = true;
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    f.b->pause_receive = true;
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, 6, 15, 0, 0, 2) == 0);
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).zero_operation.fd_admitted; }));
    const auto before = MemberState(f.handle, 1, 6);
    KM3_REQUIRE(before.zero_operation.active);
    const auto attempts = f.b->Frames().size();
    f.b->throw_receive = true;
    KM3_REQUIRE(Wait([&] { return f.b->close_entered.load(); }));
    const auto after = MemberState(f.handle, 1, 6);
    KM3_CHECK_EQ(after.zero_operation.operation_seq, before.zero_operation.operation_seq);
    KM3_CHECK_EQ(after.zero_operation.phase, 4u);
    KM3_CHECK_EQ(after.zero_operation.error, 2004);
    KM3_CHECK(!after.zero_operation.active);
    KM3_CHECK(!after.motion.host_action_active);
    KM3_CHECK(!after.state.busy);
    KM3_CHECK(after.diagnostics.disable_admitted);
    KM3_CHECK(after.zero_operation.fd_admitted);
    KM3_CHECK_EQ(after.diagnostics.pending_msgid, before.diagnostics.pending_msgid);
    KM3_CHECK_EQ(f.b->Frames().size(), attempts);
    (void)km3_lift_multi_close(f.handle);
    KM3_CHECK(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
}
KM3_TEST(one_exception_owner_does_not_close_or_fence_healthy_other_owner) {
    Fixture f(1, 1, true);
    f.force_test_cleanup = true;
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    f.a->close_error = true;
    f.a->throw_receive = true;
    KM3_REQUIRE(Wait([&] { return f.a->close_entered.load(); }));
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 2004);
    KM3_CHECK_EQ(f.a->close_count.load(), 1u);
    KM3_CHECK_EQ(f.b->close_count.load(), 0u);
    KM3_REQUIRE(f.Action(1, 6, 11));
    KM3_CHECK(MemberState(f.handle, 1, 6).state.enabled);
    KM3_CHECK(MemberState(f.handle, 1, 6).state.fresh);
    KM3_CHECK_EQ(km3_lift_multi_request(f.handle, 0, 2, 11, 0, 0, 0), 2004);
    KM3_CHECK(!GroupState(f.handle, 0).resources_closed);
    (void)km3_lift_multi_close(f.handle);
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 2), 2002);
    KM3_CHECK_EQ(f.b->close_count.load(), 0u);
}
// Once the first moving slot loses health, no healthy peer's HOLD or
// independent special may retransmit that old slot (or replace it with neutral).
void CheckUnhealthyJointCannotBorrowHealthyTransmission(bool fault) {
    std::atomic<bool> arm{false}, injected{false};
    std::atomic<std::size_t> first_attempt{0};
    ScriptedCan* peer = nullptr;
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_b_admission = [&](const CanFrame&) {
        if (arm.exchange(false)) {
            first_attempt = peer->Frames().size();
            if (fault)
                peer->fault_mask = 1u << 6;
            else
                peer->drop_mask = uint64_t{1} << 6;
            injected = true;
        }
    };
    Fixture f(0, 2, true, hooks);
    peer = f.b;
    f.force_test_cleanup = true;
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    auto r = f.ReviewRequest(1, 2, 2., 1.);
    // Only joint6 moves; joint5 remains its independently authorized HOLD.
    r.count = 1;
    KM3_REQUIRE(f.ReviewReady(r));
    arm = true;
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 1, 2) == 0);
    KM3_REQUIRE(Wait([&] { return injected.load(); }));
    KM3_REQUIRE(Wait([&] {
        const auto state = MemberState(f.handle, 1, 6);
        return fault ? bool(state.state.fault) : !state.state.fresh;
    }));
    const auto stopped_at = f.b->Frames().size();
    // Native final-goal carry is legal while the original strict pending window
    // remains healthy. Once missing/fault feedback closes it, all peers stop TX.
    KM3_CHECK(stopped_at >= first_attempt.load() + 1);
    if (fault)
        KM3_CHECK_EQ(stopped_at, first_attempt.load() + 1);
    const auto frames_before_stop = f.b->Frames();
    const auto& first_slot = frames_before_stop.at(first_attempt.load());
    for (std::size_t i = first_attempt.load(); i < stopped_at; ++i)
        KM3_CHECK(std::equal(first_slot.data.begin() + 52, first_slot.data.begin() + 62,
                             frames_before_stop[i].data.begin() + 52));
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 1).execute_active; }));
    SleepUntilMonotonic(MonotonicUs() + 30000);
    KM3_CHECK_EQ(f.b->Frames().size(), stopped_at);
    KM3_CHECK_EQ(km3_lift_multi_request(f.handle, 1, 5, 2, 0, 0, 0), 0);
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 1, 5).state.busy; }));
    SleepUntilMonotonic(MonotonicUs() + 30000);
    KM3_CHECK_EQ(f.b->Frames().size(), stopped_at);
    // An explicit FD for only the healthy peer cannot authorize the bad slot.
    const auto fd_before = CountSpecial(f.b->Frames(), 5, 0xfd);
    KM3_CHECK_EQ(km3_lift_multi_request(f.handle, 1, 5, 3, 0, 0, 2), 0);
    SleepUntilMonotonic(MonotonicUs() + 30000);
    KM3_CHECK_EQ(f.b->Frames().size(), stopped_at);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 5, 0xfd), fd_before);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 1u);  // Initial explicit acquire only.
}
KM3_TEST(missing_joint_reply_cannot_carry_old_ramp_with_other_hold_or_special) {
    CheckUnhealthyJointCannotBorrowHealthyTransmission(false);
}
KM3_TEST(faulted_joint_cannot_carry_old_ramp_with_other_hold_or_special) {
    CheckUnhealthyJointCannotBorrowHealthyTransmission(true);
}
KM3_TEST(explicit_four_disabled_working_set_allows_slow_per_member_capture_enable) {
    Fixture f(0, 4, true);
    f.force_test_cleanup = true;
    KM3_REQUIRE(f.Acquire());
    SleepUntilMonotonic(MonotonicUs() + 500000);
    for (const auto& member : f.config.b)
        if (member.id)
            KM3_CHECK(!MemberState(f.handle, 1, member.id).state.fresh);
    constexpr std::array<uint8_t, 10> neutral{0, 0x80, 0, 0x80, 0, 0, 0, 0, 0, 0x80};
    for (unsigned i = 0; i < 4; ++i) {
        const auto id = f.config.b[i].id;
        const auto initial = f.b->Frames().size();
        KM3_REQUIRE(f.Action(1, id, 14, 0, 0, 2));
        KM3_REQUIRE(Wait([&] {
            auto state = MemberState(f.handle, 1, id);
            return state.state.enabled && state.state.fresh && !state.state.busy;
        }));
        const auto frames = f.b->Frames();
        for (unsigned j = i + 1; j < 4; ++j) {
            const auto waiting = f.config.b[j].id;
            KM3_CHECK_EQ(CountSpecial(frames, waiting, 0xfd), 1u);
            KM3_CHECK_EQ(CountSpecial(frames, waiting, 0xfc), 0u);
            KM3_CHECK(!MemberState(f.handle, 1, waiting).state.enabled);
            for (std::size_t k = initial; k < frames.size(); ++k)
                KM3_CHECK(std::equal(neutral.begin(), neutral.end(),
                                     frames[k].data.begin() + 2 + 10 * (waiting - 1)));
        }
        SleepUntilMonotonic(MonotonicUs() + 200000);
    }
    for (unsigned i = 0; i < 4; ++i) {
        const auto id = f.config.b[i].id;
        KM3_CHECK(MemberState(f.handle, 1, id).state.enabled);
        KM3_CHECK(MemberState(f.handle, 1, id).state.fresh);
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xfc), 1u);
    }
    for (unsigned i = 0; i < 4; ++i) KM3_REQUIRE(f.Action(1, f.config.b[i].id, 11));
    auto review = f.ReviewRequest(1, 2, .25, 1.);
    review.count = 1;
    KM3_REQUIRE(f.ReviewReady(review));
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 1, 2) == 0);
    KM3_REQUIRE(Wait([&] {
        const auto group = GroupState(f.handle, 1);
        return group.completed_ticket == 2 && !group.execute_active;
    }));
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 0);
    KM3_CHECK_EQ(MemberState(f.handle, 1, 6).phase, 2u);
    for (unsigned i = 0; i < 4; ++i) {
        const auto id = f.config.b[i].id;
        KM3_CHECK(MemberState(f.handle, 1, id).state.enabled);
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xfd), 2u);
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xfc), 1u);
    }
}
KM3_TEST(exception_closed_enabled_a_releases_communication_without_extra_frames) {
    Fixture f(1, 0, true);
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.Action(0, 2, 1));
    const auto before = MemberState(f.handle, 0, 2);
    KM3_REQUIRE(before.state.enabled);
    f.a->close_error = true;
    const auto closes = f.a->external_close_count;
    f.a->throw_receive = true;
    KM3_REQUIRE(Wait([&] { return f.a->close_entered.load(); }));
    KM3_REQUIRE(
        Wait([&] { return MemberState(f.handle, 0, 2).motion.resource_release_eligible != 0; }));
    const auto frames = f.a->Frames().size();
    const auto after = MemberState(f.handle, 0, 2);
    KM3_CHECK(after.state.enabled);
    KM3_CHECK_EQ(after.state.moving, before.state.moving);
    KM3_CHECK_EQ(after.phase, 4u);
    KM3_CHECK_EQ(after.state.error, 2004);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2004);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    KM3_CHECK_EQ(f.a->Frames().size(), frames);
    KM3_CHECK_EQ(f.a->close_count.load(), 1u);
    KM3_CHECK(MemberState(f.handle, 0, 2).state.enabled);
    KM3_CHECK(MemberState(f.handle, 0, 2).motion.resource_release_unknown);
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 2004);
    km3_lift_multi_destroy(f.handle);
    f.handle = nullptr;
    KM3_CHECK_EQ(closes->load(), 1u);
}
void CheckExceptionFinishedEnabledB(bool close_error) {
    Fixture f(0, 1, true);
    f.force_test_cleanup = true;
    f.b->inject_known = true;
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).state.fresh; }));
    KM3_REQUIRE(f.EnableAll(1));
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 0u);
    f.b->close_error = close_error;
    const auto closes = f.b->external_close_count;
    f.b->close_block = true;
    f.b->throw_receive = true;
    KM3_REQUIRE(Wait([&] { return f.b->close_entered.load(); }));
    const auto frames = f.b->Frames().size();
    (void)km3_lift_multi_close(f.handle);
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 2), 2002);
    KM3_CHECK(!MemberState(f.handle, 1, 6).motion.resource_release_eligible);
    KM3_CHECK(!GroupState(f.handle, 1).resources_closed);
    f.b->close_block = false;
    KM3_REQUIRE(
        Wait([&] { return MemberState(f.handle, 1, 6).motion.resource_release_eligible != 0; }));
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2004);
    KM3_CHECK_EQ(km3_lift_multi_release_unknown(f.handle, 1), 2005);
    KM3_REQUIRE(Wait([&] { return km3_lift_multi_release_unknown(f.handle, 2) == 0; }));
    const auto after = MemberState(f.handle, 1, 6);
    KM3_CHECK(after.state.enabled);
    KM3_CHECK(!after.diagnostics.disable_admitted);
    KM3_CHECK_EQ(after.phase, 4u);
    KM3_CHECK_EQ(after.state.error, 2004);
    KM3_CHECK(after.motion.resource_release_unknown);
    KM3_CHECK_EQ(f.b->Frames().size(), frames);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 6, 0xfd), 0u);
    KM3_CHECK_EQ(f.b->close_count.load(), 1u);
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 2004);
    km3_lift_multi_destroy(f.handle);
    f.handle = nullptr;
    KM3_CHECK_EQ(closes->load(), 1u);
}
KM3_TEST(exception_finished_enabled_b_releases_after_close_without_fabricated_fd) {
    CheckExceptionFinishedEnabledB(false);
}
KM3_TEST(exception_finished_enabled_b_preserves_close_error_and_never_retries_on_destroy) {
    CheckExceptionFinishedEnabledB(true);
}
KM3_TEST(strict_zero_disabled_reply_preserves_other_hold_and_later_capture_enable) {
    Fixture f(0, 2, true, {}, {1, 4});
    f.force_test_cleanup = true;
    // A disabled peer may remain silent for ordinary neutral slots. Explicit
    // FD/FC/EF still receive their normal strict mock replies.
    f.b->neutral_silent_mask = 1u << 1;
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    KM3_REQUIRE(f.Action(1, 1, 15, 0, 0, 2));
    KM3_REQUIRE(Wait([&] {
        const auto member = MemberState(f.handle, 1, 1);
        return !member.zero_operation.active && member.zero_operation.phase == 2 &&
               member.zero_operation.zero_readback_confirmed && !member.state.enabled;
    }));
    const auto before = MemberState(f.handle, 1, 4);
    const auto tx_before = f.b->Frames().size();
    const auto until = MonotonicUs() + 550000;
    bool healthy_hold = true;
    while (MonotonicUs() < until) {
        const auto peer = MemberState(f.handle, 1, 4);
        healthy_hold &=
            peer.state.enabled && peer.state.fresh && !peer.state.fault && !peer.state.error;
        SleepUntilMonotonic(MonotonicUs() + 20000);
    }
    const auto after = MemberState(f.handle, 1, 4);
    KM3_CHECK(healthy_hold);
    KM3_CHECK(f.b->Frames().size() >= tx_before + 20);
    KM3_CHECK(after.diagnostics.matched_reply_count >= before.diagnostics.matched_reply_count + 20);
    KM3_CHECK(after.motion.stationary_observed);
    KM3_CHECK(!MemberState(f.handle, 1, 1).state.fresh);
    KM3_CHECK(!MemberState(f.handle, 1, 1).state.enabled);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 4, 0xfd), 1u);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 4, 0xfc), 1u);
    KM3_REQUIRE(f.Action(1, 1, 14, 0, 0, 2));
    KM3_REQUIRE(Wait([&] {
        const auto member = MemberState(f.handle, 1, 1);
        return member.state.enabled && member.state.fresh && !member.state.busy;
    }));
    KM3_CHECK(MemberState(f.handle, 1, 4).state.enabled);
    KM3_CHECK(MemberState(f.handle, 1, 4).state.fresh);
    KM3_CHECK(!MemberState(f.handle, 1, 4).state.fault);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 4, 0xfd), 1u);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), 4, 0xfc), 1u);
}
KM3_TEST(manual_b_recovery_terminal_and_cached_fault_status_preserve_other_abi) {
    Fixture f(0, 1, true);
    KM3_REQUIRE(f.handle);
    const auto id = f.config.b[0].id;
    f.b->fault_mask = 1u << id;
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, id, 3, 0, 0, 2) == 0);
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, id).state.fault != 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    Km3LiftFaultStatus fault{};
    fault.size = sizeof(fault);
    fault.abi_version = KM3_LIFT_FAULT_STATUS_ABI;
    KM3_REQUIRE(km3_lift_multi_fault_status(f.handle, 1, id, &fault) == 0);
    KM3_CHECK(fault.valid && fault.device_fault && !fault.fresh);
    const auto framecount = f.b->Frames().size();
    for (unsigned n = 0; n < 5; ++n)
        KM3_REQUIRE(km3_lift_multi_fault_status(f.handle, 1, id, &fault) == 0);
    KM3_CHECK_EQ(f.b->Frames().size(), framecount);
    KM3_CHECK_EQ(km3_lift_multi_request(f.handle, 1, id, 5, 0, 0, 0), 2005);
    KM3_CHECK_EQ(km3_lift_multi_request(f.handle, 1, id, 5, 0, 0, 1), 2005);
    KM3_CHECK_EQ(f.b->Frames().size(), framecount);
    f.b->clear_fault_on_fc = true;
    uint64_t seq = 0, baseline = 0;
    int32_t rc = 0;
    KM3_REQUIRE(km3_lift_multi_action_result(f.handle, 1, id, 5, &baseline, &rc) == 0);
    KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, id, 5, 0, 0, 2) == 0);
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 1, id, 5, &seq, &rc);
        return seq > baseline;
    }));
    KM3_CHECK_EQ(rc, 0);
    KM3_REQUIRE(km3_lift_multi_fault_status(f.handle, 1, id, &fault) == 0);
    KM3_CHECK(fault.valid && fault.fresh && !fault.device_fault && !fault.active_alarm);
    const auto member = MemberState(f.handle, 1, id);
    KM3_CHECK(member.state.enabled && !member.state.busy && !member.state.alarm);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xfc), 1u);
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xfd), 1u);  // only prior explicit Disable
    KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xef), 0u);
    fault.size = 0;
    KM3_CHECK_EQ(km3_lift_multi_fault_status(f.handle, 1, id, &fault), 1001);
    KM3_CHECK_EQ(km3_lift_bench_fault_status_abi_version(), 1u);
}
KM3_TEST(manual_b_recovery_runtime_keeps_first_hold_danger_failed_and_alarm_latched) {
    for (unsigned danger : {1u, 2u}) {
        Fixture f(0, 1, true);
        KM3_REQUIRE(f.handle);
        const auto id = f.config.b[0].id;
        f.b->fault_mask = 1u << id;
        KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, id, 3, 0, 0, 2) == 0);
        KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, id).state.fault != 0; }));
        f.b->clear_fault_on_fc = true;
        f.b->reset_danger = danger;
        uint64_t seq = 0, baseline = 0;
        int32_t rc = 0;
        km3_lift_multi_action_result(f.handle, 1, id, 5, &baseline, &rc);
        KM3_REQUIRE(km3_lift_multi_request(f.handle, 1, id, 5, 0, 0, 2) == 0);
        KM3_REQUIRE(Wait([&] {
            km3_lift_multi_action_result(f.handle, 1, id, 5, &seq, &rc);
            return seq > baseline;
        }));
        KM3_CHECK(rc != 0);
        KM3_CHECK(MemberState(f.handle, 1, id).state.alarm);
        const auto count = f.b->Frames().size();
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        KM3_CHECK_EQ(f.b->Frames().size(), count);
        int32_t later = 0;
        uint64_t laterseq = 0;
        km3_lift_multi_action_result(f.handle, 1, id, 5, &laterseq, &later);
        KM3_CHECK_EQ(later, rc);
        KM3_CHECK_EQ(laterseq, seq);
        KM3_CHECK(MemberState(f.handle, 1, id).state.alarm);
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xfc), 1u);
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), id, 0xef), 0u);
    }
}
KM3_TEST(a_alarm_guard_stops_once_and_group_stops_the_other_started_axis_once) {
    for (const bool fault : {false, true}) {
        Fixture f(2, 0, true, {}, {}, {1, 7});
        f.force_test_cleanup = true;
        KM3_REQUIRE(f.handle && f.ReadyA());
        KM3_REQUIRE(f.EnableAll(0));
        auto review = f.ReviewRequest(0, 1, 3, 3);
        KM3_REQUIRE(f.ReviewReady(review));
        KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, 1) == 0);
        KM3_REQUIRE(Wait([&] {
            return MemberState(f.handle, 0, 1).first_start_tx_us &&
                   MemberState(f.handle, 0, 7).first_start_tx_us;
        }));
        f.a->a_true_fault = fault;
        f.a->alarm_node = 1;
        KM3_REQUIRE(Wait([&] {
            const auto g = GroupState(f.handle, 0);
            return g.completed_ticket == 1 && !g.execute_active;
        }));
        unsigned one = 0, seven = 0;
        for (const auto& frame : f.a->Frames()) {
            if (frame.data[0] == 0x40 || frame.data[1] != 0x40 || frame.data[2] != 0x60 ||
                frame.data[4] != 2)
                continue;
            if (frame.id == 0x601)
                ++one;
            if (frame.id == 0x607)
                ++seven;
            std::printf("  alarm%u raw_stop_tx id=%03X cs=%02X dlc=%u bytes=", fault, frame.id,
                        frame.data[0], frame.dlc);
            for (unsigned i = 0; i < frame.dlc; ++i) std::printf("%02X", frame.data[i]);
            std::printf("\n");
        }
        std::printf("  alarm%u A1_stop=%u A7_stop=%u\n", fault, one, seven);
        KM3_CHECK_EQ(one, 1u);
        KM3_CHECK_EQ(seven, 1u);
    }
}
KM3_TEST(a_manual_reset_field_retained_register_success_is_disabled_and_abi_raw_is_preserved) {
    for (const bool history : {false, true}) {
        Fixture f(1, 0, true, {}, {}, {1});
        KM3_REQUIRE(f.handle && f.ReadyA());
        f.a->a_field_keep_history = history;
        f.a->a_field_reset_mode = 1;
        Km3LiftFaultStatus fault{};
        fault.size = sizeof(fault);
        fault.abi_version = KM3_LIFT_FAULT_STATUS_ABI;
        KM3_REQUIRE(Wait([&] {
            return km3_lift_multi_fault_status(f.handle, 0, 1, &fault) == 0 && fault.valid &&
                   fault.fresh && fault.warning && fault.active_alarm;
        }));
        KM3_CHECK(!fault.device_fault && fault.motion_blocked);
        KM3_CHECK_EQ(fault.statusword, 0x02e0u);
        KM3_CHECK_EQ(fault.error_register, 17u);
        KM3_CHECK_EQ(fault.last_device_error, 0x2312u);
        const auto first = f.a->Frames().size();
        KM3_REQUIRE(f.Action(0, 1, 5, 0, 0, 2));
        KM3_REQUIRE(Wait([&] {
            return km3_lift_multi_fault_status(f.handle, 0, 1, &fault) == 0 && fault.fresh &&
                   !MemberState(f.handle, 0, 1).state.busy;
        }));
        KM3_CHECK(!fault.device_fault && !fault.warning && !fault.active_alarm);
        KM3_CHECK(!fault.transport_quarantined);
        KM3_CHECK_EQ(fault.statusword, 0x0260u);
        KM3_CHECK_EQ(fault.error_register, 17u);
        KM3_CHECK_EQ(fault.last_device_error, history ? 0x2312u : 0u);
        KM3_CHECK_EQ(sizeof(fault), 64u);
        const auto member = MemberState(f.handle, 0, 1);
        KM3_CHECK(member.state.fresh && member.state.online);
        KM3_CHECK(!member.state.enabled && !member.state.moving && !member.state.alarm);
        KM3_CHECK_EQ(member.state.error, 0);
        std::vector<unsigned> controls;
        const auto frames = f.a->Frames();
        for (std::size_t i = first; i < frames.size(); ++i) {
            const auto& frame = frames[i];
            if (frame.data[0] == 0x40)
                continue;
            const auto index = frame.data[1] | (unsigned(frame.data[2]) << 8);
            KM3_CHECK_EQ(index, 0x6040u);
            controls.push_back(frame.data[4] | (unsigned(frame.data[5]) << 8));
        }
        KM3_CHECK(controls == std::vector<unsigned>({0, 128, 0}));
    }
}
KM3_TEST(a_motion_review_bench_policy_keeps_local_rejection_online_and_logs_raw_delta) {
    for (const unsigned span : {2u, 32u, 33u}) {
        Fixture f(1, 0, true, {}, {}, {1});
        KM3_REQUIRE(f.handle && f.ReadyA());
        KM3_REQUIRE(f.EnableAll(0));
        f.a->a_position_span = span;
        const auto first = f.a->Frames().size();
        auto request = f.ReviewRequest(0, 1, 1, 1);
        KM3_REQUIRE(km3_lift_multi_review_linear_mm_s(f.handle, &request) == 0);
        KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 0).completed_ticket == 1; }));
        const auto group = GroupState(f.handle, 0);
        const auto member = MemberState(f.handle, 0, 1);
        KM3_CHECK_EQ(group.error, span <= 32 ? 0 : 2002);
        KM3_CHECK_EQ(group.review_ready, span <= 32 ? 1u : 0u);
        KM3_CHECK(member.state.online && member.state.fresh && member.state.enabled);
        KM3_CHECK(!member.transport_uncertain);
        if (span == 33)
            KM3_CHECK(member.state.alarm);  // Local refusal remains visible, never auto-cleared.
        const auto frames = f.a->Frames();
        for (std::size_t i = first; i < frames.size(); ++i)
            KM3_CHECK_EQ(frames[i].data[0], 0x40u);  // Review has zero downloads.
        std::ifstream log(f.directory + "/A/id-1/operations.jsonl");
        std::string contents((std::istreambuf_iterator<char>(log)), {});
        KM3_CHECK(contents.find("\"stationary_samples\":2") != std::string::npos);
        KM3_CHECK(contents.find("\"stationary_deadband_mm\":0.001") != std::string::npos);
        KM3_CHECK(contents.find("\"stationary_delta_counts\":") != std::string::npos);
        f.a->a_position_span = 0;
    }
}

KM3_TEST(m28_multi_profile_per_member_review_invalidation_and_node_id_working_set_fence) {
    Fixture f(2, 0, true, {}, {}, {1, 7});
    KM3_REQUIRE(f.handle && f.ReadyA());
    Km3LiftProfileState p{};
    p.size = sizeof(p);
    p.abi_version = 1;
    KM3_REQUIRE(km3_lift_multi_profile(f.handle, 0, 1, &p) == 0);
    KM3_CHECK_EQ(p.acceleration_mm_s2, 50.);
    Km3LiftProfileConfig profile{};
    profile.size = sizeof(profile);
    profile.abi_version = 1;
    profile.acceleration_mm_s2 = 25;
    profile.deceleration_mm_s2 = 40;
    uint64_t baseline = 0, seq = 0;
    int32_t result = 0;
    km3_lift_multi_action_result(f.handle, 0, 1, 18, &baseline, &result);
    KM3_REQUIRE(km3_lift_multi_set_profile(f.handle, 0, 1, &profile) == 0);
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_action_result(f.handle, 0, 1, 18, &seq, &result);
        return seq > baseline;
    }));
    KM3_CHECK_EQ(result, 0);
    KM3_REQUIRE(km3_lift_multi_profile(f.handle, 0, 1, &p) == 0);
    KM3_CHECK_EQ(p.acceleration_mm_s2, 25.);
    KM3_REQUIRE(km3_lift_multi_profile(f.handle, 0, 7, &p) == 0);
    KM3_CHECK_EQ(p.acceleration_mm_s2, 50.);
    KM3_REQUIRE(f.EnableAll(0));
    auto review = f.ReviewRequest(0, 772, 1, 25);
    KM3_REQUIRE(km3_lift_multi_review_linear_mm_s(f.handle, &review) == 0);
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 0).completed_ticket == 772; }));
    KM3_REQUIRE(GroupState(f.handle, 0).review_ready);
    Km3LiftProfileReview frozen{};
    frozen.size = sizeof(frozen);
    frozen.abi_version = 1;
    KM3_REQUIRE(km3_lift_multi_profile_review(f.handle, 0, 1, &frozen) == 0);
    KM3_CHECK(frozen.ready);
    KM3_CHECK_EQ(frozen.acceleration_mm_s2, 25.);
    KM3_REQUIRE(km3_lift_multi_set_profile(f.handle, 0, 1, &profile) == 0);
    KM3_CHECK(!GroupState(f.handle, 0).review_ready);
    KM3_CHECK(km3_lift_multi_execute(f.handle, 0, 772) != 0);
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 0, 1).state.busy; }));
    KM3_REQUIRE(f.Action(0, 1, 3, 0, 0, 2));
    Km3LiftNodeIdRequest node{};
    node.size = sizeof(node);
    node.abi_version = 1;
    node.old_id = 1;
    node.new_id = 7;
    node.confirmations = 2;
    node.single_motor_confirmed = 1;
    KM3_CHECK_EQ(km3_lift_multi_configure_node_id(f.handle, 0, 1, &node), 2005);
    node.new_id = 9;
    // Completion publication can precede the owner's queue-availability tail.
    // Retry only EDeviceBusy (no command admitted); never retry an accepted write.
    int queued = 2002;
    KM3_REQUIRE(Wait([&] {
        queued = km3_lift_multi_configure_node_id(f.handle, 0, 1, &node);
        KM3_CHECK(queued == 0 || queued == 2002);
        return queued == 0;
    }));
    Km3LiftNodeIdOperation op{};
    op.size = sizeof(op);
    op.abi_version = 1;
    KM3_REQUIRE(Wait([&] {
        km3_lift_multi_node_id_operation(f.handle, 0, 1, &op);
        return op.operation_seq && op.stage == 6 && !op.active;
    }));
    KM3_CHECK_EQ(op.error, 0);
    KM3_CHECK(op.controls_frozen && op.id_write_ack && op.id_readback_confirmed && op.save_ack &&
              !op.reboot_verified);
    KM3_CHECK_EQ(km3_lift_multi_request(f.handle, 0, 1, 1, 0, 0, 0), 2005);
    KM3_CHECK_EQ(km3_lift_multi_set_profile(f.handle, 0, 1, &profile), 2005);
    review.ticket = 773;
    KM3_CHECK_EQ(km3_lift_multi_review_linear_mm_s(f.handle, &review), 2005);
    KM3_REQUIRE(f.Action(0, 1, 3, 0, 0, 2));
    unsigned id_writes = 0, save_writes = 0;
    for (const auto& frame : f.a->Frames())
        if (frame.data[0] != 0x40) {
            const auto idx = frame.data[1] | (unsigned(frame.data[2]) << 8);
            id_writes += idx == 0x200c;
            save_writes += idx == 0x1010;
            if (idx == 0x200c || idx == 0x1010)
                KM3_CHECK_EQ(frame.id, 0x601u);
        }
    KM3_CHECK_EQ(id_writes, 1u);
    KM3_CHECK_EQ(save_writes, 1u);
}
KM3_TEST(m28_multi_zero_uses_only_explicit_zero_physical_gate_and_logs_deadband) {
    Fixture f(1, 0, true, {}, {}, {1});
    KM3_REQUIRE(f.handle && f.ReadyA());
    f.a->a_position_span = 13;
    f.a->a_zero_noise_before_trigger = true;
    KM3_REQUIRE(f.Action(0, 1, 10, 0, 0, 2));
    const auto s = MemberState(f.handle, 0, 1);
    KM3_CHECK(!s.state.enabled);
    KM3_CHECK_EQ(s.state.position, 0.);
    // Completion is published under the cache lock, before lock-free log IO.
    // Wait for that real flush, retaining the exact diagnostic assertion.
    KM3_CHECK(Wait([&] {
        std::ifstream log(f.directory + "/A/id-1/operations.jsonl");
        std::string contents((std::istreambuf_iterator<char>(log)), {});
        return contents.find("\"stationary_deadband_mm\":0.001") != std::string::npos;
    }));
    f.a->a_position_span = 0;
}

KM3_TEST(data_log_uses_parameter_snapshot_when_node_id_is_queued_concurrently) {
    std::atomic<bool> armed{false}, entered{false}, release{false};
    std::atomic<std::uint64_t> paused_us{0};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_data_logging = [&](unsigned model, unsigned id, std::uint64_t at) {
        if (!model && id == 1 && armed.exchange(false)) {
            paused_us = at;
            entered = true;
            while (!release) SleepUntilMonotonic(MonotonicUs() + 1000);
        }
    };
    Fixture f(1, 0, true, hooks, {}, {1});
    KM3_REQUIRE(f.handle && f.ReadyA());
    armed = true;
    const bool held = Wait([&] { return entered.load(); });
    if (!held)
        release = true;
    KM3_REQUIRE(held);
    Km3LiftNodeIdRequest request{};
    request.size = sizeof(request);
    request.abi_version = 1;
    request.old_id = 1;
    request.new_id = 7;
    request.confirmations = 2;
    request.single_motor_confirmed = 1;
    const auto queued = km3_lift_multi_configure_node_id(f.handle, 0, 1, &request);
    Km3LiftNodeIdOperation operation{};
    operation.size = sizeof(operation);
    operation.abi_version = 1;
    const auto queried = km3_lift_multi_node_id_operation(f.handle, 0, 1, &operation);
    // Cancel before owner resumes: no node-ID write is authorized by this test.
    const auto stopped = km3_lift_multi_stop_all(f.handle);
    release = true;
    KM3_REQUIRE(queued == 0 && queried == 0 && stopped == 0);
    KM3_CHECK_EQ(operation.operation_seq, 1u);
    KM3_CHECK(operation.active);
    const auto prefix = "\"mono_us\":" + std::to_string(paused_us.load()) + ",";
    KM3_REQUIRE(Wait([&] {
        std::ifstream log(f.directory + "/A/id-1/data.jsonl");
        std::string line;
        while (std::getline(log, line))
            if (line.find(prefix) != std::string::npos)
                return line.find("\"node_id_operation_seq\":0,") != std::string::npos;
        return false;
    }));
    KM3_REQUIRE(Wait([&] {
        return km3_lift_multi_node_id_operation(f.handle, 0, 1, &operation) == 0 &&
               operation.operation_seq == 1 && !operation.active;
    }));
    for (const auto& frame : f.a->Frames())
        KM3_CHECK(!(frame.data[0] != 0x40 && frame.data[1] == 0x0c && frame.data[2] == 0x20));
}
KM3_TEST(m28_queued_profile_and_id_cancel_publish_terminal_without_downloads) {
    for (unsigned action : {18u, 19u}) {
        std::atomic<bool> entered{false}, release{false};
        auto hooks = std::make_shared<MultiRuntimeTestHooks>();
        hooks->before_member_action = [&](unsigned model, unsigned, unsigned selected) {
            if (!model && selected == action) {
                entered = true;
                while (!release) SleepUntilMonotonic(MonotonicUs() + 1000);
            }
        };
        Fixture f(1, 0, true, hooks, {}, {1});
        KM3_REQUIRE(f.handle && f.ReadyA());
        Km3LiftProfileConfig profile{};
        profile.size = sizeof(profile);
        profile.abi_version = 1;
        profile.acceleration_mm_s2 = profile.deceleration_mm_s2 = 50;
        Km3LiftNodeIdRequest node{};
        node.size = sizeof(node);
        node.abi_version = 1;
        node.old_id = 1;
        node.new_id = 7;
        node.confirmations = 2;
        node.single_motor_confirmed = 1;
        const auto r = action == 18 ? km3_lift_multi_set_profile(f.handle, 0, 1, &profile)
                                    : km3_lift_multi_configure_node_id(f.handle, 0, 1, &node);
        KM3_REQUIRE(r == 0);
        const bool held = Wait([&] { return entered.load(); });
        if (!held)
            release = true;
        KM3_REQUIRE(held);
        KM3_CHECK_EQ(km3_lift_multi_stop_all(f.handle), 0);
        release = true;
        uint64_t seq = 0;
        int32_t result = 0;
        KM3_REQUIRE(Wait([&] {
            km3_lift_multi_action_result(f.handle, 0, 1, action, &seq, &result);
            return seq != 0;
        }));
        KM3_CHECK_EQ(result, 2005);
        unsigned downloads = 0;
        for (const auto& frame : f.a->Frames())
            if (frame.data[0] != 0x40 && frame.data[0] != 0x80 &&
                (frame.data[1] | (unsigned(frame.data[2]) << 8)) == 0x200c)
                ++downloads;
        KM3_CHECK_EQ(downloads, 0u);
        if (action == 19) {
            Km3LiftNodeIdOperation op{};
            op.size = sizeof(op);
            op.abi_version = 1;
            KM3_REQUIRE(km3_lift_multi_node_id_operation(f.handle, 0, 1, &op) == 0);
            KM3_CHECK_EQ(op.stage, 6u);
            KM3_CHECK(!op.active);
            KM3_CHECK(!op.controls_frozen && !op.id_write_attempted);
        }
    }
}

KM3_TEST(m28_zero_final_offset_preserves_actual_position_and_raw_evidence_logs) {
    Fixture f(1, 0, true, {}, {}, {1});
    KM3_REQUIRE(f.handle && f.ReadyA());
    f.a->a_zero_final_offset = 6;
    KM3_REQUIRE(f.Action(0, 1, 10, 0, 0, 2));
    const auto state = MemberState(f.handle, 0, 1);
    KM3_CHECK_EQ(state.state.position, 6. / 32768);
    KM3_CHECK(!state.state.enabled && !state.transport_uncertain);
    const auto observed = [&](const std::string& path) {
        std::ifstream log(path);
        std::string text((std::istreambuf_iterator<char>(log)), {});
        return text.find("\"zero_post_origin_counts\":0") != std::string::npos &&
               text.find("\"zero_final_counts\":6") != std::string::npos &&
               text.find("\"zero_final_tolerance_mm\":0.001") != std::string::npos &&
               text.find("\"zero_disabled_pp_restored\":1") != std::string::npos;
    };
    KM3_REQUIRE(Wait([&] {
        return observed(f.directory + "/A/id-1/operations.jsonl") &&
               observed(f.directory + "/A/id-1/data.jsonl");
    }));
    f.a->a_zero_final_offset = 0;
}
KM3_TEST(a_acknowledged_no_motion_timeout_preserves_three_independent_arrivals) {
    Fixture f(4, 0, true, {}, {}, {1, 2, 3, 4});
    KM3_REQUIRE(f.handle && f.ReadyA() && f.EnableAll(0));
    auto review = f.ReviewRequest(0, 3401, .1, 60);
    KM3_REQUIRE(f.ReviewReady(review));
    f.a->a_no_motion_node = 4;  // Later warning/no-motion, after readiness was established.
    const auto initial_frames = f.a->Frames().size();
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, review.ticket) == 0);
    KM3_REQUIRE(Wait(
        [&] {
            return GroupState(f.handle, 0).completed_ticket == review.ticket &&
                   !GroupState(f.handle, 0).execute_active;
        },
        6000000));
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 2004);
    for (unsigned id = 1; id <= 4; ++id) {
        const auto member = MemberState(f.handle, 0, id);
        KM3_CHECK_EQ(CountStarts(f.a->Frames(), id), 1u);
        KM3_CHECK_EQ(member.phase, id == 4 ? 4u : 2u);
        unsigned stops = 0, disables = 0;
        const auto frames = f.a->Frames();
        for (std::size_t frame_index = initial_frames; frame_index < frames.size(); ++frame_index) {
            const auto& frame = frames[frame_index];
            if (frame.id == 0x600 + id && frame.data[0] != 0x40 && frame.data[1] == 0x40 &&
                frame.data[2] == 0x60) {
                stops += frame.data[4] == 2;
                disables += frame.data[4] == 6;
            }
        }
        KM3_CHECK_EQ(stops, 1u);
        KM3_CHECK_EQ(disables, 0u);
        std::printf("  M34 A%u phase=%u pos=%.6f enabled=%u stops=%u disables=%u\n", id,
                    member.phase, member.state.position, member.state.enabled, stops, disables);
#ifndef KM3_M34_OLD_REPLAY
        Km3LiftMultiMemberExecution e{};
        e.size = sizeof(e);
        e.abi_version = KM3_LIFT_MULTI_EXECUTION_ABI;
        KM3_REQUIRE(km3_lift_multi_member_execution(f.handle, 0, id, &e) == 0);
        KM3_CHECK_EQ(e.ticket, review.ticket);
        KM3_CHECK_EQ(e.phase, member.phase);
        KM3_CHECK_EQ(e.result, id == 4 ? 2004 : 0);
        KM3_CHECK_EQ(e.group_error, 2004);
        KM3_CHECK_EQ(e.cause, KM3_LIFT_EXEC_ARRIVAL_TIMEOUT);
        KM3_CHECK_EQ(e.trigger_id, 4u);
        KM3_CHECK_EQ(e.stop_attempted, 1u);
        KM3_CHECK_EQ(e.stop_result, 0);
#endif
    }
    KM3_CHECK(Effective(f.handle, 0, 4).motion_timed_out);
#ifndef KM3_M34_OLD_REPLAY
    auto next = f.ReviewRequest(0, 3402, 0, 60);
    KM3_REQUIRE(km3_lift_multi_review(f.handle, &next) == 0);
    Km3LiftMultiMemberExecution cleared{};
    cleared.size = sizeof(cleared);
    cleared.abi_version = KM3_LIFT_MULTI_EXECUTION_ABI;
    KM3_REQUIRE(km3_lift_multi_member_execution(f.handle, 0, 1, &cleared) == 0);
    KM3_CHECK_EQ(cleared.ticket, 0u);
#endif
}
KM3_TEST(unknown_release_is_two_phase_and_never_waits_for_blocked_hal_close) {
    Fixture f(0, 1, true);
    KM3_REQUIRE(f.handle);
    f.b->close_block = true;
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).motion.resource_release_eligible; }));
    const auto before = f.b->Frames().size();
    auto release = [&] {
        const auto start = MonotonicUs();
        const int rc = km3_lift_multi_release_unknown(f.handle, 2);
        const auto elapsed = MonotonicUs() - start;
        std::printf("  M34 Unknown release rc=%d elapsed_us=%llu\n", rc,
                    (unsigned long long)elapsed);
        KM3_CHECK(elapsed < 50000);
        return rc;
    };
    KM3_CHECK_EQ(release(), 2002);
    KM3_REQUIRE(Wait([&] { return f.b->close_entered.load(); }));
    for (unsigned i = 0; i < 3; ++i) {
        KM3_CHECK_EQ(release(), 2002);
        KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
        KM3_CHECK(!GroupState(f.handle, 1).resources_closed);
        KM3_CHECK_EQ(f.b->close_count.load(), 1u);
    }
    f.b->close_block = false;
    KM3_REQUIRE(Wait([&] { return release() == 0; }));
    KM3_CHECK(GroupState(f.handle, 1).resources_closed);
    KM3_CHECK_EQ(f.b->Frames().size(), before);
    KM3_CHECK_EQ(f.b->close_count.load(), 1u);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2004);
}
#ifndef KM3_M34_OLD_REPLAY
KM3_TEST(a_external_disabled_stationary_sample_never_fabricates_arrival) {
    Fixture f(1, 0, true, {}, {}, {1});
    KM3_REQUIRE(f.handle && f.ReadyA() && f.EnableAll(0));
    auto review = f.ReviewRequest(0, 3403, .1, 60);
    KM3_REQUIRE(f.ReviewReady(review));
    f.a->a_no_motion_node = 1;
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, review.ticket) == 0);
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 0, 1).first_start_tx_us != 0; }));
    f.a->a_external_disabled_node = 1;
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 0, 1).state.enabled; }));
    KM3_CHECK(GroupState(f.handle, 0).execute_active);
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 0).execute_active; }, 6000000));
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 2004);
    KM3_CHECK_EQ(MemberState(f.handle, 0, 1).phase, 4u);
}
KM3_TEST(close_status_prioritizes_enabled_owner_and_queued_work_over_stale_a) {
    std::atomic<bool> block_stop{false}, stop_entered{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_stop_clear = [&](unsigned model) {
        if (model == 1 && block_stop) {
            stop_entered = true;
            const auto until = MonotonicUs() + 2000000;
            while (block_stop && MonotonicUs() < until) SleepUntilMonotonic(MonotonicUs() + 1000);
        }
    };
    Fixture f(1, 1, true, hooks);
    KM3_REQUIRE(f.handle && f.ReadyA() && f.Acquire() && f.EnableAll(1));
    f.a->drop_mask = uint64_t{1} << 2;
    KM3_REQUIRE(Wait([&] { return !MemberState(f.handle, 0, 2).state.fresh; }));
    auto status = [&] {
        Km3LiftMultiCloseStatus out{};
        out.size = sizeof(out);
        out.abi_version = KM3_LIFT_MULTI_CLOSE_STATUS_ABI;
        KM3_CHECK_EQ(km3_lift_multi_close_status(f.handle, &out), 0);
        return out;
    };
    KM3_REQUIRE(Wait([&] { return status().guard == KM3_LIFT_CLOSE_ENABLED_B; }));
    KM3_CHECK_EQ(status().model, 1u);
    KM3_CHECK_EQ(status().id, 6u);
    KM3_CHECK_EQ(status().result, 2002);
    block_stop = true;
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    KM3_REQUIRE(Wait([&] { return stop_entered.load(); }));
    KM3_REQUIRE(
        Wait([&] { return status().guard == KM3_LIFT_CLOSE_QUEUED_WORK && status().model == 1u; }));
    KM3_CHECK_EQ(status().model, 1u);
    KM3_CHECK_EQ(status().id, 0u);
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
    block_stop = false;
    KM3_REQUIRE(Wait([&] { return status().guard == KM3_LIFT_CLOSE_ENABLED_B; }));
    KM3_CHECK_EQ(km3_lift_multi_close(f.handle), 2002);
}
KM3_TEST(per_member_tuning_after_disabled_acquisition_and_pending_normal_hold) {
    Fixture f(0, 2, true);
    KM3_REQUIRE(f.handle && f.Acquire());
    Km3LiftP65Tuning input{sizeof(input), KM3_LIFT_P65_TUNING_ABI, 10, .2, 2.1};
    auto tuning = [&](unsigned id) {
        Km3LiftP65TuningState out{};
        out.size = sizeof(out);
        out.abi_version = KM3_LIFT_P65_TUNING_ABI;
        KM3_CHECK_EQ(km3_lift_multi_p65_tuning(f.handle, 1, id, &out), 0);
        return out;
    };
    const auto initial = tuning(6);
    KM3_REQUIRE(km3_lift_multi_set_p65_tuning(f.handle, 1, 6, &input) == 0);
    KM3_REQUIRE(Wait([&] { return tuning(6).completion > initial.completion; }));
    KM3_CHECK_EQ(tuning(6).result, 0);
    KM3_CHECK_EQ(tuning(6).kp, 10);
    KM3_CHECK_EQ(tuning(5).kp, 3);
    KM3_REQUIRE(f.EnableAll(1));
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).motion.stationary_observed; }));
    // Delay only the next ordinary HOLD reply: owner SetTuning may accept that
    // already-admitted control, and must not queue target/reset/enable itself.
    f.b->pause_receive = true;
    KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 6).motion.host_action_active; }, 20000));
    input.kp = 11;
    const auto previous = tuning(6).completion;
    const auto admission = km3_lift_multi_set_p65_tuning(f.handle, 1, 6, &input);
    f.b->pause_receive = false;
    KM3_REQUIRE(admission == 0);
    KM3_REQUIRE(Wait([&] { return tuning(6).completion > previous; }));
    KM3_CHECK_EQ(tuning(6).result, 0);
    KM3_CHECK_EQ(tuning(6).kp, 11);
    KM3_CHECK_EQ(tuning(5).kp, 3);
    const auto baseline = tuning(6).completion;
    input.kp = 501;
    KM3_CHECK_EQ(km3_lift_multi_set_p65_tuning(f.handle, 1, 6, &input), 1001);
    input.kp = 1e-6;
    KM3_CHECK_EQ(km3_lift_multi_set_p65_tuning(f.handle, 1, 6, &input), 1001);
    input.kp = 11;
    input.kd = 1e-6;
    KM3_CHECK_EQ(km3_lift_multi_set_p65_tuning(f.handle, 1, 6, &input), 1001);
    KM3_CHECK_EQ(tuning(6).completion, baseline);
}
#endif
#ifndef KM3_M34_OLD_REPLAY
KM3_TEST(initial_fourteen_member_host_parameters_are_present_before_open_without_extra_fd) {
    Km3LiftMultiInitialOptions initial{};
    initial.size = sizeof(initial);
    initial.abi_version = KM3_LIFT_MULTI_INITIAL_ABI;
    initial.count = 14;
    for (unsigned i = 0; i < 8; ++i) initial.members[i] = {0, i * 3 + 2, 30. + i, 40. + i, 0, 0, 0};
    for (unsigned i = 0; i < 6; ++i)
        initial.members[8 + i] = {1, 6 - i, 0, 0, 10. + i, .2 + i * .01, 2.1};
    std::atomic<bool> release{false};
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_owner_open = [&](unsigned) {
        const auto deadline = MonotonicUs() + 2000000;
        while (!release && MonotonicUs() < deadline) SleepUntilMonotonic(MonotonicUs() + 1000);
    };
    Fixture f(8, 6, true, hooks, {}, {}, 30000, &initial);
    KM3_REQUIRE(f.handle);
    for (unsigned i = 0; i < 8; ++i) {
        Km3LiftProfileState p{};
        p.size = sizeof(p);
        p.abi_version = KM3_LIFT_PROFILE_ABI;
        KM3_CHECK_EQ(km3_lift_multi_profile(f.handle, 0, i * 3 + 2, &p), 0);
        KM3_CHECK_EQ(p.acceleration_mm_s2, 30. + i);
        KM3_CHECK_EQ(p.deceleration_mm_s2, 40. + i);
        KM3_CHECK_EQ(p.calibration_valid, 0u);
    }
    for (unsigned i = 0; i < 6; ++i) {
        Km3LiftP65TuningState t{};
        t.size = sizeof(t);
        t.abi_version = KM3_LIFT_P65_TUNING_ABI;
        KM3_CHECK_EQ(km3_lift_multi_p65_tuning(f.handle, 1, 6 - i, &t), 0);
        KM3_CHECK_EQ(t.kp, 10. + i);
        KM3_CHECK_EQ(t.kd, .2 + i * .01);
        KM3_CHECK_EQ(t.torque_limit_nm, 2.1);
        KM3_CHECK(t.effective_kp > 0 && t.effective_kd > 0);
        SleepUntilMonotonic(MonotonicUs() + 30000);
    }
    KM3_CHECK(f.a->Frames().empty());
    KM3_CHECK(f.b->Frames().empty());
    release = true;
    KM3_REQUIRE(f.ReadyA());
    KM3_REQUIRE(f.Acquire());
    for (unsigned i = 1; i <= 6; ++i) {
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), i, 0xfd), 1u);
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), i, 0xfc), 0u);
        KM3_CHECK_EQ(CountSpecial(f.b->Frames(), i, 0xef), 0u);
    }
    auto bad = initial;
    bad.members[8].kp = 1e-6;
    KM3_CHECK(!km3_lift_multi_create_native_position_with_initial(&f.config, 30000, &bad));
    bad = initial;
    bad.members[8].kd = 1e-6;
    KM3_CHECK(!km3_lift_multi_create_native_position_with_initial(&f.config, 30000, &bad));
    bad = initial;
    bad.members[8].id = 127;
    KM3_CHECK(!km3_lift_multi_create_native_position_with_initial(&f.config, 30000, &bad));
    bad = initial;
    bad.members[9] = bad.members[8];
    KM3_CHECK(!km3_lift_multi_create_native_position_with_initial(&f.config, 30000, &bad));
}
#endif
KM3_TEST(a_fresh_warning_last2312_blocks_group_review_without_writes_or_automatic_reset) {
    Fixture f(4, 0, true, {}, {}, {1, 2, 3, 4});
    KM3_REQUIRE(f.handle && f.ReadyA() && f.EnableAll(0));
    f.a->a_paused_warning_node = 4;
    f.a->a_paused_warning_current = f.a->a_paused_warning_history = true;
    auto review = f.ReviewRequest(0, 3410, .1, 60);
    const auto before = f.a->Frames().size();
    KM3_REQUIRE(km3_lift_multi_review(f.handle, &review) == 0);
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 0).completed_ticket == review.ticket; }));
    const auto group = GroupState(f.handle, 0);
    KM3_CHECK_EQ(group.error, 2005);
    KM3_CHECK_EQ(group.review_ready, 0u);
    KM3_CHECK_EQ(km3_lift_multi_execute(f.handle, 0, review.ticket), 2005);
    // Every reviewed member remains all-or-none: no target/control/profile
    // download, Stop or Reset is added by this bench-only readiness rejection.
    const auto frames = f.a->Frames();
    for (std::size_t i = before; i < frames.size(); ++i) {
        const auto& frame = frames[i];
        KM3_CHECK(frame.data[0] == 0x40);
    }
    for (unsigned id = 1; id <= 4; ++id) KM3_CHECK_EQ(CountStarts(frames, id), 0u);
    Km3LiftFaultStatus fault{};
    fault.size = sizeof(fault);
    fault.abi_version = KM3_LIFT_FAULT_STATUS_ABI;
    KM3_REQUIRE(km3_lift_multi_fault_status(f.handle, 0, 4, &fault) == 0);
    KM3_CHECK(fault.fresh && fault.warning && !fault.device_fault && !fault.active_alarm);
    KM3_CHECK_EQ(fault.error_register, 0u);
    KM3_CHECK_EQ(fault.last_device_error, 0x2312u);
    const auto operation_log = std::filesystem::path(f.directory) / "A/id-4/operations.jsonl";
    KM3_REQUIRE(Wait([&] {
        std::ifstream in(operation_log);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        return text.find("\"paused_warning_blocked\":1") != std::string::npos &&
               text.find("\"ticket\":3410") != std::string::npos;
    }));
    // The operator explicitly clears the device condition, then separately
    // enables. Neither action is performed implicitly by Review.
    KM3_REQUIRE(f.Action(0, 4, 5, 0, 0, 2));
    KM3_REQUIRE(f.Action(0, 4, 1));
    review.ticket = 3411;
    KM3_REQUIRE(f.ReviewReady(review));
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, review.ticket) == 0);
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 0).execute_active; }));
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 0);
    // Historical603F alone is deliberately not readiness evidence against it.
    f.a->a_paused_warning_history = true;
    review.ticket = 3412;
    for (unsigned i = 0; i < review.count; ++i) review.targets[i].value = .2;
    KM3_REQUIRE(f.ReviewReady(review));
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 0, review.ticket) == 0);
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 0).execute_active; }));
    KM3_CHECK_EQ(GroupState(f.handle, 0).error, 0);
    KM3_REQUIRE(km3_lift_multi_fault_status(f.handle, 0, 4, &fault) == 0);
    KM3_CHECK(!fault.warning && fault.last_device_error == 0x2312u);
    // A different advisory Warning is not swept into this narrow policy.
    f.a->a_paused_warning_code = 0x2311;
    f.a->a_paused_warning_current = true;
    review.ticket = 3413;
    KM3_REQUIRE(f.ReviewReady(review));
}
KM3_TEST(b_debug_policy_is_explicit_frozen_and_old_factory_keeps_guards) {
    KM3_CHECK_EQ(km3_lift_b_debug_policy_abi_version(), 1u);
    for (bool debug : {false, true}) {
        Fixture f(0, 2, true, {}, {}, {}, 30000, nullptr, debug);
        KM3_REQUIRE(f.handle);
        Km3LiftBDebugPolicyState state{sizeof(state), KM3_LIFT_B_DEBUG_POLICY_ABI, 99, 99};
        KM3_CHECK_EQ(km3_lift_multi_b_debug_policy(f.handle, &state), 0);
        KM3_CHECK_EQ(state.software_position_limits_enabled, !debug);
        KM3_CHECK_EQ(state.host_torque_limit_enabled, !debug);
        state.abi_version = 2;
        KM3_CHECK_EQ(km3_lift_multi_b_debug_policy(f.handle, &state), 1001);
        Km3LiftBDebugPolicy bad{sizeof(bad), KM3_LIFT_B_DEBUG_POLICY_ABI, 2, 0};
        KM3_CHECK(
            !km3_lift_multi_create_with_b_debug_policy(&f.config, 30000, nullptr, nullptr, &bad));
        KM3_REQUIRE(f.Acquire());
        for (unsigned i = 0; i < 2; ++i) {
            const unsigned id = 6 - i;
            Km3LiftP65Tuning tuning{sizeof(tuning), KM3_LIFT_P65_TUNING_ABI, 450. + i * 50,
                                    .2 + i * .1, 2.1 + i};
            KM3_REQUIRE(
                Wait([&] { return km3_lift_multi_set_p65_tuning(f.handle, 1, id, &tuning) == 0; }));
            KM3_REQUIRE(Wait([&] {
                Km3LiftP65TuningState current{};
                current.size = sizeof(current);
                current.abi_version = KM3_LIFT_P65_TUNING_ABI;
                return km3_lift_multi_p65_tuning(f.handle, 1, id, &current) == 0 &&
                       current.completion && !current.pending && current.result == 0 &&
                       current.kp == tuning.kp && current.torque_limit_nm == tuning.torque_limit_nm;
            }));
        }
        KM3_REQUIRE(f.EnableAll(1));
        const auto review = f.ReviewRequest(1, 100, 200);
        if (!debug) {
            KM3_REQUIRE(km3_lift_multi_review(f.handle, &review) == 0);
            KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 1).completed_ticket == 100; }));
            KM3_CHECK(!GroupState(f.handle, 1).review_ready);
            continue;
        }
        KM3_REQUIRE(f.ReviewReady(review));
        KM3_REQUIRE(km3_lift_multi_execute(f.handle, 1, review.ticket) == 0);
        KM3_REQUIRE(Wait([&] {
            for (const auto& frame : f.b->Frames()) {
                bool both_match = true;
                for (unsigned i = 0; i < 2; ++i) {
                    const auto id = 6 - i;
                    const auto expected =
                        drivers::p65max_s::Encode(
                            id, 1,
                            {drivers::p65max_s::DegToRad(200), 0, 450. + i * 50, .2 + i * .1, 0})
                            .value();
                    const auto offset = 2 + 10 * (id - 1);
                    both_match = both_match && std::equal(expected.data.begin() + offset,
                                                          expected.data.begin() + offset + 10,
                                                          frame.data.begin() + offset);
                }
                if (both_match)
                    return true;
            }
            return false;
        }));
        KM3_REQUIRE(Wait([&] {
            return GroupState(f.handle, 1).completed_ticket == review.ticket &&
                   !GroupState(f.handle, 1).execute_active;
        }));
        KM3_CHECK_EQ(GroupState(f.handle, 1).error, 0);
    }
}
namespace {
Km3LiftBMotionModeState MotionModeState(void* handle, unsigned id) {
    Km3LiftBMotionModeState state{};
    state.size = sizeof(state);
    state.abi_version = KM3_LIFT_B_MOTION_MODE_ABI;
    // Owner hooks also call this helper. The test harness counters are main-
    // thread only; preserve query failure in the value checked by the caller.
    if (const auto error = km3_lift_multi_b_motion_mode(handle, id, &state)) {
        state.result = error;
        state.mode = std::numeric_limits<unsigned>::max();
    }
    return state;
}
Km3LiftBMotionModeRequest ModeRequest(std::initializer_list<unsigned> ids, unsigned mode = 1) {
    Km3LiftBMotionModeRequest request{};
    request.size = sizeof(request);
    request.abi_version = KM3_LIFT_B_MOTION_MODE_ABI;
    for (const auto id : ids)
        request.members[request.count++] = {id, mode, 4., .05};
    return request;
}
bool MotionModesFinished(void* handle, const Km3LiftBMotionModeRequest& request,
                         std::uint64_t completion) {
    return Wait([&] {
        for (unsigned i = 0; i < request.count; ++i) {
            const auto state = MotionModeState(handle, request.members[i].id);
            if (state.pending || state.completion <= completion)
                return false;
        }
        return true;
    });
}
bool StableB(Fixture& fixture) {
    return Wait([&] {
        for (unsigned i = 0; i < fixture.config.b_count; ++i)
            if (!MemberState(fixture.handle, 1, fixture.config.b[i].id).motion.stationary_observed)
                return false;
        return true;
    });
}
}
KM3_TEST(b_motion_modes_frozen_abi_normal_rejected_and_group_atomic_validation) {
    KM3_CHECK_EQ(sizeof(Km3LiftBMotionModeState), 104u);
    KM3_CHECK_EQ(offsetof(Km3LiftBMotionModeState, final_reference_tx_us), 96u);
    KM3_CHECK_EQ(sizeof(Km3LiftNativePositionState), 104u);
    KM3_CHECK_EQ(sizeof(Km3LiftDiagnostics), 120u);
    KM3_CHECK_EQ(km3_lift_b_motion_mode_abi_version(), 1u);
    Fixture normal(0, 1, true);
    auto one = ModeRequest({6});
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(normal.handle, &one), 2005);
    Fixture f(0, 2, true, {}, {}, {}, 30000, nullptr, true);
    KM3_REQUIRE(f.Acquire());
    KM3_REQUIRE(f.EnableAll(1));
    KM3_REQUIRE(StableB(f));
    auto request = ModeRequest({6, 5});
    request.members[1].speed_deg_s = std::numeric_limits<double>::denorm_min();
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(f.handle, &request), 1001);
    request.members[1].speed_deg_s = 6.; // old configured .1rad/s remains the limit
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(f.handle, &request), 1001);
    KM3_CHECK_EQ(MotionModeState(f.handle, 6).mode, 0u);
    KM3_CHECK_EQ(MotionModeState(f.handle, 5).mode, 0u);
    request = ModeRequest({6, 5});
    KM3_REQUIRE(km3_lift_multi_set_b_motion_mode(f.handle, &request) == 0);
    KM3_REQUIRE(MotionModesFinished(f.handle, request, 0));
    const auto first = MotionModeState(f.handle, 6), second = MotionModeState(f.handle, 5);
    KM3_CHECK_EQ(first.mode, 1u); KM3_CHECK_EQ(second.mode, 1u);
    KM3_CHECK_EQ(first.generation, second.generation);
    KM3_CHECK_EQ(first.result, 0); KM3_CHECK_EQ(second.result, 0);
    one = ModeRequest({6}, 0);
    KM3_REQUIRE(km3_lift_multi_set_b_motion_mode(f.handle, &one) == 0);
    KM3_REQUIRE(MotionModesFinished(f.handle, one, first.completion));
    KM3_CHECK_EQ(MotionModeState(f.handle, 6).mode, 0u);
    KM3_CHECK_EQ(MotionModeState(f.handle, 5).mode, 1u);
    auto zero = ModeRequest({});
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(f.handle, &zero), 1001);
    auto invalid = ModeRequest({6, 6});
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(f.handle, &invalid), 1001);
    invalid = ModeRequest({6}); invalid.reserved = 1;
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(f.handle, &invalid), 1001);
}
KM3_TEST(b_motion_mode_retracts_old_ticket_holds_reference_and_emits_no_mode_frame) {
    std::atomic<bool> arm{false}, at_boundary{false};
    std::atomic<std::size_t> frames_before{0};
    Fixture* fixture = nullptr;
    auto hooks = std::make_shared<MultiRuntimeTestHooks>();
    hooks->before_b_motion_mode = [&] {
        if (arm && fixture && MotionModeState(fixture->handle, 6).pending && arm.exchange(false)) {
            frames_before = fixture->b->Frames().size();
            at_boundary = true;
        }
    };
    Fixture f(0, 2, true, hooks, {}, {}, 30000, nullptr, true);
    fixture = &f;
    KM3_REQUIRE(f.Acquire()); KM3_REQUIRE(f.EnableAll(1)); KM3_REQUIRE(StableB(f));
    auto review = f.ReviewRequest(1, 901, 1.);
    KM3_REQUIRE(f.ReviewReady(review));
    auto request = ModeRequest({6, 5});
    arm = true;
    KM3_REQUIRE(km3_lift_multi_set_b_motion_mode(f.handle, &request) == 0);
    KM3_REQUIRE(MotionModesFinished(f.handle, request, 0));
    KM3_CHECK(at_boundary);
    KM3_CHECK_EQ(km3_lift_multi_execute(f.handle, 1, 901), 2005);
    KM3_CHECK_EQ(MotionModeState(f.handle, 6).reference_deg, 0.);
    KM3_CHECK_EQ(MotionModeState(f.handle, 5).reference_deg, 0.);
    // Every subsequent physical frame is still the previously admitted HOLD.
    const auto frames = f.b->Frames();
    for (std::size_t i = frames_before; i < frames.size(); ++i)
        for (const auto id : {5u, 6u}) {
            const auto offset = 2 + 10 * (id - 1);
            KM3_CHECK_EQ(frames[i].data[offset], 0u);
            KM3_CHECK_EQ(frames[i].data[offset + 1], 0x80u);
            KM3_CHECK_EQ(frames[i].data[offset + 2], 0u);
            KM3_CHECK_EQ(frames[i].data[offset + 3], 0x80u);
        }
    review.ticket = 902;
    KM3_REQUIRE(f.ReviewReady(review));
    KM3_REQUIRE(km3_lift_multi_execute(f.handle, 1, review.ticket) == 0);
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(f.handle, &request), 2002);
    KM3_REQUIRE(Wait([&] { return GroupState(f.handle, 1).completed_ticket == 902; }));
    KM3_CHECK_EQ(GroupState(f.handle, 1).error, 0);
    for (const auto id : {5u, 6u}) {
        const auto state = MotionModeState(f.handle, id);
        KM3_CHECK(state.reference_complete); KM3_CHECK(state.arrival_observed);
        const auto member = MemberState(f.handle, 1, id);
        KM3_CHECK(state.final_reference_tx_us > member.first_start_tx_us);
        KM3_CHECK(member.diagnostics.matched_reply_mono_us > state.final_reference_tx_us);
        // Repeating the final normal HOLD must not move the comparison boundary.
        const auto first_final = state.final_reference_tx_us;
        KM3_REQUIRE(Wait([&] {
            return MemberState(f.handle, 1, id).diagnostics.matched_reply_mono_us >
                   member.diagnostics.matched_reply_mono_us;
        }));
        KM3_CHECK_EQ(MotionModeState(f.handle, id).final_reference_tx_us, first_final);
    }
}
KM3_TEST(b_motion_mode_active_acquisition_rejected_by_locked_execute_state) {
    Fixture f(0, 1, true, {}, {}, {}, 30000, nullptr, true);
    f.force_test_cleanup = true;
    f.b->drop_mask = uint64_t{1} << 6;
    KM3_REQUIRE(km3_lift_multi_acquire_p65_disabled(f.handle, 919, 2) == 0);
    const auto request = ModeRequest({6});
    KM3_CHECK_EQ(km3_lift_multi_set_b_motion_mode(f.handle, &request), 2002);
    KM3_REQUIRE(Wait([&] { return !GroupState(f.handle, 1).execute_active; }));
    KM3_CHECK_EQ(MotionModeState(f.handle, 6).mode, 0u);
}
KM3_TEST(b_motion_mode_unselected_stop_and_expired_boundary_reject_all_and_log_actual_result) {
    for (const bool expired : {false, true}) {
        std::atomic<bool> arm{false};
        Fixture* fixture = nullptr;
        auto hooks = std::make_shared<MultiRuntimeTestHooks>();
        hooks->before_b_motion_mode = [&] {
            if (arm && fixture && MotionModeState(fixture->handle, 6).pending && arm.exchange(false)) {
                if (expired)
                    SleepUntilMonotonic(MonotonicUs() + 160000);
                else
                    KM3_CHECK_EQ(km3_lift_multi_request(fixture->handle, 1, 5, KM3_LIFT_STOP, 0, 0, 0), 0);
            }
        };
        Fixture f(0, 2, true, hooks, {}, {}, 30000, nullptr, true);
        fixture = &f;
        KM3_REQUIRE(f.Acquire()); KM3_REQUIRE(f.EnableAll(1)); KM3_REQUIRE(StableB(f));
        auto request = ModeRequest({6});
        arm = true;
        KM3_REQUIRE(km3_lift_multi_set_b_motion_mode(f.handle, &request) == 0);
        KM3_REQUIRE(MotionModesFinished(f.handle, request, 0));
        const auto state = MotionModeState(f.handle, 6);
        KM3_CHECK(state.result != 0); KM3_CHECK_EQ(state.mode, 0u);
        KM3_CHECK_EQ(MotionModeState(f.handle, 5).mode, 0u);
        KM3_REQUIRE(Wait([&] {
            std::ifstream log(f.directory + "/B/id-6/operations.jsonl");
            const std::string contents((std::istreambuf_iterator<char>(log)), {});
            return contents.find("\"action\":103") != std::string::npos &&
                   contents.find("\"motion_mode_result\":" + std::to_string(state.result)) != std::string::npos;
        }));
    }
}
KM3_TEST(b_motion_mode_rejects_unselected_special_transaction_and_transport_unknown) {
    for (const bool transport_failure : {false, true}) {
        Fixture f(0, 2, true, {}, {}, {}, 30000, nullptr, true);
        f.force_test_cleanup = true;
        KM3_REQUIRE(f.Acquire()); KM3_REQUIRE(f.EnableAll(1)); KM3_REQUIRE(StableB(f));
        if (!transport_failure) {
            // Drop the sibling's explicitly requested FD observation. Its public
            // queued action completes before the driver pending special does.
            f.b->drop_mask = uint64_t{1} << 5;
            KM3_REQUIRE(f.Action(1, 5, 3, 0, 0, 2));
            KM3_REQUIRE(Wait([&] { return MemberState(f.handle, 1, 5).diagnostics.pending_msgid; }, 20000));
        }
        auto request = ModeRequest({6});
        KM3_REQUIRE(km3_lift_multi_set_b_motion_mode(f.handle, &request) == 0);
        if (transport_failure)
            f.b->inject_unknown = true;
        KM3_REQUIRE(MotionModesFinished(f.handle, request, 0));
        const auto state = MotionModeState(f.handle, 6);
        KM3_CHECK_EQ(state.mode, 0u);
        KM3_CHECK_EQ(state.result, transport_failure ? 2004 : 2005);
    }
}
KM3_TEST_MAIN()
