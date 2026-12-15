#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>

#include "km3/hal/can_device.hpp"
#include "km3/hal/socketcan_device.hpp"

namespace km3::im57ec20 {

inline constexpr std::uint8_t kNode = 0x16;
inline constexpr std::uint32_t kBitrate = 1000000;
inline constexpr std::uint32_t kVendor = 0x04CD;
inline constexpr std::uint32_t kProduct = 0x5AB9;
inline constexpr std::uint32_t kMaxFieldWireBudgetMs = 50;

struct Target {
    std::string interface_name;
    std::uint8_t node = 0;
    std::uint32_t bitrate = 0;
};

enum class Health : std::uint8_t { Closed, Missing, Ready, Stale, Fault };
enum class Motion : std::uint8_t {
    Idle,
    Preparing,
    Moving,
    Reached,
    Stopping,
    StoppedByFeedback,
    StopUnknown,
    Locked
};
enum class DriveState : std::uint8_t {
    Unknown,
    NotReady,
    Disabled,
    ReadyToSwitchOn,
    SwitchedOn,
    Enabled,
    QuickStop,
    FaultReaction,
    Fault
};

struct Feedback {
    std::uint64_t sequence = 0;
    // Conservative oldest receive bound: first request time of the complete snapshot.
    std::uint64_t started_us = 0;
    std::uint64_t received_us = 0;
    std::uint32_t vendor = 0, product = 0;
    std::uint16_t statusword = 0, heartbeat_period_ms = 0;
    std::uint16_t configured_node = 0, address_source = 0, bitrate_code = 0;
    std::int8_t mode = 0;
    std::int32_t position_raw = 0, speed_raw = 0;
    DriveState drive_state = DriveState::Unknown;
    // This sample includes the 60FD:00 protection inputs (field mode only).
    bool field_safety_objects_read = false;
    std::uint32_t digital_inputs_raw = 0;
    // A fresh sample for motion includes 603F:00. STOP proof deliberately does not.
    bool field_fault_code_read = false;
    std::uint16_t field_fault_code = 0;
};

struct Snapshot {
    // Advances only after identity, configuration, heartbeat and drive-state checks.
    // Rejected responses remain available to Options::observer.
    Feedback last_good{};
    Health health = Health::Closed;
    Motion motion = Motion::Idle;
    ErrorCode last_error = ErrorCode::Ok;
    std::uint32_t sdo_abort = 0;
    std::uint64_t last_heartbeat_us = 0, heartbeat_count = 0, max_heartbeat_gap_us = 0;
    std::uint8_t nmt_state = 0;
    std::uint16_t emcy_code = 0;
    // Last strict-field 603F diagnostic attempt, even if not trusted as last_good.
    bool field_fault_code_observed = false;
    std::uint16_t field_fault_code = 0;
    ErrorCode field_fault_error = ErrorCode::Ok;
    std::uint32_t field_fault_sdo_abort = 0;
    CanBusStats bus_stats{};
    SocketCanLinkInfo link{};
    bool fresh = false;
    bool motion_supported = false;  // Compiled capability; does not grant field authorization.
    bool quarantined = false;
    bool control_attempted = false;
    bool stop_acknowledged = false;
};

using FrameObserver = void (*)(void*, bool tx, const CanFrame&, std::uint64_t) noexcept;
using Clock = std::uint64_t (*)() noexcept;

struct Options {
    // Budget for one passive window or all SDOs in a pass. Field mode requires
    // an explicit value in [1,50] ms and starts the deadline at Poll entry.
    std::uint32_t read_timeout_ms = 200;
    FrameObserver observer = nullptr;
    void* observer_context = nullptr;
    // Motion sessions check the native runtime guard again immediately before
    // every normal download; Quick Stop bypasses it.
    // Nonblocking, constant-time and no I/O. Context must outlive Close.
    bool (*allow_field_download)(void*) noexcept = nullptr;
    void* field_download_context = nullptr;
};

struct SimulationTag {};
struct FieldSessionTag {};
struct ProductionSessionTag {};
using LinkProbe = Result<SocketCanLinkInfo> (*)(void*, std::uint64_t deadline_us);
// Test-only switch for exercising the same admission gate as a live SocketCAN session.
enum class ReplayAdmission : std::uint8_t { SdoFirst, PassiveHeartbeat };

// Fixed, in-memory replay transport. It cannot open any real CAN interface.
// The handler returns after optionally queuing independent response fixture frames.
class ReplayCan final : public ICanDevice {
public:
    using Handler = Status (*)(void*, ReplayCan&, const CanFrame&) noexcept;
    using IdleReceiveHandler = void (*)(void*, ReplayCan&) noexcept;
    explicit ReplayCan(Handler handler, void* context = nullptr) noexcept;
    bool Inject(const CanFrame& frame) noexcept;
    void SetStats(CanBusStats stats) noexcept;
    // Called only by the owning thread before waiting on an empty replay queue.
    void SetIdleReceiveHandler(IdleReceiveHandler handler, void* context = nullptr) noexcept;
    // Explicit fixture evidence for the strict field path. Never consulted by real SocketCAN.
    void SetFieldLinkInfo(SocketCanLinkInfo link) noexcept;
    const SocketCanLinkInfo& FieldLinkInfo() const noexcept { return link_; }

    const std::string& LogicalName() const noexcept override { return logical_; }
    CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
    CanCapabilities Capabilities() const override { return {}; }
    Status Open() noexcept override;
    Status Close() noexcept override;
    bool IsOpen() const noexcept override { return opened_; }
    DeviceStatus StatusOf() const override;
    Status Send(const CanFrame& frame) noexcept override;
    Result<CanFrame> Receive(int timeout_ms) override;
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return stats_; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }

private:
    std::string logical_{"im57ec20-replay"};
    Handler handler_;
    void* context_;
    IdleReceiveHandler idle_handler_ = nullptr;
    void* idle_context_ = nullptr;
    std::array<CanFrame, 64> queue_{};
    std::size_t head_ = 0, count_ = 0;
    CanBusStats stats_{};
    SocketCanLinkInfo link_{};
    bool opened_ = false;
};

// Approved native units only. Zero defaults are deliberately incomplete.
// Any actual use also needs external engineering-to-raw conversion and site approval.
struct MotionPermit {
    bool motion_authorized = false;
    bool mechanical_profile_verified = false;
    bool halt_verified = false;    // Approval specifically for the selected Quick Stop method.
    std::uint64_t expires_us = 0;  // host monotonic, same clock as Driver
    std::int32_t lower_position_raw = 0, upper_position_raw = 0;
    std::uint32_t max_single_travel_raw = 0, max_total_travel_raw = 0;
    std::uint32_t profile_velocity_raw = 0, profile_accel_raw = 0, profile_decel_raw = 0;
    std::uint32_t max_feedback_speed_raw = 0, zero_speed_tolerance_raw = 0;
    std::uint32_t target_tolerance_raw = 0, stop_max_travel_raw = 0;
    std::uint32_t stop_position_tolerance_raw = 0;
    std::uint32_t motion_timeout_ms = 0, stop_timeout_ms = 0;
};

// One independently approved, unloaded field action sequence. The caller verifies and logs the
// on-site ticket; ticket_id binds its external record and is not an authentication secret.
// The library does not infer limits, polarities or targets.
struct FieldPermit {
    static constexpr std::size_t kMaxTargets = 5;
    std::uint64_t ticket_id = 0;
    bool g5_passed = false;
    bool onsite_unloaded = false;
    bool isolated_bus_verified = false;
    bool independent_emergency_stop_verified = false;
    bool holding_protection_verified = false;
    std::optional<std::int32_t>
        approved_start_raw;  // Independently verified J1 datum; zero is valid.
    std::array<std::int32_t, kMaxTargets> targets_raw{};
    std::size_t target_count = 0;
    std::uint32_t positive_limit_mask = 0, negative_limit_mask = 0, protection_mask = 0;
    // Set each mask bit where HIGH indicates an unsafe state; other mapped bits
    // are unsafe when LOW. An explicit all-low mapping is valid if field approved.
    std::optional<std::uint32_t> unsafe_high_mask;
};

// Immutable commissioned machine profile. The owner supplies the exact current
// command target and deadline separately. These flags do not create a field ticket.
struct ProductionProfile {
    MotionPermit motion{};
    std::uint32_t positive_limit_mask = 0, negative_limit_mask = 0, protection_mask = 0;
    std::uint32_t unsafe_high_mask = 0;
};

class Driver final {
public:
    // Inert constructors. The real target must be explicitly can1, 0x16, 1 Mbit/s.
    explicit Driver(Target target, Options options = {});
    explicit Driver(SimulationTag, Options options = {});
    explicit Driver(ReplayCan& replay, Options options = {}, Clock clock = nullptr,
                    ReplayAdmission admission = ReplayAdmission::SdoFirst);
    // The ordinary Target constructor remains read-only even in field-enabled builds.
    // Without the opt-in CMake option, a real FieldSession Open rejects before I/O.
    explicit Driver(FieldSessionTag, Target target, Options options = {});
    explicit Driver(FieldSessionTag, ReplayCan& replay, Options options = {},
                    Clock clock = nullptr);
    // Borrow an already open SocketCAN lane demultiplexed to this node. The
    // lane's Stats() is cached and the probe alone performs bounded link IO.
    // Omitting the profile keeps this session read-only.
    Driver(ProductionSessionTag, ICanDevice& lane, Options options, LinkProbe probe,
           void* probe_context, std::optional<ProductionProfile> profile = {});
    static bool FieldMotionBuilt() noexcept;
    ~Driver();

    Driver(const Driver&) = delete;
    Driver& operator=(const Driver&) = delete;

    // Non-RT, single owner. Real Poll first waits passively if peer admission is
    // missing or expired. That call sends no SDO, even if a heartbeat arrives.
    // Status::Ok with Health::Missing/Stale means no fresh snapshot; keep polling.
    // Schedule Poll start-to-start <=100 ms throughout armed/active control.
    Status Open();
    Status Poll();
    Snapshot GetSnapshot() const;
    Status Arm(const MotionPermit& permit);
    // Field-only, no I/O. One accepted permit per Driver lifetime. MoveAbsolute
    // only accepts the next exact target; no step is dispatched automatically.
    Status ArmField(const MotionPermit& motion, const FieldPermit& field);
    Status MoveAbsolute(std::int32_t target_raw);
    Status BeginProductionPosition(std::int32_t target_raw, std::uint64_t deadline_us);

    // Only this call is thread safe while the Driver remains alive. It latches a
    // stop in an open motion-capable session; Close disables acceptance before
    // teardown. Poll checks the latch before each transfer. An in-flight SDO
    // cannot be replaced, and request success does not confirm even a sent frame.
    // Quiesce callers of RequestStop before destroying the Driver.
    Status RequestStop() noexcept;
    // Close performs at most one pending stop attempt and a bounded feedback check.
    // Poll until StoppedByFeedback before closing when possible; Close may return
    // with StopUnknown. Closing twice does not emit another command.
    Status Close();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace km3::im57ec20
