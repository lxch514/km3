#pragma once

#include "km3/driver_host.hpp"

namespace km3::driver {

// Explicit static catalog for protocol references without frozen Operations.
// Inspect this separately; only BuiltinDriverRegistry() is supplied to Host.
// Catalog membership does not authorize a transport or enable a factory.
DriverModelRegistry BuiltinOfflineDriverRegistry();

}  // namespace km3::driver
