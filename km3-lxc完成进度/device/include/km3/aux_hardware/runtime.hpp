#pragma once

#include "km3/driver_host.hpp"
#include "km3/hal/socketcan_device.hpp"

namespace km3::aux {

Result<std::unique_ptr<driver::HostTransportFactory>>
CreateRuntime(const DeviceConfig&, driver::BootId,
              std::unique_ptr<driver::HostTransportFactory> fallback);

// C++ fixture only; there's no environment/config switch for these transports.
// Functions execute on the corresponding owner; context outlives their joins.
struct RuntimeTestTransports {
    void* context = nullptr;
    std::unique_ptr<ICanDevice> (*can)(void*, const BusEndpoint&) = nullptr;
    std::unique_ptr<IRs485Device> (*serial)(void*, const BusEndpoint&) = nullptr;
    Result<SocketCanLinkInfo> (*link)(void*, std::uint64_t deadline_us) = nullptr;
};
Result<std::unique_ptr<driver::HostTransportFactory>>
CreateRuntimeForTesting(const DeviceConfig&, driver::BootId, RuntimeTestTransports);

}  // namespace km3::aux
