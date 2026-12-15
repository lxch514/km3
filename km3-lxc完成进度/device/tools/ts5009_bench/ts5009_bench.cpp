#include "km3/clock.hpp"
#include "km3/hal/socketcan_device.hpp"
#include "ts5009_36b_controller.hpp"
#include "ts5009_bench_c.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {
using Json = nlohmann::json;
using namespace km3;
using namespace km3::drivers::ts5009_36b;
thread_local std::string last_error;
#ifdef KM3_TS5009_BENCH_TESTING
int test_failure_phase = 0;
std::array<unsigned, 256> test_sent{};
std::array<int, 32> test_peer_faults{};
std::array<unsigned, 32> test_safety_cycles{};
std::array<std::uint64_t, 32> test_coast_until_us{};
std::uint64_t test_clock_us = 0;
void TestFailure(int phase) {
    if (test_failure_phase == phase) {
        test_failure_phase = 0;
        throw std::bad_alloc();
    }
}
#else
void TestFailure(int) {}
#endif
std::uint64_t BenchMicros() noexcept {
#ifdef KM3_TS5009_BENCH_TESTING
    if (test_clock_us)
        return test_clock_us;
#endif
    return MonotonicUs();
}
void WaitForCloseObservation(std::uint64_t delay_us) {
#ifdef KM3_TS5009_BENCH_TESTING
    if (test_clock_us) {
        test_clock_us += delay_us;
        return;
    }
#endif
    std::this_thread::sleep_for(std::chrono::microseconds(delay_us));
}
constexpr int kInvalid = 1001, kInternal = 1000, kRejected = 2005;
constexpr long double kMotorRawPerDegree = 100;
std::string Hex(std::uint64_t value, unsigned width = 2) {
    std::ostringstream out;
    out << "0x" << std::uppercase << std::hex << std::setw(width) << std::setfill('0') << value;
    return out.str();
}
Json MechanicalZeroLayoutJson(std::optional<MechanicalZeroReplyLayout> layout) {
    if (layout == MechanicalZeroReplyLayout::BusIdentical)
        return "bus_identical";
    if (layout == MechanicalZeroReplyLayout::V235)
        return "v2_35";
    if (layout == MechanicalZeroReplyLayout::FieldVariant)
        return "field_variant";
    return nullptr;
}
void Require(bool condition, const char* message) {
    if (!condition)
        throw std::invalid_argument(message);
}
void Keys(const Json& object, const std::set<std::string>& allowed) {
    Require(object.is_object(), "配置项必须是对象");
    for (auto it = object.begin(); it != object.end(); ++it)
        Require(allowed.count(it.key()) != 0, "配置含未知字段");
}
std::int64_t Integer(const Json& object, const char* key, std::int64_t fallback,
                     std::int64_t minimum, std::int64_t maximum) {
    if (!object.contains(key))
        return fallback;
    const auto& value = object.at(key);
    Require(value.is_number_integer() && !value.is_boolean(), "配置整数类型错误");
    if (value.is_number_unsigned())
        Require(value.get<std::uint64_t>() <= static_cast<std::uint64_t>(maximum), "配置整数超限");
    const auto number = value.get<std::int64_t>();
    Require(number >= minimum && number <= maximum, "配置整数超限");
    return number;
}
bool Boolean(const Json& object, const char* key, bool fallback = false) {
    if (!object.contains(key))
        return fallback;
    Require(object.at(key).is_boolean(), "配置布尔类型错误");
    return object.at(key).get<bool>();
}
std::string Text(const Json& object, const char* key, const std::string& fallback) {
    if (!object.contains(key))
        return fallback;
    Require(object.at(key).is_string(), "配置文本类型错误");
    const auto value = object.at(key).get<std::string>();
    Require(value.find('\0') == std::string::npos && value.size() <= 2048, "配置文本无效");
    return value;
}
struct Parsed {
    ControllerConfig driver;
    Json document;
    std::string log_dir;
    std::uint32_t bitrate = 1000000;
};
double RelativeLimitMm(const NodeConfig& node, double travel) {
    return static_cast<double>(node.jog_max_raw * static_cast<long double>(travel) /
                               (360 * kMotorRawPerDegree * node.reduction_ratio));
}
struct LinearMotion {
    double output_degrees = 0, output_degrees_s = 0;
    double speed_mm_s = 0;
    long double requested_raw = 0;
};
bool QuantizeLinearMotion(const NodeConfig& node, double travel, bool absolute, double mm,
                          double mm_s, bool range_controls_travel, LinearMotion& motion) {
    if (!std::isfinite(mm) || !std::isfinite(mm_s) || mm_s <= 0) {
        last_error = "位置必须为有限毫米值，速度必须为正数（毫米/秒）";
        return false;
    }
    const double max_relative_mm = RelativeLimitMm(node, travel);
    if (!absolute && !range_controls_travel && std::abs(mm) > max_relative_mm) {
        last_error = "单次相对位移超过 " + std::to_string(max_relative_mm) + " mm";
        return false;
    }
    const long double motor_degrees_per_mm =
        360.0L * node.reduction_ratio / static_cast<long double>(travel);
    const auto position = mm * motor_degrees_per_mm * kMotorRawPerDegree;
    const auto raw = std::round(position);
    if (std::abs(raw) > 4294967295.0L || (raw == 0 && mm != 0)) {
        last_error = raw == 0 ? "位移小于半个位置计数，四舍五入后为零" : "位置超过可表示范围";
        return false;  // At most the difference between two int32 positions.
    }
    const auto speed = mm_s * motor_degrees_per_mm;
    if (speed > std::min(node.jog_speed_dps, 65535u)) {
        last_error = "速度超过配置或协议上限";
        return false;
    }
    const auto dps = std::floor(speed);
    if (dps == 0) {
        last_error = "速度小于一个电机速度计数，向下取整后为零";
        return false;
    }
    // Position rounds to a wire unit once; speed is an upper bound, so it
    // rounds down. The angular controller receives exact wire-grid values.
    motion.output_degrees = static_cast<double>(raw / (kMotorRawPerDegree * node.reduction_ratio));
    motion.output_degrees_s = static_cast<double>(dps / node.reduction_ratio);
    motion.speed_mm_s = static_cast<double>(dps / motor_degrees_per_mm);
    motion.requested_raw = position * static_cast<int>(node.direction);
    return true;
}
Parsed Parse(const char* text, bool mock, bool readonly) {
    Require(text != nullptr, "配置为空");
    Require(std::strlen(text) <= 65536, "配置过大");
    Parsed parsed;
    try {
        std::vector<std::set<std::string>> object_keys;
        parsed.document = Json::parse(text, [&](int, Json::parse_event_t event, Json& value) {
            if (event == Json::parse_event_t::object_start)
                object_keys.emplace_back();
            else if (event == Json::parse_event_t::object_end)
                object_keys.pop_back();
            else if (event == Json::parse_event_t::key)
                Require(!object_keys.empty() &&
                            object_keys.back().insert(value.get<std::string>()).second,
                        "配置JSON含重复字段");
            return true;
        });
    } catch (const Json::exception&) {
        throw std::invalid_argument("配置JSON无效");
    }
    const auto& top = parsed.document;
    Keys(top, {"schema", "bus", "interface", "bitrate", "bitrate_source", "nodes", "log_dir"});
    Require(Integer(top, "schema", 1, 1, 1) == 1, "配置版本错误");
    Require(Text(top, "bus", "can-2") == "can-2", "仅允许can-2");
    Require(Text(top, "interface", "can1") == "can1", "仅允许can1");
    parsed.bitrate = Integer(top, "bitrate", 1000000, 100000, 1000000);
    Require(parsed.bitrate == 1000000 || parsed.bitrate == 500000 || parsed.bitrate == 250000 ||
                parsed.bitrate == 125000 || parsed.bitrate == 100000,
            "位速率不在任务五档内");
    (void)Text(top, "bitrate_source", "配置值，未现场核实");
    parsed.log_dir = Text(top, "log_dir", "");
    if (!parsed.log_dir.empty()) {
        const auto path = std::filesystem::path(parsed.log_dir).lexically_normal();
        Require(path.is_absolute(), "日志路径必须绝对");
        if (!mock)
            Require(path.string().rfind("/data/km3/ts5009-lift/", 0) == 0,
                    "真实日志只能位于/data/km3/ts5009-lift/");
    }
    Require(top.contains("nodes") && top.at("nodes").is_array(), "缺少节点数组");
    Require(!top.at("nodes").empty() && top.at("nodes").size() <= kMaxManagedGroupMembers,
            "台架允许一至四个节点");
    std::set<unsigned> seen;
    for (const auto& row : top.at("nodes")) {
        Keys(row, {"node_id",
                   "role",
                   "side",
                   "reduction_ratio",
                   "travel_mm_per_output_rev",
                   "direction",
                   "field_verified",
                   "response_policy",
                   "response_evidence",
                   "jog_max_raw",
                   "cumulative_max_raw",
                   "jog_speed_dps",
                   "soft_min_raw",
                   "soft_max_raw",
                   "bench_min_mm",
                   "bench_max_mm",
                   "reply_timeout_ms",
                   "max_preflight_age_ms",
                   "motor_state_profile",
                   "state_profile_evidence",
                   "allow_identical_read_responses",
                   "rx_origin_evidence",
                   "arrival_tolerance_raw",
                   "stationary_speed_dps",
                   "overspeed_instant_percent",
                   "overspeed_sustained_percent",
                   "overspeed_sustain_ms",
                   "brake_ack_contract_verified",
                   "brake_ack_evidence"});
        NodeConfig node;
        node.node_id = static_cast<std::uint8_t>(Integer(row, "node_id", 0, 1, 32));
        Require(seen.insert(node.node_id).second, "重复节点");
        auto& travel = node.travel_mm_per_output_rev;
        if (row.contains("travel_mm_per_output_rev")) {
            Require(row.at("travel_mm_per_output_rev").is_number(), "输出轴每转行程必须为数值");
            travel = row.at("travel_mm_per_output_rev").get<double>();
            Require(std::isfinite(travel) && travel >= 0.01 && travel <= 10000,
                    "输出轴每转行程须在0.01至10000毫米内");
        }
        const auto role = Text(row, "role", "unassigned");
        Require(role == "unassigned" || role == "brush" || role == "scraper", "角色无效");
        node.role = role == "brush"     ? Role::Brush
                    : role == "scraper" ? Role::Scraper
                                        : Role::Unassigned;
        const auto side = Text(row, "side", "unspecified");
        Require(side == "unspecified" || side == "left" || side == "right", "侧别无效");
        node.side = side == "left" ? Side::Left : side == "right" ? Side::Right : Side::Unspecified;
        if (row.contains("reduction_ratio")) {
            Require(row.at("reduction_ratio").is_number(), "减速比必须为数值");
            node.reduction_ratio = row.at("reduction_ratio").get<double>();
        }
        Require(std::isfinite(node.reduction_ratio) && node.reduction_ratio > 0 &&
                    node.reduction_ratio <= 1000000,
                "减速比无效");
        const auto direction = Integer(row, "direction", 1, -1, 1);
        Require(direction == -1 || direction == 1, "方向必须为+1/-1");
        node.direction = direction == 1 ? Direction::Positive : Direction::Negative;
        if (row.contains("field_verified")) {
            Keys(row.at("field_verified"),
                 {"node_id", "role", "side", "reduction_ratio", "travel_mm_per_output_rev",
                  "direction", "jog_max_raw", "cumulative_max_raw", "jog_speed_dps", "soft_min_raw",
                  "soft_max_raw", "motor_state_profile", "allow_identical_read_responses",
                  "arrival_tolerance_raw", "stationary_speed_dps", "overspeed_instant_percent",
                  "overspeed_sustained_percent", "overspeed_sustain_ms",
                  "brake_ack_contract_verified"});
            for (auto it = row.at("field_verified").begin(); it != row.at("field_verified").end();
                 ++it)
                Require(it.value().is_boolean(), "现场核实标记必须为布尔值");
            node.ratio_field_verified = Boolean(row.at("field_verified"), "reduction_ratio");
            node.direction_field_verified = Boolean(row.at("field_verified"), "direction");
        }
        const auto policy = Text(row, "response_policy", "reject_request_id");
        Require(policy == "reject_request_id" || policy == "verified_same_id" ||
                    policy == "verified_offset_id",
                "应答策略无效");
        node.response_policy = policy == "verified_same_id"     ? ResponsePolicy::VerifiedSameId
                               : policy == "verified_offset_id" ? ResponsePolicy::VerifiedOffsetId
                                                                : ResponsePolicy::RejectRequestId;
        node.response_evidence = Text(row, "response_evidence", "");
        Require(node.response_policy == ResponsePolicy::RejectRequestId ||
                    !node.response_evidence.empty(),
                "可信应答策略缺现场证据");
        const auto profile = Text(row, "motor_state_profile", "pdf_00_10");
        Require(profile == "pdf_00_10" || profile == "firmware_20_30", "运行态配置无效");
        node.motor_state_profile = profile == "pdf_00_10"
                                       ? MotorStateProfile::Pdf00Enabled10Disabled
                                       : MotorStateProfile::Firmware20Disabled30Enabled;
        node.state_profile_evidence = Text(row, "state_profile_evidence", "");
        Require(profile == "pdf_00_10" ||
                    node.state_profile_evidence.find_first_not_of(" \t\r\n") != std::string::npos,
                "替代运行态配置缺证据");
        node.allow_identical_read_responses = Boolean(row, "allow_identical_read_responses");
        node.rx_origin_evidence = Text(row, "rx_origin_evidence", "");
        const bool has_rx_evidence =
            node.rx_origin_evidence.find_first_not_of(" \t\r\n") != std::string::npos;
        Require(node.allow_identical_read_responses == has_rx_evidence,
                "同形只读应答策略必须成对提供启用标志和接收来源证据");
        Require(!node.allow_identical_read_responses ||
                    node.response_policy != ResponsePolicy::RejectRequestId,
                "同形只读应答必须先核准应答ID");
        node.brake_ack_contract_verified = Boolean(row, "brake_ack_contract_verified");
        node.brake_ack_evidence = Text(row, "brake_ack_evidence", "");
        const bool has_brake_evidence =
            node.brake_ack_evidence.find_first_not_of(" \t\r\n") != std::string::npos;
        Require(node.brake_ack_contract_verified == has_brake_evidence,
                "抱闸写ACK契约必须成对提供核实标志和独占串行单回复证据");
        Require(!node.brake_ack_contract_verified ||
                    node.response_policy != ResponsePolicy::RejectRequestId,
                "抱闸写ACK契约必须先核准应答ID");
        node.arrival_tolerance_raw =
            static_cast<std::uint32_t>(Integer(row, "arrival_tolerance_raw", 100, 0, 3600));
        node.stationary_speed_dps =
            static_cast<std::uint32_t>(Integer(row, "stationary_speed_dps", 20, 0, 100));
        node.overspeed_instant_percent =
            static_cast<std::uint32_t>(Integer(row, "overspeed_instant_percent", 200, 101, 400));
        node.overspeed_sustained_percent = static_cast<std::uint32_t>(
            Integer(row, "overspeed_sustained_percent", 120, 100, node.overspeed_instant_percent));
        node.overspeed_sustain_ms =
            static_cast<std::uint32_t>(Integer(row, "overspeed_sustain_ms", 200, 1, 5000));
        node.jog_max_raw = Integer(row, "jog_max_raw", 18000, 1, KM3_TS5009_JOG_MAX_RAW);
        node.cumulative_max_raw =
            Integer(row, "cumulative_max_raw", 4608000, 1, KM3_TS5009_TOTAL_MAX_RAW);
        node.jog_speed_dps = Integer(row, "jog_speed_dps", 3600, 1, KM3_TS5009_A4_MAX_DPS);
        for (const char* key : {"soft_min_raw", "soft_max_raw"}) {
            if (row.contains(key) && !row.at(key).is_null()) {
                const auto value = Integer(row, key, 0, INT32_MIN, INT32_MAX);
                if (std::string(key) == "soft_min_raw")
                    node.soft_min_raw = value;
                else
                    node.soft_max_raw = value;
            }
        }
        Require(!node.soft_min_raw || !node.soft_max_raw || *node.soft_min_raw < *node.soft_max_raw,
                "软件上下限无效");
        if (row.contains("bench_min_mm") || row.contains("bench_max_mm")) {
            Require(row.contains("bench_min_mm") && row.contains("bench_max_mm") &&
                        row.at("bench_min_mm").is_number() && row.at("bench_max_mm").is_number(),
                    "台架位置范围需要同时提供数值 bench_min_mm 和 bench_max_mm");
            node.bench_range_mm = PositionRangeMm{row.at("bench_min_mm").get<double>(),
                                                  row.at("bench_max_mm").get<double>()};
        }
        node.reply_timeout =
            std::chrono::milliseconds(Integer(row, "reply_timeout_ms", 200, 1, 5000));
        node.max_preflight_age =
            std::chrono::milliseconds(Integer(row, "max_preflight_age_ms", 1000, 1, 60000));
        Require(readonly || node.reply_timeout.count() <= 200,
                "交互会话reply_timeout_ms不可超过200；停止按键需等待当前串行操作完成");
        if (mock) {
            // Test peer identity is explicit and never promoted to field evidence.
            node.response_policy = ResponsePolicy::VerifiedSameId;
            node.response_evidence = "C++ MockPeer only; no hardware evidence";
            node.brake_ack_contract_verified = true;
            node.brake_ack_evidence = "C++ MockPeer only: exclusive serial unicast, one response "
                                      "per request; not field evidence";
        }
        parsed.driver.nodes.push_back(node);
    }
    return parsed;
}

// Deterministic C++ peer, independent of production codec. Python never builds
// packets or substitutes state transitions. Responses are mock evidence only.
class MockPeer final : public ICanDevice {
public:
    explicit MockPeer(const ControllerConfig& config) {
        for (const auto& node : config.nodes)
            profiles_[node.node_id - 1] = node.motor_state_profile;
    }
    const std::string& LogicalName() const noexcept override { return logical_; }
    CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
    CanCapabilities Capabilities() const override { return {}; }
    Status Open() noexcept override {
        open_ = true;
        return Status::Ok();
    }
    Status Close() noexcept override {
        open_ = false;
        return Status::Ok();
    }
    bool IsOpen() const noexcept override { return open_; }
    DeviceStatus StatusOf() const override { return {}; }
    Status SetFilters(const std::vector<CanFilter>&) override { return Status::Ok(); }
    CanBusStats Stats() const override { return stats_; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Status Send(const CanFrame& request) noexcept override {
        try {
            if (!open_ || request.id < 0x141 || request.id > 0x160 || request.dlc != 8)
                return Status(ErrorCode::EInvalidRequest);
            ++stats_.tx_frames;
            const auto index = request.id - 0x141;
            const auto command = request.data[0];
#ifdef KM3_TS5009_BENCH_TESTING
            ++test_sent[command];
            if (test_clock_us && test_peer_faults[index] == 9 && command == 0x9A &&
                ++test_safety_cycles[index] == 2)
                test_clock_us += 600;
            // Stretch the independent Apply readback past a later member's
            // freshness bound without causing this node's own reply timeout.
            if (test_clock_us && test_peer_faults[index] == 16 && command == 0x8C &&
                request.data[1] == 0x10 && brake_[index] == 1)
                test_clock_us += 2000;
            if (test_peer_faults[index] == 4 && command == 0x81)
                return Status(ErrorCode::EDeviceOffline);
            if ((test_peer_faults[index] == 1 && command == 0x9A) ||
                (test_peer_faults[index] == 2 && command == 0x8C && request.data[1] != 0x10))
                return Status::Ok();
#endif
            if (command == 0x81)
                return Status::Ok();
            if (command == 0x88) {
                running_[index] = true;
                return Status::Ok();
            }
            if (command == 0x8C && request.data[1] != 0x10) {
                brake_[index] = request.data[1] == 0 ? 1 : 2;
                // Like the real protocol, enqueue a distinct write ACK. A later
                // 8C10 request produces its own read response; neither is omitted.
            }
            CanFrame response{};
            response.id = request.id;
            response.dlc = 8;
            response.data[0] = command;
            if (command == 0x9A || command == 0x9B) {
                response.data[1] = 25;
                response.data[2] = 0x60;
                response.data[3] = 0x09;
#ifdef KM3_TS5009_BENCH_TESTING
                const auto mode = test_peer_faults[index];
                if (command == 0x9B && mode == 13)
                    return Status::Ok();
                if (command == 0x9B && mode == 3)
                    fault_cleared_[index] = true;
                if ((mode == 3 && !fault_cleared_[index]) ||
                    ((mode == 10 || mode == 13) && command == 0x9A))
                    response.data[7] = 8;
#endif
                response.data[6] = profiles_[index] == MotorStateProfile::Pdf00Enabled10Disabled
                                       ? (running_[index] ? 0 : 0x10)
                                       : (running_[index] ? 0x30 : 0x20);
            } else if (command == 0x19) {
#ifdef KM3_TS5009_BENCH_TESTING
                if (test_peer_faults[index] == 11)
                    response.data = {0x19, 0, 0, 1, 0x1D, 0xB2, 0, 0};
                else if (test_peer_faults[index] == 12)
                    return Status::Ok();
                else if (test_peer_faults[index] == 17)
                    response.data = {0x19, 0, 0, 0, 0x91, 0xC7, 0, 0};
                else if (test_peer_faults[index] >= 18 && test_peer_faults[index] <= 21) {
                    response.data = request.data;
                    if (test_peer_faults[index] == 19)
                        response.rx_origin = CanRxOrigin::Bus;
                    else if (test_peer_faults[index] == 20)
                        response.rx_origin = CanRxOrigin::LocalHost;
                }
                else
#endif
                {
                    response.data[6] = 0x34;
                    response.data[7] = 0x12;
                }
                // The current coordinate intentionally does not change on ACK.
            } else if (command == 0x9C || command == 0xA4) {
                response.data[1] = 25;
#ifdef KM3_TS5009_BENCH_TESTING
                if (test_peer_faults[index] >= 5 && test_peer_faults[index] <= 8) {
                    const int mode = test_peer_faults[index];
                    const int speed = mode == 6 ? 21 : 20;
                    response.data[4] = static_cast<std::uint8_t>(speed);
                }
                if (command == 0x9C && test_peer_faults[index] == 14) {
                    if (!test_coast_until_us[index])
                        test_coast_until_us[index] = BenchMicros() + 1500000;
                    if (BenchMicros() < test_coast_until_us[index])
                        response.data[4] = 21;
                }
                if (command == 0x9C && test_peer_faults[index] == 15)
                    response.data[4] = 21;
#endif
                if (command == 0xA4) {
                    std::uint32_t value = 0;
                    for (unsigned i = 0; i < 4; ++i)
                        value |= std::uint32_t(request.data[4 + i]) << (i * 8);
                    position_[index] = static_cast<std::int32_t>(value);
                }
            } else if (command == 0x92) {
#ifdef KM3_TS5009_BENCH_TESTING
                if (test_peer_faults[index] >= 5 && test_peer_faults[index] <= 8) {
                    const auto delta = test_peer_faults[index] == 7   ? 101
                                       : test_peer_faults[index] == 8 ? 1
                                                                      : 100;
                    position_[index] += jitter_[index] ? -delta : delta;
                    jitter_[index] = !jitter_[index];
                }
#endif
                const auto value = static_cast<std::uint64_t>(position_[index]);
                for (unsigned i = 0; i < 7; ++i) response.data[1 + i] = value >> (i * 8);
            } else if (command == 0x94) {
                const auto value =
                    static_cast<std::uint32_t>((position_[index] % 1296000 + 1296000) % 1296000);
                for (unsigned i = 0; i < 4; ++i) response.data[4 + i] = value >> (i * 8);
            } else if (command == 0x8C)
                response.data[1] = brake_[index] == 1 ? 0 : 1;
            else if (command == 0x90)
                response.data[2] = 1;
            else if (command == 0x30)
                response.data[2] = 10;
            else if (command == 0x33)
                response.data[4] = 100;
            else if (command == 0x37)
                response.data[7] = 0xAA;
            else
                return Status(ErrorCode::ECommandRejected);
            queue_.push_back(response);
            return Status::Ok();
        } catch (...) {
            return Status(ErrorCode::EInternal);
        }
    }
    Result<CanFrame> Receive(int) override {
#ifdef KM3_TS5009_BENCH_TESTING
        if (test_clock_us)
            test_clock_us += 100;
#endif
        if (queue_.empty())
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        auto value = queue_.front();
        queue_.pop_front();
        ++stats_.rx_frames;
        return Result<CanFrame>::Ok(value);
    }

private:
    std::string logical_ = "can-2";
    bool open_ = false;
    CanBusStats stats_{};
    std::array<std::int64_t, 32> position_ = [] {
        std::array<std::int64_t, 32> a{};
        a.fill(100000);
        return a;
    }();
    std::array<bool, 32> running_ = [] {
        std::array<bool, 32> a{};
        a.fill(true);
        return a;
    }();
#ifdef KM3_TS5009_BENCH_TESTING
    std::array<bool, 32> jitter_{}, fault_cleared_{};
#endif
    std::array<MotorStateProfile, 32> profiles_{};
    std::array<int, 32> brake_{};
    std::deque<CanFrame> queue_;
};

Json Raw(const Sample& sample) {
    std::ostringstream bytes;
    for (unsigned i = 0; i < sample.raw.dlc && i < sample.raw.data.size(); ++i) {
        if (i)
            bytes << ' ';
        bytes << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
              << unsigned(sample.raw.data[i]);
    }
    return {{"valid", sample.valid},       {"received_mono_us", sample.received_mono_us},
            {"id", sample.raw.id},         {"id_hex", Hex(sample.raw.id, 3)},
            {"dlc", sample.raw.dlc},       {"extended", sample.raw.extended},
            {"remote", sample.raw.remote}, {"fd", sample.raw.fd},
            {"hex", bytes.str()},          {"retained_raw_is_current", sample.valid}};
}
// Bounded, allocation-free per-call HAL admission audit. Eight reserved slots
// remain available for best-effort stop after a normal-audit overflow.
class TraceCan final : public ICanDevice {
public:
    struct Entry {
        CanFrame frame{};
        std::uint64_t mono_us = 0;
        int error = 0;
        bool attempted = false;
        std::uint64_t receive_sequence = 0;
    };
    explicit TraceCan(ICanDevice& inner) : inner_(inner) {}
    void Reset() noexcept {
        count_ = 0;
        overflow_ = false;
        rx_count_ = 0;
        rx_overflow_ = false;
        rx_armed_ = false;
        ++sequence_;
    }
    bool Overflow() const noexcept { return overflow_; }
    Json Audit() const {
        Json rows = Json::array();
        for (size_t i = 0; i < count_; ++i) {
            Sample sample{};
            sample.valid = true;
            sample.raw = entries_[i].frame;
            auto row = Raw(sample);
            row["mono_us"] = entries_[i].mono_us;
            row["receive_sequence"] = entries_[i].receive_sequence;
            row["hal_error"] = entries_[i].error;
            row["send_attempted"] = entries_[i].attempted;
            row["hal_accepted"] = entries_[i].attempted && entries_[i].error == 0;
            rows.push_back(row);
        }
        Json rx_rows = Json::array();
        for (size_t i = 0; i < rx_count_; ++i) {
            Sample sample{};
            sample.valid = true;
            sample.raw = rx_entries_[i].frame;
            auto row = Raw(sample);
            row["rx_origin"] = sample.raw.rx_origin == CanRxOrigin::Bus ? "bus"
                               : sample.raw.rx_origin == CanRxOrigin::LocalHost ? "local_host"
                                                                                : "unknown";
            row["request_id"] = rx_request_ids_[i];
            row["mono_us"] = rx_entries_[i].mono_us;
            row["receive_sequence"] = rx_entries_[i].receive_sequence;
            rx_rows.push_back(row);
        }
        return {{"mechanical_zero_rx", {{"records", rx_rows}, {"overflow", rx_overflow_}}},
                {"call_sequence", sequence_},
                {"overflow", overflow_},
                {"capacity", entries_.size()},
                {"records", rows},
                {"meaning", "HAL admission/attempt, not electrical delivery"}};
    }
    const std::string& LogicalName() const noexcept override { return inner_.LogicalName(); }
    CanBackend Backend() const noexcept override { return inner_.Backend(); }
    CanCapabilities Capabilities() const override { return inner_.Capabilities(); }
    Status Open() noexcept override { return inner_.Open(); }
    Status Close() noexcept override { return inner_.Close(); }
    bool IsOpen() const noexcept override { return inner_.IsOpen(); }
    DeviceStatus StatusOf() const override { return inner_.StatusOf(); }
    Status SetFilters(const std::vector<CanFilter>& filters) override {
        return inner_.SetFilters(filters);
    }
    CanBusStats Stats() const override { return inner_.Stats(); }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
    Result<CanFrame> Receive(int timeout) override {
        ++receive_sequence_;
        auto result = inner_.Receive(timeout);
        if (rx_armed_ && result.ok()) {
            if (rx_count_ == rx_entries_.size()) {
                rx_overflow_ = true;
            } else {
                auto& entry = rx_entries_[rx_count_];
                entry.frame = result.value();
                entry.mono_us = MonotonicUs() - rx_start_us_;
                entry.receive_sequence = receive_sequence_;
                rx_request_ids_[rx_count_++] = rx_request_id_;
            }
        }
        return result;
    }
    Status Send(const CanFrame& frame) noexcept override {
        rx_armed_ = false;
        const bool stop = frame.dlc == 8 && frame.data[0] == 0x81;
        if (count_ >= entries_.size() || (!stop && count_ >= entries_.size() - 8)) {
            overflow_ = true;
            return Status(ErrorCode::EDeviceBusy);  // no unaudited send occurs
        }
        auto& entry = entries_[count_++];
        entry = Entry{};
        entry.frame = frame;
        entry.receive_sequence = receive_sequence_;
        entry.mono_us = MonotonicUs();
        entry.attempted = true;
        const auto status = inner_.Send(frame);
        entry.error = int(status.code());
        if (frame.dlc == 8 && frame.data[0] == 0x19) {
            rx_request_id_ = frame.id;
            rx_start_us_ = entry.mono_us;
            rx_armed_ = true;
        }
        return status;
    }

private:
    ICanDevice& inner_;
    // Four-node close: up to 4 STOPs, 8 baseline + 22 extra Safety
    // cycles, and 24 brake-related sends, with 8 slots reserved for STOP.
    std::array<Entry, 160> entries_{};
    size_t count_ = 0;
    std::uint64_t sequence_ = 0;
    std::uint64_t receive_sequence_ = 0;
    bool overflow_ = false;
    std::array<Entry, 12> rx_entries_{};
    std::array<std::uint32_t, 12> rx_request_ids_{};
    size_t rx_count_ = 0;
    std::uint32_t rx_request_id_ = 0;
    std::uint64_t rx_start_us_ = 0;
    bool rx_overflow_ = false;
    bool rx_armed_ = false;
};

const char* BrakeText(BrakeState brake) {
    return brake == BrakeState::Applied ? "刹住" : brake == BrakeState::Released ? "释放" : "未知";
}
struct Initial {
    std::optional<std::int64_t> origin;
    BrakeState brake = BrakeState::Unknown;
    std::optional<std::uint8_t> motor_state;
};
bool ManagedArrivalTimedOutAndHeld(const NodeSnapshot& snapshot) {
    return snapshot.last_error == ErrorCode::ECommandTimeout &&
           snapshot.abort_reason == AbortReason::Timeout && snapshot.automatic_brake_confirmed &&
           !snapshot.automatic_brake_pending && !snapshot.isolated && !snapshot.brake_tainted &&
           snapshot.brake_sample.valid && snapshot.brake == BrakeState::Applied;
}
class Session {
public:
    Session(Parsed parsed, bool mock, bool readonly)
        : parsed_(std::move(parsed)), mock_(mock), readonly_(readonly),
          owner_(std::this_thread::get_id()) {
        if (mock_)
            real_bus_ = std::make_unique<MockPeer>(parsed_.driver);
        else {
            BusEndpoint endpoint{};
            endpoint.logical = "can-2";
            endpoint.device = "can1";
            endpoint.protocol = "raw";
            endpoint.baudrate = parsed_.bitrate;
            // This session exclusively constructs/owns this concrete HAL. The
            // false mode sets CAN_RAW_LOOPBACK=0 and leaves RECV_OWN_MSGS=false.
            // A caller-supplied evidence string alone never selects this policy.
            real_bus_ = std::make_unique<SocketCanDevice>(endpoint, false);
        }
        // MockPeer has no TX echo path; this is mock-only provenance. Real mode
        // relies on the concrete HAL no-own-TX contract above, not a field claim.
        parsed_.driver.rx_origin_policy = RxOriginPolicy::NoLocalTxReception;
        bus_ = std::make_unique<TraceCan>(*real_bus_);
        trace_ = static_cast<TraceCan*>(bus_.get());
        controller_ = std::make_unique<Controller>(*bus_, parsed_.driver, BenchMicros);
        Require(controller_->Validate().ok(), "驱动配置验证失败，请检查台架范围与原有软件限位");
        if (!parsed_.log_dir.empty()) {
            std::filesystem::create_directories(parsed_.log_dir);
            log_.open(std::filesystem::path(parsed_.log_dir) / "bench.jsonl", std::ios::app);
            Require(log_.good(), "日志文件无法打开");
        }
        const auto status = bus_->Open();
        if (!status.ok())
            throw std::runtime_error("CAN打开失败，错误=" + std::to_string(int(status.code())));
        Record({{"event", "created"},
                {"mock", mock_},
                {"readonly", readonly_},
                {"config", parsed_.document}});
    }
    ~Session() noexcept {
        if (!closed_) {
            EmergencyStopNoexcept(true);
            if (bus_)
                try {
                    (void)bus_->Close();
                } catch (...) {
                }
        }
    }
    // No JSON, strings, logging or allocation. Preserve the original failure in
    // Guard; these fixed fields record only the best-effort stop disposition.
    void EmergencyStopNoexcept(bool = false) noexcept {
        if (readonly_ || !controller_)
            return;
        emergency_invoked_ = true;
        blocked_ = true;
        for (const auto& config : parsed_.driver.nodes) {
            const auto index = unsigned(config.node_id) - 1;
            try {
                if (emergency_attempted_[index])
                    continue;
                emergency_attempted_[index] = true;
                const auto stopped = controller_->RequestStop(config.node_id);
                emergency_sent_[index] = stopped.ok() && stopped.value().sent;
                emergency_error_[index] = int(stopped.code());
            } catch (...) {
                emergency_error_[index] = kInternal;
            }
        }
    }
    void InputRejectionNoexcept() noexcept { exception_error_ = kInvalid; }
    void ExceptionStopNoexcept() noexcept {
        exception_error_ = kInternal;
        if (control_attempted_)
            EmergencyStopNoexcept();
    }
    void CleanupExceptionNoexcept() noexcept {
        exception_error_ = kInternal;
        close_result_ = kInternal;
        EmergencyStopNoexcept(true);
    }
    void Owner() const {
        Require(owner_ == std::this_thread::get_id(), "C ABI必须由创建线程串行调用");
    }
    int Refresh(unsigned node, bool full, bool reset_audit = true) {
        Owner();
        Require(!closed_, "会话已关闭");
        Require(Node(node) != nullptr, "节点不属于配置");
        if (reset_audit)
            trace_->Reset();
        // A session fault ends ordinary CAN IO, including manual refresh and
        // automatic polling of otherwise healthy nodes. Reset the per-call audit
        // before rejection so callers can verify this attempt transmitted nothing.
        const auto current = controller_->Snapshot(static_cast<std::uint8_t>(node));
        const bool group_stop_followup =
            !full && current.ok() && current.value().managed_group_member &&
            current.value().automatic_brake_pending && !current.value().isolated &&
            !current.value().brake_tainted;
        Require(!blocked_ || group_stop_followup,
                "会话因故障已锁止，仅允许健康联动节点停止后的安全观察");
        auto result = controller_->Refresh(node, full ? RefreshKind::Full : RefreshKind::Safety);
        if (trace_->Overflow())
            EmergencyStopNoexcept();
        for (const auto& config : parsed_.driver.nodes) Capture(config.node_id);
        if (!result.ok() && result.code() != ErrorCode::EDeviceBusy)
            blocked_ = true;
        cached_stats_ = bus_->Stats();
        Record({{"event", "refresh"},
                {"node_id", node},
                {"full", full},
                {"error", int(result.code())},
                {"snapshot", Snapshot()}});
        return int(result.code());
    }
    int RefreshPeerSample(unsigned node, unsigned field) {
        Owner();
        Require(!closed_, "会话已关闭");
        Require(Node(node) != nullptr && field <= 3, "旁观采样参数无效");
        trace_->Reset();
        Require(!blocked_, "会话因故障已锁止，禁止旁观采样");
        const auto result = controller_->RefreshPeerSample(static_cast<std::uint8_t>(node),
                                                           static_cast<std::uint8_t>(field));
        if (trace_->Overflow())
            EmergencyStopNoexcept();
        for (const auto& config : parsed_.driver.nodes) Capture(config.node_id);
        cached_stats_ = bus_->Stats();
        if (log_.is_open()) {
            // Keep optional polling logs proportional to this one transaction.
            // A failed attempt may retain an older invalid sample; its original
            // timestamp is preserved. An absent observation is null.
            Json sample = nullptr;
            const auto observed = controller_->Snapshot(static_cast<std::uint8_t>(node));
            if (observed.ok()) {
                const auto& value = observed.value();
                const Sample* selected = field == 0 ? &value.status1_sample
                                       : field == 1 ? &value.status2_sample
                                       : field == 2 ? &value.brake_sample
                                                    : &value.multi_angle_sample;
                if (selected->received_mono_us != 0)
                    sample = Raw(*selected);
            }
            Record({{"event", "peer_sample"},
                    {"node_id", node},
                    {"field", field},
                    {"error", int(result.code())},
                    {"sample", std::move(sample)},
                    {"tx_audit", trace_->Audit()},
                    {"peer_timeout_node_mask", controller_->PeerTimeoutNodeMask()},
                    {"peer_control_locked", controller_->PeerTimeoutNodeMask() != 0},
                    {"control_quarantined", blocked_}});
        }
        return int(result.code());
    }
    Json Snapshot() const {
        Owner();
        Json rows = Json::array();
        for (const auto& config : parsed_.driver.nodes) {
            const auto result = controller_->Snapshot(config.node_id);
            if (!result.ok())
                continue;
            const auto& value = result.value();
            const auto travel = config.travel_mm_per_output_rev;
            const auto to_mm = [travel](double degrees) { return degrees / 360 * travel; };
            Json samples = {
                {"0x9A", Raw(value.status1_sample)},      {"0x9C", Raw(value.status2_sample)},
                {"0x90", Raw(value.encoder_sample)},      {"0x92", Raw(value.multi_angle_sample)},
                {"0x94", Raw(value.single_angle_sample)}, {"0x8C", Raw(value.brake_sample)},
                {"0x30", Raw(value.pid_sample)},          {"0x33", Raw(value.acceleration_sample)},
                {"0x37", Raw(value.max_torque_sample)}};
            Json errors = Json::array();
            if (value.status1.undervoltage)
                errors.push_back("欠压保护");
            if (value.status1.overtemperature)
                errors.push_back("过温保护");
            if (value.status1.unknown_error_bits)
                errors.push_back("未定义错误位");
            auto initial = initial_.find(config.node_id);
            Json origin = nullptr, origin_output = nullptr, delta = nullptr;
            if (initial != initial_.end() && initial->second.origin) {
                origin = *initial->second.origin;
                origin_output = static_cast<double>(*initial->second.origin -
                                                    value.session_zero_raw.value_or(0)) *
                                0.01 / config.reduction_ratio * static_cast<int>(config.direction);
                if (value.multi_angle_sample.valid)
                    delta = *initial->second.origin - value.multi_angle_raw;
            }
            Json row = {
                {"node_id", config.node_id},
                {"request_id", 0x140u + config.node_id},
                {"request_id_hex", Hex(0x140u + config.node_id, 3)},
                {"role", config.role == Role::Brush     ? "毛刷"
                         : config.role == Role::Scraper ? "刮条"
                                                        : "未分配（毛刷/刮条待定）"},
                {"side", config.side == Side::Left    ? "左"
                         : config.side == Side::Right ? "右"
                                                      : "未分配"},
                {"reduction_ratio", value.reduction_ratio},
                {"direction", int(value.direction)},
                {"ratio_field_verified", value.ratio_field_verified},
                {"direction_field_verified", value.direction_field_verified},
                {"isolated", value.isolated},
                {"motion_active", value.motion_active},
                {"managed_group_member", value.managed_group_member},
                {"automatic_brake_pending", value.automatic_brake_pending},
                {"automatic_brake_used", value.automatic_brake_used},
                {"automatic_brake_confirmed", value.automatic_brake_confirmed},
                {"brake_tainted", value.brake_tainted},
                {"device_fault", value.device_fault},
                {"mechanical_zero_attempted", value.mechanical_zero_attempted},
                {"mechanical_zero_pending", value.mechanical_zero_pending},
                {"session_zero_raw",
                 value.session_zero_raw ? Json(*value.session_zero_raw) : Json(nullptr)},
                {"brake_ack_contract_verified", config.brake_ack_contract_verified},
                {"brake_ack_evidence", config.brake_ack_evidence},
                {"arrival_tolerance_raw", config.arrival_tolerance_raw},
                {"last_error", int(value.last_error)},
                {"abort_reason", int(value.abort_reason)},
                {"abort_stop_sent", value.abort_stop_sent},
                {"abort_stop_error", int(value.abort_stop_error)},
                {"temperature_c", value.status1.temperature_c},
                {"status2_temperature_c", value.status2.temperature_c},
                {"voltage_v", value.voltage_v},
                {"bus_current_a", value.bus_current_a},
                {"iq_raw", value.status2.iq_raw},
                {"iq_a", value.iq_a},
                {"speed_dps", value.status2.speed_dps},
                {"output_speed_dps", value.output_speed_dps},
                {"output_speed_mm_s", to_mm(value.output_speed_dps)},
                {"output_rpm", value.output_rpm},
                {"motor_state", value.status1.motor_state},
                {"motor_state_hex", Hex(value.status1.motor_state)},
                {"motor_state_profile",
                 config.motor_state_profile == MotorStateProfile::Pdf00Enabled10Disabled
                     ? "pdf_00_10"
                     : "firmware_20_30"},
                {"state_profile_evidence", config.state_profile_evidence},
                {"motor_state_known", value.motor_state_known},
                {"motor_enabled", value.motor_enabled},
                {"motor_state_label", !value.motor_state_known ? "未知"
                                      : value.motor_enabled    ? "开启"
                                                               : "关闭"},
                {"allow_identical_read_responses", config.allow_identical_read_responses},
                {"rx_origin_evidence", config.rx_origin_evidence},
                {"rx_origin_policy",
                 mock_ ? "MockPeer无发送回显（仅模拟）" : "SocketCAN关闭本地回灌及自身接收"},
                {"identical_read_policy_label", config.allow_identical_read_responses
                                                    ? "允许同形只读应答（来源证据限定）"
                                                    : "拒绝同形应答"},
                {"error_state", value.status1.error},
                {"error_state_hex", Hex(value.status1.error)},
                {"error_labels", errors},
                {"encoder",
                 {{"position", value.encoder.position},
                  {"raw", value.encoder.raw},
                  {"offset", value.encoder.offset}}},
                {"multi_angle_raw", value.multi_angle_raw},
                {"motor_degrees", value.motor_degrees},
                {"output_degrees", value.output_degrees},
                {"output_position_mm", to_mm(value.output_degrees)},
                {"physical_output_degrees", value.physical_output_degrees},
                {"physical_position_mm", value.multi_angle_sample.valid
                                             ? Json(PhysicalMm(value.multi_angle_raw, config))
                                             : Json()},
                {"single_angle_raw", value.single_angle_raw},
                {"single_motor_degrees", value.single_motor_degrees},
                {"single_output_degrees", value.single_output_degrees},
                {"brake", BrakeText(value.brake)},
                {"pid", value.pid.values},
                {"acceleration_dps2", value.acceleration_dps2},
                {"cumulative_raw", value.cumulative_raw},
                {"session_cumulative_raw", value.session_cumulative_raw},
                {"emergency_stop_sent", emergency_sent_[config.node_id - 1]},
                {"emergency_stop_error", emergency_error_[config.node_id - 1]},
                {"motion_target_raw", value.motion_target_raw},
                {"motion_target_output_degrees", value.motion_target_output_degrees},
                {"motion_target_mm", to_mm(value.motion_target_output_degrees)},
                {"origin_raw", origin},
                {"origin_output_degrees", origin_output},
                {"origin_mm", origin_output.is_null() ? Json() : Json(to_mm(origin_output))},
                {"max_relative_mm", RelativeLimitMm(config, travel)},
                {"range_controls_travel", value.RangeControlsTravel()},
                {"travel_mm_per_output_rev", travel},
                {"return_delta_raw", delta},
                {"jog_max_raw", config.jog_max_raw},
                {"jog_speed_dps", config.jog_speed_dps},
                {"cumulative_max_raw", config.cumulative_max_raw},
                {"range_min_mm", RangeEndpointMm(value, config, true)},
                {"range_max_mm", RangeEndpointMm(value, config, false)},
                {"range_requested_min_mm",
                 value.range_requested_mm ? Json(value.range_requested_mm->minimum) : Json()},
                {"range_requested_max_mm",
                 value.range_requested_mm ? Json(value.range_requested_mm->maximum) : Json()},
                {"soft_min_raw", config.soft_min_raw ? Json(*config.soft_min_raw) : Json(nullptr)},
                {"soft_max_raw", config.soft_max_raw ? Json(*config.soft_max_raw) : Json(nullptr)},
                {"samples", samples}};
            const auto& config_row = *std::find_if(
                parsed_.document.at("nodes").begin(), parsed_.document.at("nodes").end(),
                [&](const Json& item) { return item.at("node_id") == config.node_id; });
            row["field_verified"] = config_row.value("field_verified", Json::object());
            row["configuration"] = config_row;
            // Effective defaults must remain visible even for a minimal config.
            row["configuration"]["motor_state_profile"] = row["motor_state_profile"];
            row["configuration"]["state_profile_evidence"] = config.state_profile_evidence;
            row["configuration"]["allow_identical_read_responses"] =
                config.allow_identical_read_responses;
            row["configuration"]["rx_origin_evidence"] = config.rx_origin_evidence;
            row["configuration"]["brake_ack_contract_verified"] =
                config.brake_ack_contract_verified;
            row["configuration"]["brake_ack_evidence"] = config.brake_ack_evidence;
            row["configuration"]["arrival_tolerance_raw"] = config.arrival_tolerance_raw;
            row["configuration"]["travel_mm_per_output_rev"] = travel;
            row["stationary_speed_dps"] = config.stationary_speed_dps;
            row["overspeed_instant_percent"] = config.overspeed_instant_percent;
            row["overspeed_sustained_percent"] = config.overspeed_sustained_percent;
            row["overspeed_sustain_ms"] = config.overspeed_sustain_ms;
            for (const char* key : {"stationary_speed_dps", "overspeed_instant_percent",
                                    "overspeed_sustained_percent", "overspeed_sustain_ms"})
                row["configuration"][key] = row[key];
            row["configuration_notice"] = "配置值，未现场核实的项不得当作实测";
            rows.push_back(row);
        }
        const auto stats = cached_stats_;
        return {{"abi_version", 1},
                {"mock", mock_},
                {"readonly", readonly_},
                {"closed", closed_},
                {"bus", "can-2"},
                {"interface", "can1"},
                {"bitrate", parsed_.bitrate},
                {"bitrate_source",
                 parsed_.document.value("bitrate_source", std::string("配置值，未现场核实"))},
                {"emergency_invoked", emergency_invoked_},
                {"control_quarantined", blocked_},
                {"peer_control_locked", controller_->PeerTimeoutNodeMask() != 0},
                {"peer_timeout_node_mask", controller_->PeerTimeoutNodeMask()},
                {"peer_feedback_notice",
                 controller_->PeerTimeoutNodeMask() != 0
                     ? "旁观节点采样超时；该节点状态未知，禁止新控制，运动节点继续安全观察"
                     : "旁观采样按节点记录；缓存过期不代表已证实物理失联"},
                {"exception_error", exception_error_},
                {"nodes", rows},
                {"managed_group_mask", controller_->ManagedGroupMask()},
                {"last_action", last_action_},
                {"tx_audit", trace_->Audit()},
                {"tx_count", stats.tx_frames},
                {"rx_count", stats.rx_frames},
                {"exit", exit_}};
    }
    int Action(unsigned node, unsigned action, std::int64_t delta, unsigned speed,
               unsigned confirmation) {
        Owner();
        Require(!closed_, "会话已关闭");
        trace_->Reset();
        const auto* config = Node(node);
        if (action == KM3_TS5009_CLEAR_FAULT || action == KM3_TS5009_SET_MECHANICAL_ZERO ||
            action == KM3_TS5009_SET_SESSION_ZERO)
            return Maintenance(node, action, delta, speed, confirmation);
        Require(!readonly_, "只读会话禁止所有控制动作");
        Require(config != nullptr, "节点不属于配置");
        Require(!blocked_ || action == KM3_TS5009_STOP, "会话已锁止，仅可停止");
        Result<ActionResult> result = Result<ActionResult>::Err(ErrorCode::EInvalidRequest);
        if (action == KM3_TS5009_STOP)
            result = controller_->RequestStop(node);
        else if (action == KM3_TS5009_RUN) {
            Require(confirmation == 1, "开启电机需要一次确认");
            control_attempted_ = true;
            result = controller_->Run(node);
        } else if (action == KM3_TS5009_BRAKE_APPLY || action == KM3_TS5009_BRAKE_RELEASE) {
            Require(confirmation == 1, "抱闸操作需要一次确认");
            control_attempted_ = true;
            result = controller_->SetBrake(node, action == KM3_TS5009_BRAKE_APPLY
                                                     ? BrakeState::Applied
                                                     : BrakeState::Released);
        } else if (action == KM3_TS5009_BRAKE_TOGGLE) {
            if (confirmation == 1 && delta == 0 && speed == 0) {
                control_attempted_ = true;
                result = controller_->ToggleBrake(config->node_id);
            }
        } else if (action == KM3_TS5009_JOG || action == KM3_TS5009_RETURN_ORIGIN) {
            const bool returning = action == KM3_TS5009_RETURN_ORIGIN;
            if (returning) {
                Require(initial_[node].origin.has_value(), "起点尚未采集");
                const auto target = *initial_[node].origin;
                const auto cached = controller_->Snapshot(config->node_id);
                Require(cached.ok(), "节点快照不可用");
                if ((cached.value().range_min_raw && target < *cached.value().range_min_raw) ||
                    (cached.value().range_max_raw && target > *cached.value().range_max_raw)) {
                    DescribeRangeRejection(node);
                    return kRejected;
                }
                const int refresh = Refresh(node, false, false);
                if (refresh)
                    return refresh;
                const auto state = controller_->Snapshot(config->node_id);
                Require(state.ok() && state.value().multi_angle_sample.valid, "当前位置未知");
                delta = target - state.value().multi_angle_raw;
            }
            // ABI guard is independent of the Controller safety gate; use unsigned
            // magnitude without overflowing INT64_MIN. No action bypasses budgets.
            const auto magnitude =
                delta < 0 ? std::uint64_t(-(delta + 1)) + 1 : std::uint64_t(delta);
            Require(magnitude <= KM3_TS5009_JOG_MAX_RAW && magnitude <= config->jog_max_raw,
                    "单次点动超过18000raw或配置上限");
            Require(speed > 0 && speed <= KM3_TS5009_SPEED_MAX_DPS &&
                        speed <= KM3_TS5009_A4_MAX_DPS,
                    "速度超过72000dps或A4字段65535dps上限");
            const auto snapshot = controller_->Snapshot(config->node_id);
            Require(snapshot.ok(), "节点快照不可用");
            Require(snapshot.value().session_cumulative_raw <= KM3_TS5009_TOTAL_MAX_RAW &&
                        magnitude <=
                            KM3_TS5009_TOTAL_MAX_RAW - snapshot.value().session_cumulative_raw,
                    "会话累计点动超过4608000raw");
            control_attempted_ = true;
            bool range_violation = false;
            result = returning
                         ? controller_->SubmitAbsolute(config->node_id, *initial_[node].origin,
                                                       speed, &range_violation)
                         : controller_->SubmitJog(config->node_id, delta, speed, &range_violation);
            if (range_violation)
                DescribeRangeRejection(node);
        } else
            Require(false, "未知动作，禁止原始命令");
        if (!result.ok() && (result.code() == ErrorCode::ECommandTimeout ||
                             result.code() == ErrorCode::EDeviceOffline ||
                             result.code() == ErrorCode::EDeviceError))
            blocked_ = true;
        if (trace_->Overflow())
            EmergencyStopNoexcept();
        if (result.ok() && result.value().sent && action == KM3_TS5009_JOG)
            TestFailure(1);
        last_action_ = {{"action_seq", ++action_seq_},
                        {"node_id", node},
                        {"action", action},
                        {"requested_delta_raw", delta},
                        {"speed_dps", speed},
                        {"confirmation", confirmation},
                        {"error", int(result.code())},
                        {"source", action == KM3_TS5009_RUN
                                       ? "用户o输入并确认；本轮禁止0x80，无法恢复关闭态"
                                       : "用户界面输入"}};
        if (result.ok()) {
            last_action_["sent"] = result.value().sent;
            last_action_["observation_confirmed"] = result.value().observation_confirmed;
            last_action_["target_raw"] = result.value().target_raw;
            last_action_["remaining_budget_raw"] = result.value().remaining_budget_raw;
        }
        if (action == KM3_TS5009_BRAKE_TOGGLE) {
            const bool confirmed = result.ok() && result.value().observation_confirmed &&
                                   result.value().confirmed_brake != BrakeState::Unknown;
            last_action_["observation_confirmed"] = confirmed;
            last_action_["brake"] =
                confirmed ? Json(BrakeText(result.value().confirmed_brake)) : Json();
        }
        Capture(node);
        cached_stats_ = bus_->Stats();
        Record({{"event", "action"}, {"result", last_action_}, {"snapshot", Snapshot()}});
        return int(result.code());
    }
    int ValidateOutputMotion(unsigned node, unsigned absolute, double angle, double speed) const {
        Owner();
        Require(!closed_, "会话已关闭");
        Require(Node(node) != nullptr, "节点不属于配置");
        Require(absolute <= 1, "绝对标志必须为0或1");
        bool range_violation = false;
        const auto result = controller_->ValidateOutputMotion(
            static_cast<std::uint8_t>(node), absolute == 1, angle, speed, &range_violation);
        if (range_violation)
            DescribeRangeRejection(node);
        return int(result.code());
    }
    int MoveOutput(unsigned node, unsigned absolute, double angle, double speed) {
        Owner();
        Require(!closed_, "会话已关闭");
        Require(!readonly_, "只读会话禁止所有控制动作");
        Require(!blocked_, "会话已锁止，仅可停止");
        trace_->Reset();
        const auto valid = ValidateOutputMotion(node, absolute, angle, speed);
        if (valid)
            return valid;
        control_attempted_ = true;
        bool range_violation = false;
        const auto result = controller_->SubmitOutputMotion(
            static_cast<std::uint8_t>(node), absolute == 1, angle, speed, &range_violation);
        if (range_violation)
            DescribeRangeRejection(node);
        if (!result.ok() && (result.code() == ErrorCode::ECommandTimeout ||
                             result.code() == ErrorCode::EDeviceOffline ||
                             result.code() == ErrorCode::EDeviceError))
            blocked_ = true;
        for (const auto& configured : parsed_.driver.nodes) Capture(configured.node_id);
        if (trace_->Overflow())
            EmergencyStopNoexcept();
        if (result.ok() && result.value().sent)
            TestFailure(1);
        last_action_ = {{"action_seq", ++action_seq_}, {"node_id", node},
                        {"action", "output_motion"},   {"absolute", absolute},
                        {"angle_degrees", angle},      {"speed_degrees_s", speed},
                        {"error", int(result.code())}, {"source", "用户界面输入"}};
        if (result.ok()) {
            last_action_["sent"] = result.value().sent;
            last_action_["observation_confirmed"] = result.value().observation_confirmed;
            last_action_["target_raw"] = result.value().target_raw;
            last_action_["remaining_budget_raw"] = result.value().remaining_budget_raw;
        }
        cached_stats_ = bus_->Stats();
        Record({{"event", "output_motion"}, {"result", last_action_}, {"snapshot", Snapshot()}});
        return int(result.code());
    }
    int ValidateLinearMotion(unsigned node, unsigned absolute, double mm, double mm_s) const {
        LinearMotion motion;
        return PrepareLinearMotion(node, absolute, mm, mm_s, motion);
    }
    int MoveLinear(unsigned node, unsigned absolute, double mm, double mm_s) {
        Owner();
        Require(!closed_, "会话已关闭");
        Require(!readonly_, "只读会话禁止所有控制动作");
        Require(!blocked_, "会话已锁止，仅可停止");
        trace_->Reset();
        LinearMotion motion;
        const auto valid = PrepareLinearMotion(node, absolute, mm, mm_s, motion);
        bool range_violation = false;
        const auto submit = [&]() -> Result<ActionResult> {
            if (valid)
                return Result<ActionResult>::Err(static_cast<ErrorCode>(valid));
            control_attempted_ = true;
            return controller_->SubmitManagedOutputMotion(
                static_cast<std::uint8_t>(node), absolute == 1, motion.output_degrees,
                motion.output_degrees_s, motion.requested_raw, &range_violation);
        };
        const auto result = submit();
        if (range_violation)
            DescribeRangeRejection(node);
        const Json encoded_position =
            result.ok() && result.value().encoded_input_raw
                ? Json(PhysicalMm(*result.value().encoded_input_raw, *Node(node)))
                : Json();
        FinishLinearAction(node, result, "linear_motion",
                           {{"absolute", absolute},
                            {"requested_position_mm", mm},
                            {"requested_speed_mm_s", mm_s},
                            {"quantized_position_mm", encoded_position},
                            {"quantized_speed_mm_s", valid ? Json() : Json(motion.speed_mm_s)}});
        return int(result.code());
    }
    int MoveLinearGroup(unsigned mask, unsigned absolute, double mm, double mm_s) {
        Owner();
        Require(!closed_ && !readonly_ && !blocked_, "会话不可执行联动");
        trace_->Reset();
        std::vector<ManagedGroupTarget> targets;
        targets.reserve(parsed_.driver.nodes.size());
        Json members = Json::array();
        unsigned configured_mask = 0;
        int validation = 0;
        for (const auto& config : parsed_.driver.nodes) {
            configured_mask |= 1u << (config.node_id - 1);
            if (!(mask & (1u << (config.node_id - 1))))
                continue;
            LinearMotion motion;
            const auto error = PrepareLinearMotion(config.node_id, absolute, mm, mm_s, motion);
            if (!validation)
                validation = error;
            targets.push_back({config.node_id, absolute == 1, motion.output_degrees,
                               motion.output_degrees_s, motion.requested_raw});
            members.push_back({{"node_id", config.node_id}, {"sent", false}});
        }
        if (targets.size() < 2 || (mask & ~configured_mask))
            validation = kInvalid;
        std::uint32_t range_mask = 0;
        const auto result = [&]() -> Result<std::vector<ActionResult>> {
            if (validation)
                return Result<std::vector<ActionResult>>::Err(static_cast<ErrorCode>(validation));
            control_attempted_ = true;
            return controller_->SubmitManagedGroupMotionMany(targets, &range_mask);
        }();
        for (const auto& config : parsed_.driver.nodes)
            if (range_mask & (1u << (config.node_id - 1)))
                DescribeRangeRejection(config.node_id);
        const auto audit = trace_->Audit();
        for (size_t i = 0; i < members.size(); ++i) {
            if (result.ok()) {
                members[i]["sent"] = result.value()[i].sent;
                members[i]["target_raw"] = result.value()[i].target_raw;
            } else {
                // Failed aggregates have no complete receipt. Retain independently
                // audited A4 admission without claiming acknowledgement or arrival.
                for (const auto& entry : audit["records"])
                    if (entry["hex"].get<std::string>().rfind("A4 ", 0) == 0 &&
                        entry["id"].get<unsigned>() ==
                            0x140u + members[i]["node_id"].get<unsigned>() &&
                        entry["hal_accepted"] == true)
                        members[i]["sent"] = true;
            }
        }
        return FinishGroupAction(mask, result.code(), "linear_group_motion",
                                 {{"absolute", absolute},
                                  {"requested_position_mm", mm},
                                  {"requested_speed_mm_s", mm_s},
                                  {"members", members}});
    }
    int StopLinearGroup(unsigned mask) {
        Owner();
        Require(!closed_ && !readonly_, "会话不可执行联动停止");
        trace_->Reset();
        unsigned configured = 0;
        for (const auto& config : parsed_.driver.nodes) configured |= 1u << (config.node_id - 1);
        Require(mask && !(mask & ~configured), "联动停止节点掩码无效");
        const auto group = controller_->ManagedGroupMask();
        if (mask & group)
            mask |= group;
        control_attempted_ = true;
        const auto status = controller_->RequestManagedGroupStop(mask, true);
        Json members = Json::array();
        const auto audit = trace_->Audit();
        for (const auto& config : parsed_.driver.nodes) {
            if (!(mask & (1u << (config.node_id - 1))))
                continue;
            bool sent = false;
            for (const auto& entry : audit["records"])
                if (entry["id"].get<unsigned>() == 0x140u + config.node_id &&
                    entry["hex"].get<std::string>().rfind("81 ", 0) == 0 &&
                    entry["hal_accepted"] == true)
                    sent = true;
            members.push_back({{"node_id", config.node_id}, {"sent", sent}});
        }
        return FinishGroupAction(mask, status.code(), "linear_group_stop", {{"members", members}});
    }
    int ToggleGroupBrake(unsigned mask) {
        Owner();
        Require(!closed_, "会话已关闭");
        trace_->Reset();
        GroupBrakeResult result{};
        if (readonly_ || blocked_) {
            result.error = ErrorCode::ECommandRejected;
        } else {
            result = controller_->ToggleGroupBrake(mask);
        }
        Json members = Json::array();
        for (const auto& config : parsed_.driver.nodes) {
            if (!(mask & (1u << (config.node_id - 1))))
                continue;
            const auto& member = result.members[config.node_id - 1];
            control_attempted_ |= member.write_attempted;
            if (member.write_attempted && result.error != ErrorCode::Ok)
                blocked_ = true;  // A partial group may now have mismatched brakes.
            members.push_back({{"node_id", config.node_id},
                               {"write_attempted", member.write_attempted},
                               {"sent", member.sent},
                               {"observation_confirmed", member.observation_confirmed},
                               {"brake", BrakeText(member.brake)}});
        }
        return FinishGroupAction(mask, result.error, "group_brake_toggle",
                                 {{"brake", BrakeText(result.target)}, {"members", members}});
    }
    int SetGroupMechanicalZero(unsigned mask, unsigned confirmation) {
        Owner();
        Require(!closed_, "会话已关闭");
        trace_->Reset();
        using Phase = GroupMechanicalZeroPhase;
        GroupMechanicalZeroResult result{};
        if (readonly_ || blocked_) {
            result.error = ErrorCode::ECommandRejected;
            result.phase = Phase::Eligibility;
            last_error = readonly_ ? "只读会话禁止写机械零点" : "会话控制已锁止";
        } else {
            result = controller_->SetGroupMechanicalZero(mask, confirmation == 1);
        }

        // Lock before assembling the receipt. Even a failed HAL Send might
        // have reached the drive. Never retry or release any group brake.
        for (const auto& member : result.members) {
            control_attempted_ |= member.write_attempted;
            if (member.write_attempted && result.error != ErrorCode::Ok)
                blocked_ = true;
        }

        Json members = Json::array();
        for (const auto& config : parsed_.driver.nodes) {
            if (!(mask & (1u << (config.node_id - 1))))
                continue;
            const auto& member = result.members[config.node_id - 1];
            members.push_back({{"node_id", config.node_id},
                               {"error", int(member.error)},
                               {"write_attempted", member.write_attempted},
                               {"sent", member.sent},
                               {"reply_confirmed", member.reply_confirmed},
                               {"pending_repower", member.reply_confirmed},
                               {"reply_layout", MechanicalZeroLayoutJson(member.reply_layout)},
                               {"encoder_offset",
                                member.encoder_offset ? Json(*member.encoder_offset) : Json(nullptr)}});
        }
        Json receipt = {{"members", members}, {"confirmation", confirmation}};
        if (result.failed_node)
            receipt["failed_node"] = result.failed_node;
        switch (result.phase) {
        case Phase::None:
            break;
        case Phase::Range:
            receipt["phase"] = "range";
            last_error = "节点 " + std::to_string(result.failed_node) +
                         " 已配置原始计数限位，禁止整组写机械零点；可使用会话置零";
            break;
        case Phase::Eligibility:
            receipt["phase"] = "eligibility";
            break;
        case Phase::Stability:
            receipt["phase"] = "stability";
            break;
        case Phase::Freshness:
            receipt["phase"] = "freshness";
            break;
        case Phase::Write:
            receipt["phase"] = "write";
            break;
        }
        return FinishGroupAction(mask, result.error, "group_mechanical_zero", std::move(receipt));
    }
    int FinishGroupAction(unsigned mask, ErrorCode code, const char* event, Json receipt) {
        if (code == ErrorCode::ECommandTimeout || code == ErrorCode::EDeviceOffline ||
            code == ErrorCode::EDeviceError)
            blocked_ = true;
        for (const auto& config : parsed_.driver.nodes) Capture(config.node_id);
        if (trace_->Overflow())
            EmergencyStopNoexcept();
        receipt.update({{"action_seq", ++action_seq_},
                        {"node_mask", mask},
                        {"action", event},
                        {"error", int(code)},
                        {"source", "用户界面输入"}});
        last_action_ = std::move(receipt);
        cached_stats_ = bus_->Stats();
        Record({{"event", event}, {"result", last_action_}, {"snapshot", Snapshot()}});
        return int(code);
    }
    int StopLinear(unsigned node) {
        Owner();
        Require(!closed_, "会话已关闭");
        Require(!readonly_, "只读会话禁止所有控制动作");
        const auto* config = Node(node);
        Require(config != nullptr, "节点不属于配置");
        if (controller_->ManagedGroupMask() & (1u << (node - 1)))
            return StopLinearGroup(1u << (node - 1));
        trace_->Reset();
        control_attempted_ = true;
        // A quarantined session may still send an independent STOP, but may
        // not start an ordinary read/write brake sequence.
        const auto result = blocked_ ? controller_->RequestStop(config->node_id)
                                     : controller_->RequestManagedStop(config->node_id);
        FinishLinearAction(node, result, "linear_stop", Json::object());
        return int(result.code());
    }
    int Close() {
        Owner();
        if (closed_)
            return close_result_;
        trace_->Reset();
        TestFailure(4);
        std::array<ActionResult, 32> stops{};
        std::array<int, 32> stop_errors{};
        const auto closing_group = readonly_ ? 0u : controller_->ManagedGroupMask();
        if (closing_group) {
            const auto status = controller_->RequestManagedGroupStop(closing_group);
            for (const auto& config : parsed_.driver.nodes)
                if (closing_group & (1u << (config.node_id - 1))) {
                    stop_errors[config.node_id - 1] = int(status.code());
                    // Aggregate success certifies every HAL STOP admission only.
                    stops[config.node_id - 1].sent = status.ok();
                }
        }
        // Stop ALL configured nodes before constructing any JSON or strings.
        // One stop failure cannot prevent independent attempts for other nodes.
        if (!readonly_)
            for (const auto& config : parsed_.driver.nodes) {
                const auto index = unsigned(config.node_id) - 1;
                if (closing_group & (1u << index))
                    continue;
                try {
                    const auto current = controller_->Snapshot(config.node_id);
                    const bool finish_managed =
                        !blocked_ && current.ok() && current.value().automatic_brake_used &&
                        !current.value().isolated && !current.value().brake_tainted &&
                        (current.value().motion_active || current.value().automatic_brake_pending);
                    const auto result = finish_managed
                                            ? controller_->RequestManagedStop(config.node_id)
                                            : controller_->RequestStop(config.node_id);
                    stop_errors[index] = int(result.code());
                    if (result.ok())
                        stops[index] = result.value();
                } catch (...) {
                    stop_errors[index] = kInternal;
                }
            }
        TestFailure(2);
        const auto stop_window_start = BenchMicros();
        constexpr std::uint64_t kCloseStopWindowUs = 5000000;  // Controller managed STOP limit.
        constexpr std::uint64_t kCloseObservationIntervalUs = 250000;
        // The observation budget is shared across all configured nodes.
        // TraceCan reserves room for a STOP even after ordinary traffic fills
        // the audit, and its capacity includes four-node cleanup.
        unsigned remaining_followups = 22;
        // Observe the active node first so another node cannot delay/steal its
        // monitoring budget. Two independent Safety cycles are confirmation,
        // never retries after a failed transaction. No movement is issued here.
        // An idle-node Safety refresh retains its public full-state contract: it
        // may finish that cycle's four reads after a known status fault. We stop
        // all later cycles/nodes/writes as soon as that refresh returns unsafe.
        std::array<unsigned, 32> order{};
        std::size_t order_size = 0;
        if (!readonly_)
            for (int priority : {0, 1, 2})
                for (const auto& node : parsed_.driver.nodes) {
                    const auto current = controller_->Snapshot(node.node_id);
                    if (current.ok() && (current.value().motion_active             ? 0
                                         : current.value().automatic_brake_pending ? 1
                                                                                   : 2) == priority)
                        order[order_size++] = node.node_id;
                }
        std::array<bool, 32> stable_stop{};
        std::array<int, 32> observation_errors{};
        observation_errors.fill(kRejected);
        // A prior session failure already ended ordinary bus operations. Stops
        // above still run for every node; closing must not query a healthy node
        // before reaching another node that was previously isolated.
        bool close_control_aborted = blocked_;
        if (close_control_aborted && !close_result_)
            close_result_ = kRejected;
        for (const auto& node : parsed_.driver.nodes)
            if (stop_errors[node.node_id - 1]) {
                close_control_aborted = true;
                if (!close_result_)
                    close_result_ = stop_errors[node.node_id - 1];
            }
        const auto safe_to_observe = [](const Result<NodeSnapshot>& sample) {
            return sample.ok() && !sample.value().isolated &&
                   (sample.value().last_error == ErrorCode::Ok ||
                    ManagedArrivalTimedOutAndHeld(sample.value()));
        };
        // Active siblings share one paced, bounded polling budget. Never drain
        // the entire window on the first member while its sibling is coasting.
        bool group_pending = closing_group != 0;
        while (group_pending && (!close_control_aborted || blocked_) &&
               remaining_followups >= order_size) {
            group_pending = false;
            for (std::size_t i = 0; i < order_size; ++i) {
                const auto id = static_cast<std::uint8_t>(order[i]);
                if (!(closing_group & (1u << (id - 1))))
                    continue;
                const auto before = controller_->Snapshot(id);
                if (blocked_ && (!before.ok() || !before.value().managed_group_member ||
                                 !before.value().automatic_brake_pending ||
                                 before.value().isolated || before.value().brake_tainted))
                    continue;
                --remaining_followups;
                const auto sample = controller_->Refresh(id, RefreshKind::Safety);
                if (!safe_to_observe(sample)) {
                    close_control_aborted = true;
                    observation_errors[id - 1] =
                        int(sample.ok() ? ErrorCode::EDeviceError : sample.code());
                    if (!close_result_)
                        close_result_ = observation_errors[id - 1];
                    break;
                }
                group_pending |= sample.value().automatic_brake_pending;
            }
            const auto now = BenchMicros();
            if (now < stop_window_start || now - stop_window_start >= kCloseStopWindowUs)
                break;
            if (group_pending)
                WaitForCloseObservation(std::min(kCloseObservationIntervalUs,
                                                 kCloseStopWindowUs - (now - stop_window_start)));
        }
        for (std::size_t i = 0; !close_control_aborted && i < order_size; ++i) {
            const auto id = static_cast<std::uint8_t>(order[i]);
            auto first = controller_->Refresh(id, RefreshKind::Safety);
            if (!safe_to_observe(first)) {
                observation_errors[id - 1] =
                    int(first.ok() ? ErrorCode::EDeviceError : first.code());
                close_control_aborted = true;
                if (!close_result_)
                    close_result_ = observation_errors[id - 1];
                break;
            }
            auto second = controller_->Refresh(id, RefreshKind::Safety);
            // Keep the two most recent cycles while waiting for managed Apply.
            // Space polls so coasting has time to settle. A node configured
            // with a shorter freshness limit gets one immediate confirmation
            // after a paced stationary sample; repeated drift still waits.
            const auto age_us = std::uint64_t(Node(id)->max_preflight_age.count()) * 1000;
            bool may_confirm_now = false;
            while (remaining_followups > 0 && safe_to_observe(second) &&
                   second.value().automatic_brake_pending) {
                const auto now = BenchMicros();
                if (now < stop_window_start || now - stop_window_start >= kCloseStopWindowUs)
                    break;
                if (may_confirm_now && age_us <= kCloseObservationIntervalUs &&
                    std::abs(int(second.value().status2.speed_dps)) <=
                        int(Node(id)->stationary_speed_dps)) {
                    may_confirm_now = false;
                } else {
                    const auto budget_us = kCloseStopWindowUs - (now - stop_window_start);
                    WaitForCloseObservation(std::min(kCloseObservationIntervalUs, budget_us));
                    may_confirm_now = true;
                }
                --remaining_followups;
                first = second;
                second = controller_->Refresh(id, RefreshKind::Safety);
            }
            observation_errors[id - 1] = int(second.code());
            if (!safe_to_observe(second)) {
                close_control_aborted = true;
                if (!close_result_)
                    close_result_ = int(second.ok() ? ErrorCode::EDeviceError : second.code());
                break;
            }
            const auto& a = first.value();
            const auto& b = second.value();
            if (ManagedArrivalTimedOutAndHeld(b)) {
                observation_errors[id - 1] = int(b.last_error);
                if (!close_result_)
                    close_result_ = int(b.last_error);
            }
            // Revalidate both cycles at one common time after the second cycle.
            // A snapshot's valid bit alone was only true at that snapshot's return.
            const auto now = BenchMicros();  // Production: MonotonicUs().
            const auto fresh = [=](const Sample& sample) {
                return sample.valid && sample.received_mono_us != 0 &&
                       now >= sample.received_mono_us && now - sample.received_mono_us <= age_us;
            };
            const auto complete = [&](const NodeSnapshot& cycle) {
                return fresh(cycle.status1_sample) && fresh(cycle.status2_sample) &&
                       fresh(cycle.brake_sample) && fresh(cycle.multi_angle_sample) &&
                       cycle.status1_sample.received_mono_us <=
                           cycle.status2_sample.received_mono_us &&
                       cycle.status2_sample.received_mono_us <=
                           cycle.brake_sample.received_mono_us &&
                       (cycle.brake_sample.received_mono_us <=
                            cycle.multi_angle_sample.received_mono_us ||
                        (cycle.automatic_brake_confirmed && !cycle.automatic_brake_pending &&
                         cycle.brake == BrakeState::Applied && !cycle.brake_tainted));
            };
            stable_stop[id - 1] =
                complete(a) && complete(b) &&
                b.status1_sample.received_mono_us >= a.multi_angle_sample.received_mono_us &&
                b.status2_sample.received_mono_us > a.status2_sample.received_mono_us &&
                b.multi_angle_sample.received_mono_us > a.multi_angle_sample.received_mono_us &&
                b.motor_state_known && b.status1.error == 0 &&
                std::abs(int(a.status2.speed_dps)) <= int(Node(id)->stationary_speed_dps) &&
                std::abs(int(b.status2.speed_dps)) <= int(Node(id)->stationary_speed_dps) &&
                (a.multi_angle_raw >= b.multi_angle_raw
                     ? std::uint64_t(a.multi_angle_raw) - std::uint64_t(b.multi_angle_raw)
                     : std::uint64_t(b.multi_angle_raw) - std::uint64_t(a.multi_angle_raw)) <=
                    Node(id)->arrival_tolerance_raw &&
                !b.motion_active && !b.automatic_brake_pending && !b.isolated;
            if (!stable_stop[id - 1]) {
                close_control_aborted = true;
                const auto error = b.automatic_brake_pending ? ErrorCode::ECommandTimeout
                                                             : ErrorCode::EDeviceError;
                if (b.automatic_brake_pending)
                    observation_errors[id - 1] = int(error);
                if (!close_result_)
                    close_result_ = int(error);
                break;
            }
        }
        Json reports = Json::array();
        if (!readonly_)
            for (const auto& node : parsed_.driver.nodes) {
                Json report = {{"node_id", node.node_id},
                               {"physical_stop_observed", false},
                               {"stability_observation", "未确认容差内稳定"},
                               {"stationary_speed_dps", node.stationary_speed_dps},
                               {"brake_restored", false},
                               {"position_restored", false},
                               {"arrival_tolerance_raw", node.arrival_tolerance_raw},
                               {"motor_state_restored", false}};
                const auto index = unsigned(node.node_id) - 1;
                report["stop_error"] = stop_errors[index];
                report["stop_sent"] = stops[index].sent;
                if (stop_errors[index])
                    close_result_ = stop_errors[index];
                report["observation_error"] = observation_errors[index];
                const auto current = controller_->Snapshot(node.node_id);
                const auto initial = initial_.find(node.node_id);
                if (initial != initial_.end() && initial->second.origin && current.ok()) {
                    report["initial_position_raw"] = *initial->second.origin;
                    report["final_position_raw"] = current.value().multi_angle_raw;
                    const auto a = *initial->second.origin;
                    const auto b = current.value().multi_angle_raw;
                    const auto distance = a >= b ? std::uint64_t(a) - std::uint64_t(b)
                                                 : std::uint64_t(b) - std::uint64_t(a);
                    report["position_restored"] = stable_stop[index] &&
                                                  !current.value().mechanical_zero_attempted &&
                                                  current.value().multi_angle_sample.valid &&
                                                  distance <= node.arrival_tolerance_raw;
                }
                if (!report["position_restored"].get<bool>() && !close_result_)
                    close_result_ = kRejected;
                if (stable_stop[index]) {
                    report["physical_stop_observed"] = true;
                    report["stability_observation"] = "容差内稳定";
                } else if (!close_result_)
                    close_result_ = observation_errors[index] ? observation_errors[index]
                                                              : int(ErrorCode::EDeviceError);
                if (current.ok() && current.value().automatic_brake_used) {
                    const auto& value = current.value();
                    const bool hold_confirmed =
                        stable_stop[index] && !value.automatic_brake_pending &&
                        value.automatic_brake_confirmed && value.brake_sample.valid &&
                        value.brake == BrakeState::Applied && !value.brake_tainted;
                    const auto initial_brake =
                        initial == initial_.end() ? BrakeState::Unknown : initial->second.brake;
                    report["initial_brake"] = BrakeText(initial_brake);
                    report["final_brake"] = BrakeText(
                        value.brake_sample.valid && !value.brake_tainted ? value.brake
                                                                         : BrakeState::Unknown);
                    report["brake_restored"] =
                        hold_confirmed && initial_brake == BrakeState::Applied;
                    report["brake_hold_confirmed"] = hold_confirmed;
                    report["brake_write_needed"] = false;
                    report["brake_restore_notice"] = hold_confirmed
                                                         ? "已独立确认抱闸，退出时保持抱闸"
                                                         : "未确认抱闸，退出时不自动恢复初始状态";
                    if (!hold_confirmed && !close_result_)
                        close_result_ = kRejected;
                } else if (initial != initial_.end() &&
                           initial->second.brake != BrakeState::Unknown) {
                    report["initial_brake"] = BrakeText(initial->second.brake);
                    if (stable_stop[index] && current.ok() && current.value().brake_sample.valid &&
                        current.value().brake == initial->second.brake &&
                        !current.value().brake_tainted) {
                        report["brake_restored"] = true;
                        report["brake_write_needed"] = false;
                    } else if (current.ok() && current.value().mechanical_zero_attempted) {
                        report["brake_write_needed"] = false;
                        report["brake_restore_notice"] =
                            "本会话已尝试写机械零位；保持抱闸，不自动恢复释放";
                        if (!close_result_)
                            close_result_ = kRejected;
                    } else if (!close_control_aborted && stable_stop[index]) {
                        auto brake = controller_->SetBrake(node.node_id, initial->second.brake);
                        report["brake_write_needed"] = true;
                        report["brake_restore_error"] = int(brake.code());
                        report["brake_restore_sent"] = brake.ok() && brake.value().sent;
                        const auto restored = controller_->Snapshot(node.node_id);
                        const bool confirmed = brake.ok() && brake.value().observation_confirmed &&
                                               restored.ok() &&
                                               restored.value().brake_sample.valid &&
                                               !restored.value().brake_tainted &&
                                               restored.value().brake == initial->second.brake;
                        report["brake_restored"] = confirmed;
                        report["brake_restore_notice"] =
                            confirmed ? "已消费写ACK并独立读取匹配状态；适用已核实单回复契约"
                                      : "抱闸未独立确认复原，不猜测";
                        if (!confirmed) {
                            close_control_aborted = true;
                            if (!close_result_)
                                close_result_ = brake.ok() ? kRejected : int(brake.code());
                        }
                    } else {
                        report["brake_restore_notice"] = "停止确认失败，已中止后续普通读取与抱闸写";
                        if (!close_result_)
                            close_result_ = kRejected;
                    }
                } else {
                    report["brake_restore_notice"] = "初始抱闸未知，无法恢复，不猜测";
                    if (!close_result_)
                        close_result_ = kRejected;
                }
                if (stable_stop[index] && initial != initial_.end() &&
                    initial->second.motor_state && current.ok() &&
                    current.value().status1_sample.valid && current.value().motor_state_known) {
                    report["initial_motor_state"] = Hex(*initial->second.motor_state);
                    report["final_motor_state"] = Hex(current.value().status1.motor_state);
                    report["motor_state_restored"] =
                        current.value().status1.motor_state == *initial->second.motor_state;
                }
                if (!report["motor_state_restored"].get<bool>() && !close_result_)
                    close_result_ = kRejected;
                reports.push_back(report);
                TestFailure(3);
            }
        cached_stats_ = bus_->Stats();
        const auto status = bus_->Close();
        if (!status.ok() && !close_result_)
            close_result_ = int(status.code());
        closed_ = true;
        exit_ = {{"readonly_zero_control_writes", readonly_},
                 {"nodes", reports},
                 {"bus_close_error", int(status.code())},
                 {"result", close_result_},
                 {"notice", readonly_ ? "只读退出未发送停止、抱闸或运行命令"
                                      : "发送不代表物理停止；恢复结果按各字段报告"}};
        Record({{"event", "closed"}, {"exit", exit_}, {"tx_audit", trace_->Audit()}});
        return close_result_;
    }

    int SetRangeMm(std::uint32_t mask, double minimum, double maximum) {
        Owner();
        Require(!closed_, "会话已关闭");
        Require(!readonly_, "只读会话不能修改位置范围");
        Require(!blocked_, "会话已锁止，只能停止或关闭");
        trace_->Reset();
        const auto result = controller_->SetRangeMm(mask, {minimum, maximum});
        switch (result.code()) {
        case ErrorCode::Ok:
            break;
        case ErrorCode::EInvalidRequest:
            last_error = "节点选择或位置范围无效：请检查毫米上下限、计数范围及原有软件限位";
            break;
        case ErrorCode::EDeviceBusy:
            last_error = "存在运动或自动抱闸未完成，请先 STOP 并等待停止确认，再修改位置范围";
            break;
        case ErrorCode::EConfigConflict:
            last_error = "无法设置位置范围：选中节点当前位置不在拟设置的有效范围内";
            break;
        default:
            last_error = "无法设置位置范围：请等待两轮新鲜且稳定的反馈，并检查节点状态";
            break;
        }
        return int(result.code());
    }

private:
    static double PhysicalMm(std::int64_t raw, const NodeConfig& config) {
        return static_cast<double>(
            static_cast<long double>(raw) * static_cast<int>(config.direction) *
            config.travel_mm_per_output_rev / (36000.0L * config.reduction_ratio));
    }
    static std::optional<std::int32_t> RangeEndpointRaw(const NodeSnapshot& state,
                                                        const NodeConfig& config, bool minimum) {
        return (minimum == (config.direction == Direction::Positive)) ? state.range_min_raw
                                                                      : state.range_max_raw;
    }
    static Json RangeEndpointMm(const NodeSnapshot& state, const NodeConfig& config, bool minimum) {
        const auto raw = RangeEndpointRaw(state, config, minimum);
        return raw ? Json(PhysicalMm(*raw, config)) : Json();
    }
    void DescribeRangeRejection(unsigned node) const {
        const auto state = controller_->Snapshot(static_cast<std::uint8_t>(node));
        if (!state.ok())
            return;
        const auto* config = Node(node);
        const auto low = RangeEndpointMm(state.value(), *config, true);
        const auto high = RangeEndpointMm(state.value(), *config, false);
        const auto& value = state.value();
        std::ostringstream detail;
        detail << std::setprecision(12) << "节点 " << node << " 的目标或当前位置超出物理位置范围（";
        if (value.range_requested_mm) {
            detail << "设定 " << value.range_requested_mm->minimum << "～"
                   << value.range_requested_mm->maximum << " mm";
            // Ordinary inward count quantization does not need a second pair
            // of almost identical endpoints. Materially tighter software bounds do.
            const auto count_mm = std::abs(PhysicalMm(1, *config));
            if ((!low.is_null() && std::abs(low.get<double>() - value.range_requested_mm->minimum) >
                                       count_mm * 1.000001) ||
                (!high.is_null() &&
                 std::abs(high.get<double>() - value.range_requested_mm->maximum) >
                     count_mm * 1.000001)) {
                detail << "；有效 ";
                if (!low.is_null())
                    detail << low.get<double>();
                else
                    detail << "无限制";
                detail << "～";
                if (!high.is_null())
                    detail << high.get<double>();
                else
                    detail << "无限制";
                detail << " mm";
            }
        } else {
            if (!low.is_null())
                detail << "下限 " << low.get<double>() << " mm";
            if (!low.is_null() && !high.is_null())
                detail << "，";
            if (!high.is_null())
                detail << "上限 " << high.get<double>() << " mm";
        }
        detail << "）";
        const auto& sample = value.multi_angle_sample;
        // Isolation invalidates freshness but deliberately preserves the last
        // good 0x92 sample and decoded position. Never print default raw zero
        // when no such observation exists, or label retained data as current.
        const bool observed = sample.received_mono_us != 0 && sample.raw.dlc == 8 &&
                              sample.raw.id == 0x140u + node && !sample.raw.extended &&
                              !sample.raw.remote && !sample.raw.fd && sample.raw.data[0] == 0x92;
        const auto now = BenchMicros();
        const bool fresh = observed && sample.valid && !value.isolated &&
                           now >= sample.received_mono_us &&
                           now - sample.received_mono_us <=
                               std::uint64_t(config->max_preflight_age.count()) * 1000;
        if (observed)
            detail << (fresh ? "；当前位置 " : "；最后观测位置（非当前确认） ")
                   << PhysicalMm(value.multi_angle_raw, *config) << " mm";
        else
            detail << "；当前位置未观测";
        last_error = detail.str();
    }
    int PrepareLinearMotion(unsigned node, unsigned absolute, double mm, double mm_s,
                            LinearMotion& motion) const {
        Owner();
        Require(!closed_, "会话已关闭");
        const auto* config = Node(node);
        Require(config != nullptr, "节点不属于配置");
        Require(absolute <= 1, "绝对标志必须为0或1");
        const auto result = controller_->Snapshot(config->node_id);
        Require(result.ok(), "节点快照不可用");
        const auto& state = result.value();
        if (!QuantizeLinearMotion(*config, config->travel_mm_per_output_rev, absolute == 1, mm,
                                  mm_s, state.RangeControlsTravel(), motion))
            return kRejected;
        bool range_violation = false;
        const auto valid = controller_->ValidateManagedOutputMotion(
            config->node_id, absolute == 1, motion.output_degrees, motion.output_degrees_s,
            motion.requested_raw, &range_violation);
        if (!valid) {
            if (range_violation)
                DescribeRangeRejection(node);
            return int(valid.code());
        }
        if ((!state.range_min_raw && !state.range_max_raw) ||
            (absolute == 0 && (!state.multi_angle_sample.valid || mm == 0)))
            return 0;
        // Compare the original input with the same physical endpoint conversion
        // used for display, expressed in this command's coordinate system. A
        // millimetre request beyond the edge must not round back into range.
        const auto origin =
            absolute == 1 ? state.session_zero_raw.value_or(0) : state.multi_angle_raw;
        const auto project = [config](long double raw) {
            return raw * static_cast<int>(config->direction) * config->travel_mm_per_output_rev /
                   (36000.0L * config->reduction_ratio);
        };
        auto lower = RangeEndpointRaw(state, *config, true);
        auto upper = RangeEndpointRaw(state, *config, false);
        bool outside_request = false;
        if (state.RangeControlsTravel()) {
            // Validate the continuous request against the configured physical
            // interval. An endpoint between counts is encoded inward by the
            // Controller; even a one-ULP request beyond the edge is rejected.
            const bool positive = config->direction == Direction::Positive;
            lower = positive ? config->soft_min_raw : config->soft_max_raw;
            upper = positive ? config->soft_max_raw : config->soft_min_raw;
            const auto physical_origin = project(origin);
            outside_request =
                mm < static_cast<double>(state.range_requested_mm->minimum - physical_origin) ||
                mm > static_cast<double>(state.range_requested_mm->maximum - physical_origin);
        }
        if (outside_request || (lower && mm < PhysicalMm(*lower - origin, *config)) ||
            (upper && mm > PhysicalMm(*upper - origin, *config))) {
            DescribeRangeRejection(node);
            return kRejected;
        }
        return 0;
    }
    void FinishLinearAction(unsigned node, const Result<ActionResult>& result, const char* event,
                            Json receipt) {
        if (!result.ok() && (result.code() == ErrorCode::ECommandTimeout ||
                             result.code() == ErrorCode::EDeviceOffline ||
                             result.code() == ErrorCode::EDeviceError))
            blocked_ = true;
        for (const auto& configured : parsed_.driver.nodes) Capture(configured.node_id);
        if (trace_->Overflow())
            EmergencyStopNoexcept();
        if (result.ok() && result.value().sent)
            TestFailure(1);
        receipt.update({{"action_seq", ++action_seq_},
                        {"node_id", node},
                        {"action", event},
                        {"error", int(result.code())},
                        {"source", "用户界面输入"}});
        if (result.ok()) {
            receipt["sent"] = result.value().sent;
            receipt["observation_confirmed"] = result.value().observation_confirmed;
            receipt["target_raw"] = result.value().target_raw;
            receipt["remaining_budget_raw"] = result.value().remaining_budget_raw;
        }
        last_action_ = std::move(receipt);
        cached_stats_ = bus_->Stats();
        Record({{"event", event}, {"result", last_action_}, {"snapshot", Snapshot()}});
    }
    int Maintenance(unsigned node, unsigned action, std::int64_t delta, unsigned speed,
                    unsigned confirmation) {
        MaintenanceResult result;
        const auto id = static_cast<std::uint8_t>(node);
        const bool software_only = action == KM3_TS5009_SET_SESSION_ZERO;
        if (blocked_ || readonly_)
            result.error = ErrorCode::ECommandRejected;
        else if (!Node(node) || delta != 0 || speed != 0 || confirmation > 1 ||
                 (!software_only && confirmation != 1))
            result.error = ErrorCode::EInvalidRequest;
        else if (software_only)
            result = controller_->SetSessionZero(id);
        else {
            control_attempted_ = true;
            result = action == KM3_TS5009_CLEAR_FAULT ? controller_->ClearFault(id, true)
                                                      : controller_->SetMechanicalZero(id, true);
        }
        if (trace_->Overflow())
            EmergencyStopNoexcept();
        if (Node(node))
            Capture(node);
        cached_stats_ = bus_->Stats();
        last_action_ = {
            {"action_seq", ++action_seq_},
            {"node_id", node},
            {"action", action},
            {"requested_delta_raw", delta},
            {"speed_dps", speed},
            {"confirmation", confirmation},
            {"error", int(result.error)},
            {"sent", result.sent},
            {"write_attempted", result.write_attempted},
            {"reply_confirmed", result.reply_confirmed},
            {"readback_confirmed", result.readback_confirmed},
            {"observation_confirmed", result.observation_confirmed},
            {"pending_repower", action == KM3_TS5009_SET_MECHANICAL_ZERO && result.reply_confirmed},
            {"reply_layout", MechanicalZeroLayoutJson(result.reply_layout)},
            {"encoder_offset",
             result.encoder_offset ? Json(*result.encoder_offset) : Json(nullptr)},
            {"fault_readback_error",
             result.fault_readback_error ? Json(*result.fault_readback_error) : Json(nullptr)},
            {"source", "用户界面输入"}};
        Record({{"event", "action"}, {"result", last_action_}, {"snapshot", Snapshot()}});
        return int(result.error);
    }
    const NodeConfig* Node(unsigned id) const {
        for (const auto& node : parsed_.driver.nodes)
            if (node.node_id == id)
                return &node;
        return nullptr;
    }
    void Capture(unsigned id) {
        auto result = controller_->Snapshot(id);
        if (!result.ok())
            return;
        const auto& state = result.value();
        // A valid idle fault still permits status polling and explicit 0x9B.
        // Unknown states, communication failures and trajectory aborts quarantine.
        // A managed arrival deadline remains a failed move. However, a
        // verified STOP and brake let us continue observing and close safely.
        const bool optional_peer_timeout =
            (controller_->PeerTimeoutNodeMask() & (1u << (id - 1))) != 0 && state.isolated &&
            !state.motion_active && !state.automatic_brake_pending && !state.managed_group_member &&
            state.last_error == ErrorCode::ECommandTimeout &&
            state.abort_reason == AbortReason::Timeout;
        if (!optional_peer_timeout &&
            (state.isolated ||
             (state.abort_reason != AbortReason::None && !ManagedArrivalTimedOutAndHeld(state)) ||
             (state.last_error == ErrorCode::EDeviceError && !state.device_fault)))
            blocked_ = true;
        auto& initial = initial_[id];
        // Capture only a complete valid safety observation, never stale retained raw.
        if (!initial.origin && state.status1_sample.valid && state.status2_sample.valid &&
            state.brake_sample.valid && state.multi_angle_sample.valid) {
            initial.origin = state.multi_angle_raw;
            initial.brake = state.brake;
            initial.motor_state = state.status1.motor_state;
        }
    }
    void Record(const Json& event) {
        if (log_.is_open()) {
            log_ << event.dump() << '\n';
            log_.flush();
            if (!log_.good()) {
                blocked_ = true;
                ExceptionStopNoexcept();
                throw std::runtime_error("会话日志写入失败，已尝试停止并锁止控制");
            }
        }
    }
    Parsed parsed_;
    bool mock_, readonly_, closed_ = false, blocked_ = false;
    CanBusStats cached_stats_{};
    bool emergency_invoked_ = false, control_attempted_ = false;
    std::array<bool, 32> emergency_sent_{}, emergency_attempted_{};
    std::array<int, 32> emergency_error_{};
    int close_result_ = 0, exception_error_ = 0;
    std::uint64_t action_seq_ = 0;
    std::thread::id owner_;
    std::unique_ptr<ICanDevice> real_bus_, bus_;
    TraceCan* trace_ = nullptr;
    std::unique_ptr<Controller> controller_;
    std::map<unsigned, Initial> initial_;
    Json exit_ = nullptr, last_action_ = nullptr;
    std::ofstream log_;
};
std::mutex registry_mutex;
std::set<Session*> registry;
Session& Get(void* handle) {
    auto* session = static_cast<Session*>(handle);
    std::lock_guard<std::mutex> lock(registry_mutex);
    Require(session && registry.count(session), "无效会话句柄");
    session->Owner();
    return *session;
}
int Copy(const std::string& text, char* output, size_t capacity, size_t* required) {
    Require(required != nullptr, "缺少输出长度指针");
    *required = text.size() + 1;
    if (!output || capacity < *required)
        return KM3_TS5009_BUFFER;
    std::memcpy(output, text.c_str(), *required);
    return 0;
}
template <class F>
auto SessionCall(void* handle, F function) {
    auto& session = Get(handle);
    try {
        return function(session);
    } catch (const std::invalid_argument&) {
        session.InputRejectionNoexcept();
        throw;
    } catch (...) {
        session.ExceptionStopNoexcept();
        throw;
    }
}
template <class F>
int Guard(F function) noexcept {
    try {
        last_error.clear();
        return function();
    } catch (const std::invalid_argument& error) {
        try {
            last_error = error.what();
        } catch (...) {
        }
        return kInvalid;
    } catch (const std::exception& error) {
        try {
            last_error = error.what();
        } catch (...) {
        }
        return kInternal;
    } catch (...) {
        try {
            last_error = "C++内部异常，未跨越C ABI";
        } catch (...) {
        }
        return kInternal;
    }
}
}  // namespace

extern "C" {
uint32_t km3_ts5009_bench_abi_version(void) {
    return KM3_TS5009_BENCH_ABI;
}
uint32_t km3_ts5009_bench_output_motion_abi_version(void) {
    return 1u;
}
uint32_t km3_ts5009_bench_group_motion_abi_version(void) {
    return 1u;
}
int km3_ts5009_bench_move_linear_group(void* handle, uint32_t mask, uint32_t absolute, double mm,
                                       double mm_s) {
    return Guard([&] {
        return SessionCall(handle,
                           [&](Session& s) { return s.MoveLinearGroup(mask, absolute, mm, mm_s); });
    });
}
int km3_ts5009_bench_stop_linear_group(void* handle, uint32_t mask) {
    return Guard(
        [&] { return SessionCall(handle, [&](Session& s) { return s.StopLinearGroup(mask); }); });
}
uint32_t km3_ts5009_bench_group_brake_abi_version(void) {
    return 1u;
}
int km3_ts5009_bench_toggle_group_brake(void* handle, uint32_t mask) {
    return Guard(
        [&] { return SessionCall(handle, [&](Session& s) { return s.ToggleGroupBrake(mask); }); });
}
uint32_t km3_ts5009_bench_group_mechanical_zero_abi_version(void) {
    return 1u;
}
int km3_ts5009_bench_set_group_mechanical_zero(void* handle, uint32_t mask,
                                              uint32_t confirmation) {
    return Guard([&] {
        return SessionCall(handle,
                           [&](Session& s) { return s.SetGroupMechanicalZero(mask, confirmation); });
    });
}
uint32_t km3_ts5009_bench_linear_motion_abi_version(void) {
    return 1u;
}
uint32_t km3_ts5009_bench_maintenance_abi_version(void) {
    return 1u;
}
uint32_t km3_ts5009_bench_range_abi_version(void) {
    return 1u;
}
int km3_ts5009_bench_set_range_mm(void* handle, uint32_t node_mask, double minimum_mm,
                                  double maximum_mm) {
    // Avoid SessionCall's exception-to-STOP policy: this software edit must
    // never send CAN frames, even for invalid inputs or internal failures.
    return Guard([&] { return Get(handle).SetRangeMm(node_mask, minimum_mm, maximum_mm); });
}
int km3_ts5009_bench_validate_output_motion(void* handle, uint32_t node, uint32_t absolute,
                                            double angle, double speed) {
    // Unlike action exception cleanup, this entire entry point must stay zero IO.
    return Guard([&] { return Get(handle).ValidateOutputMotion(node, absolute, angle, speed); });
}
int km3_ts5009_bench_move_output(void* handle, uint32_t node, uint32_t absolute, double angle,
                                 double speed) {
    return Guard([&] {
        return SessionCall(handle,
                           [&](Session& s) { return s.MoveOutput(node, absolute, angle, speed); });
    });
}
int km3_ts5009_bench_validate_linear_motion(void* handle, uint32_t node, uint32_t absolute,
                                            double mm, double mm_s) {
    return Guard([&] { return Get(handle).ValidateLinearMotion(node, absolute, mm, mm_s); });
}
int km3_ts5009_bench_move_linear(void* handle, uint32_t node, uint32_t absolute, double mm,
                                 double mm_s) {
    return Guard([&] {
        return SessionCall(handle,
                           [&](Session& s) { return s.MoveLinear(node, absolute, mm, mm_s); });
    });
}
int km3_ts5009_bench_stop_linear(void* handle, uint32_t node) {
    return Guard(
        [&] { return SessionCall(handle, [&](Session& s) { return s.StopLinear(node); }); });
}
int km3_ts5009_bench_create(const char* config, uint32_t mock, uint32_t readonly, void** output) {
    if (output)
        *output = nullptr;
    return Guard([&] {
        Require(output && mock <= 1 && readonly <= 1, "创建参数无效");
        auto session = std::make_unique<Session>(Parse(config, mock, readonly), mock, readonly);
        {
            std::lock_guard<std::mutex> lock(registry_mutex);
            registry.insert(session.get());
        }
        *output = session.release();
        return 0;
    });
}
int km3_ts5009_bench_refresh(void* handle, uint32_t node, uint32_t full) {
    return Guard([&] {
        Require(full <= 1, "刷新类型无效");
        return SessionCall(handle, [&](Session& s) { return s.Refresh(node, full); });
    });
}
uint32_t km3_ts5009_bench_peer_sample_abi_version(void) {
    return 1;
}
int km3_ts5009_bench_refresh_peer_sample(void* handle, uint32_t node, uint32_t field) {
    return Guard([&] {
        return SessionCall(handle, [&](Session& s) { return s.RefreshPeerSample(node, field); });
    });
}
int km3_ts5009_bench_snapshot_json(void* handle, char* output, size_t capacity, size_t* required) {
    return Guard([&] {
        return SessionCall(handle, [&](Session& s) {
            return Copy(s.Snapshot().dump(), output, capacity, required);
        });
    });
}
int km3_ts5009_bench_action(void* handle, uint32_t node, uint32_t action, int64_t delta,
                            uint32_t speed, uint32_t confirmation) {
    return Guard([&] {
        return SessionCall(
            handle, [&](Session& s) { return s.Action(node, action, delta, speed, confirmation); });
    });
}
int km3_ts5009_bench_close(void* handle) {
    return Guard([&] {
        auto& session = Get(handle);
        try {
            return session.Close();
        } catch (...) {
            session.CleanupExceptionNoexcept();
            throw;
        }
    });
}
int km3_ts5009_bench_destroy(void* handle) {
    return Guard([&] {
        auto& session = Get(handle);
        int result = 0;
        try {
            result = session.Close();
        } catch (const std::exception& error) {
            session.CleanupExceptionNoexcept();
            result = kInternal;
            try {
                last_error = error.what();
            } catch (...) {
            }
        } catch (...) {
            session.CleanupExceptionNoexcept();
            result = kInternal;
        }
        {
            std::lock_guard<std::mutex> lock(registry_mutex);
            registry.erase(&session);
        }
        delete &session;
        return result;
    });
}
int km3_ts5009_bench_last_error(char* output, size_t capacity, size_t* required) {
    // Do not clear the error while retrieving it. Allocation errors stay inside C.
    try {
        return Copy(last_error, output, capacity, required);
    } catch (...) {
        return kInvalid;
    }
}
}

#ifdef KM3_TS5009_BENCH_TESTING
extern "C" void km3_ts5009_bench_test_failure(int phase) {
    test_failure_phase = phase;
}
extern "C" void km3_ts5009_bench_test_peer_fault(unsigned node, int mode) {
    test_peer_faults.at(node - 1) = mode;
    test_safety_cycles.at(node - 1) = 0;
    test_coast_until_us.at(node - 1) = 0;
}
extern "C" void km3_ts5009_bench_test_clock(std::uint64_t value) {
    test_clock_us = value;
}
extern "C" unsigned km3_ts5009_bench_test_sent(unsigned command) {
    return test_sent.at(command);
}
#endif
