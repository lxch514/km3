#pragma once
// PMP4010 non-RT driver; M13 config selects module-2 classic CAN.
// M13: user removed this model's whole-OD compile/runtime gate; status/cite stay truthful.
// 协议实现使用 km3_canopen 标准层；与 Python 共用生成的 wire/state 定义。
// 本驱动由边界线程独占，不得在实时线程内调用任何方法。见 CONTRACT.md §2。

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "km3/canopen.hpp"
#include "km3/hal/can_device.hpp"
#include "km3/result.hpp"
// 生成物是 OD 常量与置信度的唯一来源，不手写厂家索引或标度。
#include "od_generated.hpp"
#include "pmp4010_velocity.hpp"

namespace km3::pmp4010 {

constexpr bool kOdVerified = od::kOdVerified;

// 节点号必须来自调用方加载的配置，0 表示尚未配置，不能作为节点地址。
// 位置标度由调用方显式提供；速度换算实读设备 608F/6091。
struct NodeConfig {
    std::uint8_t node_id = 0;  // 必须由调用方显式给出；0 不是合法 CANopen 节点号
    // 调用方的位置标度与零位偏置，不用于替代 608F/6091 速度标定。
    double counts_per_unit = 0.0;
    double zero_offset_counts = 0.0;
    // 仅 SetVelocity(Direction) 使用；必须由实机配置给出 +1 或 -1。
    std::int8_t raise_direction_sign = 0;
};

struct DriverConfig {
    // CANopen logical bus name. Physical transport is supplied by the caller.
    std::string logical_bus;
    // Up to four legacy nodes; node_count permits the one-axis M13 setup.
    std::array<NodeConfig, 4> nodes{};
    std::size_t node_count = 4;  // M13 single-axis session sets 1; legacy array stays compatible.
    // SDO / 状态迁移总预算由主机策略显式配置，0 禁止事务。
    std::uint32_t sdo_timeout_ms = 0;
    std::uint32_t heartbeat_period_ms = 0;
    // Home 不猜测接线/方法/最长时间；0 禁止。速度与端子配置由维护路径核对。
    std::int8_t homing_method = 0;
    std::uint32_t homing_timeout_ms = 0;
    // Legacy generic PP enable may reset a pre-existing fault. Manual linear
    // sessions opt out: only their separately requested FaultReset may do so.
    bool allow_fault_reset_on_enable = true;
};

// 一台从站的状态摘要。字段刻意留少：多一个字段就多一个需要依据才能填的值。
struct NodeState {
    std::uint8_t node_id = 0;
    bool online = false;
    bool fault = false;
    bool enabled = false;
    std::int32_t actual_position_counts = 0;  // 原始计数，未按标度换算
    std::int32_t actual_velocity_counts = 0;
};

struct DriverStats {
    std::uint64_t tx_frames = 0;
    std::uint64_t rx_frames = 0;
    std::uint64_t rejected_by_od_guard = 0;  // Legacy ABI counter; M13 remains zero.
    std::uint64_t rejected_by_validation = 0;
    std::uint64_t sdo_timeouts = 0;
    // Best-effort stop/trigger cleanup that did not receive state confirmation.
    std::uint64_t cleanup_failures = 0;
};

enum class NmtCommand : std::uint8_t {
    Start = 0x01,
    Stop = 0x02,
    PreOperational = 0x80,
    ResetNode = 0x81,
    ResetCommunication = 0x82,
};

// 抬降方向由调用方显式给出，符号由 NodeConfig::raise_direction_sign 指定。
enum class Direction : std::uint8_t {
    Raise = 0,
    Lower = 1,
};

class Pmp4010Driver {
public:
    // device 由调用方持有并保证生命周期长于本对象（HAL 的既有约定）。
    Pmp4010Driver(ICanDevice& device, DriverConfig config);
    ~Pmp4010Driver();

    Pmp4010Driver(const Pmp4010Driver&) = delete;
    Pmp4010Driver& operator=(const Pmp4010Driver&) = delete;
    Pmp4010Driver(Pmp4010Driver&&) = delete;
    Pmp4010Driver& operator=(Pmp4010Driver&&) = delete;

    // ---- 生命周期（不发帧）----
    // 校验：后端支持经典 CAN（SocketCan / UsbCan），
    // 逻辑名非空且与设备一致，4 个节点号在 1..127 内且互不相同。
    Status Open() noexcept;
    Status Close() noexcept;
    bool IsOpen() const noexcept { return open_ && device_.IsOpen(); }

    const std::string& LogicalBus() const noexcept { return config_.logical_bus; }
    const DriverConfig& Config() const noexcept { return config_; }

    // ---- 诊断 ----
    // 只读探测；仍发送 SDO 请求。
    // online 只表示这次状态/位置/速度 SDO 全部成功，不代表身份/心跳验收。
    Result<NodeState> ProbeNode(std::uint8_t node_id);

    // NMT permits node 0 for broadcast; lifecycle/address validation still applies.
    // 帧组装归 km3_canopen。
    Status SendNmt(NmtCommand command, std::uint8_t node_id /* 0 = 全部 */);

    // ---- 运动（未核对条目仍不可寻址；无全局 OD 阻断）----
    // 一次性指令语义，**不是周期指令语义**。
    // 周期路径须经过标准层和 PDO 配置验证，本接口不承担周期调度。
    // PV(3)/CSV(9): caller must first explicitly set a target (zero is valid)
    // CSV additionally requires live 60B1h == 0 at preparation and each enable step.
    // in this node/mode/open session. Revalidate live calibration/limits/target,
    // rewrite+confirm before the sequence, then consume that proof once.
    Status Enable(std::uint8_t node_id);
    Status Disable(std::uint8_t node_id);
    Status MoveTo(std::uint8_t node_id, std::int32_t target_counts);
    // Nonnegative magnitude in user units/s; direction uses configured sign.
    Status SetVelocity(std::uint8_t node_id, std::int32_t velocity_counts, Direction direction);
    Status Stop(std::uint8_t node_id);
    Status Home(std::uint8_t node_id);

    // ---- SDO（边界线程专用事务）----
    // 旧 vector 接口要求 out.capacity() >= 256；失败保持 out 原样。
    // 使用有界结果可完全避免动态分配；全体接口均为边界线程专用。
    Status SdoRead(std::uint8_t node_id, std::uint16_t index, std::uint8_t sub,
                   std::vector<std::uint8_t>& out);
    Status SdoWrite(std::uint8_t node_id, std::uint16_t index, std::uint8_t sub,
                    const std::vector<std::uint8_t>& data);

    using SdoBuffer = canopen::Payload;
    Result<SdoBuffer> ReadBytes(std::uint8_t node_id, std::uint16_t index, std::uint8_t sub);
    Result<std::uint32_t> ReadObject(std::uint8_t node_id, std::uint16_t index, std::uint8_t sub);
    // 原始字符串字节（包含设备原样 NUL），size 为长度；不构造 std::string。
    Result<SdoBuffer> ReadString(std::uint8_t node_id, std::uint16_t index, std::uint8_t sub);
    Status WriteObject(std::uint8_t node_id, std::uint16_t index, std::uint8_t sub, std::uint32_t value);
    Status Shutdown(std::uint8_t node_id);
    Status SwitchOn(std::uint8_t node_id);
    Status EnableOperation(std::uint8_t node_id);
    Status QuickStop(std::uint8_t node_id);
    Status FaultReset(std::uint8_t node_id);
    Result<std::uint16_t> ReadStatusword(std::uint8_t node_id);
    Status SetOperationMode(std::uint8_t node_id, std::int8_t mode);
    Result<std::int8_t> GetOperationMode(std::uint8_t node_id);
    Status SetTargetPosition(std::uint8_t node_id, std::int32_t position);
    Result<std::int32_t> GetActualPosition(std::uint8_t node_id);
    // Signed user units/s, preserving the existing API contract. Each write
    // reads all four 608F/6091 values and both 607F/6080 limits, then confirms
    // 60FF readback. May preconfigure while disabled; never enables operation.
    Status SetTargetVelocity(std::uint8_t node_id, std::int32_t velocity);
    // Explicit motor-rpm API. E06 gives only the forward equation; reverse
    // conversion is algebraic. Fractional/out-of-Int32 60FF values are rejected.
    Status SetTargetVelocityRpm(std::uint8_t node_id, std::int32_t motor_rpm);
    Result<std::int32_t> GetActualVelocity(std::uint8_t node_id);
    bool IsQuarantined(std::uint8_t node) const noexcept { return sdo_.IsQuarantined(node); }
    std::uint32_t LastSdoAbortCode() const noexcept { return preserved_abort_code_ ? preserved_abort_code_ : sdo_.LastAbortCode(); }

    // 未核对的对象字典条目数。工具与日志打印的「N 项未核对」用这个 N，
    // 与 od.json 同一个来源（生成物的 od::kUnverifiedCount），不各自再算一遍。
    static constexpr std::size_t UnverifiedOdCount() noexcept { return od::kUnverifiedCount; }
    // 条目总数。与 od.json 的 entries 长度同源，用于对账生成物是否脱节。
    static constexpr std::size_t OdEntryCount() noexcept { return od::kEntryCount; }

    DriverStats Stats() const noexcept;
    const ICanDevice& Device() const noexcept { return device_; }

    // Legacy source compatibility only; M13 does not return a global OD refusal.
    static constexpr ErrorCode kOdGuardError = ErrorCode::EDeviceError;

private:
    // All transmitting methods converge here for lifecycle/node validation;
    // per-entry access remains restricted to verified and addressable metadata.
    Status GuardTransmit(std::uint8_t node_id, bool allow_broadcast = false) noexcept;

    bool NodeIdValid(std::uint8_t node_id) const noexcept;
    std::uint64_t Deadline() const noexcept;
    Result<SdoBuffer> ReadRaw(std::uint8_t node, std::uint16_t index, std::uint8_t sub, std::uint64_t deadline);
    Result<std::uint32_t> ReadValue(std::uint8_t node, const char* key, std::uint64_t deadline);
    Status WriteValue(std::uint8_t node, const char* key, std::uint32_t value,
        std::uint64_t deadline, bool preserve_preparation = false, bool* download_attempted = nullptr,
        std::int8_t expected_mode = 0);
    Status WaitState(std::uint8_t node, std::uint16_t expected, std::uint64_t deadline);
    Status Control(std::uint8_t node, std::uint16_t value, std::uint64_t deadline,
        bool preserve_preparation = false, bool* download_attempted = nullptr, std::int8_t expected_mode = 0);
    Status Reset(std::uint8_t node, std::uint64_t deadline);
    void CleanupStop(std::uint8_t node);
    Status EnableSequence(std::uint8_t node, std::uint64_t deadline);
    Status RequireCia402(std::uint8_t node, std::uint64_t deadline);
    Status RequirePositionInRange(std::uint8_t node, std::int32_t value, std::uint64_t deadline);
    Status RequireEnabled(std::uint8_t node, std::uint64_t deadline);
    Status RequireNoEnableFault(std::uint8_t node, std::uint64_t deadline);
    Result<VelocityCalibration> ReadVelocityCalibration(std::uint8_t node, std::uint64_t deadline);
    Status WriteTargetVelocity(std::uint8_t node, std::int32_t value, std::uint64_t deadline);
    Status WriteCalibratedTargetVelocity(std::uint8_t node, std::int32_t value,
        const VelocityCalibration& calibration, std::uint64_t deadline, std::int8_t expected_mode = 0);
    void InvalidateVelocityPreparation(std::uint8_t node) noexcept;
    Status PrepareVelocityEnable(std::uint8_t node, std::int8_t mode, std::uint64_t deadline);
    Status RequireCsvZeroOffset(std::uint8_t node, std::int8_t mode, std::uint64_t deadline);
    struct VelocityPreparation {
        bool valid = false;
        std::int8_t mode = 0;
        std::int32_t target = 0;
        VelocityCalibration calibration{};
    };

    ICanDevice& device_;
    DriverConfig config_;
    canopen::SdoClient sdo_;
    bool open_ = false;
    DriverStats stats_{};
    std::uint32_t preserved_abort_code_ = 0;
    // One-shot proof of an explicit, readback-confirmed target in this open
    // session. Never authorize enable from an arbitrary residual 60FF value.
    std::array<VelocityPreparation, 128> velocity_preparations_{};
};

}  // namespace km3::pmp4010
