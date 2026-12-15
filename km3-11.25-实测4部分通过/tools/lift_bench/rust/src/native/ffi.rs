// Generated from frozen device/tools/lift_bench C headers. Do not hand-edit layouts.
#![allow(non_camel_case_types, dead_code, unused_mut)]
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftConfig {
    pub size: u32,
    pub abi_version: u32,
    pub mock: u32,
    pub node_a: u32,
    pub joint_b: u32,
    pub device_type: u32,
    pub channel_a: u32,
    pub channel_b: u32,
    pub mm_per_rev: f64,
    pub min_mm: f64,
    pub max_mm: f64,
    pub min_deg: f64,
    pub max_deg: f64,
    pub kp: f64,
    pub kd: f64,
    pub max_speed_rad_s: f64,
    pub torque_limit_nm: f64,
    pub serial: [std::ffi::c_char; 64],
    pub log_dir: [std::ffi::c_char; 512],
    pub helper_path: [std::ffi::c_char; 512],
    pub ownership_directory: [std::ffi::c_char; 512],
}
impl Default for Km3LiftConfig {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 2;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftSnapshot {
    pub size: u32,
    pub online: u32,
    pub enabled: u32,
    pub moving: u32,
    pub fresh: u32,
    pub fault: u32,
    pub alarm: u32,
    pub busy: u32,
    pub review_ready: u32,
    pub error: i32,
    pub feedback_us: u64,
    pub commands_completed: u64,
    pub tx_count: u64,
    pub rx_count: u64,
    pub max_tx_gap_us: u64,
    pub position: f64,
    pub velocity: f64,
    pub review_target: f64,
    pub review_motor_units: f64,
    pub review_speed: f64,
    pub review_input_speed: f64,
    pub review_seconds: f64,
    pub serial: [std::ffi::c_char; 64],
}
impl Default for Km3LiftSnapshot {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftNativePositionState {
    pub size: u32,
    pub abi_version: u32,
    pub applicable: u32,
    pub valid: u32,
    pub arrival_timeout_us: u64,
    pub kp: f64,
    pub kd: f64,
    pub feedforward_nm: f64,
    pub torque_limit_nm: f64,
    pub requested_target_deg: f64,
    pub quantized_final_deg: f64,
    pub predicted_nm: f64,
    pub target_sent: u32,
    pub arrival_observed: u32,
    pub rejection_reason: u32,
    pub reserved: u32,
    pub arrival_deadline_us: u64,
}
impl Default for Km3LiftNativePositionState {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftFaultStatus {
    pub size: u32,
    pub abi_version: u32,
    pub valid: u32,
    pub fresh: u32,
    pub device_fault: u32,
    pub warning: u32,
    pub active_alarm: u32,
    pub motion_blocked: u32,
    pub transport_quarantined: u32,
    pub statusword: u32,
    pub error_register: u32,
    pub last_device_error: u32,
    pub fault_bits: u32,
    pub feedback_us: u64,
}
impl Default for Km3LiftFaultStatus {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftProfileConfig {
    pub size: u32,
    pub abi_version: u32,
    pub acceleration_mm_s2: f64,
    pub deceleration_mm_s2: f64,
    pub profile_type: u32,
    pub reserved: u32,
}
impl Default for Km3LiftProfileConfig {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftProfileState {
    pub size: u32,
    pub abi_version: u32,
    pub source: u32,
    pub profile_type: u32,
    pub acceleration_mm_s2: f64,
    pub deceleration_mm_s2: f64,
    pub acceleration_units_s2: u32,
    pub deceleration_units_s2: u32,
    pub calibration_valid: u32,
    pub reserved: u32,
    pub generation: u64,
}
impl Default for Km3LiftProfileState {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftProfileReview {
    pub size: u32,
    pub abi_version: u32,
    pub ready: u32,
    pub profile_type: u32,
    pub token: u64,
    pub acceleration_mm_s2: f64,
    pub deceleration_mm_s2: f64,
    pub acceleration_units_s2: u32,
    pub deceleration_units_s2: u32,
}
impl Default for Km3LiftProfileReview {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftNodeIdRequest {
    pub size: u32,
    pub abi_version: u32,
    pub old_id: u32,
    pub new_id: u32,
    pub confirmations: u32,
    pub single_motor_confirmed: u32,
    pub reserved: [u32; 2],
}
impl Default for Km3LiftNodeIdRequest {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftNodeIdOperation {
    pub size: u32,
    pub abi_version: u32,
    pub applicable: u32,
    pub active: u32,
    pub stage: u32,
    pub phase: u32,
    pub error: i32,
    pub old_id: u32,
    pub new_id: u32,
    pub id_write_attempted: u32,
    pub id_write_ack: u32,
    pub id_readback_confirmed: u32,
    pub save_attempted: u32,
    pub save_ack: u32,
    pub save_readback_value: u32,
    pub controls_frozen: u32,
    pub reboot_required: u32,
    pub reboot_verified: u32,
    pub save_readback_valid: u32,
    pub reserved: u32,
    pub operation_seq: u64,
    pub started_us: u64,
    pub completed_us: u64,
}
impl Default for Km3LiftNodeIdOperation {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftTrajectoryLimitState {
    pub size: u32,
    pub abi_version: u32,
    pub axis: u32,
    pub applicable: u32,
    pub trajectory_torque_limited: u32,
    pub reserved: u32,
    pub torque_limit_count: u64,
    pub last_limit_mono_us: u64,
    pub requested_predicted_nm: f64,
    pub applied_predicted_nm: f64,
}
impl Default for Km3LiftTrajectoryLimitState {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftDiagnostics {
    pub size: u32,
    pub abi_version: u32,
    pub axis: u32,
    pub applicable: u32,
    pub special_reply_policy: u32,
    pub phase: u32,
    pub special_command: u32,
    pub special_phase: u32,
    pub capture_disable_phase: u32,
    pub observation_source: u32,
    pub special_observation_source: u32,
    pub pending_msgid: u32,
    pub special_observation_msgid: u32,
    pub disable_admitted: u32,
    pub sample_seq: u64,
    pub feedback_mono_us: u64,
    pub tx_count: u64,
    pub unmatched_count: u64,
    pub matched_reply_count: u64,
    pub matched_reply_mono_us: u64,
    pub special_observation_count: u64,
    pub special_observation_mono_us: u64,
}
impl Default for Km3LiftDiagnostics {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMotionState {
    pub size: u32,
    pub abi_version: u32,
    pub axis: u32,
    pub applicable: u32,
    pub trajectory_active: u32,
    pub feedback_motion: u32,
    pub stationary_observed: u32,
    pub feedback_near_zero: u32,
    pub stable_samples: u32,
    pub host_action_active: u32,
    pub disabled_exit_observed: u32,
    pub resource_release_eligible: u32,
    pub resources_closed: u32,
    pub resource_release_unknown: u32,
    pub stable_since_us: u64,
    pub stable_last_us: u64,
    pub stable_window_us: u64,
    pub disabled_exit_mono_us: u64,
    pub disabled_exit_expires_us: u64,
}
impl Default for Km3LiftMotionState {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftZeroOperation {
    pub size: u32,
    pub abi_version: u32,
    pub axis: u32,
    pub applicable: u32,
    pub active: u32,
    pub stage: u32,
    pub phase: u32,
    pub error: i32,
    pub used_capture: u32,
    pub fd_admitted: u32,
    pub fd_phase: u32,
    pub fd_msgid: u32,
    pub ef_admitted: u32,
    pub ef_phase: u32,
    pub ef_msgid: u32,
    pub zero_readback_confirmed: u32,
    pub persistence_verified: u32,
    pub reserved: u32,
    pub operation_seq: u64,
    pub started_us: u64,
    pub completed_us: u64,
    pub fd_mono_us: u64,
    pub ef_mono_us: u64,
}
impl Default for Km3LiftZeroOperation {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftDiscoveryConfig {
    pub size: u32,
    pub abi_version: u32,
    pub transport: Km3LiftConfig,
    pub preferred_node_a: u32,
    pub node_timeout_ms: u32,
    pub passive_ms: u32,
    pub probe_ms: u32,
    pub mock_scenario: u32,
}
impl Default for Km3LiftDiscoveryConfig {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftDiscoveryNode {
    pub node_id: u32,
    pub state: u32,
    pub device_type: u32,
    pub abort_code: u32,
    pub raw: [u8; 8],
}
impl Default for Km3LiftDiscoveryNode {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftDiscoveryJoint {
    pub joint_id: u32,
    pub observed: u32,
    pub source: u32,
    pub disable_confirmed: u32,
    pub msgid: u32,
    pub status: u32,
    pub raw: [u8; 12],
}
impl Default for Km3LiftDiscoveryJoint {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftDiscoverySnapshot {
    pub size: u32,
    pub abi_version: u32,
    pub phase: u32,
    pub error: i32,
    pub a_complete: u32,
    pub b_complete: u32,
    pub resources_closed: u32,
    pub active_node_a: u32,
    pub a_candidates: u32,
    pub b_candidates: u32,
    pub probe_sent: u32,
    pub probe_msgid: u32,
    pub elapsed_ms: u64,
    pub tx_a: u64,
    pub tx_b: u64,
    pub rx_a: u64,
    pub rx_b: u64,
    pub nodes: [Km3LiftDiscoveryNode; 127],
    pub joints: [Km3LiftDiscoveryJoint; 6],
}
impl Default for Km3LiftDiscoverySnapshot {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiMemberConfig {
    pub id: u32,
    pub reserved: u32,
    pub scale: f64,
    pub minimum: f64,
    pub maximum: f64,
}
impl Default for Km3LiftMultiMemberConfig {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiConfig {
    pub size: u32,
    pub abi_version: u32,
    pub a_count: u32,
    pub b_count: u32,
    pub powered_b_mask: u32,
    pub reserved: u32,
    pub transport: Km3LiftConfig,
    pub a: [Km3LiftMultiMemberConfig; 8],
    pub b: [Km3LiftMultiMemberConfig; 6],
}
impl Default for Km3LiftMultiConfig {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiTarget {
    pub id: u32,
    pub relative: u32,
    pub value: f64,
    pub speed: f64,
}
impl Default for Km3LiftMultiTarget {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiReviewRequest {
    pub size: u32,
    pub abi_version: u32,
    pub model: u32,
    pub count: u32,
    pub ticket: u64,
    pub targets: [Km3LiftMultiTarget; 8],
}
impl Default for Km3LiftMultiReviewRequest {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiMemberSnapshot {
    pub size: u32,
    pub abi_version: u32,
    pub model: u32,
    pub id: u32,
    pub phase: u32,
    pub admitted: u32,
    pub start_observed: u32,
    pub transport_uncertain: u32,
    pub first_start_tx_us: u64,
    pub state: Km3LiftSnapshot,
    pub diagnostics: Km3LiftDiagnostics,
    pub motion: Km3LiftMotionState,
    pub zero_operation: Km3LiftZeroOperation,
}
impl Default for Km3LiftMultiMemberSnapshot {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiGroupSnapshot {
    pub size: u32,
    pub abi_version: u32,
    pub model: u32,
    pub member_count: u32,
    pub review_ready: u32,
    pub selected_count: u32,
    pub execute_active: u32,
    pub resources_closed: u32,
    pub error: i32,
    pub working_set_invalid: u32,
    pub reserved: [u32; 2],
    pub review_ticket: u64,
    pub completed_ticket: u64,
    pub first_start_tx_us: u64,
    pub last_start_tx_us: u64,
    pub start_send_skew_us: u64,
    pub max_feedback_age_us: u64,
}
impl Default for Km3LiftMultiGroupSnapshot {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiEffectiveConfig {
    pub size: u32,
    pub abi_version: u32,
    pub model: u32,
    pub id: u32,
    pub scale: f64,
    pub minimum: f64,
    pub maximum: f64,
    pub motion_timed_out: u32,
    pub motion_stop_error: i32,
}
impl Default for Km3LiftMultiEffectiveConfig {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiMemberExecution {
    pub size: u32,
    pub abi_version: u32,
    pub model: u32,
    pub id: u32,
    pub ticket: u64,
    pub phase: u32,
    pub result: i32,
    pub group_error: i32,
    pub cause: u32,
    pub trigger_id: u32,
    pub stop_attempted: u32,
    pub stop_result: i32,
    pub reserved: u32,
    pub completed_us: u64,
}
impl Default for Km3LiftMultiMemberExecution {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiCloseStatus {
    pub size: u32,
    pub abi_version: u32,
    pub closing: u32,
    pub cleanup_active: u32,
    pub resources_closed: u32,
    pub release_unknown: u32,
    pub result: i32,
    pub guard: u32,
    pub model: u32,
    pub id: u32,
}
impl Default for Km3LiftMultiCloseStatus {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiInitialMember {
    pub model: u32,
    pub id: u32,
    pub acceleration_mm_s2: f64,
    pub deceleration_mm_s2: f64,
    pub kp: f64,
    pub kd: f64,
    pub torque_limit_nm: f64,
}
impl Default for Km3LiftMultiInitialMember {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftMultiInitialOptions {
    pub size: u32,
    pub abi_version: u32,
    pub count: u32,
    pub reserved: u32,
    pub members: [Km3LiftMultiInitialMember; 8 + 6],
}
impl Default for Km3LiftMultiInitialOptions {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftP65Tuning {
    pub size: u32,
    pub abi_version: u32,
    pub kp: f64,
    pub kd: f64,
    pub torque_limit_nm: f64,
}
impl Default for Km3LiftP65Tuning {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftP65TuningState {
    pub size: u32,
    pub abi_version: u32,
    pub kp: f64,
    pub kd: f64,
    pub torque_limit_nm: f64,
    pub effective_kp: f64,
    pub effective_kd: f64,
    pub completion: u64,
    pub result: i32,
    pub pending: u32,
}
impl Default for Km3LiftP65TuningState {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftBDebugPolicy {
    pub size: u32,
    pub abi_version: u32,
    pub b_debug: u32,
    pub reserved: u32,
}
impl Default for Km3LiftBDebugPolicy {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftBDebugPolicyState {
    pub size: u32,
    pub abi_version: u32,
    pub software_position_limits_enabled: u32,
    pub host_torque_limit_enabled: u32,
}
impl Default for Km3LiftBDebugPolicyState {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftBMotionModeMember {
    pub id: u32,
    pub mode: u32,
    pub speed_deg_s: f64,
    pub max_step_deg: f64,
}
impl Default for Km3LiftBMotionModeMember {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftBMotionModeRequest {
    pub size: u32,
    pub abi_version: u32,
    pub count: u32,
    pub reserved: u32,
    pub members: [Km3LiftBMotionModeMember; 6],
}
impl Default for Km3LiftBMotionModeRequest {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Km3LiftBMotionModeState {
    pub size: u32,
    pub abi_version: u32,
    pub mode: u32,
    pub pending: u32,
    pub result: i32,
    pub reserved: u32,
    pub generation: u64,
    pub completion: u64,
    pub speed_deg_s: f64,
    pub max_step_deg: f64,
    pub reference_deg: f64,
    pub final_goal_deg: f64,
    pub reference_sent: u32,
    pub reference_complete: u32,
    pub arrival_observed: u32,
    pub reserved2: u32,
    pub arrival_deadline_us: u64,
    pub final_reference_tx_us: u64,
}
impl Default for Km3LiftBMotionModeState {
    fn default() -> Self {
        let mut v: Self = unsafe { std::mem::zeroed() };
        v.size = std::mem::size_of::<Self>() as u32;
        v.abi_version = 1;
        v
    }
}
pub struct Api {
    pub km3_lift_bench_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_bench_native_position_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_bench_create_native_position:
        unsafe extern "C" fn(*const Km3LiftConfig, u32) -> *mut std::ffi::c_void,
    pub km3_lift_bench_native_position:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftNativePositionState) -> i32,
    pub km3_lift_bench_fault_status_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_bench_fault_status:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftFaultStatus) -> i32,
    pub km3_lift_bench_linear_speed_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_bench_profile_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_bench_set_profile:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *const Km3LiftProfileConfig) -> i32,
    pub km3_lift_bench_profile:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftProfileState) -> i32,
    pub km3_lift_bench_profile_review:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftProfileReview) -> i32,
    pub km3_lift_bench_node_id_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_bench_configure_node_id:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *const Km3LiftNodeIdRequest) -> i32,
    pub km3_lift_bench_node_id_operation:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftNodeIdOperation) -> i32,
    pub km3_lift_bench_trajectory_limit_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_bench_trajectory_limit:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftTrajectoryLimitState) -> i32,
    pub km3_lift_bench_create: unsafe extern "C" fn(*const Km3LiftConfig) -> *mut std::ffi::c_void,
    pub km3_lift_bench_request:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, f64, f64, u32) -> i32,
    pub km3_lift_bench_request_linear_mm_s:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, f64, f64, u32) -> i32,
    pub km3_lift_bench_execute_both: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_bench_invalidate_review: unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32,
    pub km3_lift_bench_stop_all: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_bench_snapshot:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftSnapshot) -> i32,
    pub km3_lift_bench_diagnostics:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftDiagnostics) -> i32,
    pub km3_lift_bench_motion_state:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftMotionState) -> i32,
    pub km3_lift_bench_zero_operation:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftZeroOperation) -> i32,
    pub km3_lift_bench_release_unknown: unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32,
    pub km3_lift_bench_action_result:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut u64, *mut i32) -> i32,
    pub km3_lift_bench_close: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_bench_destroy: unsafe extern "C" fn(*mut std::ffi::c_void) -> (),
    pub km3_lift_discovery_create:
        unsafe extern "C" fn(*const Km3LiftDiscoveryConfig) -> *mut std::ffi::c_void,
    pub km3_lift_discovery_create_auto_fd:
        unsafe extern "C" fn(*const Km3LiftDiscoveryConfig) -> *mut std::ffi::c_void,
    pub km3_lift_discovery_poll:
        unsafe extern "C" fn(*mut std::ffi::c_void, *mut Km3LiftDiscoverySnapshot) -> i32,
    pub km3_lift_discovery_confirm_p65: unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32,
    pub km3_lift_discovery_cancel: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_discovery_close: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_discovery_destroy: unsafe extern "C" fn(*mut std::ffi::c_void) -> (),
    pub km3_lift_multi_member_execution: unsafe extern "C" fn(
        *mut std::ffi::c_void,
        u32,
        u32,
        *mut Km3LiftMultiMemberExecution,
    ) -> i32,
    pub km3_lift_multi_close_status:
        unsafe extern "C" fn(*mut std::ffi::c_void, *mut Km3LiftMultiCloseStatus) -> i32,
    pub km3_lift_multi_create_native_position_with_initial:
        unsafe extern "C" fn(
            *const Km3LiftMultiConfig,
            u32,
            *const Km3LiftMultiInitialOptions,
        ) -> *mut std::ffi::c_void,
    pub km3_lift_multi_create_from_discovery_native_position_with_initial:
        unsafe extern "C" fn(
            *const Km3LiftMultiConfig,
            u32,
            *mut std::ffi::c_void,
            *const Km3LiftMultiInitialOptions,
        ) -> *mut std::ffi::c_void,
    pub km3_lift_multi_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_multi_create:
        unsafe extern "C" fn(*const Km3LiftMultiConfig) -> *mut std::ffi::c_void,
    pub km3_lift_multi_create_native_position:
        unsafe extern "C" fn(*const Km3LiftMultiConfig, u32) -> *mut std::ffi::c_void,
    pub km3_lift_multi_native_position: unsafe extern "C" fn(
        *mut std::ffi::c_void,
        u32,
        u32,
        *mut Km3LiftNativePositionState,
    ) -> i32,
    pub km3_lift_multi_request:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, u32, f64, f64, u32) -> i32,
    pub km3_lift_multi_set_range:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, f64, f64) -> i32,
    pub km3_lift_multi_effective_config: unsafe extern "C" fn(
        *mut std::ffi::c_void,
        u32,
        u32,
        *mut Km3LiftMultiEffectiveConfig,
    ) -> i32,
    pub km3_lift_multi_set_profile:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *const Km3LiftProfileConfig) -> i32,
    pub km3_lift_multi_profile:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftProfileState) -> i32,
    pub km3_lift_multi_profile_review:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftProfileReview) -> i32,
    pub km3_lift_multi_configure_node_id:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *const Km3LiftNodeIdRequest) -> i32,
    pub km3_lift_multi_node_id_operation:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftNodeIdOperation) -> i32,
    pub km3_lift_multi_trajectory_limit: unsafe extern "C" fn(
        *mut std::ffi::c_void,
        u32,
        u32,
        *mut Km3LiftTrajectoryLimitState,
    ) -> i32,
    pub km3_lift_multi_action_result:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, u32, *mut u64, *mut i32) -> i32,
    pub km3_lift_multi_review:
        unsafe extern "C" fn(*mut std::ffi::c_void, *const Km3LiftMultiReviewRequest) -> i32,
    pub km3_lift_multi_review_linear_mm_s:
        unsafe extern "C" fn(*mut std::ffi::c_void, *const Km3LiftMultiReviewRequest) -> i32,
    pub km3_lift_multi_execute: unsafe extern "C" fn(*mut std::ffi::c_void, u32, u64) -> i32,
    pub km3_lift_multi_invalidate: unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32,
    pub km3_lift_multi_stop_all: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_multi_acquire_p65_disabled:
        unsafe extern "C" fn(*mut std::ffi::c_void, u64, u32) -> i32,
    pub km3_lift_multi_member_snapshot: unsafe extern "C" fn(
        *mut std::ffi::c_void,
        u32,
        u32,
        *mut Km3LiftMultiMemberSnapshot,
    ) -> i32,
    pub km3_lift_multi_fault_status:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftFaultStatus) -> i32,
    pub km3_lift_multi_group_snapshot:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftMultiGroupSnapshot) -> i32,
    pub km3_lift_multi_close: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_multi_release_unknown: unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32,
    pub km3_lift_multi_destroy: unsafe extern "C" fn(*mut std::ffi::c_void) -> (),
    pub km3_lift_multi_set_p65_tuning:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *const Km3LiftP65Tuning) -> i32,
    pub km3_lift_multi_p65_tuning:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftP65TuningState) -> i32,
    pub km3_lift_b_debug_policy_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_multi_create_with_b_debug_policy: unsafe extern "C" fn(
        *const Km3LiftMultiConfig,
        u32,
        *mut std::ffi::c_void,
        *const Km3LiftMultiInitialOptions,
        *const Km3LiftBDebugPolicy,
    )
        -> *mut std::ffi::c_void,
    pub km3_lift_multi_b_debug_policy:
        unsafe extern "C" fn(*mut std::ffi::c_void, *mut Km3LiftBDebugPolicyState) -> i32,
    pub km3_lift_b_motion_mode_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_multi_set_b_motion_mode:
        unsafe extern "C" fn(*mut std::ffi::c_void, *const Km3LiftBMotionModeRequest) -> i32,
    pub km3_lift_multi_b_motion_mode:
        unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftBMotionModeState) -> i32,
    pub km3_lift_transport_handoff_abi_version: unsafe extern "C" fn() -> u32,
    pub km3_lift_discovery_create_handoff:
        unsafe extern "C" fn(*const Km3LiftDiscoveryConfig) -> *mut std::ffi::c_void,
    pub km3_lift_discovery_handoff_ready: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_discovery_restart: unsafe extern "C" fn(*mut std::ffi::c_void) -> i32,
    pub km3_lift_multi_create_from_discovery_native_position:
        unsafe extern "C" fn(
            *const Km3LiftMultiConfig,
            u32,
            *mut std::ffi::c_void,
        ) -> *mut std::ffi::c_void,
    pub km3_lift_bench_create_from_discovery_native_position:
        unsafe extern "C" fn(
            *const Km3LiftConfig,
            u32,
            *mut std::ffi::c_void,
        ) -> *mut std::ffi::c_void,
}
impl Api {
    pub unsafe fn load(lib: &libloading::Library) -> Result<Self, String> {
        Ok(Self {
km3_lift_bench_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_bench_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_abi_version: {e}"))?,
km3_lift_bench_native_position_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_bench_native_position_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_native_position_abi_version: {e}"))?,
km3_lift_bench_create_native_position: *lib.get::<unsafe extern "C" fn(*const Km3LiftConfig, u32) -> *mut std::ffi::c_void>(b"km3_lift_bench_create_native_position\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_create_native_position: {e}"))?,
km3_lift_bench_native_position: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftNativePositionState) -> i32>(b"km3_lift_bench_native_position\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_native_position: {e}"))?,
km3_lift_bench_fault_status_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_bench_fault_status_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_fault_status_abi_version: {e}"))?,
km3_lift_bench_fault_status: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftFaultStatus) -> i32>(b"km3_lift_bench_fault_status\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_fault_status: {e}"))?,
km3_lift_bench_linear_speed_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_bench_linear_speed_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_linear_speed_abi_version: {e}"))?,
km3_lift_bench_profile_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_bench_profile_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_profile_abi_version: {e}"))?,
km3_lift_bench_set_profile: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *const Km3LiftProfileConfig) -> i32>(b"km3_lift_bench_set_profile\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_set_profile: {e}"))?,
km3_lift_bench_profile: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftProfileState) -> i32>(b"km3_lift_bench_profile\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_profile: {e}"))?,
km3_lift_bench_profile_review: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftProfileReview) -> i32>(b"km3_lift_bench_profile_review\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_profile_review: {e}"))?,
km3_lift_bench_node_id_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_bench_node_id_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_node_id_abi_version: {e}"))?,
km3_lift_bench_configure_node_id: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *const Km3LiftNodeIdRequest) -> i32>(b"km3_lift_bench_configure_node_id\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_configure_node_id: {e}"))?,
km3_lift_bench_node_id_operation: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftNodeIdOperation) -> i32>(b"km3_lift_bench_node_id_operation\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_node_id_operation: {e}"))?,
km3_lift_bench_trajectory_limit_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_bench_trajectory_limit_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_trajectory_limit_abi_version: {e}"))?,
km3_lift_bench_trajectory_limit: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftTrajectoryLimitState) -> i32>(b"km3_lift_bench_trajectory_limit\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_trajectory_limit: {e}"))?,
km3_lift_bench_create: *lib.get::<unsafe extern "C" fn(*const Km3LiftConfig) -> *mut std::ffi::c_void>(b"km3_lift_bench_create\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_create: {e}"))?,
km3_lift_bench_request: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, f64, f64, u32) -> i32>(b"km3_lift_bench_request\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_request: {e}"))?,
km3_lift_bench_request_linear_mm_s: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, f64, f64, u32) -> i32>(b"km3_lift_bench_request_linear_mm_s\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_request_linear_mm_s: {e}"))?,
km3_lift_bench_execute_both: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_bench_execute_both\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_execute_both: {e}"))?,
km3_lift_bench_invalidate_review: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32>(b"km3_lift_bench_invalidate_review\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_invalidate_review: {e}"))?,
km3_lift_bench_stop_all: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_bench_stop_all\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_stop_all: {e}"))?,
km3_lift_bench_snapshot: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftSnapshot) -> i32>(b"km3_lift_bench_snapshot\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_snapshot: {e}"))?,
km3_lift_bench_diagnostics: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftDiagnostics) -> i32>(b"km3_lift_bench_diagnostics\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_diagnostics: {e}"))?,
km3_lift_bench_motion_state: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftMotionState) -> i32>(b"km3_lift_bench_motion_state\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_motion_state: {e}"))?,
km3_lift_bench_zero_operation: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftZeroOperation) -> i32>(b"km3_lift_bench_zero_operation\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_zero_operation: {e}"))?,
km3_lift_bench_release_unknown: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32>(b"km3_lift_bench_release_unknown\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_release_unknown: {e}"))?,
km3_lift_bench_action_result: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut u64, *mut i32) -> i32>(b"km3_lift_bench_action_result\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_action_result: {e}"))?,
km3_lift_bench_close: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_bench_close\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_close: {e}"))?,
km3_lift_bench_destroy: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> ()>(b"km3_lift_bench_destroy\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_destroy: {e}"))?,
km3_lift_discovery_create: *lib.get::<unsafe extern "C" fn(*const Km3LiftDiscoveryConfig) -> *mut std::ffi::c_void>(b"km3_lift_discovery_create\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_create: {e}"))?,
km3_lift_discovery_create_auto_fd: *lib.get::<unsafe extern "C" fn(*const Km3LiftDiscoveryConfig) -> *mut std::ffi::c_void>(b"km3_lift_discovery_create_auto_fd\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_create_auto_fd: {e}"))?,
km3_lift_discovery_poll: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, *mut Km3LiftDiscoverySnapshot) -> i32>(b"km3_lift_discovery_poll\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_poll: {e}"))?,
km3_lift_discovery_confirm_p65: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32>(b"km3_lift_discovery_confirm_p65\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_confirm_p65: {e}"))?,
km3_lift_discovery_cancel: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_discovery_cancel\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_cancel: {e}"))?,
km3_lift_discovery_close: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_discovery_close\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_close: {e}"))?,
km3_lift_discovery_destroy: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> ()>(b"km3_lift_discovery_destroy\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_destroy: {e}"))?,
km3_lift_multi_member_execution: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftMultiMemberExecution) -> i32>(b"km3_lift_multi_member_execution\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_member_execution: {e}"))?,
km3_lift_multi_close_status: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, *mut Km3LiftMultiCloseStatus) -> i32>(b"km3_lift_multi_close_status\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_close_status: {e}"))?,
km3_lift_multi_create_native_position_with_initial: *lib.get::<unsafe extern "C" fn(*const Km3LiftMultiConfig, u32, *const Km3LiftMultiInitialOptions) -> *mut std::ffi::c_void>(b"km3_lift_multi_create_native_position_with_initial\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_create_native_position_with_initial: {e}"))?,
km3_lift_multi_create_from_discovery_native_position_with_initial: *lib.get::<unsafe extern "C" fn(*const Km3LiftMultiConfig, u32, *mut std::ffi::c_void, *const Km3LiftMultiInitialOptions) -> *mut std::ffi::c_void>(b"km3_lift_multi_create_from_discovery_native_position_with_initial\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_create_from_discovery_native_position_with_initial: {e}"))?,
km3_lift_multi_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_multi_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_abi_version: {e}"))?,
km3_lift_multi_create: *lib.get::<unsafe extern "C" fn(*const Km3LiftMultiConfig) -> *mut std::ffi::c_void>(b"km3_lift_multi_create\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_create: {e}"))?,
km3_lift_multi_create_native_position: *lib.get::<unsafe extern "C" fn(*const Km3LiftMultiConfig, u32) -> *mut std::ffi::c_void>(b"km3_lift_multi_create_native_position\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_create_native_position: {e}"))?,
km3_lift_multi_native_position: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftNativePositionState) -> i32>(b"km3_lift_multi_native_position\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_native_position: {e}"))?,
km3_lift_multi_request: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, u32, f64, f64, u32) -> i32>(b"km3_lift_multi_request\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_request: {e}"))?,
km3_lift_multi_set_range: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, f64, f64) -> i32>(b"km3_lift_multi_set_range\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_set_range: {e}"))?,
km3_lift_multi_effective_config: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftMultiEffectiveConfig) -> i32>(b"km3_lift_multi_effective_config\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_effective_config: {e}"))?,
km3_lift_multi_set_profile: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *const Km3LiftProfileConfig) -> i32>(b"km3_lift_multi_set_profile\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_set_profile: {e}"))?,
km3_lift_multi_profile: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftProfileState) -> i32>(b"km3_lift_multi_profile\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_profile: {e}"))?,
km3_lift_multi_profile_review: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftProfileReview) -> i32>(b"km3_lift_multi_profile_review\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_profile_review: {e}"))?,
km3_lift_multi_configure_node_id: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *const Km3LiftNodeIdRequest) -> i32>(b"km3_lift_multi_configure_node_id\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_configure_node_id: {e}"))?,
km3_lift_multi_node_id_operation: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftNodeIdOperation) -> i32>(b"km3_lift_multi_node_id_operation\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_node_id_operation: {e}"))?,
km3_lift_multi_trajectory_limit: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftTrajectoryLimitState) -> i32>(b"km3_lift_multi_trajectory_limit\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_trajectory_limit: {e}"))?,
km3_lift_multi_action_result: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, u32, *mut u64, *mut i32) -> i32>(b"km3_lift_multi_action_result\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_action_result: {e}"))?,
km3_lift_multi_review: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, *const Km3LiftMultiReviewRequest) -> i32>(b"km3_lift_multi_review\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_review: {e}"))?,
km3_lift_multi_review_linear_mm_s: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, *const Km3LiftMultiReviewRequest) -> i32>(b"km3_lift_multi_review_linear_mm_s\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_review_linear_mm_s: {e}"))?,
km3_lift_multi_execute: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u64) -> i32>(b"km3_lift_multi_execute\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_execute: {e}"))?,
km3_lift_multi_invalidate: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32>(b"km3_lift_multi_invalidate\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_invalidate: {e}"))?,
km3_lift_multi_stop_all: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_multi_stop_all\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_stop_all: {e}"))?,
km3_lift_multi_acquire_p65_disabled: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u64, u32) -> i32>(b"km3_lift_multi_acquire_p65_disabled\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_acquire_p65_disabled: {e}"))?,
km3_lift_multi_member_snapshot: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftMultiMemberSnapshot) -> i32>(b"km3_lift_multi_member_snapshot\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_member_snapshot: {e}"))?,
km3_lift_multi_fault_status: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftFaultStatus) -> i32>(b"km3_lift_multi_fault_status\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_fault_status: {e}"))?,
km3_lift_multi_group_snapshot: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftMultiGroupSnapshot) -> i32>(b"km3_lift_multi_group_snapshot\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_group_snapshot: {e}"))?,
km3_lift_multi_close: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_multi_close\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_close: {e}"))?,
km3_lift_multi_release_unknown: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32) -> i32>(b"km3_lift_multi_release_unknown\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_release_unknown: {e}"))?,
km3_lift_multi_destroy: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> ()>(b"km3_lift_multi_destroy\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_destroy: {e}"))?,
km3_lift_multi_set_p65_tuning: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *const Km3LiftP65Tuning) -> i32>(b"km3_lift_multi_set_p65_tuning\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_set_p65_tuning: {e}"))?,
km3_lift_multi_p65_tuning: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, u32, *mut Km3LiftP65TuningState) -> i32>(b"km3_lift_multi_p65_tuning\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_p65_tuning: {e}"))?,
km3_lift_b_debug_policy_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_b_debug_policy_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_b_debug_policy_abi_version: {e}"))?,
km3_lift_multi_create_with_b_debug_policy: *lib.get::<unsafe extern "C" fn(*const Km3LiftMultiConfig, u32, *mut std::ffi::c_void, *const Km3LiftMultiInitialOptions, *const Km3LiftBDebugPolicy) -> *mut std::ffi::c_void>(b"km3_lift_multi_create_with_b_debug_policy\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_create_with_b_debug_policy: {e}"))?,
km3_lift_multi_b_debug_policy: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, *mut Km3LiftBDebugPolicyState) -> i32>(b"km3_lift_multi_b_debug_policy\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_b_debug_policy: {e}"))?,
km3_lift_b_motion_mode_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_b_motion_mode_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_b_motion_mode_abi_version: {e}"))?,
km3_lift_multi_set_b_motion_mode: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, *const Km3LiftBMotionModeRequest) -> i32>(b"km3_lift_multi_set_b_motion_mode\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_set_b_motion_mode: {e}"))?,
km3_lift_multi_b_motion_mode: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void, u32, *mut Km3LiftBMotionModeState) -> i32>(b"km3_lift_multi_b_motion_mode\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_b_motion_mode: {e}"))?,
km3_lift_transport_handoff_abi_version: *lib.get::<unsafe extern "C" fn() -> u32>(b"km3_lift_transport_handoff_abi_version\0").map_err(|e|format!("缺少原生符号 km3_lift_transport_handoff_abi_version: {e}"))?,
km3_lift_discovery_create_handoff: *lib.get::<unsafe extern "C" fn(*const Km3LiftDiscoveryConfig) -> *mut std::ffi::c_void>(b"km3_lift_discovery_create_handoff\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_create_handoff: {e}"))?,
km3_lift_discovery_handoff_ready: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_discovery_handoff_ready\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_handoff_ready: {e}"))?,
km3_lift_discovery_restart: *lib.get::<unsafe extern "C" fn(*mut std::ffi::c_void) -> i32>(b"km3_lift_discovery_restart\0").map_err(|e|format!("缺少原生符号 km3_lift_discovery_restart: {e}"))?,
km3_lift_multi_create_from_discovery_native_position: *lib.get::<unsafe extern "C" fn(*const Km3LiftMultiConfig, u32, *mut std::ffi::c_void) -> *mut std::ffi::c_void>(b"km3_lift_multi_create_from_discovery_native_position\0").map_err(|e|format!("缺少原生符号 km3_lift_multi_create_from_discovery_native_position: {e}"))?,
km3_lift_bench_create_from_discovery_native_position: *lib.get::<unsafe extern "C" fn(*const Km3LiftConfig, u32, *mut std::ffi::c_void) -> *mut std::ffi::c_void>(b"km3_lift_bench_create_from_discovery_native_position\0").map_err(|e|format!("缺少原生符号 km3_lift_bench_create_from_discovery_native_position: {e}"))?,
})
    }
}
// Frozen command IDs. Completion slots use these IDs, not menu positions.
pub const ENABLE: u32 = 1;
pub const STOP: u32 = 2;
pub const DISABLE: u32 = 3;
pub const ZERO: u32 = 4;
pub const RESET: u32 = 5;
pub const REVIEW_ABSOLUTE: u32 = 6;
pub const REVIEW_RELATIVE: u32 = 7;
pub const EXECUTE: u32 = 8;
pub const CALIBRATE: u32 = 9;
pub const MECHANICAL_ZERO: u32 = 10;
pub const ACK_ALARM: u32 = 11;
pub const MOCK_FAULT: u32 = 12;
pub const MOCK_SDO_DELAY: u32 = 13;
pub const ENABLE_WITH_CAPTURE: u32 = 14;
pub const MECHANICAL_ZERO_WITH_CAPTURE: u32 = 15;
pub const SET_RANGE: u32 = 16;
pub const ACQUIRE_P65_DISABLED: u32 = 17;
pub const SET_PROFILE: u32 = 18;
pub const CONFIGURE_NODE_ID: u32 = 19;
pub const SET_P65_TUNING: u32 = 20;
