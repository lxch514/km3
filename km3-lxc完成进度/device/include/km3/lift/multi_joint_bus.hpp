#pragma once
#include "km3/lift/multi_p65.hpp"
#include <array>
#include <memory>

namespace km3::lift_bench {
// Exactly one B owner calls Pump, all endpoints and the physical Send. Endpoints
// only receive their own raw joint feedback. Their Send always rejects so an
// accidental legacy Tick cannot pretend that a collected frame was sent.
class MultiJointBus {
public:
    static constexpr std::size_t kQueueCapacity = 32;
    MultiJointBus(ICanDevice& physical, MultiP65Slots& slots);
    std::unique_ptr<ICanDevice> Endpoint(std::uint8_t joint);
    Status Pump();  // <=192 physical nonblocking receives; preserves raw MSGID.
    ErrorCode Failure() const { return failure_; }

private:
    class JointEndpoint;
    struct Queue {
        std::array<CanFrame, kQueueCapacity> frames{};
        std::size_t head = 0, count = 0;
    };
    Result<CanFrame> Receive(std::uint8_t joint);
    ICanDevice& physical_;
    MultiP65Slots& slots_;
    std::array<Queue, 6> queues_{};
    ErrorCode failure_ = ErrorCode::Ok;
};
}  // namespace km3::lift_bench
