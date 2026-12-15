#include "km3/lift/multi_joint_bus.hpp"

namespace km3::lift_bench {
class MultiJointBus::JointEndpoint final : public ICanDevice {
public:
    JointEndpoint(MultiJointBus& owner, std::uint8_t joint) : owner_(owner), joint_(joint) {}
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
    Status Send(const CanFrame&) noexcept override { return Status(ErrorCode::ECommandRejected); }
    Result<CanFrame> Receive(int timeout_ms) override {
        if (timeout_ms != 0)
            return Result<CanFrame>::Err(ErrorCode::ECommandRejected);
        return owner_.Receive(joint_);
    }
    Status SetFilters(const std::vector<CanFilter>&) override {
        return Status(ErrorCode::ECommandRejected);
    }
    CanBusStats Stats() const override { return owner_.physical_.Stats(); }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }

private:
    MultiJointBus& owner_;
    std::uint8_t joint_;
};
MultiJointBus::MultiJointBus(ICanDevice& physical, MultiP65Slots& slots)
    : physical_(physical), slots_(slots) {}
std::unique_ptr<ICanDevice> MultiJointBus::Endpoint(std::uint8_t joint) {
    if (joint < 1 || joint > 6)
        return {};
    return std::make_unique<JointEndpoint>(*this, joint);
}
Status MultiJointBus::Pump() {
    if (failure_ != ErrorCode::Ok)
        return Status(failure_);
    for (unsigned count = 0; count < 192; ++count) {
        auto frame = physical_.Receive(0);
        if (!frame) {
            if (frame.code() == ErrorCode::ECommandTimeout)
                return Status::Ok();
            failure_ = frame.code();
            return Status(failure_);
        }
        const auto& f = frame.value();
        // Anything outside the protocol cannot be explained by this bench's
        // declared working set. Fail closed instead of silently clearing slots.
        if (f.id < 1 || f.id > 6) {
            failure_ = ErrorCode::EInvalidRequest;
            return Status(failure_);
        }
        const auto observed = slots_.Observe(f);
        if (!observed) {
            failure_ = observed.code();
            return Status(failure_);
        }
        auto& q = queues_[f.id - 1];
        if (q.count == kQueueCapacity) {
            failure_ = ErrorCode::EDeviceBusy;
            return Status(failure_);
        }
        q.frames[(q.head + q.count++) % kQueueCapacity] = f;
    }
    return Status(ErrorCode::EDeviceBusy);  // bounded RX flood, no new admission
}
Result<CanFrame> MultiJointBus::Receive(std::uint8_t joint) {
    if (failure_ != ErrorCode::Ok)
        return Result<CanFrame>::Err(failure_);
    auto& q = queues_[joint - 1];
    if (!q.count)
        return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
    auto frame = q.frames[q.head];
    q.head = (q.head + 1) % kQueueCapacity;
    --q.count;
    return Result<CanFrame>::Ok(frame);
}
}  // namespace km3::lift_bench
