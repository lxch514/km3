/**
 * @file    x6_plus_driver.cpp
 * @brief   推进风扇 ESC（好盈 HW-UAVCAN）IDriver 实现
 *
 * @note
 *   - 组帧状态按**总线**共享：RawCommand 是广播帧，左右 ESC 的油门在同一个 7 字节
 *     负载里，因此单侧下发必须带上另一侧当前值，否则会把对侧清成零油门。
 *   - 共享通道值只在**发送成功之后**提交：失败的候选值不进共享状态，
 *     否则对侧的下一次广播会把它带出去，表现为"报错说没发成功，风扇却转了"。
 *   - 停止一被请求就撤销旧目标（作废旧持有票据、目标记零）：哪怕停止帧没发出去，
 *     后续的周期重发也不会把旧油门带回来，该实例停在"要停"这一侧。
 *   - 临界区为一把按总线共享的自旋锁，只在非实时 host 线程使用，内部只有十几条
 *     字节读写与一次 Send，自旋有上限，取不到即返回 EDeviceBusy 而不无限等待。
 *   - 全部状态静态预分配：无动态内存、无文件 IO、无日志格式化、无阻塞网络。
 *   - 目标未变的重复下发按"保持"处理：照发帧但不生成新票据、不压结果事件。
 *     "同一目标"还必须"同一条命令"——框架的 DriverCommand 没有命令号，以截止时刻作身份；
 *     新授权的业务命令截止时刻必然不同，必须拿到自己的票据，否则等的是上一张已结清的票。
 *   - 整机路径：`Tick` 只补一帧额并推进就绪/故障判据，不做 I/O、不分配（`driver_api.hpp` 的
 *     `Tick` 契约）；挂唯一发射点（`runtime::BusIssuer`）与按 2.5ms 组帧都在 `PollResult` 里，
 *     帧额由 `Tick` 补、轮询再密也不多发包。台架/测试自己建的那个优先，两条路径不会同时发帧。
 */
#include "x6_plus_driver.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>

#include "km3/clock.hpp"
#include "bus_issuer.hpp"
#include "bus_issuer_registry.hpp"
#include "x6_plus_bus.hpp"
#include "x6_plus_config.hpp"

namespace km3::drivers::x6_plus {

namespace {

constexpr std::size_t kBusNameMax = sizeof(BusFrameState::name);
/** 接收过滤：匹配 message type 与 source node id，忽略优先级 */
constexpr std::uint32_t kFilterMask = 0x00FFFF7FU;
/**
 * 一次 PollResult 允许推进几帧总线。边界线程一轮会问很多次 PollResult，
 * 帧数必须由驱动自己封顶，不能跟着轮询次数走；真正的速率由发射点按 period_us 卡。
 */
constexpr unsigned kBusFramesPerPoll = 1;

std::array<BusFrameState, kBusSlotCount>& Buses() {
    static std::array<BusFrameState, kBusSlotCount> buses{};
    return buses;
}

std::mutex& BusesMutex() {
    static std::mutex mutex;
    return mutex;
}

}  // namespace

/* 下面四个入口在 bus.hpp 里声明：本文件用它组帧，registration 用它建实例。 */

BusFrameState* AcquireBus(const char* name) {
    if (name == nullptr || std::strlen(name) >= kBusNameMax) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(BusesMutex());
    for (auto& bus : Buses()) {
        if (bus.used && std::strcmp(bus.name, name) == 0) {
            ++bus.refs;
            return &bus;
        }
    }
    for (auto& bus : Buses()) {
        if (bus.used) {
            continue;
        }
        bus.used = true;
        std::strncpy(bus.name, name, kBusNameMax - 1);
        bus.name[kBusNameMax - 1] = '\0';
        bus.refs = 1;
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            bus.channels[i] = 0;
        }
        bus.transfer_id = 0;
        bus.periodic = false;
        bus.group_target = 0;
        bus.has_group_target = false;
        bus.group_stop_requested = false;
        bus.bound_mask = 0;
        bus.ready_mask = 0;
        bus.group_stop_latched = false;
        bus.stop_reason = GroupStopReason::None;
        bus.group_fault_stop_requested = false;
        return &bus;
    }
    return nullptr;
}

void ReleaseBus(BusFrameState* bus) {
    if (bus == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(BusesMutex());
    if (bus->refs > 0) {
        --bus->refs;
    }
    if (bus->refs > 0) {
        return;
    }
    bus->used = false;
    bus->name[0] = '\0';
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        bus->channels[i] = 0;
    }
    bus->periodic = false;
    bus->group_target = 0;
    bus->has_group_target = false;
    bus->group_stop_requested = false;
    bus->bound_mask = 0;
    bus->ready_mask = 0;
    bus->group_stop_latched = false;
    bus->stop_reason = GroupStopReason::None;
    bus->group_fault_stop_requested = false;
    bus->guard.clear(std::memory_order_release);
}

bool LockBus(BusFrameState& bus) noexcept {
    for (int spin = 0; spin < kLockSpins; ++spin) {
        if (!bus.guard.test_and_set(std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

void UnlockBus(BusFrameState& bus) noexcept {
    bus.guard.clear(std::memory_order_release);
}

std::uint8_t NextTransferId(BusFrameState& bus) noexcept {
    const std::uint8_t current = static_cast<std::uint8_t>(bus.transfer_id & 0x1FU);
    bus.transfer_id = static_cast<std::uint8_t>((bus.transfer_id + 1U) & 0x1FU);
    return current;
}

bool BusIsPeriodic(const char* name) {
    if (name == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(BusesMutex());
    for (const auto& bus : Buses()) {
        if (bus.used && std::strcmp(bus.name, name) == 0) {
            return bus.periodic;
        }
    }
    return false;
}

PropulsionFanDriver::PropulsionFanDriver(const driver::DriverInstanceConfig& config,
                                         driver::DriverFactoryContext& context, BusFrameState& bus)
    : config_(*context.config), boot_(context.boot_id), can_(context.can),
      clock_(context.now_mono_us), bus_(&bus) {
    esc_node_id_ = static_cast<std::uint8_t>(config.address & 0x7FU);
    const std::uint8_t channel = static_cast<std::uint8_t>((config.address >> 8U) & 0x0FU);
    channel_index_ = static_cast<std::uint8_t>(channel - kChannelNumberMin);
}

PropulsionFanDriver::~PropulsionFanDriver() {
    if (issuer_ != nullptr) {
        // 先解绑自己的通道，再把发射点还回去：最后一个引用释放时它会连总线状态一起还。
        issuer_->Unbind(*this);
        runtime::ReleaseIssuer(issuer_);
        issuer_ = nullptr;
    }
    ReleaseBus(bus_);
}

std::uint64_t PropulsionFanDriver::Now() const noexcept {
    return clock_ != nullptr ? *clock_ : MonotonicUs();
}

Status PropulsionFanDriver::SendFrame(const WireFrame& frame) noexcept {
    if (can_ == nullptr) {
        return Status(ErrorCode::EDeviceOffline);
    }
    CanFrame out;
    out.id = frame.id;
    out.extended = true;
    out.remote = false;
    out.fd = false;
    out.bitrate_switch = false;
    out.dlc = frame.size;
    std::memcpy(out.data.data(), frame.data, frame.size);
    return can_->Send(out);
}

driver::ResultEvent PropulsionFanDriver::MakeEvent(driver::Phase phase,
                                                   driver::CommandTicket ticket,
                                                   driver::CompletionBasis basis,
                                                   ErrorCode error) const noexcept {
    driver::ResultEvent event{};
    event.ticket = ticket;
    event.instance_id = config_.instance_id;
    event.boot_id = boot_;
    event.phase = phase;
    event.completion_basis = basis;
    event.error = error;
    event.has_manufacturer_error = false;
    event.manufacturer_error = 0;
    event.event_mono_us = Now();
    return event;
}

bool PropulsionFanDriver::PushEvent(const driver::ResultEvent& event) noexcept {
    if (event_count_ >= kEventCapacity) {
        return false;
    }
    events_[(event_head_ + event_count_) % kEventCapacity] = event;
    ++event_count_;
    return true;
}

bool PropulsionFanDriver::RememberWaiting(driver::CommandTicket ticket, std::uint16_t raw,
                                          std::uint64_t deadline_us) noexcept {
    if (waiting_count_ >= kMaxWaiting) {
        return false;
    }
    waiting_[waiting_count_].ticket = ticket;
    waiting_[waiting_count_].raw = raw;
    waiting_[waiting_count_].deadline_us = deadline_us;
    ++waiting_count_;
    return true;
}

std::size_t PropulsionFanDriver::ImmediateEvents() const noexcept {
    // WriteAck 的终态在发送成功那一刻就入队，所以两条都算"立即"。
    return config_.completion_basis == driver::CompletionBasis::WriteAck ? 2U : 1U;
}

std::size_t PropulsionFanDriver::TerminalReserve() const noexcept {
    // FeedbackReached 的确认要等 MSG1 回报，先占位，免得环满时确认没地方放。
    return config_.completion_basis == driver::CompletionBasis::FeedbackReached ? 1U : 0U;
}

bool PropulsionFanDriver::HasEventRoom(std::size_t need, bool for_stop) const noexcept {
    // 普通命令不许动用停止预留：这样"停不下来"永远不会由结果环满引起。
    const std::size_t ceiling = kEventCapacity - (for_stop ? 0U : kStopEventReserve);
    return event_count_ + reserved_events_ + need <= ceiling;
}

bool PropulsionFanDriver::HasWaitRoom(bool for_stop) const noexcept {
    const std::size_t ceiling = kMaxWaiting - (for_stop ? 0U : kStopWaitReserve);
    return waiting_count_ < ceiling;
}

Result<driver::CommandTicket> PropulsionFanDriver::Submit(const driver::DriverCommand& command) {
    if (command.instance_id != config_.instance_id) {
        return Result<driver::CommandTicket>::Err(ErrorCode::ENotFound);
    }
    const auto valid = driver::ValidateCommand(command, config_.limits, Now());
    if (!valid.ok()) {
        return Result<driver::CommandTicket>::Err(valid.code());
    }
    if (command.operation != driver::Operation::SetThrusterPercent) {
        return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
    }

    const std::uint16_t raw = PercentToRaw(command.payload.value);
    if (!LockBus(*bus_)) {
        return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceBusy);
    }
    // 整组前置条件：成对的推进单元只有在"两路都在、两路都能反馈"时才允许非零油门。
    // 缺一路就开油等于单侧驱动，推进方向会偏；绑定失败更不许退回直发去凑合。
    if (raw != 0) {
        if (bus_->group_stop_latched) {
            // 显式复位没走通（还在缓降途中或故障锁存）就一律拒绝，不在这里解。
            UnlockBus(*bus_);
            return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
        }
        if (issuer_attempted_ && kRequireGroupReadyForMotion) {
            if (issuer_ == nullptr) {
                // 本该挂上整组发射点却挂不上：这一路没有"整组"可依附，直接拒绝运动。
                UnlockBus(*bus_);
                return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
            }
            if ((bus_->bound_mask & kGroupMask) != kGroupMask ||
                (bus_->ready_mask & kGroupMask) != kGroupMask) {
                UnlockBus(*bus_);
                return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceOffline);
            }
        }
    }
    // 保持语义：ESC 要求油门周期性重发，上层会按固定周期重下同一目标。重下不是新命令，
    // 若每次都生成票据并压事件，8 条的结果环几秒内必满，反而把"持续转动"卡死。
    // 但只有"同目标 + 同一条命令"才算保持：框架的 DriverCommand 没有命令号，
    // 用截止时刻作身份——新授权的业务命令截止时刻必然不同，必须拿自己的票据，
    // 否则它等的是上一张已经结清的票，永远收不到终态。
    const bool holding = has_target_ && raw == TargetRaw() && hold_ticket_ != 0 &&
                         command.deadline_mono_us == hold_deadline_us_;
    // 零 -> 非零：这一次就是新的一次启动，宽限要重新计时；先取旧目标再改它。
    const bool from_zero =
        !has_target_ || target_raw_.load(std::memory_order_relaxed) == 0;
    const bool needs_waiter = config_.completion_basis == driver::CompletionBasis::FeedbackReached;
    // 发帧之前先确认"这次命令要占的事件位与等待位都拿得到"：拿不到就拒绝，且一帧都不发，
    // 这样任何票据都不会出现"发了却报不出去"的缺口。
    if (!holding && (!HasEventRoom(ImmediateEvents() + TerminalReserve(), false) ||
                     (needs_waiter && !HasWaitRoom(false)))) {
        UnlockBus(*bus_);
        return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceBusy);
    }

    driver::CommandTicket ticket = holding ? hold_ticket_ : next_ticket_++;
    if (!holding && next_ticket_ == 0) {
        next_ticket_ = 1;
    }

    if (bus_->periodic) {
        // 周期发射模式：只登记业务目标，不自己发帧。帧由总线上的唯一下发点每周期组一次，
        // 左右两侧因此落在同一帧里；`Sent` 等承载它的那一帧真的发出去之后再补，
        // 票据仍与真实帧一一对应，不会出现"没上过总线却报了 Sent"。
        target_raw_.store(raw, std::memory_order_relaxed);
        has_target_ = true;
        if (raw == 0) {
            start_us_ = 0;
        } else if (from_zero) {
            start_us_ = Now() == 0 ? 1 : Now();
        }
        // 新目标作废旧停止记录：票据复用只在"没有新的运动命令"之间成立。
        stop_ticket_ = 0;
        hold_ticket_ = ticket;
        hold_deadline_us_ = command.deadline_mono_us;
        if (!holding) {
            // 整组目标登记在总线上：同一帧带两侧，目标本来就只有一个，
            // 任一侧的命令都必须落到整组，否则推进方向会偏。
            // 只在新命令时写：上层按固定周期重下同一目标属于保持，不能把
            // 另一侧刚登记的停车请求冲掉——那等于"一台停了另一台又被带起来"。
            // 新目标取代旧目标：等不到旧目标的那几张票如实判失败，不能挂在永远不来的帧上。
            SupersedeWaiting(raw);
            bus_->group_target = raw;
            bus_->has_group_target = true;
            if (raw != 0) {
                bus_->group_stop_requested = false;
            }
            const std::uint8_t reserve =
                static_cast<std::uint8_t>(ImmediateEvents() + TerminalReserve());
            if (!RememberWaiting(ticket, raw, command.deadline_mono_us)) {
                // 等待位在登记前已检查过，正常到不了这里；真到了也必须给终态。
                if (!PushEvent(MakeEvent(driver::Phase::Failed, ticket,
                                         driver::CompletionBasis::Unconfirmed,
                                         ErrorCode::EDeviceBusy))) {
                    ++event_overflow_;
                }
            } else {
                waiting_[waiting_count_ - 1].reserved = reserve;
                reserved_events_ += reserve;
            }
        }
        UnlockBus(*bus_);
        return Result<driver::CommandTicket>::Ok(ticket);
    }

    // 直接发送：整组同值。一帧本来就是广播帧，只改自己那一路等于让另一台按旧值继续转，
    // 于是"同步"只在整机上成立、直发路径上不成立——这正是要封掉的口子。
    // **发送成功之后**才把共享通道改成新值；反过来写会让一帧没送出去的油门留在共享状态里，
    // 被对侧的下一次广播顺带带出去 —— 报错说没成功，风扇却真的转了。
    std::uint16_t candidate[kChannelCount];
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        candidate[i] = bus_->channels[i];
    }
    for (std::uint8_t i = 0; i < kChannelCount; ++i) {
        if ((kGroupMask & static_cast<std::uint8_t>(1U << i)) != 0) {
            candidate[i] = raw;
        }
    }
    const WireFrame frame =
        EncodeRawCommand(kControllerSourceNodeId, NextTransferId(*bus_), candidate);
    const Status sent = SendFrame(frame);
    if (!sent.ok()) {
        UnlockBus(*bus_);
        return Result<driver::CommandTicket>::Err(sent.code());
    }
    for (std::uint8_t i = 0; i < kChannelCount; ++i) {
        if ((kGroupMask & static_cast<std::uint8_t>(1U << i)) != 0) {
            bus_->channels[i] = raw;
        }
    }

    target_raw_.store(raw, std::memory_order_relaxed);
    has_target_ = true;
    if (raw == 0) {
        start_us_ = 0;
    } else if (from_zero) {
        start_us_ = Now() == 0 ? 1 : Now();
    }
    // 新目标作废旧停止记录：票据复用只在"没有新的运动命令"之间成立。
    stop_ticket_ = 0;
    hold_deadline_us_ = command.deadline_mono_us;
    if (holding) {
        UnlockBus(*bus_);
        return Result<driver::CommandTicket>::Ok(ticket);
    }
    // 直发路径同样把目标登记成整组目标：两侧快照才能报同一个数。
    SupersedeWaiting(raw);
    bus_->group_target = raw;
    bus_->has_group_target = true;
    if (raw != 0) {
        bus_->group_stop_requested = false;
    }
    hold_ticket_ = ticket;
    if (!PushEvent(MakeEvent(driver::Phase::Sent, ticket, driver::CompletionBasis::Unconfirmed,
                             ErrorCode::Ok))) {
        ++event_overflow_;
    }
    if (config_.completion_basis == driver::CompletionBasis::WriteAck) {
        if (!PushEvent(MakeEvent(driver::Phase::Confirmed, ticket,
                                 driver::CompletionBasis::WriteAck, ErrorCode::Ok))) {
            ++event_overflow_;
        }
    } else if (needs_waiter) {
        ++reserved_events_;
        if (!RememberWaiting(ticket, raw, command.deadline_mono_us)) {
            // 等待位在发帧前已预留，正常到不了这里；真到了也必须给终态，不能让票据悬着。
            if (!PushEvent(MakeEvent(driver::Phase::Failed, ticket,
                                     driver::CompletionBasis::Unconfirmed,
                                     ErrorCode::EDeviceBusy))) {
                ++event_overflow_;
            }
            --reserved_events_;
        } else {
            // 记下这张票占的预留位，并且**已经报过 Sent**：这一帧真的上过总线，
            // 之后目标被别人改掉也不能把它判失败，只能等反馈或链路失败给终态。
            Waiting& entry = waiting_[waiting_count_ - 1];
            entry.reserved = 1;
            entry.sent = true;
        }
    }
    UnlockBus(*bus_);
    return Result<driver::CommandTicket>::Ok(ticket);
}

Result<driver::CommandTicket> PropulsionFanDriver::RequestStop(const driver::StopRequest& request) {
    if (request.instance_id != config_.instance_id) {
        return Result<driver::CommandTicket>::Err(ErrorCode::ENotFound);
    }
    const auto valid = driver::ValidateStopRequest(request);
    if (!valid.ok()) {
        return Result<driver::CommandTicket>::Err(valid.code());
    }
    if (!config_.stop_policy_approved) {
        return Result<driver::CommandTicket>::Err(ErrorCode::ECommandRejected);
    }
    if (!LockBus(*bus_)) {
        return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceBusy);
    }
    if (stop_ticket_ != 0) {
        // 只有还在等落地的那张票可以复用。已经结清（报过终态、从等待表移除）的旧票
        // 再复用，上层就永远等不到事件，只能按超时判未知；那种情况必须新开一张票。
        bool pending = false;
        for (std::size_t i = 0; i < waiting_count_; ++i) {
            if (waiting_[i].ticket == stop_ticket_) {
                pending = true;
                break;
            }
        }
        if (pending) {
            const driver::CommandTicket existing = stop_ticket_;
            UnlockBus(*bus_);
            return Result<driver::CommandTicket>::Ok(existing);
        }
        stop_ticket_ = 0;
    }

    const driver::CommandTicket ticket = next_ticket_++;
    if (next_ticket_ == 0) {
        next_ticket_ = 1;
    }
    // 停止一被请求就撤销旧目标：作废旧的持有票据、目标记零。这样即便这一帧没发出去，
    // 后续周期重发也不会把旧油门重新带上来，该实例停在"要停"这一侧等重试。
    hold_ticket_ = 0;
    target_raw_.store(0, std::memory_order_relaxed);
    has_target_ = true;
    start_us_ = 0;
    dropped_streak_ = 0;
    // 缓降请求一登记就置位：哪怕这一帧没发出去，也不许任何一侧再把整组带起来。
    // 但"停住不许再起"的锁存只给急停与退出：普通回零（旋钮回 0、看门狗断流）必须停在
    // 零油门待命，锁存下来的话下一次给油会被整组拒绝，现场表现就是"只有第一次能转"。
    bus_->group_stop_requested = true;
    const bool sticky = request.reason == driver::StopReason::Emergency ||
                        request.reason == driver::StopReason::Shutdown;
    if (sticky) {
        bus_->group_stop_latched = true;
        if (bus_->stop_reason == GroupStopReason::None) {
            bus_->stop_reason = GroupStopReason::HardStop;
        }
    }

    if (bus_->periodic) {
        // 周期发射模式：目标已归零，帧由唯一下发点按上行/下行斜率走；停止帧的落地回执
        // 与普通命令一致，等承载它的那一帧发出去再报。
        const std::uint8_t reserve = static_cast<std::uint8_t>(ImmediateEvents());
        if (!RememberWaiting(ticket, 0, request.deadline_mono_us)) {
            if (!PushEvent(MakeEvent(driver::Phase::Failed, ticket,
                                     driver::CompletionBasis::Unconfirmed,
                                     ErrorCode::EDeviceBusy))) {
                ++event_overflow_;
            }
            UnlockBus(*bus_);
            return Result<driver::CommandTicket>::Err(ErrorCode::EDeviceBusy);
        }
        waiting_[waiting_count_ - 1].reserved = reserve;
        reserved_events_ += reserve;
        stop_ticket_ = ticket;
        // 单侧请求停止＝整组停止：一台先停、另一台还在转，是最危险的形态。
        // 目标与停止请求都登记在总线上，缓降由发射点按"同时到零"折算，
        // 不用 Ready=0x55 去失能整条总线。
        bus_->group_target = 0;
        bus_->has_group_target = true;
        bus_->group_stop_requested = true;
        UnlockBus(*bus_);
        return Result<driver::CommandTicket>::Ok(ticket);
    }

    // 直发路径同样整组归零：一帧本来就是广播帧，只清自己那一路等于让另一台继续转。
    std::uint16_t candidate[kChannelCount];
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        candidate[i] = 0;
    }
    const WireFrame frame =
        EncodeRawCommand(kControllerSourceNodeId, NextTransferId(*bus_), candidate);
    const Status sent = SendFrame(frame);
    if (!sent.ok()) {
        // 没送出去的零不外泄到共享状态：那里仍是上一次成功送达的值，
        // 谁也不能声称"已经停了"。调用方拿到错误，重试仍然从这里走。
        UnlockBus(*bus_);
        return Result<driver::CommandTicket>::Err(sent.code());
    }
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        bus_->channels[i] = 0;
    }
    // 两侧一起停：整组目标一并记零，快照才不会出现"一边报停、一边还在转"。
    bus_->group_target = 0;
    bus_->has_group_target = true;
    bus_->group_stop_requested = true;
    // 停止路径可以动用预留位，所以哪怕普通结果环已满也能把这次停止报出去；
    // 记下票据后重复停止一律返回同一张，不再占新位置（框架允许这样扇出）。
    stop_ticket_ = ticket;
    if (!PushEvent(MakeEvent(driver::Phase::Sent, ticket, driver::CompletionBasis::Unconfirmed,
                             ErrorCode::Ok))) {
        ++event_overflow_;
    }
    if (config_.completion_basis == driver::CompletionBasis::WriteAck) {
        if (!PushEvent(MakeEvent(driver::Phase::Confirmed, ticket,
                                 driver::CompletionBasis::WriteAck, ErrorCode::Ok))) {
            ++event_overflow_;
        }
    } else if (config_.completion_basis == driver::CompletionBasis::FeedbackReached) {
        ++reserved_events_;
        if (!RememberWaiting(ticket, 0, request.deadline_mono_us)) {
            if (!PushEvent(MakeEvent(driver::Phase::Failed, ticket,
                                     driver::CompletionBasis::Unconfirmed,
                                     ErrorCode::EDeviceBusy))) {
                ++event_overflow_;
            }
            --reserved_events_;
        }
    }
    UnlockBus(*bus_);
    return Result<driver::CommandTicket>::Ok(ticket);
}

std::uint16_t PropulsionFanDriver::MaxRaw() const noexcept {
    return PercentToRaw(config_.limits.max_percent);
}

bool PropulsionFanDriver::GroupWireZero() const noexcept {
    // 双零 = 最近一次**成功发出**的帧里，整组每一路都是 0（未绑定的路不参与）
    for (std::uint8_t i = 0; i < kChannelCount; ++i) {
        if ((kGroupMask & static_cast<std::uint8_t>(1U << i)) == 0) {
            continue;
        }
        if (bus_->channels[i] != 0) {
            return false;
        }
    }
    return true;
}

void PropulsionFanDriver::SettleWaiting(std::uint16_t landed_raw) noexcept {
    const bool write_ack = config_.completion_basis == driver::CompletionBasis::WriteAck;
    const bool feedback = config_.completion_basis == driver::CompletionBasis::FeedbackReached;
    // 目标要以**整组**那个数为准：同一条总线上的任一侧都能改它，用本实例的旧目标
    // 判断"这一帧承载了谁"，会把已经被另一侧取代的票当成有效票结清。
    const std::uint16_t live_target =
        bus_->has_group_target ? bus_->group_target : target_raw_.load(std::memory_order_relaxed);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < waiting_count_; ++i) {
        Waiting entry = waiting_[i];
        if (!entry.sent && entry.raw != 0 && entry.raw != live_target) {
            // 目标被**另一个实例**改掉了：这张票等的那一帧不会再来，如实判失败。
            // 同实例的取代在 Submit 里就处理了，这里补的是跨实例那条路。
            if (reserved_events_ >= entry.reserved) {
                reserved_events_ -= entry.reserved;
            } else {
                reserved_events_ = 0;
            }
            if (!PushEvent(MakeEvent(driver::Phase::Failed, entry.ticket,
                                     driver::CompletionBasis::Unconfirmed,
                                     ErrorCode::ECommandRejected))) {
                ++event_overflow_;
            }
            continue;
        }
        // 这一帧到底替谁背书：
        //   停车票（raw==0）——必须"本路零 + 整组双零"，否则只是缓降路上的中间值，
        //                    报出去就等于 APP 上写着"已停稳"而风扇还在转。
        //   运动票（raw!=0）——必须是本路当前目标那一张，且这一帧真的在给这一路油门。
        //                    不要求"帧上值已等于目标"：斜坡要几秒，票据会被上层截止误判超时；
        //                    "真的到位"由 FeedbackReached 与遥测比对负责，不是写成功。
        const bool carried =
            entry.raw == 0 ? (landed_raw == 0 && GroupWireZero())
                           : (landed_raw != 0 && entry.raw == live_target);
        if (!carried) {
            waiting_[kept++] = entry;
            continue;
        }
        if (!PushEvent(MakeEvent(driver::Phase::Sent, entry.ticket,
                                 driver::CompletionBasis::Unconfirmed, ErrorCode::Ok))) {
            // 位置不够就留着，下一帧再报；绝不静默丢。
            ++event_overflow_;
            waiting_[kept++] = entry;
            continue;
        }
        if (write_ack) {
            if (!PushEvent(MakeEvent(driver::Phase::Confirmed, entry.ticket,
                                     driver::CompletionBasis::WriteAck, ErrorCode::Ok))) {
                ++event_overflow_;
                waiting_[kept++] = entry;
                continue;
            }
        }
        // 反馈确认还要等 MSG1 回报，那一格预留位继续留着。
        const std::uint8_t keep = feedback ? 1U : 0U;
        const std::uint8_t release =
            static_cast<std::uint8_t>(entry.reserved > keep ? entry.reserved - keep : 0U);
        if (reserved_events_ >= release) {
            reserved_events_ -= release;
        } else {
            reserved_events_ = 0;
        }
        if (feedback) {
            entry.reserved = keep;
            entry.sent = true;
            waiting_[kept++] = entry;
        }
    }
    waiting_count_ = kept;
}

void PropulsionFanDriver::SupersedeWaiting(std::uint16_t new_target) noexcept {
    // 目标被新命令取代：旧目标那一帧永远不会来了。留着这张票就是让上层等到超时，
    // 甚至更糟——被后面别的帧"顺手"结清。这里如实判失败。
    // 已经报过 `Sent` 的票不动：那一帧真的上过总线，它的终态只能等反馈或链路失败给。
    std::size_t kept = 0;
    for (std::size_t i = 0; i < waiting_count_; ++i) {
        const Waiting entry = waiting_[i];
        if (!entry.sent && entry.raw != 0 && entry.raw != new_target) {
            if (reserved_events_ >= entry.reserved) {
                reserved_events_ -= entry.reserved;
            } else {
                reserved_events_ = 0;
            }
            if (!PushEvent(MakeEvent(driver::Phase::Failed, entry.ticket,
                                     driver::CompletionBasis::Unconfirmed,
                                     ErrorCode::ECommandRejected))) {
                ++event_overflow_;
            }
            continue;
        }
        waiting_[kept++] = entry;
    }
    waiting_count_ = kept;
}

void PropulsionFanDriver::ExpireWaiting(std::uint64_t now_us) noexcept {
    if (waiting_count_ == 0) {
        // 对账：没有在等的票据就没有承诺出去的位置，历史漏账不许把发送前的闸门一直卡在"忙"。
        reserved_events_ = 0;
        return;
    }
    std::size_t kept = 0;
    for (std::size_t i = 0; i < waiting_count_; ++i) {
        const Waiting entry = waiting_[i];
        // 停车票不按截止时刻回收：它的终态要等整组缓降到零那一帧，斜坡本身就要几秒，
        // 拿调用方的命令截止时刻去判，会把"还在降"错报成"结果未知"。
        const bool stop_entry = stop_ticket_ != 0 && entry.ticket == stop_ticket_ && entry.raw == 0;
        if (stop_entry || entry.deadline_us == 0 || now_us < entry.deadline_us) {
            waiting_[kept++] = entry;
            continue;
        }
        if (reserved_events_ >= entry.reserved) {
            reserved_events_ -= entry.reserved;
        } else {
            reserved_events_ = 0;
        }
        // 没上过总线的票是"没送出去"，如实报 Failed；上过总线却没等到确认的票只能报 Unknown。
        const driver::Phase phase =
            entry.sent ? driver::Phase::Unknown : driver::Phase::Failed;
        if (!PushEvent(MakeEvent(phase, entry.ticket, driver::CompletionBasis::Unconfirmed,
                                 ErrorCode::ECommandTimeout))) {
            ++event_overflow_;
        }
    }
    waiting_count_ = kept;
}

void PropulsionFanDriver::FailWaiting(ErrorCode error) noexcept {
    for (std::size_t i = 0; i < waiting_count_; ++i) {
        const Waiting entry = waiting_[i];
        if (reserved_events_ >= entry.reserved) {
            reserved_events_ -= entry.reserved;
        } else {
            reserved_events_ = 0;
        }
        if (!PushEvent(MakeEvent(driver::Phase::Failed, entry.ticket,
                                 driver::CompletionBasis::Unconfirmed, error))) {
            ++event_overflow_;
        }
    }
    waiting_count_ = 0;
    stop_ticket_ = 0;
}

void PropulsionFanDriver::OnFrameLanded(std::uint16_t wire_raw, std::uint64_t now_us) noexcept {
    (void)now_us;
    dropped_streak_ = 0;
    SettleWaiting(wire_raw);
}

void PropulsionFanDriver::OnFrameDropped(ErrorCode error) noexcept {
    ++dropped_streak_;
    if (dropped_streak_ < kMaxDroppedFramesBeforeFail) {
        return;
    }
    // 连续这么多帧一帧都没出去：在等的票据如实判为失败，不让它们悬在半空。
    dropped_streak_ = 0;
    FailWaiting(error);
}

void PropulsionFanDriver::ClearTargets() noexcept {
    if (!LockBus(*bus_)) {
        return;
    }
    // 重连/总线重建后 ESC 可能已退出使能，旧的非零目标留着只会在下一帧被重新广播。
    target_raw_.store(0, std::memory_order_relaxed);
    has_target_ = true;  // 仍是"有目标"，只是目标为零：快照照实报零，而不是"没有目标"
    hold_ticket_ = 0;
    stop_ticket_ = 0;
    dropped_streak_ = 0;
    for (std::uint8_t i = 0; i < kChannelCount; ++i) {
        if ((kGroupMask & static_cast<std::uint8_t>(1U << i)) != 0) {
            bus_->channels[i] = 0;
        }
    }
    // 整组目标一并作废：重连后 ESC 可能已经退出使能，留着只会在下一帧被重新广播
    bus_->group_target = 0;
    bus_->has_group_target = true;
    bus_->group_stop_requested = false;
    // 重建后旧总线上判到的故障不再成立：锁存跟着作废，但不会因此自动给油——
    // 目标仍是零，要动还得重新走就绪门与上层安全门控。
    bus_->group_fault_stop_requested = false;
    bus_->group_stop_latched = false;
    bus_->stop_reason = GroupStopReason::None;
    stall_since_us_ = 0;
    start_us_ = 0;
    zero_since_us_ = 0;
    fault_tripped_ = false;
    // 旧票据随重连作废，但一张都不能悄悄消失。
    FailWaiting(ErrorCode::EDeviceOffline);
    UnlockBus(*bus_);
}

void PropulsionFanDriver::OnPeriodic(std::uint64_t now_us) noexcept {
    // 由唯一发送点在总线锁内每周期调用：这里再做一次就绪/故障判定。
    RefreshAxisReady(now_us);
    CheckAxisHealth(now_us);
}

void PropulsionFanDriver::RefreshAxisReady(std::uint64_t now_us) noexcept {
    // 身份由 OnFrame 的节点号校验保证（对不上直接丢帧），这里只判"反馈是否新鲜"。
    const bool fresh =
        last_rx_us_ != 0 && now_us >= last_rx_us_ && now_us - last_rx_us_ <= kAxisOfflineUs;
    const bool sampled = has_status1_ || has_status2_ || has_status3_;
    const bool ready = fresh && sampled;
    // 电调没收到使能帧就不响应任何油门（手册 §5.4），而开机那次 Ready 只发一遍。
    // 板子先上电、电调后上电（或电调断电重上）时它收不到那次广播，之后没有别的东西
    // 会再使能它。在"刚上线"这一沿把上电序重新排一次，让它回到已使能 + 零油门待命。
    if (ready && !axis_ready_ && power_on_issued_) {
        power_on_issued_ = false;
    }
    axis_ready_ = ready;
    const std::uint8_t bit = static_cast<std::uint8_t>(1U << channel_index_);
    if (axis_ready_) {
        bus_->ready_mask = static_cast<std::uint8_t>(bus_->ready_mask | bit);
    } else {
        bus_->ready_mask =
            static_cast<std::uint8_t>(bus_->ready_mask & static_cast<std::uint8_t>(~bit));
    }
}

void PropulsionFanDriver::TripGroupFault(GroupStopReason reason) noexcept {
    if (fault_tripped_) {
        return;
    }
    fault_tripped_ = true;
    stall_since_us_ = 0;
    start_us_ = 0;
    zero_since_us_ = 0;
    // 整组一起停：组目标归零、缓降请求置位、组级锁存。非零命令从此一律被拒，
    // 只能由 ReleaseGroupStopLatch 解除——故障之后不许任何一侧把整组重新带起来。
    bus_->group_target = 0;
    bus_->has_group_target = true;
    bus_->group_stop_requested = true;
    bus_->group_fault_stop_requested = true;
    bus_->group_stop_latched = true;
    bus_->stop_reason = reason;
    hold_ticket_ = 0;
    target_raw_.store(0, std::memory_order_relaxed);
    has_target_ = true;
    // 运动票的目标已经不存在了，如实判失败；停车票留着等双零帧。
    SupersedeWaiting(0);
}

std::uint16_t PropulsionFanDriver::LandedRaw() const noexcept {
    // 失转判据看"总线上真正送出去的油门"，不看业务目标：缓起要几秒才爬到目标，
    // 拿目标判会把"还在加速"当成"给了油门而转速起不来"。
    std::uint16_t landed = 0;
    for (std::size_t i = 0; i < kChannelCount; ++i) {
        if (bus_->channels[i] > landed) {
            landed = bus_->channels[i];
        }
    }
    return landed;
}

void PropulsionFanDriver::TryStandbyRelease(std::uint64_t now_us) noexcept {
    if (!bus_->group_stop_latched) {
        zero_since_us_ = 0;
        return;
    }
    const std::uint16_t landed = LandedRaw();
    // 判据看"真正下发到总线的油门"，不看业务目标：缓降停车与故障停都会把目标记零，
    // 但只改业务目标的停车路径（发射点的缓降请求）会留着旧目标；这时锁一放开就会按
    // 旧油门重新带起来，所以下面释放前必须先把它归零。
    if (landed != 0) {
        zero_since_us_ = 0;
        return;
    }
    if (zero_since_us_ == 0) {
        zero_since_us_ = now_us == 0 ? 1 : now_us;
        return;
    }
    if (now_us < zero_since_us_ || now_us - zero_since_us_ < kStandbyConfirmUs) {
        return;
    }
    // 回零待命：普通停车与失转都回到零油门待命，允许下一次给油重新起步，
    // 这正是 kStandbyConfirmUs 写明的契约。掉线、急停是需要人工确认的结论，只能显式复位。
    if (bus_->stop_reason != GroupStopReason::Requested &&
        bus_->stop_reason != GroupStopReason::None &&
        bus_->stop_reason != GroupStopReason::Stall) {
        return;
    }
    // 旧目标先归零：留着它，锁一放开下一帧就会把旧油门重新带上来。
    bus_->group_target = 0;
    bus_->has_group_target = true;
    target_raw_.store(0, std::memory_order_relaxed);
    bus_->group_stop_requested = false;
    bus_->group_fault_stop_requested = false;
    bus_->group_stop_latched = false;
    bus_->stop_reason = GroupStopReason::None;
    fault_tripped_ = false;
    stall_since_us_ = 0;
    start_us_ = 0;
    zero_since_us_ = 0;
}

void PropulsionFanDriver::CheckAxisHealth(std::uint64_t now_us) noexcept {
    if (!kGroupFaultStopEnabled) {
        return;
    }
    // 锁存已经被放开（显式复位或回零待命）：本实例的故障标志随之作废，
    // 否则判据会一直停在上一次故障上，重新给油时谁也不判。
    if (!bus_->group_stop_latched) {
        fault_tripped_ = false;
    }
    TryStandbyRelease(now_us);
    if (fault_tripped_ || bus_->group_stop_latched) {
        return;
    }
    const std::uint16_t target = bus_->has_group_target ? bus_->group_target : 0;
    const std::uint16_t landed = LandedRaw();

    // 启动段：起点在"业务目标从零抬到非零"那一刻登记（见 Submit / RequestStop），
    // 每一次启动都重新开一段宽限，第一次与第 N 次用同一套判据。
    // 宽限内只记账不判失转：转子起转、油门还在斜坡上、电调刚收到使能都在这段里。
    const bool starting =
        start_us_ != 0 && now_us >= start_us_ && now_us - start_us_ < kStartGraceUs;
    // 转速可信度：电调不报转速时（本会话从未见过超过门限的值），转速不能当失转证据，
    // 否则每给一点油门都会在确认窗之后被判成失转整组停。这时只认电调自报的故障位。
    const bool rpm_credible = max_rpm_seen_ > kStallRpmThreshold;
    // 电调自己回传的油门也要跟上来：只按"我们要的油门"判，会在电调还没接受油门的
    // 那几帧里把"没给油"当成"给了油不转"。
    const bool applied = has_status1_ && status1_.pwm >= kStallMinRaw;
    const bool throttled = landed >= kStallMinRaw && applied;
    const bool reported_fault =
        has_status1_ &&
        (status1_.status & static_cast<std::uint16_t>(kStatusStall | kStatusThrottleLost)) != 0;
    const bool not_turning =
        has_status1_ && rpm_credible && applied && status1_.rpm <= kStallRpmThreshold;
    if (!starting && throttled && (not_turning || reported_fault)) {
        if (stall_since_us_ == 0) {
            stall_since_us_ = now_us == 0 ? 1 : now_us;
        } else if (now_us >= stall_since_us_ && now_us - stall_since_us_ >= kStallConfirmUs) {
            TripGroupFault(GroupStopReason::Stall);
            return;
        }
    } else {
        stall_since_us_ = 0;
    }

    // 掉线：整组有非零目标时，本路遥测断了这么久就说明这一路已经不在控制之下。
    if (target != 0 && last_rx_us_ != 0 && now_us >= last_rx_us_ &&
        now_us - last_rx_us_ >= kAxisOfflineUs) {
        TripGroupFault(GroupStopReason::Offline);
    }
}

Status PropulsionFanDriver::ReleaseGroupStopLatch() noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    // 先把本实例的目标撤掉：复位之后仍留着旧的非零目标，等于"复位即给油"。
    hold_ticket_ = 0;
    target_raw_.store(0, std::memory_order_relaxed);
    stall_since_us_ = 0;
    start_us_ = 0;
    zero_since_us_ = 0;
    // 挂在发射点上时由统一的下发点放开，它会再核一遍"是不是真的停在零位"。
    if (issuer_ != nullptr) {
        UnlockBus(*bus_);
        const Status released = issuer_->ReleaseStop();
        if (!released.ok()) {
            return released;
        }
        fault_tripped_ = false;
        return Status::Ok();
    }
    // 没有发射点（直发/离线用例）：自己核一遍整组零位，还在非零油门上就不许复位。
    if (!GroupWireZero()) {
        UnlockBus(*bus_);
        return Status(ErrorCode::EDeviceBusy);
    }
    bus_->group_stop_requested = false;
    bus_->group_fault_stop_requested = false;
    bus_->group_stop_latched = false;
    bus_->stop_reason = GroupStopReason::None;
    fault_tripped_ = false;
    UnlockBus(*bus_);
    return Status::Ok();
}

Status PropulsionFanDriver::ReleaseStopLatch() noexcept {
    const Status released = ReleaseGroupStopLatch();
    if (released.ok()) {
        // 复位之后要重新走一遍"零油门 -> Ready -> 零油门"，回到待命而不是带着旧油门起步。
        power_on_issued_ = false;
    }
    return released;
}

bool PropulsionFanDriver::GroupStopLatched() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return false;
    }
    const bool latched = bus_->group_stop_latched;
    UnlockBus(*bus_);
    return latched;
}

GroupStopReason PropulsionFanDriver::GroupStopLatchReason() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return GroupStopReason::None;
    }
    const GroupStopReason reason = bus_->stop_reason;
    UnlockBus(*bus_);
    return reason;
}

std::uint8_t PropulsionFanDriver::GroupBoundMask() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return 0;
    }
    const std::uint8_t mask = bus_->bound_mask;
    UnlockBus(*bus_);
    return mask;
}

std::uint8_t PropulsionFanDriver::GroupReadyMask() const noexcept {
    if (bus_ == nullptr || !LockBus(*bus_)) {
        return 0;
    }
    const std::uint8_t mask = bus_->ready_mask;
    UnlockBus(*bus_);
    return mask;
}

void PropulsionFanDriver::Tick(std::uint64_t now_mono_us) noexcept {
    if (bus_ == nullptr || can_ == nullptr || now_mono_us == 0) {
        return;
    }
    // 契约：Tick 只能用固定预算/预分配状态，不得分配、IO、等待；物理周期/聚合/斜坡归
    // 唯一总线 owner。所以这里只标记 host 已接管、补一帧额，并推进纯状态判据。
    tick_paced_ = true;
    bus_budget_ = kBusFramesPerPoll;
    // 整机待命：上电序只提交一次，之后靠已使能加零油门长期保持。
    // 锁存绝不自解（契约 7.9：解除只有 ReleaseGroupStopLatch 一条路，且要求整组在零位），
    // 显式复位由 Submit 在收到已授权命令时发起，这里只负责复位后补一次使能序。
    if (kReadyEnableApproved && issuer_ != nullptr && !bus_->group_stop_latched &&
        !power_on_issued_ && GroupWireZero()) {
        power_on_issued_ = issuer_->BeginPowerOn().ok();
    }
    // 没有发射点时（挂不上/直发用例）没有别的地方推进周期判据，这里补上；
    // 有发射点时由它每周期回调 OnPeriodic，不用再来一遍。
    if (issuer_ == nullptr && LockBus(*bus_)) {
        OnPeriodic(now_mono_us);
        UnlockBus(*bus_);
    }
}

void PropulsionFanDriver::PumpBus() noexcept {
    if (bus_ == nullptr || can_ == nullptr) {
        return;
    }
    if (issuer_ == nullptr) {
        // 台架/单测直接驱动时不会调 Tick，推进权留给调用方，本实例不去抢总线。
        if (!tick_paced_ || issuer_attempted_) {
            return;
        }
        issuer_attempted_ = true;
        runtime::BusIssuer::Config config{};
        config.source_node_id = kControllerSourceNodeId;
        config.period_us = kRawCommandPeriodUs;
        config.ready_enable_approved = kReadyEnableApproved;
        config.disable_approved = kDisableApproved;
        for (std::size_t i = 0; i < kChannelCount; ++i) {
            config.axes[i].max_raw = kThrottleMax;
            config.axes[i].up_per_s = kDefaultUpRawPerSecond;
            config.axes[i].down_per_s = kDefaultDownRawPerSecond;
        }
        // 取不到说明这条总线已被外部发射点接管，或者槽位用尽：
        // 两种都不该由本实例再建一个，一条总线上只能有一个下发点。
        runtime::BusIssuer* issuer = runtime::AcquireIssuer(bus_->name, can_, config);
        if (issuer != nullptr) {
            if (issuer->Bind(*this).ok()) {
                issuer_ = issuer;
                // 把 400Hz 交给这条总线自己的发帧线程：边界线程还要跑 RS485 同步事务，
                // 一次串口超时就能把它拖到 5ms 以上，油门帧跟着掉到 200Hz 以下。
                // 起不来也不算失败，退回由边界线程的周期点驱动（慢但仍是唯一发帧者）。
                if (runtime::DedicatedSenderEnabled()) {
                    (void)issuer_->StartPeriodicSender();
                }
            } else {
                // 同一通道已经绑了别的实例，或者这条总线已满。**不许**退回直发：
                // 那会让这一路脱离整组、单侧给油。issuer_attempted_ 已经置位，
                // Submit 看到"该挂却挂不上"就会一律拒绝非零命令。
                runtime::ReleaseIssuer(issuer);
            }
        }
        if (issuer_ == nullptr) {
            return;
        }
    }
    if (bus_budget_ == 0) {
        return;
    }
    --bus_budget_;
    // 到点才发帧：节拍由发射点按 period_us 自己卡，这里只负责"这一轮允许推进一次"。
    (void)issuer_->Pump(Now());
}

Status PropulsionFanDriver::BeginPowerOn() noexcept {
    if (issuer_ == nullptr) {
        // Ready 是广播使能，必须由总线唯一的那个下发点发；没有下发点就不发
        return Status(ErrorCode::ECommandRejected);
    }
    return issuer_->BeginPowerOn();
}

Status PropulsionFanDriver::HardStop() noexcept {
    if (issuer_ == nullptr) {
        return Status(ErrorCode::ECommandRejected);
    }
    return issuer_->RequestHardStop();
}

void PropulsionFanDriver::ResetAfterReconnect() noexcept {
    ClearTargets();
    if (issuer_ != nullptr) {
        issuer_->ResetAfterReconnect();
    }
}

bool PropulsionFanDriver::SameAsPreviousStatus1(const Status1& decoded) const noexcept {
    return has_status1_ && decoded.rpm == status1_.rpm && decoded.pwm == status1_.pwm &&
           decoded.status == status1_.status;
}

void PropulsionFanDriver::OnStatus1(const WireFrame& frame, std::uint64_t now_us) noexcept {
    Status1 decoded{};
    if (!DecodeStatus1(frame, decoded)) {
        ++rejected_frames_;
        return;
    }
    // 通过身份/长度/协议校验的帧才算"收到了东西"，冻结期也一样要记。
    last_rx_us_ = now_us;

    const bool same = SameAsPreviousStatus1(decoded);
    // 帧间隔必须用"上一帧到达时刻"，不能用有效样本时刻：冻结后样本时刻不再推进，
    // 用它算出的间隔会持续变大，反而把冻结判定自己解掉。
    const std::uint64_t delta_us =
        (last_frame_us_ != 0 && now_us > last_frame_us_) ? now_us - last_frame_us_ : 0;
    last_frame_us_ = now_us;
    if (has_status1_) {
        const bool fast = delta_us != 0 && delta_us < kFastFrameUs;
        // 卡死是"帧率异常快"与"载荷完全不变"两件事同时成立：只数快帧会把载荷一直在变的
        // 高帧率遥测也算进去（密不等于卡死），载荷一变就必须从头计数。
        if (fast && same) {
            ++fast_streak_;
        } else {
            fast_streak_ = 0;
        }
        if (!fast) {
            // 帧率回到合法区间：卡死的 ESC 不会自己把帧率降回来，据此撤销冻结判定。
            telemetry_frozen_.store(false, std::memory_order_relaxed);
        }
        // 只靠"载荷不变"不能判故障：稳态转速下油门与转速本来就不变。必须同时满足帧率异常。
        if (!telemetry_frozen_.load(std::memory_order_relaxed) &&
            fast_streak_ >= kFastStreakLimit) {
            telemetry_frozen_.store(true, std::memory_order_relaxed);
            frozen_at_us_ = now_us;
        }
        if (telemetry_frozen_.load(std::memory_order_relaxed)) {
            // 冻结期间不推进有效样本时刻、也不采信载荷，否则上层会把卡死看成健康；
            // 但帧确实还在到达，接收时刻（last_rx_us_）照实推进，两者必须分开。
            ++frozen_frames_;
            return;
        }
    }

    status1_ = decoded;
    has_status1_ = true;
    if (status1_.rpm > max_rpm_seen_) {
        max_rpm_seen_ = status1_.rpm;
    }
    status1_us_ = now_us;
    newest_us_ = now_us;
    ++sample_seq_;

    // 反馈确认只归 FeedbackReached 实例，write_ack 的终态在发帧那一刻就已结清。
    if (config_.completion_basis != driver::CompletionBasis::FeedbackReached) {
        return;
    }
    // 只有 ESC 真实回报的油门达到目标才确认；发送成功本身不构成确认。
    std::size_t kept = 0;
    for (std::size_t i = 0; i < waiting_count_; ++i) {
        const Waiting entry = waiting_[i];
        const std::uint16_t lower =
            entry.raw > kReachedToleranceRaw
                ? static_cast<std::uint16_t>(entry.raw - kReachedToleranceRaw)
                : static_cast<std::uint16_t>(0);
        const std::uint16_t upper = static_cast<std::uint16_t>(
            std::min<int>(entry.raw + kReachedToleranceRaw, kThrottleMax));
        if (decoded.pwm >= lower && decoded.pwm <= upper) {
            // 预留位保证这里有位置；万一没入队就保留等待项，绝不让票据悄悄消失。
            if (!PushEvent(MakeEvent(driver::Phase::Confirmed, entry.ticket,
                                     driver::CompletionBasis::FeedbackReached, ErrorCode::Ok))) {
                ++event_overflow_;
                waiting_[kept++] = entry;
                continue;
            }
            // 按这张票承诺过的位数整笔归还：只减一位会让预留位单调变少，直到发送前恒判"忙"。
            if (reserved_events_ >= entry.reserved) {
                reserved_events_ -= entry.reserved;
            } else {
                reserved_events_ = 0;
            }
            if (entry.ticket == stop_ticket_) {
                stop_ticket_ = 0;
            }
        } else {
            waiting_[kept++] = entry;
        }
    }
    waiting_count_ = kept;
}

void PropulsionFanDriver::OnFrame(const CanFrame& frame) noexcept {
    const std::uint16_t type = static_cast<std::uint16_t>((frame.id >> 8U) & 0xFFFFU);
    const std::uint32_t node = frame.id & 0x7FU;
    if (!frame.extended || frame.remote || frame.fd || frame.dlc > 8 || node != esc_node_id_ ||
        (type != kMsgStatus1 && type != kMsgStatus2 && type != kMsgStatus3)) {
        // 计数本身是原子的。洪水期间每秒数千次抢总线锁只会拖慢同总线上对侧实例的下发。
        ++rejected_frames_;
        return;
    }

    WireFrame wire;
    wire.id = frame.id;
    wire.size = frame.dlc;
    std::memcpy(wire.data, frame.data.data(), frame.dlc);

    if (!LockBus(*bus_)) {
        return;
    }
    const std::uint64_t now_us = Now();
    if (now_us == 0) {
        ++rejected_frames_;
        UnlockBus(*bus_);
        return;
    }
    if (type == kMsgStatus1) {
        OnStatus1(wire, now_us);
    } else if (type == kMsgStatus2) {
        Status2 decoded{};
        if (!DecodeStatus2(wire, decoded)) {
            ++rejected_frames_;
        } else {
            last_rx_us_ = now_us;
            if (telemetry_frozen_.load(std::memory_order_relaxed)) {
                // 判为卡死后同一 ESC 的 MSG2/MSG3 一并停止采信，避免快照里新旧样本混杂。
                ++frozen_frames_;
            } else {
                status2_ = decoded;
                has_status2_ = true;
                status2_us_ = now_us;
                newest_us_ = now_us;
                // MSG2 自身也是有效样本：遥测可能整类缺失（链路差时只剩 MSG2），
                // 只数 MSG1 的话收到再多电压/电流/温度也永远没有样本，快照只能报"无遥测"。
                ++sample_seq_;
            }
        }
    } else {
        Status3 decoded{};
        if (!DecodeStatus3(wire, decoded)) {
            ++rejected_frames_;
        } else {
            last_rx_us_ = now_us;
            if (telemetry_frozen_.load(std::memory_order_relaxed)) {
                ++frozen_frames_;
            } else {
                status3_ = decoded;
                has_status3_ = true;
                status3_us_ = now_us;
                newest_us_ = now_us;
                ++sample_seq_;
            }
        }
    }
    // 每收到一帧都刷一次：就绪位与失转/掉线判据要跟着实际到帧走，
    // 而不是只靠 Tick——台架路径根本不调 Tick，靠它会把整组故障判据废掉。
    RefreshAxisReady(now_us);
    CheckAxisHealth(now_us);
    UnlockBus(*bus_);
}

Status PropulsionFanDriver::ReadSnapshot(driver::InstanceId instance_id,
                                         driver::DriverSnapshot& out) const {
    if (instance_id != config_.instance_id) {
        return Status(ErrorCode::ENotFound);
    }
    if (!LockBus(*bus_)) {
        return Status(ErrorCode::EDeviceBusy);
    }
    // 同步组里整组只有一个目标，它登记在共享的总线状态上；没有整组目标时按本实例自己的目标报。
    const std::uint16_t target_now =
        bus_->has_group_target ? bus_->group_target : TargetRaw();

    out = {};
    out.instance_id = config_.instance_id;
    out.boot_id = boot_;
    out.max_age_ms = config_.max_age_ms;
    out.validity = driver::Validity::Missing;
    out.error = ErrorCode::Ok;
    // v2 的 ValidateSnapshot 规定 sample_seq==0 时不得携带 target/measured 有效位：
    // 没有样本就不存在"目标对照"。样本由任何一条遥测帧产生，不限于 MSG1。
    if (has_target_ && sample_seq_ != 0) {
        const std::uint16_t target = target_now;
        out.target_fields = driver::FieldMask(driver::ValueField::Percent) |
                            driver::FieldMask(driver::ValueField::PositionCounts);
        out.target.percent = RawToPercent(target);
        // 原始油门计数随目标一起上报，整机遥控显示的就是电调实际收到的值。
        out.target.position_counts = target;
    }
    if (sample_seq_ != 0) {
        // 采样时刻取“参与本次快照的各条遥测里最旧的一条”，避免用新鲜的一条
        // 把一份过期数据包装成新鲜数据。
        std::uint64_t oldest_us = ~0ULL;
        std::uint64_t newest_us = 0;
        if (has_status1_) {
            out.measured_fields = driver::FieldMask(driver::ValueField::Percent) |
                                  driver::FieldMask(driver::ValueField::PositionCounts);
            // 空闲时 PWM 有零点漂移，先按噪声门限归零再换算，停稳判据才可能成立。
            const std::uint16_t measured_pwm =
                status1_.pwm > kFeedbackPwmNoiseRaw ? status1_.pwm : 0;
            out.measured.percent = RawToPercent(measured_pwm);
            // 实测原始油门（MSG1 的 PWM 字段本身就是 14bit 计数）。
            out.measured.position_counts = measured_pwm;
            oldest_us = std::min(oldest_us, status1_us_);
            newest_us = std::max(newest_us, status1_us_);
        }
        // 电压/电流/温度按 MSG2/MSG3 各自到位即上报：遥测可能整类缺失，
        // 若挂在 MSG1 上，这时的温流在整机上永远不可见。
        if (has_status2_) {
            out.measured_fields |= driver::FieldMask(driver::ValueField::CurrentA) |
                                   driver::FieldMask(driver::ValueField::TemperatureC);
            out.measured.current_a = static_cast<float>(status2_.current_0_1a) / 10.0F;
            out.measured.temperature_c = static_cast<float>(status2_.temperature_c);
            oldest_us = std::min(oldest_us, status2_us_);
            newest_us = std::max(newest_us, status2_us_);
        } else if (has_status3_) {
            out.measured_fields |= driver::FieldMask(driver::ValueField::TemperatureC);
            out.measured.temperature_c = static_cast<float>(status3_.mos_c);
            oldest_us = std::min(oldest_us, status3_us_);
            newest_us = std::max(newest_us, status3_us_);
        }
        out.sample_seq = sample_seq_;
        // 电调帧里没有设备时间戳，采样时刻由本机接收时刻代表；v2 要求有样本时来源不得为 Unknown。
        out.timestamp_source = driver::TimestampSource::HostReceive;
        // 冻结时把有效样本时刻钉在判定那一刻：帧还在来，但内容不再推进，快照必须随时间过期。
        out.sample_mono_us =
            telemetry_frozen_.load(std::memory_order_relaxed) ? frozen_at_us_ : oldest_us;
        // 接收时刻照实推进（含冻结期）：上层才能分清"没收到帧"与"收到但内容不推进"。
        std::uint64_t rx_us = std::max(newest_us, newest_us_);
        rx_us = std::max(rx_us, last_rx_us_);
        out.received_mono_us = rx_us;
        // 厂家状态字只在 MSG1 里；没有 MSG1 就没有故障信息来源，不能谎报"无故障"。
        out.has_manufacturer_error = has_status1_;
        out.manufacturer_error = has_status1_ ? status1_.status : 0U;
        out.validity = (has_status1_ && HasFault(status1_.status)) ? driver::Validity::Fault
                                                                   : driver::Validity::Valid;
        if (telemetry_frozen_.load(std::memory_order_relaxed)) {
            // 帧仍在到达但载荷恒定：属于设备故障，不能当健康数据交给上层。
            out.validity = driver::Validity::Fault;
            out.has_quality = true;
            out.quality = 0;
        } else if (out.validity == driver::Validity::Valid &&
                   !driver::IsSnapshotFresh(out, Now())) {
            out.validity = driver::Validity::Stale;
        }
        // 整组因失转/掉线被停：哪怕遥测还在来，也不能把快照报成健康。
        // 上层就是靠 validity 判断"这组还能不能用"，故障停之后必须看得见。
        if (bus_->group_stop_latched &&
            (bus_->stop_reason == GroupStopReason::Stall ||
             bus_->stop_reason == GroupStopReason::Offline)) {
            out.validity = driver::Validity::Fault;
            out.has_quality = true;
            out.quality = 0;
        }
    }
    UnlockBus(*bus_);
    return Status::Ok();
}

Result<driver::ResultEvent> PropulsionFanDriver::PollResult() {
    // 帧额在这里消费：host 一轮会问很多次 PollResult，帧数必须自己封顶。
    // 这也是本驱动唯一的 I/O 点——Tick 里一帧都不发。
    PumpBus();
    if (!LockBus(*bus_)) {
        return Result<driver::ResultEvent>::Err(ErrorCode::EDeviceBusy);
    }
    // 过了命令截止时刻还没等到结果的票在这里收回来：host 每轮都先 Drain 再派发，
    // 台架/单测也是靠它取结果，两种路径都必经这一点，普通等待位因此不会被永远占住。
    ExpireWaiting(Now());
    if (event_count_ == 0) {
        UnlockBus(*bus_);
        return Result<driver::ResultEvent>::Err(ErrorCode::ENotFound);
    }
    const driver::ResultEvent event = events_[event_head_];
    event_head_ = (event_head_ + 1) % kEventCapacity;
    --event_count_;
    UnlockBus(*bus_);
    return Result<driver::ResultEvent>::Ok(event);
}

std::vector<CanFilter> PropulsionFanDriver::Filters() const {
    const std::uint32_t node = static_cast<std::uint32_t>(esc_node_id_);
    std::vector<CanFilter> filters;
    filters.reserve(3);
    for (const std::uint16_t type : {kMsgStatus1, kMsgStatus2, kMsgStatus3}) {
        filters.push_back(CanFilter{(static_cast<std::uint32_t>(type) << 8U) | node, kFilterMask});
    }
    return filters;
}

}  // namespace km3::drivers::x6_plus
