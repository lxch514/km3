#pragma once

#include "km3/config.hpp"
#include "km3/hal/can_device.hpp"
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace km3::lift {
class MailboxBinding;
}

namespace km3::aux {
struct EncoderReading {
    std::uint64_t total_count = 0, received_us = 0;
    std::uint16_t fault = 0;
    ErrorCode error = ErrorCode::EDeviceOffline;
};
using EncoderReader = EncoderReading (*)(void*, std::string_view) noexcept;

// Called by one SCHED_OTHER owner using its demultiplexed classic CAN view.
class Ts5009Group {
public:
    using Axis = std::pair<DriverInstance, lift::MailboxBinding*>;
    Ts5009Group(ICanDevice&, std::vector<Axis>, EncoderReader, void*);
    ~Ts5009Group();
    Status Validate() const noexcept;
    bool Busy() const noexcept;
    bool StopPending() const noexcept;
    void DrainStops();
    void Step(bool admit_motion = true);
    void Shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace km3::aux
