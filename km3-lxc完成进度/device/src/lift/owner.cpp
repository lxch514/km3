#include "owner.hpp"
#include "km3/clock.hpp"
#include "km3/lift/multi_bus.hpp"
#include "km3/lift/multi_joint_bus.hpp"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <pthread.h>

namespace km3::lift {
namespace {
namespace p65 = drivers::p65max_s;
using driver::Phase;
using driver::Validity;
using driver::CompletionBasis;
constexpr unsigned PairedSlot(unsigned physical) { return physical == 1 ? 0 : 1; }
std::uint32_t Word(const CanFrame& f) {
    return std::uint32_t{f.data[4]} | (std::uint32_t{f.data[5]} << 8) |
        (std::uint32_t{f.data[6]} << 16) | (std::uint32_t{f.data[7]} << 24);
}
bool Download(const CanFrame& f) { return (f.data[0] & 0xe0) == 0x20; }
bool QuickStop(const CanFrame& f) {
    return Download(f) && f.data[1] == 0x40 && f.data[2] == 0x60 && f.data[3] == 0 &&
        (Word(f) & 0xffff) == 2;
}
std::uint8_t PoweredMask(const ChannelRuntimeConfig& c) {
    std::uint8_t m = 0;
    for (auto id : c.powered_joint_ids) m |= 1u << (id - 1);
    return m;
}
ErrorCode ErrorOr(ErrorCode e, ErrorCode fallback = ErrorCode::ECommandRejected) {
    return e == ErrorCode::Ok ? fallback : e;
}
}
BindingConfiguration MakeBindingConfiguration(const InstanceRuntimeConfig& c, IpcGeneration g) {
    BindingConfiguration b;
    b.instance = c.instance_id;
    b.generation = g;
    b.position_operation = c.model == RuntimeModel::Pmmp ? driver::Operation::SetLiftPositionMm
                                                       : driver::Operation::SetLiftPositionDeg;
    b.minimum = c.model == RuntimeModel::Pmmp ? c.pmmp.min_mm : c.p65.lift.deg.range_min;
    b.maximum = c.model == RuntimeModel::Pmmp ? c.pmmp.max_mm : c.p65.lift.deg.range_max;
    b.max_age_ms = static_cast<std::uint32_t>(std::min<std::uint64_t>(c.instance_max_age_us,
        c.model == RuntimeModel::Pmmp ? 300000 : c.p65.feedback_max_age_us) / 1000);
    b.on_position = c.enable_policy == LiftEnablePolicy::OnPosition;
    b.stop_policy_approved = c.stop_policy_approved;
    return b;
}
struct ChannelOwner::Impl {
    struct Axis;
    struct Physical final : ICanDevice {
        explicit Physical(Impl& parent) : owner(parent) {}
        const std::string& LogicalName() const noexcept override { return owner.channel.native.logical; }
        CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
        CanCapabilities Capabilities() const override { return {owner.physical == 0, 1000000, false, false}; }
        Status Open() noexcept override { return Status(ErrorCode::ECommandRejected); }
        Status Close() noexcept override { return Status(ErrorCode::ECommandRejected); }
        bool IsOpen() const noexcept override { return owner.TransportAvailable(); }
        DeviceStatus StatusOf() const override { DeviceStatus s; s.state = IsOpen() ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed; return s; }
        Status SetFilters(const std::vector<CanFilter>&) override { return Status(ErrorCode::ECommandRejected); }
        Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
        CanBusStats Stats() const override { return {}; }
        Status Send(const CanFrame& frame) noexcept override { return owner.SendPhysical(frame); }
        Result<CanFrame> Receive(int timeout) override { return owner.ReceivePhysical(timeout); }
        Impl& owner;
    };
    // Above demux: classify traffic and track complete current live calibration.
    // Actual-attempt accounting lives in Physical, BELOW the bus, never here.
    struct NodeGuard final : ICanDevice {
        NodeGuard(Impl& parent, Axis& member, ICanDevice& endpoint) : owner(parent), axis(member), node(endpoint) {}
        const std::string& LogicalName() const noexcept override { return node.LogicalName(); }
        CanBackend Backend() const noexcept override { return node.Backend(); }
        CanCapabilities Capabilities() const override { return node.Capabilities(); }
        Status Open() noexcept override { return node.Open(); }
        Status Close() noexcept override { return Status(ErrorCode::ECommandRejected); }
        bool IsOpen() const noexcept override { return node.IsOpen(); }
        DeviceStatus StatusOf() const override { return node.StatusOf(); }
        Status SetFilters(const std::vector<CanFilter>&) override { return Status(ErrorCode::ECommandRejected); }
        Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
        CanBusStats Stats() const override { return {}; }
        Status Send(const CanFrame& f) noexcept override;
        Result<CanFrame> Receive(int timeout) override;
        Impl& owner; Axis& axis; ICanDevice& node;
    };
    // 显式使能/失能是一次性动作：发一帧，等到想看到的使能位就终结这条命令。
    enum class EnableAction { None, Enabling, Disabling };
    struct Axis {
        InstanceRuntimeConfig config;
        MailboxBinding* binding;
        std::unique_ptr<ICanDevice> endpoint;
        std::unique_ptr<NodeGuard> guarded;
        std::unique_ptr<pmp4010::LinearSession> pmmp;
        std::unique_ptr<p65::Controller> p65;
        bool opened = false, open_attempted = false, live_calibration = false;
        std::array<std::uint32_t, 4> calibration{};
        unsigned calibration_mask = 0;
        std::uint64_t window_first = 0, complete_first = 0, complete_last = 0;
        std::uint64_t native_feedback = 0, sample_seq = 0, raw_rx = 0;
        driver::DriverSnapshot snapshot{};
        MailCommand authority{};
        bool active = false, sent = false, native_queued = false;
        bool own_enable = false, first_hold = false, target_set = false;
        bool stop_hold = false, tombstone = false, advice_handled = false;
        // Prepared native setpoints are proposals. Retain the last target whose
        // aggregate actually reached parent Send, including an Unknown outcome.
        bool has_admitted_target = false;
        double admitted_target_deg = 0;
        EnableAction enable_action = EnableAction::None;
        std::uint64_t enable_deadline = 0;
        MailStop stop{};
        bool stop_active = false, stop_sent = false;
        std::uint64_t attempts = 0, stop_attempts = 0, target_sample_floor = 0;
        // Persistent original authorization survives terminal confirmation solely
        // for final-target carry; it is never extended by native deadlines.
        bool has_authority = false;
        explicit Axis(const OwnerAxis& a) : config(a.configuration), binding(a.binding) {}
    };
    enum class Context { Observation, Ordinary, ApprovedStop };
    struct PendingEvent { Axis* axis = nullptr; driver::CommandTicket ticket = 0; Phase phase = Phase::Failed;
        ErrorCode error = ErrorCode::EDeviceError; CompletionBasis basis = CompletionBasis::Unconfirmed;
        const char* detail = nullptr; bool has_raw = false; std::uint32_t raw = 0; };
    unsigned physical;
    ChannelRuntimeConfig channel;
    ModuleSignals& signals;
    OwnerTransport& transport;
    Physical facade;
    std::unique_ptr<lift_bench::MultiNodeBus> nodes;
    std::unique_ptr<lift_bench::MultiP65Slots> slots;
    std::unique_ptr<lift_bench::MultiJointBus> joints;
    std::vector<std::unique_ptr<Axis>> axes;
    std::array<std::array<std::uint64_t, 16>, 128> a_rx_times{};
    std::array<unsigned, 128> a_rx_head{}, a_rx_count{};
    // Timestamp FIFO mirrors each demux queue. Cross-node pumping cannot make
    // an old frame fresh merely because its node consumes it later.
    std::array<std::array<std::uint64_t, 32>, 6> b_rx_times{};
    std::array<unsigned, 6> b_rx_head{}, b_rx_count{};
    std::array<PendingEvent, 108> undelivered{};
    unsigned pending_count = 0;
    bool final_drained = false;
    std::atomic<bool> ready{false};
    std::atomic<std::uint64_t> action_attempts{0}, read_attempts{0};
    std::atomic<bool> fenced{false};
    ErrorCode channel_error = ErrorCode::Ok;
    Context context = Context::Observation;
    Axis* current = nullptr;
    bool aggregate_admitted = false;
    ChannelOwner::TestHooks hooks{};
    Impl(unsigned p, ChannelRuntimeConfig c, std::vector<OwnerAxis> input,
         ModuleSignals& s, OwnerTransport& t)
        : physical(p), channel(std::move(c)), signals(s), transport(t), facade(*this) {
        if (physical == 1) nodes = std::make_unique<lift_bench::MultiNodeBus>(facade);
        else {
            slots = std::make_unique<lift_bench::MultiP65Slots>(PoweredMask(channel));
            joints = std::make_unique<lift_bench::MultiJointBus>(facade, *slots);
        }
        for (const auto& a : input) {
            axes.push_back(std::make_unique<Axis>(a));
            auto& axis = *axes.back();
            axis.snapshot.instance_id = axis.config.instance_id;
            const auto generation = axis.binding->Generation();
            std::copy(generation.boot.begin(), generation.boot.end(), axis.snapshot.boot_id.bytes);
            axis.snapshot.max_age_ms = axis.binding->Configuration().max_age_ms;
            axis.snapshot.validity = Validity::Missing;
            axis.snapshot.error = ErrorCode::EDeviceOffline;
            if (physical == 1) {
                axis.endpoint = nodes->Endpoint(axis.config.pmmp.node_id);
                axis.guarded = std::make_unique<NodeGuard>(*this, axis, *axis.endpoint);
                axis.pmmp = std::make_unique<pmp4010::LinearSession>(*axis.guarded, axis.config.pmmp);
            } else {
                axis.endpoint = joints->Endpoint(axis.config.p65.joint_id);
                axis.p65 = std::make_unique<p65::Controller>(*axis.endpoint, axis.config.p65);
            }
        }
    }
    bool TransportAvailable() const noexcept {
        return !signals.closing.load() && signals.failure.load() == static_cast<int>(ErrorCode::Ok) &&
            transport.Failure() == ErrorCode::Ok;
    }
    void SharedFailure() {
        const auto e = transport.Failure();
        if (e != ErrorCode::Ok) signals.failure.store(static_cast<int>(e));
    }
    void Event(Axis& a, driver::CommandTicket t, Phase p, ErrorCode e,
               const char* detail, CompletionBasis basis = CompletionBasis::Unconfirmed) {
        PendingEvent event{&a, t, p, e, basis, detail, a.snapshot.has_manufacturer_error, a.snapshot.manufacturer_error};
        if (!pending_count && a.binding->OwnerEvent(t, p, e, basis, detail, event.has_raw, event.raw)) return;
        // Legal credits cap this at 4*27. An impossible physical queue failure
        // retains the full event and fences actions; never silently discard it.
        if (pending_count < undelivered.size()) undelivered[pending_count++] = event;
        Fence(ErrorCode::EDeviceError);
    }
    void Flush() {
        unsigned consumed = 0;
        while (consumed < pending_count) {
            const auto& e = undelivered[consumed];
            if (!e.axis->binding->OwnerEvent(e.ticket, e.phase, e.error, e.basis, e.detail, e.has_raw, e.raw)) break;
            ++consumed;
        }
        for (unsigned i = consumed; i < pending_count; ++i) undelivered[i - consumed] = undelivered[i];
        pending_count -= consumed;
    }
    void Finish(Axis& a, ErrorCode e, const char* detail) {
        if (!a.active) return;
        Event(a, a.authority.ticket, a.attempts ? Phase::Unknown : Phase::Failed, ErrorOr(e), detail);
        a.active = false;
    }
    void MarkSent(Axis& a) {
        if (a.active && a.attempts && !a.sent) {
            Event(a, a.authority.ticket, Phase::Sent, ErrorCode::Ok, "parent IPC action attempt; SDK/CAN outcome unproved");
            a.sent = true;
        }
    }
    void Fence(ErrorCode e) {
        if (!fenced.exchange(true)) {
            channel_error = ErrorOr(e);
            for (auto& a : axes) {
                a->binding->OwnerRevoke(); a->tombstone = physical == 0;
                AxisHealth health;
                health.validity = a->snapshot.sample_seq ? Validity::Fault : Validity::Missing;
                health.error = channel_error; health.sample_seq = a->snapshot.sample_seq;
                health.sample_mono_us = a->snapshot.sample_mono_us;
                health.has_manufacturer_error = a->snapshot.has_manufacturer_error;
                health.manufacturer_error = a->snapshot.manufacturer_error;
                a->binding->OwnerHealth(health); // immediate even with snapshot ring full
            }
        }
        ready.store(false);
    }
    bool Ordinary(Axis& a, std::uint64_t now) const {
        return !fenced.load() && !a.tombstone && a.has_authority &&
            a.binding->Configuration().on_position && a.config.stop_policy_approved &&
            a.binding->Authorized(a.authority, now);
    }
    bool AAdmission(Axis& a, const CanFrame& f) {
        if (!TransportAvailable() || fenced.load() || f.extended || f.remote || f.fd ||
            f.bitrate_switch || f.dlc != 8 || f.id != 0x600u + a.config.pmmp.node_id)
            return false;
        if (f.data[0] == 0x40 || f.data[0] == 0x80) return true;  // upload/client abort only
        if (!Download(f)) return false;
        if (context == Context::ApprovedStop) return a.config.stop_policy_approved && QuickStop(f);
        if (context != Context::Ordinary || !Ordinary(a, MonotonicUs()) || !a.live_calibration ||
            a.calibration_mask != 15) return false;
        const auto calibration = a.pmmp->Calibration();
        const auto& s = a.pmmp->Snapshot();
        // These values are assigned only after all FOUR successful live reads.
        // A failure never promotes the getter retained by a previous refresh.
        if (calibration.encoder_increments != a.calibration[0] ||
            calibration.encoder_motor_revolutions != a.calibration[1] ||
            calibration.gear_motor_revolutions != a.calibration[2] ||
            calibration.gear_output_revolutions != a.calibration[3] ||
            !ValidatePmmpLiveConfig(a.config, calibration) || !s.online || s.fault || s.warning || s.active_alarm ||
            !a.complete_first || MonotonicUs() < a.complete_first ||
            MonotonicUs() - a.complete_first > a.config.instance_max_age_us ||
            MonotonicUs() - a.complete_first > 300000) return false;
        return true;
    }
    Status SendPhysical(const CanFrame& f) noexcept {
        if (hooks.before_physical_admission && (physical == 0 || Download(f)))
            hooks.before_physical_admission(hooks.context);
        if (physical == 1) {
            if (!current || !AAdmission(*current, f)) return Status(ErrorCode::ECommandRejected);
            if (Download(f)) {
                ++action_attempts;
                if (context == Context::Ordinary) ++current->attempts;
                else if (context == Context::ApprovedStop) ++current->stop_attempts;
            } else ++read_attempts;
        } else {
            if (!aggregate_admitted || !f.fd || f.extended || f.remote || f.dlc != 64 ||
                f.bitrate_switch != channel.bitrate_switch)
                return Status(ErrorCode::ECommandRejected);
            ++action_attempts;
        }
        // This is an actual parent IPC call below demux, not proof that the
        // helper SDK accepted a frame, nor a proof of CAN or mechanical action.
        auto status = transport.Send(PairedSlot(physical), f);
        SharedFailure();
        return status;
    }
    Result<CanFrame> ReceivePhysical(int timeout) {
        // Module IPC is nonblocking. MultiNodeBus supplies its original bounded
        // SDO wait. No transport deadline, original lease or timestamp is renewed.
        const auto deadline = MonotonicUs() + std::uint64_t(std::max(timeout, 0)) * 1000;
        do {
            if (!TransportAvailable()) return Result<CanFrame>::Err(ErrorCode::EDeviceOffline);
            auto f = transport.Receive(PairedSlot(physical));
            SharedFailure();
            if (f) {
                const auto now = MonotonicUs();
                if (physical == 1 && f.value().id >= 0x580 && f.value().id <= 0x5ff) {
                    const auto id = f.value().id & 0x7f;
                    if (a_rx_count[id] == 16) { Fence(ErrorCode::EDeviceBusy); return Result<CanFrame>::Err(ErrorCode::EDeviceBusy); }
                    a_rx_times[id][(a_rx_head[id] + a_rx_count[id]++) % 16] = now;
                } else if (physical == 0 && f.value().id >= 1 && f.value().id <= 6) {
                    const auto id = f.value().id - 1;
                    if (b_rx_count[id] == 32) { Fence(ErrorCode::EDeviceBusy); return Result<CanFrame>::Err(ErrorCode::EDeviceBusy); }
                    b_rx_times[id][(b_rx_head[id] + b_rx_count[id]++) % 32] = now;
                }
                return f;
            }
            if (f.code() != ErrorCode::ECommandTimeout || !timeout || MonotonicUs() >= deadline) return f;
            std::this_thread::yield();
        } while (true);
    }
    void Publish(Axis& a, Validity validity, ErrorCode error, bool healthy) {
        auto& s = a.snapshot;
        s.validity = s.sample_seq ? validity : Validity::Missing;
        s.error = error;
        // Age must cover the whole genuine required observation window.
        if (s.sample_seq && healthy && (MonotonicUs() < s.sample_mono_us ||
            MonotonicUs() - s.sample_mono_us > std::uint64_t{s.max_age_ms} * 1000)) {
            s.validity = Validity::Stale; s.error = ErrorCode::ECommandTimeout; healthy = false;
        }
        if (fenced.load()) { s.validity = s.sample_seq ? Validity::Fault : Validity::Missing; s.error = channel_error; healthy = false; }
        AxisHealth h;
        h.validity = s.validity; h.error = s.error;
        h.ready = healthy && TransportAvailable(); h.sample_seq = s.sample_seq; h.sample_mono_us = s.sample_mono_us;
        h.has_manufacturer_error = s.has_manufacturer_error; h.manufacturer_error = s.manufacturer_error;
        a.binding->OwnerHealth(h);
        // Ring saturation drops only this update. Immediate invalid health is
        // independently visible; unchanged native samples never get new times.
        (void)a.binding->OwnerSnapshot(s);
    }
    void PublishA(Axis& a, Status status) {
        const auto& n = a.pmmp->Snapshot();
        if (n.feedback_us && n.feedback_us != a.native_feedback && a.complete_first && a.complete_last) {
            a.native_feedback = n.feedback_us;
            auto& s = a.snapshot;
            s.sample_seq = ++a.sample_seq; s.sample_mono_us = a.complete_first; s.received_mono_us = a.complete_last;
            s.timestamp_source = driver::TimestampSource::HostReceive;
            s.measured_fields = driver::FieldMask(driver::ValueField::PositionMm) |
                driver::FieldMask(driver::ValueField::PositionCounts) | driver::FieldMask(driver::ValueField::Enabled) |
                driver::FieldMask(driver::ValueField::SpeedMps);
            s.measured.position_mm = static_cast<float>(n.position_mm); s.measured.position_counts = n.position_counts;
            s.measured.enabled = n.enabled; s.measured.speed_mps = static_cast<float>(n.velocity_mm_s / 1000);
            s.has_manufacturer_error = n.fault_status_valid;
            s.manufacturer_error = n.fault_status_valid ? n.fault_code : 0;
        }
        const bool healthy = status && a.live_calibration && n.online && !n.fault && !n.warning && !n.active_alarm &&
            ValidatePmmpLiveConfig(a.config, a.pmmp->Calibration()).ok();
        Publish(a, healthy ? Validity::Valid : n.fault || n.warning || n.active_alarm ? Validity::Fault : Validity::Stale,
            healthy ? ErrorCode::Ok : n.fault || n.warning || n.active_alarm ? ErrorCode::EDeviceError :
                ErrorOr(status.code(), ErrorCode::EInvalidConfig), healthy);
    }
    void TakeMail(Axis& a) {
        MailCommand m;
        if (!a.active && a.binding->OwnerTakeCommand(m)) {
            a.authority = m; a.has_authority = a.active = true;
            a.sent = false; a.attempts = 0; a.target_set = false; a.stop_hold = false;
            // 上一条使能动作可能被停止或通道错误打断，新命令必须从干净状态开始。
            a.enable_action = EnableAction::None; a.enable_deadline = 0;
            Event(a, m.ticket, Phase::Accepted, ErrorCode::Ok, "owner accepted original lease");
        }
        MailStop stop;
        if (!a.stop_active && a.binding->OwnerTakeStop(stop)) {
            a.stop = stop; a.stop_active = true; a.stop_sent = false; a.stop_attempts = 0;
            Event(a, stop.ticket, Phase::Accepted, ErrorCode::Ok, "owner copied immutable stop request");
        }
    }
    void CompleteStop(Axis& a, ErrorCode error, const char* detail) {
        if (!a.stop_active) return;
        if (a.stop_attempts && !a.stop_sent) {
            Event(a, a.stop.ticket, Phase::Sent, ErrorCode::Ok, "parent IPC stop attempt; SDK/CAN outcome unproved");
            a.stop_sent = true;
        }
        Event(a, a.stop.ticket, Phase::Unknown, ErrorOr(error), detail);
        a.stop_active = false; a.stop_attempts = 0;
    }
    void AStop(Axis& a) {
        a.binding->OwnerRevoke();
        const auto saved = context; context = Context::ApprovedStop; current = &a;
        const auto st = a.pmmp->Stop();
        context = saved;
        PublishA(a, st);
        CompleteStop(a, ErrorOr(st.code()), "no_stop_predicate: native QuickStop is not mechanical stop confirmation");
    }
    void StepA() {
        for (auto& item : axes) {
            auto& a = *item; current = &a; context = Context::Observation;
            TakeMail(a);
            if (!TransportAvailable() || fenced.load()) {
                MarkSent(a); Finish(a, ErrorCode::EDeviceOffline, "module/channel unavailable; motion outcome unknown");
                CompleteStop(a, ErrorCode::EDeviceOffline, "no_stop_predicate: module unavailable");
                PublishA(a, Status(ErrorCode::EDeviceOffline)); continue;
            }
            Status observed(ErrorCode::EDeviceOffline);
            if (!a.open_attempted) {
                a.open_attempted = true;
                observed = a.pmmp->Open();
                const auto& n = a.pmmp->Snapshot();
                // A complete initial observation can report an alarm as a health
                // error while the native session remains open for observation.
                const bool observed_alarm = n.online && n.fault_status_valid && !n.quarantined &&
                    ((observed.code() == ErrorCode::ECommandRejected && n.active_alarm && !n.fault) ||
                     (observed.code() == ErrorCode::EDeviceError && n.fault));
                a.opened = observed.ok() || observed_alarm;
            }
            else if (a.opened) observed = a.pmmp->Poll();
            PublishA(a, observed);
            const auto advice = a.pmmp->Snapshot().stop_advice;
            if (advice.state != pmp4010::LinearStopActionState::Requested) a.advice_handled = false;
            if (advice.state == pmp4010::LinearStopActionState::Requested && !a.advice_handled) {
                a.advice_handled = true; a.binding->OwnerRevoke();
                MarkSent(a); Finish(a, ErrorCode::ECommandRejected, "native requested stop; original work revoked");
                if (a.config.stop_policy_approved) AStop(a);
            }
            if (a.stop_active) {
                MarkSent(a); Finish(a, ErrorCode::ECommandRejected, "revoked by explicit stop");
                if (a.config.stop_policy_approved) AStop(a);
                else CompleteStop(a, ErrorCode::ECommandRejected, "no_stop_predicate: stop policy absent");
                continue;
            }
            if (!a.active) continue;
            if (!Ordinary(a, MonotonicUs())) {
                MarkSent(a); Finish(a, ErrorCode::ECommandRejected, "original lease/epoch/live gate rejected");
                // Only a separately triggered owner safety policy after a real
                // action may schedule Stop; a rejected/expired unsent goal cannot.
                if (a.attempts && a.config.stop_policy_approved) AStop(a);
                continue;
            }
            if (!a.target_set) {
                context = Context::Ordinary;
                auto st = a.pmmp->Enable();
                PublishA(a, st);
                if (st && Ordinary(a, MonotonicUs())) {
                    // 命令带了速度就用命令的速度，没带才回到实例配置。
                    const double speed_mm_s = a.authority.command.payload.speed_mm_s > 0.0F
                                                  ? static_cast<double>(a.authority.command.payload.speed_mm_s)
                                                  : a.config.speed_mm_s;
                    auto review = a.pmmp->Review(a.authority.command.payload.value, false, speed_mm_s);
                    PublishA(a, Status(review.code()));
                    if (review && Ordinary(a, MonotonicUs())) {
                        st = a.pmmp->Execute(review.value());
                        PublishA(a, st);
                        if (st) {
                            a.target_set = true; a.target_sample_floor = a.sample_seq;
                            a.snapshot.target_fields = driver::FieldMask(driver::ValueField::PositionMm);
                            a.snapshot.target.position_mm = static_cast<float>(review.value().target_mm);
                        }
                    } else st = Status(ErrorOr(review.code()));
                }
                context = Context::Observation;
                MarkSent(a);
                if (!st || !a.target_set) {
                    Finish(a, ErrorOr(st.code()), "native action failed; parent-attempt ledger retained");
                    if (a.attempts && a.config.stop_policy_approved) AStop(a);
                }
            } else {
                const auto& n = a.pmmp->Snapshot();
                if (a.sample_seq > a.target_sample_floor && !n.moving && n.enabled &&
                    std::abs(n.position_mm - a.authority.command.payload.value) <= a.config.pmmp.position_tolerance_mm &&
                    (n.statusword & 0x400) && Ordinary(a, MonotonicUs())) {
                    Event(a, a.authority.ticket, Phase::Confirmed, ErrorCode::Ok, "fresh native feedback reached target", CompletionBasis::FeedbackReached);
                    a.active = false;
                }
            }
        }
        current = nullptr;
    }
    void PublishB(Axis& a, Status status, std::uint64_t now) {
        const auto n = a.p65->Snapshot(now);
        // Native's sample counter advances only on accepted raw RX. Physical
        // timestamps are captured before MultiJointBus queues that frame.
        if (n.sample_seq != a.sample_seq && n.has_feedback) {
            a.sample_seq = n.sample_seq;
            auto& s = a.snapshot;
            s.sample_seq = n.sample_seq; s.sample_mono_us = s.received_mono_us = a.raw_rx;
            s.timestamp_source = driver::TimestampSource::HostReceive;
            s.measured_fields = driver::FieldMask(driver::ValueField::PositionDeg) | driver::FieldMask(driver::ValueField::Enabled) |
                driver::FieldMask(driver::ValueField::TemperatureC) | driver::FieldMask(driver::ValueField::Voltage);
            s.measured.position_deg = static_cast<float>(n.position_deg); s.measured.enabled = n.enabled;
            s.measured.temperature_c = static_cast<float>(n.feedback.temperature_c); s.measured.voltage_v = n.feedback.voltage_v;
            s.has_manufacturer_error = true; s.manufacturer_error = n.feedback.status;
        }
        if (a.has_admitted_target && a.snapshot.sample_seq) {
            a.snapshot.target_fields = driver::FieldMask(driver::ValueField::PositionDeg);
            a.snapshot.target.position_deg = static_cast<float>(a.admitted_target_deg);
        }
        const bool good = status && n.has_feedback && n.fresh && !n.fault && !n.safety_latched && n.error == ErrorCode::Ok;
        Publish(a, good ? Validity::Valid : n.fault || n.safety_latched ? Validity::Fault : Validity::Stale,
            good ? ErrorCode::Ok : ErrorOr(n.error, ErrorOr(status.code(), ErrorCode::EDeviceOffline)), good);
    }
    void ConsumeBRxTimes(Axis& a, std::uint64_t before, std::uint64_t after) {
        const auto id = a.config.p65.joint_id - 1;
        // Prepare drains its whole joint queue. Native may reject unmatched raw
        // frames, so conservatively timestamp an accepted sample with the oldest
        // frame in this drain, never with the later method-completion time.
        if (after != before && b_rx_count[id]) a.raw_rx = b_rx_times[id][b_rx_head[id]];
        b_rx_head[id] = (b_rx_head[id] + b_rx_count[id]) % 32;
        b_rx_count[id] = 0;
    }
    bool BProvenance(Axis& a, std::uint64_t now) const {
        const bool fresh_stop = a.stop_hold && a.config.stop_policy_approved &&
            a.snapshot.validity == Validity::Valid && a.snapshot.sample_seq && now >= a.snapshot.sample_mono_us &&
            now - a.snapshot.sample_mono_us <= std::uint64_t{a.snapshot.max_age_ms} * 1000;
        return !a.tombstone && (fresh_stop || Ordinary(a, now));
    }
    bool BGate(const std::array<p65::PreparedTransmission, 4>& prepared,
               const lift_bench::MultiP65Batch& batch, std::uint64_t now) {
        if (!TransportAvailable() || fenced.load() || slots->WorkingSetInvalid() || slots->Uncertain()) return false;
        std::array<p65::CarryPermit, 6> permits{};
        for (std::size_t i = 0; i < axes.size(); ++i) {
            auto& a = *axes[i];
            if (!BProvenance(a, now)) return false;
            if (prepared[i].token) {
                if (!a.p65->ValidatePrepared(prepared[i].token, now)) return false;
            } else permits[a.config.p65.joint_id - 1] = a.p65->CarryAuthorization(now);
        }
        return slots->ValidateCarry(batch, permits).ok();
    }
    void CancelB(const std::array<p65::PreparedTransmission, 4>& prepared,
                 const lift_bench::MultiP65Batch* batch, ErrorCode error) {
        if (batch) (void)slots->Cancel(*batch);
        for (std::size_t i = 0; i < axes.size(); ++i)
            if (prepared[i].token) (void)axes[i]->p65->CancelPrepared(prepared[i].token);
        // CancelPrepared can requeue FC. Permanent same-generation tombstones
        // make that latent queue unreachable. No reconstruct/re-enable/carry.
        Fence(error);
    }
    void SafetyStopB(Axis& a, std::uint64_t now) {
        a.binding->OwnerRevoke();
        const auto n = a.p65->Snapshot(now);
        if (!a.config.stop_policy_approved || !a.own_enable || !a.first_hold ||
            !n.has_feedback || !n.fresh || !n.enabled || n.fault || n.safety_latched ||
            !a.snapshot.sample_seq || now < a.snapshot.sample_mono_us ||
            now - a.snapshot.sample_mono_us > std::uint64_t{a.snapshot.max_age_ms} * 1000) {
            Fence(ErrorCode::ECommandRejected);
            CompleteStop(a, ErrorCode::ECommandRejected, "no_stop_predicate: no current-generation HOLD anchor");
            return;
        }
        const auto st = a.p65->Stop(now);
        if (!st) {
            Fence(st.code()); CompleteStop(a, st.code(), "no_stop_predicate: native HOLD refused");
        } else {
            a.stop_hold = true; a.has_authority = false; a.target_set = false;
        }
    }
    // 使能/失能：一条命令只排队一次特殊帧，等到反馈里的使能位就终结；不推进位置。
    // 按键本身就是人工确认，所以准入时一并给出 reviewed/confirmed，不另设二次确认。
    void StepEnable(Axis& a, std::uint64_t now) {
        const bool want = a.authority.command.payload.enabled;
        auto n = a.p65->Snapshot(now);
        const bool observed = n.has_feedback && n.fresh && n.enabled == want;
        if (a.enable_action == EnableAction::None) {
            // 已经是想要的状态就直接确认，不再多发一帧。
            if (observed) {
                Event(a, a.authority.ticket, Phase::Confirmed, ErrorCode::Ok,
                      want ? "already enabled" : "already disabled", CompletionBasis::FeedbackReached);
                a.active = false; a.has_authority = false;
                if (want) a.own_enable = true;
                else { a.own_enable = false; a.first_hold = false; a.target_set = false;
                       a.stop_hold = false; a.native_queued = false; }
                return;
            }
            if (!Ordinary(a, now)) {
                Finish(a, ErrorCode::ECommandRejected, "enable/disable lease or live gate rejected");
                a.has_authority = false;
                return;
            }
            const auto st = want ? a.p65->Enable(now) : a.p65->Disable(now, true, true);
            if (!st) {
                Finish(a, st.code(), want ? "native enable refused" : "native disable refused");
                a.has_authority = false;
                return;
            }
            // 已经排了真实特殊帧，停止与撤销都要按"轴上有排程"处理。
            a.native_queued = true;
            a.enable_action = want ? EnableAction::Enabling : EnableAction::Disabling;
            // 特殊帧有固定的应答期限，这里只给一个观察上限，不按距离或速度推算。
            a.enable_deadline = now + 1000000;
            return;
        }
        if (observed) {
            Event(a, a.authority.ticket, Phase::Confirmed, ErrorCode::Ok,
                  want ? "enable observed in feedback" : "disable observed in feedback",
                  CompletionBasis::FeedbackReached);
            // 使能/失能是独立动作：结束即撤授权，不留下会被判过期的在途 lease。
            a.active = false; a.enable_action = EnableAction::None; a.has_authority = false;
            if (want) {
                a.own_enable = true;
            } else {
                // 失能即断电松轴：旧 HOLD、目标与排程全部作废，也不会被自动重新使能。
                a.own_enable = false; a.first_hold = false; a.target_set = false;
                a.stop_hold = false; a.native_queued = false;
            }
            return;
        }
        if (now >= a.enable_deadline) {
            Finish(a, ErrorCode::ECommandTimeout,
                   want ? "enable feedback not observed" : "disable feedback not observed");
            a.enable_action = EnableAction::None; a.has_authority = false;
        }
    }
    void StepB() {
        auto now = MonotonicUs();
        for (auto& item : axes) TakeMail(*item);
        if (!TransportAvailable()) Fence(ErrorCode::EDeviceOffline);
        if (!fenced.load()) { const auto p = joints->Pump(); if (!p) Fence(p.code()); }
        // Revocations are handled before Prepare, so a canceled ordinary final
        // target cannot escape through a newly prepared/cached carry slot.
        for (auto& item : axes) {
            auto& a = *item;
            if (a.stop_active) {
                Finish(a, ErrorCode::ECommandRejected, "revoked by explicit stop");
                if (a.native_queued || a.own_enable) SafetyStopB(a, now);
                else CompleteStop(a, ErrorCode::ECommandRejected, "no_stop_predicate: no owned HOLD; zero action");
            } else if (a.has_authority && !Ordinary(a, now)) {
                Finish(a, ErrorCode::ECommandTimeout, "original lease/epoch/live gate expired");
                if (a.native_queued || a.own_enable) SafetyStopB(a, now);
                else a.has_authority = false;
            }
        }
        if (fenced.load()) {
            for (auto& item : axes) { auto& a = *item; Finish(a, channel_error, "B channel permanently fenced; no FC resurrection");
                CompleteStop(a, channel_error, "no_stop_predicate: B channel fenced"); PublishB(a, Status(channel_error), now); }
            return;
        }
        std::array<p65::PreparedTransmission, 4> prepared{};
        for (std::size_t i = 0; i < axes.size(); ++i) {
            auto& a = *axes[i];
            // 使能/失能命令先结算；它不推进位置，但仍要参与共帧发送。
            const bool enable_command =
                a.authority.command.operation == driver::Operation::SetLiftEnabled;
            if (a.active && enable_command) StepEnable(a, now);
            auto n = a.p65->Snapshot(now);
            // Exactly one native final target, after real enabled reply AND the
            // first actual common all-HOLD. No host incremental trajectory.
            if (a.active && !enable_command && a.own_enable && a.first_hold && !a.target_set && n.holding &&
                n.matched_reply_count && Ordinary(a, now)) {
                const auto review = a.p65->ReviewTargetDeg(a.authority.command.payload.value, now);
                const auto st = review ? a.p65->SetTargetDeg(review.value().target_deg, now) : Status(review.code());
                if (!st) { Finish(a, st.code(), "native target review refused"); SafetyStopB(a, now); }
                else { a.target_set = true; a.target_sample_floor = n.sample_seq; }
            }
            const auto before = a.p65->Snapshot(now).sample_seq;
            const auto st = a.p65->PrepareTick(now, slots->NextMsgid(), &prepared[i]);
            const auto after = a.p65->Snapshot(now).sample_seq;
            ConsumeBRxTimes(a, before, after);
            PublishB(a, st, now);
            if (!st && st.code() != ErrorCode::EDeviceBusy) { CancelB(prepared, nullptr, st.code()); break; }
        }
        if (fenced.load()) return;
        bool any_prepared = false;
        for (std::size_t i = 0; i < axes.size(); ++i) any_prepared |= prepared[i].token != 0;
        if (!any_prepared) {
            // External staging is independent of native Enable. All powered
            // disabled members lacking genuine carry need their OWN original
            // on_position lease and fresh safe disabled state before ANY FC.
            bool cohort = true, needs_enable = false;
            now = MonotonicUs();
            for (auto& item : axes) {
                auto& a = *item;
                const auto n = a.p65->Snapshot(now);
                if (a.p65->CarryAuthorization(now).allowed && BProvenance(a, now)) continue;
                if (a.own_enable) { cohort = false; continue; }
                needs_enable = true;
                if (!Ordinary(a, now) || !n.has_feedback || !n.fresh || n.enabled || n.fault || n.safety_latched ||
                    n.error != ErrorCode::Ok || !a.snapshot.sample_seq ||
                    now - a.snapshot.sample_mono_us > a.config.instance_max_age_us) cohort = false;
            }
            if (cohort && needs_enable) {
                for (auto& item : axes) {
                    auto& a = *item;
                    if (a.own_enable) continue;
                    if (!a.p65->Enable(now)) { Fence(ErrorCode::ECommandRejected); break; }
                    a.native_queued = true;
                }
                if (!fenced.load()) {
                    for (std::size_t i = 0; i < axes.size(); ++i) {
                        const auto st = axes[i]->p65->PrepareTick(now, slots->NextMsgid(), &prepared[i]);
                        if (!st) { CancelB(prepared, nullptr, st.code()); break; }
                    }
                }
            }
        }
        if (fenced.load()) return;
        std::array<lift_bench::MultiP65Candidate, 4> candidates{};
        std::array<p65::CarryPermit, 6> permits{};
        std::size_t count = 0;
        for (std::size_t i = 0; i < axes.size(); ++i) {
            auto& a = *axes[i];
            if (prepared[i].token) candidates[count++] = {a.config.p65.joint_id, prepared[i].token, prepared[i].frame};
            else if (BProvenance(a, MonotonicUs())) permits[a.config.p65.joint_id - 1] = a.p65->CarryAuthorization(MonotonicUs());
        }
        if (!count) return;
        const auto built = slots->Build(candidates.data(), count, permits);
        if (!built) { CancelB(prepared, nullptr, built.code()); return; }
        auto batch = built.value(); batch.frame.bitrate_switch = channel.bitrate_switch;
        if (hooks.before_common_admission) hooks.before_common_admission(hooks.context);
        now = MonotonicUs();
        if (!BGate(prepared, batch, now)) { CancelB(prepared, &batch, ErrorCode::ECommandRejected); return; }
        // This ONE gate freezes the entire common frame. A Stop after it cannot
        // retract one participant from an irreversible aggregate admission.
        for (std::size_t i = 0; i < axes.size(); ++i)
            if (prepared[i].token && !axes[i]->p65->AdmitPrepared(prepared[i].token, now)) {
                // Pure validation above guarantees this without intervening
                // native calls. Fail closed if the invariant is ever violated.
                Fence(ErrorCode::EDeviceError); return;
            }
        aggregate_admitted = true;
        const auto actual = facade.Send(batch.frame);
        aggregate_admitted = false;
        (void)slots->Complete(batch, actual);
        for (std::size_t i = 0; i < axes.size(); ++i) {
            auto& a = *axes[i];
            if (!prepared[i].token) continue;
            const auto offset = 2 + 10 * (a.config.p65.joint_id - 1);
            const bool fc = batch.frame.data[offset + 9] == 0xfc &&
                std::all_of(batch.frame.data.begin() + offset, batch.frame.data.begin() + offset + 9,
                            [](std::uint8_t b) { return b == 0xff; });
            // The single parent Send has been attempted. Its result cannot
            // undo admission, and is not proof of SDK/CAN/mechanical execution.
            // Commit only this prepared ordinary target; canceled proposals and
            // safety HOLD never overwrite the preceding admitted target.
            if (a.target_set && !a.stop_hold && !fc) {
                a.admitted_target_deg = a.p65->Snapshot(MonotonicUs()).target_deg;
                a.has_admitted_target = true;
            }
            (void)a.p65->CompletePrepared(prepared[i].token, actual);
            if (a.stop_hold) ++a.stop_attempts;
            else ++a.attempts;
            MarkSent(a);
            if (fc) a.own_enable = actual.ok();
            else if (!a.target_set && a.own_enable && actual) a.first_hold = true;
            if (a.stop_active && a.stop_hold) CompleteStop(a, ErrorCode::ECommandRejected, "no_stop_predicate: native HOLD only");
            if (!actual) Finish(a, actual.code(), "shared aggregate Send failed; every candidate has same Unknown outcome");
            // Publishing a committed target does not advance the measurement
            // counter or its raw RX time. Recheck authorization AFTER the
            // synchronous Send, using a real current observation/linearization
            // time rather than the earlier irrevocable common-admission time.
            const auto completed = MonotonicUs();
            PublishB(a, actual, completed);
            const auto observed = MonotonicUs();
            const auto n = a.p65->Snapshot(observed);
            const bool authorized_now = Ordinary(a, observed) && a.snapshot.sample_seq &&
                observed >= a.snapshot.sample_mono_us &&
                observed - a.snapshot.sample_mono_us <= a.config.instance_max_age_us;
            if (a.active && !authorized_now)
                Finish(a, ErrorCode::ECommandTimeout, "original lease/epoch/instance freshness expired during aggregate Send");
            if (a.active && a.target_set && n.native_arrival_observed && n.stationary_observed && n.sample_seq > a.target_sample_floor && authorized_now) {
                Event(a, a.authority.ticket, Phase::Confirmed, ErrorCode::Ok, "native matched stable400ms feedback reached final target", CompletionBasis::FeedbackReached);
                a.active = false;
            }
        }
        if (!actual) Fence(actual.code());
    }
    void FinalDrain() {
        for (auto& item : axes) {
            auto& a = *item; TakeMail(a);
            MarkSent(a); Finish(a, ErrorCode::EDeviceOffline, "shutdown final drain; outcome unconfirmed");
            CompleteStop(a, ErrorCode::EDeviceOffline, "no_stop_predicate: shutdown; no implicit action");
            MailCommand m;
            while (a.binding->OwnerTakeCommand(m)) {
                Event(a, m.ticket, Phase::Accepted, ErrorCode::Ok, "accepted during producer seal");
                Event(a, m.ticket, Phase::Failed, ErrorCode::EDeviceOffline, "sealed before physical admission");
            }
            Publish(a, Validity::Fault, ErrorCode::EDeviceOffline, false);
        }
        Flush(); ready.store(false);
    }
    void Step() {
        SharedFailure(); Flush();
        if (signals.final_drain_requested.load()) { FinalDrain(); final_drained = true; return; }
        if (pending_count) return;
        if (physical == 1) StepA(); else StepB();
        bool all = !axes.empty() && !fenced.load() && TransportAvailable();
        for (const auto& a : axes) all = all && a->snapshot.validity == Validity::Valid;
        ready.store(all);
    }
    void Run() {
        sched_param p{};
        if (::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &p) != 0) Fence(ErrorCode::EPermission);
        auto next = MonotonicUs();
        for (;;) {
            Step();
            if (final_drained) break;
            // Absolute cadence independent of Host.Tick; skip missed slots.
            const auto now = MonotonicUs();
            do { next += 10000; } while (next <= now);
            timespec deadline{static_cast<time_t>(next / 1000000), static_cast<long>((next % 1000000) * 1000)};
            while (::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, nullptr) == EINTR) {}
        }
    }
};
Status ChannelOwner::Impl::NodeGuard::Send(const CanFrame& f) noexcept {
    if (!owner.AAdmission(axis, f)) return Status(ErrorCode::ECommandRejected);
    owner.current = &axis;
    return node.Send(f);
}
Result<CanFrame> ChannelOwner::Impl::NodeGuard::Receive(int timeout) {
    auto f = node.Receive(timeout);
    if (!f) { if (f.code() != ErrorCode::ECommandTimeout || timeout) axis.live_calibration = false; return f; }
    if (f.value().id != 0x580u + axis.config.pmmp.node_id || f.value().dlc != 8) return f;
    const auto id = axis.config.pmmp.node_id;
    std::uint64_t received = 0;
    if (owner.a_rx_count[id]) {
        received = owner.a_rx_times[id][owner.a_rx_head[id]];
        owner.a_rx_head[id] = (owner.a_rx_head[id] + 1) % 16; --owner.a_rx_count[id];
    }
    const auto& frame = f.value();
    const auto index = unsigned(frame.data[1]) | (unsigned(frame.data[2]) << 8);
    if ((frame.data[0] & 0xe0) == 0x40 && received) {
        int part = -1;
        if (index == 0x608f && frame.data[3] == 1) part = 0;
        if (index == 0x608f && frame.data[3] == 2) part = 1;
        if (index == 0x6091 && frame.data[3] == 1) part = 2;
        if (index == 0x6091 && frame.data[3] == 2) part = 3;
        if (part == 0) { axis.calibration_mask = 0; axis.live_calibration = false; axis.window_first = received; }
        if (part >= 0) {
            axis.calibration[part] = Word(frame); axis.calibration_mask |= 1u << part;
            if (axis.calibration_mask == 15) axis.live_calibration = true;
        }
        if (index == 0x1001 && axis.calibration_mask == 15) {
            axis.complete_first = axis.window_first; axis.complete_last = received;
        }
    } else if (frame.data[0] == 0x80) axis.live_calibration = false;
    return f;
}
ChannelOwner::ChannelOwner(unsigned p, ChannelRuntimeConfig c, std::vector<OwnerAxis> axes,
                           ModuleSignals& signals, OwnerTransport& t)
    : impl_(std::make_unique<Impl>(p, std::move(c), std::move(axes), signals, t)) {}
ChannelOwner::~ChannelOwner() { JoinOnManagement(); }
void ChannelOwner::StartOnManagement() { thread_ = std::thread([this] { impl_->Run(); }); }
void ChannelOwner::JoinOnManagement() {
    if (thread_.joinable()) thread_.join();
    // Stop mail can be admitted before transport Open/readiness. Such an owner
    // never starts a native thread, but management still owes its terminal.
    if (impl_->signals.final_drain_requested.load() && !impl_->final_drained) {
        impl_->FinalDrain(); impl_->final_drained = true;
    }
}
bool ChannelOwner::Ready() const noexcept { return impl_->ready.load(); }
IsolatedTraceHealth ChannelOwner::TraceHealth() const noexcept { return impl_->transport.Trace(PairedSlot(impl_->physical)); }
void ChannelOwner::StepForTesting() { impl_->Step(); }
void ChannelOwner::SetTestHooks(TestHooks h) noexcept { impl_->hooks = h; }
std::uint64_t ChannelOwner::PhysicalActionAttemptsForTesting() const noexcept { return impl_->action_attempts.load(); }
std::uint64_t ChannelOwner::PhysicalReadAttemptsForTesting() const noexcept { return impl_->read_attempts.load(); }
bool ChannelOwner::TombstonedForTesting() const noexcept { return impl_->fenced.load(); }
pmp4010::LinearStopAdvice ChannelOwner::NativeStopAdviceForTesting() const noexcept {
    return impl_->axes.empty() || !impl_->axes[0]->pmmp ? pmp4010::LinearStopAdvice{} : impl_->axes[0]->pmmp->Snapshot().stop_advice;
}
}  // namespace km3::lift
