#include "classic_bus.hpp"

#include <algorithm>
#include <linux/can.h>
#include "km3/clock.hpp"

namespace km3::aux {
namespace {
constexpr std::uint32_t kMask = CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG | CAN_ERR_FLAG;
constexpr unsigned kReceiveBudget = 64;
bool IsBusData(const CanFrame& f) noexcept {
    return !f.extended && !f.remote && !f.fd && !f.bitrate_switch && f.IsDlcValid() &&
           f.id <= CAN_SFF_MASK && f.rx_origin == CanRxOrigin::Bus;
}
}  // namespace

ClassicBus::ClassicBus(ICanDevice& bus, Routes ts, Routes im57, CachedStats stats)
    : bus_(bus), stats_(stats), ts_(*this, std::move(ts), Protocol::Ts5009),
      im57_(*this, std::move(im57), Protocol::Im57) {}

Status ClassicBus::Configure() {
    if (!stats_ || bus_.Backend() != CanBackend::SocketCan || bus_.Capabilities().supports_fd)
        return Status(ErrorCode::EInvalidConfig);
    std::vector<CanFilter> result;
    for (auto* lane : {&ts_, &im57_}) {
        for (auto id : lane->routes_.receive_ids) {
            if (id > CAN_SFF_MASK || destinations_[id]) return Status(ErrorCode::EConfigConflict);
            destinations_[id] = lane;
            result.push_back({id, kMask});
        }
    }
    if (result.empty()) return Status(ErrorCode::EInvalidConfig);
    return bus_.SetFilters(result);
}

bool ClassicBus::Queue::Push(const Queued& item) noexcept {
    if (size == entries.size()) return false;
    entries[(head + size) % entries.size()] = item;
    ++size;
    return true;
}
bool ClassicBus::Queue::Pop(Queued& item) noexcept {
    if (!size) return false;
    item = entries[head];
    head = (head + 1) % entries.size();
    --size;
    return true;
}

Status ClassicBus::RouteOne(int timeout_ms) {
    if (blocked_lane_) {
        if (!blocked_lane_->rx_.Push(blocked_)) return Status(ErrorCode::EDeviceBusy);
        blocked_lane_ = nullptr;
        return Status::Ok();
    }
    const auto received = bus_.Receive(timeout_ms);
    if (!received) return Status(received.code());
    const auto& frame = received.value();
    if (!IsBusData(frame)) return Status::Ok();
    auto* lane = destinations_[frame.id];
    if (lane) {
        const Queued item{frame, MonotonicUs()};
        if (!lane->rx_.Push(item)) {
            blocked_ = item;
            blocked_lane_ = lane;
            return Status(ErrorCode::EDeviceBusy);
        }
    }
    return Status::Ok();
}

void ClassicBus::Pump() {
    for (unsigned i = 0; i < kReceiveBudget; ++i)
        if (!RouteOne(0)) break;
}

Status ClassicBus::DrainBeforeTsSend() noexcept {
    // TS responses are solicited. A frame already visible before this request
    // cannot prove its completion. Only discard the TS lane's own backlog.
    // IM57 heartbeat and fault frames remain queued in their original order.
    try {
        for (unsigned i = 0; i < kReceiveBudget; ++i) {
            ts_.rx_.head = ts_.rx_.size = 0;
            const auto result = RouteOne(0);
            if (!result) return result.code() == ErrorCode::ECommandTimeout ? Status::Ok() : result;
        }
    } catch (...) {
        return Status(ErrorCode::EDeviceError);
    }
    return Status(ErrorCode::EDeviceBusy);
}
DeviceStatus ClassicBus::Lane::StatusOf() const {
    const auto stats = Stats();
    return {IsOpen() ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed,
            0, stats.tx_errors + stats.rx_errors, {}};
}
Status ClassicBus::Lane::Send(const CanFrame& frame) noexcept {
    if (frame.extended || frame.remote || frame.fd || frame.bitrate_switch || !frame.IsDlcValid() ||
        std::find(routes_.send_ids.begin(), routes_.send_ids.end(), frame.id) == routes_.send_ids.end())
        return Status(ErrorCode::ECommandRejected);
    if (protocol_ == Protocol::Ts5009) {
        const auto clean = parent_.DrainBeforeTsSend();
        if (!clean) return clean;
    }
    return parent_.bus_.Send(frame);
}
Result<CanFrame> ClassicBus::Lane::Receive(int timeout_ms) {
    if (timeout_ms < 0) return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    const auto deadline = MonotonicUs() + static_cast<std::uint64_t>(timeout_ms) * 1000;
    for (unsigned i = 0; i < kReceiveBudget; ++i) {
        const auto now = MonotonicUs();
        if (timeout_ms > 0 && now >= deadline) break;
        Queued next{};
        if (rx_.Pop(next)) {
            // CANopen re-evaluates heartbeat freshness when the frame reaches
            // its lane. Old regular heartbeat can't restore admission; boot-up,
            // malformed heartbeats and EMCY must still invalidate its state.
            if (protocol_ == Protocol::Im57 && next.frame.id == 0x716 && next.frame.dlc == 1 &&
                (next.frame.data[0] == 4 || next.frame.data[0] == 5 || next.frame.data[0] == 127) &&
                now - next.received_us >= 100000)
                continue;
            return Result<CanFrame>::Ok(next.frame);
        }
        const auto remaining = timeout_ms > 0 ? static_cast<int>((deadline - now + 999) / 1000) : 0;
        const auto status = parent_.RouteOne(remaining);
        if (!status) return Result<CanFrame>::Err(status.code());
    }
    return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
}

}  // namespace km3::aux
