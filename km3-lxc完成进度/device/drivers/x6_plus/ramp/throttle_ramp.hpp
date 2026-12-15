/**
 * @file    throttle_ramp.hpp
 * @brief   原始油门斜坡：命令值立即生效，下发值按给定斜率追赶（缓起缓停）
 *
 * 放在驱动目录里但**不属于驱动**：`IDriver` 的 `SetThrusterPercent` 语义是"立刻给这个值"，
 * 驱动内做插值会让 `Sent` 与实际下发脱节。斜坡属油门整形，归调用方的周期重发点：
 * 台架 `tools/bench_x6_plus` 用它，整机 host 按 400Hz 重发时也用它，两边同一份算法，
 * 避免各写一套导致斜率漂移口径不一致。
 *
 * 用法（每周期一次）：
 *   ramp.SetCommand(target_raw, now_us);   // 上层要的油门，随时可改
 *   ramp.Update(now_us, up_per_s, down_per_s);
 *   Submit(ramp.value());                  // 真正下发的是这个
 */

#ifndef KM3_DRIVERS_X6_PLUS_RAMP_THROTTLE_RAMP_HPP_
#define KM3_DRIVERS_X6_PLUS_RAMP_THROTTLE_RAMP_HPP_

#include <cstdint>

namespace km3 {
namespace drivers {
namespace x6_plus {
namespace ramp {

/** 单个油门通道的斜坡状态机，无分配、无锁、无时钟依赖（时间由调用方传入） */
class ThrottleRamp {
public:
    /** 设置命令值：立即生效，下发值随后按斜率追上去 */
    void SetCommand(std::uint16_t raw, std::uint64_t now_us) {
        if (raw == command_) {
            return;
        }
        command_ = raw;
        // 目标一变就以"当前下发值"为新起点，避免半路换向时从旧起点算过去的距离
        goal_ = raw;
        from_ = value_;
        start_us_ = now_us;
    }

    /** 按时间把下发值推到此刻应在的位置：起点值 + 斜率 × 已过时间
     *
     *  必须是时间的纯函数，不能按周期累加固定步长：实际循环频率达不到标称值时，
     *  累加会把真实斜率压到设定值的几成（台架实测只有四成）。
     */
    void Update(std::uint64_t now_us, std::uint64_t up_per_s, std::uint64_t down_per_s) {
        if (goal_ != command_) {
            goal_ = command_;
            from_ = value_;
            start_us_ = now_us;
        }
        const std::uint64_t elapsed = now_us > start_us_ ? now_us - start_us_ : 0;
        if (command_ >= from_) {
            const std::uint64_t travel = up_per_s * elapsed / 1000000ULL;
            const std::uint64_t reached = static_cast<std::uint64_t>(from_) + travel;
            value_ = static_cast<std::uint16_t>(
                reached >= command_ ? command_ : static_cast<std::uint16_t>(reached));
            return;
        }
        const std::uint64_t travel = down_per_s * elapsed / 1000000ULL;
        const std::uint64_t remaining = static_cast<std::uint64_t>(from_) - command_;
        value_ = static_cast<std::uint16_t>(
            travel >= remaining ? command_ : static_cast<std::uint16_t>(from_ - travel));
    }

    /** 把下发值重新锚到给定的线上值，命令值不变
     *
     *  发送失败时用：失败的那一帧没出去，总线上仍是上一次成功的值。
     *  不重锚的话，下一帧会带着"按时间已经走完"的值突然跳过去，等于阶跃给油。
     */
    void Adopt(std::uint16_t value, std::uint64_t now_us) {
        value_ = value;
        from_ = value;
        goal_ = command_;
        start_us_ = now_us;
    }

    /** 命令值与下发值一起清零，重新计时 */
    void Reset() {
        command_ = 0;
        value_ = 0;
        from_ = 0;
        goal_ = 0;
        start_us_ = 0;
    }

    /** 命令值（上层要的油门） */
    std::uint16_t command() const { return command_; }
    /** 下发值（真正发给 ESC 的油门） */
    std::uint16_t value() const { return value_; }
    /** 是否已走到命令值 */
    bool settled() const { return value_ == command_; }

private:
    std::uint16_t command_ = 0;
    std::uint16_t value_ = 0;
    std::uint16_t from_ = 0;
    std::uint16_t goal_ = 0;
    std::uint64_t start_us_ = 0;
};

}  // namespace ramp
}  // namespace x6_plus
}  // namespace drivers
}  // namespace km3

#endif  // KM3_DRIVERS_X6_PLUS_RAMP_THROTTLE_RAMP_HPP_
