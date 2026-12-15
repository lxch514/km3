/**
 * @file    l7p_registers.hpp
 * @brief   L7P 爬绳器寄存器地址与量纲常量
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note    地址常量的行尾引用是 tools/check-manual-citations.sh 的强制项，删掉 CI 会红。
 */

#pragma once
#include <cstdint>
namespace km3::drivers::l7p::reg {
inline constexpr std::uint16_t kMode = 0x0003;  // docs/硬件手册/L7P/协议/寄存器与状态.md:183
inline constexpr std::uint16_t kVirtualIo = 0x0035;  // docs/硬件手册/L7P/协议/寄存器与状态.md:191
inline constexpr std::uint16_t kSpeedSource = 0x0301;  // docs/硬件手册/L7P/协议/寄存器与状态.md:208
inline constexpr std::uint16_t kDirectionSource = 0x0303;  // docs/硬件手册/L7P/协议/寄存器与状态.md:209
inline constexpr std::uint16_t kTargetRpm = 0x0309;  // docs/硬件手册/L7P/协议/寄存器与状态.md:211
inline constexpr std::uint16_t kAccel = 0x0319;  // docs/硬件手册/L7P/协议/寄存器与状态.md:212
inline constexpr std::uint16_t kDecel = 0x031B;  // docs/硬件手册/L7P/协议/寄存器与状态.md:212
inline constexpr std::uint16_t kDi1Function = 0x0401;  // docs/硬件手册/L7P/协议/寄存器与状态.md:219
inline constexpr std::uint16_t kDo3Function = 0x0419;  // docs/硬件手册/L7P/协议/寄存器与状态.md:221
inline constexpr std::uint16_t kBrakeWait = 0x044D;  // docs/硬件手册/L7P/协议/寄存器与状态.md:226
inline constexpr std::uint16_t kStopMode = 0x050D;  // docs/硬件手册/L7P/协议/寄存器与状态.md:380
inline constexpr std::uint16_t kAlarm = 0x0B03;  // docs/硬件手册/L7P/协议/寄存器与状态.md:247
inline constexpr std::uint16_t kState = 0x0B05;  // docs/硬件手册/L7P/协议/寄存器与状态.md:247
inline constexpr std::uint16_t kPhysicalInputs = 0x0B11;  // docs/硬件手册/L7P/协议/寄存器与状态.md:248
inline constexpr std::uint16_t kPhysicalOutputs = 0x0B12;  // docs/硬件手册/L7P/协议/寄存器与状态.md:249
inline constexpr std::uint16_t kFilteredSpeed = 0x0B2C;  // docs/硬件手册/L7P/协议/寄存器与状态.md:250
inline constexpr std::uint16_t kReady = 1;
inline constexpr std::uint16_t kRun = 2;
inline constexpr std::uint16_t kFault = 4;
inline constexpr std::uint16_t kBrakeReleased = 4;
inline constexpr std::uint16_t kServoOn = 3;
inline constexpr std::uint16_t kBrakeOff = 3;
inline constexpr int kDriveRpmLimit = 10000;
inline constexpr double kSpeedUnitsPerRpm = 10;
inline constexpr std::uint16_t kStopModeDynamicBrakeMax = 2;
inline constexpr std::uint16_t kStateBlockCount = 3;
inline constexpr std::uint16_t kIoBlockCount = 2;
inline constexpr std::uint16_t kSpeedBlockCount = 2;
}  // namespace km3::drivers::l7p::reg
