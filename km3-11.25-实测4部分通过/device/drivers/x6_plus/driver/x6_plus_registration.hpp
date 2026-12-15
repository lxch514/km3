/**
 * @file    x6_plus_registration.hpp
 * @brief   推进风扇 ESC 驱动的静态注册符号
 *
 * @note
 *   - 型号描述见本目录 registration.json：software_only=false，
 *     由 cmake/ProductionDriverAllowlist.txt 授权后才进入注册表与 host。
 */
#pragma once

#include "km3/driver_host.hpp"

namespace km3::drivers::x6_plus {

driver::DriverModelRegistration Registration();

}  // namespace km3::drivers::x6_plus
