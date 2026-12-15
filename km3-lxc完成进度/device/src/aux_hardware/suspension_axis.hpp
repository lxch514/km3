#pragma once

#include <memory>

#include "km3/config.hpp"
#include "km3/hal/socketcan_device.hpp"

namespace km3::lift {
class MailboxBinding;
}

namespace km3::aux {

using LinkProbe = Result<SocketCanLinkInfo> (*)(void*, std::uint64_t deadline_us);

class SuspensionAxis {
public:
    SuspensionAxis(ICanDevice&, DriverInstance, lift::MailboxBinding&, LinkProbe, void*);
    ~SuspensionAxis();

    Status Open();
    bool Busy() const noexcept;
    void DrainStops();
    void Step(bool admit_motion = true);
    void Shutdown();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace km3::aux
