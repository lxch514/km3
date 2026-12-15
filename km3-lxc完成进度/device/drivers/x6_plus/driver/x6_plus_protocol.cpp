/**
 * @file    x6_plus_protocol.cpp
 * @brief   好盈 ESC HW-UAVCAN 自定义 CAN 帧编解码实现
 *
 * @note
 *   - 全部为无状态纯函数：不分配内存、不做 IO、不读取时钟。
 *   - 位打包顺序与手册 P19 的四轴示例一致：通道 0..3 依次取低字节、高 6 位，
 *     整体按位从高到低填满 7 字节。已验证 (1000,1000,1000,1000) → E8 0F A0 3E 80 FA 03。
 */
#include "x6_plus_protocol.hpp"

#include <cstddef>

namespace km3::drivers::x6_plus {
namespace {

/** 单帧传输尾字节高 3 位：start=1、end=1、toggle=0 */
constexpr std::uint8_t kTailStartEnd = 0xC0;

std::uint16_t ReadLe16(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[0]) |
                                      (static_cast<std::uint16_t>(bytes[1]) << 8U));
}

}  // namespace

std::uint32_t MessageId(std::uint8_t priority, std::uint16_t message_type,
                        std::uint8_t source_node_id) noexcept {
    return (static_cast<std::uint32_t>(priority) & 0x1FU) << 24U |
           static_cast<std::uint32_t>(message_type) << 8U |
           (static_cast<std::uint32_t>(source_node_id) & 0x7FU);
}

std::uint32_t ServiceRequestId(std::uint8_t priority, std::uint8_t service_type,
                               std::uint8_t destination_node_id,
                               std::uint8_t source_node_id) noexcept {
    return (static_cast<std::uint32_t>(priority) & 0x1FU) << 24U |
           static_cast<std::uint32_t>(service_type) << 16U | (1U << 15U) |
           (static_cast<std::uint32_t>(destination_node_id) & 0x7FU) << 8U | (1U << 7U) |
           (static_cast<std::uint32_t>(source_node_id) & 0x7FU);
}

std::uint8_t TailByte(std::uint8_t transfer_id) noexcept {
    return static_cast<std::uint8_t>(kTailStartEnd | (transfer_id & 0x1FU));
}

bool HasSingleFrameTail(std::uint8_t tail) noexcept {
    return (tail & 0xE0U) == kTailStartEnd;
}

void PackThrottle(const std::uint16_t channels[kChannelCount], std::uint8_t out[7]) noexcept {
    for (std::size_t i = 0; i < 7; ++i) {
        out[i] = 0;
    }
    std::size_t bit = 0;
    for (std::uint8_t ch = 0; ch < kChannelCount; ++ch) {
        const std::uint16_t value = static_cast<std::uint16_t>(channels[ch] & kThrottleMax);
        const std::uint8_t low = static_cast<std::uint8_t>(value & 0xFFU);
        const std::uint8_t high = static_cast<std::uint8_t>((value >> 8U) & 0x3FU);
        for (int b = 7; b >= 0; --b, ++bit) {
            out[bit / 8] = static_cast<std::uint8_t>((out[bit / 8] << 1U) | ((low >> b) & 1U));
        }
        for (int b = 5; b >= 0; --b, ++bit) {
            out[bit / 8] = static_cast<std::uint8_t>((out[bit / 8] << 1U) | ((high >> b) & 1U));
        }
    }
}

void UnpackThrottle(const std::uint8_t in[7], std::uint16_t channels[kChannelCount]) noexcept {
    std::size_t bit = 0;
    for (std::uint8_t ch = 0; ch < kChannelCount; ++ch) {
        std::uint16_t low = 0;
        for (int b = 0; b < 8; ++b, ++bit) {
            const std::uint8_t source =
                static_cast<std::uint8_t>((in[bit / 8] >> (7 - (bit % 8))) & 1U);
            low = static_cast<std::uint16_t>((low << 1U) | source);
        }
        std::uint16_t high = 0;
        for (int b = 0; b < 6; ++b, ++bit) {
            const std::uint8_t source =
                static_cast<std::uint8_t>((in[bit / 8] >> (7 - (bit % 8))) & 1U);
            high = static_cast<std::uint16_t>((high << 1U) | source);
        }
        channels[ch] = static_cast<std::uint16_t>(low | (high << 8U));
    }
}

WireFrame EncodeRawCommand(std::uint8_t source_node_id, std::uint8_t transfer_id,
                           const std::uint16_t channels[kChannelCount]) noexcept {
    WireFrame frame;
    frame.id = MessageId(kPriorityHighest, kMsgRawCommand, source_node_id);
    frame.size = 8;
    PackThrottle(channels, frame.data);
    frame.data[7] = TailByte(transfer_id);
    return frame;
}

WireFrame EncodeReadyControl(std::uint8_t source_node_id, std::uint8_t transfer_id,
                             bool enable) noexcept {
    WireFrame frame;
    frame.id = MessageId(kPriorityMedium, kMsgThrReadyControl, source_node_id);
    frame.size = 2;
    frame.data[0] = static_cast<std::uint8_t>(enable ? 0xAA : 0x55);
    frame.data[1] = TailByte(transfer_id);
    return frame;
}

WireFrame EncodeThrottleSelect(std::uint8_t source_node_id, std::uint8_t transfer_id,
                               std::uint8_t esc_node_id, bool can_source) noexcept {
    WireFrame frame;
    frame.id = ServiceRequestId(kPriorityMedium, kSrvThrottleSelect, esc_node_id, source_node_id);
    frame.size = 2;
    frame.data[0] = static_cast<std::uint8_t>(can_source ? 0x00 : 0x01);
    frame.data[1] = TailByte(transfer_id);
    return frame;
}

bool DecodeStatus1(const WireFrame& frame, Status1& out) noexcept {
    if (frame.size != 7 || !HasSingleFrameTail(frame.data[6])) {
        return false;
    }
    const std::uint16_t rpm = ReadLe16(&frame.data[0]);
    const std::uint16_t pwm = ReadLe16(&frame.data[2]);
    if (pwm > kThrottleMax) {
        return false;
    }
    out.rpm = rpm;
    out.pwm = pwm;
    out.status = ReadLe16(&frame.data[4]);
    return true;
}

bool DecodeStatus2(const WireFrame& frame, Status2& out) noexcept {
    if (frame.size != 6 || !HasSingleFrameTail(frame.data[5])) {
        return false;
    }
    out.voltage_0_1v = ReadLe16(&frame.data[0]);
    out.current_0_1a = ReadLe16(&frame.data[2]);
    out.temperature_c = frame.data[4];
    return true;
}

bool DecodeStatus3(const WireFrame& frame, Status3& out) noexcept {
    if (frame.size != 8 || !HasSingleFrameTail(frame.data[7])) {
        return false;
    }
    out.mos_c = frame.data[0];
    out.capacitor_c = frame.data[1];
    out.motor_c = frame.data[2];
    return true;
}

bool HasFault(std::uint16_t status) noexcept {
    return (status & kStatusFaultMask) != 0;
}

std::uint16_t PercentToRaw(float percent) noexcept {
    if (!(percent > 0.0F)) {
        return 0;
    }
    if (percent >= 100.0F) {
        return kThrottleMax;
    }
    return static_cast<std::uint16_t>(percent * static_cast<float>(kThrottleMax) / 100.0F + 0.5F);
}

float RawToPercent(std::uint16_t raw) noexcept {
    return static_cast<float>(raw) * 100.0F / static_cast<float>(kThrottleMax);
}

}  // namespace km3::drivers::x6_plus
