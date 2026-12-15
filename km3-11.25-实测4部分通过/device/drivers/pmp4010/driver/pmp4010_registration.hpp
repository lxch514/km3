#pragma once
#include "km3/driver_host.hpp"
#include "pmp4010_linear.hpp"
namespace km3::pmp4010 {
// M11 metadata only: reduction_ratio is validated/preserved, NOT applied again
// to live 608F/6091 or the effective mm per MOTOR shaft revolution. A future
// production factory must freeze any additional mechanical mapping explicitly.
struct RegisteredLinearConfig { LinearConfig linear; double reduction_ratio_metadata = 0; };
Result<RegisteredLinearConfig> LinearConfigFromLiftOptions(const LiftOptions&, LinearConfig base = {});
driver::DriverModelRegistration Registration();
}
