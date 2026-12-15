#pragma once
#include "km3/hal/can_device.hpp"
#include <array>
#include <memory>

namespace km3::lift_bench {
// One non-RT owner thread calls every endpoint and the physical bus. Endpoints
// never own/open/close the shared physical channel. Quarantine survives endpoint
// destruction/recreation. This is not a thread-safe multiplexing device.
class MultiNodeBus {
public:
    static constexpr std::size_t kQueueCapacity = 16;
    explicit MultiNodeBus(ICanDevice& physical);
    std::unique_ptr<ICanDevice> Endpoint(std::uint8_t node);
    bool Quarantined(std::uint8_t node) const;
    void Quarantine(std::uint8_t node);
    ErrorCode Failure() const { return failure_; }
    std::size_t Queued(std::uint8_t node) const;

private:
    class NodeEndpoint;
    struct Queue {
        std::array<CanFrame, kQueueCapacity> frames{};
        std::size_t head = 0, count = 0;
        bool quarantined = false, awaiting_sdo = false;
        std::uint16_t index = 0;
        std::uint8_t sub = 0;
    };
    Status Send(std::uint8_t node, const CanFrame&);
    Result<CanFrame> Receive(std::uint8_t node, int timeout_ms);
    static std::uint8_t FrameNode(const CanFrame&);
    bool QueueFrame(std::uint8_t node, const CanFrame&);
    ICanDevice& physical_;
    std::unique_ptr<std::array<Queue, 128>> queues_;
    ErrorCode failure_ = ErrorCode::Ok;
};
}  // namespace km3::lift_bench
