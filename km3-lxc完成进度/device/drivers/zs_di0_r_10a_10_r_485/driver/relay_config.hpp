/**
 * @file    relay_config.hpp
 * @brief   继电器板型号参数定义与解析接口（通道归属、换向间隔、巡检节拍）
 *
 * @hardware
 *   型号：ZS-DI0-R-10A-10-R-485
 *   ID  ：0x12（站号 18，用户确认）
 *   端口：host 注入的逻辑总线 rs485-1（与爬绳器共线）
 *   波特率：9600，8N1
 *   通信协议：Modbus RTU（FC01 读线圈 / FC05 写单线圈）
 *
 * @note
 *   - 正反转通道归属、换向断开间隔这些东西框架实例配置里没有，只能由型号参数文件显式给出。
 *   - 没有现场默认值：缺一条就拒绝启动，不静默回落到旧项目参数。
 *   - 停止策略批准位不在本文件：它只由实例配置或台架显式开关给出。
 */

#pragma once
#include "km3/config.hpp"
#include "km3/driver_api.hpp"
#include <string>

namespace km3::drivers::zs_di0_r_10a_10_r_485 {

// 板载输出路数；来源见 docs/硬件手册/ZS-DI0-R-10A-10-R-485/协议/协议事实表.md。
inline constexpr std::uint16_t kChannelCount = 10;

// 协议数值（线圈地址 0..9、FC01/FC05 帧格式）来自项目整理资料，未获原厂手册页码核对。
// 该标记只说明溯源等级，不放宽命令准入：准入由配置校验、互锁状态机与写后回读共同把关。
inline constexpr bool kProtocolVerified = false;

// 型号专用参数：十路映射、正反转通道归属、换向断开间隔与巡检节拍。
struct RelayConfig {
    driver::InstanceId instance_id = 0;
    std::uint8_t slave = 0;              // Modbus 从站地址，用户确认为 0x12
    std::uint16_t channel_count = 0;     // 板载输出路数，本型号 10
    std::uint16_t forward_channel = 0;   // 正转输出通道（逻辑通道号 1..channel_count）
    std::uint16_t reverse_channel = 0;   // 反转输出通道
    std::uint16_t forward_pair_channel = 0; // 正转配对输出
    std::uint16_t reverse_pair_channel = 0; // 反转配对输出
    std::uint32_t max_age_ms = 0;        // 样本新鲜度窗口
    std::uint32_t poll_interval_us = 0;  // 空闲巡检间隔
    // 换向断开间隔：覆盖继电器释放、触点动作与电机换向。暂无厂家值，由现场核定。
    std::uint32_t reversal_gap_ms = 0;
    bool stop_policy_approved = false;   // 只由实例配置或台架显式开关给出
};

// 逐字段校验：不做钳制，越界即拒绝。
Status ValidateRelayConfig(const RelayConfig& config) noexcept;

// key = value 文本，'#' 起注释；未知键、重复键、缺键、多余字符均拒绝。
Result<RelayConfig> ParseRelayConfig(const std::string& text);

// 读型号参数文件；文件不存在或不可读返回 ENotFound，内容非法返回 EInvalidConfig。
Result<RelayConfig> LoadRelayConfigFile(const std::string& path);

// 型号参数文件路径：KM3_RELAY_CONF 优先，否则 /etc/km3/relay.conf。
const char* RelayConfigPath() noexcept;

// 实例配置覆盖站号、时效与停止批准；通道归属只能来自型号文件，且必须在实例声明的通道表里。
Status ApplyRelayInstanceConfig(const DriverInstance& instance, RelayConfig& config) noexcept;

}  // namespace km3::drivers::zs_di0_r_10a_10_r_485
