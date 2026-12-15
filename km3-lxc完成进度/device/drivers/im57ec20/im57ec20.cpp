#include "km3/drivers/im57ec20.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <linux/can/netlink.h>
#include <thread>
#include <utility>

#include "km3/canopen.hpp"
#include "km3/clock.hpp"

namespace km3::im57ec20 {
namespace {

constexpr std::uint32_t kRequest = 0x616, kReply = 0x596;
constexpr std::uint32_t kHeartbeat = 0x716, kEmcy = 0x096;
constexpr std::uint64_t kReadFreshUs = 1000000, kMotionFreshUs = 250000;
constexpr std::uint64_t kMotionPollUs = 100000, kMotionSdoUs = 8000;
constexpr std::uint16_t kAdmissionInitialPeriodMs = 1000;
#if defined(KM3_IM57EC20_FIELD_MOTION_BUILT) && KM3_IM57EC20_FIELD_MOTION_BUILT == 1
constexpr bool kFieldMotionBuilt = true;
#else
constexpr bool kFieldMotionBuilt = false;
#endif
constexpr std::uint64_t kMinStationarySpanUs = 20000;
constexpr std::uint16_t kWarning = 0x0080, kRemote = 0x0200, kTargetReached = 0x0400;
constexpr std::uint16_t kLimit = 0x0800, kSetpointAck = 0x1000, kFollowingError = 0x2000;
constexpr std::uint16_t kControlword = 0x6040, kQuickStopCommand = 0x0002;
constexpr std::uint16_t kFieldFaultCode = 0x603f;
// Lisan CANopen 4.05 p27 transition 11; p33 describes PP controlword bit 2.
constexpr std::uint16_t kCiaStatusMask = 0x03ff, kQuickStopStatus = 0x0217;
constexpr std::int8_t kProfilePosition = 1;

std::uint64_t Age(std::uint64_t now, std::uint64_t before) {
    return now >= before ? now - before : std::numeric_limits<std::uint64_t>::max();
}

std::uint64_t Distance(std::int32_t left, std::int32_t right) {
    const auto delta = std::int64_t{left} - right;
    return static_cast<std::uint64_t>(delta < 0 ? -delta : delta);
}

template <typename T>
T SignedBits(std::uint32_t raw) {
    constexpr auto max = std::numeric_limits<T>::max();
    constexpr auto modulus = std::uint64_t{2} * (std::uint64_t{max} + 1);
    return static_cast<T>(raw <= max ? std::int64_t{raw}
                                     : std::int64_t{raw} - static_cast<std::int64_t>(modulus));
}

DriveState DecodeState(std::uint16_t word) {
    switch (word & 0x004fu) {
    case 0x0000:
        return DriveState::NotReady;
    case 0x0040:
        return DriveState::Disabled;
    case 0x000f:
        return DriveState::FaultReaction;
    case 0x0008:
        return DriveState::Fault;
    }
    switch (word & 0x006fu) {
    case 0x0021:
        return DriveState::ReadyToSwitchOn;
    case 0x0023:
        return DriveState::SwitchedOn;
    case 0x0027:
        return DriveState::Enabled;
    case 0x0007:
        return DriveState::QuickStop;
    default:
        return DriveState::Unknown;
    }
}

bool OperationalState(DriveState state) {
    return state == DriveState::Disabled || state == DriveState::ReadyToSwitchOn ||
           state == DriveState::SwitchedOn || state == DriveState::Enabled;
}

bool LinkErrorsGrew(const CanBusStats& now, const CanBusStats& before,
                    const SocketCanLinkInfo& link, const SocketCanLinkInfo& last) {
    return now.tx_errors > before.tx_errors || now.rx_errors > before.rx_errors ||
           now.bus_off_count > before.bus_off_count ||
           link.tx_error_counter > last.tx_error_counter ||
           link.rx_error_counter > last.rx_error_counter || link.bus_error > last.bus_error ||
           link.error_warning > last.error_warning || link.error_passive > last.error_passive ||
           link.restarts != last.restarts;
}

bool NonEnabledFieldState(DriveState state) {
    return state == DriveState::Disabled || state == DriveState::ReadyToSwitchOn ||
           state == DriveState::SwitchedOn;
}

bool FieldLinkHealthy(const SocketCanLinkInfo& link) {
    return link.is_can && link.up && link.has_bitrate && link.bitrate == kBitrate &&
           link.has_state && link.state == CAN_STATE_ERROR_ACTIVE && link.has_stats &&
           link.has_berr_counter && link.has_interface_stats && link.tx_error_counter == 0 &&
           link.rx_error_counter == 0;
}

bool FieldLinkStable(const CanBusStats& stats, const CanBusStats& baseline,
                     const SocketCanLinkInfo& link, const SocketCanLinkInfo& base) {
    return stats.tx_errors == baseline.tx_errors && stats.rx_errors == baseline.rx_errors &&
           stats.bus_off_count == baseline.bus_off_count && link.bus_off == base.bus_off &&
           link.bus_error == base.bus_error && link.error_warning == base.error_warning &&
           link.error_passive == base.error_passive && link.restarts == base.restarts &&
           link.interface_stats_64 == base.interface_stats_64 &&
           link.rx_dropped == base.rx_dropped && link.rx_missed_errors == base.rx_missed_errors &&
           link.tx_errors == base.tx_errors && link.tx_dropped == base.tx_dropped;
}

Status Reject() {
    return Status(ErrorCode::ECommandRejected);
}

// Small user-facing simulation only. The deterministic unit test uses separate
// literal vectors and its own peer, so it doesn't validate this code against itself.
class DemoPeer {
public:
    static Status OnFrame(void* context, ReplayCan& bus, const CanFrame& frame) noexcept {
        return static_cast<DemoPeer*>(context)->OnFrame(bus, frame);
    }

private:
    Status OnFrame(ReplayCan& bus, const CanFrame& frame) noexcept {
        const auto now = MonotonicUs();
        if (heartbeat_us_ == 0 || now - heartbeat_us_ >= 1000000) {
            CanFrame heartbeat{};
            heartbeat.id = kHeartbeat;
            heartbeat.dlc = 1;
            heartbeat.data[0] = 5;
            if (!bus.Inject(heartbeat))
                return Status(ErrorCode::EDeviceBusy);
            heartbeat_us_ = now;
        }
        CanFrame reply = frame;
        reply.id = kReply;
        std::fill(reply.data.begin() + 4, reply.data.end(), 0);
        const auto index = std::uint16_t(frame.data[1] | (unsigned{frame.data[2]} << 8));
        if (frame.data[0] == 0x40) {
            std::uint32_t value = 0;
            reply.data[0] = 0x43;
            switch (index) {
            case 0x1018:
                value = frame.data[3] == 1 ? 0x04CD : 0x5AB9;
                break;
            case 0x1017:
                reply.data[0] = 0x4b;
                value = 1000;
                break;
            case 0x6041:
                reply.data[0] = 0x4b;
                value = status_;
                break;
            case 0x6061:
                reply.data[0] = 0x4f;
                value = 1;
                break;
            case 0x6064:
                value = position_;
                break;
            case 0x606c:
                value = 0;
                break;
            case 0x2150:
                reply.data[0] = 0x4b;
                value = 0x16;
                break;
            case 0x2151:
                reply.data[0] = 0x4b;
                value = 1;
                break;
            case 0x2180:
                reply.data[0] = 0x4b;
                value = 5;
                break;
            case 0x6081:
                value = velocity_;
                break;
            case 0x6083:
                value = accel_;
                break;
            case 0x6084:
                value = decel_;
                break;
            case 0x607a:
                value = target_;
                break;
            default:
                return Reject();
            }
            canopen::Encode32(reply.data.data() + 4, value);
        } else {
            const auto value = canopen::Decode32(frame.data.data() + 4);
            reply.data[0] = 0x60;
            switch (index) {
            case 0x6081:
                velocity_ = value;
                break;
            case 0x6083:
                accel_ = value;
                break;
            case 0x6084:
                decel_ = value;
                break;
            case 0x607a:
                target_ = value;
                break;
            case 0x6040:
                switch (value) {
                case 0x06:
                    status_ = 0x0231;
                    break;
                case 0x07:
                    status_ = 0x0233;
                    break;
                case 0x0f:
                    status_ = std::uint16_t((status_ & kTargetReached) | 0x0237);
                    break;
                case 0x3f:
                    position_ = target_;
                    status_ = 0x1637;
                    break;
                case 0x0002:
                    if ((status_ & 0x006f) != 0x0027)
                        return Reject();
                    status_ = 0x0217;
                    break;
                default:
                    return Reject();
                }
                break;
            default:
                return Reject();
            }
        }
        return bus.Inject(reply) ? Status::Ok() : Status(ErrorCode::EDeviceBusy);
    }

    std::uint64_t heartbeat_us_ = 0;
    std::uint32_t position_ = 0, target_ = 0, velocity_ = 0, accel_ = 0, decel_ = 0;
    std::uint16_t status_ = 0x0250;
};

}  // namespace

ReplayCan::ReplayCan(Handler handler, void* context) noexcept
    : handler_(handler), context_(context) {}

bool ReplayCan::Inject(const CanFrame& frame) noexcept {
    if (!opened_ || count_ == queue_.size())
        return false;
    queue_[(head_ + count_) % queue_.size()] = frame;
    ++count_;
    return true;
}

void ReplayCan::SetStats(CanBusStats stats) noexcept {
    stats_ = stats;
}

void ReplayCan::SetFieldLinkInfo(SocketCanLinkInfo link) noexcept {
    link_ = link;
}

void ReplayCan::SetIdleReceiveHandler(IdleReceiveHandler handler, void* context) noexcept {
    idle_handler_ = handler;
    idle_context_ = context;
}

Status ReplayCan::Open() noexcept {
    if (!handler_)
        return Status(ErrorCode::EInvalidConfig);
    opened_ = true;
    return Status::Ok();
}

Status ReplayCan::Close() noexcept {
    opened_ = false;
    head_ = count_ = 0;
    return Status::Ok();
}

DeviceStatus ReplayCan::StatusOf() const {
    DeviceStatus status{};
    status.state = opened_ ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed;
    return status;
}

Status ReplayCan::Send(const CanFrame& frame) noexcept {
    if (!opened_)
        return Status(ErrorCode::EDeviceOffline);
    const auto result = handler_(context_, *this, frame);
    if (result)
        ++stats_.tx_frames;
    else
        ++stats_.tx_errors;
    return result;
}

Result<CanFrame> ReplayCan::Receive(int timeout_ms) {
    if (!opened_)
        return Result<CanFrame>::Err(ErrorCode::EDeviceOffline);
    if (timeout_ms < 0)
        return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    if (count_ == 0 && timeout_ms > 0 && idle_handler_)
        idle_handler_(idle_context_, *this);
    if (count_ == 0) {
        if (timeout_ms > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
        return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
    }
    const auto result = queue_[head_];
    head_ = (head_ + 1) % queue_.size();
    --count_;
    ++stats_.rx_frames;
    return Result<CanFrame>::Ok(result);
}

class Driver::Impl {
private:
    // The only receive path, including SdoClient's queue drain before every
    // transaction. SDO, heartbeat and EMCY are dispatched together. It also
    // enforces the wire firewall before any HAL send.
    class Lane final : public ICanDevice {
    public:
        explicit Lane(Impl& owner) : owner_(owner) {}
        const std::string& LogicalName() const noexcept override {
            return owner_.bus_->LogicalName();
        }
        CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
        CanCapabilities Capabilities() const override { return {}; }
        Status Open() noexcept override { return Reject(); }
        Status Close() noexcept override { return Reject(); }
        bool IsOpen() const noexcept override { return owner_.bus_->IsOpen(); }
        DeviceStatus StatusOf() const override { return owner_.bus_->StatusOf(); }
        Status SetFilters(const std::vector<CanFilter>&) override { return Reject(); }
        CanBusStats Stats() const override { return owner_.bus_->Stats(); }
        Status RecoverFromBusOff() override { return Reject(); }

        void Prepare(std::uint16_t index, std::uint8_t sub, std::uint8_t size, bool download,
                     bool stop, std::uint64_t deadline) {
            index_ = index;
            sub_ = sub;
            size_ = size;
            download_ = download;
            stop_ = stop;
            deadline_ = deadline;
            outstanding_ = false;
        }

        bool Outstanding() const noexcept { return outstanding_; }

        Status AwaitHeartbeat(std::uint64_t deadline) {
            Prepare(0, 0, 1, false, false, deadline);
            const auto now = MonotonicUs();
            if (now >= deadline)
                return Status(ErrorCode::ECommandTimeout);
            const auto wait_ms = static_cast<int>((deadline - now + 999) / 1000);
            return Status(ReceiveFrames(wait_ms, true).code());
        }

        Status Send(const CanFrame& frame) noexcept override {
            const auto cmd = download_ ? 0x23u | ((4u - size_) << 2) : 0x40u;
            if (frame.id != kRequest || frame.extended || frame.remote || frame.fd ||
                frame.dlc != 8 || frame.data[0] != cmd || !EchoMatches(frame) || outstanding_ ||
                owner_.diag_.quarantined ||
                (download_ && (!WriteObjectAllowed(frame) || !owner_.WritesAllowed(stop_))) ||
                (!stop_ && owner_.StopPending())) {
                // Shared SdoClient can normally emit protocol-abort and
                // segmented frames. This device permits neither.
                return Reject();
            }
            // SdoClient drained the same lane immediately before this call.
            // Recheck admission against any reboot/alarm or expiry during that drain.
            if (!download_ && owner_.require_passive_admission_) {
                if (owner_.AdmissionFault())
                    return Status(ErrorCode::EDeviceError);
                if (!owner_.AdmissionValid(owner_.Now()))
                    return Status(ErrorCode::ECommandTimeout);
            }
            if (MonotonicUs() >= deadline_)
                return Status(ErrorCode::ECommandTimeout);
            if (download_ && !stop_ && !owner_.FieldDownloadAllowed())
                return Reject();
            if (!stop_ && owner_.StopPending())
                return Reject();
            outstanding_ = true;  // ambiguous even if the HAL reports a send failure
            const auto sent = owner_.bus_->Send(frame);
            if (sent)
                owner_.Trace(true, frame);
            return sent;
        }

        Result<CanFrame> Receive(int timeout_ms) override {
            return ReceiveFrames(timeout_ms, false);
        }

    private:
        bool WriteObjectAllowed(const CanFrame& frame) const noexcept {
            if (index_ == kControlword && size_ == 2 && sub_ == 0) {
                const auto command = std::uint16_t(frame.data[4] | (unsigned{frame.data[5]} << 8));
                if (stop_)
                    return command == kQuickStopCommand;
                return command == 0x06 || command == 0x07 || command == 0x0f || command == 0x3f;
            }
            return !stop_ && sub_ == 0 && size_ == 4 &&
                   (index_ == 0x607a || index_ == 0x6081 || index_ == 0x6083 || index_ == 0x6084);
        }

        Result<CanFrame> ReceiveFrames(int timeout_ms, bool await_heartbeat) {
            const auto end = std::min(
                deadline_, MonotonicUs() + std::uint64_t{1000} * static_cast<unsigned>(timeout_ms));
            for (unsigned budget = 0; budget < 128; ++budget) {
                if (timeout_ms > 0 && MonotonicUs() >= end)
                    break;
                const auto now = MonotonicUs();
                const auto remaining = timeout_ms == 0 || now >= end ? 0 : (end - now + 999) / 1000;
                auto rx = owner_.bus_->Receive(static_cast<int>(remaining));
                if (!rx)
                    return rx;
                const auto& frame = rx.value();
                owner_.Trace(false, frame);
                const bool within_window = timeout_ms == 0 || MonotonicUs() < end;
                const bool event = owner_.Observe(frame, owner_.accept_heartbeat_ &&
                                                             (!await_heartbeat || within_window));
                if (await_heartbeat) {
                    if (owner_.AdmissionFault())
                        return Result<CanFrame>::Err(ErrorCode::EDeviceError);
                    if (within_window && event && owner_.AdmissionValid(owner_.Now()))
                        return rx;
                    continue;
                }
                if (event || timeout_ms == 0 || !outstanding_)
                    continue;
                if (frame.id != kReply || !owner_.IsPeerFrame(frame))
                    continue;
                // An identifiable late 603F:00 reply cannot satisfy a different
                // object transfer. Discard it even if its length is malformed.
                if (owner_.field_fault_rejected_ && (stop_ || owner_.diag_.motion == Motion::Stopping) &&
                    index_ != kFieldFaultCode && frame.dlc >= 4 &&
                    frame.data[1] == 0x3f && frame.data[2] == 0x60 && frame.data[3] == 0)
                    continue;
                if (frame.dlc != 8)
                    return Result<CanFrame>::Err(ErrorCode::EDeviceError);
                if (!EchoMatches(frame))
                    continue;
                const auto cmd = download_ ? 0x60u : 0x43u | ((4u - size_) << 2);
                if (frame.data[0] != cmd && frame.data[0] != 0x80)
                    return Result<CanFrame>::Err(ErrorCode::EDeviceError);
                return rx;
            }
            return Result<CanFrame>::Err(timeout_ms == 0 ? ErrorCode::EDeviceBusy
                                                         : ErrorCode::ECommandTimeout);
        }

        bool EchoMatches(const CanFrame& frame) const noexcept {
            return frame.data[1] == (index_ & 0xffu) && frame.data[2] == (index_ >> 8) &&
                   frame.data[3] == sub_;
        }

        Impl& owner_;
        std::uint64_t deadline_ = 0;
        std::uint16_t index_ = 0;
        std::uint8_t sub_ = 0, size_ = 0;
        bool download_ = false, stop_ = false, outstanding_ = false;
    };

    enum class Step : std::uint8_t {
        Power,
        WaitReady,
        WaitSwitchedOn,
        WaitEnabled,
        Speed,
        Accel,
        Decel,
        Target,
        VerifySpeed,
        VerifyAccel,
        VerifyDecel,
        VerifyTarget,
        ClearEdge,
        Trigger,
        WaitAck,
        WaitClear,
        Track
    };

    enum class StopGate : std::uint8_t { Closed, Ready, Pending };

public:
    explicit Impl(Target target, Options options, bool field_session = false)
        : options_(options), target_(std::move(target)), real_(MakeEndpoint(target_)), bus_(&real_),
          field_session_(field_session), require_passive_admission_(true), lane_(*this),
          sdo_(lane_) {}

    explicit Impl(SimulationTag, Options options)
        : options_(options), real_(BusEndpoint{}), replay_(&DemoPeer::OnFrame, &demo_),
          bus_(&replay_), simulated_(true), lane_(*this), sdo_(lane_) {}

    Impl(ReplayCan& replay, Options options, Clock clock, ReplayAdmission admission,
         bool field_session = false)
        : options_(options), real_(BusEndpoint{}), bus_(&replay), simulated_(true),
          field_session_(field_session), field_replay_(field_session ? &replay : nullptr),
          require_passive_admission_(field_session ||
                                     admission == ReplayAdmission::PassiveHeartbeat),
          clock_(clock ? clock : &MonotonicUs), lane_(*this), sdo_(lane_) {}

    Impl(ProductionSessionTag, ICanDevice& lane, Options options, LinkProbe probe,
         void* probe_context, std::optional<ProductionProfile> profile)
        : options_(options), real_(BusEndpoint{}), bus_(&lane), production_(true),
          profile_(std::move(profile)), link_probe_(probe), link_probe_context_(probe_context),
          require_passive_admission_(true), lane_(*this), sdo_(lane_) {}

    Status Open() {
        if (field_session_ && !simulated_ && (!kFieldMotionBuilt || !FieldDownloadAllowed()))
            return Reject();
        if (!simulated_ && !production_ &&
            (target_.interface_name != "can1" || target_.node != kNode ||
             target_.bitrate != kBitrate))
            return Status(ErrorCode::EInvalidConfig);
        if (options_.read_timeout_ms == 0 || options_.read_timeout_ms > 200)
            return Status(ErrorCode::EInvalidConfig);
        if (BoundedSession() && options_.read_timeout_ms > kMaxFieldWireBudgetMs)
            return Status(ErrorCode::EInvalidConfig);
        if (production_ &&
            (!link_probe_ || bus_->Backend() != CanBackend::SocketCan ||
             (profile_ && (!options_.allow_field_download || !ProductionProfileValid(*profile_)))))
            return Status(ErrorCode::EInvalidConfig);
        if (opened_)
            return Status::Ok();
        if (diag_.quarantined || diag_.motion == Motion::StopUnknown || field_fault_rejected_)
            return Status(ErrorCode::EDeviceBusy);
        if (production_) {
            if (!bus_->IsOpen())
                return Status(ErrorCode::EDeviceOffline);
        } else {
            if (bus_->IsOpen())
                return Status(ErrorCode::EDeviceBusy);
            const auto filters = bus_->SetFilters(
                {{kReply, kStandardMask}, {kHeartbeat, kStandardMask}, {kEmcy, kStandardMask}});
            if (!filters)
                return filters;
            const auto status = bus_->Open();
            if (!status)
                return status;
        }
        opened_ = true;
        diag_ = {};
        diag_.health = Health::Missing;
        diag_.motion_supported = MotionBackendQualified();
        active_identity_ = false;
        stop_source_state_ = DriveState::Unknown;
        last_poll_us_ = 0;
        accept_heartbeat_ = false;
        needs_initial_drain_ = true;
        terminal_ = false;
        stop_was_attempted_ = false;
        armed_ = false;
        linked_ = false;
        link_failed_ = event_invalid_ = false;
        identity_streak_ = 0;
        touched_control_ = false;
        field_link_baseline_present_ = false;
        field_initial_streak_ = 0;
        next_field_target_ = 0;
        production_baseline_streak_ = 0;
        production_reposition_ = false;
        if (!CheckLink(BoundedSession() ? MonotonicUs() + 1000u * options_.read_timeout_ms : 0)) {
            if (!production_)
                (void)bus_->Close();
            opened_ = false;
            diag_.health = Health::Fault;
            diag_.last_error = ErrorCode::EDeviceError;
            return Status(diag_.last_error);
        }
        if (MotionBackendQualified())
            stop_gate_.store(StopGate::Ready);
        return Status::Ok();
    }

    Snapshot GetSnapshot() const {
        auto snapshot = diag_;
        snapshot.control_attempted = touched_control_;
        const auto now = Now();
        const auto max_age =
            armed_ || diag_.motion == Motion::Stopping ? kMotionFreshUs : kReadFreshUs;
        snapshot.fresh = opened_ && snapshot.health == Health::Ready &&
                         ValidHeartbeat(now, snapshot.last_good.heartbeat_period_ms) &&
                         snapshot.last_good.sequence != 0 &&
                         Age(now, snapshot.last_good.started_us) < max_age;
        if (snapshot.health == Health::Ready && !snapshot.fresh)
            snapshot.health = Health::Stale;
        return snapshot;
    }

    Status Poll() {
        const auto wire_started = MonotonicUs();
        auto field_deadline =
            BoundedSession() ? wire_started + 1000u * options_.read_timeout_ms : 0;
        if (!opened_)
            return Status(ErrorCode::EDeviceOffline);
        if (diag_.quarantined && !(production_ && StopPending()))
            return Status(ErrorCode::EDeviceBusy);
        if (StopPending())
            return ServiceStop();
        if (field_fault_rejected_ && diag_.motion != Motion::Stopping)
            return Reject();
        const auto now = Now();
        const bool supervise = armed_ || Active() || diag_.motion == Motion::Stopping;
        if (supervise && Age(now, last_poll_us_) > kMotionPollUs)
            return Fail(ErrorCode::ECommandTimeout);
        if (Active() && (now >= motion_deadline_us_ || now >= permit_.expires_us))
            return Fail(ErrorCode::ECommandTimeout);
        if (diag_.motion == Motion::Stopping && now >= stop_deadline_us_)
            return Fail(ErrorCode::ECommandTimeout);
        if (BoundedSession() && Active()) {
            const auto remaining_motion = std::min(motion_deadline_us_, permit_.expires_us) - now;
            field_deadline = std::min(field_deadline, wire_started + remaining_motion);
        } else if (BoundedSession() && diag_.motion == Motion::Stopping) {
            field_deadline = std::min(field_deadline, wire_started + (stop_deadline_us_ - now));
        }
        if (needs_initial_drain_ || Age(now, last_poll_us_) >= kReadFreshUs) {
            InvalidateHeartbeat();
            accept_heartbeat_ = false;
            lane_.Prepare(0, 0, 1, false, false, MonotonicUs());
            const auto drained = lane_.Receive(0);
            if (drained.code() != ErrorCode::ECommandTimeout)
                return Fail(drained.ok() ? ErrorCode::EDeviceError : drained.code());
            accept_heartbeat_ = true;
            needs_initial_drain_ = false;
        }
        last_poll_us_ = now;
        if (!CheckLink(field_deadline))
            return Fail(ErrorCode::EDeviceError);
        const auto wire_deadline =
            BoundedSession()
                ? field_deadline
                : MonotonicUs() + (supervise ? kMotionPollUs : 1000u * options_.read_timeout_ms);
        if (require_passive_admission_) {
            if (AdmissionFault())
                return Fail(ErrorCode::EDeviceError);
            if (!AdmissionValid(Now())) {
                if (supervise)
                    return Fail(ErrorCode::ECommandTimeout);
                auto admission_deadline = wire_deadline;
                if (BoundedSession()) {
                    // Leave part of the same pass budget for fresh link evidence
                    // following a quiet passive window.
                    const auto remain_from = MonotonicUs();
                    admission_deadline = remain_from < wire_deadline
                                             ? remain_from + (wire_deadline - remain_from) / 2
                                             : remain_from;
                }
                const auto admission = lane_.AwaitHeartbeat(admission_deadline);
                if (!CheckLink(field_deadline) || AdmissionFault())
                    return Fail(ErrorCode::EDeviceError);
                if (!admission && admission.code() != ErrorCode::ECommandTimeout)
                    return Fail(admission.code());
                // This poll is passive only. Even a heartbeat arriving at the
                // deadline deserves a full SDO budget on the next call.
                MarkWaitingForHeartbeat(admission.code());
                return Status::Ok();
            }
        }
        Feedback next{};
        next.started_us = now;
        const auto pass = ReadFeedback(next, wire_deadline, supervise);
        if (StopPending())
            return ServiceStop();
        if (!pass)
            return Fail(pass.code());
        if (!CheckLink(field_deadline))
            return Fail(ErrorCode::EDeviceError);
        if (BoundedSession() && MonotonicUs() >= wire_deadline)
            return Fail(ErrorCode::ECommandTimeout);
        if (!bus_->IsOpen() || Age(Now(), now) > (supervise ? kMotionPollUs : kReadFreshUs))
            return Fail(ErrorCode::ECommandTimeout);
        if (diag_.emcy_code != 0 || event_invalid_)
            return Fail(ErrorCode::EDeviceError);
        next.received_us = Now();
        if (next.configured_node != kNode || next.bitrate_code != 5 || next.address_source > 1)
            return Fail(ErrorCode::EInvalidConfig);
        if (next.drive_state == DriveState::Fault ||
            next.drive_state == DriveState::FaultReaction ||
            next.drive_state == DriveState::Unknown)
            return Fail(ErrorCode::EDeviceError);
        if (!ValidHeartbeat(next.received_us, next.heartbeat_period_ms)) {
            if (supervise)
                return Fail(ErrorCode::ECommandTimeout);
            MarkWaitingForHeartbeat(ErrorCode::ECommandTimeout);
            return Status::Ok();
        }
        if (field_session_ && (armed_ || diag_.motion == Motion::Stopping) &&
            (!FieldFeedbackEligible(next, field_permit_) ||
             (diag_.motion == Motion::Idle && !NonEnabledFieldState(next.drive_state))))
            return Fail(ErrorCode::EDeviceError);
        if (profile_ && diag_.motion == Motion::Reached &&
            (!ProtectionEligible(next, *profile_) || next.drive_state != DriveState::Enabled ||
             Distance(next.position_raw, hold_pos_) > permit_.target_tolerance_raw ||
             Distance(next.speed_raw, 0) > permit_.zero_speed_tolerance_raw))
            return Fail(ErrorCode::EDeviceError);
        // The observer has the raw replies even when they fail a gate above.
        // Only publish coherent, eligible telemetry as the monotonic last-good sample.
        next.sequence = diag_.last_good.sequence + 1;
        diag_.last_good = next;
        diag_.last_error = ErrorCode::Ok;
        diag_.sdo_abort = 0;
        diag_.health = Health::Ready;
        identity_streak_ = std::min(2u, identity_streak_ + 1u);
        if (field_session_)
            field_initial_streak_ = NonEnabledFieldState(next.drive_state)
                                        ? std::min(2u, field_initial_streak_ + 1u)
                                        : 0;
        if (profile_ && !Active() && diag_.motion != Motion::Stopping)
            UpdateProductionBaseline(next);
        if (diag_.motion == Motion::Stopping)
            return VerifyStop(next);
        if (Active())
            return Advance(next, wire_deadline);
        if (armed_ && (!MotionEvidence(Now()) || Now() >= permit_.expires_us ||
                       !PositionSafe(next.position_raw, permit_) ||
                       Distance(next.position_raw, hold_pos_) > permit_.target_tolerance_raw ||
                       Distance(next.speed_raw, 0) > permit_.zero_speed_tolerance_raw ||
                       !TrackTravel(next.position_raw)))
            return Fail(ErrorCode::EDeviceError);
        return Status::Ok();
    }

    Status Arm(const MotionPermit& permit) {
        if (field_session_ || production_)
            return Reject();
        return ArmMotion(permit);
    }

    Status ArmField(const MotionPermit& motion, const FieldPermit& field) {
        if (!field_session_ || !FieldDownloadAllowed() || field_ticket_consumed_ ||
            !field_link_baseline_present_ ||
            field_initial_streak_ < 2 || !PermitValid(motion, Now()) ||
            !FieldPermitValid(motion, field) || !FieldFeedbackEligible(diag_.last_good, field) ||
            !AtApprovedStart(diag_.last_good, motion, field))
            return Reject();
        const auto armed = ArmMotion(motion);
        if (!armed)
            return armed;
        field_permit_ = field;
        field_ticket_consumed_ = true;
        return Status::Ok();
    }

    Status ArmMotion(const MotionPermit& permit) {
        if (!MotionBackendQualified() || !opened_ || armed_ || terminal_ ||
            diag_.motion != Motion::Idle || StopPending() || !MotionEvidence(Now()) ||
            !PermitValid(permit, Now()))
            return Reject();
        if (!PositionSafe(diag_.last_good.position_raw, permit) ||
            Distance(diag_.last_good.speed_raw, 0) > permit.zero_speed_tolerance_raw)
            return Reject();
        permit_ = permit;
        cumulative_ = 0;
        hold_pos_ = last_pos_ = diag_.last_good.position_raw;
        armed_ = true;
        return Status::Ok();
    }

    Status MoveAbsolute(std::int32_t target_raw) {
        const auto now = Now();
        if (production_ || !MotionBackendQualified() || !FieldDownloadAllowed() || !armed_ ||
            terminal_ || StopPending() ||
            (diag_.motion != Motion::Idle && diag_.motion != Motion::Reached) ||
            now >= permit_.expires_us || Age(now, last_poll_us_) > kMotionPollUs ||
            !MotionEvidence(now))
            return Reject();
        const auto& fb = diag_.last_good;
        if (field_session_ &&
            (next_field_target_ >= field_permit_.target_count ||
             field_permit_.targets_raw[next_field_target_] != target_raw ||
             (next_field_target_ == 0
                  ? (!NonEnabledFieldState(fb.drive_state) ||
                     !AtApprovedStart(fb, permit_, field_permit_))
                  : (diag_.motion != Motion::Reached || fb.drive_state != DriveState::Enabled))))
            return Reject();
        const auto travel = Distance(fb.position_raw, target_raw);
        if (!PositionSafe(fb.position_raw, permit_) || !PositionSafe(target_raw, permit_) ||
            Distance(fb.speed_raw, 0) > permit_.zero_speed_tolerance_raw ||
            travel <= permit_.target_tolerance_raw || travel > permit_.max_single_travel_raw ||
            cumulative_ + travel > permit_.max_total_travel_raw)
            return Reject();
        StartPosition(target_raw, now);
        if (field_session_)
            ++next_field_target_;
        return Status::Ok();
    }

    Status BeginProductionPosition(std::int32_t target_raw, std::uint64_t deadline_us) {
        const auto now = Now();
        if (!profile_ || !opened_ || armed_ || terminal_ || StopPending() ||
            !FieldDownloadAllowed() || !MotionEvidence(now) ||
            Age(now, last_poll_us_) > kMotionPollUs || production_baseline_streak_ < 2 ||
            deadline_us <= now)
            return Reject();
        const bool reposition = diag_.motion == Motion::Reached;
        const auto& fb = diag_.last_good;
        if (reposition ? (fb.drive_state != DriveState::Enabled || !touched_control_)
                       : (diag_.motion != Motion::Idle || !NonEnabledFieldState(fb.drive_state)))
            return Reject();
        const auto& motion = profile_->motion;
        const auto travel = Distance(fb.position_raw, target_raw);
        if (!PositionSafe(target_raw, motion) || travel <= motion.target_tolerance_raw ||
            travel > motion.max_single_travel_raw || travel > motion.max_total_travel_raw)
            return Reject();
        production_reposition_ = reposition;
        production_baseline_streak_ = 0;
        permit_ = motion;
        permit_.expires_us = deadline_us;
        cumulative_ = 0;
        armed_ = true;
        StartPosition(target_raw, now);
        return Status::Ok();
    }

    void StartPosition(std::int32_t target_raw, std::uint64_t now) {
        target_raw_ = target_raw;
        last_pos_ = origin_ = diag_.last_good.position_raw;
        motion_deadline_us_ = now + 1000u * std::uint64_t{permit_.motion_timeout_ms};
        step_ = Step::Power;
        ResetStationary();
        diag_.motion = Motion::Preparing;
    }

    Status RequestStop() noexcept {
        auto state = StopGate::Ready;
        if (stop_gate_.compare_exchange_strong(state, StopGate::Pending) ||
            state == StopGate::Pending)
            return Status::Ok();
        return Reject();
    }

    Status Close() {
        const bool pending = stop_gate_.exchange(StopGate::Closed) == StopGate::Pending;
        if (!opened_)
            return diag_.motion == Motion::StopUnknown ? Reject() : Status::Ok();
        if (Active() || touched_control_ || pending)
            (void)ServiceStop();
        if (diag_.motion == Motion::Stopping) {
            (void)Poll();
            if (diag_.motion == Motion::Stopping)
                diag_.motion = Motion::StopUnknown;
        }
        const auto closed = production_ ? Status::Ok() : bus_->Close();
        opened_ = false;
        armed_ = false;
        diag_.health = Health::Closed;
        return diag_.motion == Motion::StopUnknown ? Reject() : closed;
    }

private:
    static constexpr std::uint32_t kStandardMask = CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG;
    static BusEndpoint MakeEndpoint(const Target& target) {
        BusEndpoint ep{};
        ep.logical = "can-2";
        ep.device = target.interface_name;
        ep.baudrate = target.bitrate;
        ep.protocol = "canopen";
        return ep;
    }

    // Hardware qualifies only after installation, firmware behavior, approved
    // raw units/limits, external interlocks and HAL loss telemetry are verified.
    // Both transports use this same state machine and the same wire firewall.
    bool MotionBackendQualified() const noexcept {
        return profile_.has_value() || simulated_ || (field_session_ && kFieldMotionBuilt);
    }
    bool BoundedSession() const noexcept { return field_session_ || production_; }
    bool StrictSession() const noexcept { return field_session_ || profile_.has_value(); }
    bool FieldDownloadAllowed() const noexcept {
        if (!StrictSession())
            return true;
        return options_.allow_field_download
                   ? options_.allow_field_download(options_.field_download_context)
                   : simulated_;
    }
    std::uint64_t Now() const noexcept { return clock_(); }
    bool StopPending() const noexcept { return stop_gate_.load() == StopGate::Pending; }
    bool Active() const noexcept {
        return diag_.motion == Motion::Preparing || diag_.motion == Motion::Moving;
    }
    bool IsPeerFrame(const CanFrame& frame) const noexcept {
        return !frame.extended && !frame.remote && !frame.fd &&
               (simulated_ && !field_session_ ? frame.rx_origin != CanRxOrigin::LocalHost
                                              : frame.rx_origin == CanRxOrigin::Bus);
    }
    void Trace(bool tx, const CanFrame& frame) const noexcept {
        if (options_.observer)
            options_.observer(options_.observer_context, tx, frame, Now());
    }
    void InvalidateHeartbeat() noexcept {
        diag_.last_heartbeat_us = 0;
        diag_.nmt_state = 0;
    }
    bool Observe(const CanFrame& frame, bool accept_heartbeat) noexcept {
        if (frame.id != kHeartbeat && frame.id != kEmcy)
            return false;
        if (!IsPeerFrame(frame))
            return true;
        if (frame.id == kHeartbeat) {
            if (frame.dlc != 1 || (frame.data[0] != 0 && frame.data[0] != 4 && frame.data[0] != 5 &&
                                   frame.data[0] != 0x7f)) {
                event_invalid_ = true;
                InvalidateHeartbeat();
            } else if (frame.data[0] == 0) {
                event_invalid_ |= active_identity_ || Active() || diag_.motion == Motion::Stopping;
                active_identity_ = false;
                stop_source_state_ = DriveState::Unknown;
                InvalidateHeartbeat();
            } else if (accept_heartbeat) {
                const auto now = Now();
                if (diag_.last_heartbeat_us != 0)
                    diag_.max_heartbeat_gap_us =
                        std::max(diag_.max_heartbeat_gap_us, Age(now, diag_.last_heartbeat_us));
                diag_.last_heartbeat_us = now;
                diag_.nmt_state = frame.data[0];
                ++diag_.heartbeat_count;
            }
        } else if (frame.dlc != 8) {
            event_invalid_ = true;
        } else {
            const auto code = std::uint16_t(frame.data[0] | (unsigned{frame.data[1]} << 8));
            if (code != 0)
                diag_.emcy_code = code;
        }
        return true;
    }
    bool ValidHeartbeat(std::uint64_t now, std::uint16_t period_ms) const {
        if (diag_.last_heartbeat_us == 0 || period_ms == 0)
            return false;
        return Age(now, diag_.last_heartbeat_us) <= 1500u * period_ms;
    }
    bool AdmissionFault() const noexcept { return event_invalid_ || diag_.emcy_code != 0; }
    bool AdmissionValid(std::uint64_t now) const {
        // NMT Stopped does not serve SDO, and boot-up is not heartbeat evidence.
        const auto period = diag_.last_good.sequence == 0 ? kAdmissionInitialPeriodMs
                                                          : diag_.last_good.heartbeat_period_ms;
        return (diag_.nmt_state == 5 || diag_.nmt_state == 0x7f) && ValidHeartbeat(now, period);
    }
    void MarkWaitingForHeartbeat(ErrorCode code) {
        identity_streak_ = 0;
        field_initial_streak_ = 0;
        production_baseline_streak_ = 0;
        diag_.last_error = code;
        diag_.health = diag_.last_good.sequence == 0 ? Health::Missing : Health::Stale;
    }
    bool CheckLink(std::uint64_t field_deadline = 0) {
        CanBusStats stats{};
        bool diagnostic_ok = true;
        SocketCanLinkInfo link{};
        if (production_) {
            const auto probe = link_probe_(link_probe_context_, field_deadline);
            diagnostic_ok = probe.ok() && MonotonicUs() < field_deadline;
            if (probe)
                link = probe.value();
            stats = bus_->Stats();  // cached by the shared owner
        } else if (field_session_ && !simulated_) {
            diagnostic_ok = real_.RefreshDiagnostics(field_deadline).ok();
            stats = real_.CachedStats();
        } else {
            stats = bus_->Stats();
        }
        if (!simulated_ && !production_)
            link = real_.LinkInfo();
        else if (field_replay_)
            link = field_replay_->FieldLinkInfo();
        const bool ok =
            bus_->IsOpen() &&
            (simulated_ ||
             (diagnostic_ok && (production_ || real_.LastLinkError() == ErrorCode::Ok) &&
              link.is_can && link.up && link.has_bitrate && link.bitrate == kBitrate &&
              link.has_state && link.state == CAN_STATE_ERROR_ACTIVE));
        if (linked_ && LinkErrorsGrew(stats, diag_.bus_stats, link, diag_.link))
            link_failed_ = true;
        if (StrictSession()) {
            if (!ok || !diagnostic_ok || MonotonicUs() >= field_deadline ||
                !FieldLinkHealthy(link)) {
                link_failed_ = true;
            } else if (!field_link_baseline_present_) {
                field_baseline_stats_ = stats;
                field_baseline_link_ = link;
                field_link_baseline_present_ = true;
            } else if (!FieldLinkStable(stats, field_baseline_stats_, link, field_baseline_link_)) {
                link_failed_ = true;
            }
        }
        diag_.bus_stats = stats;
        diag_.link = link;
        linked_ = true;
        link_failed_ |= !ok;
        return !link_failed_;
    }

    void AssessTransfer(ErrorCode code) {
        diag_.sdo_abort = sdo_.LastAbortCode();
        const bool correlated_abort = code == ErrorCode::ECommandRejected && diag_.sdo_abort != 0;
        if (lane_.Outstanding() && code != ErrorCode::Ok && !correlated_abort)
            diag_.quarantined = true;
        diag_.quarantined |= sdo_.IsQuarantined(kNode);
    }

    Status Upload(std::uint16_t index, std::uint8_t sub, std::uint8_t size, std::uint64_t deadline,
                  bool supervise, std::uint32_t& value) {
        const auto end = supervise ? std::min(MonotonicUs() + kMotionSdoUs, deadline) : deadline;
        lane_.Prepare(index, sub, size, false, false, end);
        const auto reply = sdo_.Upload(kNode, index, sub, end);
        AssessTransfer(reply.code());
        if (!reply)
            return Status(reply.code());
        if (reply.value().size != size)
            return Status(ErrorCode::EDeviceError);
        value = canopen::Decode32(reply.value().bytes.data());
        return Status::Ok();
    }

    Status Download(std::uint16_t index, std::uint8_t size, std::uint32_t value,
                    std::uint64_t deadline, bool stop = false) {
        if (!WritesAllowed(stop))
            return Reject();
        const auto end = std::min(MonotonicUs() + kMotionSdoUs, deadline);
        lane_.Prepare(index, 0, size, true, stop, end);
        std::array<std::uint8_t, 4> data{};
        canopen::Encode32(data.data(), value);
        const auto result = sdo_.Download(kNode, index, 0, data.data(), size, end);
        AssessTransfer(result.code());
        return result;
    }

    Status ReadFeedback(Feedback& feedback, std::uint64_t deadline, bool supervise) {
        std::uint32_t value = 0;
        const auto read = [&](std::uint16_t index, std::uint8_t size, std::uint8_t sub = 0) {
            const auto result = Upload(index, sub, size, deadline, supervise, value);
            if (supervise && result && (event_invalid_ || diag_.emcy_code != 0))
                return Status(ErrorCode::EDeviceError);
            return result;
        };
        auto status = read(0x1018, 4, 1);
        if (!status)
            return status;
        feedback.vendor = value;
        status = read(0x1018, 4, 2);
        if (!status)
            return status;
        feedback.product = value;
        if (feedback.vendor != kVendor || feedback.product != kProduct) {
            active_identity_ = false;
            stop_source_state_ = DriveState::Unknown;
            return Reject();
        }
        active_identity_ = true;
        status = read(0x6041, 2);
        if (!status)
            return status;
        feedback.statusword = static_cast<std::uint16_t>(value);
        feedback.drive_state = DecodeState(feedback.statusword);
        // A newly observed fault/invalid state can forbid a stop download even
        // though last_good intentionally still carries the prior sample.
        stop_source_state_ = feedback.drive_state;
        status = read(0x6061, 1);
        if (!status)
            return status;
        feedback.mode = SignedBits<std::int8_t>(value & 0xffu);
        status = read(0x6064, 4);
        if (!status)
            return status;
        feedback.position_raw = SignedBits<std::int32_t>(value);
        status = read(0x606c, 4);
        if (!status)
            return status;
        feedback.speed_raw = SignedBits<std::int32_t>(value);
        status = read(0x1017, 2);
        if (!status)
            return status;
        feedback.heartbeat_period_ms = static_cast<std::uint16_t>(value);
        status = read(0x2150, 2);
        if (!status)
            return status;
        feedback.configured_node = static_cast<std::uint16_t>(value);
        status = read(0x2151, 2);
        if (!status)
            return status;
        feedback.address_source = static_cast<std::uint16_t>(value);
        status = read(0x2180, 2);
        if (!status)
            return status;
        feedback.bitrate_code = static_cast<std::uint16_t>(value);
        if (StrictSession()) {
            status = read(0x60fd, 4);
            if (!status)
                return status;
            feedback.digital_inputs_raw = value;
            feedback.field_safety_objects_read = true;
            if (diag_.motion != Motion::Stopping) {
                // 603F has its own non-retried diagnostic transaction. A missing
                // reply must inhibit motion, without quarantining independent
                // STOP objects. Both clients share the same owner and wire lane.
                status = ReadFieldFault(feedback, deadline, supervise);
                if (!status)
                    return status;
            }
        }
        return Status::Ok();
    }

    bool MotionEvidence(std::uint64_t now, unsigned minimum_identity_samples = 2) const {
        const auto& fb = diag_.last_good;
        return diag_.health == Health::Ready && identity_streak_ >= minimum_identity_samples &&
               active_identity_ && !event_invalid_ && diag_.emcy_code == 0 && !diag_.quarantined &&
               !link_failed_ && fb.sequence != 0 && Age(now, fb.started_us) <= kMotionFreshUs &&
               ValidHeartbeat(now, fb.heartbeat_period_ms) && diag_.nmt_state == 5 &&
               fb.address_source == 1 && fb.mode == kProfilePosition &&
               OperationalState(fb.drive_state) &&
               (!field_session_ || (!field_fault_rejected_ && fb.field_fault_code_read &&
                                    fb.field_fault_code == 0 && field_link_baseline_present_ &&
                                    (!armed_ || FieldFeedbackEligible(fb, field_permit_)))) &&
               (!profile_ ||
                (!field_fault_rejected_ && fb.field_fault_code_read && fb.field_fault_code == 0 &&
                 field_link_baseline_present_ && ProtectionEligible(fb, *profile_))) &&
               (fb.statusword & (kWarning | kLimit | kFollowingError | kRemote)) == kRemote;
    }

    Status ReadFieldFault(Feedback& fb, std::uint64_t deadline, bool supervise) {
        const auto end = supervise ? std::min(MonotonicUs() + kMotionSdoUs, deadline) : deadline;
        lane_.Prepare(kFieldFaultCode, 0, 2, false, false, end);
        const auto reply = field_fault_sdo_.Upload(kNode, kFieldFaultCode, 0, end);
        diag_.field_fault_sdo_abort = field_fault_sdo_.LastAbortCode();
        diag_.field_fault_code_observed = reply && reply.value().size == 2;
        diag_.field_fault_code = 0;
        if (diag_.field_fault_code_observed) {
            const auto& bytes = reply.value().bytes;
            diag_.field_fault_code = std::uint16_t(bytes[0] | (unsigned{bytes[1]} << 8));
        }
        diag_.field_fault_error = !reply ? reply.code()
                                 : !diag_.field_fault_code_observed || diag_.field_fault_code
                                     ? ErrorCode::EDeviceError
                                     : ErrorCode::Ok;
        if (diag_.field_fault_error != ErrorCode::Ok) {
            field_fault_rejected_ = true;
            return Status(diag_.field_fault_error);
        }
        fb.field_fault_code_read = true;
        fb.field_fault_code = diag_.field_fault_code;
        return Status::Ok();
    }

    bool WritesAllowed(bool stop) const {
        if (!MotionBackendQualified() || !opened_ || diag_.quarantined || !active_identity_ ||
            event_invalid_ || link_failed_ || diag_.last_good.sequence == 0 ||
            Age(Now(), diag_.last_good.started_us) > kMotionFreshUs)
            return false;
        if (stop) {
            const auto& feedback = diag_.last_good;
            // A mapped input can itself trigger STOP. Require a fresh protection
            // sample, but do not require its input levels to permit motion here.
            return stop_was_attempted_ && touched_control_ && permit_.halt_verified &&
                   stop_source_state_ == DriveState::Enabled && feedback.mode == kProfilePosition &&
                   (feedback.statusword & kRemote) != 0 && diag_.nmt_state == 5 &&
                   (!field_session_ || (field_ticket_consumed_ && field_link_baseline_present_ &&
                                        feedback.field_safety_objects_read)) &&
                   (!profile_ ||
                    (field_link_baseline_present_ && feedback.field_safety_objects_read));
        }
        return armed_ && !terminal_ && Now() < permit_.expires_us && Now() < motion_deadline_us_ &&
               MotionEvidence(Now());
    }

    static bool PermitValid(const MotionPermit& p, std::uint64_t now) {
        const auto span = Distance(p.upper_position_raw, p.lower_position_raw);
        return p.motion_authorized && p.mechanical_profile_verified && p.halt_verified &&
               p.expires_us > now && p.upper_position_raw > p.lower_position_raw &&
               p.max_single_travel_raw != 0 && p.max_single_travel_raw <= p.max_total_travel_raw &&
               p.profile_velocity_raw != 0 && p.profile_accel_raw != 0 &&
               p.profile_decel_raw != 0 && p.max_feedback_speed_raw != 0 &&
               p.zero_speed_tolerance_raw < p.max_feedback_speed_raw &&
               p.target_tolerance_raw < p.max_single_travel_raw && p.stop_max_travel_raw != 0 &&
               p.stop_position_tolerance_raw <= p.stop_max_travel_raw &&
               std::uint64_t{2} * p.stop_max_travel_raw < span && p.motion_timeout_ms != 0 &&
               p.stop_timeout_ms >= kMinStationarySpanUs / 1000;
    }

    static bool PositionSafe(std::int32_t position, const MotionPermit& p) {
        return std::int64_t{position} >=
                   std::int64_t{p.lower_position_raw} + p.stop_max_travel_raw &&
               std::int64_t{position} <= std::int64_t{p.upper_position_raw} - p.stop_max_travel_raw;
    }

    static std::uint32_t FieldInputMask(const FieldPermit& p) {
        return p.positive_limit_mask | p.negative_limit_mask | p.protection_mask;
    }

    static bool FieldFeedbackEligible(const Feedback& fb, const FieldPermit& p) {
        return p.unsafe_high_mask && InputsSafe(fb, FieldInputMask(p), *p.unsafe_high_mask);
    }

    static bool InputsSafe(const Feedback& fb, std::uint32_t mask, std::uint32_t high) {
        if (!fb.field_safety_objects_read)
            return false;
        const auto low = mask & ~high;
        return ((fb.digital_inputs_raw & high) | (~fb.digital_inputs_raw & low)) == 0;
    }

    static bool ProtectionEligible(const Feedback& fb, const ProductionProfile& p) {
        return InputsSafe(fb, p.positive_limit_mask | p.negative_limit_mask | p.protection_mask,
                          p.unsafe_high_mask);
    }

    static bool ProductionProfileValid(const ProductionProfile& p) {
        auto limits = p.motion;
        limits.expires_us = 1;  // Configuration has no command expiry.
        return PermitValid(limits, 0) && p.positive_limit_mask && p.negative_limit_mask &&
               p.protection_mask && !(p.positive_limit_mask & p.negative_limit_mask) &&
               !((p.positive_limit_mask | p.negative_limit_mask) & p.protection_mask) &&
               !(p.unsafe_high_mask &
                 ~(p.positive_limit_mask | p.negative_limit_mask | p.protection_mask));
    }

    void UpdateProductionBaseline(const Feedback& fb) {
        const auto& limits = profile_->motion;
        const auto allowed_state = diag_.motion == Motion::Reached
                                       ? fb.drive_state == DriveState::Enabled
                                       : NonEnabledFieldState(fb.drive_state);
        if (!allowed_state || !MotionEvidence(fb.received_us, 1) ||
            !PositionSafe(fb.position_raw, limits) ||
            Distance(fb.speed_raw, 0) > limits.zero_speed_tolerance_raw) {
            production_baseline_streak_ = 0;
            return;
        }
        if (production_baseline_streak_ == 0 ||
            Age(fb.started_us, production_baseline_us_) > kMotionFreshUs ||
            Distance(fb.position_raw, production_baseline_position_) >
                limits.target_tolerance_raw) {
            production_baseline_streak_ = 1;
            production_baseline_position_ = fb.position_raw;
        } else {
            production_baseline_streak_ = 2;
        }
        production_baseline_us_ = fb.started_us;
    }

    bool FieldPermitValid(const MotionPermit& motion, const FieldPermit& field) const {
        const auto masks = FieldInputMask(field);
        if (field.ticket_id == 0 || !field.g5_passed || !field.onsite_unloaded ||
            !field.isolated_bus_verified || !field.independent_emergency_stop_verified ||
            !field.holding_protection_verified || field.target_count == 0 ||
            field.target_count > field.targets_raw.size() || !field.approved_start_raw ||
            !PositionSafe(*field.approved_start_raw, motion) ||
            field.positive_limit_mask == 0 ||
            field.negative_limit_mask == 0 || field.protection_mask == 0 ||
            (field.positive_limit_mask & field.negative_limit_mask) != 0 ||
            ((field.positive_limit_mask | field.negative_limit_mask) & field.protection_mask) !=
                0 ||
            !field.unsafe_high_mask || (*field.unsafe_high_mask & ~masks) != 0)
            return false;
        std::int32_t previous = diag_.last_good.position_raw;
        std::uint64_t total = 0;
        for (std::size_t i = 0; i < field.target_count; ++i) {
            const auto target = field.targets_raw[i];
            const auto travel = Distance(previous, target);
            if (!PositionSafe(target, motion) || travel <= motion.target_tolerance_raw ||
                travel > motion.max_single_travel_raw)
                return false;
            total += travel;
            previous = target;
        }
        return total <= motion.max_total_travel_raw;
    }

    static bool AtApprovedStart(const Feedback& fb, const MotionPermit& motion,
                                const FieldPermit& field) {
        return field.approved_start_raw &&
               Distance(fb.position_raw, *field.approved_start_raw) <= motion.target_tolerance_raw;
    }

    bool TrackTravel(std::int32_t position) {
        const auto distance = Distance(position, last_pos_);
        last_pos_ = position;
        if (cumulative_ + distance > permit_.max_total_travel_raw)
            return false;
        cumulative_ += distance;
        return true;
    }

    void ResetStationary() { stationary_us_ = 0; }

    bool Stationary(const Feedback& fb, std::uint32_t position_tolerance) {
        if (Distance(fb.speed_raw, 0) > permit_.zero_speed_tolerance_raw) {
            ResetStationary();
            return false;
        }
        if (stationary_us_ == 0 ||
            Distance(fb.position_raw, stationary_pos_) > position_tolerance) {
            stationary_us_ = fb.received_us;
            stationary_pos_ = fb.position_raw;
            return false;
        }
        return Age(fb.started_us, stationary_us_) <= kMotionFreshUs &&
               Age(fb.started_us, stationary_us_) >= kMinStationarySpanUs;
    }

    Status Advance(const Feedback& fb, std::uint64_t deadline) {
        const auto now = Now();
        if (StopPending())
            return ServiceStop();
        if (!MotionEvidence(now) || now >= motion_deadline_us_ || now >= permit_.expires_us ||
            !PositionSafe(fb.position_raw, permit_) ||
            Distance(fb.position_raw, origin_) > permit_.max_single_travel_raw ||
            Distance(fb.speed_raw, 0) > permit_.max_feedback_speed_raw ||
            !TrackTravel(fb.position_raw))
            return Fail(ErrorCode::EDeviceError);

        if (diag_.motion == Motion::Preparing &&
            (Distance(fb.position_raw, origin_) > permit_.target_tolerance_raw ||
             Distance(fb.speed_raw, 0) > permit_.zero_speed_tolerance_raw))
            return Fail(ErrorCode::EDeviceError);
        if (diag_.motion == Motion::Moving &&
            (std::int64_t{fb.position_raw} <
                 std::int64_t{std::min(origin_, target_raw_)} - permit_.target_tolerance_raw ||
             std::int64_t{fb.position_raw} >
                 std::int64_t{std::max(origin_, target_raw_)} + permit_.target_tolerance_raw))
            return Fail(ErrorCode::EDeviceError);
        if (step_ >= Step::Speed && fb.drive_state != DriveState::Enabled)
            return Fail(ErrorCode::EDeviceError);
        if (field_session_ && step_ == Step::Power &&
            (next_field_target_ == 1 ? (!NonEnabledFieldState(fb.drive_state) ||
                                        !AtApprovedStart(fb, permit_, field_permit_))
                                     : fb.drive_state != DriveState::Enabled))
            return Fail(ErrorCode::EDeviceError);
        if (profile_ && step_ == Step::Power &&
            (production_reposition_ ? fb.drive_state != DriveState::Enabled
                                    : !NonEnabledFieldState(fb.drive_state)))
            return Fail(ErrorCode::EDeviceError);

        const auto write = [&](std::uint16_t index, std::uint8_t size, std::uint32_t value,
                               Step next) {
            const auto result = Download(index, size, value, deadline);
            touched_control_ |= lane_.Outstanding();
            if (StopPending())
                return ServiceStop();
            if (!result)
                return Fail(result.code());
            if (event_invalid_ || diag_.emcy_code != 0 || !CheckLink(deadline))
                return Fail(ErrorCode::EDeviceError);
            if (BoundedSession() && MonotonicUs() >= deadline)
                return Fail(ErrorCode::ECommandTimeout);
            step_ = next;
            return Status::Ok();
        };
        const auto verify = [&](std::uint16_t index, std::uint32_t expected, Step next) {
            std::uint32_t value = 0;
            const auto result = Upload(index, 0, 4, deadline, true, value);
            if (StopPending())
                return ServiceStop();
            if (!result || value != expected)
                return Fail(result.ok() ? ErrorCode::EDeviceError : result.code());
            if (event_invalid_ || diag_.emcy_code != 0 || !CheckLink(deadline))
                return Fail(ErrorCode::EDeviceError);
            if (BoundedSession() && MonotonicUs() >= deadline)
                return Fail(ErrorCode::ECommandTimeout);
            step_ = next;
            return Status::Ok();
        };
        switch (step_) {
        case Step::Power:
            switch (fb.drive_state) {
            case DriveState::Disabled:
                return write(kControlword, 2, 0x06, Step::WaitReady);
            case DriveState::ReadyToSwitchOn:
                return write(kControlword, 2, 0x07, Step::WaitSwitchedOn);
            case DriveState::SwitchedOn:
                return write(kControlword, 2, 0x0f, Step::WaitEnabled);
            case DriveState::Enabled:
                step_ = Step::Speed;
                return Status::Ok();
            default:
                return Fail(ErrorCode::EDeviceError);
            }
        case Step::WaitReady:
            if (fb.drive_state == DriveState::Disabled)
                return Status::Ok();
            if (fb.drive_state != DriveState::ReadyToSwitchOn)
                return Fail(ErrorCode::EDeviceError);
            return write(kControlword, 2, 0x07, Step::WaitSwitchedOn);
        case Step::WaitSwitchedOn:
            if (fb.drive_state == DriveState::ReadyToSwitchOn)
                return Status::Ok();
            if (fb.drive_state != DriveState::SwitchedOn)
                return Fail(ErrorCode::EDeviceError);
            return write(kControlword, 2, 0x0f, Step::WaitEnabled);
        case Step::WaitEnabled:
            if (fb.drive_state == DriveState::SwitchedOn)
                return Status::Ok();
            if (fb.drive_state != DriveState::Enabled)
                return Fail(ErrorCode::EDeviceError);
            step_ = Step::Speed;
            return Status::Ok();
        case Step::Speed:
            return write(0x6081, 4, permit_.profile_velocity_raw, Step::Accel);
        case Step::Accel:
            return write(0x6083, 4, permit_.profile_accel_raw, Step::Decel);
        case Step::Decel:
            return write(0x6084, 4, permit_.profile_decel_raw, Step::Target);
        case Step::Target:
            return write(0x607a, 4, static_cast<std::uint32_t>(target_raw_), Step::VerifySpeed);
        case Step::VerifySpeed:
            return verify(0x6081, permit_.profile_velocity_raw, Step::VerifyAccel);
        case Step::VerifyAccel:
            return verify(0x6083, permit_.profile_accel_raw, Step::VerifyDecel);
        case Step::VerifyDecel:
            return verify(0x6084, permit_.profile_decel_raw, Step::VerifyTarget);
        case Step::VerifyTarget:
            return verify(0x607a, static_cast<std::uint32_t>(target_raw_), Step::ClearEdge);
        case Step::ClearEdge:
            return write(kControlword, 2, 0x0f, Step::Trigger);
        case Step::Trigger: {
            if ((fb.statusword & kSetpointAck) != 0)
                return Status::Ok();
            const auto result = write(kControlword, 2, 0x3f, Step::WaitAck);
            if (result && !terminal_)
                diag_.motion = Motion::Moving;
            return result;
        }
        case Step::WaitAck:
            if ((fb.statusword & kSetpointAck) == 0)
                return Status::Ok();
            return write(kControlword, 2, 0x0f, Step::WaitClear);
        case Step::WaitClear:
            if ((fb.statusword & kSetpointAck) == 0)
                step_ = Step::Track;
            return Status::Ok();
        case Step::Track:
            if ((fb.statusword & kTargetReached) == 0 ||
                Distance(fb.position_raw, target_raw_) > permit_.target_tolerance_raw) {
                ResetStationary();
                return Status::Ok();
            }
            if (Stationary(fb, permit_.target_tolerance_raw)) {
                hold_pos_ = fb.position_raw;
                diag_.motion = Motion::Reached;
                if (profile_) {
                    armed_ = false;  // Only a new authorized command can write again.
                    UpdateProductionBaseline(fb);
                }
            }
            return Status::Ok();
        }
        return Fail(ErrorCode::EDeviceError);
    }

    Status ServiceStop() {
        auto pending = StopGate::Pending;
        (void)stop_gate_.compare_exchange_strong(pending, StopGate::Ready);
        terminal_ = true;
        armed_ = false;
        if (stop_was_attempted_ || diag_.motion == Motion::Stopping ||
            diag_.motion == Motion::StoppedByFeedback)
            return diag_.motion == Motion::StopUnknown ? Reject() : Status::Ok();
        if (!touched_control_) {
            diag_.motion = Motion::Locked;
            return Status::Ok();
        }
        stop_was_attempted_ = true;
        stop_state_seen_ = false;
        stop_pos_ = diag_.last_good.position_raw;
        stop_deadline_us_ = Now() + std::uint64_t{permit_.stop_timeout_ms} * 1000;
        const auto stop_wire_budget =
            BoundedSession()
                ? std::min(kMotionSdoUs, 1000u * std::uint64_t{options_.read_timeout_ms})
                : kMotionSdoUs;
        // Establish the field stop's independent wire deadline before checking
        // netlink. A delayed link query cannot extend the time for a download.
        const auto stop_wire_deadline = BoundedSession() ? MonotonicUs() + stop_wire_budget : 0;
        ResetStationary();
        const auto status =
            CheckLink(stop_wire_deadline)
                ? Download(kControlword, 2, kQuickStopCommand,
                           BoundedSession() ? stop_wire_deadline : MonotonicUs() + stop_wire_budget,
                           true)
                : Status(ErrorCode::EDeviceError);
        if (!status) {
            diag_.motion = Motion::StopUnknown;
            diag_.last_error = status.code();
            diag_.health = Health::Fault;
            return status;
        }
        stop_ack_us_ = Now();
        diag_.stop_acknowledged = true;
        diag_.motion = Motion::Stopping;
        return Status::Ok();
    }

    Status VerifyStop(const Feedback& fb) {
        if (Now() >= stop_deadline_us_ || fb.started_us < stop_ack_us_ ||
            fb.mode != kProfilePosition || (fb.statusword & (kLimit | kFollowingError)) != 0 ||
            Distance(fb.speed_raw, 0) > permit_.max_feedback_speed_raw ||
            fb.position_raw < permit_.lower_position_raw ||
            fb.position_raw > permit_.upper_position_raw ||
            Distance(fb.position_raw, stop_pos_) > permit_.stop_max_travel_raw ||
            !TrackTravel(fb.position_raw))
            return Fail(ErrorCode::EDeviceError);
        if (fb.drive_state == DriveState::Enabled && !stop_state_seen_) {
            // An SDO ACK does not imply the state transition has taken effect.
            // Until the deadline, enabled feedback can only mean "waiting".
            ResetStationary();
            return Status::Ok();
        }
        if (fb.drive_state != DriveState::QuickStop ||
            (fb.statusword & kCiaStatusMask) != kQuickStopStatus)
            return Fail(ErrorCode::EDeviceError);
        stop_state_seen_ = true;
        // Feedback only: cannot attest the physical load, brake or mechanical stop.
        if (Stationary(fb, permit_.stop_position_tolerance_raw))
            diag_.motion = Motion::StoppedByFeedback;
        return Status::Ok();
    }

    Status Fail(ErrorCode error) {
        diag_.last_error = error;
        diag_.health = error == ErrorCode::ECommandTimeout && diag_.last_good.sequence != 0
                           ? Health::Stale
                           : Health::Fault;
        identity_streak_ = 0;
        field_initial_streak_ = 0;
        production_baseline_streak_ = 0;
        if (diag_.motion == Motion::Stopping) {
            diag_.motion = Motion::StopUnknown;
        } else if (!terminal_ && (Active() || armed_ || touched_control_)) {
            (void)ServiceStop();
        } else if (field_fault_rejected_ && !terminal_) {
            terminal_ = true;
            diag_.motion = Motion::Locked;
        }
        return Status(error);
    }

    Options options_{};
    Target target_{};
    SocketCanDevice real_;
    DemoPeer demo_{};
    ReplayCan replay_{nullptr};
    ICanDevice* const bus_;
    const bool simulated_ = false;
    const bool field_session_ = false;
    ReplayCan* const field_replay_ = nullptr;
    const bool production_ = false;
    const std::optional<ProductionProfile> profile_{};
    const LinkProbe link_probe_ = nullptr;
    void* const link_probe_context_ = nullptr;
    const bool require_passive_admission_ = false;
    const Clock clock_ = &MonotonicUs;
    Lane lane_;
    canopen::SdoClient sdo_;
    canopen::SdoClient field_fault_sdo_{lane_};
    bool field_fault_rejected_ = false;
    Snapshot diag_{};
    MotionPermit permit_{};
    FieldPermit field_permit_{};
    std::atomic<StopGate> stop_gate_{StopGate::Closed};
    bool opened_ = false, active_identity_ = false, accept_heartbeat_ = false;
    bool needs_initial_drain_ = true, event_invalid_ = false, linked_ = false, link_failed_ = false;
    bool armed_ = false, terminal_ = false, touched_control_ = false, stop_was_attempted_ = false;
    bool stop_state_seen_ = false;
    DriveState stop_source_state_ = DriveState::Unknown;
    unsigned identity_streak_ = 0;
    unsigned field_initial_streak_ = 0;
    unsigned production_baseline_streak_ = 0;
    std::uint64_t production_baseline_us_ = 0;
    std::int32_t production_baseline_position_ = 0;
    bool production_reposition_ = false;
    std::size_t next_field_target_ = 0;
    bool field_ticket_consumed_ = false;
    bool field_link_baseline_present_ = false;
    CanBusStats field_baseline_stats_{};
    SocketCanLinkInfo field_baseline_link_{};
    std::uint64_t last_poll_us_ = 0, motion_deadline_us_ = 0, stop_deadline_us_ = 0,
                  stop_ack_us_ = 0;
    std::uint64_t stationary_us_ = 0, cumulative_ = 0;
    std::int32_t origin_ = 0, target_raw_ = 0, last_pos_ = 0, hold_pos_ = 0;
    std::int32_t stationary_pos_ = 0, stop_pos_ = 0;
    Step step_ = Step::Power;
};

Driver::Driver(Target target, Options options)
    : impl_(std::make_unique<Impl>(std::move(target), options)) {}
Driver::Driver(SimulationTag tag, Options options) : impl_(std::make_unique<Impl>(tag, options)) {}
Driver::Driver(ReplayCan& replay, Options options, Clock clock, ReplayAdmission admission)
    : impl_(std::make_unique<Impl>(replay, options, clock, admission)) {}
Driver::Driver(FieldSessionTag, Target target, Options options)
    : impl_(std::make_unique<Impl>(std::move(target), options, true)) {}
Driver::Driver(FieldSessionTag, ReplayCan& replay, Options options, Clock clock)
    : impl_(std::make_unique<Impl>(replay, options, clock, ReplayAdmission::PassiveHeartbeat,
                                   true)) {}
Driver::Driver(ProductionSessionTag tag, ICanDevice& lane, Options options, LinkProbe probe,
               void* probe_context, std::optional<ProductionProfile> profile)
    : impl_(std::make_unique<Impl>(tag, lane, options, probe, probe_context, std::move(profile))) {}
bool Driver::FieldMotionBuilt() noexcept {
    return kFieldMotionBuilt;
}
Driver::~Driver() {
    (void)impl_->Close();
}
Status Driver::Open() {
    return impl_->Open();
}
Status Driver::Poll() {
    return impl_->Poll();
}
Snapshot Driver::GetSnapshot() const {
    return impl_->GetSnapshot();
}
Status Driver::Arm(const MotionPermit& permit) {
    return impl_->Arm(permit);
}
Status Driver::ArmField(const MotionPermit& motion, const FieldPermit& field) {
    return impl_->ArmField(motion, field);
}
Status Driver::MoveAbsolute(std::int32_t position) {
    return impl_->MoveAbsolute(position);
}
Status Driver::BeginProductionPosition(std::int32_t target_raw, std::uint64_t deadline_us) {
    return impl_->BeginProductionPosition(target_raw, deadline_us);
}
Status Driver::RequestStop() noexcept {
    return impl_->RequestStop();
}
Status Driver::Close() {
    return impl_->Close();
}

}  // namespace km3::im57ec20
