/**
 * @file    periodic_axis.hpp
 * @brief   周期发射模块对"一路油门"的最小要求：通道下标、业务目标、上限与落地回执
 *
 * @note
 *   - 只声明接口，不含实现：发射模块因此可以脱离驱动单独测试，
 *     驱动也不必把内部状态暴露给发射模块。
 *   - 回执分两种：`OnFrameLanded` 表示承载本路值的那一帧真的发出去了，
 *     `OnFrameDropped` 表示这一帧没发出去。两者都只由持有总线锁的唯一发送点调用。
 */
#pragma once

#include <cstdint>

#include "km3/result.hpp"

namespace km3::drivers::x6_plus::runtime {

/** 一路油门在周期发射中的身份 */
class PeriodicAxis {
public:
    virtual ~PeriodicAxis() = default;

    /** 本路在 RawCommand 里的通道下标，0 对应 CH1 */
    virtual std::uint8_t ChannelIndex() const noexcept = 0;
    /** 当前业务目标（原始油门），由上层命令写入；周期发射按斜率追它 */
    virtual std::uint16_t TargetRaw() const noexcept = 0;
    /** 本路允许的原始油门上界，来自实例配置 */
    virtual std::uint16_t MaxRaw() const noexcept = 0;

    /** 承载本路值的帧已成功发出；在等的票据在这里结清 */
    virtual void OnFrameLanded(std::uint16_t wire_raw, std::uint64_t now_us) noexcept = 0;
    /** 本周期这一帧没发出去；连续失败够多时要把在等的票据判为失败 */
    virtual void OnFrameDropped(ErrorCode error) noexcept = 0;
    /**
     * 周期点：推进本路的"反馈就绪"位与故障判据（失转、掉线）。
     * 必须由持有总线锁的统一发送点每周期调一次——只靠收帧推进的话，
     * "一路彻底没有帧了"这种形态永远判不出来。
     */
    virtual void OnPeriodic(std::uint64_t now_us) noexcept = 0;
};

}  // namespace km3::drivers::x6_plus::runtime
