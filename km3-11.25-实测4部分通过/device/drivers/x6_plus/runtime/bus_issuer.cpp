/**
 * @file    bus_issuer.cpp
 * @brief   单总线唯一下发点的实现：整形、组帧、一次提交与上电/停止帧序
 *
 * @note
 *   - 全部状态在一把按总线共享的自旋锁内推进，锁与驱动是同一把：
 *     驱动登记目标、本模块组帧发送，两者不能各拿一把锁。
 *   - 发送失败不提交候选值，只把整形值锚回总线上仍有效的值，
 *     因此失败期间既不会"少发一帧就跳变"，也不会让没送达的数值进入后续广播。
 *   - 无动态内存、无日志格式化、无系统调用阻塞。
 */
#include "bus_issuer.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "km3/clock.hpp"

namespace km3::drivers::x6_plus::runtime {

namespace {

/** 线缆帧转成 HAL 帧：补齐扩展帧属性 */
CanFrame ToCanFrame(const WireFrame& frame) noexcept {
    CanFrame out;
    out.id = frame.id;
    out.extended = true;
    out.remote = false;
    out.fd = false;
    out.bitrate_switch = false;
    out.dlc = frame.size;
    std::memcpy(out.data.data(), frame.data, frame.size);
    return out;
}

}  // namespace

namespace {

/** 专用发帧线程的进程级开关：整机开，台架与单测关。 */
std::atomic<bool> g_dedicated_sender{true};

}  // namespace

bool DedicatedSenderEnabled() noexcept {
    return g_dedicated_sender.load(std::memory_order_acquire);
}

void SetDedicatedSenderEnabled(bool enabled) noexcept {
    g_dedicated_sender.store(enabled, std::memory_order_release);
}

BusIssuer::BusIssuer(const char* bus_name, ICanDevice* can, const Config& config) noexcept
    : can_(can), config_(config) {
    bus_ = AcquireBus(bus_name);
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        settings_[i] = config_.axes[i];
    }
}

BusIssuer::~BusIssuer() {
    StopPeriodicSender();
    if (bus_ == nullptr) {
        return;
    }
    if (LockBus(*bus_)) {
        bus_->periodic = false;
        UnlockBus(*bus_);
    }
    ReleaseBus(bus_);
}

Status BusIssuer::StartPeriodicSender() noexcept {
    if (bus_ == nullptr || can_ == nullptr) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (sender_running_.load(std::memory_order_acquire)) {
        return Status::Ok();
    }
    sender_stop_.store(false, std::memory_order_release);
    sender_running_.store(true, std::memory_order_release);
    try {
        sender_ = std::thread(&BusIssuer::SenderLoop, this);
    } catch (...) {
        sender_running_.store(false, std::memory_order_release);
        return Status(ErrorCode::EInternal);
    }
    return Status::Ok();
}

void BusIssuer::StopPeriodicSender() noexcept {
    if (!sender_.joinable()) {
        sender_running_.store(false, std::memory_order_release);
        return;
    }
    sender_stop_.store(true, std::memory_order_release);
    sender_.join();
    sender_running_.store(false, std::memory_order_release);
}

void BusIssuer::SenderLoop() noexcept {
    const std::uint64_t period =
        config_.period_us != 0 ? config_.period_us : kRawCommandPeriodUs;
    std::uint64_t next = MonotonicUs();
    while (!sender_stop_.load(std::memory_order_acquire)) {
        (void)PumpInternal(MonotonicUs());
        next += period;
        const std::uint64_t now = MonotonicUs();
        if (now < next) {
            SleepUntilMonotonic(next);
        } else if (now > next + 4U * period) {
            // 落后超过四帧（被抢占/换页）：从此刻重新对表，不补发欠下的帧。
            next = now;
        }
    }
}

void BusIssuer::ReportOnly(Report& report) const noexcept {
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        report.wire[i] = axes_[i] != nullptr ? ramps_[i].value() : bus_->channels[i];
    }
}

Status BusIssuer::Bind(PeriodicAxis& axis) {
    if (bus_ == nullptr) {
        return Status(ErrorCode::EInvalidConfig);
    }
    const std::uint8_t channel = axis.ChannelIndex();
    if (channel >= kChannelCount) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (!LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    if (axes_[channel] != nullptr && axes_[channel] != &axis) {
        // 一个通道只允许一路：两个实例抢同一路会让"谁在控制"没有答案。
        UnlockBus(*bus_);
        return Status(ErrorCode::EInvalidConfig);
    }
    axes_[channel] = &axis;
    // 配置上限不得超过实例自己的授权上限，配置写大了以实例为准。
    settings_[channel].max_raw = std::min(config_.axes[channel].max_raw, axis.MaxRaw());
    // 绑定关系登记在总线上：整组是否齐备由它判断，缺一路时非零命令必须被挡住。
    bus_->bound_mask = static_cast<std::uint8_t>(bus_->bound_mask | (1U << channel));
    // 交给本模块之后，实例的 Submit 只登记目标，不再自己发帧。
    bus_->periodic = true;
    UnlockBus(*bus_);
    return Status::Ok();
}

void BusIssuer::Unbind(PeriodicAxis& axis) {
    if (bus_ == nullptr) {
        return;
    }
    const std::uint8_t channel = axis.ChannelIndex();
    if (channel >= kChannelCount) {
        return;
    }
    if (!LockBus(*bus_)) {
        return;
    }
    if (axes_[channel] == &axis) {
        axes_[channel] = nullptr;
        ramps_[channel].Reset();
        const auto clear_bit = static_cast<std::uint8_t>(~(1U << channel));
        bus_->bound_mask = static_cast<std::uint8_t>(bus_->bound_mask & clear_bit);
        bus_->ready_mask = static_cast<std::uint8_t>(bus_->ready_mask & clear_bit);
    }
    bool any = false;
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        any = any || axes_[i] != nullptr;
    }
    bus_->periodic = any;
    UnlockBus(*bus_);
}

void BusIssuer::SetGroupTargetLocked(std::uint16_t raw) noexcept {
    bus_->group_target = raw;
    bus_->has_group_target = true;
    if (raw != 0) {
        // 新命令覆盖旧停止：目标一旦非零，就不再处于"停车保持零帧"的状态
        bus_->group_stop_requested = false;
        if (phase_ == Phase::Stopping) {
            phase_ = Phase::Enabled;
        }
    }
}

Status BusIssuer::SetGroupTarget(std::uint16_t raw) noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    if (raw != 0 && bus_->group_stop_latched) {
        // 组级停止锁存期间不接受非零整组目标：故障停或停车之后必须先显式复位。
        UnlockBus(*bus_);
        return Status(ErrorCode::ECommandRejected);
    }
    SetGroupTargetLocked(raw);
    UnlockBus(*bus_);
    return Status::Ok();
}

std::uint16_t BusIssuer::GroupTarget() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return 0;
    }
    const std::uint16_t value = bus_->has_group_target ? bus_->group_target : 0;
    UnlockBus(*bus_);
    return value;
}

BusIssuer::Report BusIssuer::Pump(std::uint64_t now_us) noexcept {
    Report report{};
    if (bus_ == nullptr || can_ == nullptr) {
        report.status = Status(ErrorCode::EInvalidConfig);
        return report;
    }
    // 专用发帧线程在跑时，边界线程这里只把当前值报出去：发帧、推进判据都由那一处完成，
    // 两个地方各发一帧会把 400Hz 变成 800Hz，电调侧反而当成重复油门。
    // 注意发帧线程自己不能走这里，否则它也会被这一条挡住，整条总线一帧都发不出去。
    if (sender_running_.load(std::memory_order_acquire)) {
        if (!LockBus(*bus_)) {
            report.status = Status(ErrorCode::EDeviceBusy);
            return report;
        }
        report.status = Status::Ok();
        ReportOnly(report);
        UnlockBus(*bus_);
        return report;
    }
    return PumpInternal(now_us);
}

BusIssuer::Report BusIssuer::PumpInternal(std::uint64_t now_us) noexcept {
    Report report{};
    if (bus_ == nullptr || can_ == nullptr) {
        report.status = Status(ErrorCode::EInvalidConfig);
        return report;
    }
    if (!LockBus(*bus_)) {
        report.status = Status(ErrorCode::EDeviceBusy);
        return report;
    }

    // 先让每一路推进自己的就绪位与故障判据：失转/掉线必须由这个周期点判，
    // 收到帧时判不出来"一路彻底没帧了"。判到故障会改写组目标与锁存，本帧按新状态走。
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        if (axes_[i] != nullptr) {
            axes_[i]->OnPeriodic(now_us);
        }
    }

    // 节拍门：整机一次 Tick 只隔 1ms，比手册要求的 2.5ms 密得多。若每个 Tick 都发，
    // 实际帧率会翻到标称值的两倍以上；没到点就一帧都不发，只把当前值报给调用方。
    // 同一时刻被重复调用（两个实例各 Tick 一次）也必须挡住，否则每格会发两帧。
    if (config_.period_us != 0 && last_pump_us_ != 0 && now_us >= last_pump_us_ &&
        now_us - last_pump_us_ < config_.period_us) {
        report.status = Status::Ok();
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            report.wire[i] = axes_[i] != nullptr ? ramps_[i].value() : bus_->channels[i];
        }
        UnlockBus(*bus_);
        return report;
    }
    report.due = true;
    if (config_.period_us == 0 || last_pump_us_ == 0 || now_us < last_pump_us_ ||
        now_us > last_pump_us_ + 3U * config_.period_us) {
        // 第一次、时间倒退、或者中间停了很久：直接把节拍锚在此刻，不补发欠下的帧
        last_pump_us_ = now_us;
    } else if (now_us > last_pump_us_) {
        // 按标称节拍递进而不是记成"此刻"：1ms 的调用粒度会把 2.5ms 压成 3ms，
        // 记成此刻等于长期按 333Hz 跑；递进之后平均仍是 400Hz
        last_pump_us_ += config_.period_us;
    }

    // 上电序与停车态里一律当成零目标：这段路上不允许被业务目标插队。
    // 故障停机与普通停车共用同一条缓降路径，区别只在锁存：故障停之后非零命令一律被拒。
    const bool stopping = bus_->group_stop_requested || bus_->group_fault_stop_requested;
    // 停车请求可能由任一实例登记在总线上，阶段跟着标志走，CurrentPhase 才不会说谎
    if (stopping && phase_ == Phase::Enabled) {
        phase_ = Phase::Stopping;
    } else if (!stopping && phase_ == Phase::Stopping) {
        phase_ = Phase::Enabled;
    }
    if (stopping && !stop_active_) {
        // 停车起点只在请求停止之后的第一帧采一次：这一帧各路值还是请求时的值，
        // 按"自己起点 / 峰值起点"折算下行斜率，两路才会同一刻到零。
        stop_peak_ = 0;
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            stop_from_[i] = axes_[i] != nullptr ? ramps_[i].value() : 0;
            stop_peak_ = std::max(stop_peak_, stop_from_[i]);
        }
        stop_active_ = true;
    } else if (!stopping && stop_active_) {
        stop_active_ = false;
        stop_peak_ = 0;
    }
    const bool force_zero = stopping || phase_ == Phase::ZeroBeforeReady ||
                            phase_ == Phase::ZeroAfterReady || phase_ == Phase::Disabling;

    // 同步组：整条总线只有一个目标与一对斜率。取各路里最紧的上限与最慢的斜率，
    // 否则上限低的那路先到顶、斜率低的那路走得慢，两条曲线又会分开。
    std::uint16_t group_target = bus_->has_group_target ? bus_->group_target : 0;
    std::uint64_t sync_up = 0;
    std::uint64_t sync_down = 0;
    bool any_axis = false;
    {
        bool first = true;
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            if (axes_[i] == nullptr) {
                continue;
            }
            group_target = std::min(group_target, settings_[i].max_raw);
            if (first) {
                sync_up = settings_[i].up_per_s;
                sync_down = settings_[i].down_per_s;
                first = false;
            } else {
                sync_up = std::min<std::uint64_t>(sync_up, settings_[i].up_per_s);
                sync_down = std::min<std::uint64_t>(sync_down, settings_[i].down_per_s);
            }
            any_axis = true;
        }
        if (!any_axis) {
            sync_up = kDefaultUpRawPerSecond;
            sync_down = kDefaultDownRawPerSecond;
        }
    }

    for (std::size_t i = 0; i < kChannelCount; ++i) {
        if (axes_[i] != nullptr) {
            std::uint16_t target = force_zero ? 0 : group_target;
            target = std::min(target, settings_[i].max_raw);
            ramps_[i].SetCommand(target, now_us);
        } else if (force_zero) {
            ramps_[i].SetCommand(0, now_us);
        }
        // 整形按"起点值 + 斜率 × 已过时间"算，不按周期累加步长：
        // 循环频率达不到标称值时，累加会把真实斜率压到设定值的几成。
        std::uint64_t up = sync_up;
        std::uint64_t down = sync_down;
        // 停车时两侧起点可能不同：按"自己起点 / 峰值起点"折算下行斜率，
        // 让各路在同一刻到零。不折算的话起点高的那台会晚停几百毫秒，
        // 推进器上表现为"一台停了另一台还在转"。
        if (stopping && stop_peak_ != 0 && stop_from_[i] != 0 &&
            stop_from_[i] < stop_peak_) {
            down = std::max<std::uint64_t>(1, down * stop_from_[i] / stop_peak_);
        }
        ramps_[i].Update(now_us, up, down);
    }

    std::uint16_t wire[kChannelCount]{};
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        // 未绑定的通道沿用总线上一次成功发出的值：本模块只管自己这两路，
        // 不能把别人的通道顺手清成零。
        wire[i] = axes_[i] != nullptr ? ramps_[i].value() : bus_->channels[i];
        report.wire[i] = wire[i];
    }

    const bool ready_enable = phase_ == Phase::ZeroBeforeReady &&
                              sequence_frames_ >= config_.zero_frames_before_ready;
    const bool ready_disable = phase_ == Phase::Disabling &&
                               sequence_frames_ >= config_.zero_frames_before_disable;
    const bool throttle_frame = !ready_enable && !ready_disable;

    WireFrame frame{};
    if (ready_enable) {
        frame = EncodeReadyControl(config_.source_node_id, NextTransferId(*bus_), true);
    } else if (ready_disable) {
        frame = EncodeReadyControl(config_.source_node_id, NextTransferId(*bus_), false);
    } else {
        frame = EncodeRawCommand(config_.source_node_id, NextTransferId(*bus_), wire);
    }

    const Status sent = can_->Send(ToCanFrame(frame));
    report.status = sent;
    report.sent = sent.ok();
    if (sent.ok()) {
        ++frames_sent_;
        // 成功之后才提交：共享通道值只表示"上一次真的发出去的值"。
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            bus_->channels[i] = wire[i];
        }
        if (ready_enable) {
            phase_ = Phase::ZeroAfterReady;
            sequence_frames_ = 0;
        } else if (ready_disable) {
            // 失能帧已发出：整条总线回到未使能，停车标志一并撤销
            phase_ = Phase::Idle;
            bus_->group_stop_requested = false;
            stop_active_ = false;
            stop_peak_ = 0;
            sequence_frames_ = 0;
        } else {
            if (phase_ == Phase::ZeroBeforeReady || phase_ == Phase::ZeroAfterReady ||
                phase_ == Phase::Disabling) {
                ++sequence_frames_;
            }
            if (phase_ == Phase::ZeroAfterReady &&
                sequence_frames_ >= config_.zero_frames_after_ready) {
                phase_ = Phase::Enabled;
                sequence_frames_ = 0;
            }
        }
        if (throttle_frame) {
            for (std::size_t i = 0; i < kChannelCount; ++i) {
                if (axes_[i] != nullptr) {
                    axes_[i]->OnFrameLanded(wire[i], now_us);
                }
            }
        }
    } else {
        ++frames_rejected_;
        // 失败：候选值不提交，整形值锚回线上仍有意义的那个值。
        // 不重锚的话下一帧会按时间直接跳到已经走完的位置，等于阶跃给油。
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            ramps_[i].Adopt(bus_->channels[i], now_us);
            if (axes_[i] != nullptr) {
                axes_[i]->OnFrameDropped(sent.code());
            }
        }
    }
    UnlockBus(*bus_);
    return report;
}

Status BusIssuer::BeginPowerOn() noexcept {
    if (bus_ == nullptr) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (!config_.ready_enable_approved) {
        // 使能是执行器门控：没有书面授权就一帧 Ready 都不发，上电后停在未使能。
        return Status(ErrorCode::ECommandRejected);
    }
    if (!LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    // 锁存期间不上电：先显式复位、确认已停稳，再走使能序。
    if (bus_->group_stop_latched) {
        UnlockBus(*bus_);
        return Status(ErrorCode::ECommandRejected);
    }
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        ramps_[i].Reset();
    }
    phase_ = Phase::ZeroBeforeReady;
    sequence_frames_ = 0;
    bus_->group_stop_requested = false;
    stop_active_ = false;
    stop_peak_ = 0;
    UnlockBus(*bus_);
    return Status::Ok();
}

Status BusIssuer::RequestRampDown() noexcept {
    if (bus_ == nullptr) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (!LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    // 只改目标，不直接写零：高油门下直接写零等于阶跃停车。降速由下行斜率决定，
    // 后续 Pump 每周期推进一次，降到零后继续发零帧按住。
    // 停车起点不在这里采：请求时值还没动，放到 Pump 的第一帧采，任意一侧请求都能覆盖到。
    bus_->group_stop_requested = true;
    // 停就停住：组级锁存，非零命令不得把它冲掉，要重新起转必须显式复位。
    bus_->group_stop_latched = true;
    if (bus_->stop_reason == GroupStopReason::None) {
        bus_->stop_reason = GroupStopReason::Requested;
    }
    if (phase_ == Phase::Enabled || phase_ == Phase::Idle) {
        phase_ = Phase::Stopping;
    }
    UnlockBus(*bus_);
    return Status::Ok();
}

Status BusIssuer::RequestHardStop() noexcept {
    if (bus_ == nullptr) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (!config_.ready_enable_approved) {
        // 停止策略同样要批准：未批准就只能报"没有这条策略"，不自己发明一个。
        return Status(ErrorCode::ECommandRejected);
    }
    if (!LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    stop_active_ = true;
    stop_peak_ = 0;
    // 急停是整组一起到零：组目标一并清零，免得之后某个周期又把旧目标带回来
    bus_->group_target = 0;
    bus_->has_group_target = true;
    bus_->group_stop_requested = true;
    bus_->group_fault_stop_requested = false;
    // 急停是最强的停止形态：锁存并写明原因，非零命令只能等显式复位。
    bus_->group_stop_latched = true;
    bus_->stop_reason = GroupStopReason::HardStop;
    // 急停不走缓降：立刻把下发值锚到零，下一帧就是零油门。
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        ramps_[i].SetCommand(0, 0);
        ramps_[i].Adopt(0, 0);
    }
    phase_ = config_.disable_approved ? Phase::Disabling : Phase::Stopping;
    sequence_frames_ = 0;
    UnlockBus(*bus_);
    return Status::Ok();
}

bool BusIssuer::AllStopped() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return false;
    }
    bool stopped = true;
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        if (axes_[i] != nullptr && ramps_[i].value() != 0) {
            stopped = false;
        }
    }
    UnlockBus(*bus_);
    return stopped;
}

Status BusIssuer::ReleaseStop() noexcept {
    if (bus_ == nullptr) {
        return Status(ErrorCode::EInvalidConfig);
    }
    if (!LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    // 复位的前提是"真的已经停住"：还在缓降的途中放开锁存，等于允许在非零油门上再给油。
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        if (axes_[i] != nullptr && ramps_[i].value() != 0) {
            UnlockBus(*bus_);
            return Status(ErrorCode::EDeviceBusy);
        }
    }
    bus_->group_stop_requested = false;
    bus_->group_fault_stop_requested = false;
    bus_->group_stop_latched = false;
    bus_->stop_reason = GroupStopReason::None;
    if (phase_ == Phase::Stopping) {
        phase_ = Phase::Enabled;
    }
    UnlockBus(*bus_);
    return Status::Ok();
}

void BusIssuer::ResetAfterReconnect() noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return;
    }
    // 重连后 ESC 侧可能已经翻篇：旧目标、旧阶段、旧帧计数全部作废，
    // 回到未使能，不自动补一次 Ready。
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        ramps_[i].Reset();
        bus_->channels[i] = 0;
    }
    bus_->group_target = 0;
    bus_->has_group_target = true;
    bus_->group_stop_requested = false;
    bus_->group_fault_stop_requested = false;
    bus_->group_stop_latched = false;
    bus_->stop_reason = GroupStopReason::None;
    stop_active_ = false;
    stop_peak_ = 0;
    phase_ = Phase::Idle;
    sequence_frames_ = 0;
    UnlockBus(*bus_);
}

BusIssuer::Phase BusIssuer::CurrentPhase() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return Phase::Idle;
    }
    const Phase phase = phase_;
    UnlockBus(*bus_);
    return phase;
}

std::uint64_t BusIssuer::FramesSent() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return 0;
    }
    const std::uint64_t value = frames_sent_;
    UnlockBus(*bus_);
    return value;
}

std::uint64_t BusIssuer::FramesRejected() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return 0;
    }
    const std::uint64_t value = frames_rejected_;
    UnlockBus(*bus_);
    return value;
}

std::uint16_t BusIssuer::CommandRaw(std::uint8_t channel_index) const noexcept {
    if (channel_index >= kChannelCount) {
        return 0;
    }
    if (axes_[channel_index] != nullptr) {
        // 整组只有一个目标：逐路读各自的 TargetRaw 会显示成"两侧不一样"
        const std::uint16_t target = bus_->has_group_target ? bus_->group_target : 0;
        return std::min(target, settings_[channel_index].max_raw);
    }
    return ramps_[channel_index].command();
}

std::uint16_t BusIssuer::WireRaw(std::uint8_t channel_index) const noexcept {
    if (channel_index >= kChannelCount) {
        return 0;
    }
    return ramps_[channel_index].value();
}

}  // namespace km3::drivers::x6_plus::runtime
