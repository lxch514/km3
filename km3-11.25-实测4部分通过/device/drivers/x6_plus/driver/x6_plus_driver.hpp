/**
 * @file    x6_plus_driver.hpp
 * @brief   推进风扇 ESC（好盈 HW-UAVCAN）驱动边界适配层
 *
 * @hardware
 *   型号：好盈无刷动力系统 ESC，协议手册 B04.1.12
 *   端口：由框架注入的 ICanDevice（逻辑总线名来自配置，驱动不持有物理接口名）
 *   帧：29bit 扩展帧，经典 CAN，总线速率由 HAL 按配置打开
 *
 * @note
 *   - 只通过 host 注入的 ICanDevice 发送；不自行 Receive、不建线程、不做无界重试。
 *   - 本驱动不发送 Ready(0xAA/0x55) 与 ThrottleSelect：前者是执行器使能门控，后者写
 *     ESC Flash 且要求零油门，都必须由上层安全门控与书面授权决定。
 *   - 左右两个 ESC 的油门装在同一个 RawCommand 广播帧里，组帧状态按总线共享，
 *     因此单侧下发不会把另一侧清成零油门。
 *   - 共享的通道值只在**发送成功之后**更新：失败的候选值留在原处，
 *     否则对侧的下一次广播会把它顺带带出去，成了"没送达却生效"。
 *   - 总线交给周期发射模块（`runtime::BusIssuer`）之后，本驱动只登记业务目标，
 *     帧由那一处的唯一下发点组发；`Sent` 等承载它的那一帧真的发出去之后再补。
 *   - 识别"ESC 固件卡死后以异常高帧率重发恒定遥测"的失效形态：单看收到帧会把
 *     卡死误判为健康，故按帧间隔与载荷是否推进联合判定，命中后快照降级为 Fault。
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "km3/driver_api.hpp"
#include "km3/driver_host.hpp"
#include "periodic_axis.hpp"
#include "x6_plus_bus.hpp"
#include "x6_plus_protocol.hpp"

namespace km3::drivers::x6_plus {

namespace runtime {
class BusIssuer;
}

class PropulsionFanDriver final : public driver::IDriver, public runtime::PeriodicAxis {
public:
    PropulsionFanDriver(const driver::DriverInstanceConfig& config,
                        driver::DriverFactoryContext& context, BusFrameState& bus);
    ~PropulsionFanDriver() override;

    PropulsionFanDriver(const PropulsionFanDriver&) = delete;
    PropulsionFanDriver& operator=(const PropulsionFanDriver&) = delete;

    Result<driver::CommandTicket> Submit(const driver::DriverCommand& command) override;
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& request) override;
    Status ReadSnapshot(driver::InstanceId instance_id, driver::DriverSnapshot& out) const override;
    Result<driver::ResultEvent> PollResult() override;

    /** host 单一接收分发入口：只处理本实例 ESC 的 MSG1/MSG2/MSG3 */
    void OnFrame(const CanFrame& frame) noexcept;
    /** 本实例关心的接收过滤规则：三条遥测帧 ID */
    std::vector<CanFilter> Filters() const;

    /**
     * 有界推进口（整机路径）：只补一帧额、推进就绪与故障判据，**不做 I/O、不分配、不等待**。
     * 按 driver_api.hpp 的契约，物理周期/聚合/斜坡归唯一总线 owner：挂发射点与发帧都在
     * 那个 owner 的非 Tick 入口（PollResult）里做，Tick 里一帧都不发。
     */
    void Tick(std::uint64_t now_mono_us) noexcept override;

    /**
     * 显式上电：双零 → 一次 Ready → 连续双零待命。
     * Ready 是执行器门控，未获书面授权（kReadyEnableApproved）时返回 ECommandRejected 且一帧不发。
     */
    Status BeginPowerOn() noexcept;
    /** 急停/通信失效/退出：立刻写零并保持零帧；获准补失能时才发一次 Ready 失能 */
    Status HardStop() noexcept;
    /**
     * 组级停止复位的唯一入口：整组确实已停在零位时，解除停止锁存、重新允许运动。
     * 锁存不能被任何非零油门命令清除，只能从这里解。
     */
    Status ReleaseGroupStopLatch() noexcept;
    /** 框架解除急停时的显式复位入口：清组级停止锁存，下一拍重新走使能序 */
    Status ReleaseStopLatch() noexcept override;
    /** 整组是否处于停止锁存（此时任何非零命令都被拒绝） */
    bool GroupStopLatched() const noexcept;
    /** 停止锁存的原因；未锁存时为 GroupStopReason::None */
    GroupStopReason GroupStopLatchReason() const noexcept;
    /** 已绑定实例的通道位图：整组是否齐备看它 */
    std::uint8_t GroupBoundMask() const noexcept;
    /** 身份与遥测都就绪的通道位图：缺一路时非零命令必须被挡住 */
    std::uint8_t GroupReadyMask() const noexcept;
    /** 本路的身份+反馈是否就绪（收到过新鲜遥测）；供诊断与上层观察 */
    bool AxisReady() const noexcept { return axis_ready_; }
    /** 重连/总线重建后：清非零旧目标、作废旧票据、回到未使能，不自动再使能 */
    void ResetAfterReconnect() noexcept;
    /** 是否已由本实例挂上总线发射点（整机路径已接管）；台架直发路径为 false */
    bool HasBusIssuer() const noexcept { return issuer_ != nullptr; }

    /** 本次上电以来见过的最可信转速：判失转是否可信由它决定，供诊断与测试观察 */
    std::uint16_t MaxRpmSeen() const noexcept { return max_rpm_seen_; }
    /** 本实例在 RawCommand 中的通道下标，0 对应 CH1；供诊断与测试使用 */
    std::uint8_t ChannelIndex() const noexcept override { return channel_index_; }
    std::uint8_t EscNodeId() const noexcept { return esc_node_id_; }
    /** 当前业务目标（原始油门）；周期发射模块按斜率追这个值 */
    std::uint16_t TargetRaw() const noexcept override {
        return target_raw_.load(std::memory_order_relaxed);
    }
    /** 本路允许的原始油门上界，按实例配置的百分比上限折算 */
    std::uint16_t MaxRaw() const noexcept override;
    /** 承载本路值的那一帧已发出：在等的票据在这里结清 */
    void OnFrameLanded(std::uint16_t wire_raw, std::uint64_t now_us) noexcept override;
    /** 本周期这一帧没发出去：连续失败够多就把在等的票据判为失败，不让它悬着 */
    void OnFrameDropped(ErrorCode error) noexcept override;
    /** 统一发送点的周期点：推进就绪位与失转/掉线判据（失转/掉线要整组停） */
    void OnPeriodic(std::uint64_t now_us) noexcept override;
    /**
     * 重连/总线重建后清掉非零旧目标：ESC 可能已经退出使能，留着旧目标
     * 只会在下一帧被重新广播出去。同时把共享通道值归零。
     */
    void ClearTargets() noexcept;
    /** 被丢弃的非法帧 / 非本实例帧累计数，供诊断与上层观察通信异常 */
    std::uint32_t RejectedFrames() const noexcept { return rejected_frames_.load(); }
    /** 已判定遥测冻结（ESC 卡死但仍在灌恒定帧）时为真；接收回调会写，故用原子量 */
    bool IsTelemetryFrozen() const noexcept {
        return telemetry_frozen_.load(std::memory_order_relaxed);
    }
    /** 冻结状态下累计丢弃的遥测帧数，用于区分"没收到"与"收到但不再推进" */
    std::uint32_t FrozenFrames() const noexcept { return frozen_frames_.load(); }
    /**
     * 事件环预留被耗尽的次数。恒为 0 表示"预留 + 发前检查"确实守住了每张票据，
     * 非 0 说明调用方长期不取结果环，属契约违反，须如实上报而不是当成没事。
     */
    std::uint32_t EventOverflow() const noexcept { return event_overflow_.load(); }

private:
    /** 结果环容量；其中 kStopEventReserve 个位置只留给停止路径（框架要求队列满不得拒绝停止） */
    static constexpr std::size_t kEventCapacity = 8;
    static constexpr std::size_t kStopEventReserve = 2;
    /** 等待队列容量；其中 kStopWaitReserve 个位置只留给停止路径 */
    static constexpr std::size_t kMaxWaiting = 4;
    static constexpr std::size_t kStopWaitReserve = 1;

    struct Waiting {
        driver::CommandTicket ticket = 0;
        std::uint16_t raw = 0;
        /**
         * 这张票所属命令的截止时刻（来自 `DriverCommand` / `StopRequest`），0 表示调用方没给。
         * 过了这一刻还等不到结果的票必须自己收回来，否则普通等待位会被永远占住。
         */
        std::uint64_t deadline_us = 0;
        /** 这张票据已预留在结果环里的位置数：结清或判失败时按这个数归还，账要不回来就再也放不进新票据 */
        std::uint8_t reserved = 0;
        /** 已经报过 `Sent`：这类票据只能等反馈或超时，不能因为"目标被换掉"就判失败 */
        bool sent = false;
    };

    std::uint64_t Now() const noexcept;
    /** 入队一条结果事件；满了返回 false，调用方必须处理，不得静默丢弃 */
    bool PushEvent(const driver::ResultEvent& event) noexcept;
    /** 本次命令现在就入队的事件数（WriteAck 的两条都是立即入队） */
    std::size_t ImmediateEvents() const noexcept;
    /** 还要为晚到的终态事件预留的位置数（FeedbackReached 的确认） */
    std::size_t TerminalReserve() const noexcept;
    /** 发送前检查：现有空闲是否够本次命令用；for_stop 时才可动用停止预留 */
    bool HasEventRoom(std::size_t need, bool for_stop) const noexcept;
    /** 发送前检查：是否还有可用等待位；for_stop 时才可动用停止预留 */
    bool HasWaitRoom(bool for_stop) const noexcept;
    driver::ResultEvent MakeEvent(driver::Phase phase, driver::CommandTicket ticket,
                                  driver::CompletionBasis basis, ErrorCode error) const noexcept;
    Status SendFrame(const WireFrame& frame) noexcept;
    /**
     * 本驱动唯一的 I/O 推进点：挂上总线发射点并按节拍发一帧。
     * 只由 PollResult 调用（同一 owner 的非 Tick 入口），帧额由 Tick 补、轮询再多也不多发包。
     */
    void PumpBus() noexcept;
    /** 登记待确认票据；等待位不足返回 false（调用方须给终态，不能挂起） */
    bool RememberWaiting(driver::CommandTicket ticket, std::uint16_t raw,
                         std::uint64_t deadline_us) noexcept;
    /**
     * 过了命令截止时刻还没等到结果的票据：如实给终态并归还预留位。要求已持有总线锁。
     * 停车票除外——它的终态要等整组缓降到零，斜坡本身就要几秒，按截止时刻判超时是错的。
     */
    void ExpireWaiting(std::uint64_t now_us) noexcept;
    /**
     * 周期发射模式下结清在等的票据；要求已持有总线锁。
     * 只结清**这一帧确实承载了**的那一张：停车票要双零，运动票要真的带了这个目标值。
     */
    void SettleWaiting(std::uint16_t landed_raw) noexcept;
    /** 把在等的票据如实判为失败并清空；要求已持有总线锁 */
    void FailWaiting(ErrorCode error) noexcept;
    /** 新目标取代旧目标：把等不到的运动票据判失败，只留停车票；要求已持有总线锁 */
    void SupersedeWaiting(std::uint16_t new_target) noexcept;
    /** 已绑定的每一路是否都停在零位；要求已持有总线锁 */
    bool GroupWireZero() const noexcept;
    /** 整组最近一次**成功发出**的帧里最大的那一路油门；要求已持有总线锁 */
    std::uint16_t LandedRaw() const noexcept;
    /** 回零待命：整组已在零位并保持够久时，把普通停车与失转锁存放回待命；要求已持有总线锁 */
    void TryStandbyRelease(std::uint64_t now_us) noexcept;
    /** 刷新本路的身份+反馈就绪位（置位总线 ready_mask）；要求已持有总线锁 */
    void RefreshAxisReady(std::uint64_t now_us) noexcept;
    /** 失转与掉线判据；判到就停整组。要求已持有总线锁 */
    void CheckAxisHealth(std::uint64_t now_us) noexcept;
    /** 整组故障停机：组目标归零、整组缓降、组级锁存；要求已持有总线锁 */
    void TripGroupFault(GroupStopReason reason) noexcept;
    void OnStatus1(const WireFrame& frame, std::uint64_t now_us) noexcept;
    /** 本次 MSG1 与上一帧载荷完全相同（转速/油门/状态字都没变） */
    bool SameAsPreviousStatus1(const Status1& decoded) const noexcept;

    km3::DriverInstance config_;
    driver::BootId boot_{};
    ICanDevice* can_ = nullptr;
    const std::uint64_t* clock_ = nullptr;
    BusFrameState* bus_ = nullptr;

    std::uint8_t esc_node_id_ = 0;
    std::uint8_t channel_index_ = 0;

    driver::CommandTicket next_ticket_ = 1;
    driver::CommandTicket stop_ticket_ = 0;
    /** 保持语义：目标未变时复用该票据，避免周期重发把结果环压满 */
    driver::CommandTicket hold_ticket_ = 0;
    /**
     * 上次"保持"对应的命令截止时刻。框架的 DriverCommand 没有命令号，
     * 新业务命令与周期重发只能靠它区分：截止时刻不同就是新命令，必须拿自己的票据。
     */
    std::uint64_t hold_deadline_us_ = 0;
    /** 业务目标（原始油门）。周期发射模块在发送点读取，故用原子量 */
    std::atomic<std::uint16_t> target_raw_{0};
    bool has_target_ = false;
    /** 整机路径的总线发射点：首次 PollResult 时挂上，析构时归还 */
    runtime::BusIssuer* issuer_ = nullptr;
    /** 已经尝试过挂载：总线被别人接管时不再每轮重试 */
    bool issuer_attempted_ = false;
    /** host 已经接管（Tick 被调用过）：只有此时才由本实例去挂总线发射点 */
    bool tick_paced_ = false;
    /** 上电使能序已经提交过：提过就由发射点自己走完，遇到停止锁存再重新提交 */
    bool power_on_issued_ = false;
    /** 本轮还允许推进几帧总线：Tick 补额、PollResult 消费，轮询次数再多也不会多发包 */
    unsigned bus_budget_ = 0;
    /** 周期发射连续失败的帧数：够多说明这一段真的没出去，在等的票据不能悬着 */
    std::uint32_t dropped_streak_ = 0;
    /** 本路身份+反馈就绪：收到过通过校验的新鲜遥测才置位，超时由周期点清位 */
    bool axis_ready_ = false;
    /** 失转判据的计时起点；0 表示当前没有在计时（转速正常、油门不足或仍在启动宽限内） */
    std::uint64_t stall_since_us_ = 0;
    /** 本次启动段的起点：下发值刚从零抬起来的那一刻；0 表示当前不在启动段 */
    std::uint64_t start_us_ = 0;
    /** 整组下发值到零的开始时刻；0 表示此刻不在零位，回零待命按它计时 */
    std::uint64_t zero_since_us_ = 0;
    /** 本实例已经触发过整组故障停机，不重复动作也不重复改原因 */
    bool fault_tripped_ = false;

    std::uint64_t sample_seq_ = 0;
    std::uint64_t status1_us_ = 0;
    std::uint64_t status2_us_ = 0;
    std::uint64_t status3_us_ = 0;
    std::uint64_t newest_us_ = 0;
    /** 最近一帧通过身份/长度/协议校验的到达时刻（含冻结期），快照的接收时刻用它 */
    std::uint64_t last_rx_us_ = 0;
    Status1 status1_{};
    Status2 status2_{};
    Status3 status3_{};
    bool has_status1_ = false;
    /** 本会话见过的最大回传转速：用来判断这台电调的转速遥测是否可信 */
    std::uint16_t max_rpm_seen_ = 0;
    bool has_status2_ = false;
    bool has_status3_ = false;
    std::atomic<std::uint32_t> rejected_frames_{0};

    /** 连续"过快且载荷相同"的 MSG1 帧数；达到阈值才判为 ESC 卡死，载荷一变即从头计数 */
    std::uint32_t fast_streak_ = 0;
    std::atomic<bool> telemetry_frozen_{false};
    /** 判定冻结的时刻：其后有效样本时刻不再推进，快照必然过期 */
    std::uint64_t frozen_at_us_ = 0;
    /** 最近一帧 MSG1 的到达时刻（含冻结帧），帧间隔只能用它算，不能用有效样本时刻 */
    std::uint64_t last_frame_us_ = 0;
    std::atomic<std::uint32_t> frozen_frames_{0};

    Waiting waiting_[kMaxWaiting]{};
    std::size_t waiting_count_ = 0;

    driver::ResultEvent events_[kEventCapacity]{};
    std::size_t event_head_ = 0;
    std::size_t event_count_ = 0;
    /** 已承诺给晚到终态事件、但尚未入队的位置数 */
    std::size_t reserved_events_ = 0;
    std::atomic<std::uint32_t> event_overflow_{0};
};

}  // namespace km3::drivers::x6_plus
