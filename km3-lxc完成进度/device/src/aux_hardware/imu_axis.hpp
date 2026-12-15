#pragma once

#include <memory>

#include "km3/config.hpp"
#include "km3/hal/rs485_device.hpp"

namespace km3::lift {
class MailboxBinding;
}

namespace km3::aux {

class ImuAxis {
public:
    ImuAxis(IRs485Device&, const DriverInstance&, lift::MailboxBinding&);
    ~ImuAxis();

    Status Validate() const noexcept;
    void Step();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace km3::aux
