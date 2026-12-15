/**
 * @file    x6_plus_protocol.hpp
 * @brief   好盈 ESC HW-UAVCAN 自定义 CAN 帧编解码
 *
 * @hardware
 *   手册：Hobbywing ESC CAN Protocol B04.1.12-20230515（共 36 页）
 *   帧格式：29bit 扩展数据帧，经典 CAN 2.0B，总线速率最高 1Mbps
 *   协议族：HW-UAVCAN（厂家自定义协议，不是 CANopen）
 *
 * @note
 *   - 本文件只做字节级编解码：不打开总线、不持有连接、不依赖框架任何头文件，
 *     可脱离开发板单独编译与测试。
 *   - 通道编号 CH1..CH4 是 1-based（手册 P23 说明 6）；换算成数组下标在驱动层完成，
 *     本层只认 0-based 下标。
 *   - 油门字段 14bit，bit13 为符号位（手册 P19 说明 2）。协议不支持负油门，
 *     本层只编码 0..8191，不做符号扩展。
 */
#pragma once

#include <cstdint>

namespace km3::drivers::x6_plus {

/* ==== 帧常量：优先级与帧类型 ID（手册 4.3.2 数据帧类型表 P11-P12）==== */

inline constexpr std::uint8_t kPriorityHighest = 0x00;
inline constexpr std::uint8_t kPriorityMedium = 0x10;
inline constexpr std::uint8_t kPriorityLowest = 0x1F;

/** 4.4.3 ESC Thr Ready Control(20012)：油门使能 0xAA / 失能 0x55，广播帧 */
inline constexpr std::uint16_t kMsgThrReadyControl = 20012;
/** 4.4.4 FRAME_MSG_GET_ESC_ID(20013)：查询 ESC ID 与油门通道，广播帧 */
inline constexpr std::uint16_t kMsgGetEscId = 20013;
/** 4.4.6 MSG1(20050)：转速 / 油门 / 状态位，ESC 主动上报 */
inline constexpr std::uint16_t kMsgStatus1 = 20050;
/** 4.4.7 MSG2(20051)：电压 / 电流 / 温度，ESC 主动上报 */
inline constexpr std::uint16_t kMsgStatus2 = 20051;
/** 4.4.8 MSG3(20052)：MOS / 电容 / 电机温度，ESC 主动上报 */
inline constexpr std::uint16_t kMsgStatus3 = 20052;
/** 4.4.9 RawCommand(20100)：CAN 数字油门，四轴单帧 14bit×4，广播帧 */
inline constexpr std::uint16_t kMsgRawCommand = 20100;

/** 4.4.21 Throttle Select(215)：油门信号源选择（0=CAN 数字油门，1=PWM 默认） */
inline constexpr std::uint8_t kSrvThrottleSelect = 215;

/* ==== 编解码常量 ==== */

/** 单帧油门通道数：四轴单帧 14bit×4=56bit=7Byte 有效负载（手册 P18） */
inline constexpr std::uint8_t kChannelCount = 4;
/** 数字油门满量程：0 为 0 油门，8191 为满油门（手册 P19） */
inline constexpr std::uint16_t kThrottleMax = 8191;
/** ESC node id 合法范围：1..0x7D，0 / 0x7E / 0x7F 保留（手册 P23 说明 5） */
inline constexpr std::uint8_t kNodeIdMin = 1;
inline constexpr std::uint8_t kNodeIdMax = 0x7D;
/** 油门通道合法编号 CH1..CH4（手册 P23 说明 6，最大支持 8 个，本协议帧只装 4 个） */
inline constexpr std::uint8_t kChannelNumberMin = 1;
inline constexpr std::uint8_t kChannelNumberMax = kChannelCount;

/* ==== 29bit ID 与尾字节（手册 4.1.2 ID field P7、4.1.3 CAN Payload P8-P9）==== */

std::uint32_t MessageId(std::uint8_t priority, std::uint16_t message_type,
                        std::uint8_t source_node_id) noexcept;
std::uint32_t ServiceRequestId(std::uint8_t priority, std::uint8_t service_type,
                               std::uint8_t destination_node_id,
                               std::uint8_t source_node_id) noexcept;

/** 单帧传输尾字节：start=1 end=1 toggle=0，低 5 位为 Transfer ID（0..31） */
std::uint8_t TailByte(std::uint8_t transfer_id) noexcept;
bool HasSingleFrameTail(std::uint8_t tail) noexcept;

/* ==== 线缆帧：不含 CAN 标志位，由驱动层补齐扩展帧属性 ==== */

struct WireFrame {
    std::uint32_t id = 0;
    std::uint8_t size = 0;
    std::uint8_t data[8] = {};
};

/* ==== 编码 ==== */

/** 四通道 14bit 打包：每通道低 8 位在前、高 6 位在后，整体按位从高到低填充 */
void PackThrottle(const std::uint16_t channels[kChannelCount], std::uint8_t out[7]) noexcept;
/** PackThrottle 的逆运算，供诊断工具与测试回读已发帧 */
void UnpackThrottle(const std::uint8_t in[7], std::uint16_t channels[kChannelCount]) noexcept;

WireFrame EncodeRawCommand(std::uint8_t source_node_id, std::uint8_t transfer_id,
                           const std::uint16_t channels[kChannelCount]) noexcept;
/** 油门使能/失能广播帧。会同时作用于总线上全部 ESC，不得用于单侧停机 */
WireFrame EncodeReadyControl(std::uint8_t source_node_id, std::uint8_t transfer_id,
                             bool enable) noexcept;
/** 油门信号源选择服务帧。参数写入 ESC Flash，只在零油门下、由一次性置备流程发送 */
WireFrame EncodeThrottleSelect(std::uint8_t source_node_id, std::uint8_t transfer_id,
                               std::uint8_t esc_node_id, bool can_source) noexcept;

/* ==== 遥测解码（手册 4.4.6-4.4.8 P16-P18）==== */

struct Status1 {
    std::uint16_t rpm;
    std::uint16_t pwm;
    std::uint16_t status;
};
struct Status2 {
    std::uint16_t voltage_0_1v;
    std::uint16_t current_0_1a;
    std::uint8_t temperature_c;
};
struct Status3 {
    std::uint8_t mos_c;
    std::uint8_t capacitor_c;
    std::uint8_t motor_c;
};

/** 长度、尾字节或字段越界即返回 false，调用方按“非法帧”计数，不得部分采纳 */
bool DecodeStatus1(const WireFrame& frame, Status1& out) noexcept;
bool DecodeStatus2(const WireFrame& frame, Status2& out) noexcept;
bool DecodeStatus3(const WireFrame& frame, Status3& out) noexcept;

/* ==== MSG1 状态位定义（手册 P16 位域表）==== */

inline constexpr std::uint16_t kStatusSourcePwm = 1U << 15U;
inline constexpr std::uint16_t kStatusReverse = 1U << 14U;
inline constexpr std::uint16_t kStatusCommError = 1U << 13U;
inline constexpr std::uint16_t kStatusAmpFault = 1U << 12U;
inline constexpr std::uint16_t kStatusMotorOpen = 1U << 11U;
inline constexpr std::uint16_t kStatusMosShort = 1U << 10U;
inline constexpr std::uint16_t kStatusMosOpen = 1U << 9U;
inline constexpr std::uint16_t kStatusStall = 1U << 8U;
inline constexpr std::uint16_t kStatusCapOverTemp = 1U << 7U;
inline constexpr std::uint16_t kStatusMosOverTemp = 1U << 6U;
inline constexpr std::uint16_t kStatusThrottleNotZero = 1U << 5U;
inline constexpr std::uint16_t kStatusThrottleLost = 1U << 4U;
inline constexpr std::uint16_t kStatusHomingDone = 1U << 3U;
inline constexpr std::uint16_t kStatusOverCurrent = 1U << 2U;
inline constexpr std::uint16_t kStatusUnderVoltage = 1U << 1U;
inline constexpr std::uint16_t kStatusOverVoltage = 1U << 0U;

/** 功率级 / 通信故障位：不含油门信号源、方向、定位完成、油门未归零与油门丢失 */
inline constexpr std::uint16_t kStatusFaultMask =
    kStatusCommError | kStatusAmpFault | kStatusMotorOpen | kStatusMosShort | kStatusMosOpen |
    kStatusStall | kStatusCapOverTemp | kStatusMosOverTemp | kStatusOverCurrent |
    kStatusUnderVoltage | kStatusOverVoltage;

bool HasFault(std::uint16_t status) noexcept;

/* ==== 百分比换算 ==== */

/** 0..100 线性映射到 0..8191；调用方须先拒绝 NaN、负值与超上限，本函数只做换算 */
std::uint16_t PercentToRaw(float percent) noexcept;
float RawToPercent(std::uint16_t raw) noexcept;

}  // namespace km3::drivers::x6_plus
