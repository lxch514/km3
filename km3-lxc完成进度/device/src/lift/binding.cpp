#include "binding.hpp"
#include "km3/clock.hpp"
#include <algorithm>
#include <cstring>
#include <limits>

namespace km3::lift {
namespace {
static_assert(std::atomic<std::uint64_t>::is_always_lock_free &&
              std::atomic<bool>::is_always_lock_free && std::atomic<int>::is_always_lock_free);
std::atomic<std::uint64_t> next_ticket{1};
bool Fresh(const AxisHealth& h, std::uint64_t now, std::uint32_t age) {
    return h.ready && h.validity == driver::Validity::Valid && h.error == ErrorCode::Ok &&
           h.sample_seq && h.sample_mono_us && age && now >= h.sample_mono_us &&
           now - h.sample_mono_us <= std::uint64_t{age} * 1000;
}
}
void ModuleSignals::Seal() noexcept {
    producers.fetch_or(kSealed);
    closing.store(true);
}
std::uint64_t ModuleSignals::ActiveProducers() const noexcept {
    return producers.load() & ~kSealed;
}
struct MailboxBinding::ProducerGuard {
    explicit ProducerGuard(ModuleSignals& m) : module(m) {
        admitted = !(module.producers.fetch_add(1) & ModuleSignals::kSealed);
    }
    ~ProducerGuard() { module.producers.fetch_sub(1); }
    ModuleSignals& module;
    bool admitted = false;
};
MailboxBinding::MailboxBinding(BindingConfiguration c, std::shared_ptr<ModuleSignals> m)
    : config_(c), module_(std::move(m)), cache_(Missing()) {
    OwnerHealth({});
}
driver::InstanceId MailboxBinding::Instance() const noexcept { return config_.instance; }
IpcGeneration MailboxBinding::Generation() const noexcept { return config_.generation; }
ErrorCode MailboxBinding::Failure() const noexcept {
    auto e = static_cast<ErrorCode>(module_->failure.load());
    if (e != ErrorCode::Ok) return e;
    e = static_cast<ErrorCode>(channel_failure_.load());
    if (e != ErrorCode::Ok) return e;
    return module_->closing.load() ? ErrorCode::EDeviceOffline : ErrorCode::Ok;
}
void MailboxBinding::Fence(ErrorCode e) noexcept {
    int expected = static_cast<int>(ErrorCode::Ok);
    (void)channel_failure_.compare_exchange_strong(expected, static_cast<int>(e));
}
driver::CommandTicket MailboxBinding::NextTicket() noexcept {
    auto n = next_ticket.load();
    // Never wrap to tickets from this process. Exhaustion permanently fences.
    if (!n || n == std::numeric_limits<std::uint64_t>::max()) {
        Fence(ErrorCode::EDeviceError);
        return 0;
    }
    // Single bounded attempt, never wrap or spin. The configured boundary is
    // single-threaded; unexpected concurrent factories only reject this call.
    if (!next_ticket.compare_exchange_strong(n, n + 1)) return 0;
    return n;
}
bool MailboxBinding::Ready() const noexcept {
    AxisHealth h;
    return Failure() == ErrorCode::Ok && !stop_pending_.load() && ReadHealth(h) &&
           Fresh(h, MonotonicUs(), config_.max_age_ms) && Failure() == ErrorCode::Ok;
}
Result<driver::CommandTicket> MailboxBinding::Submit(const driver::DriverCommand& c) {
    ProducerGuard guard(*module_);
    const auto reject = [](ErrorCode e) { return Result<driver::CommandTicket>::Err(e); };
    if (!guard.admitted) return reject(ErrorCode::EDeviceOffline);
    if (c.instance_id != config_.instance) return reject(ErrorCode::ENotFound);
    auto valid = driver::ValidateCommand(c, {}, MonotonicUs());
    if (!valid) return reject(valid.code());
    if (c.operation == config_.stop_operation)
        return PublishStop({c.instance_id, driver::StopReason::Shutdown, c.deadline_mono_us});
    // 使能/失能不推进位置：走同一条在途与授权闸门，但不套用位置范围。
    const bool enable_command = c.operation == driver::Operation::SetLiftEnabled;
    if (!enable_command && c.operation != config_.position_operation)
        return reject(ErrorCode::ECommandRejected);
    if (!config_.on_position || !config_.stop_policy_approved)
        return reject(ErrorCode::ECommandRejected);
    // 吊点用整数步，范围比较先换算成同一数值域再判。
    const double target = c.operation == driver::Operation::SetSuspensionPosition
        ? static_cast<double>(driver::SuspensionPositionSteps(c.payload))
        : static_cast<double>(c.payload.value);
    if (!enable_command && (target < config_.minimum || target > config_.maximum))
        return reject(ErrorCode::ECommandRejected);
    auto failure = Failure();
    if (failure != ErrorCode::Ok) return reject(failure);
    if (!Ready()) return reject(ErrorCode::EDeviceOffline);
    if (axis_inflight_.load() || !ordinary_credits_)
        return reject(ErrorCode::EDeviceBusy);
    unsigned slot = 0;
    while (slot < 8 && tickets_[slot].occupied) ++slot;  // fixed <=8
    if (slot == 8) return reject(ErrorCode::EDeviceBusy);
    MailCommand envelope{c, NextTicket(), config_.generation, boundary_epoch_.load(),
                         owner_epoch_.load(), static_cast<std::uint8_t>(slot)};
    if (!envelope.ticket) return reject(ErrorCode::EDeviceError);
    // Reservations precede the SPSC release. No busy store after publication.
    axis_inflight_.store(true);
    --ordinary_credits_;
    const auto previous_ticket = tickets_[slot];
    tickets_[slot] = {envelope.ticket, true, {}};
    if (hooks_.before_command_publish) hooks_.before_command_publish(hooks_.context);
    if (Failure() != ErrorCode::Ok || !ordinary_.Push(envelope)) {
        axis_inflight_.store(false);
        ++ordinary_credits_;
        tickets_[slot] = previous_ticket;
        return reject(Failure() == ErrorCode::Ok ? ErrorCode::EDeviceBusy : Failure());
    }
    if (hooks_.after_command_publish) hooks_.after_command_publish(hooks_.context);
    return Result<driver::CommandTicket>::Ok(envelope.ticket);
}
Result<driver::CommandTicket> MailboxBinding::RequestStop(const driver::StopRequest& r) {
    ProducerGuard guard(*module_);
    if (!guard.admitted) return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceOffline);
    return PublishStop(r);
}
Result<driver::CommandTicket> MailboxBinding::PublishStop(const driver::StopRequest& r) {
    auto valid = driver::ValidateStopRequest(r);
    if (!valid) return Result<driver::CommandTicket>::Err(valid.code());
    if (r.instance_id != config_.instance)
        return Result<driver::CommandTicket>::Err(ErrorCode::ENotFound);
    // Revocation is separate from payload and native action approval.
    boundary_epoch_.fetch_add(1);
    if (r.reason == driver::StopReason::Emergency) safety_epoch_.fetch_add(1);
    if (!config_.stop_policy_approved)
        return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (tickets_[8].occupied) return Result<driver::CommandTicket>::Ok(tickets_[8].ticket);
    if (Failure() != ErrorCode::Ok)
        return Result<driver::CommandTicket>::Err(Failure());
    if (stop_copied_.load() != stop_published_.load()) {
        Fence(ErrorCode::EDeviceError);
        return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceError);
    }
    const auto ticket = NextTicket();
    if (!ticket || stop_sequence_ == std::numeric_limits<std::uint64_t>::max()) {
        Fence(ErrorCode::EDeviceError);
        return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceError);
    }
    tickets_[8] = {ticket, true, {}};
    stop_pending_.store(true);
    stop_payload_ = {r, ticket, ++stop_sequence_};
    stop_published_.store(stop_sequence_);
    return Result<driver::CommandTicket>::Ok(ticket);
}
bool MailboxBinding::OwnerTakeCommand(MailCommand& out) noexcept {
    if (!ordinary_.Pop(out)) return false;
    auto& record = owner_tickets_[out.record_slot];
    if (record.ticket && !record.terminal) { Fence(ErrorCode::EDeviceError); return false; }
    record = {out.ticket, 0, false};
    return true;
}
bool MailboxBinding::OwnerTakeStop(MailStop& out) noexcept {
    const auto sequence = stop_published_.load();
    if (sequence == stop_copied_.load()) return false;
    out.request = stop_payload_.request;
    if (hooks_.during_stop_copy) hooks_.during_stop_copy(hooks_.context);
    out.ticket = stop_payload_.ticket;
    out.published_sequence = stop_payload_.published_sequence;
    owner_tickets_[8] = {out.ticket, 0, false};
    // All payload bytes copied before producer can reuse it.
    stop_copied_.store(sequence);
    return true;
}
bool MailboxBinding::Terminal(driver::Phase p) noexcept {
    return p == driver::Phase::Confirmed || p == driver::Phase::Failed || p == driver::Phase::Unknown;
}
bool MailboxBinding::OwnerEvent(driver::CommandTicket ticket, driver::Phase phase, ErrorCode error,
                                driver::CompletionBasis basis, const char* detail,
                                bool has_raw, std::uint32_t raw) {
    unsigned slot = 0;
    while (slot < 9 && owner_tickets_[slot].ticket != ticket) ++slot;
    if (!ticket || slot == 9 || owner_tickets_[slot].terminal ||
        owner_tickets_[slot].events >= 3 ||
        (owner_tickets_[slot].events == 0 && phase != driver::Phase::Accepted) ||
        (owner_tickets_[slot].events != 0 && phase == driver::Phase::Accepted) ||
        (phase == driver::Phase::Sent && owner_tickets_[slot].events != 1)) {
        Fence(ErrorCode::EDeviceError); return false;
    }
    EventEnvelope e;
    e.event = {ticket, config_.instance, {}, phase, basis, error, has_raw,
               has_raw ? raw : 0, MonotonicUs()};
    std::copy(config_.generation.boot.begin(), config_.generation.boot.end(), e.event.boot_id.bytes);
    e.detail.ticket = ticket;
    e.detail.instance_id = config_.instance;
    if (detail) {
        std::size_t i = 0;
        for (; i + 1 < sizeof(e.detail.message) && detail[i]; ++i) e.detail.message[i] = detail[i];
        // A valid UTF-8 input may end inside a character at the byte limit.
        // Drop that partial character while preserving all complete bytes.
        if (i == sizeof(e.detail.message) - 1) {
            auto start = i - 1;
            while (start && (static_cast<unsigned char>(e.detail.message[start]) & 0xc0) == 0x80)
                --start;
            const auto lead = static_cast<unsigned char>(e.detail.message[start]);
            const std::size_t width = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
            if (i - start < width) e.detail.message[start] = '\0';
        }
    }
    if (!driver::ValidateResultEvent(e.event) || !results_.Push(e)) {
        Fence(ErrorCode::EDeviceError);
        return false;  // caller retains undelivered terminal and stops action work
    }
    auto& record = owner_tickets_[slot];
    ++record.events;
    if (Terminal(phase)) {
        record.terminal = true;
        if (slot != 8) axis_inflight_.store(false);
    }
    return true;
}
Result<driver::ResultEvent> MailboxBinding::PollResult() {
    EventEnvelope e;
    if (!results_.Pop(e)) return Result<driver::ResultEvent>::Err(ErrorCode::ENotFound);
    for (unsigned slot = 0; slot < 9; ++slot) {
        auto& record = tickets_[slot];
        if (record.ticket != e.event.ticket) continue;
        record.detail = e.detail;
        if (Terminal(e.event.phase)) {
            record.occupied = false;
            if (slot != 8) ++ordinary_credits_;
            else stop_pending_.store(false);
        }
        return Result<driver::ResultEvent>::Ok(e.event);
    }
    Fence(ErrorCode::EDeviceError);
    return Result<driver::ResultEvent>::Err(ErrorCode::EDeviceError);
}
bool MailboxBinding::ReadCommandDetail(driver::CommandTicket ticket, CommandDetail& out) const noexcept {
    for (const auto& r : tickets_)
        if (ticket && r.ticket == ticket && r.detail.ticket == ticket) { out = r.detail; return true; }
    return false;
}
void MailboxBinding::OwnerHealth(const AxisHealth& input) noexcept {
    AxisHealth h = input;
    const bool invalid = h.validity != driver::Validity::Valid || h.error != ErrorCode::Ok || !h.ready;
    h.invalidation_epoch = owner_health_.invalidation_epoch;
    h.recovery_sample_floor = owner_health_.recovery_sample_floor;
    if (invalid && !owner_invalid_) {
        if (++h.invalidation_epoch == 0) Fence(ErrorCode::EDeviceError);
    }
    if (invalid) h.recovery_sample_floor = std::max(h.recovery_sample_floor,
        std::max(input.sample_seq, owner_health_.sample_seq));
    if (!invalid && owner_invalid_ && input.sample_seq <= h.recovery_sample_floor) {
        h.ready = false;
        h.validity = driver::Validity::Stale;
        h.error = ErrorCode::ECommandTimeout;
    }
    owner_invalid_ = h.validity != driver::Validity::Valid || h.error != ErrorCode::Ok || !h.ready;
    owner_health_ = h;
    const auto status = static_cast<std::uint64_t>(h.validity) |
        (std::uint64_t{h.ready} << 8) | (std::uint64_t{h.has_manufacturer_error} << 9) |
        (std::uint64_t{static_cast<std::uint32_t>(h.error)} << 32);
    health_sequence_.fetch_add(1);
    health_status_.store(status);
    health_raw_.store(h.has_manufacturer_error ? h.manufacturer_error : 0);
    health_epoch_.store(h.invalidation_epoch);
    health_floor_.store(h.recovery_sample_floor);
    health_sample_.store(h.sample_seq);
    health_sample_time_.store(h.sample_mono_us);
    health_sequence_.fetch_add(1);
}
bool MailboxBinding::ReadHealth(AxisHealth& h) const noexcept {
    const auto first = health_sequence_.load();
    if (first & 1) return false;
    const auto status = health_status_.load();
    h.validity = static_cast<driver::Validity>(status & 0xff);
    h.ready = (status & (1u << 8)) != 0;
    h.has_manufacturer_error = (status & (1u << 9)) != 0;
    h.error = static_cast<ErrorCode>(status >> 32);
    h.manufacturer_error = static_cast<std::uint32_t>(health_raw_.load());
    h.invalidation_epoch = health_epoch_.load();
    h.recovery_sample_floor = health_floor_.load();
    h.sample_seq = health_sample_.load();
    h.sample_mono_us = health_sample_time_.load();
    return first == health_sequence_.load();
}
bool MailboxBinding::OwnerSnapshot(const driver::DriverSnapshot& s) noexcept {
    if (s.instance_id != config_.instance || !driver::ValidateSnapshot(s) ||
        !std::equal(config_.generation.boot.begin(), config_.generation.boot.end(), s.boot_id.bytes)) {
        Fence(ErrorCode::EDeviceError); return false;
    }
    return snapshots_.Push({s, owner_health_.invalidation_epoch});
}
driver::DriverSnapshot MailboxBinding::Missing() const noexcept {
    driver::DriverSnapshot s{};
    s.instance_id = config_.instance;
    std::copy(config_.generation.boot.begin(), config_.generation.boot.end(), s.boot_id.bytes);
    s.validity = driver::Validity::Missing;
    s.error = ErrorCode::EDeviceOffline;
    s.max_age_ms = config_.max_age_ms;
    return s;
}
Status MailboxBinding::ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const {
    if (id != config_.instance) return Status(ErrorCode::ENotFound);
    SnapshotEnvelope envelope;
    for (unsigned i = 0; i < 4 && snapshots_.Pop(envelope); ++i) {
        cache_ = envelope.snapshot;
        cache_epoch_ = envelope.epoch;
    }
    out = cache_;
    // The owner envelope cannot relax this instance's independent age policy.
    out.max_age_ms = std::min(out.max_age_ms, config_.max_age_ms);
    AxisHealth h;
    const bool consistent = ReadHealth(h);
    const auto failure = Failure();
    if (failure != ErrorCode::Ok || !consistent) {
        out.validity = out.sample_seq ? driver::Validity::Fault : driver::Validity::Missing;
        out.error = failure == ErrorCode::Ok ? ErrorCode::EDeviceBusy : failure;
    } else if (h.validity != driver::Validity::Valid || h.error != ErrorCode::Ok || !h.ready) {
        out.validity = !out.sample_seq ? driver::Validity::Missing :
            h.validity == driver::Validity::Valid ? driver::Validity::Stale : h.validity;
        out.error = h.error == ErrorCode::Ok ? ErrorCode::EDeviceOffline : h.error;
        out.has_manufacturer_error = h.has_manufacturer_error;
        out.manufacturer_error = h.has_manufacturer_error ? h.manufacturer_error : 0;
    } else if (cache_epoch_ != h.invalidation_epoch ||
               (h.invalidation_epoch && out.sample_seq <= h.recovery_sample_floor) ||
               !driver::IsSnapshotFresh(out, MonotonicUs())) {
        out.validity = out.sample_seq ? driver::Validity::Stale : driver::Validity::Missing;
        out.error = out.sample_seq ? ErrorCode::ECommandTimeout : ErrorCode::EDeviceOffline;
    }
    // A failure/close appearing during copy has precedence over healthy data.
    const auto last_failure = Failure();
    if (last_failure != ErrorCode::Ok) {
        out.validity = out.sample_seq ? driver::Validity::Fault : driver::Validity::Missing;
        out.error = last_failure;
    } else if (stop_pending_.load() && out.validity == driver::Validity::Valid) {
        out.validity = driver::Validity::Stale;
        out.error = ErrorCode::ECommandRejected;
    }
    return Status::Ok();
}
void MailboxBinding::OwnerRevoke() noexcept { owner_epoch_.fetch_add(1); }
std::uint64_t MailboxBinding::BoundaryEpoch() const noexcept { return boundary_epoch_.load(); }
std::uint64_t MailboxBinding::OwnerEpoch() const noexcept { return owner_epoch_.load(); }
std::uint64_t MailboxBinding::SafetyEpoch() const noexcept { return safety_epoch_.load(); }
bool MailboxBinding::Authorized(const MailCommand& c, std::uint64_t now) const noexcept {
    AxisHealth h;
    return c.generation == config_.generation && c.command.instance_id == config_.instance &&
        c.command.deadline_mono_us > now && c.boundary_epoch == BoundaryEpoch() &&
        c.owner_epoch == OwnerEpoch() && Failure() == ErrorCode::Ok && ReadHealth(h) &&
        Fresh(h, now, config_.max_age_ms) && Failure() == ErrorCode::Ok;
}
}  // namespace km3::lift
