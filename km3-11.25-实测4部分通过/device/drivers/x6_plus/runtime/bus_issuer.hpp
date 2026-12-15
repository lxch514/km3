/**
 * @file    bus_issuer.hpp
 * @brief   一条 CAN 总线上的唯一下发点：保存各路业务目标、按单调时钟整形油门、
 *          每周期组一帧原子提交，并承担上电与停止的帧序
 *
 * @hardware
 *   型号：好盈 HW-UAVCAN ESC，协议手册 B04.1.12；RawCommand=20100 为广播帧
 *   端口：由调用方注入的 ICanDevice，逻辑总线名在构造时给出
 *
 * @note
 *   - 为什么必须集中到一处：RawCommand 是广播帧，左右两侧装在同一个负载里。
 *     逐台 Submit 是两台各自组帧各发一次——先发的那帧带着对侧旧值，两侧永远差一帧
 *     才落地；发送失败时还会各写一半共享状态。这里一帧同时带走两侧，成败也只有一份。
 *   - 不建线程、不做定时器、不 sleep：Pump 由调用方的周期点驱动
 *     （台架 400Hz；整机由已批准的调度点驱动，周期取 `kRawCommandPeriodUs`）。
 *   - 整机路径上由 StartPeriodicSender 起一个专用发帧线程，本对象从此是这条总线唯一的
 *     发帧者：边界线程还要跑 RS485 同步事务，一次串口超时就能把它按毫秒级拖住，
 *     CAN 周期发送跟着被拖到 200Hz 以下，电调就会报油门丢失。
 *   - 发送成功只证明本机把帧交给了总线，不证明 ESC 收到，更不证明风扇真的转了；
 *     转速/实测油门要看新鲜遥测，两者在界面上必须分开显示。
 *   - 停车与上电序一律走这里：正常停车按已批准的下行斜率缓降，急停直接写零并保持零帧；
 *     任何一步都不在驱动内部完成，避免"驱动自己决定什么时候停"。
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

#include "km3/hal/can_device.hpp"
#include "km3/result.hpp"
#include "periodic_axis.hpp"
#include "throttle_ramp.hpp"
#include "x6_plus_bus.hpp"
#include "x6_plus_config.hpp"
#include "x6_plus_protocol.hpp"

namespace km3::drivers::x6_plus::runtime {

/**
 * 整机是否启用专用发帧线程。缺省开：整机上边界线程还要跑 RS485 同步事务，
 * 不能让它决定油门帧的节拍。台架与单测把它关掉，保持"发送时刻完全由调用方决定"。
 */
bool DedicatedSenderEnabled() noexcept;
void SetDedicatedSenderEnabled(bool enabled) noexcept;

/** 一条总线上的周期发射器：本例中一条总线只有一份，两侧油门共用 */
class BusIssuer final {
public:
    /** 单路油门的上限与升/降斜率：两侧各配一份，不共用同一个数 */
    struct AxisSetting {
        std::uint16_t max_raw = kThrottleMax;
        std::uint32_t up_per_s = kDefaultUpRawPerSecond;
        std::uint32_t down_per_s = kDefaultDownRawPerSecond;
    };

    struct Config {
        /** 本端 source node id，见 x6_plus_config.hpp 的核定状态 */
        std::uint8_t source_node_id = kControllerSourceNodeId;
        /** 帧周期；只在调用方按它排节拍时有意义，本模块自身不依赖它 */
        std::uint32_t period_us = kRawCommandPeriodUs;
        AxisSetting axes[kChannelCount]{};
        /** 是否已获准由本模块发 Ready 使能（显式上电策略）。缺省 false：一帧 Ready 都不发 */
        bool ready_enable_approved = false;
        /** 是否已获准在退出/急停时发 Ready 失能（广播失能会同时停掉两侧） */
        bool disable_approved = false;
        std::uint32_t zero_frames_before_ready = kZeroFramesBeforeReady;
        std::uint32_t zero_frames_after_ready = kZeroFramesAfterReady;
        std::uint32_t zero_frames_before_disable = kZeroFramesBeforeDisable;
    };

    /** 上电与停止的帧序所处阶段；Idle/Enabled 都按业务目标走，区别只在于是否已使能 */
    enum class Phase : std::uint8_t {
        Idle = 0, ZeroBeforeReady = 1, ZeroAfterReady = 2, Enabled = 3,
        Stopping = 4, Disabling = 5,
    };

    /** 一个周期的结果：发没发出去、这一帧带的各路值是多少 */
    struct Report {
        Status status{};
        bool sent = false;
        /** 本周期是否到了该发帧的时刻；调用方比周期问得更勤时为 false，且一帧都没发 */
        bool due = false;
        /** 本周期实际下发的各路原始油门；未绑定的通道是总线上一次成功发出的值 */
        std::uint16_t wire[kChannelCount] = {};
    };

    /** bus_name 对应的共享状态由本对象借用，析构时归还 */
    BusIssuer(const char* bus_name, ICanDevice* can, const Config& config) noexcept;
    ~BusIssuer();

    BusIssuer(const BusIssuer&) = delete;
    BusIssuer& operator=(const BusIssuer&) = delete;

    /** 共享总线状态是否取到；取不到时本对象一律返回 EInvalidConfig，不空转 */
    bool Attached() const noexcept { return bus_ != nullptr; }

    /** 绑定一路油门；一个通道只允许一路，重复绑定别的实例即拒绝 */
    Status Bind(PeriodicAxis& axis);
    void Unbind(PeriodicAxis& axis);

    /**
     * 登记整组业务目标：任一路下发都作用到这条总线上所有已绑定通道。
     * 同步组里没有"只给左边加油"这回事——两侧一旦不同步，推进方向就会偏。
     * 目标非零时同时解除停车态（新命令覆盖旧停止）；但**组级停止锁存期间一律拒绝非零目标**。
     */
    Status SetGroupTarget(std::uint16_t raw) noexcept;
    /** 当前整组业务目标；未登记过返回 0 */
    std::uint16_t GroupTarget() const noexcept;
    /** 周期点：整形 → 组帧 → 只发一次 → 成功才提交共享值
     *
     *  按 `period_us` 自己卡节拍：整机那边一次 Tick 只隔 1ms，若每个 Tick 都发，
     *  实际帧率会翻到标称值的两倍以上。没到点直接返回 due=false，一帧不发。
     */
    Report Pump(std::uint64_t now_us) noexcept;

    /**
     * 起专用发帧线程：此后本对象是这条总线唯一的发帧者，其他线程调 Pump 只读值不发帧。
     * 起不来（线程创建失败）时返回错误，调用方退回由自己的周期点驱动 Pump。
     */
    Status StartPeriodicSender() noexcept;
    /** 停发帧线程；幂等，析构时自动调用 */
    void StopPeriodicSender() noexcept;
    /** 发帧线程是否在跑 */
    bool PeriodicSenderActive() const noexcept {
        return sender_running_.load(std::memory_order_acquire);
    }

    /** 上电：双零 → 一次 Ready → 连续双零待命。未获准时返回 ECommandRejected 且不发帧 */
    Status BeginPowerOn() noexcept;
    /** 正常停车：两侧按下行斜率降到零后按住，由后续 Pump 推进 */
    Status RequestRampDown() noexcept;
    /** 急停/通信失效/退出：直接写零并保持零帧；获准时再补一次 Ready 失能 */
    Status RequestHardStop() noexcept;
    /** 所有已绑定的下发值都已到零 */
    bool AllStopped() const noexcept;
    /** 解除停车态，重新跟随业务目标 */
    Status ReleaseStop() noexcept;
    /**
     * 重连/总线重建后调用：清掉所有非零目标、回到未使能，不自动再使能，
     * 也不保留"仍然停在零位"的假象——下一次要先显式上电。
     */
    void ResetAfterReconnect() noexcept;

    Phase CurrentPhase() const noexcept;
    std::uint64_t FramesSent() const noexcept;
    std::uint64_t FramesRejected() const noexcept;
    /** 本路当前业务目标与下发值，供诊断与台架显示 */
    std::uint16_t CommandRaw(std::uint8_t channel_index) const noexcept;
    std::uint16_t WireRaw(std::uint8_t channel_index) const noexcept;

private:
    /** 已持总线锁时登记整组目标 */
    void SetGroupTargetLocked(std::uint16_t raw) noexcept;
    /** 发帧线程主体：按 period_us 绝对推进，不补发欠下的帧 */
    void SenderLoop() noexcept;
    /** 真正推进整形、判据、组帧与发送的那一段；发帧线程与周期点共用，不做"谁在发"的判定 */
    Report PumpInternal(std::uint64_t now_us) noexcept;
    /** 只把当前各路上报给调用方，不发帧；要求已持有总线锁 */
    void ReportOnly(Report& report) const noexcept;

    BusFrameState* bus_ = nullptr;
    ICanDevice* can_ = nullptr;
    Config config_{};
    AxisSetting settings_[kChannelCount]{};
    PeriodicAxis* axes_[kChannelCount]{};
    ramp::ThrottleRamp ramps_[kChannelCount]{};
    Phase phase_ = Phase::Idle;
    /** 当前阶段已经发过多少帧（上电与失能序用） */
    std::uint32_t sequence_frames_ = 0;
    /** 这次停车是否已采过起点：起点只能在请求停止之后、值还在动的第一帧采一次 */
    bool stop_active_ = false;
    /** 停车会话的起点：峰值与各路起点值，用来给每路折算"同时到零"的下行斜率 */
    std::uint16_t stop_peak_ = 0;
    std::uint16_t stop_from_[kChannelCount] = {};
    /** 上一帧的实际发出时刻；0 表示还没有发过，第一次 Pump 一定到点 */
    std::uint64_t last_pump_us_ = 0;
    std::uint64_t frames_sent_ = 0;
    std::uint64_t frames_rejected_ = 0;
    /** 专用发帧线程：置位后本对象独占这条总线的发送 */
    std::thread sender_;
    std::atomic<bool> sender_running_{false};
    std::atomic<bool> sender_stop_{false};
};

}  // namespace km3::drivers::x6_plus::runtime
