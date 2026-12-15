#pragma once
#include "km3/canopen_wire_generated.hpp"
// 设备端配置：加载、校验、以及对实时线程可见的部分。
// 依据 docs/架构设计/设备端程序架构.md §2.3.5 与 开发规范.md §1.4。
//
// **两类配置必须分开**（这是本文件最重要的设计点）：
//
//   RtParams     —— 纯 POD，无 std::string/容器。放进 ConfigSnapshot，
//                   实时线程无锁读取原子快照指针。周期内绝不解析 JSON。
//   DeviceConfig —— 完整配置，可含字符串与列表。只有非实时进程（km3-core、
//                   km3-video）使用它，或由启动阶段一次性搬运到 RtParams。
//
// 把 URL、路径这类 std::string 塞进实时快照是常见错误：字符串赋值会分配内存。

#include <cstdint>
#include <string>
#include <vector>

#include "km3/result.hpp"
#include "km3/driver_api.hpp"
#include "km3/hal/rs485_device.hpp"
#include "km3/hal/serial_rs485_device.hpp"

namespace km3 {

// Operational bound: at most one second between SYNC frames. This is a host
// scheduling/configuration bound, NOT certification of any motion period.
inline constexpr std::uint64_t kMaxSyncPeriodUs = 1000000;

// 实时线程可见参数。全部平凡可拷贝（ConfigSnapshot 有静态断言把关）。
struct RtParams {
    bool sync_enabled = false;  // 显式配置仍不能绕过硬件准入。
    std::uint64_t control_period_us   = 1000;     // 1 kHz
    // Shared with future cyclic paths; publishing config does not enable sending.
    // 4000us 取自 can-2 带宽预算（实测基线.md §十：can-2 挂 8 个节点时的结论）。
    // 硬件清单 V2 后 can-2 只剩 5 项、PMMP4010B×4 移到 usb-can-2，而 usb-can-2
    // 目前没有 SYNC 发送路径（rt-controller 只选 can-2）—— 本默认值未按新拓扑
    // 重新对账，不构成任何总线的周期保证。enable explicitly at process start.
    std::uint64_t sync_period_us      = 4000;
    std::uint32_t sync_cob_id = canopen::wire::COB_SYNC;
    // 看门狗阈值随通道变化：直连比中转快得多。切换通道时必须重置计时，
    // 否则一次切换就会误触发安全模式（见 通信协议规范.md §八）。
    std::uint64_t watchdog_direct_us  = 500000;   // 500 ms
    std::uint64_t watchdog_relay_us   = 3000000;  // 3 s
    float climb_speed_max_mps         = 1.0F;
    float lift_position_min_mm        = 0.0F;
    float lift_position_max_mm        = 1000.0F;
    std::uint32_t imu_sample_hz       = 100;
    std::uint32_t ultrasonic_sample_hz = 20;
    std::uint32_t pressure_sample_hz  = 10;
};

// Non-RT production LYS schema; presence distinguishes inventory defaults from
// an explicit channel/powered-set declaration. No SDK objects are created here.
enum class LiftEnablePolicy : std::uint8_t { Disabled, OnPosition };
enum class LysIdentityPolicy : std::uint8_t { Serial, FixedFd2 };
struct LysEndpointOptions {
    bool present = false;
    std::string transport;
    std::uint32_t device_type = 0;
    bool channel_present = false;
    std::uint32_t channel = 0;
    std::string serial;
    std::uint32_t data_bitrate = 0;
    bool brs = false;
    LysIdentityPolicy identity_policy = LysIdentityPolicy::Serial;
    std::string physical_port;
    std::string ownership_directory;
    bool powered_joint_ids_present = false;
    std::vector<std::uint8_t> powered_joint_ids;
};

// 一条总线端点。逻辑名（"can-1"、"rs485-2"）是业务代码里的唯一身份，
// 物理路径（/dev/ttyS3、can0）只在这里出现一次，由 HAL 层消费。
struct BusEndpoint {
    std::string logical;          // 逻辑名，业务代码使用
    std::string device;           // 物理节点；CAN 用 iface 字段
    std::uint32_t baudrate = 115200;
    std::string protocol;         // "raw" | "modbus" | "canopen" | "canfd" | "software"
    SerialConfig serial;          // 串口参数；baudrate与外层baudrate一致
    // 半双工方向由谁控制，只对串口端点有意义。缺省沿用内核 485 状态机；
    // 板载收发器自动换向的端口必须在配置里显式写 transceiver_auto。
    SerialDirectionMode direction_mode = SerialDirectionMode::KernelRs485;
    LysEndpointOptions lys;
};

struct CameraConfig {
    std::string id;
    std::string device_node;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t fps = 0;
    std::string pixel_format;     // 空 = 由摄像头能力协商，不写死 YUYV
    std::uint32_t bitrate_kbps = 0;
};

struct StorageConfig {
    std::string data_root = "/data";
    std::uint32_t log_retention_days = 30;
    std::size_t log_max_bytes = 1048576;
    std::size_t log_archive_max_bytes = 67108864;
    std::uint32_t sensor_retention_days = 30;
    bool recording_enabled = false;
    std::string recording_root;   // 省略时取 data_root + "/recordings"
};

inline constexpr std::size_t kMaxDriverInstances = 32;
inline constexpr std::size_t kMaxDriverPending = 256;
inline constexpr std::size_t kMaxDriverQueue = 128;
// 非实时型号选项；缺失字段保留零并由校验拒绝，不猜测硬件换算参数。
struct LiftRangeOptions {
    bool present = false;
    double range_min = 0;
    double range_max = 0;
    double tolerance = 0;
};
struct PmmpRuntimeOptions {
    bool present = false;
    // Required values intentionally have no physical defaults.
    double mm_per_motor_rev = 0, speed_mm_s = 0;
    double acceleration_mm_s2 = 0, deceleration_mm_s2 = 0;
    std::uint32_t sdo_timeout_ms = 50;
};
struct P65RuntimeOptions {
    bool present = false;
    double kp = 0, kd = 0, torque_limit_nm = 0;
    double feedforward_nm = 0;
    std::uint32_t arrival_timeout_ms = 30000;
};
struct Ts5009RuntimeOptions {
    bool present = false;
    std::string encoder_bus;
    std::uint64_t encoder_zero_count = 0;
    int encoder_direction = 0;
    double encoder_counts_per_output_rev = 0, travel_mm_per_output_rev = 0, speed_mm_s = 0;
    std::uint32_t encoder_max_age_ms = 0, reply_timeout_ms = 0;
    std::string response_policy, response_evidence, motor_state_profile, state_profile_evidence;
    std::string rx_origin_evidence, brake_ack_evidence;
};
struct LiftRuntimeOptions {
    bool present = false;
    LiftEnablePolicy enable_policy = LiftEnablePolicy::Disabled;
    bool allow_initial_disable_probe = false;
    PmmpRuntimeOptions pmmp;
    P65RuntimeOptions p65;
    Ts5009RuntimeOptions ts5009;
};
struct LiftOptions {
    bool present = false;
    double reduction_ratio = 0;
    int direction = 0;
    LiftRangeOptions mm;
    LiftRangeOptions deg;
    LiftRuntimeOptions runtime;
};
struct PressureOptions {
    bool present = false;
    driver::PressureReference reference = driver::PressureReference::Unknown;
    double scale = 0;
    double range_min = 0;
    double range_max = 0;
};
struct RelayOptions {
    bool present = false;
    std::vector<std::uint16_t> channels;
    std::uint16_t brush_channel = 0;  // 0 表示未配置 deprecated 毛刷兼容别名。
};
// 吊点（悬挂）机构参数。motion_enabled=false 时只声明端点，实例按只读处理。
struct SuspensionOptions {
    bool present = false, motion_enabled = false;
    std::uint32_t reply_timeout_ms = 0;
    std::int32_t lower_position_raw = 0, upper_position_raw = 0;
    std::uint32_t max_single_travel_raw = 0, max_total_travel_raw = 0;
    std::uint32_t profile_velocity_raw = 0, profile_accel_raw = 0, profile_decel_raw = 0;
    std::uint32_t max_feedback_speed_raw = 0, zero_speed_tolerance_raw = 0, target_tolerance_raw = 0;
    std::uint32_t stop_max_travel_raw = 0, stop_position_tolerance_raw = 0;
    std::uint32_t motion_timeout_ms = 0, stop_timeout_ms = 0;
    std::uint32_t positive_limit_mask = 0, negative_limit_mask = 0;
    std::uint32_t protection_mask = 0, unsafe_high_mask = 0;
};
struct DriverInstance {
    driver::InstanceId instance_id = 0;
    std::string runtime_id;
    std::string inventory_id;
    std::string model;
    std::string bus;
    /** 只声明不实例化：目标出现在能力表里但恒不可用，设备不会为它建驱动、开总线或发任何帧 */
    bool pending = false;
    std::uint32_t address = 0;
    driver::CommandLimits limits{};
    bool limits_present = false;
    bool stop_policy_approved = false;
    std::uint32_t max_age_ms = 0;
    driver::CompletionBasis completion_basis = driver::CompletionBasis::Unconfirmed;
    std::string model_options_json;  // model_options 对象的独立 JSON 文本；缺省为空。
    LiftOptions lift_options;
    PressureOptions pressure_options;
    RelayOptions relay_options;
    SuspensionOptions suspension_options;
};
struct IpcConfig {
    std::string command_endpoint;
    std::string state_endpoint;
    std::string video_endpoint;
};
struct RuntimeSettings {
    bool default_rt_priority = true;
    bool default_rt_cpus = true;
    bool default_boundary_cpus = true;
    std::uint32_t rt_priority = 90;
    std::vector<int> rt_cpus{4, 5, 6, 7};
    std::vector<int> boundary_cpus{0, 1, 2, 3};
    bool require_realtime = true;
};
struct DeviceConfig {
    std::uint32_t schema_version = 1;  // 旧配置仅可校验/迁移，core运行要求2。
    // 身份
    std::string device_id;
    std::string device_name;
    std::string model;

    // 网络
    std::string server_url;
    std::string listen_address;
    std::uint16_t listen_port = 0;
    std::vector<std::string> direct_allowed_peers; // Empty denies all direct connections.
    std::uint32_t timeout_max_ms = 60000;
    std::uint32_t future_skew_ms = 30000;
    std::string server_ca_file;
    std::uint32_t heartbeat_interval_ms = 5000;
    std::uint32_t heartbeat_timeout_ms = 30000;
    std::uint32_t direct_takeover_idle_ms = 30000;
    std::uint32_t status_interval_ms = 1000;
    std::string authorized_users_file;
    std::string device_key_file;
    std::string replay_state_file;
    std::string estop_latch_file; // empty -> data_root + /state/estop-latch.json
    std::size_t replay_max_records = 1024;
    std::size_t replay_max_bytes = 1048576;
    std::uint64_t replay_expiry_skew_ms = 30000;
    IpcConfig ipc;
    RuntimeSettings runtime;
    std::string g30_ip;  // deprecated：只为旧配置迁移解析，core禁止使用。
    std::uint16_t g30_port = 8888;
    std::string iface_uplink;
    std::string iface_g30;

    // 实时参数（会单独拷进 ConfigSnapshot）
    RtParams rt;

    StorageConfig storage;

    std::vector<BusEndpoint> rs485;
    std::vector<BusEndpoint> rs485_usb;
    std::vector<BusEndpoint> can;
    std::vector<BusEndpoint> usb_can;
    std::vector<CameraConfig> cameras;
    std::vector<BusEndpoint> mock_buses;
    std::vector<DriverInstance> instances;
    std::size_t driver_queue_capacity = 32;
    std::size_t driver_max_pending = 128;

    bool require_time_sync_before_signed_ops = true;
};

// 从文件加载。文件不存在或 JSON 语法错误返回对应错误码。
Result<DeviceConfig> LoadConfigFile(const std::string& path);

// 从 JSON 文本加载。测试用，避免依赖文件系统。
Result<DeviceConfig> LoadConfigText(const std::string& json_text);

// 校验：把文档里的硬性约束变成可执行规则，而不是只写在文档里。
// 返回第一个违反项，错误码 EINVALID_CONFIG。
Status ValidateConfig(const DeviceConfig& cfg);
// M2运行入口：要求schema2、安全与监听/IPC字段；旧config不可静默用于新core。
Status ValidateRuntimeConfig(const DeviceConfig& cfg);
// 只校验实例/端点/限值，不要求联网；host在打开任何HAL前调用。
Status ValidateDriverConfig(const DeviceConfig& cfg);
// Structural/lexical validation only, including lexical physical conflicts.
// Async factories use this before their manager performs authoritative filesystem
// alias validation with ValidateDriverConfig before any physical Open.
Status ValidateDriverConfigLexical(const DeviceConfig& cfg);
// 传输选择、DriverHost 与 SYNC 命令行共用的纯查询。
bool UsesAuxiliaryCan2(const DeviceConfig& cfg) noexcept;
bool IsReadOnlyAuxiliary(const DriverInstance& instance) noexcept;
// Registry-aware Host preflight calls this for actual physical registrations.
// Offline legacy descriptions may omit runtime; starting a physical lift may not.
Status ValidatePhysicalLiftConfig(const DeviceConfig& cfg, const DriverInstance& instance);

}  // namespace km3
