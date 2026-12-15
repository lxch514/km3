#pragma once

#include "km3/hal/can_device.hpp"
#include "ts5009_36b_protocol.hpp"

#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace km3::drivers::ts5009_36b {

using Clock = std::uint64_t (*)() noexcept;
enum class Role : std::uint8_t { Unassigned, Brush, Scraper };
enum class Side : std::uint8_t { Unspecified, Left, Right };
enum class Direction : std::int8_t { Negative = -1, Positive = 1 };
// No receive-ID convention is trusted by default. The verified alternatives
// require a nonempty reference to the operator's field evidence.
enum class ResponsePolicy : std::uint8_t { RejectRequestId, VerifiedSameId, VerifiedOffsetId };
// Each profile recognizes exactly one enabled/disabled pair. The alternate is
// an operator-evidenced firmware behavior, never an inferred version number.
enum class MotorStateProfile : std::uint8_t { Pdf00Enabled10Disabled, Firmware20Disabled30Enabled };
// This is a caller attestation about its owned HAL transport, not a CAN ACK or
// electrical origin proof. Unknown transports cannot opt in to identical reads.
enum class RxOriginPolicy : std::uint8_t { Unknown, NoLocalTxReception };
enum class RefreshKind : std::uint8_t { Safety, Full };
enum class AbortReason : std::uint8_t {
    None,
    Timeout,
    Transport,
    UnknownState,
    StatusFault,
    Overtemperature,
    TemperatureJump,
    Overspeed
};

struct PositionRangeMm {
    double minimum = 0;
    double maximum = 0;
};

struct NodeConfig {
    std::uint8_t node_id = 0;
    Role role = Role::Unassigned;
    Side side = Side::Unspecified;
    double reduction_ratio = 36.0;  // Configuration, not a claim about the connected motor.
    Direction direction = Direction::Positive;
    bool ratio_field_verified = false;
    bool direction_field_verified = false;
    ResponsePolicy response_policy = ResponsePolicy::RejectRequestId;
    std::string response_evidence;
    MotorStateProfile motor_state_profile = MotorStateProfile::Pdf00Enabled10Disabled;
    std::string state_profile_evidence;
    bool allow_identical_read_responses = false;
    std::string rx_origin_evidence;
    // Separate from identical-read opt-in: operator attests an exclusively owned,
    // serialized unicast bus and exactly one node reply per request (PDF p8/p9).
    // Requires a transport with no local TX reception. Default rejects brake writes.
    bool brake_ack_contract_verified = false;
    std::string brake_ack_evidence;
    // Motor-shaft raw units. Zero is strict; never exceed the task's 3600 bound.
    std::uint32_t arrival_tolerance_raw = 100;
    // Software feedback policy, not manufacturer-certified operating limits.
    // Zero stationary speed selects strict zero-speed diagnostics.
    std::uint32_t stationary_speed_dps = 20;
    std::uint32_t overspeed_instant_percent = 200;
    std::uint32_t overspeed_sustained_percent = 120;
    std::uint32_t overspeed_sustain_ms = 200;
    std::uint32_t jog_max_raw = 18000;
    std::uint32_t cumulative_max_raw = 4608000;
    std::uint32_t jog_speed_dps = 3600;
    std::optional<std::int32_t> soft_min_raw;
    std::optional<std::int32_t> soft_max_raw;
    // Physical motor coordinate: session zero does not change these limits.
    double travel_mm_per_output_rev = 113.04;
    std::optional<PositionRangeMm> bench_range_mm;
    std::chrono::milliseconds reply_timeout{200};
    std::chrono::milliseconds max_preflight_age{1000};
};

struct ControllerConfig {
    std::vector<NodeConfig> nodes;
    RxOriginPolicy rx_origin_policy = RxOriginPolicy::Unknown;
};

struct Sample {
    bool valid = false;
    std::uint64_t received_mono_us = 0;
    CanFrame raw{};
};

struct NodeSnapshot {
    std::uint8_t node_id = 0;
    Role role = Role::Unassigned;
    Side side = Side::Unspecified;
    double reduction_ratio = 0;
    Direction direction = Direction::Positive;
    bool ratio_field_verified = false;
    bool direction_field_verified = false;
    MotorStateProfile motor_state_profile = MotorStateProfile::Pdf00Enabled10Disabled;
    bool motor_state_known = false;
    bool motor_enabled = false;
    bool isolated = false;
    bool motion_active = false;
    bool managed_group_member = false;
    bool automatic_brake_pending = false;
    bool stop_requested = false;  // Internal STOP already attempted and accepted by HAL.
    bool automatic_brake_used = false;  // Sticky: shutdown must not restore an initial release.
    bool automatic_brake_confirmed = false;  // A verified managed Apply with current brake feedback.
    bool brake_tainted = false;
    bool device_fault = false;  // Valid idle status fault, not transport quarantine.
    bool mechanical_zero_attempted = false;
    bool mechanical_zero_pending = false;  // Matching ROM reply; persistence is unverified.
    ErrorCode last_error = ErrorCode::Ok;
    AbortReason abort_reason = AbortReason::None;
    bool abort_stop_sent = false;
    ErrorCode abort_stop_error = ErrorCode::Ok;
    Sample status1_sample{}, status2_sample{}, encoder_sample{}, multi_angle_sample{};
    Sample single_angle_sample{}, brake_sample{}, pid_sample{}, acceleration_sample{};
    Sample max_torque_sample{};  // 0x37 is retained raw; its layout is not verified.
    Status1 status1{};
    Status2 status2{};
    Encoder encoder{};
    std::int64_t multi_angle_raw = 0;
    std::optional<std::int64_t> session_zero_raw;
    std::optional<std::int32_t> range_min_raw, range_max_raw;
    std::optional<PositionRangeMm> range_requested_mm;
    bool RangeControlsTravel() const noexcept {
        return range_requested_mm && range_min_raw && range_max_raw;
    }
    std::uint32_t single_angle_raw = 0;
    BrakeState brake = BrakeState::Unknown;
    Pid pid{};
    std::int32_t acceleration_dps2 = 0;
    double voltage_v = 0, bus_current_a = 0, iq_a = 0;
    double motor_degrees = 0, output_degrees = 0;
    double physical_output_degrees = 0;
    double single_motor_degrees = 0, single_output_degrees = 0;
    double output_speed_dps = 0, output_rpm = 0;
    std::uint64_t cumulative_raw = 0, session_cumulative_raw = 0;
    std::int64_t motion_target_raw = 0;
    double motion_target_output_degrees = 0;
};

struct ActionResult {
    // sent means HAL Send accepted the frame, not electrical delivery or physical ACK.
    bool sent = false;
    // A matching status observation exists; this never means target reached.
    bool observation_confirmed = false;
    std::int64_t target_raw = 0;
    std::uint64_t remaining_budget_raw = 0;
    BrakeState confirmed_brake = BrakeState::Unknown;
    // Managed motion only: encoded position in the input coordinate (session
    // absolute, or relative to the fresh preflight position).
    std::optional<std::int64_t> encoded_input_raw;
};

inline constexpr std::size_t kMaxManagedGroupMembers = 4;

struct ManagedGroupTarget {
    std::uint8_t node_id = 0;
    bool absolute = false;
    double angle_degrees = 0;
    double speed_degrees_s = 0;
    std::optional<long double> unrounded_session_target_raw;
};

struct GroupBrakeMember {
    bool write_attempted = false;
    bool sent = false;
    bool observation_confirmed = false;
    BrakeState brake = BrakeState::Unknown;
};

struct GroupBrakeResult {
    ErrorCode error = ErrorCode::Ok;
    BrakeState target = BrakeState::Unknown;
    // Indexed by node_id - 1. Successful observations survive a later member error.
    std::array<GroupBrakeMember, 32> members{};
};

// BusIdentical confirms receipt of the request-shaped frame, without an offset.
enum class MechanicalZeroReplyLayout : std::uint8_t { V235, FieldVariant, BusIdentical };

struct MaintenanceResult {
    ErrorCode error = ErrorCode::Ok;
    bool write_attempted = false;
    bool sent = false;
    bool reply_confirmed = false;
    bool readback_confirmed = false;
    bool observation_confirmed = false;
    std::optional<std::uint16_t> encoder_offset;
    std::optional<std::uint8_t> fault_readback_error;
    std::optional<MechanicalZeroReplyLayout> reply_layout;
};

enum class GroupMechanicalZeroPhase { None, Range, Eligibility, Stability, Freshness, Write };

struct GroupMechanicalZeroResult {
    ErrorCode error = ErrorCode::Ok;
    std::uint8_t failed_node = 0;
    GroupMechanicalZeroPhase phase = GroupMechanicalZeroPhase::None;
    // Indexed by node_id - 1. Each matching reply is pending human repower;
    // there is no live readback of the persisted offset.
    std::array<MaintenanceResult, 32> members{};
};

// Single owner of the entire ICanDevice, including Receive. All functions are
// synchronous, potentially blocking, and forbidden on RT threads. No internal
// mutex/worker thread is provided. Reentrant calls are rejected; callers must
// still serialize calls (concurrent calls would violate the HAL contract).
class Controller final {
public:
    // Production bridge admission for single-node release, Run and A4 sends.
    // No hook runs on STOP or brake application.
    using MotionGate = bool (*)(void*, const NodeSnapshot&, const OfflineFrame&) noexcept;
    Controller(ICanDevice& bus, ControllerConfig config, Clock clock = nullptr);
    Controller(ICanDevice& bus, ControllerConfig config, Clock clock, MotionGate gate,
               void* context);
    Controller(const Controller&) = delete;
    Controller& operator=(const Controller&) = delete;
    Controller(Controller&&) = delete;
    Controller& operator=(Controller&&) = delete;
    Status Validate() const noexcept;
    // During motion only the active node (or selected group members, Safety
    // only) may be refreshed. Other observations are available from cache.
    Result<NodeSnapshot> Refresh(std::uint8_t node_id, RefreshKind kind = RefreshKind::Full);
    // Explicit monitoring slice for an idle non-member during healthy managed
    // motion. field: 0=9A, 1=9C, 2=8C10, 3=92. At most one transaction after
    // every member has supplied a new complete Safety cycle; never settles a
    // motion or writes to the observed peer. Ordinary Refresh guards stay intact.
    Result<NodeSnapshot> RefreshPeerSample(std::uint8_t node_id, std::uint8_t field);
    Result<NodeSnapshot> Snapshot(std::uint8_t node_id) const;
    // All selected nodes must have fresh idle safety evidence and lie within
    // their proposed effective limits. The operation never touches the bus.
    Status SetRangeMm(std::uint32_t node_mask, PositionRangeMm range);
    Result<ActionResult> SubmitJog(std::uint8_t node_id, std::int64_t delta_raw,
                                   std::uint32_t speed_dps, bool* range_violation = nullptr);
    // Pure input/configuration/budget validation: no CAN IO or safety refresh.
    // Relative zero is allowed here for speed editing, never for submission.
    Status ValidateOutputMotion(std::uint8_t node_id, bool absolute, double angle_degrees,
                                double speed_degrees_s, bool* range_violation = nullptr) const;
    // Managed linear validation uses geometric travel instead of jog/budget
    // limits only when this node has a user range with both effective endpoints.
    Status ValidateManagedOutputMotion(std::uint8_t node_id, bool absolute, double angle_degrees,
                                       double speed_degrees_s, long double requested_raw,
                                       bool* range_violation = nullptr) const;
    Result<ActionResult> SubmitOutputMotion(std::uint8_t node_id, bool absolute,
                                            double angle_degrees, double speed_degrees_s,
                                            bool* range_violation = nullptr);
    // Exact wire units, with verified automatic brake release and application.
    // Complete motion and STOP through further Safety refreshes of this node.
    Result<ActionResult> SubmitManagedOutputMotion(
        std::uint8_t node_id, bool absolute, double angle_degrees, double speed_degrees_s,
        std::optional<long double> unrounded_session_target_raw = std::nullopt,
        bool* range_violation = nullptr);
    // One synchronous owner stages all nodes before release and issues all
    // unicast sends without an intervening receive. This is not motor-side sync.
    Result<std::array<ActionResult, 2>>
    SubmitManagedGroupMotion(const std::array<ManagedGroupTarget, 2>& targets,
                             std::uint32_t* range_violation_mask = nullptr);
    Result<std::vector<ActionResult>>
    SubmitManagedGroupMotionMany(const std::vector<ManagedGroupTarget>& targets,
                                 std::uint32_t* range_violation_mask = nullptr);
    Status RequestManagedGroupStop(std::uint32_t node_mask, bool align_brakes = false);
    std::uint32_t ManagedGroupMask() const noexcept { return managed_group_mask_; }
    // Optional idle-peer timeouts inhibit new admission, not active safety IO.
    std::uint32_t PeerTimeoutNodeMask() const noexcept { return peer_timeout_node_mask_; }
    Result<ActionResult> RequestManagedStop(std::uint8_t node_id);
    // Absolute raw target; delta/budget are computed after the same fresh safety read.
    Result<ActionResult> SubmitAbsolute(std::uint8_t node_id, std::int64_t target_raw,
                                        std::uint32_t speed_dps, bool* range_violation = nullptr);
    // A caller with a separate physical coordinate supplies an absolute wire
    // target and the calibrated travel bound. Requires the production gate
    // and an already released brake. No bench zero or bench range is installed.
    Result<ActionResult> SubmitExternalMotion(std::uint8_t node_id, std::int32_t target_raw,
                                              std::uint32_t speed_dps,
                                              std::uint32_t max_travel_raw);
    Result<ActionResult> Run(std::uint8_t node_id);
    // Under the explicit single-reply/origin contract, consume the write ACK,
    // then request an independent 8C10 read. Only matching readback clears taint.
    // ACK alone never establishes brake state. Any uncertainty isolates the node.
    // The protocol has no sequence number: duplicates/external injection outside
    // this contract cannot in general be distinguished from a genuine response.
    Result<ActionResult> SetBrake(std::uint8_t node_id, BrakeState state);
    // Choose the opposite of the valid brake state from this action's own Safety cycle.
    Result<ActionResult> ToggleBrake(std::uint8_t node_id);
    // Stage an independent Safety observation for every selected node before
    // writes. Prefer Apply unless every selected brake is already applied.
    GroupBrakeResult ToggleGroupBrake(std::uint32_t node_mask);
    MaintenanceResult ClearFault(std::uint8_t node_id, bool confirmed);
    MaintenanceResult SetMechanicalZero(std::uint8_t node_id, bool confirmed);
    // Read all selected nodes before issuing any ROM writes. Writes are
    // sequential and cannot be rolled back; stop at the first uncertain result.
    GroupMechanicalZeroResult SetGroupMechanicalZero(std::uint32_t node_mask, bool confirmed);
    MaintenanceResult SetSessionZero(std::uint8_t node_id);
    // Independent 0x81 Send, one per node (any active group member stops the
    // group). Works after isolation; no pre-read, retry or reply wait.
    Result<ActionResult> RequestStop(std::uint8_t node_id);

private:
    struct NodeState {
        NodeSnapshot snapshot{};
        bool present = false;
        bool stop_requested = false;
        bool group_stop_ready = false;
        bool group_stop_sampling = false;
        std::uint64_t stop_pair_speed_us = 0, stop_pair_position_us = 0;
        // Distinguishes a broken monotonic epoch from a missing node reply.
        bool transaction_clock_invalid = false;
        std::optional<std::uint64_t> release_deadline_us;
        std::uint64_t managed_travel_time_us = 0;
        bool managed_arrival_timed_out = false;
        std::optional<int> baseline_temperature;
        std::uint32_t motion_speed_dps = 0;
        // Candidate from a completed post-command Safety cycle. A second fresh
        // cycle must stay within configured speed/position tolerances to settle.
        std::optional<std::int64_t> settled_position;
        std::uint64_t motion_started_us = 0, settled_sample_us = 0, settled_status2_us = 0;
        // Advanced only by Accept(Status2), including A4 ACK, never cached reads.
        std::optional<std::uint64_t> overspeed_started_us;
        bool overspeed_detected = false;
        std::optional<OfflineFrame> group_a4_request;  // Recognize a duplicate during monitoring.
        struct RangeObservation {
            std::int64_t position_raw = 0;
            std::uint64_t speed_us = 0, position_us = 0;
        };
        std::array<RangeObservation, 2> range_observations{};
    };

    Status ValidateMotion(std::uint8_t node_id, bool absolute, double angle_degrees,
                          double speed_degrees_s, bool managed,
                          std::optional<long double> requested_raw, bool* range_violation) const;
    Status ConvertOutputMotion(std::uint8_t node_id, bool absolute, double angle_degrees,
                               double speed_degrees_s, std::int64_t& raw, std::uint32_t& speed,
                               bool managed, bool* range_violation) const;
    Result<ActionResult>
    SubmitMotion(std::uint8_t node_id, bool absolute, std::int64_t raw, std::uint32_t speed,
                 bool managed = false,
                 std::optional<long double> unrounded_session_target_raw = std::nullopt,
                 bool* range_violation = nullptr, std::uint32_t external_travel_raw = 0);
    Status CheckMotionRange(const NodeSnapshot& state, bool absolute, std::int64_t raw,
                            bool* range_violation, bool allow_inward_recovery = false) const;
    Status RangedLinearTarget(const NodeSnapshot& state, bool absolute, std::int64_t raw,
                              std::optional<long double> requested_raw, bool allow_uncached,
                              std::int64_t origin, std::int64_t& target) const;
    Status PlanMotion(const NodeState& node, bool absolute, std::int64_t raw, std::int64_t& target,
                      std::uint64_t& amount, bool range_controls_travel,
                      bool* range_violation) const;
    Status ObserveRelease(NodeState& node, std::int64_t release_origin);
    Status StartManagedStop(NodeState& node);
    Status StopGroup(std::uint32_t mask, bool abort) noexcept;
    void AbortGroup(NodeState& failed, ErrorCode error, AbortReason reason,
                    std::uint32_t uncertain_mask = 0) noexcept;
    void FinishGroupIfHeld() noexcept;
    Status CheckGroupDeadlines() noexcept;
    void EndGroupStopAlignment() noexcept;
    bool GroupStopReady(const NodeState& node, std::uint64_t now) const;
    Status FollowGroupStopAlignment();
    Status WriteBrake(NodeState& node, BrakeState state, MaintenanceResult* write = nullptr);
    bool BrakeContract(const NodeState& node) const noexcept;
    bool SafetyCycleFresh(const NodeState& node, std::uint64_t now) const;
    bool ObserveSettlement(NodeState& node, bool candidate, std::uint64_t now);
    Result<ActionResult> ChangeBrake(std::uint8_t node_id, BrakeState state, bool toggle);
    NodeState* Find(std::uint8_t node_id) noexcept;
    const NodeState* Find(std::uint8_t node_id) const noexcept;
    const NodeConfig& Config(std::uint8_t node_id) const noexcept;
    Codec MakeCodec(std::uint8_t node_id) const;
    Status RefreshInternal(NodeState& node, RefreshKind kind);
    Result<CanFrame> Transact(NodeState& node, const OfflineFrame& request,
                              MaintenanceResult* maintenance = nullptr);
    Status ReadOne(NodeState& node, ReadKind kind);
    Status Accept(NodeState& node, const CanFrame& response, ReadKind kind);
    bool ResponseHeaderMatches(const CanFrame& frame, const OfflineFrame& request,
                               const NodeConfig& config) const;
    bool ResponseValid(const CanFrame& frame, const OfflineFrame& request,
                       const NodeConfig& config) const;
    Status ObservedSafety(const NodeState& node, bool need_running, bool need_brake) const;
    AbortReason Hazard(const NodeState& node, bool ignore_status_fault = false) const;
    void ObserveSpeed(NodeState& node, std::uint64_t received_us);
    bool AnyMotionActive() const noexcept;
    bool AnyDeviceFault() const noexcept;
    bool AdmissionBlocked() const noexcept;
    Status ObserveStable(NodeState& node, bool require_applied_brake,
                         bool allow_status_fault = false, std::uint64_t* oldest_sample_us = nullptr);
    MaintenanceResult WriteMechanicalZero(NodeState& node);
    void UpdateUnits(NodeState& node);
    void Isolate(NodeState& node, ErrorCode error, AbortReason reason) noexcept;
    void AbortMotion(NodeState& node, ErrorCode error, AbortReason reason) noexcept;
    Status SendStop(NodeState& node) noexcept;
    bool MotionAllowed(const NodeState& node, const OfflineFrame& frame) const noexcept;
    ActionResult Action(const NodeState& node, bool observation) const;

    ICanDevice& bus_;
    ControllerConfig config_;
    Clock clock_;
    MotionGate motion_gate_ = nullptr;
    void* gate_context_ = nullptr;
    std::array<NodeState, 32> nodes_{};
    std::uint64_t session_cumulative_raw_ = 0;
    std::uint32_t managed_group_mask_ = 0;
    bool group_aborted_ = false;
    bool group_stop_alignment_ = false;
    bool group_stop_alignment_used_ = false;
    std::optional<std::uint64_t> group_stop_hold_deadline_us_;
    std::uint64_t group_stop_alignment_clock_us_ = 0;
    std::uint32_t peer_timeout_node_mask_ = 0;
    std::array<std::uint64_t, 32> peer_consumed_cycle_us_{};
    bool busy_ = false;
};

}  // namespace km3::drivers::ts5009_36b
