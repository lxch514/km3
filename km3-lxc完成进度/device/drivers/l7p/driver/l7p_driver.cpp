/**
 * @file    l7p_driver.cpp
 * @brief   L7P 爬绳器驱动实现（启停状态机、预检、反馈确认、票据）
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   端口：host 注入的逻辑总线（测试期 rs485-1）
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - 构造与析构零 I/O；只有 PollResult 推进 HAL 事务，每次最多一个。
 *   - host 经 Tick 接管后每轮只放一帧，串口占用不随 PollResult 次数放大。
 *   - 运行中允许同向调速，直接改写目标转速；换向一律拒绝。
 *   - 停止走八步序列，靠新鲜反馈确认，不把写入回显当成已停。
 *   - 写结果不明时锁存"撤使能"意图，空闲周期补写；证实前不再接受普通命令。
 */

#include "l7p_driver.hpp"
#include "km3/clock.hpp"
#include "l7p_registers.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

namespace km3::drivers::l7p {
using namespace driver;
namespace {
constexpr Operation kOperations[]{Operation::Climb, Operation::StopClimb};
// 减速阶段的独立上限：速度迟迟降不下来时，不能一直等到票据 deadline 才断使能。
// 现场 P03.13=1 ms/1000rpm，3000 rpm 满速减速只要 3 ms；原先留 2 s，减速一慢就把
// 换向与下一次启动整体推迟到秒级。600 ms 已是一个数量级以上的余量，再慢就说明
// 伺服没在按减速度走，该走"撤使能优先"的兜底路径，而不是让操作者继续等。
constexpr std::uint64_t kStopSpeedWaitUs = 600000;
// 收尾预留：清位（DI/DO/物理/虚拟）+ 写撤使能 + 一次完整证据采样，按 5 帧 + 4 帧估。
// 整机给停止的票据预算只有 500 ms，减速窗口必须让出这一段，否则会在"还没走到撤使能"
// 就被票据判超时，把伺服留在使能态。
constexpr std::uint64_t kStopTailReserveUs = 200000;
// 减速窗口的下限：至少留一帧的实际速度读，否则连"到底停没停"都读不到就直接撤使能。
constexpr std::uint64_t kStopSpeedMinWindowUs = 40000;
// 补撤使能的尝试上限：每次 PollResult 最多一个事务，超过就停手不再占用总线。
constexpr unsigned kSafetyDisableAttempts = 8;
// 停稳判据沿用简易机：连续两个样本都满足才算停稳，单样本可能正卡在机械/继电器过渡态。
constexpr unsigned kStopStableSamples = 2;
// 停止路径自己的轮询间隔，与简易机 stop_poll_period = 20 ms 一致。
// 减速检测和"连续两个样本"之间的间隔都按它走，不再用空闲采样间隔：停止是安全动作，
// 不能因为把待命快照的刷新放慢就跟着变慢；反过来也不该为了停车响应把空闲的 4 帧/周期提上去。
constexpr std::uint64_t kStopPollIntervalUs = 20000;
// host 经 Tick 接管后每轮允许推进的总线帧数。公共边界线程一轮会问很多次 PollResult，
// 一次同步串口事务就要占住整条线程，所以帧数必须由驱动自己封顶，不能跟着轮询次数走。
constexpr unsigned kBusFramesPerTick = 1;
// 空闲采样连续读失败的退避上限：链路断了不能让 owner 线程每个周期都白等一次完整读超时。
constexpr std::uint64_t kBusErrorBackoffMaxUs = 1000000;
// 通信故障后到重建会话之间的静默期：让这半帧/迟到帧在线上彻底走完再开新会话。
constexpr std::uint64_t kRecoverSettleUs = 300000;
// 重建会话失败后的重试间隔：打不开串口不能每个周期都试一次。
constexpr std::uint64_t kRecoverRetryUs = 500000;
// 预检读的寄存器顺序；逐条判据见 Advance 的 Preflight 分支。
constexpr std::uint16_t kPreflight[]{
    reg::kMode,
    reg::kSpeedSource,
    reg::kDirectionSource,
    reg::kStopMode,
    reg::kDo3Function,
    reg::kBrakeWait,
    reg::kDi1Function,
    static_cast<std::uint16_t>(reg::kDi1Function + 2),
    static_cast<std::uint16_t>(reg::kDi1Function + 4),
    static_cast<std::uint16_t>(reg::kDi1Function + 6),
    static_cast<std::uint16_t>(reg::kDi1Function + 8),
    static_cast<std::uint16_t>(reg::kDi1Function + 10),
    static_cast<std::uint16_t>(reg::kDi1Function + 12),
    static_cast<std::uint16_t>(reg::kDi1Function + 14),
    reg::kPhysicalInputs,
    reg::kVirtualIo,
    reg::kAlarm,
    reg::kState};
constexpr std::size_t kDiFirst = 6;   // kPreflight 里 DI1 功能码的下标
constexpr std::size_t kDiLast = 13;   // DI8
constexpr std::size_t kPhysicalRow = 14;
constexpr std::size_t kVirtualRow = 15;
constexpr std::size_t kAlarmRow = 16;
constexpr std::size_t kStateRow = 17;
constexpr std::size_t kPreflightRows = sizeof(kPreflight) / sizeof(kPreflight[0]);

// 整机工厂：缺文件、缺字段、端点身份不符一律拒绝，不猜、不开口、不发帧。
Result<IDriver*> Create(const DriverInstanceConfig& descriptor, DriverFactoryContext& context) {
    if (context.config == nullptr || context.rs485 == nullptr || context.can != nullptr)
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    if (descriptor.model == nullptr || std::strcmp(descriptor.model, "l7p") != 0 ||
        context.config->model != "l7p" || context.config->bus.empty())
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    if (context.rs485->LogicalName() != context.config->bus)
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    auto loaded = LoadL7pConfigFile(L7pConfigPath());
    if (!loaded.ok()) return Result<IDriver*>::Err(loaded.code());
    L7pConfig config = loaded.value();
    const auto applied = ApplyInstanceConfig(*context.config, config);
    if (!applied.ok()) return Result<IDriver*>::Err(applied.code());
    const auto valid = ValidateL7pConfig(config);
    if (!valid.ok()) return Result<IDriver*>::Err(valid.code());
    auto* created = new (std::nothrow) ClimbDriver(config, context.boot_id, *context.rs485);
    if (created == nullptr) return Result<IDriver*>::Err(ErrorCode::EInternal);
    if (!created->ConfigurationStatus().ok()) {
        delete created;
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    }
    return Result<IDriver*>::Ok(created);
}
void Destroy(IDriver* driver) noexcept {
    delete driver;
}
}  // namespace
DriverModelRegistration Registration() {
    // 真实硬件驱动：不带 registration.json，由 device/CMakeLists.txt 的标记区显式挂载。
    // software_only 必须是 false——它表示"本驱动只接 mock 总线"，留 true 会被 Host 拒绝挂 rs485-1。
    return {{kDriverApiVersion, "l7p", Create, Destroy}, false, "climber", kOperations, 2};
}
ClimbDriver::ClimbDriver(const L7pConfig& config, BootId boot, IRs485Device& device, Clock clock)
    : config_(config), boot_(boot), device_(device), client_(device, config.slave), clock_(clock) {
    const auto& serial = device.Config();
    const bool serial_ok =
        serial.data_bits == 8 && serial.parity == 'N' &&
        (serial.stop_bits == 1 || serial.stop_bits == 2) &&
        (serial.baudrate == 2400 || serial.baudrate == 4800 || serial.baudrate == 9600 ||
         serial.baudrate == 19200 || serial.baudrate == 38400 || serial.baudrate == 57600 ||
         serial.baudrate == 115200) &&
        serial.read_timeout_ms > 0 && serial.read_timeout_ms <= 1000;
    const bool configured =
        IsValidBootId(boot) && ValidateL7pConfig(config).ok() && serial_ok;
    configuration_status_ = configured ? Status::Ok() : Status(ErrorCode::EInvalidConfig);
    snapshot_.instance_id = config.instance_id;
    snapshot_.boot_id = boot;
    snapshot_.validity = Validity::Missing;
    snapshot_.error = ErrorCode::EDeviceOffline;
    snapshot_.max_age_ms = config.max_age_ms;
}
std::uint64_t ClimbDriver::Now() const {
    return clock_ ? clock_() : MonotonicUs();
}
void ClimbDriver::Event(const Pending& pending, Phase phase, ErrorCode error) {
    // 准入最多 4 张普通票据 + 1 张停止，每票最多 3 条事件：32 个位置不会被填满。
    assert(event_count_ < events_.size());
    auto& e = events_[(event_head_ + event_count_++) % events_.size()];
    e = {pending.ticket,
         config_.instance_id,
         boot_,
         phase,
         phase == Phase::Confirmed ? CompletionBasis::FeedbackReached : CompletionBasis::Unconfirmed,
         error,
         snapshot_.has_manufacturer_error,
         snapshot_.manufacturer_error,
         Now()};
}
bool ClimbDriver::StaticRow(std::size_t index) noexcept {
    // 0..kPhysicalRow 是接线与参数口径，连接不变就不会变；kVirtualRow 之后是运行态，每轮照读。
    return index <= kPhysicalRow;
}

void ClimbDriver::ArmRecovery(ErrorCode error) {
    // 只有通信类故障才重建会话；业务拒绝（缺配置、报警、越界的请求）不动链路。
    if (error != ErrorCode::ECommandTimeout && error != ErrorCode::EVerifyFailed &&
        error != ErrorCode::EDeviceOffline && error != ErrorCode::EDeviceError) {
        return;
    }
    session_verified_ = false;
    preflight_ok_ = false;
    const auto now = Now();
    if (recover_at_us_ == 0) recover_at_us_ = now + kRecoverSettleUs;
}

bool ClimbDriver::TryRecoverSession(std::uint64_t now) {
    if (recover_at_us_ == 0 || now < recover_at_us_) return false;
    recover_at_us_ = 0;
    // 重建会话：关掉旧句柄、清收发缓冲再打开，迟到的旧应答随旧句柄一起丢掉。
    // 毒化保护保留在这里：只有"没有在途动作 + 静默期已过"才允许重建，不盲目重发运动命令。
    const Status reopened = device_.RecoverSession();
    if (!reopened.ok()) {
        recover_at_us_ = now + kRecoverRetryUs;
        return false;
    }
    client_.Reset();
    preflight_ok_ = false;
    bus_fail_streak_ = 0;
    sample_in_progress_ = false;
    next_poll_ = 0;
    // 撤使能的补写次数跟着新会话重新计数：旧会话里用掉的次数不该把新会话也锁死。
    safety_disable_attempts_ = 0;
    return true;
}

Result<CommandTicket> ClimbDriver::Submit(const DriverCommand& command) {
    if (!configuration_status_.ok())
        return Result<CommandTicket>::Err(configuration_status_.code());
    if (!config_.stop_policy_approved)
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (command.instance_id != config_.instance_id)
        return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    const auto valid = ValidateCommand(command, config_.limits, Now());
    if (!valid.ok())
        return Result<CommandTicket>::Err(valid.code());
    if (command.operation == Operation::StopClimb)
        return RequestStop({command.instance_id, StopReason::Shutdown, command.deadline_mono_us});
    if (command.operation != Operation::Climb || command.payload.value == 0)
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (client_.IsPoisoned() || !session_verified_) {
        // 会话已经不可信：先重建再谈动作。上层按固定周期重下同一意图，不必在这里硬发。
        ArmRecovery(ErrorCode::ECommandTimeout);
        return Result<CommandTicket>::Err(ErrorCode::EDeviceOffline);
    }
    if (safety_disable_pending_)
        return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy);
    if (stop_ticket_ || outstanding_normal_ >= 4 || next_ticket_ == 0)
        return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy);
    const double magnitude = command.payload.value * 60.0 / config_.metres_per_motor_revolution;
    if (!std::isfinite(magnitude) || magnitude < 1 || magnitude > config_.max_rpm)
        return Result<CommandTicket>::Err(ErrorCode::EInvalidRequest);
    const auto rpm =
        static_cast<std::int16_t>(std::lround(magnitude) * config_.up_sign * (command.payload.direction == Direction::Up ? 1 : -1));
    if (std::abs(static_cast<int>(rpm)) > config_.max_rpm)
        return Result<CommandTicket>::Err(ErrorCode::EInvalidRequest);
    // 运行中允许同向调速，但换向必须先把绳上载荷停稳并取得停止反馈。
    if (running_ && (run_rpm_ == 0 || (rpm > 0) != (run_rpm_ > 0)))
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    // 伺服只有一个目标速度：队列里同向的旧命令由新命令替换，避免旧值晚到后又把速度改回去。
    // 已发出的那一条按原票据结算，替换只作用于还没开工的排队项。
    std::size_t kept = 0;
    for (std::size_t i = 0; i < queued_; ++i) {
        if (queue_[i].rpm != 0 && ((queue_[i].rpm > 0) == (rpm > 0))) {
            Event(queue_[i], Phase::Failed, ErrorCode::ECommandRejected);
            continue;
        }
        queue_[kept++] = queue_[i];
    }
    queued_ = kept;
    Pending pending{next_ticket_++, command.deadline_mono_us, rpm, false, false};
    queue_[queued_++] = pending;
    ++outstanding_normal_;
    Event(pending, Phase::Accepted);
    return Result<CommandTicket>::Ok(pending.ticket);
}
Result<CommandTicket> ClimbDriver::RequestStop(const StopRequest& request) {
    if (!configuration_status_.ok())
        return Result<CommandTicket>::Err(configuration_status_.code());
    const auto valid = ValidateStopRequest(request);
    if (!valid.ok())
        return Result<CommandTicket>::Err(valid.code());
    if (request.instance_id != config_.instance_id)
        return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    if (!config_.stop_policy_approved)
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (stop_ticket_)
        return Result<CommandTicket>::Ok(stop_ticket_);
    if (next_ticket_ == 0)
        return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy);
    stop_ = {next_ticket_++, request.deadline_mono_us, 0, false, true};
    stop_ticket_ = stop_.ticket;
    Event(stop_, Phase::Accepted);
    for (std::size_t i = 0; i < queued_; ++i)
        Event(queue_[i], Phase::Failed, ErrorCode::ECommandRejected);
    queued_ = 0;
    if (active_.ticket) {
        Event(active_, active_.sent ? Phase::Unknown : Phase::Failed, ErrorCode::ECommandRejected);
        active_ = {};
    }
    step_ = Step::Idle;
    sample_in_progress_ = false;
    return Result<CommandTicket>::Ok(stop_ticket_);
}
Status ClimbDriver::ReadSnapshot(InstanceId instance, DriverSnapshot& out) const {
    if (instance != config_.instance_id)
        return Status(ErrorCode::ENotFound);
    out = snapshot_;
    if (out.validity == Validity::Valid && !IsSnapshotFresh(out, Now())) {
        out.validity = Validity::Stale;
        out.error = ErrorCode::ECommandTimeout;
    }
    return Status::Ok();
}
void ClimbDriver::FailSample(ErrorCode error) {
    snapshot_.validity = error == ErrorCode::EDeviceError ? Validity::Fault : Validity::Missing;
    snapshot_.error = error;
    sample_in_progress_ = false;
    // 采样失败只说明"不知道"，不能顺手把 running_/run_rpm_ 清成"已停"：
    // 未知状态必须保持未知，由下一次有效样本重新判定。
}
void ClimbDriver::Finish(ErrorCode error) {
    if (active_.ticket)
        Event(active_,
              error == ErrorCode::Ok ? Phase::Confirmed : (active_.sent ? Phase::Unknown : Phase::Failed),
              error);
    active_ = {};
    step_ = Step::Idle;
    stop_forced_disable_ = false;
    stop_stable_ = 0;
    sample_in_progress_ = false;
    next_poll_ = Now() + config_.poll_interval_us;
}
bool ClimbDriver::ReadWords(std::uint16_t address, std::uint16_t count) {
    auto result = client_.ReadHolding(address, count);
    if (!result.ok()) {
        ArmRecovery(result.code());
        const bool idle = !active_.ticket;  // 空闲采样失败只影响刷新节奏，不属于任何票据。
        // 停止途中读失败不能就此收尾：先把"撤使能"这条后路走完，再报未确认。
        if (active_.stop && !stop_forced_disable_ && step_ != Step::StopVirtual &&
            step_ != Step::Disable) {
            FailSample(result.code());
            stop_forced_disable_ = true;
            step_ = Step::StopVirtual;
            next_poll_ = 0;
            return false;
        }
        // 连后路都读不出来：至少留一条锁存，空闲时继续补写撤使能。
        if (active_.stop) safety_disable_pending_ = true;
        FailSample(result.code());
        Finish(result.code());
        if (idle) {
            // 空闲读失败按指数退避：链路断了不能每 100 ms 就阻塞一次完整读超时。
            if (bus_fail_streak_ < 32) ++bus_fail_streak_;
            next_poll_ = Now() + IdleGapUs();
        }
        return false;
    }
    bus_fail_streak_ = 0;
    for (std::uint16_t i = 0; i < count; ++i) words_[i] = result.value().registers[i];
    return true;
}
std::uint64_t ClimbDriver::IdleGapUs() const {
    if (bus_fail_streak_ == 0) return config_.poll_interval_us;
    const unsigned shift = bus_fail_streak_ < 5 ? bus_fail_streak_ : 5;
    if (config_.poll_interval_us > (kBusErrorBackoffMaxUs >> shift)) return kBusErrorBackoffMaxUs;
    return std::min<std::uint64_t>(config_.poll_interval_us << shift, kBusErrorBackoffMaxUs);
}
bool ClimbDriver::Write(std::uint16_t address, std::uint16_t value) {
    if (!active_.sent) {
        Event(active_, Phase::Sent);
        active_.sent = true;
    }
    auto result = client_.WriteSingle(address, value);
    if (!result.ok()) {
        ArmRecovery(result.code());
        // 写结果不明：目标转速还能在后续步骤重写，但使能位与停止路径必须留一条后路。
        if (address == reg::kVirtualIo || target_enabled_ || active_.stop) {
            safety_disable_pending_ = true;
            safety_disable_virtual_known_ = false;
            safety_disable_attempts_ = 0;
        }
        FailSample(result.code());
        Finish(result.code());
        return false;
    }
    return true;
}
bool ClimbDriver::RetrySafetyDisable() {
    if (safety_disable_attempts_ >= kSafetyDisableAttempts) return false;
    if (!safety_disable_virtual_known_) {
        auto read = client_.ReadHolding(reg::kVirtualIo, 1);
        if (!read.ok()) {
            ++safety_disable_attempts_;
            return false;
        }
        virtual_io_ = read.value().registers[0];
        safety_disable_virtual_known_ = true;
        return false;  // 一个周期只发一帧，下一周期再写
    }
    ++safety_disable_attempts_;
    const auto mask = static_cast<std::uint16_t>(virtual_io_ & ~(1U << config_.servo_on_di_index));
    if (!client_.WriteSingle(reg::kVirtualIo, mask).ok()) return false;
    // 写成功：撤使能已落地；"已停"仍要等新的有效样本证明，不在这里宣称。
    target_enabled_ = false;
    safety_disable_pending_ = false;
    safety_disable_virtual_known_ = false;
    safety_disable_attempts_ = 0;
    sample_in_progress_ = false;
    next_poll_ = 0;
    return true;
}
std::int32_t ClimbDriver::SignedWords(std::uint16_t high, std::uint16_t low) {
    const std::uint32_t bits = (static_cast<std::uint32_t>(high) << 16U) | low;
    const std::int64_t value =
        bits < 2147483648U ? bits : static_cast<std::int64_t>(bits) - 4294967296LL;
    return static_cast<std::int32_t>(value);
}
bool ClimbDriver::Publish() {
    const auto received = Now();
    const double measured_speed = speed_tenths_ / reg::kSpeedUnitsPerRpm *
                                  config_.metres_per_motor_revolution / 60.0 * config_.up_sign;
    const double target_speed = target_rpm_ * config_.metres_per_motor_revolution / 60.0 * config_.up_sign;
    if (snapshot_.sample_seq == std::numeric_limits<std::uint64_t>::max() || sample_start_ == 0 ||
        received < sample_start_ || received < snapshot_.received_mono_us ||
        sample_start_ < snapshot_.sample_mono_us || !std::isfinite(measured_speed) ||
        !std::isfinite(target_speed) ||
        std::abs(measured_speed) > std::numeric_limits<float>::max() ||
        std::abs(target_speed) > std::numeric_limits<float>::max()) {
        FailSample(ErrorCode::EInternal);
        return false;
    }
    auto candidate = snapshot_;  // 先校验候选，再替换任何 last-good 值、时间与序号。
    ++candidate.sample_seq;
    candidate.timestamp_source = TimestampSource::HostReceive;
    candidate.sample_mono_us = sample_start_;
    candidate.received_mono_us = received;
    // 故障只认驱动器自报的报警码与状态位 ERR，不把物理输入电平当判据。
    const bool fault = alarm_ != 0 || (state_ & reg::kFault) != 0;
    candidate.validity = fault ? Validity::Fault : Validity::Valid;
    candidate.error = fault ? ErrorCode::EDeviceError : ErrorCode::Ok;
    candidate.has_manufacturer_error = alarm_ != 0;
    candidate.manufacturer_error = alarm_;
    candidate.measured_fields = FieldMask(ValueField::SpeedMps) | FieldMask(ValueField::Enabled);
    candidate.measured.speed_mps = static_cast<float>(measured_speed);
    // 有效 SRV-ON 按手册 191 页取物理与虚拟的异或；预检已要求物理该位为低，故与只看虚拟位等价。
    candidate.measured.enabled = ((physical_ ^ virtual_io_) & (1U << config_.servo_on_di_index)) != 0;
    candidate.target_fields = target_known_ ? candidate.measured_fields : 0;
    candidate.target.speed_mps = static_cast<float>(target_speed);
    candidate.target.enabled = target_enabled_;
    if (!fault &&
        received - sample_start_ > static_cast<std::uint64_t>(config_.max_age_ms) * 1000U) {
        candidate.validity = Validity::Stale;
        candidate.error = ErrorCode::ECommandTimeout;
    }
    if (!ValidateSnapshot(candidate).ok()) {
        FailSample(ErrorCode::EInternal);
        return false;
    }
    snapshot_ = candidate;
    // 链路已经给出了一次可信的只读样本：会话恢复完成，命令重新开放。
    session_verified_ = true;
    running_ = !fault && (state_ & reg::kRun) != 0 && snapshot_.measured.enabled;
    if (!running_) run_rpm_ = 0;
    return true;
}
void ClimbDriver::Feedback() {
    if (!sample_in_progress_) {
        sample_start_ = Now();
        feedback_index_ = 0;
        sample_in_progress_ = true;
    }
    switch (feedback_index_) {
    case 0:  // P0B.03..P0B.05：报警码、不旋转原因、运行状态一次读完
        if (!ReadWords(reg::kAlarm, reg::kStateBlockCount))
            return;
        alarm_ = words_[0];
        state_ = words_[2];
        break;
    case 1:  // P0B.17..P0B.18：物理输入与输出电平同一次读，避免两者时基不一致
        if (!ReadWords(reg::kPhysicalInputs, reg::kIoBlockCount))
            return;
        physical_ = words_[0];
        outputs_ = words_[1];
        break;
    case 2:  // P00.26：虚拟输入掩码，用于判定 SRV-ON 是否有效
        if (!ReadWords(reg::kVirtualIo, 1))
            return;
        virtual_io_ = words_[0];
        break;
    case 3: {  // P0B.35：滤波后转速，32 位有符号，0.1 rpm/LSB
        if (!ReadWords(reg::kFilteredSpeed, reg::kSpeedBlockCount))
            return;
        speed_tenths_ = SignedWords(words_[0], words_[1]);
        if (!Publish()) {
            Finish(snapshot_.error);
            return;
        }
        sample_in_progress_ = false;
        // 停止路径按自己的间隔取下一个样本，不受空闲采样间隔拖累。
        next_poll_ = Now() + (active_.stop ? kStopPollIntervalUs : config_.poll_interval_us);
        if (!active_.ticket) return;
        if (Now() >= active_.deadline) {
            Finish(ErrorCode::ECommandTimeout);
            return;
        }
        if (snapshot_.validity == Validity::Fault) {
            Finish(ErrorCode::EDeviceError);
            return;
        }
        if (step_ == Step::EnableFeedback) {
            // 必须读到 DO3(BRK-OFF) 已释放才允许下转速：抱闸没打开就起步会拖着抱闸转，
            // 表现为尖叫、发热和低速反转堵转报警。预检已要求 DO3 功能码为 BRK-OFF，
            // 所以这一步只是补上"该输出确实动作了"的证据；抱闸等待时间没走完不算数。
            if (snapshot_.validity == Validity::Valid && Now() >= release_after_ &&
                (state_ & reg::kReady) && (outputs_ & reg::kBrakeReleased) &&
                snapshot_.measured.enabled)
                step_ = Step::Target;
            return;
        }
        if (step_ != Step::Feedback) return;  // RetargetCheck 只需样本，不在这一步确认
        const double rpm = speed_tenths_ / reg::kSpeedUnitsPerRpm;
        const bool enabled = snapshot_.measured.enabled;
        // 停稳判据与 KM2 的 wait_until_disabled 一致：低速、RUN 落下、BRK-OFF 释放。
        const bool stopped = std::abs(rpm) <= config_.stopped_tolerance_rpm &&
                             !(state_ & reg::kRun) && !(outputs_ & reg::kBrakeReleased) && !enabled;
        const bool reached = (state_ & reg::kReady) && (state_ & reg::kRun) &&
                             (outputs_ & reg::kBrakeReleased) && enabled &&
                             rpm * active_.rpm > 0 &&
                             std::abs(rpm - active_.rpm) <= config_.feedback_tolerance_rpm;
        if (snapshot_.validity == Validity::Valid) {
            if (active_.stop) {
                // 连续两个样本都满足才算停稳，与简易机 wait_for_disabled_and_brake_closed 的
                // stable_samples>=2 一致：单样本可能正处在继电器/抱闸的过渡态。
                stop_stable_ = stopped ? stop_stable_ + 1 : 0;
                if (stop_stable_ >= kStopStableSamples) Finish();
            } else if (reached) {
                run_rpm_ = active_.rpm;
                Finish();
            }
        }
        return;
    }
    default:
        return;
    }
    ++feedback_index_;
}
void ClimbDriver::Tick(std::uint64_t now_mono_us) noexcept {
    (void)now_mono_us;
    // 只补帧额：这里不做 I/O、不分配、不等待，时间戳也不用。
    tick_paced_ = true;
    bus_budget_ = kBusFramesPerTick;
}
bool ClimbDriver::BusSlot() {
    // 台架与单测直接驱动时没有 Tick，按老口径不限速；一旦 host 接管就由帧额封顶。
    if (!tick_paced_) return true;
    if (bus_budget_ == 0) return false;
    --bus_budget_;
    return true;
}
void ClimbDriver::Advance() {
    if (!configuration_status_.ok())
        return;
    const auto now = Now();
    if (client_.IsPoisoned())
        session_verified_ = false;
    // 没有在途动作时才重建会话：停止票据还要继续走，不能被恢复打断。
    // 锁存的"补撤使能"不挡恢复——恰恰相反，毒化会话里那条补写永远写不出去，只能先修链路。
    if (client_.IsPoisoned() && !active_.ticket && !stop_.ticket) {
        if (recover_at_us_ == 0) recover_at_us_ = now + kRecoverSettleUs;
        if (TryRecoverSession(now))
            return;  // 这一轮只做恢复，下一个周期再取只读样本
        if (client_.IsPoisoned()) return;  // 还没恢复：不在毒化会话上继续发事务
    }
    // 锁存期间不保留也不推进任何普通动作：已排队的逐票按拒绝结算，
    // 否则它们会在 SRV-ON 还没清干净时又被派发出去。
    if (safety_disable_pending_) {
        for (std::size_t i = 0; i < queued_; ++i)
            Event(queue_[i], Phase::Failed, ErrorCode::ECommandRejected);
        queued_ = 0;
    }
    // 安全动作（清 SRV-ON）没落地之前不推进任何普通命令；新的停止票据会自己再撤一次使能。
    if (!active_.ticket && !stop_.ticket && safety_disable_pending_ &&
        safety_disable_attempts_ < kSafetyDisableAttempts) {
        RetrySafetyDisable();
        return;
    }
    if (!active_.ticket && stop_.ticket) {
        active_ = stop_;
        stop_ = {};
        step_ = Step::StopZero;
        stop_stable_ = 0;
        // 丢掉空闲采样的半截序列：停车不继承上一个样本的时基与进度。
        sample_in_progress_ = false;
        // 减速窗口 = min(2 s 独立上限, 票据预算 − 收尾预留)，但至少留一帧读速度。
        std::uint64_t window_end = now + kStopSpeedWaitUs;
        if (active_.deadline > kStopTailReserveUs) {
            const auto latest = active_.deadline - kStopTailReserveUs;
            if (latest < window_end) window_end = latest;
        }
        if (window_end < now + kStopSpeedMinWindowUs) window_end = now + kStopSpeedMinWindowUs;
        stop_speed_deadline_ = window_end;
    } else if (!active_.ticket && queued_ > 0) {
        active_ = queue_[0];
        for (std::size_t i = 1; i < queued_; ++i) queue_[i - 1] = queue_[i];
        --queued_;
        preflight_index_ = 0;
        sample_in_progress_ = false;
        // 已在同向转：直接改写目标转速，不重复"清零→使能→等抱闸"这一整套流程。
        const bool retarget = running_ && run_rpm_ != 0 && ((active_.rpm > 0) == (run_rpm_ > 0));
        step_ = retarget ? Step::RetargetCheck : Step::Preflight;
    }
    // 票据是否逾期只决定"结论"，不决定"要不要收尾"。
    // 停止一旦走到撤使能，就必须把清 SRV-ON 写完，再按超时结算。
    if (active_.ticket && step_ != Step::StopZero && now >= active_.deadline) {
        // 与简易机 climber.cpp 的原则一致——实际速度 READ 不能挡住 SRV-OFF。
        if (active_.stop && (step_ == Step::StopVirtual || step_ == Step::Disable)) {
            // 正常停车刚好在这里跨过 deadline：不打散当前步骤，写完再报超时。
            stop_forced_disable_ = true;
        } else if (active_.stop && !stop_forced_disable_ && step_ != Step::Feedback) {
            // 减速读不回来或卡在半路：改走独立授权的收尾段，不放弃撤使能。
            stop_forced_disable_ = true;
            step_ = Step::StopVirtual;
            sample_in_progress_ = false;
            next_poll_ = 0;
            return;
        } else {
            // 撤使能已落地或本来就不是停止：逾期只能报未确认。
            Finish(ErrorCode::ECommandTimeout);
            return;
        }
    }
    if (active_.ticket && !active_.stop &&
        active_.deadline - now <
            static_cast<std::uint64_t>(device_.Config().read_timeout_ms) * 1000U) {
        Finish(ErrorCode::ECommandTimeout);
        return;
    }
    switch (step_) {
    case Step::Idle:
        if (now >= next_poll_) Feedback();
        break;
    case Step::Preflight: {
        // 同一条连接上静态项只核一次：每次调速都重读 18 条，光预检就要几百毫秒，
        // 现场表现是"按下 R1 要等好几秒模块才动"。报警/状态/虚拟输入是运行态，每轮照读。
        while (preflight_ok_ && preflight_index_ < kPreflightRows && StaticRow(preflight_index_)) {
            ++preflight_index_;
        }
        if (preflight_index_ >= kPreflightRows) {
            step_ = Step::ZeroBeforeEnable;
            break;
        }
        if (!ReadWords(kPreflight[preflight_index_], 1))
            return;
        const auto word = words_[0];
        bool valid = true;
        const auto i = preflight_index_;
        if (i == 0 || i == 1)
            valid = word == 1;
        else if (i == 2)
            valid = word == 0;
        else if (i == 3)
            // 断使能后必须收在动态制动；收到自由状态会让绳上载荷失去保持。
            valid = word <= reg::kStopModeDynamicBrakeMax;
        else if (i == 4)
            valid = word == reg::kBrakeOff;
        else if (i == 5) {
            valid = word <= 3000;
            brake_wait_us_ = static_cast<std::uint32_t>(word) * 1000U;
        } else if (i >= kDiFirst && i <= kDiLast) {
            const auto function = word & 127U;
            // 内部速选择功能会在我们的目标写入前激活某个未知预设速度，必须未分配。
            valid = i - kDiFirst == config_.servo_on_di_index
                        ? word == reg::kServoOn
                        : function != reg::kServoOn && function != 14 && function != 15 &&
                              function != 16 && function != 49;
        } else if (i == kPhysicalRow)
            valid = (word & (1U << config_.servo_on_di_index)) == 0;
        else if (i == kVirtualRow)
            virtual_io_ = word;
        else if (i == kAlarmRow) {
            alarm_ = word;
            valid = word == 0;
            snapshot_.has_manufacturer_error = word != 0;
            snapshot_.manufacturer_error = word;
        } else if (i == kStateRow)
            valid = (word & reg::kReady) && !(word & (reg::kFault | reg::kRun));
        if (!valid) {
            FailSample(i == kAlarmRow ? ErrorCode::EDeviceError : ErrorCode::ECommandRejected);
            Finish(ErrorCode::ECommandRejected);
            return;
        }
        if (++preflight_index_ == kPreflightRows) {
            // 整表核过一遍：这条连接上的静态口径可信，后续启动不再逐条重读。
            preflight_ok_ = true;
            step_ = Step::ZeroBeforeEnable;
        }
        break;
    }
    case Step::ZeroBeforeEnable:
        if (Write(reg::kTargetRpm, 0)) {
            target_known_ = true;
            target_rpm_ = 0;
            step_ = Step::Enable;
        }
        break;
    case Step::Enable:
        // 只置 SRV-ON 位，保留其它虚拟输入位（P00.26 是掩码，写 0 会一起清掉）。
        if (Write(reg::kVirtualIo,
                  static_cast<std::uint16_t>(virtual_io_ | (1U << config_.servo_on_di_index)))) {
            target_enabled_ = true;
            release_after_ = Now() + brake_wait_us_ + config_.brake_release_margin_us;
            // 抱闸等待期间就开始取样本：只要"抱闸确实释放 + READY + 使能有效"三条成立就走，
            // 不必干等固定时长；机械时序没到之前反馈本身也不会给这三条。
            step_ = Step::EnableFeedback;
            sample_in_progress_ = false;
            next_poll_ = 0;
        }
        break;
    case Step::EnableFeedback:
        if (sample_in_progress_ || now >= next_poll_) Feedback();
        break;
    case Step::RetargetCheck:
        // 不在转、方向不一致或样本不新鲜时退回完整启动流程重新核验。
        if (sample_in_progress_ || !IsSnapshotFresh(snapshot_, now)) {
            Feedback();
            return;
        }
        if (snapshot_.validity != Validity::Valid || alarm_ != 0 || !(state_ & reg::kRun) ||
            !snapshot_.measured.enabled || run_rpm_ == 0 ||
            (speed_tenths_ > 0) != (run_rpm_ > 0)) {
            // 退回完整流程重核，但不改写 running_：这一样本只能说明"不是同向在转"，
            // 说不清整机是否已停，未知状态不能当已停用。
            preflight_index_ = 0;
            step_ = Step::Preflight;
            return;
        }
        step_ = Step::Target;
        break;
    case Step::Target:
        if (Write(reg::kTargetRpm, static_cast<std::uint16_t>(active_.rpm))) {
            target_rpm_ = active_.rpm;
            sample_in_progress_ = false;
            next_poll_ = 0;
            step_ = Step::Feedback;
        }
        break;
    case Step::Feedback:
        if (sample_in_progress_ || now >= next_poll_) Feedback();
        break;
    case Step::StopZero:
        if (Write(reg::kTargetRpm, 0)) {
            target_known_ = true;
            target_rpm_ = 0;
            step_ = Step::StopSpeed;
            next_poll_ = 0;
        }
        break;
    case Step::StopSpeed:
        if (now < next_poll_)
            break;
        if (now >= stop_speed_deadline_) {
            // 减速等不到头（读不回、卡值、负载拖住）：不再干等，直接补撤使能。
            // 与简易机同一取舍——撤使能优先于把速度证清楚。
            stop_forced_disable_ = true;
            step_ = Step::StopVirtual;
            sample_in_progress_ = false;
            next_poll_ = 0;
            break;
        }
        if (!ReadWords(reg::kFilteredSpeed, reg::kSpeedBlockCount))
            return;
        speed_tenths_ = SignedWords(words_[0], words_[1]);
        if (std::abs(speed_tenths_ / reg::kSpeedUnitsPerRpm) <= config_.stopped_tolerance_rpm)
            step_ = Step::StopDi;
        else
            next_poll_ = Now() + kStopPollIntervalUs;
        break;
    case Step::StopDi:
        if (!ReadWords(static_cast<std::uint16_t>(reg::kDi1Function + 2 * config_.servo_on_di_index), 1))
            return;
        if (words_[0] != reg::kServoOn) {
            FailSample(ErrorCode::EInvalidConfig);
            Finish(ErrorCode::ECommandRejected);
            return;
        }
        step_ = Step::StopDo;
        break;
    case Step::StopDo:
        if (!ReadWords(reg::kDo3Function, 1))
            return;
        if (words_[0] != reg::kBrakeOff) {
            FailSample(ErrorCode::EInvalidConfig);
            Finish(ErrorCode::ECommandRejected);
            return;
        }
        step_ = Step::StopPhysical;
        break;
    case Step::StopPhysical:
        // P0B.17 报的是有效输入，虚拟位参与合成：伺服使能着的时候这一位必然是高的。
        // 拿它当"物理侧也在拉使能"的判据，会让每一张停止票据都被拒，虚拟位反而永远清不掉、
        // 伺服留在使能状态空响。这里只记录电平，撤使能照做；真断没断开交给停止判据去证。
        if (!ReadWords(reg::kPhysicalInputs, 1))
            return;
        physical_ = words_[0];
        step_ = Step::StopVirtual;
        break;
    case Step::StopVirtual:
        if (ReadWords(reg::kVirtualIo, 1)) {
            virtual_io_ = words_[0];
            step_ = Step::Disable;
        }
        break;
    case Step::Disable:
        if (Write(reg::kVirtualIo,
                  static_cast<std::uint16_t>(virtual_io_ & ~(1U << config_.servo_on_di_index)))) {
            target_enabled_ = false;
            // 这一次写就是撤使能本身：之前锁存的补写意图已经落地，解除锁存。
            safety_disable_pending_ = false;
            safety_disable_virtual_known_ = false;
            safety_disable_attempts_ = 0;
            sample_in_progress_ = false;
            next_poll_ = 0;
            if (stop_forced_disable_) {
                // 撤使能已经写下去了，但速度没被证实：只能报未确认，不能报"已停止"。
                running_ = false;
                run_rpm_ = 0;
                Finish(ErrorCode::ECommandTimeout);
                break;
            }
            step_ = Step::Feedback;
        }
        break;
    }
}
Result<ResultEvent> ClimbDriver::PollResult() {
    // 帧额用完就不再推进总线：host 一轮会问很多次 PollResult，不能让它变成
    // 同样多的同步串口事务，把公共边界线程按单事务超时反复挂住。
    if (event_count_ == 0 && BusSlot())
        Advance();
    if (event_count_ == 0)
        return Result<ResultEvent>::Err(ErrorCode::ENotFound);
    const auto event = events_[event_head_];
    event_head_ = (event_head_ + 1) % events_.size();
    --event_count_;
    if (event.phase == Phase::Confirmed || event.phase == Phase::Failed ||
        event.phase == Phase::Unknown) {
        if (event.ticket == stop_ticket_)
            stop_ticket_ = 0;
        else {
            assert(outstanding_normal_ > 0);
            --outstanding_normal_;
        }
    }
    return Result<ResultEvent>::Ok(event);
}
}  // namespace km3::drivers::l7p
