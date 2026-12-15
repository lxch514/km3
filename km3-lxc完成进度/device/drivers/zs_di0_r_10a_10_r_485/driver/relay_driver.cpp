/**
 * @file    relay_driver.cpp
 * @brief   继电器板驱动实现（十路读写、H 桥互锁正反转、写后回读确认、票证与故障隔离）
 *
 * @hardware
 *   型号：ZS-DI0-R-10A-10-R-485
 *   ID  ：0x12（站号 18，用户确认）
 *   端口：host 注入的逻辑总线 rs485-1（与爬绳器 L7P 共用）
 *   波特率：9600，8N1
 *   通信协议：Modbus RTU（FC01 读线圈 / FC05 单线圈 / FC0F 配对线圈，手册 P7～P8、P13～P16）
 *
 * @note
 *   - 构造与析构零 I/O；只有 PollResult 推进 HAL 事务，每轮最多一帧。
 *   - 通道3+5正转，通道4+6反转；方向交叉或组内缺一路均为故障。
 *   - 换向必须先断开、回读确认、等过换向间隔，再吸合另一路。
 *   - 线圈回读只证明输出位；不宣称毛刷转动、转速或触点未粘连。
 *   - 与爬绳器共用同一条半双工口：失败后立即进入受控会话重建，重建完成后才继续发帧，
 *     连续失败则把离线巡检降到每 kAbsentPollUs 一次，避免一台没上电的从站长期占用总线。
 */

#include "relay_driver.hpp"
#include "relay_registration.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>

#include "km3/clock.hpp"

namespace km3::drivers::zs_di0_r_10a_10_r_485 {
using namespace driver;

namespace {

// host 经 Tick 接管后每轮允许推进的总线帧数。公共边界线程一轮会问很多次 PollResult，
// 一次同步串口事务就占住整条线程，所以帧数必须由驱动自己封顶。
constexpr unsigned kBusFramesPerTick = 1;
// 普通票据队列深度：毛刷只有两路方向，排到第三条就没有意义了。
constexpr std::size_t kQueueDepth = 2;
// 同一票据内两次回读之间的间隔，留给继电器触点动作。
constexpr std::uint64_t kConfirmRetryUs = 20000;
// 目标位回读的最多尝试次数。
constexpr std::uint32_t kConfirmAttempts = 3;
// 强制断开的写次数上限：链路一直写不下去就停手，故障标志继续锁存、吸合继续被拒绝，
// 不在死链路上每个周期都重写一遍；只是内存态，重启即清空，不会永久锁死。
constexpr unsigned kForcedOffAttempts = 10;
// 空闲巡检连续失败后的退避上限：链路断了不能让 owner 线程每个周期都白等一次完整读超时。
// 连续失败到这个次数就认为从站不在线，巡检降到 kAbsentPollUs 一次。
constexpr unsigned kAbsentThreshold = 3;
constexpr std::uint64_t kAbsentPollUs = 30000000;
// 端口级故障后到重建会话之间的静默期，以及重建失败后的重试间隔。
// 静默期与爬绳器保持一致：让迟到帧在旧句柄关闭前走完，重开时不再捡到残帧。
constexpr std::uint64_t kRecoverSettleUs = 300000;
constexpr std::uint64_t kRecoverRetryUs = 500000;

// 整机工厂：缺文件、缺字段、端点身份不符一律拒绝，不猜、不开口、不发帧。
Result<IDriver*> Create(const DriverInstanceConfig& descriptor, DriverFactoryContext& context) {
    if (context.config == nullptr || context.rs485 == nullptr || context.can != nullptr)
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    if (descriptor.model == nullptr ||
        std::strcmp(descriptor.model, "zs_di0_r_10a_10_r_485") != 0 ||
        context.config->model != "zs_di0_r_10a_10_r_485" || context.config->bus.empty())
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    if (context.rs485->LogicalName() != context.config->bus)
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    auto loaded = LoadRelayConfigFile(RelayConfigPath());
    if (!loaded.ok()) return Result<IDriver*>::Err(loaded.code());
    RelayConfig settings = loaded.value();
    const auto applied = ApplyRelayInstanceConfig(*context.config, settings);
    if (!applied.ok()) return Result<IDriver*>::Err(applied.code());
    const auto valid = ValidateRelayConfig(settings);
    if (!valid.ok()) return Result<IDriver*>::Err(valid.code());
    auto* created = new (std::nothrow) RelayDriver(settings, context.boot_id, *context.rs485);
    if (created == nullptr) return Result<IDriver*>::Err(ErrorCode::EInternal);
    if (!created->ConfigurationStatus().ok()) {
        delete created;
        return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    }
    return Result<IDriver*>::Ok(created);
}

void Destroy(IDriver* value) noexcept { delete value; }

}  // namespace

driver::DriverModelRegistration Registration() {
    // 真实硬件驱动：software_only 必须是 false，否则 Host 拒绝绑定 rs485-1。
    // 除逐路开关外必须声明停止操作：框架只把网络侧 motion.stop 映射成停止操作，
    // relay 类实例拿到的是 StopClimb，缺这一项时上位机看不到 motion.stop，
    // 回中就只能发两条普通 OFF，超时或离线时进不了实例停止入口。
    // 停止证据仍由驱动内的十路回读确认，这里不引入框架停止谓词。
    static constexpr Operation kOperations[]{Operation::SetRelayChannel, Operation::StopClimb};
    return {{kDriverApiVersion, "zs_di0_r_10a_10_r_485", Create, Destroy},
            false,
            "relay",
            kOperations,
            2,
            nullptr,
            nullptr};
}

RelayDriver::RelayDriver(const RelayConfig& config, BootId boot, IRs485Device& device, Clock clock)
    : config_(config), boot_(boot), device_(device), client_(device, config.slave), clock_(clock) {
    const auto& serial = device.Config();
    const bool serial_ok =
        serial.data_bits == 8 && serial.parity == 'N' &&
        (serial.stop_bits == 1 || serial.stop_bits == 2) &&
        (serial.baudrate == 2400 || serial.baudrate == 4800 || serial.baudrate == 9600 ||
         serial.baudrate == 19200 || serial.baudrate == 38400 || serial.baudrate == 57600 ||
         serial.baudrate == 115200) &&
        serial.read_timeout_ms > 0 && serial.read_timeout_ms <= 1000;
    const bool configured = IsValidBootId(boot) && ValidateRelayConfig(config).ok() && serial_ok;
    configuration_status_ = configured ? Status::Ok() : Status(ErrorCode::EInvalidConfig);
    snapshot_.instance_id = config.instance_id;
    snapshot_.boot_id = boot;
    snapshot_.validity = Validity::Missing;
    snapshot_.error = ErrorCode::EDeviceOffline;
    snapshot_.max_age_ms = config.max_age_ms;
}

std::uint64_t RelayDriver::Now() const { return clock_ ? clock_() : MonotonicUs(); }

std::uint16_t RelayDriver::OnBits() const noexcept {
    return static_cast<std::uint16_t>(ForwardBit() | ReverseBit());
}

BrushDirection RelayDriver::Direction() const noexcept {
    // 位图未知、四路都断、或互锁故障时不给方向：宁可显示未接入也不猜。
    if (!outputs_known_ || interlock_fault_) return BrushDirection::Idle;
    const bool forward = (outputs_ & OnBits()) == ForwardBit();
    const bool reverse = (outputs_ & OnBits()) == ReverseBit();
    if (forward == reverse) return BrushDirection::Idle;
    return forward ? BrushDirection::Forward : BrushDirection::Reverse;
}

void RelayDriver::Event(const Pending& pending, Phase phase, ErrorCode error) {
    // 终态事件是“这张票据结束”的唯一记账点：受理加一，终态减一，两边都不重复扣。
    const bool terminal =
        phase == Phase::Confirmed || phase == Phase::Failed || phase == Phase::Unknown;
    if (terminal && !pending.stop && outstanding_normal_ > 0) --outstanding_normal_;
    if (event_count_ >= events_.size()) return;  // 上限内丢弃：票据到点由 host 判未知，不越界写。
    auto& event = events_[(event_head_ + event_count_++) % events_.size()];
    event = {pending.ticket,
             config_.instance_id,
             boot_,
             phase,
             // 确认结论来自本票据取得的新鲜线圈回读，属于“回读到位”而不是单纯写确认。
             phase == Phase::Confirmed ? CompletionBasis::FeedbackReached
                                       : CompletionBasis::Unconfirmed,
             error,
             snapshot_.has_manufacturer_error,
             snapshot_.manufacturer_error,
             Now()};
}

void RelayDriver::FailSample(ErrorCode error) {
    // 采样失败只说明“不知道”，保留最后好样本的值、时间与序号，不制造有效零。
    snapshot_.validity = error == ErrorCode::EDeviceError ? Validity::Fault : Validity::Missing;
    snapshot_.error = error;
}

void RelayDriver::Publish(std::uint64_t started_us) {
    const auto received = Now();
    if (snapshot_.sample_seq == std::numeric_limits<std::uint64_t>::max() || started_us == 0 ||
        received < started_us || received < snapshot_.received_mono_us ||
        started_us < snapshot_.sample_mono_us) {
        FailSample(ErrorCode::EInternal);
        return;
    }
    auto candidate = snapshot_;  // 先校验候选，再替换任何 last-good 值、时间与序号。
    ++candidate.sample_seq;
    candidate.timestamp_source = TimestampSource::HostReceive;
    candidate.capture_uncertainty_us = 0;
    candidate.sample_mono_us = started_us;
    candidate.received_mono_us = received;
    candidate.validity = interlock_fault_ ? Validity::Fault : Validity::Valid;
    candidate.error = interlock_fault_ ? ErrorCode::EDeviceError : ErrorCode::Ok;
    // 声明 Enabled（“毛刷四路任一路有输出”）与逐路回读位图；两者都不表示毛刷在转、也不表示触点未粘连。
    candidate.measured_fields = FieldMask(ValueField::Enabled);
    candidate.measured.enabled = (outputs_ & OnBits()) != 0;
    if (outputs_known_) {
        // 位图只在本轮回读成功时声明：输出状态未知时不给逐路结论，界面据此保持“未确认”。
        candidate.measured_fields |= FieldMask(ValueField::OutputBitmap);
        candidate.measured.output_bitmap = outputs_;
    } else {
        candidate.measured.output_bitmap = 0;
    }
    candidate.target_fields = FieldMask(ValueField::Enabled);
    candidate.target.enabled = target_dir_ != BrushDirection::Idle;
    if (!interlock_fault_ &&
        received - started_us > static_cast<std::uint64_t>(config_.max_age_ms) * 1000U) {
        candidate.validity = Validity::Stale;
        candidate.error = ErrorCode::ECommandTimeout;
    }
    if (!ValidateSnapshot(candidate).ok()) {
        FailSample(ErrorCode::EInternal);
        return;
    }
    snapshot_ = candidate;
}

// 帧错位、CRC 错与从站不应答都会让共用半双工口进入不可信状态：HAL 在超时/失配后
// 一律毒化该对象，只有重建会话能清掉。这里统一按端口级故障处理，不再区分两种成因。
void RelayDriver::NoteFailure(ErrorCode error) {
    if (fail_streak_ < 32) ++fail_streak_;
    FailSample(error);
    // 会话已经不可用：不再叠加新的恢复请求，等静默期到点。
    if (error == ErrorCode::ECommandRejected || error == ErrorCode::EInvalidRequest) return;
    ArmRecovery(error);
}

void RelayDriver::ArmRecovery(ErrorCode error) {
    (void)error;
    outputs_known_ = false;
    if (recover_at_us_ == 0) recover_at_us_ = Now() + kRecoverSettleUs;
}

bool RelayDriver::TryRecoverSession(std::uint64_t now) {
    if (recover_at_us_ == 0 || now < recover_at_us_) return false;
    recover_at_us_ = 0;
    // 重建会话：关掉旧句柄、清收发缓冲再打开，迟到的旧应答随旧句柄一起丢弃。
    // 只在没有在途动作时调用，不打断同口其它型号正在进行的收尾。
    const Status reopened = device_.RecoverSession();
    if (!reopened.ok()) {
        recover_at_us_ = now + kRecoverRetryUs;
        return false;
    }
    client_.Reset();
    // 不重置失败计数：离线原因还没解除，重置会让下一次探测立刻回来。
    // 核验读由 IdleGapUs 安排；从站在线时它只有一次，不在线时退到低频。
    outputs_known_ = false;
    next_poll_ = now + IdleGapUs();
    return true;
}

std::uint64_t RelayDriver::IdleGapUs() const {
    // 连续失败说明这台从站很可能不在线：把巡检拉长到 kAbsentPollUs。
    // 共用这条口的是爬绳器，每次探测都要重建一次会话，所以探测频率必须低。
    if (fail_streak_ == 0) return config_.poll_interval_us;
    if (fail_streak_ >= kAbsentThreshold) return kAbsentPollUs;
    const unsigned shift = fail_streak_;
    return std::min<std::uint64_t>(static_cast<std::uint64_t>(config_.poll_interval_us) << shift,
                                   kAbsentPollUs);
}

bool RelayDriver::ReadCoils(std::uint64_t started_us) {
    auto result = client_.ReadCoils(0, config_.channel_count);
    if (!result.ok()) {
        NoteFailure(result.code());
        return false;
    }
    fail_streak_ = 0;
    std::uint16_t bits = 0;
    const auto& values = result.value();
    for (std::size_t i = 0; i < values.size() && i < kChannelCount; ++i)
        if (values[i]) bits = static_cast<std::uint16_t>(bits | (1U << i));
    const auto on_bits = OnBits();
    const auto previous_on = static_cast<std::uint16_t>(outputs_ & on_bits);
    outputs_ = bits;
    outputs_known_ = true;
    // 待强制断开的位以最新回读为准：已经读到断开的位不再重写。
    forced_off_ = static_cast<std::uint16_t>(forced_off_ & bits);
    const auto brush = static_cast<std::uint16_t>(bits & on_bits);
    const bool invalid = brush != 0 && brush != ForwardBit() && brush != ReverseBit();
    if (invalid) {
        interlock_fault_ = true;
        if (!active_.ticket) forced_off_ = static_cast<std::uint16_t>(forced_off_ | on_bits);
    } else if (brush == 0) {
        interlock_fault_ = false; // 故障只在确认四路全断后解除
    }
    if (!invalid && brush != 0) { last_dir_ = Direction(); last_off_us_ = 0; }
    // 毛刷四路刚全部断开的时刻：跨票据换向要靠它算换向间隔。
    if ((previous_on != 0 || (last_dir_ != BrushDirection::Idle && last_off_us_ == 0)) &&
        (bits & on_bits) == 0) last_off_us_ = Now();
    Publish(started_us);
    return true;
}

bool RelayDriver::WriteCoil(std::uint16_t channel, bool enabled) {
    if (!active_.wrote) {
        Event(active_, Phase::Sent);
        active_.wrote = true;
    }
    if (!WriteCoilRaw(channel, enabled)) return false;
    // 写回显只表示写确认；真正的“已断开”由随后的独立回读证明。
    if (!enabled) active_.off_written = true;
    return true;
}

// 单帧写线圈：只做写与失败记账，不碰票据状态的字，供互锁强制断开这类无票据场景复用。
bool RelayDriver::WriteCoilRaw(std::uint16_t channel, bool enabled) {
    if (((1U << (channel - 1)) & OnBits()) != 0)
        return WriteBrushRaw(enabled ? (channel == config_.forward_channel ? ForwardBit() : ReverseBit()) : 0);
    const Status status = client_.WriteCoil(static_cast<std::uint16_t>(channel - 1), enabled);
    if (!status.ok()) {
        NoteFailure(status.code());
        return false;
    }
    fail_streak_ = 0;
    return true;
}

// 四路线圈一次更新；调用者仍须用独立 FC01 确认，写回显不能代替输出回读。
bool RelayDriver::WriteBrushRaw(std::uint16_t target) {
    if (client_.IsPoisoned() || recover_at_us_ != 0) {
        NoteFailure(ErrorCode::ECommandRejected);
        return false;
    }
    const auto first = std::min({config_.forward_channel, config_.reverse_channel,
                                config_.forward_pair_channel, config_.reverse_pair_channel});
    const auto start = static_cast<std::uint16_t>(first - 1);
    std::vector<std::uint8_t> request{config_.slave, 0x0f,
        static_cast<std::uint8_t>(start >> 8U), static_cast<std::uint8_t>(start),
        0, 4, 1, static_cast<std::uint8_t>((target & OnBits()) >> start)};
    km3::modbus::AppendCrc(request);
    const auto reply = device_.Transact(request, 8);
    if (!reply.ok()) { NoteFailure(reply.code()); return false; }
    const auto& bytes = reply.value();
    if (bytes.size() == 5 && km3::modbus::VerifyCrc(bytes) &&
        bytes[0] == config_.slave && bytes[1] == 0x8f && bytes[2] != 0) {
        NoteFailure(ErrorCode::ECommandRejected);
        return false;
    }
    if (bytes.size() != 8 || !km3::modbus::VerifyCrc(bytes) ||
        !std::equal(request.begin(), request.begin() + 6, bytes.begin())) {
        NoteFailure(ErrorCode::EVerifyFailed);
        return false;
    }
    fail_streak_ = 0;
    return true;
}

// 待断开位图里下一个该写的通道：优先毛刷四路，再按通道号从小到大。
// 毛刷四路是安全相关输出，不能排在无关通道后面——这正是“过期停止只关了通道1”的成因之一。
std::uint16_t RelayDriver::PickOffChannel(std::uint16_t bits) const noexcept {
    const auto brush = static_cast<std::uint16_t>(bits & OnBits());
    for (std::uint16_t n = 1; n <= config_.channel_count; ++n) {
        const auto bit = static_cast<std::uint16_t>(1U << (n - 1));
        if ((bits & bit) == 0) continue;
        if (brush != 0 && (brush & bit) == 0) continue;
        return n;
    }
    return 0;
}

// 强制断开收尾：不走票据、不产生事件，每轮一帧，毛刷四路用FC0F一起断开。
// 写不下去到上限就停手，不再挡住后续命令；重启进程即清空。
bool RelayDriver::ForceOffFrame() {
    if (forced_off_ == 0) return false;
    if (forced_off_attempts_ >= kForcedOffAttempts) {
        forced_off_ = 0;
        forced_off_attempts_ = 0;
        return false;
    }
    const auto channel = PickOffChannel(forced_off_);
    if (channel == 0) {
        forced_off_ = 0;
        return false;
    }
    if (!WriteCoilRaw(channel, false)) {
        ++forced_off_attempts_;
        return true;
    }
    forced_off_ = static_cast<std::uint16_t>(forced_off_ & ~(((1U << (channel - 1)) & OnBits()) ? OnBits() : (1U << (channel - 1))));
    forced_off_attempts_ = 0;
    return true;
}

Result<CommandTicket> RelayDriver::Submit(const DriverCommand& command) {
    if (!configuration_status_.ok())
        return Result<CommandTicket>::Err(configuration_status_.code());
    if (!config_.stop_policy_approved) return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (command.instance_id != config_.instance_id) return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    static constexpr CommandLimits kNoLimits{};
    const auto valid = ValidateCommand(command, kNoLimits, Now());
    if (!valid.ok()) return Result<CommandTicket>::Err(valid.code());
    if (command.operation != Operation::SetRelayChannel)
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    // 对外只开放3/4方向入口；配对通道仅由驱动内部联动。
    if (command.payload.channel != config_.forward_channel &&
        command.payload.channel != config_.reverse_channel)
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    // 故障未解除，或上一次停止的补断还没写完：不接受新的吸合，先断干净。
    // 停止入口不设这道门，任何时候都能停。
    if (interlock_fault_ || forced_off_ != 0)
        return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (client_.IsPoisoned()) {
        // 会话不可信：先恢复再谈动作，上层按固定周期重下同一意图即可。
        // 不额外要求“已核验过读”：每张票据开头的 PreRead 本身就是先读后写。
        ArmRecovery(ErrorCode::EDeviceOffline);
        return Result<CommandTicket>::Err(ErrorCode::EDeviceOffline);
    }
    if (stop_ticket_ || outstanding_normal_ >= kQueueDepth || next_ticket_ == 0)
        return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy);
    // 同一通道的未开工旧意图由新意图替换，避免旧档位晚到后又把方向改回去。
    std::size_t kept = 0;
    for (std::size_t i = 0; i < queued_; ++i) {
        if (queue_[i].channel == command.payload.channel) {
            Event(queue_[i], Phase::Failed, ErrorCode::ECommandRejected);
            continue;
        }
        queue_[kept++] = queue_[i];
    }
    queued_ = kept;
    Pending pending{};
    pending.ticket = next_ticket_++;
    pending.deadline = command.deadline_mono_us;
    pending.channel = command.payload.channel;
    pending.enabled = command.payload.enabled;
    queue_[queued_++] = pending;
    ++outstanding_normal_;
    Event(pending, Phase::Accepted);
    return Result<CommandTicket>::Ok(pending.ticket);
}

Result<CommandTicket> RelayDriver::RequestStop(const StopRequest& request) {
    if (!configuration_status_.ok())
        return Result<CommandTicket>::Err(configuration_status_.code());
    const auto valid = ValidateStopRequest(request);
    if (!valid.ok()) return Result<CommandTicket>::Err(valid.code());
    if (request.instance_id != config_.instance_id) return Result<CommandTicket>::Err(ErrorCode::ENotFound);
    if (!config_.stop_policy_approved) return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
    if (stop_ticket_) return Result<CommandTicket>::Ok(stop_ticket_);
    if (next_ticket_ == 0) return Result<CommandTicket>::Err(ErrorCode::EDeviceBusy);
    stop_ = {};
    stop_.ticket = next_ticket_++;
    stop_.deadline = request.deadline_mono_us;
    stop_.stop = true;
    stop_ticket_ = stop_.ticket;
    Event(stop_, Phase::Accepted);
    // 停止一到，已排队的普通 ON 全部作废：旧意图不得在停止之后落地。
    for (std::size_t i = 0; i < queued_; ++i)
        Event(queue_[i], Phase::Failed, ErrorCode::ECommandRejected);
    queued_ = 0;
    if (active_.ticket) {
        Event(active_,
              active_.wrote ? Phase::Unknown : Phase::Failed,
              ErrorCode::ECommandRejected);
        active_ = {};
        step_ = Step::Idle;
    }
    return Result<CommandTicket>::Ok(stop_ticket_);
}

Status RelayDriver::ReadSnapshot(InstanceId instance, DriverSnapshot& out) const {
    if (instance != config_.instance_id) return Status(ErrorCode::ENotFound);
    out = snapshot_;
    if (out.validity == Validity::Valid && !IsSnapshotFresh(out, Now())) {
        out.validity = Validity::Stale;
        out.error = ErrorCode::ECommandTimeout;
    }
    return Status::Ok();
}

void RelayDriver::Finish(ErrorCode error) {
    // ON 的结果未知时不能重放吸合，保留独立 OFF 收尾直到链路恢复。
    if (error != ErrorCode::Ok && active_.ticket && active_.enabled && active_.wrote)
        forced_off_ = static_cast<std::uint16_t>(forced_off_ | OnBits());
    // 停止票据以 Unknown／超时收场时，已经批准的 OFF 收尾不能跟着票据一起丢掉：
    // 还没写完的位转到独立位图，由空闲路径继续写完，与新票据无关，写完或有界放弃为止。
    if (active_.stop) {
        auto remaining = active_.off_written
                             ? pending_off_
                             : static_cast<std::uint16_t>((1U << config_.channel_count) - 1U);
        // 回读可用时只补真的还没断开的位：本来就全断的继电器不必重写十路。
        if (outputs_known_) remaining = static_cast<std::uint16_t>(remaining & outputs_);
        forced_off_ = static_cast<std::uint16_t>(forced_off_ | remaining);
    }
    if (active_.ticket) {
        const Phase phase = error == ErrorCode::Ok
                                ? Phase::Confirmed
                                : (active_.wrote ? Phase::Unknown : Phase::Failed);
        Event(active_, phase, error);
    }
    active_ = {};
    step_ = Step::Idle;
    needs_gap_ = false;
    needs_on_ = false;
    pending_off_ = 0;
    off_attempts_ = 0;
    on_attempts_ = 0;
    stop_forced_ = false;
    retry_at_ = 0;
    next_poll_ = Now() + IdleGapUs();
}

void RelayDriver::Advance() {
    if (!configuration_status_.ok()) return;
    const auto now = Now();
    // 共用口被毒化后必须重建会话，否则同口的爬绳器会一直拿到 ECommandRejected。
    // 普通票据在途时不抢：先把本票据结算掉，再在下一轮重建。
    // 停止票据例外——毛刷断电比一张已逾期票据重要，先恢复再写 OFF。
    const bool recoverable = !active_.ticket || active_.stop;
    if (recover_at_us_ != 0 && recoverable) {
        if (TryRecoverSession(now)) return;  // 这一轮只做恢复，下个周期再取只读样本
        return;                              // 还没恢复：不在毒化会话上继续发事务
    }
    // 未知ON的独立OFF收尾优先于已经排队的普通命令；停止票据仍最高。
    // 下一张普通票据必经PreRead，取得收尾之后的新鲜输出状态再决定吸合。
    if (!active_.ticket && !stop_.ticket && forced_off_ != 0 && ForceOffFrame()) return;
    if (!active_.ticket && stop_.ticket) {
        active_ = stop_;
        stop_ = {};
        step_ = Step::PreRead;
        needs_gap_ = false;
        pending_off_ = 0;
        off_attempts_ = 0;
        on_attempts_ = 0;
        stop_forced_ = false;
        retry_at_ = 0;
    } else if (!active_.ticket && queued_ > 0) {
        active_ = queue_[0];
        for (std::size_t i = 1; i < queued_; ++i) queue_[i - 1] = queue_[i];
        --queued_;
        step_ = Step::PreRead;
        needs_gap_ = false;
        pending_off_ = 0;
        off_attempts_ = 0;
        on_attempts_ = 0;
        stop_forced_ = false;
        retry_at_ = 0;
    }
    if (!active_.ticket) {
        // 空闲时先把待强制断开的位写完（停止票据的补断、配对输出异常的补断），每轮一帧。
        if (forced_off_ != 0 && ForceOffFrame()) return;
        // 空闲巡检：只读，不发票据，失败也不冒充“已断”。
        if (now >= next_poll_) {
            const auto started = Now();
            if (!ReadCoils(started)) next_poll_ = Now() + IdleGapUs();
            else next_poll_ = Now() + config_.poll_interval_us;
        }
        return;
    }
    // 票据逾期只决定结论，不阻止已批准的 OFF 写下去。
    // 停止超预算时按“十路全断”处理：不再依赖可能已经过期的回读位图。
    if (now >= active_.deadline) {
        if (active_.stop && !active_.off_written) {
            pending_off_ = static_cast<std::uint16_t>((1U << config_.channel_count) - 1U);
            step_ = Step::OffApply;
            stop_forced_ = true;
        } else {
            Finish(ErrorCode::ECommandTimeout);
            return;
        }
    }
    const auto mask = static_cast<std::uint16_t>((1U << config_.channel_count) - 1U);
    switch (step_) {
    case Step::Idle:
        break;
    case Step::PreRead: {
        // 跨票据换向的等待：到点之前不做总线事务，也不 sleep 总线线程。
        if (now < retry_at_) break;
        // 吸合前必须有本票据取得的新鲜回读：既要目标位，也要安全断开证据。
        const auto started = Now();
        if (!ReadCoils(started)) {
            // 停止是安全方向，不依赖读：读不清也不能把停止票据丢掉。
            // 会话已被毒化时这里只等重建（下一轮先走恢复），逾期后按十路全断盲写。
            if (active_.stop) break;
            Finish(snapshot_.error);
            return;
        }
        retry_at_ = 0;
        step_ = Step::Decide;
        break;
    }
    case Step::Decide: {
        if (!active_.stop && interlock_fault_) {
            pending_off_ = OnBits();
            step_ = Step::InterlockOff;
            break;
        }
        if (active_.stop) {
            active_.target = 0;
            target_dir_ = BrushDirection::Idle;
        } else if (active_.enabled) {
            const bool forward = active_.channel == config_.forward_channel;
            active_.target = forward ? ForwardBit() : ReverseBit();
            target_dir_ = forward ? BrushDirection::Forward : BrushDirection::Reverse;
        } else {
            // 方向入口 OFF 清对应配对组，另一方向组保持。
            active_.target =
                static_cast<std::uint16_t>(outputs_ & ~(active_.channel == config_.forward_channel ? ForwardBit() : ReverseBit()));
        }
        pending_off_ = static_cast<std::uint16_t>(outputs_ & ~active_.target & mask);
        needs_gap_ = (pending_off_ & OnBits()) != 0;
        const auto want_on = static_cast<std::uint16_t>(active_.target & ~outputs_ & mask);
        needs_on_ = want_on != 0;
        if (pending_off_ == 0 && want_on == 0) {
            // 本票据的新鲜回读已经证明目标状态成立。
            Finish();
            return;
        }
        if (pending_off_ != 0) {
            step_ = Step::OffApply;
            break;
        }
        // 跨票据换向：上一个方向确认断开后，必须等满换向间隔才能吸合反方向。
        // 同一张票据内的换向由 OffConfirm → Gap 覆盖，这里管“正转→停止→反转”这类跨票据情况。
        if (needs_on_ && last_dir_ != BrushDirection::Idle && last_off_us_ != 0) {
            const bool want_forward = (active_.target & ForwardBit()) != 0;
            const auto want = want_forward ? BrushDirection::Forward : BrushDirection::Reverse;
            const auto ready_at =
                last_off_us_ + static_cast<std::uint64_t>(config_.reversal_gap_ms) * 1000U;
            if (want != last_dir_ && now < ready_at) {
                // 等满之后重新取一次新鲜回读再判定，不拿等待前的旧样本去吸合。
                retry_at_ = ready_at;
                step_ = Step::PreRead;
                break;
            }
        }
        // 没有任何要断的位：确认 毛刷四路都断之后才允许吸合。
        if ((outputs_ & OnBits()) != 0 || interlock_fault_) {
            FailSample(ErrorCode::EDeviceError);
            Finish(ErrorCode::EDeviceError);
            return;
        }
        step_ = Step::OnApply;
        break;
    }
    case Step::OffApply: {
        const auto channel = PickOffChannel(pending_off_);
        if (channel == 0) {
            pending_off_ = 0;
            step_ = Step::OffConfirm;
            break;
        }
        write_cursor_ = channel;
        if (!WriteCoil(channel, false)) {
            // 写结果不明：可能已经执行，按未知收尾，绝不自动重放。
            Finish(snapshot_.error);
            return;
        }
        step_ = Step::OffConfirm;
        break;
    }
    case Step::OffConfirm: {
        const auto started = Now();
        if (!ReadCoils(started)) {
            // 停止是安全方向，不依赖读：读不清就留在这一步继续试，逾期由盲写十路全断收尾。
            if (active_.stop) break;
            Finish(snapshot_.error);
            return;
        }
        // 只保留回读里仍然吸合的位：已经断开的位不再重写，扫描才能推进到下一路。
        pending_off_ = static_cast<std::uint16_t>(pending_off_ & outputs_);
        if (pending_off_ == 0) {
            if (active_.target == 0) {
                // 整组停止要求完整十路回读全断，部分位断开不算已停。
                if ((outputs_ & mask) != 0) {
                    Finish(ErrorCode::EVerifyFailed);
                    return;
                }
                if (stop_forced_) {
                    Finish(ErrorCode::ECommandTimeout);
                    return;
                }
                Finish();
                return;
            }
            if (!needs_on_) {
                // 只关不开：回读已经证明目标位图成立，不必再走等待与吸合。
                Finish();
                return;
            }
            if (needs_gap_) {
                gap_until_ = Now() + static_cast<std::uint64_t>(config_.reversal_gap_ms) * 1000U;
                step_ = Step::Gap;
                break;
            }
            step_ = Step::OnApply;
            break;
        }
        // 写了却没断开：再写一次同一路，次数用尽按未确认收尾。
        if (++off_attempts_ >= static_cast<std::uint32_t>(config_.channel_count) * 2U) {
            FailSample(ErrorCode::EVerifyFailed);
            Finish(ErrorCode::EVerifyFailed);
            return;
        }
        step_ = Step::OffApply;
        break;
    }
    case Step::Gap:
        // 换向等待不 sleep 总线线程：这段时间仍然服务另一台设备与新的停止请求。
        if (now < gap_until_) break;
        step_ = Step::PreRead; // 等待后必须重新取得新鲜四路回读
        break;
    case Step::OnApply: {
        if (interlock_fault_) {
            FailSample(ErrorCode::EDeviceError);
            Finish(ErrorCode::EDeviceError);
            return;
        }
        if ((outputs_ & OnBits()) != 0) {
            // 走到这里说明状态又变了：退回取样，重新拿全断证据。
            step_ = Step::PreRead;
            off_attempts_ = 0;
            break;
        }
        // 即使ON回显丢失，也可能已吸合；随后确认全断时仍须计算跨票据换向间隔。
        last_dir_ = target_dir_;
        last_off_us_ = 0;
        if (!WriteCoil(active_.channel, true)) {
            Finish(snapshot_.error);
            return;
        }
        on_attempts_ = 0;
        retry_at_ = 0;
        step_ = Step::OnConfirm;
        break;
    }
    case Step::OnConfirm: {
        if (now < retry_at_) break;
        const auto started = Now();
        if (!ReadCoils(started)) {
            Finish(snapshot_.error);
            return;
        }
        if (interlock_fault_) {
            // 配对输出异常：立即断开收尾，结果只能报故障，不能报已到位。
            pending_off_ = static_cast<std::uint16_t>(outputs_ & OnBits());
            step_ = Step::InterlockOff;
            break;
        }
        const bool target_on = (outputs_ & active_.target) == active_.target;
        const bool other_off = (outputs_ & OnBits() & ~active_.target) == 0;
        if (target_on && other_off) {
            // 按回读记下当前吸合的方向，供跨票据换向计算间隔。
            last_dir_ = Direction();
            Finish();
            return;
        }
        if (++on_attempts_ >= kConfirmAttempts) {
            FailSample(ErrorCode::EVerifyFailed);
            Finish(ErrorCode::EVerifyFailed);
            return;
        }
        retry_at_ = Now() + kConfirmRetryUs;
        break;
    }
    case Step::InterlockOff: {
        const auto channel = PickOffChannel(pending_off_);
        if (channel == 0) {
            FailSample(ErrorCode::EDeviceError);
            Finish(ErrorCode::EDeviceError);
            return;
        }
        if (!WriteCoil(channel, false)) {
            Finish(snapshot_.error);
            return;
        }
        pending_off_ = static_cast<std::uint16_t>(pending_off_ & ~(((1U << (channel - 1)) & OnBits()) ? OnBits() : (1U << (channel - 1))));
        break;
    }
    }
}

void RelayDriver::Tick(std::uint64_t now_mono_us) noexcept {
    (void)now_mono_us;
    // 只补帧额：这里不做 I/O、不分配、不等待，时间戳也不用。
    tick_paced_ = true;
    bus_budget_ = kBusFramesPerTick;
}

bool RelayDriver::BusSlot() {
    // 台架与单测直接驱动时没有 Tick，按老口径不限速；一旦 host 接管就由帧额封顶。
    if (!tick_paced_) return true;
    if (bus_budget_ == 0) return false;
    --bus_budget_;
    return true;
}

Result<ResultEvent> RelayDriver::PollResult() {
    // 帧额用完就不再推进总线：host 一轮会问很多次 PollResult，不能让它变成
    // 同样多的同步串口事务，把公共边界线程按单事务超时反复挂住。
    if (event_count_ == 0 && BusSlot()) Advance();
    if (event_count_ == 0) return Result<ResultEvent>::Err(ErrorCode::ENotFound);
    const auto event = events_[event_head_];
    event_head_ = (event_head_ + 1) % events_.size();
    --event_count_;
    // 计数在事件生成时就已经结算，这里只回收停止票据槽位。
    if (event.ticket == stop_ticket_) stop_ticket_ = 0;
    return Result<ResultEvent>::Ok(event);
}

}  // namespace km3::drivers::zs_di0_r_10a_10_r_485
