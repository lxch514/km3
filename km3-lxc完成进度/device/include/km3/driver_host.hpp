#pragma once
// 非RT边界线程独占。型号只依赖此处抽象，不依赖proto/网络/其它型号。
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "km3/config.hpp"
#include "km3/driver_api.hpp"
#include "km3/lift/host_extensions.hpp"
#include "km3/hal/can_device.hpp"

namespace km3::driver {
// An unknown operation makes the entire target unprovable, irrespective of
// registration order. This only encodes existing predicates; position/relay
// values do not establish a stopping policy.
inline std::uint32_t StopPredicateFieldsForOperations(const Operation* operations,
                                                     std::size_t count) noexcept {
    if (!operations || !count) return 0;
    std::uint32_t fields = 0;
    for (std::size_t i = 0; i < count; ++i) {
        switch (operations[i]) {
        case Operation::ClearServoFault:
            // Maintenance write supplies no stopping evidence, nor invalidates
            // the existing motion predicates. Clear-only remains unprovable.
            break;
        case Operation::Climb: case Operation::StopClimb:
            fields |= FieldMask(ValueField::SpeedMps); break;
        case Operation::SetThrusterPercent: case Operation::SetSuctionOutput:
        case Operation::SetAirKnifeOutput:
            fields |= FieldMask(ValueField::Percent); break;
        case Operation::SetThrusterRawThrottle:
            fields |= FieldMask(ValueField::RawThrottle); break;
        case Operation::SetThrusterEnabled:
        case Operation::SetSuctionEnabled: case Operation::SetAirKnifeEnabled:
            fields |= FieldMask(ValueField::Enabled); break;
        default: return 0;
        }
    }
    return fields;
}
// Shared bounded predicate for the Host and RT clear transaction. A target is
// stopped only when independent fresh measured fields prove every commanded axis zero.
inline bool IsStoppedSnapshot(const DriverSnapshot& sample, std::uint64_t now,
                              std::uint32_t required_fields) noexcept {
    if (!required_fields || !IsSnapshotFresh(sample, now) || sample.error != ErrorCode::Ok ||
        (sample.measured_fields & required_fields) != required_fields) return false;
    return (!(required_fields & FieldMask(ValueField::Percent)) ||
            (std::isfinite(sample.measured.percent) && sample.measured.percent == 0)) &&
           (!(required_fields & FieldMask(ValueField::SpeedMps)) ||
            (std::isfinite(sample.measured.speed_mps) && sample.measured.speed_mps == 0)) &&
           (!(required_fields & FieldMask(ValueField::Enabled)) || !sample.measured.enabled) &&
           (!(required_fields & FieldMask(ValueField::RawThrottle)) || sample.measured.raw_throttle == 0);
}
struct DriverFactoryContext {
    const km3::DriverInstance* config;
    BootId boot_id;
    ICanDevice* can;
    IRs485Device* rs485;
    const std::uint64_t* now_mono_us = nullptr;
};
struct DriverModelRegistration {
    StaticDriverRegistration factory;
    bool software_only;
    const char* kind;
    const Operation* operations;
    std::size_t operation_count;
    std::vector<CanFilter> (*can_filters)(const IDriver&) = nullptr;
    void (*receive_can)(IDriver&, const CanFrame&) = nullptr;
};
struct DriverModelRegistry { const DriverModelRegistration* entries; std::size_t count; };
// CMake从目录registration.json聚合实现；host中没有型号白名单。
DriverModelRegistry BuiltinDriverRegistry();
struct DriverCapability {
    InstanceId instance_id;
    std::string runtime_id;
    std::string inventory_id;
    std::string model;
    std::string kind;
    std::string source;
    std::vector<Operation> operations;
    CommandLimits limits;
    CompletionBasis completion_basis;
    bool available;
    bool stop_policy_approved;
    std::vector<std::uint16_t> channels;
    std::vector<std::string> position_units;
    std::uint16_t deprecated_brush_channel = 0;
    LiftRangeOptions lift_mm, lift_deg;
    bool read_only = false;
    std::int32_t suspension_lower = 0, suspension_upper = 0;
};
enum class HostDetailOrigin : std::uint8_t { None, Driver, Host };
// Value copy survives terminal credit reclamation and the next Submit/Poll.
struct HostResult {
    ResultEvent event{};
    CommandTicket local_ticket = 0;
    HostDetailOrigin origin = HostDetailOrigin::None;
    lift::CommandDetail detail{};
};
static_assert(std::is_trivially_copyable<HostResult>::value);
static_assert(std::is_standard_layout<HostResult>::value);
struct HostStats {
    std::uint64_t submit_calls = 0;
    std::uint64_t accepted = 0;
    std::uint64_t dispatched = 0;
    std::uint64_t stop_requests = 0;
    std::uint64_t endpoint_owner_count = 0;
    std::uint64_t endpoint_open_count = 0;  // Nondelegated successful HAL Open + published full-module success (0/2),
                                            // deduplicated by full generation. Partial-first-channel success
                                            // is not observable through Readiness; software buses do not count.
    std::uint64_t cancelled = 0;
    std::uint64_t can_received = 0;
};
// 物理后端只能由显式注入工厂创建；本轮正式注册的两个mock不调用它。
class HostTransportFactory {
public:
    virtual ~HostTransportFactory() = default;
    virtual Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) = 0;
    virtual Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) = 0;
};
class DriverHost final : public IDriver {
public:
    DriverHost();
    ~DriverHost() override;
    DriverHost(const DriverHost&) = delete;
    DriverHost& operator=(const DriverHost&) = delete;
    Status Start(const DeviceConfig&, DriverModelRegistry, BootId,
                 HostTransportFactory* transport_factory = nullptr);
    // 每轮先处理超时及统一CAN接收，再派发至多一条普通命令；停止不走此普通队列。
    void Tick(std::uint64_t now_mono_us) noexcept override;
    // 有尚未交付终态时返回EDeviceBusy，调用者继续PollResult后再Close；不擦掉票据。
    Status Close();
    Result<CommandTicket> Submit(const DriverCommand&) override;
    Result<CommandTicket> RequestStop(const StopRequest&) override;
    // Host bookkeeping only; driver boundary still receives frozen Emergency StopRequest.
    Result<CommandTicket> RequestCommandStop(InstanceId, std::uint64_t deadline_mono_us);
    // Host bookkeeping only; does not call IDriver or emit hardware operations.
    bool EmergencyClearReady(std::uint64_t now_mono_us) const;
    // Non-RT, configuration-order static reasons computed from full registrations.
    const std::vector<std::string>& EmergencyClearBlockers() const;
    Status ClearEmergencyLatch(std::uint64_t now_mono_us, std::uint64_t deadline_mono_us);
    Status ReadSnapshot(InstanceId, DriverSnapshot&) const override;
    Result<ResultEvent> PollResult() override;
    Result<HostResult> PollResultWithDetail();
    const std::vector<DriverCapability>& Capabilities() const;
    HostStats Stats() const;
    Result<InstanceId> FindInstance(const std::string& runtime_id) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 软件参考实现：只在内存模拟目标/反馈，绝不持有或打开物理HAL。
// 每次调用由host立即排空最多3个事件；Unconfirmed由host截止为Unknown。
class SoftwareDriver final : public IDriver {
public:
    SoftwareDriver(const DriverFactoryContext&, const Operation*, std::size_t);
    ~SoftwareDriver() override;
    Result<CommandTicket> Submit(const DriverCommand&) override;
    Result<CommandTicket> RequestStop(const StopRequest&) override;
    Status ReadSnapshot(InstanceId, DriverSnapshot&) const override;
    Result<ResultEvent> PollResult() override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace km3::driver
