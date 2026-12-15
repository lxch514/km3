/**
 * @file    l7p_config.hpp
 * @brief   L7P 爬绳器型号参数定义与解析接口
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   端口：host 注入的逻辑总线（测试期 rs485-1）
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - 机械比例、方向符号与 SRV-ON 归属框架实例配置里没有，只能由型号参数文件显式给出。
 *   - 没有现场默认值：缺一项就拒绝启动。
 */

#pragma once
#include "km3/config.hpp"
#include "km3/driver_api.hpp"
#include <string>

namespace km3::drivers::l7p {

// 型号专用参数：机械比例、方向、SRV-ON 归属与节拍框架没有，只能显式给出，缺项即拒绝。
struct L7pConfig {
    driver::InstanceId instance_id = 0;
    std::uint8_t slave = 0;
    double metres_per_motor_revolution = 0;  // 电机轴每转对应的绳长，米
    int up_sign = 0;                         // Up 对应 +1 或 -1 rpm
    std::uint16_t max_rpm = 0;               // 允许的最大 |rpm|
    std::uint8_t servo_on_di_index = 255;    // 0..7；255 表示未配置
    driver::CommandLimits limits{};          // max_climb_speed_mps 由实例配置核定
    std::uint32_t max_age_ms = 0;
    std::uint32_t poll_interval_us = 0;
    std::uint32_t brake_release_margin_us = 0;
    double feedback_tolerance_rpm = 0;  // 判定"到速"的容差
    double stopped_tolerance_rpm = 0;   // 判定"已停"的容差，0..1
    bool stop_policy_approved = false;  // 只由实例配置或台架显式开关给出，型号文件不认这个键
};

// 逐字段校验：不做钳制，越界即拒绝。
Status ValidateL7pConfig(const L7pConfig& config) noexcept;

// key = value 文本，'#' 起注释；未知键、重复键、缺键、多余字符均拒绝。
// 型号文件只提供设备与机械参数，不含停止策略批准。
Result<L7pConfig> ParseL7pConfig(const std::string& text);

// 读型号参数文件；文件不存在或不可读返回 ENotFound，内容非法返回 EInvalidConfig。
Result<L7pConfig> LoadL7pConfigFile(const std::string& path);

// 型号参数文件路径：KM3_L7P_CONF 优先，否则 /etc/km3/l7p.conf。
const char* L7pConfigPath() noexcept;

// 实例配置里已冻结的字段覆盖型号文件同名字段；比例、方向、DI 归属只能来自型号文件。
Status ApplyInstanceConfig(const DriverInstance& instance, L7pConfig& config) noexcept;

}  // namespace km3::drivers::l7p
