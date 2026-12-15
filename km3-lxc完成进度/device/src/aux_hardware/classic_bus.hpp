#pragma once

#include <array>
#include <utility>
#include "km3/hal/can_device.hpp"

namespace km3::aux {

// Private to a single owner thread. Each protocol sees only its own exact
// standard data IDs. A transaction may move peer frames into the peer queue;
// it cannot consume them. A full queue applies backpressure to the raw reader.
class ClassicBus final {
public:
    enum class Protocol : std::uint8_t { Ts5009, Im57 };
    struct Routes {
        std::vector<std::uint32_t> receive_ids;
        std::vector<std::uint32_t> send_ids;
    };
    using CachedStats = CanBusStats (*)(const ICanDevice&);

    ClassicBus(ICanDevice&, Routes ts, Routes im57, CachedStats);
    Status Configure();
    ICanDevice& Ts() noexcept { return ts_; }
    ICanDevice& Im57() noexcept { return im57_; }
    void Pump();

private:
    struct Queued { CanFrame frame; std::uint64_t received_us; };
    struct Queue {
        std::array<Queued, 128> entries{};
        std::size_t head = 0, size = 0;
        bool Push(const Queued&) noexcept;
        bool Pop(Queued&) noexcept;
    };
    class Lane final : public ICanDevice {
    public:
        Lane(ClassicBus& parent, Routes routes, Protocol protocol)
            : parent_(parent), routes_(std::move(routes)), protocol_(protocol) {}
        const std::string& LogicalName() const noexcept override { return parent_.bus_.LogicalName(); }
        CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
        CanCapabilities Capabilities() const override { return {}; }
        bool IsOpen() const noexcept override { return parent_.bus_.IsOpen(); }
        Status Open() noexcept override { return Status(ErrorCode::ECommandRejected); }
        Status Close() noexcept override { return Status(ErrorCode::ECommandRejected); }
        DeviceStatus StatusOf() const override;
        Status Send(const CanFrame&) noexcept override;
        Result<CanFrame> Receive(int timeout_ms) override;
        Status SetFilters(const std::vector<CanFilter>&) override { return Status(ErrorCode::ECommandRejected); }
        Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
        CanBusStats Stats() const override { return parent_.stats_(parent_.bus_); }
    private:
        friend class ClassicBus;
        ClassicBus& parent_;
        const Routes routes_;
        const Protocol protocol_;
        Queue rx_;
    };
    Status RouteOne(int timeout_ms);
    Status DrainBeforeTsSend() noexcept;
    ICanDevice& bus_;
    const CachedStats stats_;
    Lane ts_, im57_;
    std::array<Lane*, 0x800> destinations_{};
    Lane* blocked_lane_ = nullptr;
    Queued blocked_{};
};

}  // namespace km3::aux
