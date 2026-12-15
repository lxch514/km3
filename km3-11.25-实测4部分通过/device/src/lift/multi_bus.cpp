#include "km3/lift/multi_bus.hpp"
#include "km3/clock.hpp"
#include <algorithm>

namespace km3::lift_bench {
class MultiNodeBus::NodeEndpoint final : public ICanDevice {
public:
    NodeEndpoint(MultiNodeBus& owner, std::uint8_t node) : owner_(owner), node_(node) {}
    const std::string& LogicalName() const noexcept override {
        return owner_.physical_.LogicalName();
    }
    CanBackend Backend() const noexcept override { return owner_.physical_.Backend(); }
    CanCapabilities Capabilities() const override { return owner_.physical_.Capabilities(); }
    Status Open() noexcept override {
        return IsOpen() ? Status::Ok() : Status(ErrorCode::EDeviceOffline);
    }
    Status Close() noexcept override { return Status(ErrorCode::ECommandRejected); }
    bool IsOpen() const noexcept override { return owner_.physical_.IsOpen(); }
    DeviceStatus StatusOf() const override { return owner_.physical_.StatusOf(); }
    Status Send(const CanFrame& frame) noexcept override { return owner_.Send(node_, frame); }
    Result<CanFrame> Receive(int timeout_ms) override { return owner_.Receive(node_, timeout_ms); }
    Status SetFilters(const std::vector<CanFilter>&) override {
        return Status(ErrorCode::ECommandRejected);
    }
    CanBusStats Stats() const override { return owner_.physical_.Stats(); }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }

private:
    MultiNodeBus& owner_;
    std::uint8_t node_;
};
MultiNodeBus::MultiNodeBus(ICanDevice& physical)
    : physical_(physical), queues_(std::make_unique<std::array<Queue, 128>>()) {}
std::unique_ptr<ICanDevice> MultiNodeBus::Endpoint(std::uint8_t node) {
    if (node == 0 || node > 127)
        return {};
    return std::make_unique<NodeEndpoint>(*this, node);
}
bool MultiNodeBus::Quarantined(std::uint8_t node) const {
    return node == 0 || node > 127 || (*queues_)[node].quarantined;
}
void MultiNodeBus::Quarantine(std::uint8_t node) {
    if (node > 0 && node <= 127)
        (*queues_)[node].quarantined = true;
}
std::size_t MultiNodeBus::Queued(std::uint8_t node) const {
    return node > 0 && node <= 127 ? (*queues_)[node].count : 0;
}
std::uint8_t MultiNodeBus::FrameNode(const CanFrame& frame) {
    if (frame.fd || frame.extended || frame.remote || !frame.IsDlcValid())
        return 0;
    // CANopen function codes: EMCY/TPDO1..4/SDO response/heartbeat. No NMT or SYNC.
    const auto base = frame.id & ~0x7Fu;
    if (base == 0x080 || base == 0x180 || base == 0x280 || base == 0x380 || base == 0x480 ||
        base == 0x580 || base == 0x700)
        return static_cast<std::uint8_t>(frame.id & 0x7F);
    return 0;
}
bool MultiNodeBus::QueueFrame(std::uint8_t node, const CanFrame& frame) {
    auto& q = (*queues_)[node];
    if (q.count == kQueueCapacity) {
        failure_ = ErrorCode::EDeviceBusy;  // Fail closed; never silently discard cross-node data.
        return false;
    }
    q.frames[(q.head + q.count++) % kQueueCapacity] = frame;
    return true;
}
Status MultiNodeBus::Send(std::uint8_t node, const CanFrame& frame) {
    if (failure_ != ErrorCode::Ok)
        return Status(failure_);
    auto& q = (*queues_)[node];
    if (q.quarantined)
        return Status(ErrorCode::EDeviceBusy);
    if (frame.fd || frame.extended || frame.remote || frame.dlc != 8 || frame.id != 0x600u + node)
        return Status(ErrorCode::ECommandRejected);
    const auto result = physical_.Send(frame);  // One real send; never retry.
    if (!result)
        q.quarantined = true;
    else if (frame.data[0] != 0x80) {
        q.awaiting_sdo = true;
        q.index = static_cast<std::uint16_t>(frame.data[1] | (std::uint16_t{frame.data[2]} << 8));
        q.sub = frame.data[3];
    }
    return result;
}
Result<CanFrame> MultiNodeBus::Receive(std::uint8_t node, int timeout_ms) {
    if (timeout_ms < 0)
        return Result<CanFrame>::Err(ErrorCode::EInvalidRequest);
    if (failure_ != ErrorCode::Ok)
        return Result<CanFrame>::Err(failure_);
    auto& q = (*queues_)[node];
    if (q.quarantined)
        return Result<CanFrame>::Err(ErrorCode::EDeviceBusy);
    const auto deadline = MonotonicUs() + std::uint64_t(timeout_ms) * 1000;
    // Bounded pumping also covers a bus flooded entirely by unrelated nodes.
    for (unsigned pumped = 0; pumped < 256; ++pumped) {
        if (q.count) {
            auto frame = q.frames[q.head];
            q.head = (q.head + 1) % kQueueCapacity;
            --q.count;
            if (frame.id == 0x580u + node && frame.dlc == 8 && frame.data[1] == (q.index & 0xFF) &&
                frame.data[2] == (q.index >> 8) && frame.data[3] == q.sub)
                q.awaiting_sdo = false;
            return Result<CanFrame>::Ok(frame);
        }
        const auto now = MonotonicUs();
        if (timeout_ms && now >= deadline) {
            if (q.awaiting_sdo)
                q.quarantined = true;
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        }
        const int remaining = timeout_ms ? static_cast<int>((deadline - now + 999) / 1000) : 0;
        auto received = physical_.Receive(remaining);
        if (!received) {
            if (received.code() == ErrorCode::ECommandTimeout) {
                if (!timeout_ms)
                    return received;
                continue;
            }
            failure_ = received.code();  // Shared physical RX failure affects every endpoint.
            return received;
        }
        const auto target = FrameNode(received.value());
        if (target && !QueueFrame(target, received.value()))
            return Result<CanFrame>::Err(failure_);
    }
    return Result<CanFrame>::Err(ErrorCode::EDeviceBusy);
}
}  // namespace km3::lift_bench
