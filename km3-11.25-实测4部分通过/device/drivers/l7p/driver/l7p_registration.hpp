/**
 * @file    l7p_registration.hpp
 * @brief   雷赛 L7P 爬绳器驱动的静态注册符号
 *
 * @note
 *   - 型号描述见本目录 registration.json；生产白名单由 cmake/ProductionDriverAllowlist.txt 授权。
 *   - 实例参数只来自型号参数文件与实例配置，工厂不提供任何现场默认值。
 */
#pragma once

#include "km3/driver_host.hpp"

namespace km3::drivers::l7p {

driver::DriverModelRegistration Registration();

}  // namespace km3::drivers::l7p
