/**
 * @file    relay_driver.hpp
 * @brief   继电器板驱动边界适配（十路线圈读写、H 桥互锁正反转、写后回读确认）
 *
 * @hardware
 *   型号：ZS-DI0-R-10A-10-R-485
 *   ID  ：0x12（站号 18，用户确认）
 *   端口：host 注入的逻辑总线 rs485-1（与爬绳器 L7P 共用）
 *   波特率：9600，8N1
 *   通信协议：Modbus RTU（FC01 读线圈 / FC05 单线圈 / FC0F 配对线圈）
 *
 * @note
 *   - 只借用 host 注入的 IRs485Device；不建线程、不重试、不写参数。
 *   - 通道3+5吸合是毛刷正转、通道4+6吸合是毛刷反转，互锁在驱动内完成，任何上层都绕不过。
 *   - 线圈回读只证明输出位，不证明毛刷转动；停止判据单独由框架确认。
 *   - 这条口与爬绳器共用：本驱动一旦失败就尽快重建会话，并把离线巡检降到低频，
 *     不让一台没上电的继电器长期占住总线。
 */

#pragma once
#include "km3/driver_host.hpp"
#include "km3/drivers/modbus_rtu.hpp"
#include "relay_config.hpp"
#include <array>

namespace km3::drivers::zs_di0_r_10a_10_r_485 {

// 最近一次回读的输出位图与方向，仅供台架与诊断展示；不替代快照，也不参与命令判定缓存。
struct RelayDiagnostics {
    std::uint16_t outputs = 0;   // bit0..bit9 对应逻辑通道 1..10
    bool outputs_known = false;
    bool forward_on = false;
    bool reverse_on = false;
    bool interlock_fault = false;
    std::uint16_t forced_off = 0;  // 待强制断开的通道位：停止补断与互锁补断
};

// 毛刷方向意图：由通道 3／4 的吸合申请换算，不对外暴露“电源＋方向”组合。
enum class BrushDirection : std::uint8_t { Idle = 0, Forward = 1, Reverse = 2 };

class RelayDriver final : public driver::IDriver {
public:
    using Clock = std::uint64_t (*)();
    RelayDriver(const RelayConfig&, driver::BootId, IRs485Device&, Clock = nullptr);
    ~RelayDriver() override = default;  // 不隐式全关、不重发、不写参数。
    RelayDriver(const RelayDriver&) = delete;
    RelayDriver& operator=(const RelayDriver&) = delete;

    Status ConfigurationStatus() const noexcept { return configuration_status_; }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand&) override;
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest&) override;
    Status ReadSnapshot(driver::InstanceId, driver::DriverSnapshot&) const override;
    Result<driver::ResultEvent> PollResult() override;
    // host 的有界推进口：只补帧额，不做 I/O、分配或等待。
    void Tick(std::uint64_t) noexcept override;

    RelayDiagnostics Diagnostics() const noexcept {
        return {outputs_,
                outputs_known_,
                (outputs_ & OnBits()) == ForwardBit(),
                (outputs_ & OnBits()) == ReverseBit(),
                interlock_fault_,
                forced_off_};
    }
    // 已确认输出位对应的方向；未知一律 Idle，不靠软件记忆冒充已动作。
    BrushDirection Direction() const noexcept;

private:
    struct Pending {
        driver::CommandTicket ticket = 0;
        std::uint64_t deadline = 0;
        std::uint16_t channel = 0;
        bool enabled = false;
        bool stop = false;
        bool wrote = false;
        bool off_written = false;
        std::uint16_t target = 0;
    };
    enum class Step {
        Idle,
        PreRead,      // 读回十路，取得“吸合前的新鲜断开证据”
        Decide,       // 纯计算：目标位图与需要断开的位
        OffApply,     // 逐路写 OFF
        OffConfirm,   // 读回确认该路已断
        Gap,          // 换向断开等待，非阻塞
        OnApply,      // 写目标通道 ON
        OnConfirm,    // 读回确认目标位与互锁
        InterlockOff, // 检出 配对输出异常后的断开收尾
    };
    // 逻辑通道号换算成位图掩码；通道号已由配置校验限制在 1..10。
    std::uint16_t ForwardBit() const noexcept {
        return static_cast<std::uint16_t>((1U << (config_.forward_channel - 1)) |
                                          (1U << (config_.forward_pair_channel - 1)));
    }
    std::uint16_t ReverseBit() const noexcept {
        return static_cast<std::uint16_t>((1U << (config_.reverse_channel - 1)) |
                                          (1U << (config_.reverse_pair_channel - 1)));
    }
    std::uint64_t Now() const;
    void Event(const Pending&, driver::Phase, ErrorCode = ErrorCode::Ok);
    void Finish(ErrorCode = ErrorCode::Ok);
    void FailSample(ErrorCode);
    void Advance();
    bool BusSlot();
    bool ReadCoils(std::uint64_t started_us);
    bool WriteCoil(std::uint16_t channel, bool enabled);
    // 单帧写线圈，只做写与失败记账，不碰票据状态。
    bool WriteBrushRaw(std::uint16_t target);
    bool WriteCoilRaw(std::uint16_t channel, bool enabled);
    // 待断开位图里下一个该写的通道：优先毛刷四路，再按通道号从小到大。
    std::uint16_t PickOffChannel(std::uint16_t bits) const noexcept;
    // 强制断开收尾：没有票据时的最小断开路径，每轮一帧（毛刷四路同时断开）。
    bool ForceOffFrame();
    void Publish(std::uint64_t started_us);
    // 失败只记一处：结算样本、累计失败次数并按端口级故障安排会话重建。
    void NoteFailure(ErrorCode);
    // 共用的半双工口失步：由本驱动在没有在途动作时重建会话，把中断时间压到最小。
    void ArmRecovery(ErrorCode);
    bool TryRecoverSession(std::uint64_t now);
    std::uint64_t IdleGapUs() const;
    std::uint16_t OnBits() const noexcept;

    RelayConfig config_;
    driver::BootId boot_{};
    IRs485Device& device_;
    modbus::Client client_;
    Clock clock_;
    Status configuration_status_;
    std::array<Pending, 4> queue_{};
    std::size_t queued_ = 0;
    unsigned outstanding_normal_ = 0;
    Pending active_{};
    Pending stop_{};
    driver::CommandTicket stop_ticket_ = 0;
    driver::CommandTicket next_ticket_ = 1;
    std::array<driver::ResultEvent, 24> events_{};
    std::size_t event_head_ = 0, event_count_ = 0;
    Step step_ = Step::Idle;
    std::uint16_t outputs_ = 0;
    BrushDirection target_dir_ = BrushDirection::Idle;  // 最近一次命令申请的方向
    std::uint16_t write_cursor_ = 0;  // 最近一路写过的通道号
    std::uint16_t pending_off_ = 0;   // 本次票据还需要断开的位
    std::uint32_t off_attempts_ = 0;
    std::uint32_t on_attempts_ = 0;
    bool outputs_known_ = false;
    bool needs_gap_ = false;
    bool needs_on_ = false;      // 本票据还需要把目标通道吸合
    bool stop_forced_ = false;
    bool interlock_fault_ = false;
    // 待强制断开的通道位：停止票据终态后剩下的收尾，以及空闲时读到的互锁补断。
    // 与票据生命周期无关，写完或有界放弃为止；只是内存态，重启即清空。
    std::uint16_t forced_off_ = 0;
    unsigned forced_off_attempts_ = 0;
    // 最近一次回读确认的吸合方向，与 毛刷四路都确认断开的单调时刻：跨票据换向靠这两个值算间隔。
    BrushDirection last_dir_ = BrushDirection::Idle;
    std::uint64_t last_off_us_ = 0;
    bool tick_paced_ = false;
    unsigned bus_budget_ = 0;
    unsigned fail_streak_ = 0;
    std::uint64_t next_poll_ = 0;
    std::uint64_t gap_until_ = 0;
    std::uint64_t retry_at_ = 0;      // 本票据下一次回读的时刻
    std::uint64_t recover_at_us_ = 0;
    driver::DriverSnapshot snapshot_{};
};

driver::DriverModelRegistration Registration();

}  // namespace km3::drivers::zs_di0_r_10a_10_r_485
