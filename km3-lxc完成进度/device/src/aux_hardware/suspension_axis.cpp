#include "suspension_axis.hpp"

#include <algorithm>
#include <optional>
#include <utility>

#include "../lift/binding.hpp"
#include "km3/clock.hpp"
#include "km3/drivers/im57ec20.hpp"

namespace km3::aux {
namespace {

using driver::CompletionBasis;
using driver::Phase;
using driver::Validity;
using im57ec20::Motion;

std::optional<im57ec20::ProductionProfile> MakeProfile(const DriverInstance& instance) {
    const auto& c = instance.suspension_options;
    if (!c.present || !c.motion_enabled || !instance.stop_policy_approved)
        return std::nullopt;
    im57ec20::ProductionProfile profile{};
    // This entry is only reachable from explicitly commissioned production configuration.
    // The ordinary command's deadline and exact target never come from this profile.
    auto& p = profile.motion;
    p.motion_authorized = p.mechanical_profile_verified = p.halt_verified = true;
    p.lower_position_raw = c.lower_position_raw;
    p.upper_position_raw = c.upper_position_raw;
    p.max_single_travel_raw = c.max_single_travel_raw;
    p.max_total_travel_raw = c.max_total_travel_raw;
    p.profile_velocity_raw = c.profile_velocity_raw;
    p.profile_accel_raw = c.profile_accel_raw;
    p.profile_decel_raw = c.profile_decel_raw;
    p.max_feedback_speed_raw = c.max_feedback_speed_raw;
    p.zero_speed_tolerance_raw = c.zero_speed_tolerance_raw;
    p.target_tolerance_raw = c.target_tolerance_raw;
    p.stop_max_travel_raw = c.stop_max_travel_raw;
    p.stop_position_tolerance_raw = c.stop_position_tolerance_raw;
    p.motion_timeout_ms = c.motion_timeout_ms;
    p.stop_timeout_ms = c.stop_timeout_ms;
    profile.positive_limit_mask = c.positive_limit_mask;
    profile.negative_limit_mask = c.negative_limit_mask;
    profile.protection_mask = c.protection_mask;
    profile.unsafe_high_mask = c.unsafe_high_mask;
    return profile;
}

bool Active(Motion motion) {
    return motion == Motion::Preparing || motion == Motion::Moving;
}

struct Fault {
    bool observed = false;
    std::uint32_t code = 0;
};

Fault ManufacturerFault(const im57ec20::Snapshot& state) {
    if (state.emcy_code)
        return {true, state.emcy_code};
    if (state.field_fault_code_observed && state.field_fault_code)
        return {true, state.field_fault_code};
    return {};
}

}  // namespace

class SuspensionAxis::Impl {
public:
    Impl(ICanDevice& bus, DriverInstance instance, lift::MailboxBinding& binding, LinkProbe probe,
         void* context)
        : instance_(std::move(instance)), binding_(binding),
          driver_(im57ec20::ProductionSessionTag{}, bus, Options(), probe, context,
                  MakeProfile(instance_)) {
        snapshot_.instance_id = instance_.instance_id;
        snapshot_.max_age_ms = instance_.max_age_ms;
        const auto generation = binding_.Generation();
        std::copy(generation.boot.begin(), generation.boot.end(), snapshot_.boot_id.bytes);
    }

    Status Open() {
        if (instance_.model != "im57ec20" || instance_.address != im57ec20::kNode ||
            !instance_.instance_id || instance_.instance_id != binding_.Instance() ||
            !driver::IsValidBootId(snapshot_.boot_id) || !instance_.max_age_ms ||
            (instance_.suspension_options.motion_enabled &&
             (!instance_.suspension_options.present || !instance_.stop_policy_approved ||
              !binding_.Configuration().stop_policy_approved ||
              !binding_.Configuration().on_position ||
              binding_.Configuration().position_operation !=
                  driver::Operation::SetSuspensionPosition)))
            return Status(ErrorCode::EInvalidConfig);
        const auto result = driver_.Open();
        opened_ = result.ok();
        Publish(driver_.GetSnapshot());
        return result;
    }

    bool Busy() const noexcept { return command_.has_value() || stop_.has_value() || stopping_; }

    void DrainStops() {
        if (!opened_)
            return;
        lift::MailStop next{};
        bool request = false;
        if (binding_.OwnerTakeStop(next)) {
            binding_.OwnerRevoke();
            stop_ = next;
            const auto prior = driver_.GetSnapshot();
            stop_already_resolved_ =
                prior.motion == Motion::StoppedByFeedback || prior.motion == Motion::StopUnknown;
            Event(next.ticket, Phase::Accepted);
            request = true;
        }
        if (command_ && !stopping_ && !Authorized()) {
            command_error_ = MonotonicUs() >= command_->command.deadline_mono_us
                                 ? ErrorCode::ECommandTimeout
                                 : ErrorCode::ECommandRejected;
            request = true;
        }
        if (request) {
            if (driver_.RequestStop())
                Poll();
            else
                Handle(driver_.GetSnapshot());
        } else if (stopping_) {
            Poll();
        }
    }

    void Step(bool admit_motion) {
        if (!opened_ || stopping_)
            return;
        if (!command_ && admit_motion) {
            lift::MailCommand next{};
            if (binding_.OwnerTakeCommand(next)) {
                if (!Event(next.ticket, Phase::Accepted))
                    return;
                const auto now = MonotonicUs();
                const auto valid = driver::ValidateCommand(next.command, instance_.limits, now);
                if (!valid || next.command.operation != driver::Operation::SetSuspensionPosition ||
                    !binding_.Authorized(next, now)) {
                    Event(next.ticket, Phase::Failed,
                          !valid ? valid.code() : ErrorCode::ECommandRejected);
                    return;
                }
                command_ = next;
                command_error_ = ErrorCode::Ok;
                command_sent_ = false;
                const auto admitted = driver_.BeginProductionPosition(
                    driver::SuspensionPositionSteps(next.command.payload),
                    next.command.deadline_mono_us);
                if (!admitted) {
                    Event(next.ticket, Phase::Failed, admitted.code());
                    command_.reset();
                    return;
                }
            }
        }
        Poll();
    }

    void Shutdown() {
        if (!opened_)
            return;
        // Invalidate unsent work first, and service the reserved STOP before closing the lane.
        // Close has a bounded final feedback check and cannot claim stop merely from its ACK.
        binding_.OwnerRevoke();
        DrainStops();
        (void)driver_.Close();
        opened_ = false;
        const auto state = driver_.GetSnapshot();
        Handle(state);
        if (command_)
            FinishMove(Phase::Unknown, ErrorCode::EDeviceOffline, state);
        lift::MailCommand pending{};
        if (binding_.OwnerTakeCommand(pending) && Event(pending.ticket, Phase::Accepted))
            Event(pending.ticket, Phase::Failed, ErrorCode::EDeviceOffline);
        Publish(state);
    }

private:
    im57ec20::Options Options() noexcept {
        return {instance_.suspension_options.present ? instance_.suspension_options.reply_timeout_ms
                                                     : im57ec20::kMaxFieldWireBudgetMs,
                nullptr, nullptr, &AllowDownload, this};
    }

    static bool AllowDownload(void* context) noexcept {
        return static_cast<Impl*>(context)->Authorized();
    }

    bool Authorized() const noexcept {
        return command_ && binding_.Authorized(*command_, MonotonicUs());
    }

    bool Event(driver::CommandTicket ticket, Phase phase, ErrorCode error = ErrorCode::Ok,
               const char* detail = nullptr, Fault fault = {}) {
        return binding_.OwnerEvent(ticket, phase, error,
                                   phase == Phase::Confirmed ? CompletionBasis::FeedbackReached
                                                             : CompletionBasis::Unconfirmed,
                                   detail, fault.observed, fault.code);
    }

    void FinishMove(Phase phase, ErrorCode error, const im57ec20::Snapshot& state) {
        Event(command_->ticket, phase, error, nullptr, ManufacturerFault(state));
        command_.reset();
    }

    void Handle(const im57ec20::Snapshot& state) {
        stopping_ = state.motion == Motion::Stopping;
        if (command_) {
            if (state.motion == Motion::Moving && !command_sent_) {
                command_sent_ = true;
                Event(command_->ticket, Phase::Sent);
            }
            if (state.motion == Motion::Reached && Authorized()) {
                FinishMove(Phase::Confirmed, ErrorCode::Ok, state);
            } else if (!Active(state.motion) && state.motion != Motion::Reached && !stopping_) {
                const auto error = command_error_ != ErrorCode::Ok ? command_error_
                                   : state.last_error != ErrorCode::Ok
                                       ? state.last_error
                                       : ErrorCode::ECommandRejected;
                FinishMove(state.motion == Motion::StopUnknown ? Phase::Unknown : Phase::Failed,
                           error, state);
            }
        }
        if (!stop_)
            return;
        if (!stop_already_resolved_ && state.stop_acknowledged && !stop_sent_) {
            stop_sent_ = true;
            Event(stop_->ticket, Phase::Sent);
        }
        const auto expired = MonotonicUs() >= stop_->request.deadline_mono_us;
        if (!stop_already_resolved_ && state.motion == Motion::StoppedByFeedback && !expired) {
            Event(stop_->ticket, Phase::Confirmed, ErrorCode::Ok, "原生反馈停稳");
        } else if (!stopping_ || expired) {
            const auto error = expired                             ? ErrorCode::ECommandTimeout
                               : state.last_error != ErrorCode::Ok ? state.last_error
                                                                   : ErrorCode::EVerifyFailed;
            Event(stop_->ticket, Phase::Unknown, error, "未取得停稳反馈", ManufacturerFault(state));
        } else {
            return;
        }
        stop_.reset();
        stop_sent_ = false;
    }

    void Publish(const im57ec20::Snapshot& state) {
        const auto& fb = state.last_good;
        const auto raw = ManufacturerFault(state);
        snapshot_.has_manufacturer_error = raw.observed;
        snapshot_.manufacturer_error = raw.code;
        snapshot_.sample_seq = fb.sequence;
        snapshot_.validity = state.fresh                               ? Validity::Valid
                             : state.health == im57ec20::Health::Fault ? Validity::Fault
                             : fb.sequence                             ? Validity::Stale
                                                                       : Validity::Missing;
        snapshot_.error = state.fresh                         ? ErrorCode::Ok
                          : state.last_error != ErrorCode::Ok ? state.last_error
                          : fb.sequence                       ? ErrorCode::ECommandTimeout
                                                              : ErrorCode::EDeviceOffline;
        if (fb.sequence) {
            snapshot_.sample_mono_us = fb.started_us;
            snapshot_.received_mono_us = fb.received_us;
            snapshot_.timestamp_source = driver::TimestampSource::HostReceive;
            snapshot_.measured_fields = driver::FieldMask(driver::ValueField::PositionCounts) |
                                        driver::FieldMask(driver::ValueField::Enabled);
            snapshot_.measured.position_counts = fb.position_raw;
            snapshot_.measured.enabled = fb.drive_state == im57ec20::DriveState::Enabled;
        }
        binding_.OwnerHealth({snapshot_.validity, snapshot_.error, state.fresh, raw.observed,
                              raw.code, 0, 0, fb.sequence, fb.started_us});
        if (fb.sequence != published_seq_ && binding_.OwnerSnapshot(snapshot_))
            published_seq_ = fb.sequence;
    }

    void Poll() {
        (void)driver_.Poll();
        const auto state = driver_.GetSnapshot();
        Handle(state);
        Publish(state);
    }

    const DriverInstance instance_;
    lift::MailboxBinding& binding_;
    std::optional<lift::MailCommand> command_;
    std::optional<lift::MailStop> stop_;
    bool opened_ = false, stopping_ = false, command_sent_ = false, stop_sent_ = false;
    bool stop_already_resolved_ = false;
    ErrorCode command_error_ = ErrorCode::Ok;
    driver::DriverSnapshot snapshot_{};
    std::uint64_t published_seq_ = 0;
    im57ec20::Driver driver_;
};

SuspensionAxis::SuspensionAxis(ICanDevice& bus, DriverInstance instance,
                               lift::MailboxBinding& binding, LinkProbe probe, void* context)
    : impl_(std::make_unique<Impl>(bus, std::move(instance), binding, probe, context)) {}
SuspensionAxis::~SuspensionAxis() = default;
Status SuspensionAxis::Open() {
    return impl_->Open();
}
bool SuspensionAxis::Busy() const noexcept {
    return impl_->Busy();
}
void SuspensionAxis::DrainStops() {
    impl_->DrainStops();
}
void SuspensionAxis::Step(bool admit_motion) {
    impl_->Step(admit_motion);
}
void SuspensionAxis::Shutdown() {
    impl_->Shutdown();
}

}  // namespace km3::aux
