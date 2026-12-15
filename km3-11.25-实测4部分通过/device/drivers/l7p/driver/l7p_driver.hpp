/**
 * @file    l7p_driver.hpp
 * @brief   雷赛 L7P 爬绳器驱动边界适配（Modbus RTU / RS485）
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   端口：host 注入的逻辑总线（测试期 rs485-1）
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - 只借用 host 注入的 IRs485Device；不打开/关闭端点、不建线程、不自动重试。
 *   - 不写伺服参数、不清报警、不复位：预检只读，不满足就拒绝动作。
 *   - 单 owner、非实时调用；每次 PollResult 最多推进一次 HAL 事务。
 *   - host 经 Tick 接管后每轮只放一帧，串口占用不随 PollResult 次数放大。
 */
#pragma once
#include "km3/driver_host.hpp"
#include "km3/drivers/modbus_rtu.hpp"
#include "l7p_config.hpp"
#include <array>

namespace km3::drivers::l7p {

// 一组原始反馈位，仅供台架与诊断展示；不替代快照，也不参与命令判定缓存。
struct L7pDiagnostics {
    std::uint16_t alarm = 0;
    std::uint16_t state = 0;
    std::uint16_t physical_inputs = 0;
    std::uint16_t physical_outputs = 0;
    std::uint16_t virtual_io = 0;
    std::int32_t speed_tenths_rpm = 0;
};

class ClimbDriver final : public driver::IDriver {
public:
    using Clock = std::uint64_t (*)();
    ClimbDriver(const L7pConfig&, driver::BootId, IRs485Device&, Clock = nullptr);
    ~ClimbDriver() override = default;  // 不隐式停车、失能、复位或写参数。
    ClimbDriver(const ClimbDriver&) = delete;
    ClimbDriver& operator=(const ClimbDriver&) = delete;

    Status ConfigurationStatus() const noexcept { return configuration_status_; }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand&) override;
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest&) override;
    Status ReadSnapshot(driver::InstanceId, driver::DriverSnapshot&) const override;
    Result<driver::ResultEvent> PollResult() override;
    // host 的有界推进口：只补帧额，不做 I/O、分配或等待。
    void Tick(std::uint64_t) noexcept override;

    L7pDiagnostics Diagnostics() const noexcept {
        return {alarm_, state_, physical_, outputs_, virtual_io_, speed_tenths_};
    }
    // 已确认在转时为真；由反馈位决定，不是软件记忆。
    bool IsRunning() const noexcept { return running_; }

private:
    friend struct ClimbDriverFixture;  // 仅测试使用：注入样本时窗与安全边界。
    struct Pending {
        driver::CommandTicket ticket = 0;
        std::uint64_t deadline = 0;
        std::int16_t rpm = 0;
        bool sent = false;
        bool stop = false;
    };
    enum class Step {
        Idle,
        Preflight,
        ZeroBeforeEnable,
        Enable,
        EnableFeedback,
        RetargetCheck,
        Target,
        Feedback,
        StopZero,
        StopSpeed,
        StopDi,
        StopDo,
        StopPhysical,
        StopVirtual,
        Disable
    };
    std::uint64_t Now() const;
    void Event(const Pending&, driver::Phase, ErrorCode = ErrorCode::Ok);
    void Finish(ErrorCode = ErrorCode::Ok);
    void FailSample(ErrorCode);
    void Advance();
    // 本轮还能不能再推一帧；台架与单测直接驱动时不受限。
    bool BusSlot();
    // 空闲采样读失败后的下一次间隔：指数退避，避免链路断了每个周期都白等一次读超时。
    std::uint64_t IdleGapUs() const;
    // 写结果不明的补撤使能：一次调用最多推进一个 HAL 事务，成功才解除锁存。
    bool RetrySafetyDisable();
    bool ReadWords(std::uint16_t, std::uint16_t);
    bool Write(std::uint16_t, std::uint16_t);
    void Feedback();
    bool Publish();
    // 这条连接上已经完整核过一次静态配置项（模式/速度源/停机方式/DI 功能等）。
    static bool StaticRow(std::size_t index) noexcept;
    // 受控通信恢复：只在没有在途动作时重建会话，并等一次只读样本证明链路可信。
    bool TryRecoverSession(std::uint64_t now);
    // 把一次通信类故障记成"会话不可信"，并安排静默期之后重建。
    void ArmRecovery(ErrorCode error);
    static std::int32_t SignedWords(std::uint16_t, std::uint16_t);
    L7pConfig config_;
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
    std::array<driver::ResultEvent, 32> events_{};
    std::size_t event_head_ = 0, event_count_ = 0;
    Step step_ = Step::Idle;
    std::size_t preflight_index_ = 0, feedback_index_ = 0;
    std::array<std::uint16_t, 4> words_{};
    std::uint16_t virtual_io_ = 0;
    std::uint16_t alarm_ = 0, state_ = 0, physical_ = 0, outputs_ = 0;
    std::int32_t speed_tenths_ = 0;
    std::uint64_t sample_start_ = 0, next_poll_ = 0, release_after_ = 0;
    std::uint64_t stop_speed_deadline_ = 0;
    std::uint32_t brake_wait_us_ = 0;
    bool sample_in_progress_ = false, target_known_ = false;
    bool running_ = false;
    // 停止票据超时后已改走"强制撤使能"这条兜底路径，用来只走一遍、并在收尾时报超时。
    bool stop_forced_disable_ = false;
    // 写过使能位却不知道是否落地（或停止途中写失败）：锁存一条"必须把 SRV-ON 清掉"的意图，
    // 空闲时逐周期补写，直到写成功或尝试次数用尽。
    bool safety_disable_pending_ = false;
    bool safety_disable_virtual_known_ = false;
    unsigned safety_disable_attempts_ = 0;
    // 连续满足"停稳"判据的样本数；判据取 2，与简易机一致。
    unsigned stop_stable_ = 0;
    std::int16_t run_rpm_ = 0;
    double target_rpm_ = 0;
    bool target_enabled_ = false;
    // host 经 Tick 接管后每轮只放一帧，串口占用不随 Drain 的轮询次数放大。
    bool tick_paced_ = false;
    unsigned bus_budget_ = 0;
    // 空闲采样连续读失败的次数，用于退避。
    unsigned bus_fail_streak_ = 0;
    // 静态预检已经完整通过：同一条连接上不再逐条重读，只保留报警/状态/虚拟输入的动态核查。
    bool preflight_ok_ = false;
    // 通信会话是否可信：出过超时/校验错并重建会话后，要等一次有效只读样本才重新开放命令。
    bool session_verified_ = true;
    // 下一次允许尝试重建会话的时刻；0 表示没有待恢复的会话。
    std::uint64_t recover_at_us_ = 0;
    driver::DriverSnapshot snapshot_{};
};
driver::DriverModelRegistration Registration();
}  // namespace km3::drivers::l7p
