#pragma once
// 驱动边界 v3 候选。仅非实时 owner 调用接口；跨线程复制定长记录到预分配 SPSC。
// 不打开总线，不注册硬件，不包含动态加载器或第三方运行时。
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include "km3/result.hpp"

namespace km3::driver {

inline constexpr std::uint32_t kDriverApiVersion = 4;  // v4 新增 measured.output_bitmap（多路数字量输出的逐路回读）
using InstanceId = std::uint16_t;   // 0 保留；不是总线从站地址。
using CommandTicket = std::uint64_t;  // owner 生成，非零、本次进程内唯一。

struct BootId { std::uint8_t bytes[16]; };  // 每次进程启动生成；全零无效。
enum class Direction : std::uint8_t { Up = 0, Down = 1 };
enum class Operation : std::uint8_t {
    Invalid = 0, SetThrusterPercent = 1, Climb = 2, StopClimb = 3,
    SetSuctionEnabled = 4, SetAirKnifeEnabled = 5,
    SetSuctionOutput = 6, SetAirKnifeOutput = 7,
    SetLiftPositionMm = 8, SetLiftPositionDeg = 9, StopLift = 10, SetRelayChannel = 11,
    SetThrusterEnabled = 12,  // 显式普通命令；不授权启动/重连自动使能。
    SetThrusterRawThrottle = 13,  // 独立整数域；不推导厂家编码或百分比换算。
    ClearServoFault = 14,  // 显式一次维护命令；不解除锁存、停止或重新使能。
    SetLiftEnabled = 15,  // 升降关节显式使能/失能；失能即断电松轴，不代替停止。
    // 吊点绝对值定位/停止。编号避让上面已占用的 15，网络侧仍走 CMD_SET_POSITION。
    SetSuspensionPosition = 16, StopSuspension = 17,
};
enum class PayloadKind : std::uint8_t {
    None = 0, Percent = 1, Climb = 2, Enabled = 3, Position = 4, Channel = 5, RawThrottle = 6,
    PositionCounts = 7,  // 吊点整数步；无 float 语义。
};

// 显式 tag + 定长字段，避免 union 活跃成员或 variant 分配语义。
// Percent 使用 value(%)；Climb 使用 value(m/s)及 direction；Enabled 仅使用 enabled。
// 非所选载荷字段必须保持零，以拒绝歧义而非猜测调用者意图。
struct DriverPayload {
    PayloadKind kind;
    float value;
    float speed_mm_s;  // Position 使用；0 表示沿用实例配置的抬降速度。
    Direction direction;
    bool enabled;
    std::uint16_t channel;  // Channel 使用；0 保留。API 可表达 1..65535，网络另限 1..255。
    std::uint16_t raw_throttle;  // RawThrottle 独占，0..8191；其他 kind 必须为零。
};
// 吊点整数步载荷：复用 channel/raw_throttle 两个 16 位字承载有符号 32 位，
// 不改变上面的布局；PositionCounts 之外仍要求这两个字段为零。
inline constexpr DriverPayload MakeSuspensionPositionPayload(std::int32_t steps) noexcept {
    const auto bits = static_cast<std::uint32_t>(steps);
    return {PayloadKind::PositionCounts, 0.0F, 0.0F, Direction::Up, false,
            static_cast<std::uint16_t>(bits), static_cast<std::uint16_t>(bits >> 16)};
}
inline constexpr std::int32_t SuspensionPositionSteps(const DriverPayload& payload) noexcept {
    const auto bits = (static_cast<std::uint32_t>(payload.raw_throttle) << 16) | payload.channel;
    return static_cast<std::int32_t>(static_cast<std::int64_t>(bits) -
        (bits >= (std::uint32_t{1} << 31) ? (std::int64_t{1} << 32) : 0));
}
struct DriverCommand {
    InstanceId instance_id;
    Operation operation;
    std::uint64_t deadline_mono_us;
    DriverPayload payload;  // 无 ticket；不含网络身份或厂家帧。
};
// 专用停止通道，不复用普通命令队列；reason不是厂家动作/断电策略。
enum class StopReason : std::uint8_t { Emergency = 0, Watchdog = 1, Shutdown = 2 };
struct StopRequest {
    InstanceId instance_id;
    StopReason reason;
    std::uint64_t deadline_mono_us;  // 确认预算，过期也不能跳过已批准停止策略。
};
struct CommandLimits {
    float max_percent;          // 配置核定范围，finite 且 0..100。
    float max_climb_speed_mps;   // 配置核定上限，finite 且 >=0。
    std::uint16_t max_raw_throttle;  // JSON 省略或聚合/值初始化为 0；配置/直接调用均须 <=8191。
};

enum class Phase : std::uint8_t { Accepted = 0, Sent = 1, Confirmed = 2, Failed = 3, Unknown = 4 };
enum class CompletionBasis : std::uint8_t { Unconfirmed = 0, WriteAck = 1, FeedbackReached = 2 };
enum class Validity : std::uint8_t { Unknown = 0, Valid = 1, Stale = 2, Missing = 3, Fault = 4, Unsupported = 5 };
enum class ValueField : std::uint32_t {
    Percent = 1U << 0U, SpeedMps = 1U << 1U, PositionMm = 1U << 2U,
    CurrentA = 1U << 3U, TemperatureC = 1U << 4U, Enabled = 1U << 5U,
    Pressure = 1U << 6U, Humidity = 1U << 7U, Voltage = 1U << 8U,
    Attitude = 1U << 9U, PositionCounts = 1U << 10U, PositionDeg = 1U << 11U,
    RawThrottle = 1U << 12U, OutputBitmap = 1U << 13U,
};
inline constexpr std::uint32_t kAllValueFields = (1U << 14U) - 1U;
constexpr std::uint32_t FieldMask(ValueField field) noexcept { return static_cast<std::uint32_t>(field); }
struct DriverValues {
    float percent;
    float speed_mps;     // 快照速度可带方向符号；命令速度与 direction 分开。
    float position_mm;
    float current_a;
    float temperature_c;
    bool enabled;
    float pressure_pa;
    float humidity_rh;
    float voltage_v;
    float attitude_rad[3];
    std::int64_t position_counts;
    float position_deg;
    std::uint16_t raw_throttle;  // 独立于位置计数和百分比，未置位不构成测量。
    // 多路数字量输出的逐路回读：bit n-1 对应通道 n；未置位不构成测量，
    // 置位时高位（超出该型号通道数的位）必须为 0，由驱动按自身通道数保证。
    std::uint32_t output_bitmap;
};
enum class TimestampSource : std::uint8_t { Unknown = 0, Device = 1, HostReceive = 2 };
enum class PressureReference : std::uint8_t { Unknown = 0, Gauge = 1, Absolute = 2, Differential = 3 };
struct DriverSnapshot {
    InstanceId instance_id;
    BootId boot_id;
    std::uint64_t sample_seq;  // 同 boot、同实例，新有效样本递增；0 为尚无样本。
    std::uint64_t sample_mono_us;
    std::uint64_t received_mono_us;
    Validity validity;
    ErrorCode error;
    bool has_manufacturer_error;
    std::uint32_t manufacturer_error;
    bool has_quality;
    std::uint8_t quality;  // 有值时 0..100；不替代 validity。
    std::uint32_t max_age_ms;  // 0 表示阈值未知，不表示无限新鲜。
    std::uint32_t target_fields;
    std::uint32_t measured_fields;
    DriverValues target;
    DriverValues measured;
    TimestampSource timestamp_source = TimestampSource::Unknown;
    std::uint32_t capture_uncertainty_us = 0;
    PressureReference pressure_reference = PressureReference::Unknown;
};
struct ResultEvent {
    CommandTicket ticket;
    InstanceId instance_id;
    BootId boot_id;
    Phase phase;
    CompletionBasis completion_basis;
    ErrorCode error;
    bool has_manufacturer_error;
    std::uint32_t manufacturer_error;
    std::uint64_t event_mono_us;
};

inline bool IsValidBootId(const BootId& boot_id) noexcept {
    for (auto byte : boot_id.bytes) { if (byte != 0) { return true; } }
    return false;
}
inline bool IsValidRuntimeId(const char* value, std::size_t length) noexcept {
    if (value == nullptr || length == 0 || length > 23) { return false; }
    for (std::size_t i = 0; i < length; ++i) {
        const char c = value[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.')) { return false; }
    }
    return true;  // 长度由调用者给定；不截断、不将总线地址当实例 ID。
}
inline Status ValidateCommand(const DriverCommand& command, const CommandLimits& limits,
                              std::uint64_t now_mono_us) noexcept {
    if (command.instance_id == 0) { return Status(ErrorCode::EInvalidRequest); }
    if (command.deadline_mono_us == 0 || command.deadline_mono_us <= now_mono_us) {
        return Status(ErrorCode::ECommandTimeout);
    }
    const auto& p = command.payload;
    if (limits.max_raw_throttle > 8191 ||
        (command.operation != Operation::SetThrusterRawThrottle &&
         command.operation != Operation::SetSuspensionPosition && p.raw_throttle != 0)) {
        return Status(ErrorCode::EInvalidRequest);
    }
    switch (command.operation) {
    case Operation::SetThrusterRawThrottle:
        if (p.kind != PayloadKind::RawThrottle || p.value != 0 || p.enabled ||
            p.direction != Direction::Up || p.channel != 0 || p.raw_throttle > 8191 ||
            p.raw_throttle > limits.max_raw_throttle) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::SetThrusterPercent:
    case Operation::SetSuctionOutput:
    case Operation::SetAirKnifeOutput:
        if (p.kind != PayloadKind::Percent || p.direction != Direction::Up || p.enabled || p.channel != 0 ||
            !std::isfinite(p.value) || p.value < 0 || !std::isfinite(limits.max_percent) ||
            limits.max_percent < 0 || limits.max_percent > 100 || p.value > limits.max_percent) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::Climb:
        if (p.kind != PayloadKind::Climb || p.enabled || p.channel != 0 ||
            (p.direction != Direction::Up && p.direction != Direction::Down) ||
            !std::isfinite(p.value) || p.value < 0 || !std::isfinite(limits.max_climb_speed_mps) ||
            limits.max_climb_speed_mps < 0 || p.value > limits.max_climb_speed_mps) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::SetThrusterEnabled:
    case Operation::SetSuctionEnabled:
    case Operation::SetAirKnifeEnabled:
        if (p.kind != PayloadKind::Enabled || p.value != 0 || p.direction != Direction::Up || p.channel != 0) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::ClearServoFault:
    case Operation::StopClimb:
    case Operation::StopLift:
    case Operation::StopSuspension:
        if (p.kind != PayloadKind::None || p.value != 0 || p.enabled || p.direction != Direction::Up || p.channel != 0) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::SetLiftEnabled:
        // 只携带使能布尔；位置与速度字段必须为零，避免与位置命令混用。
        if (p.kind != PayloadKind::Enabled || p.value != 0 || p.speed_mm_s != 0 ||
            p.direction != Direction::Up || p.channel != 0) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::SetLiftPositionMm:
    case Operation::SetLiftPositionDeg:
        if (p.kind != PayloadKind::Position || !std::isfinite(p.value) || p.enabled ||
            p.direction != Direction::Up || p.channel != 0) {
            return Status(ErrorCode::EInvalidRequest);
        }
        // 速度只在毫米轴上可选；度数轴不接受速度，非零即视为调用者意图不明。
        if (!std::isfinite(p.speed_mm_s) || p.speed_mm_s < 0 ||
            (command.operation != Operation::SetLiftPositionMm && p.speed_mm_s != 0)) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::SetSuspensionPosition:
        // 吊点只认整数步：不带 float 位置，也不带速度。
        if (p.kind != PayloadKind::PositionCounts || p.value != 0 || p.speed_mm_s != 0 || p.enabled ||
            p.direction != Direction::Up) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Operation::SetRelayChannel:
        if (p.kind != PayloadKind::Channel || p.channel == 0 || p.value != 0 || p.direction != Direction::Up) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    default: return Status(ErrorCode::EInvalidRequest);
    }
    return Status::Ok();  // 不证明实例存在、支持能力、联锁允许或队列已受理。
}
inline Status ValidateStopRequest(const StopRequest& request) noexcept {
    if (request.instance_id == 0 || request.deadline_mono_us == 0 ||
        (request.reason != StopReason::Emergency && request.reason != StopReason::Watchdog &&
         request.reason != StopReason::Shutdown)) { return Status(ErrorCode::EInvalidRequest); }
    return Status::Ok();  // 不因预算已过期而略过安全停止；策略/实例存在性由 owner 校验。
}
inline bool AreValuesValid(const DriverValues& values, std::uint32_t fields) noexcept {
    if ((fields & ~kAllValueFields) != 0) { return false; }
    if ((fields & FieldMask(ValueField::Percent)) &&
        (!std::isfinite(values.percent) || values.percent < 0 || values.percent > 100)) { return false; }
    if ((fields & FieldMask(ValueField::SpeedMps)) && !std::isfinite(values.speed_mps)) { return false; }
    if ((fields & FieldMask(ValueField::PositionMm)) && !std::isfinite(values.position_mm)) { return false; }
    if ((fields & FieldMask(ValueField::CurrentA)) && !std::isfinite(values.current_a)) { return false; }
    if ((fields & FieldMask(ValueField::TemperatureC)) && !std::isfinite(values.temperature_c)) { return false; }
    if ((fields & FieldMask(ValueField::Pressure)) && !std::isfinite(values.pressure_pa)) { return false; }
    if ((fields & FieldMask(ValueField::Humidity)) &&
        (!std::isfinite(values.humidity_rh) || values.humidity_rh < 0 || values.humidity_rh > 100)) { return false; }
    if ((fields & FieldMask(ValueField::Voltage)) &&
        (!std::isfinite(values.voltage_v) || values.voltage_v < 0)) { return false; }
    if (fields & FieldMask(ValueField::Attitude)) {
        for (float component : values.attitude_rad) { if (!std::isfinite(component)) { return false; } }
    }
    if ((fields & FieldMask(ValueField::RawThrottle)) && values.raw_throttle > 8191) { return false; }
    // PositionCounts 是无标度原始计数，int64 全域有效，不能假设机械范围。
    if ((fields & FieldMask(ValueField::PositionDeg)) && !std::isfinite(values.position_deg)) { return false; }
    return true;
}
inline Status ValidateSnapshot(const DriverSnapshot& snapshot) noexcept {
    if (snapshot.instance_id == 0 || !IsValidBootId(snapshot.boot_id) ||
        static_cast<std::uint8_t>(snapshot.timestamp_source) > static_cast<std::uint8_t>(TimestampSource::HostReceive) ||
        static_cast<std::uint8_t>(snapshot.pressure_reference) > static_cast<std::uint8_t>(PressureReference::Differential) ||
        (snapshot.sample_seq != 0 && snapshot.timestamp_source == TimestampSource::Unknown) ||
        (snapshot.capture_uncertainty_us != 0 && snapshot.timestamp_source != TimestampSource::Device) ||
        (((snapshot.target_fields | snapshot.measured_fields) & FieldMask(ValueField::Pressure)) != 0) !=
            (snapshot.pressure_reference != PressureReference::Unknown) ||
        static_cast<std::uint8_t>(snapshot.validity) > static_cast<std::uint8_t>(Validity::Unsupported) ||
        (snapshot.has_quality && snapshot.quality > 100) ||
        (!snapshot.has_quality && snapshot.quality != 0) ||
        (!snapshot.has_manufacturer_error && snapshot.manufacturer_error != 0) ||
        !AreValuesValid(snapshot.target, snapshot.target_fields) ||
        !AreValuesValid(snapshot.measured, snapshot.measured_fields)) { return Status(ErrorCode::EInvalidRequest); }
    if (snapshot.sample_seq == 0) {
        if (snapshot.validity == Validity::Valid || snapshot.target_fields || snapshot.measured_fields ||
            snapshot.sample_mono_us || snapshot.received_mono_us) { return Status(ErrorCode::EInvalidRequest); }
    } else if (snapshot.sample_mono_us == 0 || snapshot.received_mono_us < snapshot.sample_mono_us) {
        return Status(ErrorCode::EInvalidRequest);
    }
    if (snapshot.validity == Validity::Valid &&
        (snapshot.error != ErrorCode::Ok || (snapshot.target_fields | snapshot.measured_fields) == 0)) {
        return Status(ErrorCode::EInvalidRequest);
    }
    return Status::Ok();  // Stale/Fault 可携带最后好值；只有 Valid 且有效位存在时可用于实时裁决。
}
inline bool IsSnapshotFresh(const DriverSnapshot& snapshot, std::uint64_t now_mono_us) noexcept {
    return ValidateSnapshot(snapshot).ok() && snapshot.validity == Validity::Valid &&
        snapshot.max_age_ms != 0 && now_mono_us >= snapshot.received_mono_us &&
        now_mono_us - snapshot.sample_mono_us <= static_cast<std::uint64_t>(snapshot.max_age_ms) * 1000U;
}
inline Status ValidateResultEvent(const ResultEvent& event) noexcept {
    if (event.ticket == 0 || event.instance_id == 0 || !IsValidBootId(event.boot_id) ||
        event.event_mono_us == 0 || (!event.has_manufacturer_error && event.manufacturer_error != 0)) {
        return Status(ErrorCode::EInvalidRequest);
    }
    switch (event.phase) {
    case Phase::Accepted:
    case Phase::Sent:
        if (event.error != ErrorCode::Ok || event.completion_basis != CompletionBasis::Unconfirmed) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Phase::Confirmed:
        if (event.error != ErrorCode::Ok ||
            (event.completion_basis != CompletionBasis::WriteAck && event.completion_basis != CompletionBasis::FeedbackReached)) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    case Phase::Failed:
    case Phase::Unknown:
        if (event.error == ErrorCode::Ok || event.completion_basis != CompletionBasis::Unconfirmed) {
            return Status(ErrorCode::EInvalidRequest);
        }
        break;
    default: return Status(ErrorCode::EInvalidRequest);
    }
    return Status::Ok();
}

// 同一 owner 串行调用。Submit 成功仅有界队列受理；拒绝不产生 ticket。
// ReadSnapshot 找不到实例返回 ENotFound，已知实例尚无样本返回 invalid/Missing 快照。
// PollResult 空时返回 ENotFound，不把无事件伪造为失败事件；事件不允许静默丢失。
class IDriver {
public:
    virtual ~IDriver() = default;  // 析构不隐式发运动/复位/泄压指令。
    virtual Result<CommandTicket> Submit(const DriverCommand& command) = 0;
    // 先锁存预分配停止请求，再取消尚未发出的普通动作，不等待普通/取消结果队列。
    // 普通队列满不能拒绝停止；重复 pending stop 可返回同票据，host 对多个 command_id 扇出结果。
    // 无已批准实例停止策略返回 ECommandRejected；不隐式断电/泄压。确认超时为 Unknown。
    // 不抢占正在进行的物理事务；只有 owner 非RT调用，不承诺硬件停止时延。
    virtual Result<CommandTicket> RequestStop(const StopRequest& request) = 0;
    // 急停解除后的显式复位钩子：只给自带停止锁存的驱动实现，默认什么都不做。
    // 框架仅在 ClearEmergencyLatch 里调用；命令路径永远走不到这里，
    // 因此"另一侧的新命令把锁存冲掉"这件事仍然不可能发生。
    virtual Status ReleaseStopLatch() noexcept { return Status(ErrorCode::ECommandRejected); }
    virtual Status ReadSnapshot(InstanceId instance_id, DriverSnapshot& out) const = 0;
    virtual Result<ResultEvent> PollResult() = 0;
    // 可选有界推进口：同一 owner 在收帧分发后、普通派发前串行调用；不是周期保证。
    // 旧驱动默认无动作。Close 开始或时间倒退不调用；停止锁存仍可推进停止结果。
    // 只能用固定预算/预分配状态，不得分配、IO/日志、Receive、阻塞 SDK/SDO/IPC 或等待。
    // 不得恢复/重放已失效授权的运动、使能或复位；物理周期/聚合/斜坡归唯一总线 owner。
    virtual void Tick(std::uint64_t now_mono_us) noexcept { (void)now_mono_us; }
};

// 静态链接显式注册；M2 提供解析/工厂实现、存储与寿命。没有全局构造自动注册、dlopen 或 HAL 所有权转移。
// 配置字符指针仅限非RT工厂调用且调用期间有效，不属于 SPSC 消息。
struct DriverInstanceConfig {
    InstanceId instance_id;
    const char* runtime_id;
    const char* model;
    const char* bus;
    std::uint32_t address;
};
struct DriverFactoryContext;  // M2 定义，借用该端点唯一 owner/HAL。
using DriverFactory = Result<IDriver*> (*)(const DriverInstanceConfig&, DriverFactoryContext&);
using DriverDestroy = void (*)(IDriver*) noexcept;
struct StaticDriverRegistration {
    std::uint32_t api_version;
    const char* model;
    DriverFactory create;
    DriverDestroy destroy;  // 与 create 配对，仅销毁内存，不隐式动作。
};
// M2 从各驱动目录描述自动生成显式表再传 host；新增型号不改 rt/core 中央白名单。
// 编译/链接期选定；未知型号/重复型号/API版本不匹配须拒绝。
struct StaticDriverRegistry { const StaticDriverRegistration* entries; std::size_t count; };

#define KM3_DRIVER_POD(Type) static_assert(std::is_trivial_v<Type> && std::is_standard_layout_v<Type>, #Type " must remain fixed POD")
KM3_DRIVER_POD(BootId);
KM3_DRIVER_POD(DriverPayload);
KM3_DRIVER_POD(DriverCommand);
KM3_DRIVER_POD(StopRequest);
KM3_DRIVER_POD(CommandLimits);
KM3_DRIVER_POD(DriverValues);
// v2 末尾字段必须有默认初始化，因此不再 is_trivial；复制及固定布局边界仍严格保持。
static_assert(std::is_trivially_copyable_v<DriverSnapshot> && std::is_standard_layout_v<DriverSnapshot>,
              "DriverSnapshot must remain fixed-layout and trivially copyable");
KM3_DRIVER_POD(ResultEvent);
#undef KM3_DRIVER_POD

}  // namespace km3::driver
