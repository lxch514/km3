#include "km3/config.hpp"

#include <algorithm>
#include <fstream>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <string_view>
#include <arpa/inet.h>
#include <sstream>

#include <nlohmann/json.hpp>

#include "km3/error_code.hpp"
#ifdef KM3_CONFIG_HAS_P65_NATIVE
#include "p65max_s_driver.hpp"
#endif

namespace km3 {

namespace {

using json = nlohmann::json;

// 取值辅助：缺失或类型不符时返回默认值，不抛异常。
// 配置文件的错误应由 ValidateConfig 统一报告，而不是在解析途中崩掉。
template <typename T>
T Get(const json& obj, const char* key, const T& fallback) {
    if (!obj.is_object()) {
        return fallback;
    }
    const auto it = obj.find(key);
    if (it == obj.end() || it->is_null()) {
        return fallback;
    }
    try {
        return it->get<T>();
    } catch (const json::exception&) {
        return fallback;
    }
}

// 取一个对象段。段存在但不是对象（null/数组/字符串/数字）时返回空对象，
// 而不是让内层 .value() 抛 type_error 把进程 SIGABRT —— config.cpp 顶部的注释
// 明确承诺"配置文件的错误应由 ValidateConfig 统一报告，而不是在解析途中崩掉"。
// 返回空对象意味着该段退化为全默认值，与"段缺失"同义，这是可报告的弱化而非崩溃。
json SectionOf(const json& root, const char* key) {
    const auto it = root.find(key);
    if (it == root.end() || !it->is_object()) {
        return json::object();
    }
    return *it;
}

// 取一个数组字段。存在但不是数组时返回空数组（同上：可报告的弱化，不崩）。
json ArrayOf(const json& obj, const char* key) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_array()) {
        return json::array();
    }
    return *it;
}

// 段或字段存在但类型不符时，必须**报错**——既不能崩，也不能静默退化。
// 崩：内层 .value() 抛 nlohmann type_error 直接 SIGABRT，与文件顶部
//     "配置文件的错误应由 ValidateConfig 统一报告，而不是在解析途中崩掉" 相矛盾。
// 静默退化：类型写错的 "bus" 段会变成"零条总线"，而没有总线的配置是能通过
//     校验的，错误会一路滑到运行时，以"电机不动"这种最难反查的形式暴露。
bool WrongShape(const json& obj, const char* key, bool want_object) {
    const auto it = obj.find(key);
    if (it == obj.end()) {
        return false;
    }
    return want_object ? !it->is_object() : !it->is_array();
}

std::uint64_t OptionUnsigned(const json& value, const char* key,
                             std::uint64_t fallback, std::uint64_t maximum) {
    if (!value.contains(key)) return fallback;
    const auto& v = value.at(key);
    if (!v.is_number_integer() || (!v.is_number_unsigned() && v.get<std::int64_t>() < 0) ||
        v.get<std::uint64_t>() > maximum) throw std::runtime_error("unsigned option domain");
    return v.get<std::uint64_t>();
}
std::string OptionText(const json& value, const char* key, const std::string& fallback = "") {
    if (!value.contains(key)) return fallback;
    if (!value.at(key).is_string()) throw std::runtime_error("string option required");
    return value.at(key).get<std::string>();
}
bool OptionBool(const json& value, const char* key, bool fallback = false) {
    if (!value.contains(key)) return fallback;
    if (!value.at(key).is_boolean()) throw std::runtime_error("boolean option required");
    return value.at(key).get<bool>();
}
LysEndpointOptions ParseLysOptions(const json& e) {
    LysEndpointOptions lys;
    for (const char* key : {"transport", "device_type", "channel", "serial", "data_bitrate", "brs",
                            "identity_policy", "physical_port", "ownership_directory", "powered_joint_ids"})
        lys.present = lys.present || e.contains(key);
    if (!lys.present) return lys;
    // Only new LYS endpoints are strict; legacy root/other endpoint keys retain
    // their existing treatment. The shipped inventory's _note remains accepted.
    static const std::set<std::string> keys{"logical", "device", "iface", "protocol", "baudrate", "bitrate",
        "data_bits", "stop_bits", "parity", "read_timeout_ms", "direction_delay_us", "_note",
        "transport", "device_type", "channel", "serial", "data_bitrate", "brs", "identity_policy",
        "physical_port", "ownership_directory", "powered_joint_ids"};
    for (auto it = e.begin(); it != e.end(); ++it)
        if (!keys.count(it.key())) throw std::runtime_error("unknown LYS endpoint key");
    lys.transport = OptionText(e, "transport");
    if (!lys.transport.empty() && lys.transport != "lys") throw std::runtime_error("LYS transport enum");
    lys.device_type = static_cast<std::uint32_t>(OptionUnsigned(e, "device_type", 0, UINT32_MAX));
    if (e.contains("device_type") && !lys.device_type) throw std::runtime_error("positive device_type");
    lys.channel_present = e.contains("channel");
    lys.channel = static_cast<std::uint32_t>(OptionUnsigned(e, "channel", 0, 1));
    lys.serial = OptionText(e, "serial");
    lys.data_bitrate = static_cast<std::uint32_t>(OptionUnsigned(e, "data_bitrate", 0, UINT32_MAX));
    lys.brs = OptionBool(e, "brs");
    const auto identity = OptionText(e, "identity_policy", "serial");
    if (identity == "serial") lys.identity_policy = LysIdentityPolicy::Serial;
    else if (identity == "fixed_fd2") lys.identity_policy = LysIdentityPolicy::FixedFd2;
    else throw std::runtime_error("LYS identity enum");
    lys.physical_port = OptionText(e, "physical_port");
    lys.ownership_directory = OptionText(e, "ownership_directory");
    lys.powered_joint_ids_present = e.contains("powered_joint_ids");
    if (lys.powered_joint_ids_present) {
        const auto& ids = e.at("powered_joint_ids");
        if (!ids.is_array() || ids.empty() || ids.size() > 4) throw std::runtime_error("powered set shape");
        std::set<std::uint8_t> seen;
        for (const auto& id : ids) {
            const json wrapped{{"id", id}};
            const auto n = static_cast<std::uint8_t>(OptionUnsigned(wrapped, "id", 0, 6));
            if (!n || !seen.insert(n).second) throw std::runtime_error("powered set domain");
            lys.powered_joint_ids.push_back(n);
        }
    }
    if (e.contains("baudrate") && e.contains("bitrate") && e.at("baudrate") != e.at("bitrate"))
        throw std::runtime_error("ambiguous LYS bitrate");
    return lys;
}

// CAN 端点用 "iface"，串口端点用 "device"。两者统一落到 BusEndpoint::device。
std::vector<BusEndpoint> ParseEndpoints(const json& arr) {
    std::vector<BusEndpoint> out;
    if (!arr.is_array()) {
        return out;
    }
    for (const auto& e : arr) {
        if (!e.is_object()) {
            continue;
        }
        BusEndpoint ep;
        ep.logical = Get<std::string>(e, "logical", "");
        ep.device = Get<std::string>(e, "device", Get<std::string>(e, "iface", ""));
        ep.baudrate = Get<std::uint32_t>(e, "baudrate", Get<std::uint32_t>(e, "bitrate", 115200));
        ep.protocol = Get<std::string>(e, "protocol", "");
        ep.lys = ParseLysOptions(e);
        ep.serial.baudrate = ep.baudrate;
        ep.serial.data_bits = Get<std::uint8_t>(e, "data_bits", 8);
        ep.serial.stop_bits = Get<std::uint8_t>(e, "stop_bits", 1);
        const auto parity = Get<std::string>(e, "parity", "N");
        ep.serial.parity = parity.size() == 1 ? parity[0] : '?';
        ep.serial.read_timeout_ms = Get<int>(e, "read_timeout_ms", 100);
        ep.serial.direction_delay_us = Get<int>(e, "direction_delay_us", 200);
        // 方向模式只接受两个显式值，缺省 kernel。取值写错必须报错，
        // 不能退化成"看起来能用"的默认档——档位选错就是收发卡死。
        if (e.contains("direction_mode") && !e.at("direction_mode").is_string()) {
            throw std::runtime_error("direction mode type");
        }
        const auto direction = Get<std::string>(e, "direction_mode", "kernel");
        if (direction == "kernel") {
            ep.direction_mode = SerialDirectionMode::KernelRs485;
        } else if (direction == "transceiver_auto") {
            ep.direction_mode = SerialDirectionMode::TransceiverAuto;
        } else {
            throw std::runtime_error("direction mode enum");
        }
        out.push_back(std::move(ep));
    }
    return out;
}

bool ExactOptionKeys(const json& value, std::initializer_list<const char*> required,
                     std::initializer_list<const char*> optional = {}) {
    if (!value.is_object()) return false;
    for (const char* key : required) if (!value.contains(key)) return false;
    for (auto it = value.begin(); it != value.end(); ++it) {
        const auto matches = [&](const char* key) { return it.key() == key; };
        if (std::none_of(required.begin(), required.end(), matches) &&
            std::none_of(optional.begin(), optional.end(), matches)) return false;
    }
    return true;
}
double OptionNumber(const json& value, const char* key) {
    if (!value.at(key).is_number()) throw std::runtime_error("option number required");
    const double number = value.at(key).get<double>();
    if (!std::isfinite(number)) throw std::runtime_error("finite option required");
    return number;
}
std::uint16_t RelayChannel(const json& value) {
    // Check the source integer before any narrowing, including uint64 extremes.
    if (!value.is_number_integer() ||
        (!value.is_number_unsigned() && value.get<std::int64_t>() <= 0) ||
        value.get<std::uint64_t>() == 0 || value.get<std::uint64_t>() > 255)
        throw std::runtime_error("relay channel must be integer 1..255");
    return value.get<std::uint16_t>();
}
LiftRangeOptions ParseLiftRange(const json& value) {
    if (!ExactOptionKeys(value, {"range_min", "range_max", "tolerance"}))
        throw std::runtime_error("lift range keys");
    return {true, OptionNumber(value, "range_min"), OptionNumber(value, "range_max"),
            OptionNumber(value, "tolerance")};
}
int OptionDirection(const json& value, const char* key) {
    const auto& direction = value.at(key);
    if (!direction.is_number_integer() ||
        (direction.is_number_unsigned() ? direction.get<std::uint64_t>() != 1 :
         (direction.get<std::int64_t>() != -1 && direction.get<std::int64_t>() != 1)))
        throw std::runtime_error("direction must be integer +/-1");
    return direction.get<int>();
}
std::int32_t OptionInt32(const json& value, const char* key) {
    const auto& v = value.at(key);
    if (!v.is_number_integer() ||
        (v.is_number_unsigned() ? v.get<std::uint64_t>() > INT32_MAX :
         (v.get<std::int64_t>() < INT32_MIN || v.get<std::int64_t>() > INT32_MAX)))
        throw std::runtime_error("int32 option required");
    return v.get<std::int32_t>();
}
Ts5009RuntimeOptions ParseTs5009(const json& value) {
    if (!ExactOptionKeys(value, {"encoder_bus", "encoder_zero_count", "encoder_direction",
        "encoder_counts_per_output_rev", "travel_mm_per_output_rev", "speed_mm_s",
        "encoder_max_age_ms", "reply_timeout_ms", "response_policy", "motor_state_profile"},
        {"response_evidence", "state_profile_evidence", "rx_origin_evidence", "brake_ack_evidence"}))
        throw std::runtime_error("TS5009 runtime keys");
    Ts5009RuntimeOptions o;
    o.present = true;
    o.encoder_bus = OptionText(value, "encoder_bus");
    o.encoder_zero_count = OptionUnsigned(value, "encoder_zero_count", 0, (1ULL << 33) - 1);
    o.encoder_direction = OptionDirection(value, "encoder_direction");
    o.encoder_counts_per_output_rev = OptionNumber(value, "encoder_counts_per_output_rev");
    o.travel_mm_per_output_rev = OptionNumber(value, "travel_mm_per_output_rev");
    o.speed_mm_s = OptionNumber(value, "speed_mm_s");
    o.encoder_max_age_ms = static_cast<std::uint32_t>(OptionUnsigned(value, "encoder_max_age_ms", 0, 60000));
    o.reply_timeout_ms = static_cast<std::uint32_t>(OptionUnsigned(value, "reply_timeout_ms", 0, 25));
    o.response_policy = OptionText(value, "response_policy");
    o.response_evidence = OptionText(value, "response_evidence");
    o.motor_state_profile = OptionText(value, "motor_state_profile");
    o.state_profile_evidence = OptionText(value, "state_profile_evidence");
    o.rx_origin_evidence = OptionText(value, "rx_origin_evidence");
    o.brake_ack_evidence = OptionText(value, "brake_ack_evidence");
    return o;
}
SuspensionOptions ParseSuspension(const json& value) {
    const auto enabled = OptionBool(value, "motion_enabled");
    if (enabled ?
        !ExactOptionKeys(value, {"motion_enabled", "reply_timeout_ms", "lower_position_raw",
            "upper_position_raw", "max_single_travel_raw", "max_total_travel_raw",
            "profile_velocity_raw", "profile_accel_raw", "profile_decel_raw", "max_feedback_speed_raw",
            "zero_speed_tolerance_raw", "target_tolerance_raw", "stop_max_travel_raw",
            "stop_position_tolerance_raw", "motion_timeout_ms", "stop_timeout_ms",
            "positive_limit_mask", "negative_limit_mask", "protection_mask", "unsafe_high_mask"}) :
        !ExactOptionKeys(value, {"motion_enabled", "reply_timeout_ms"}))
        throw std::runtime_error("suspension options keys");
    SuspensionOptions o;
    o.present = true;
    o.motion_enabled = enabled;
    const auto u32 = [&](const char* key, std::uint32_t maximum = UINT32_MAX) {
        return static_cast<std::uint32_t>(OptionUnsigned(value, key, 0, maximum));
    };
    o.reply_timeout_ms = u32("reply_timeout_ms", 50);
    if (!enabled) return o;
    o.lower_position_raw = OptionInt32(value, "lower_position_raw");
    o.upper_position_raw = OptionInt32(value, "upper_position_raw");
    o.max_single_travel_raw = u32("max_single_travel_raw");
    o.max_total_travel_raw = u32("max_total_travel_raw");
    o.profile_velocity_raw = u32("profile_velocity_raw");
    o.profile_accel_raw = u32("profile_accel_raw");
    o.profile_decel_raw = u32("profile_decel_raw");
    o.max_feedback_speed_raw = u32("max_feedback_speed_raw");
    o.zero_speed_tolerance_raw = u32("zero_speed_tolerance_raw");
    o.target_tolerance_raw = u32("target_tolerance_raw");
    o.stop_max_travel_raw = u32("stop_max_travel_raw");
    o.stop_position_tolerance_raw = u32("stop_position_tolerance_raw");
    o.motion_timeout_ms = u32("motion_timeout_ms", 60000);
    o.stop_timeout_ms = u32("stop_timeout_ms", 500);
    o.positive_limit_mask = u32("positive_limit_mask");
    o.negative_limit_mask = u32("negative_limit_mask");
    o.protection_mask = u32("protection_mask");
    o.unsafe_high_mask = u32("unsafe_high_mask");
    return o;
}
LiftRuntimeOptions ParseLiftRuntime(const json& value) {
    if (!ExactOptionKeys(value, {}, {"enable_policy", "allow_initial_disable_probe", "pmmp", "p65", "ts5009"}) ||
        static_cast<unsigned>(value.contains("pmmp")) + value.contains("p65") + value.contains("ts5009") != 1)
        throw std::runtime_error("lift runtime keys");
    LiftRuntimeOptions runtime;
    runtime.present = true;
    const auto policy = OptionText(value, "enable_policy", "disabled");
    if (policy == "disabled") runtime.enable_policy = LiftEnablePolicy::Disabled;
    else if (policy == "on_position") runtime.enable_policy = LiftEnablePolicy::OnPosition;
    else throw std::runtime_error("enable policy enum");
    runtime.allow_initial_disable_probe = OptionBool(value, "allow_initial_disable_probe");
    if (value.contains("pmmp")) {
        const auto& pmmp = value.at("pmmp");
        if (!ExactOptionKeys(pmmp, {"mm_per_motor_rev", "speed_mm_s", "acceleration_mm_s2", "deceleration_mm_s2"},
                             {"sdo_timeout_ms"})) throw std::runtime_error("pmmp runtime keys");
        runtime.pmmp = {true, OptionNumber(pmmp, "mm_per_motor_rev"), OptionNumber(pmmp, "speed_mm_s"),
            OptionNumber(pmmp, "acceleration_mm_s2"), OptionNumber(pmmp, "deceleration_mm_s2"),
            static_cast<std::uint32_t>(OptionUnsigned(pmmp, "sdo_timeout_ms", 50, 50))};
    } else if (value.contains("p65")) {
        const auto& p65 = value.at("p65");
        if (!ExactOptionKeys(p65, {"kp", "kd", "torque_limit_nm"}, {"feedforward_nm", "arrival_timeout_ms"}))
            throw std::runtime_error("p65 runtime keys");
        runtime.p65 = {true, OptionNumber(p65, "kp"), OptionNumber(p65, "kd"),
            OptionNumber(p65, "torque_limit_nm"), p65.contains("feedforward_nm") ? OptionNumber(p65, "feedforward_nm") : 0,
            static_cast<std::uint32_t>(OptionUnsigned(p65, "arrival_timeout_ms", 30000, 600000))};
    } else {
        runtime.ts5009 = ParseTs5009(value.at("ts5009"));
    }
    return runtime;
}
void ParseModelOptions(const json& options, DriverInstance& instance) {
    if (!options.is_object() || options.size() > 1) throw std::runtime_error("model options shape");
    instance.model_options_json = options.dump();
    if (options.empty()) return;
    if (options.contains("lift")) {
        const auto& lift = options.at("lift");
        if (!ExactOptionKeys(lift, {"reduction_ratio", "direction"}, {"mm", "deg", "runtime"}) ||
            (!lift.contains("mm") && !lift.contains("deg"))) throw std::runtime_error("lift options keys");
        const auto& direction = lift.at("direction");
        // Validate signed/unsigned source domains before conversion; uint64 max must not wrap to -1.
        if (!direction.is_number_integer() ||
            (direction.is_number_unsigned() ? direction.get<std::uint64_t>() != 1 :
             (direction.get<std::int64_t>() != -1 && direction.get<std::int64_t>() != 1)))
            throw std::runtime_error("lift direction must be integer +/-1");
        instance.lift_options.present = true;
        instance.lift_options.reduction_ratio = OptionNumber(lift, "reduction_ratio");
        instance.lift_options.direction = direction.get<int>();
        if (lift.contains("mm")) instance.lift_options.mm = ParseLiftRange(lift.at("mm"));
        if (lift.contains("deg")) instance.lift_options.deg = ParseLiftRange(lift.at("deg"));
        if (lift.contains("runtime")) instance.lift_options.runtime = ParseLiftRuntime(lift.at("runtime"));
    } else if (options.contains("pressure")) {
        const auto& pressure = options.at("pressure");
        if (!ExactOptionKeys(pressure, {"reference", "scale", "range_min", "range_max"}) ||
            !pressure.at("reference").is_string()) throw std::runtime_error("pressure options keys");
        auto& typed = instance.pressure_options;
        const auto reference = pressure.at("reference").get<std::string>();
        if (reference == "gauge") typed.reference = driver::PressureReference::Gauge;
        else if (reference == "absolute") typed.reference = driver::PressureReference::Absolute;
        else if (reference == "differential") typed.reference = driver::PressureReference::Differential;
        else throw std::runtime_error("pressure reference enum");
        typed.present = true;
        typed.scale = OptionNumber(pressure, "scale");
        typed.range_min = OptionNumber(pressure, "range_min");
        typed.range_max = OptionNumber(pressure, "range_max");
    } else if (options.contains("relay")) {
        const auto& relay = options.at("relay");
        if (!ExactOptionKeys(relay, {"channels"}, {"brush_channel"}) ||
            !relay.at("channels").is_array()) throw std::runtime_error("relay options keys");
        auto& typed = instance.relay_options;
        typed.present = true;
        for (const auto& channel : relay.at("channels")) typed.channels.push_back(RelayChannel(channel));
        if (relay.contains("brush_channel")) typed.brush_channel = RelayChannel(relay.at("brush_channel"));
    } else if (options.contains("suspension")) {
        instance.suspension_options = ParseSuspension(options.at("suspension"));
    } else throw std::runtime_error("unknown model options section");
}
bool ValidRange(double minimum, double maximum) {
    return std::isfinite(minimum) && std::isfinite(maximum) && minimum < maximum &&
           std::isfinite(maximum - minimum);
}
bool ValidLiftRange(const LiftRangeOptions& range) {
    return !range.present || (ValidRange(range.range_min, range.range_max) &&
        std::isfinite(range.tolerance) && range.tolerance > 0 &&
        range.tolerance <= range.range_max - range.range_min);
}
bool NativePositiveGains(double kp, double kd) {
#ifdef KM3_CONFIG_HAS_P65_NATIVE
    return drivers::p65max_s::PositiveControlGains(kp, kd);
#else
    (void)kp; (void)kd;
    return false;  // Optional native model absent: fail closed only for P65 runtime.
#endif
}
bool PositiveFinite(double value) { return std::isfinite(value) && value > 0; }
bool EvidenceText(const std::string& text) {
    return text.size() <= 256 && text.find('\0') == std::string::npos &&
           text.find_first_not_of(" \t\r\n") != std::string::npos;
}
bool ValidTs5009(const DriverInstance& x) {
    const auto& l = x.lift_options;
    const auto& o = l.runtime.ts5009;
    const bool enabled = l.runtime.enable_policy == LiftEnablePolicy::OnPosition;
    const auto scale = static_cast<long double>(o.encoder_counts_per_output_rev) /
                       o.travel_mm_per_output_rev;
    constexpr auto half_count = static_cast<long double>(1ULL << 32);
    return o.present && l.mm.present && !l.deg.present && x.address >= 1 && x.address <= 32 &&
        x.max_age_ms && x.max_age_ms <= 60000 && !o.encoder_bus.empty() &&
        o.encoder_zero_count < (1ULL << 33) && (o.encoder_direction == -1 || o.encoder_direction == 1) &&
        PositiveFinite(o.encoder_counts_per_output_rev) && PositiveFinite(o.travel_mm_per_output_rev) &&
        PositiveFinite(o.speed_mm_s) && std::isfinite(scale) && scale > 0 &&
        std::abs(l.mm.range_min * scale) < half_count &&
        std::abs(l.mm.range_max * scale) < half_count &&
        (static_cast<long double>(l.mm.range_max) - l.mm.range_min) * scale < half_count &&
        o.encoder_max_age_ms && o.encoder_max_age_ms <= 60000 && o.reply_timeout_ms && o.reply_timeout_ms <= 25 &&
        (o.response_policy == "same_id" || o.response_policy == "offset_id") &&
        (o.motor_state_profile == "pdf_00_10" || o.motor_state_profile == "firmware_20_30") &&
        (enabled ? (x.stop_policy_approved && x.completion_basis == driver::CompletionBasis::FeedbackReached &&
                    EvidenceText(o.response_evidence) && EvidenceText(o.state_profile_evidence) &&
                    EvidenceText(o.rx_origin_evidence) && EvidenceText(o.brake_ack_evidence)) :
                   ((o.response_evidence.empty() || EvidenceText(o.response_evidence)) &&
                    (o.state_profile_evidence.empty() || EvidenceText(o.state_profile_evidence)) &&
                    (o.rx_origin_evidence.empty() || EvidenceText(o.rx_origin_evidence)) &&
                    (o.brake_ack_evidence.empty() || EvidenceText(o.brake_ack_evidence))));
}
bool ValidSuspension(const DriverInstance& x) {
    const auto& p = x.suspension_options;
    if (!p.present) return !p.motion_enabled && x.model != "im57ec20";
    if (x.model != "im57ec20" || x.address != 0x16 || !p.reply_timeout_ms || p.reply_timeout_ms > 50 ||
        !x.max_age_ms || x.max_age_ms > 1000) return false;
    if (!p.motion_enabled) return true;
    const auto span = static_cast<std::int64_t>(p.upper_position_raw) - p.lower_position_raw;
    return x.stop_policy_approved && x.completion_basis == driver::CompletionBasis::FeedbackReached &&
        span > 0 && p.max_single_travel_raw && p.max_single_travel_raw <= p.max_total_travel_raw &&
        p.profile_velocity_raw && p.profile_accel_raw && p.profile_decel_raw && p.max_feedback_speed_raw &&
        p.zero_speed_tolerance_raw < p.max_feedback_speed_raw && p.target_tolerance_raw < p.max_single_travel_raw &&
        p.stop_max_travel_raw && p.stop_position_tolerance_raw <= p.stop_max_travel_raw &&
        2 * static_cast<std::int64_t>(p.stop_max_travel_raw) < span &&
        p.motion_timeout_ms && p.motion_timeout_ms <= 60000 && p.stop_timeout_ms >= 20 && p.stop_timeout_ms <= 500 &&
        p.positive_limit_mask && p.negative_limit_mask && p.protection_mask &&
        !(p.positive_limit_mask & p.negative_limit_mask) &&
        !((p.positive_limit_mask | p.negative_limit_mask) & p.protection_mask) &&
        !(p.unsafe_high_mask & ~(p.positive_limit_mask | p.negative_limit_mask | p.protection_mask));
}
bool ValidLiftRuntime(const DriverInstance& x) {
    const auto& l = x.lift_options;
    const auto& r = l.runtime;
    // Programmatic construction cannot hide active suboptions behind presence.
    const bool ts = x.model == "ts5009_36b";
    if (!r.present) return !ts && !r.pmmp.present && !r.p65.present && !r.ts5009.present &&
        !r.allow_initial_disable_probe && r.enable_policy == LiftEnablePolicy::Disabled;
    if (!l.present || r.allow_initial_disable_probe ||
        (r.enable_policy != LiftEnablePolicy::Disabled && r.enable_policy != LiftEnablePolicy::OnPosition) ||
        r.ts5009.present != ts) return false;
    if (ts) return !r.pmmp.present && !r.p65.present && ValidTs5009(x);
    const bool a = x.model == "pmp4010", b = x.model == "p65max_s";
    if (!l.present || (!a && !b) || l.reduction_ratio != 1 || r.allow_initial_disable_probe ||
        (r.enable_policy != LiftEnablePolicy::Disabled && r.enable_policy != LiftEnablePolicy::OnPosition) ||
        r.pmmp.present != a || r.p65.present != b || !x.address || !x.max_age_ms ||
        x.address > (a ? 127U : 6U) || x.max_age_ms > (a ? 300U : 100U) ||
        l.mm.present != a || l.deg.present != b) return false;
    if (a) {
        const auto& p = r.pmmp;
        return PositiveFinite(p.mm_per_motor_rev) && PositiveFinite(p.speed_mm_s) &&
            PositiveFinite(p.acceleration_mm_s2) && PositiveFinite(p.deceleration_mm_s2) &&
            p.sdo_timeout_ms >= 1 && p.sdo_timeout_ms <= 50;
    }
    const auto& p = r.p65;
#ifdef KM3_CONFIG_HAS_P65_NATIVE
    if (!std::isfinite(drivers::p65max_s::DegToRad(l.deg.range_min)) ||
        !std::isfinite(drivers::p65max_s::DegToRad(l.deg.range_max)) ||
        !std::isfinite(drivers::p65max_s::DegToRad(l.deg.tolerance))) return false;
#endif
    return PositiveFinite(p.kp) && p.kp <= 500 && PositiveFinite(p.kd) && p.kd <= 5 &&
        NativePositiveGains(p.kp, p.kd) &&
        PositiveFinite(p.torque_limit_nm) && p.torque_limit_nm <= 100 &&
        std::isfinite(p.feedforward_nm) && std::abs(p.feedforward_nm) <= p.torque_limit_nm &&
        p.arrival_timeout_ms >= 1000 && p.arrival_timeout_ms <= 600000;
}
bool ValidModelOptions(const DriverInstance& instance) {
    const auto& lift = instance.lift_options;
    const auto& pressure = instance.pressure_options;
    const auto& relay = instance.relay_options;
    if (!ValidLiftRuntime(instance) || !ValidSuspension(instance)) return false;
    if (static_cast<unsigned>(lift.present) + static_cast<unsigned>(pressure.present) +
        static_cast<unsigned>(relay.present) +
        static_cast<unsigned>(instance.suspension_options.present) > 1) return false;
    if (lift.present && (!std::isfinite(lift.reduction_ratio) || lift.reduction_ratio <= 0 ||
        (lift.direction != -1 && lift.direction != 1) || (!lift.mm.present && !lift.deg.present) ||
        !ValidLiftRange(lift.mm) || !ValidLiftRange(lift.deg))) return false;
    if (pressure.present && (pressure.reference == driver::PressureReference::Unknown ||
        static_cast<unsigned>(pressure.reference) > static_cast<unsigned>(driver::PressureReference::Differential) ||
        !std::isfinite(pressure.scale) || pressure.scale <= 0 ||
        !ValidRange(pressure.range_min, pressure.range_max))) return false;
    if (relay.present) {
        if (relay.channels.empty() || relay.channels.size() > 255) return false;
        std::set<std::uint16_t> seen;
        for (auto channel : relay.channels) if (channel == 0 || channel > 255 || !seen.insert(channel).second) return false;
        if (relay.brush_channel && seen.count(relay.brush_channel) == 0) return false;
    }
    return true;  // Model/kind matching belongs to the explicit Host registry, before HAL creation.
}

bool BoundedText(const std::string& text, std::size_t maximum) {
    return text.size() <= maximum && text.find('\0') == std::string::npos;
}
bool ValidOwnershipDirectory(const std::string& directory) {
    // Match the existing HAL's source-path syntax before any factory call.
    // Secure component traversal, ownership and mode checks remain HAL work.
    return directory.empty() || (directory.size() >= 2 && directory.size() <= 4095 &&
        directory.front() == '/' && directory.back() != '/' &&
        directory.find('\0') == std::string::npos &&
        std::filesystem::path(directory).lexically_normal().string() == directory);
}
bool ValidLysOptions(const BusEndpoint& ep) {
    const auto& l = ep.lys;
    if (!BoundedText(l.transport, 3) || (!l.transport.empty() && l.transport != "lys") ||
        !BoundedText(l.serial, 63) || !BoundedText(l.physical_port, 63) || l.channel > 1 ||
        !ValidOwnershipDirectory(l.ownership_directory) ||
        (l.identity_policy != LysIdentityPolicy::Serial && l.identity_policy != LysIdentityPolicy::FixedFd2)) return false;
    if (l.identity_policy == LysIdentityPolicy::Serial) {
        if (!l.physical_port.empty()) return false;
    } else {
        if (!l.serial.empty() || l.physical_port.empty() || l.physical_port.find('/') != std::string::npos ||
            l.physical_port == "." || l.physical_port == "..") return false;
    }
    if ((!l.powered_joint_ids_present && !l.powered_joint_ids.empty()) ||
        (l.powered_joint_ids_present && (l.powered_joint_ids.empty() || l.powered_joint_ids.size() > 4 ||
            (l.channel_present && l.channel == 1) || ep.protocol != "canfd"))) return false;
    std::set<std::uint8_t> ids;
    for (auto id : l.powered_joint_ids) if (!id || id > 6 || !ids.insert(id).second) return false;
    return true;
}
std::string ModuleKey(const LysEndpointOptions& l) {
    if (l.identity_policy == LysIdentityPolicy::FixedFd2) return "port:" + l.physical_port;
    return l.serial.empty() ? "" : "serial:" + l.serial;
}
bool NativeSerialRepresentable(const std::string& serial) {
    // Same accepted source domain as existing HAL ValidSerial; identity itself
    // is still unverified until the future helper matches a real USB handle.
    return !serial.empty() && std::all_of(serial.begin(), serial.end(), [](unsigned char byte) {
        return byte >= 33 && byte <= 126 && byte != '?' && byte != '"' && byte != '\\';
    });
}
bool NativeUsbPortRepresentable(const std::string& port) {
    // Existing provider ConfigureLysFixedFd2 accepts bus-port[.port], each
    // number 1..255 (no leading zeros), at most 16 port components.
    std::size_t offset = 0;
    auto number = [&] {
        if (offset == port.size() || port[offset] < '1' || port[offset] > '9') return false;
        unsigned value = 0;
        while (offset < port.size() && port[offset] >= '0' && port[offset] <= '9') {
            value = value * 10 + static_cast<unsigned>(port[offset++] - '0');
            if (value > 255) return false;
        }
        return true;
    };
    if (!number() || offset == port.size() || port[offset++] != '-') return false;
    unsigned count = 0;
    do {
        if (++count > 16 || !number()) return false;
        if (offset == port.size()) return true;
    } while (port[offset++] == '.');
    return false;
}
bool ValidProductionEndpoint(const BusEndpoint& ep) {
    const auto& l = ep.lys;
    if (!ValidLysOptions(ep) || !l.present || l.transport != "lys" || l.device_type != 41 ||
        !l.channel_present || ep.baudrate != 1000000 || l.ownership_directory.empty() ||
        ModuleKey(l).empty()) return false;
    if (l.identity_policy == LysIdentityPolicy::Serial ? !NativeSerialRepresentable(l.serial)
                                                     : !NativeUsbPortRepresentable(l.physical_port)) return false;
    if (l.channel == 0) return ep.protocol == "canfd" && l.data_bitrate == 5000000 && l.brs;
    return ep.protocol == "canopen" && l.data_bitrate == 0 && !l.brs && !l.powered_joint_ids_present;
}
Status ValidateLiftBinding(const DeviceConfig& cfg, const DriverInstance& x) {
    if (!ValidModelOptions(x) || !x.lift_options.runtime.present ||
        (x.model != "pmp4010" && x.model != "p65max_s")) return Status(ErrorCode::EInvalidConfig);
    const BusEndpoint* endpoint = nullptr;
    for (const auto& ep : cfg.usb_can) if (ep.logical == x.bus) endpoint = &ep;
    if (!endpoint || !ValidProductionEndpoint(*endpoint) ||
        endpoint->lys.channel != (x.model == "p65max_s" ? 0U : 1U)) return Status(ErrorCode::EInvalidConfig);
    const auto key = ModuleKey(endpoint->lys);
    const BusEndpoint* paired = nullptr;
    for (const auto& ep : cfg.usb_can) {
        if (ModuleKey(ep.lys) != key) continue;
        if (!ValidProductionEndpoint(ep)) return Status(ErrorCode::EInvalidConfig);
        if (ep.lys.device_type != endpoint->lys.device_type ||
            ep.lys.ownership_directory != endpoint->lys.ownership_directory)
            return Status(ErrorCode::EConfigConflict);
        if (ep.lys.channel != endpoint->lys.channel) {
            if (paired) return Status(ErrorCode::EConfigConflict);
            paired = &ep;
        } else if (&ep != endpoint) return Status(ErrorCode::EConfigConflict);
    }
    if (!paired) return Status(ErrorCode::EInvalidConfig);
    const auto* fd = endpoint->lys.channel == 0 ? endpoint : paired;
    std::set<std::uint32_t> configured;
    std::size_t a_count = 0, b_count = 0;
    for (const auto& instance : cfg.instances) {
        if (instance.pending) continue;  // 没占总线，不参与 LYS 通道配额与端点配对
        if (instance.model == "pmp4010" && ++a_count > 4) return Status(ErrorCode::EInvalidConfig);
        if (instance.model == "p65max_s" && ++b_count > 4) return Status(ErrorCode::EInvalidConfig);
        const auto* classic = endpoint->lys.channel == 1 ? endpoint : paired;
        if (instance.bus == classic->logical &&
            (instance.model != "pmp4010" || !instance.lift_options.runtime.present))
            return Status(ErrorCode::EInvalidConfig);
        if (instance.bus == fd->logical) {
            if (instance.model != "p65max_s" || !instance.lift_options.runtime.present)
                return Status(ErrorCode::EInvalidConfig);
            configured.insert(instance.address);
        }
    }
    const std::set<std::uint32_t> powered(fd->lys.powered_joint_ids.begin(), fd->lys.powered_joint_ids.end());
    if (configured != powered || (!configured.empty() && !fd->lys.powered_joint_ids_present))
        return Status(ErrorCode::EConfigConflict);
    return Status::Ok();
}

}  // namespace

Result<DeviceConfig> LoadConfigText(const std::string& json_text) {
    json root;
    try {
        std::vector<std::set<std::string>> object_keys;
        root = json::parse(json_text, [&](int, json::parse_event_t event, json& parsed) {
            if (event == json::parse_event_t::object_start) object_keys.emplace_back();
            else if (event == json::parse_event_t::key &&
                     !object_keys.back().insert(parsed.get<std::string>()).second)
                throw std::runtime_error("duplicate configuration object member");
            else if (event == json::parse_event_t::object_end) object_keys.pop_back();
            return true;
        });
    } catch (const std::exception&) {
        return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
    }
    if (!root.is_object()) {
        return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
    }

    // 段形状预检：类型不符直接报错，不进入解析（理由见 WrongShape）。
    // "motion"/"sensors" 在出厂模板里不存在，缺失不算错。
    for (const char* s : {"device", "network", "storage", "bus", "video",
                          "motion", "sensors", "time", "security", "ipc", "drivers", "runtime", "command"}) {
        if (WrongShape(root, s, true)) {
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        }
    }

    DeviceConfig cfg;
    auto unsigned_field = [](const json& obj, const char* key, std::uint64_t fallback,
                             std::uint64_t maximum) -> std::uint64_t {
        if (!obj.contains(key)) return fallback;
        const auto& v = obj.at(key);
        if (!v.is_number_integer() || (!v.is_number_unsigned() && v.get<std::int64_t>() < 0) ||
            v.get<std::uint64_t>() > maximum) throw std::runtime_error("invalid unsigned field");
        return v.get<std::uint64_t>();
    };
    auto text_field = [](const json& obj, const char* key, const std::string& fallback) {
        if (!obj.contains(key)) return fallback;
        if (!obj.at(key).is_string()) throw std::runtime_error("invalid string field");
        return obj.at(key).get<std::string>();
    };
    try {
        cfg.schema_version = static_cast<std::uint32_t>(unsigned_field(root, "schema_version", 1, 2));
        const json net2 = SectionOf(root, "network");
        (void)text_field(net2, "server_url", "");
        const auto time2 = SectionOf(root, "time");
        if (time2.contains("require_sync_before_signed_ops") && !time2.at("require_sync_before_signed_ops").is_boolean()) throw std::runtime_error("sync policy bool");
        cfg.listen_address = text_field(net2, "listen_address", "");
        cfg.listen_port = static_cast<std::uint16_t>(unsigned_field(net2, "listen_port", 0, 65535));
        if (net2.contains("direct_allowed_peers")) {
            const auto& peers = net2.at("direct_allowed_peers");
            if (!peers.is_array() || peers.size() > 64) throw std::runtime_error("peer array");
            std::set<std::string> seen;
            for (const auto& peer : peers) {
                if (!peer.is_string()) throw std::runtime_error("peer string");
                const auto value = peer.get<std::string>();
                in_addr address{};
                char canonical[INET_ADDRSTRLEN]{};
                if (inet_pton(AF_INET, value.c_str(), &address) != 1 ||
                    !inet_ntop(AF_INET, &address, canonical, sizeof(canonical)) ||
                    value != canonical || address.s_addr == INADDR_ANY ||
                    address.s_addr == INADDR_BROADCAST || IN_MULTICAST(ntohl(address.s_addr)) ||
                    !seen.insert(value).second) throw std::runtime_error("invalid peer");
                cfg.direct_allowed_peers.push_back(value);
            }
        }
        const auto command = SectionOf(root, "command");
        cfg.timeout_max_ms = static_cast<std::uint32_t>(unsigned_field(command, "timeout_max_ms", 60000, UINT32_MAX));
        cfg.future_skew_ms = static_cast<std::uint32_t>(unsigned_field(command, "future_skew_ms", 30000, UINT32_MAX));
        if (!cfg.timeout_max_ms) throw std::runtime_error("zero timeout maximum");
        cfg.server_ca_file = text_field(net2, "server_ca_file", "");
        cfg.heartbeat_interval_ms = static_cast<std::uint32_t>(unsigned_field(net2, "heartbeat_interval_ms", 5000, 3600000));
        cfg.heartbeat_timeout_ms = static_cast<std::uint32_t>(unsigned_field(net2, "heartbeat_timeout_ms", 30000, 3600000));
        cfg.direct_takeover_idle_ms = static_cast<std::uint32_t>(unsigned_field(net2, "direct_takeover_idle_ms", cfg.heartbeat_timeout_ms, 3600000));
        cfg.status_interval_ms = static_cast<std::uint32_t>(unsigned_field(net2, "status_interval_ms", 1000, 3600000));
        if (net2.contains("sync_enabled") && !net2.at("sync_enabled").is_boolean()) throw std::runtime_error("sync bool");
        cfg.rt.sync_enabled = net2.value("sync_enabled", false);
        const auto security = SectionOf(root, "security");
        cfg.authorized_users_file = text_field(security, "authorized_users_file", "");
        cfg.device_key_file = text_field(security, "device_key_file", "");
        cfg.replay_state_file = text_field(security, "replay_state_file", "");
        cfg.estop_latch_file = text_field(security, "estop_latch_file", "");
        cfg.replay_max_records = unsigned_field(security, "replay_max_records", 1024, 65536);
        cfg.replay_max_bytes = unsigned_field(security, "replay_max_bytes", 1048576, 16777216);
        cfg.replay_expiry_skew_ms = unsigned_field(security, "replay_expiry_skew_ms", 30000, 3600000);
        const auto ipc = SectionOf(root, "ipc");
        cfg.ipc.command_endpoint = text_field(ipc, "command_endpoint", "");
        cfg.ipc.state_endpoint = text_field(ipc, "state_endpoint", "");
        cfg.ipc.video_endpoint = text_field(ipc, "video_endpoint", "");
        const auto runtime = SectionOf(root, "runtime");
        cfg.runtime.default_rt_priority = !runtime.contains("rt_priority");
        cfg.runtime.default_rt_cpus = !runtime.contains("rt_cpus");
        cfg.runtime.default_boundary_cpus = !runtime.contains("boundary_cpus");
        cfg.runtime.rt_priority = static_cast<std::uint32_t>(unsigned_field(runtime, "rt_priority", 90, 99));
        if (runtime.contains("require_realtime") && !runtime.at("require_realtime").is_boolean()) throw std::runtime_error("realtime bool");
        cfg.runtime.require_realtime = runtime.value("require_realtime", true);
        for (const char* key : {"rt_cpus", "boundary_cpus"}) {
            if (!runtime.contains(key)) continue;
            if (!runtime.at(key).is_array()) throw std::runtime_error("cpu array");
            auto& target = std::string(key) == "rt_cpus" ? cfg.runtime.rt_cpus : cfg.runtime.boundary_cpus;
            target.clear();
            for (const auto& cpu : runtime.at(key)) {
                if (!cpu.is_number_integer() || cpu.is_boolean() || cpu.get<std::int64_t>() < 0 || cpu.get<std::uint64_t>() > 1023) throw std::runtime_error("cpu integer");
                target.push_back(cpu.get<int>());
            }
        }
        const auto drivers = SectionOf(root, "drivers");
        cfg.driver_queue_capacity = unsigned_field(drivers, "queue_capacity", 32, kMaxDriverQueue);
        cfg.driver_max_pending = unsigned_field(drivers, "max_pending", 128, kMaxDriverPending);
        if (WrongShape(root, "instances", false)) throw std::runtime_error("instances array");
        for (const auto& instance : ArrayOf(root, "instances")) {
            if (!instance.is_object()) throw std::runtime_error("instance object");
            DriverInstance x;
            x.instance_id = static_cast<driver::InstanceId>(unsigned_field(instance, "instance_id", 0, 65535));
            x.runtime_id = text_field(instance, "runtime_id", "");
            x.inventory_id = text_field(instance, "inventory_id", "");
            x.model = text_field(instance, "model", ""); x.bus = text_field(instance, "bus", "");
            if (instance.contains("pending") && !instance.at("pending").is_boolean()) throw std::runtime_error("pending bool");
            x.pending = instance.value("pending", false);
            x.address = static_cast<std::uint32_t>(unsigned_field(instance, "address", 0, UINT32_MAX));
            x.max_age_ms = static_cast<std::uint32_t>(unsigned_field(instance, "max_age_ms", 0, 3600000));
            if (instance.contains("stop_policy_approved") && !instance.at("stop_policy_approved").is_boolean()) throw std::runtime_error("stop bool");
            x.stop_policy_approved = instance.value("stop_policy_approved", false);
            if (!instance.contains("limits") || !instance.at("limits").is_object()) throw std::runtime_error("limits required");
            const auto& limits = instance.at("limits");
            if (!limits.contains("max_percent") || !limits.at("max_percent").is_number() ||
                !limits.contains("max_climb_speed_mps") || !limits.at("max_climb_speed_mps").is_number()) throw std::runtime_error("finite limits");
            x.limits = {limits.at("max_percent").get<float>(), limits.at("max_climb_speed_mps").get<float>()};
            x.limits.max_raw_throttle = static_cast<std::uint16_t>(
                unsigned_field(limits, "max_raw_throttle", 0, 8191));
            x.limits_present = true;
            const auto basis = text_field(instance, "completion_basis", "unconfirmed");
            if (basis == "feedback_reached") x.completion_basis = driver::CompletionBasis::FeedbackReached;
            else if (basis == "write_ack") x.completion_basis = driver::CompletionBasis::WriteAck;
            else if (basis != "unconfirmed") throw std::runtime_error("basis enum");
            if (instance.contains("model_options")) ParseModelOptions(instance.at("model_options"), x);
            // 待接实例不会被打开，允许不写 model_options；写了就照常校验。
            const bool has_options = x.lift_options.present || x.pressure_options.present ||
                x.relay_options.present || x.suspension_options.present;
            if ((!x.pending || has_options) && !ValidModelOptions(x)) throw std::runtime_error("invalid model options");
            cfg.instances.push_back(std::move(x));
        }
    } catch (const std::exception&) { return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig); }

    const json dev = SectionOf(root, "device");
    cfg.device_id   = Get<std::string>(dev, "id", "");
    cfg.device_name = Get<std::string>(dev, "name", "");
    cfg.model       = Get<std::string>(dev, "model", "");

    const json net = SectionOf(root, "network");
    cfg.server_url   = Get<std::string>(net, "server_url", "");
    cfg.g30_ip       = Get<std::string>(net, "g30_ip", "");
    std::uint32_t g30_port_raw = 8888;
    try { g30_port_raw = static_cast<std::uint32_t>(unsigned_field(net,"g30_port",8888,65535)); }
    catch (const std::exception&) { return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig); }
    // 先按源类型校验再收窄：65536 静默变成 0 是实测过的缺陷（config.cpp:78）。
    if (g30_port_raw == 0 || g30_port_raw > 65535) {
        return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
    }
    cfg.g30_port     = static_cast<std::uint16_t>(g30_port_raw);
    cfg.iface_uplink = Get<std::string>(net, "iface_uplink", "");
    cfg.iface_g30    = Get<std::string>(net, "iface_g30", "");

    // Unlike legacy Get(), an explicitly supplied SYNC value must never fall
    // back, truncate floats, wrap negative/oversized numbers, or accept bool.
    // A JSON integer beyond uint64 is parsed as float by nlohmann: reject it too.
    const auto sync = net.find("sync_period_us");
    if (sync != net.end()) {
        if (!sync->is_number_integer() ||
            (!sync->is_number_unsigned() && sync->get<std::int64_t>() <= 0)) {
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        }
        cfg.rt.sync_period_us = sync->get<std::uint64_t>();
        if (cfg.rt.sync_period_us == 0 || cfg.rt.sync_period_us > kMaxSyncPeriodUs)
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
    }

    const auto sync_id = net.find("sync_cob_id");
    if (sync_id != net.end()) {
        if (!sync_id->is_number_integer() ||
            (!sync_id->is_number_unsigned() && sync_id->get<std::int64_t>() <= 0) ||
            (sync_id->get<std::uint64_t>() == 0 || sync_id->get<std::uint64_t>() > 0x7FF))
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        cfg.rt.sync_cob_id = sync_id->get<std::uint32_t>();
    }

    cfg.rt.control_period_us    = Get<std::uint64_t>(net, "control_period_us", 1000);
    cfg.rt.watchdog_direct_us   = Get<std::uint64_t>(net, "watchdog_direct_us", 500000);
    cfg.rt.watchdog_relay_us    = Get<std::uint64_t>(net, "watchdog_relay_us", 3000000);

    // 运动与采样参数（可选段）
    const json motion = SectionOf(root, "motion");
    cfg.rt.climb_speed_max_mps   = Get<float>(motion, "climb_speed_max_mps", 1.0F);
    cfg.rt.lift_position_min_mm  = Get<float>(motion, "lift_position_min_mm", 0.0F);
    cfg.rt.lift_position_max_mm  = Get<float>(motion, "lift_position_max_mm", 1000.0F);

    const json sensors = SectionOf(root, "sensors");
    cfg.rt.imu_sample_hz        = Get<std::uint32_t>(sensors, "imu_sample_hz", 100);
    cfg.rt.ultrasonic_sample_hz = Get<std::uint32_t>(sensors, "ultrasonic_sample_hz", 20);
    cfg.rt.pressure_sample_hz   = Get<std::uint32_t>(sensors, "pressure_sample_hz", 10);

    const json st = SectionOf(root, "storage");
    cfg.storage.data_root              = Get<std::string>(st, "data_root", "/data");
    cfg.storage.log_retention_days     = Get<std::uint32_t>(st, "log_retention_days", 30);
    try {
        cfg.storage.log_max_bytes = unsigned_field(st, "log_max_bytes", 1048576, 16777216);
        cfg.storage.log_archive_max_bytes = unsigned_field(st, "log_archive_max_bytes", 67108864, 1073741824);
    } catch (const std::exception&) { return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig); }
    if (cfg.estop_latch_file.empty()) cfg.estop_latch_file = cfg.storage.data_root + "/state/estop-latch.json";
    cfg.storage.sensor_retention_days  = Get<std::uint32_t>(st, "sensor_data_retention_days",
                                       Get<std::uint32_t>(st, "sensor_retention_days", 30));
    cfg.storage.recording_enabled      = Get<bool>(st, "recording_enabled", false);
    cfg.storage.recording_root         = Get<std::string>(st, "recording_root", "");
    if (cfg.storage.recording_root.empty()) {
        cfg.storage.recording_root = cfg.storage.data_root + "/recordings";
    }

    const json bus = SectionOf(root, "bus");
    // Physical SocketCAN identity and bitrate cannot silently fall back either.
    const json can_endpoints = ArrayOf(bus, "can");
    for (const auto& endpoint : can_endpoints) {
        if (!endpoint.is_object()) return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        for (const char* key : {"logical", "iface", "protocol"}) {
            const auto field = endpoint.find(key);
            if (field == endpoint.end() || !field->is_string() || field->get<std::string>().empty())
                return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        }
        // Serial 'device' aliases are intentionally not allowed to override a
        // different CAN iface: CAN identity comes from JSON bus.can[].iface.
        const auto alias = endpoint.find("device");
        if (alias != endpoint.end() && (!alias->is_string() || *alias != endpoint["iface"]))
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        const auto rate = endpoint.find("bitrate");
        if (rate == endpoint.end() || !rate->is_number_integer() ||
            (!rate->is_number_unsigned() && rate->get<std::int64_t>() <= 0) ||
            rate->get<std::uint64_t>() == 0 || rate->get<std::uint64_t>() > 1000000)
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        const auto baud = endpoint.find("baudrate");
        if (baud != endpoint.end() && *baud != *rate)
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
    }
    try {
        for (const char* group : {"rs485", "rs485_usb", "mock", "usb_can"}) {
            for (const auto& e : ArrayOf(bus, group)) {
                if (!e.is_object()) throw std::runtime_error("endpoint object");
                for (const char* key : {"logical", "device", "iface", "protocol", "parity", "direction_mode"}) (void)text_field(e, key, "");
                for (const char* key : {"baudrate", "bitrate", "read_timeout_ms", "direction_delay_us"}) (void)unsigned_field(e, key, 0, INT32_MAX);
                for (const char* key : {"data_bits", "stop_bits"}) (void)unsigned_field(e, key, 0, 8);
            }
        }
    } catch (const std::exception&) { return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig); }
    try {
    cfg.rs485     = ParseEndpoints(ArrayOf(bus, "rs485"));
    cfg.rs485_usb = ParseEndpoints(ArrayOf(bus, "rs485_usb"));
    cfg.can       = ParseEndpoints(ArrayOf(bus, "can"));
    cfg.usb_can   = ParseEndpoints(ArrayOf(bus, "usb_can"));
    cfg.mock_buses = ParseEndpoints(ArrayOf(bus, "mock"));
    } catch (const std::exception&) { return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig); }

    for (const char* s : {"rs485", "rs485_usb", "can", "usb_can", "mock"}) {
        if (WrongShape(bus, s, false)) {
            return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
        }
    }

    const json video = SectionOf(root, "video");
    if (WrongShape(video, "cameras", false)) {
        return Result<DeviceConfig>::Err(ErrorCode::EInvalidConfig);
    }

    for (const auto& c : ArrayOf(video, "cameras")) {
        if (!c.is_object()) {
            continue;
        }
        CameraConfig cam;
        cam.id           = Get<std::string>(c, "id", "");
        cam.device_node  = Get<std::string>(c, "device", Get<std::string>(c, "device_node", ""));
        cam.fps          = Get<std::uint32_t>(c, "fps", 0);
        cam.bitrate_kbps = Get<std::uint32_t>(c, "bitrate_kbps", 0);
        cam.pixel_format = Get<std::string>(c, "pixel_format", "");
        // resolution 形如 "1920x1080"
        const std::string res = Get<std::string>(c, "resolution", "");
        const auto x = res.find('x');
        if (x != std::string::npos) {
            try {
                cam.width  = static_cast<std::uint32_t>(std::stoul(res.substr(0, x)));
                cam.height = static_cast<std::uint32_t>(std::stoul(res.substr(x + 1)));
            } catch (const std::exception&) {
                cam.width = cam.height = 0;
            }
        }
        cfg.cameras.push_back(std::move(cam));
    }

    const json time_cfg = SectionOf(root, "time");
    cfg.require_time_sync_before_signed_ops =
        Get<bool>(time_cfg, "require_sync_before_signed_ops", true);

    return Result<DeviceConfig>::Ok(std::move(cfg));
}

Result<DeviceConfig> LoadConfigFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) {
        return Result<DeviceConfig>::Err(ErrorCode::ENotFound);
    }
    std::stringstream buf;
    buf << in.rdbuf();
    return LoadConfigText(buf.str());
}

Status ValidateConfig(const DeviceConfig& cfg) {
    // 这些规则对应文档里已经写明的约束。放在这里检查而不是只写在文档里，
    // 是因为"配置错了但没人拦"在现场表现为难以定位的行为异常。

    // 1) 设备编号：部署时必须替换占位符
    if (cfg.device_id.empty() || cfg.device_id.find("REPLACE") != std::string::npos) {
        return Status(ErrorCode::EInvalidConfig);
    }

    // 2) 服务器地址必须带版本前缀。路由是 /api/v1/device/ws，
    //    早期配置漏掉 /api/v1 导致连接 404，属于真实发生过的缺陷。
    if ((cfg.schema_version == 1 && cfg.server_url.empty()) ||
        (!cfg.server_url.empty() && cfg.server_url.find("/api/v1") == std::string::npos)) {
        return Status(ErrorCode::EInvalidConfig);
    }

    // 3) 存储不得落在根分区。实测根分区仅剩 4.2 GiB（见 实测基线.md §三），
    //    日志/缓存/录像写进去会很快耗尽。
    if (cfg.storage.data_root.empty() || cfg.storage.data_root[0] != '/' ||
        cfg.storage.data_root == "/" ||
        cfg.storage.data_root.rfind("/opt/km3", 0) == 0) {
        return Status(ErrorCode::EInvalidConfig);
    }
    // 按**路径分量**比较，不是裸字符串前缀：data_root="/data" 时
    // "/database_evil" 与 "/dataX" 都必须被拒（裸 rfind 会放行）。
    const std::string data_root = cfg.storage.data_root;
    const std::string rec_root  = cfg.storage.recording_root;
    const bool rec_inside_data = rec_root.size() > data_root.size() &&
                                 rec_root.compare(0, data_root.size(), data_root) == 0 &&
                                 rec_root[data_root.size()] == '/';
    if (!rec_inside_data && rec_root != data_root) {
        // 录像目录必须位于数据盘之内，否则会悄悄写到别处
        return Status(ErrorCode::EInvalidConfig);
    }

    // 4) 看门狗层级：直连阈值必须小于中转阈值，否则中转通道会被误判超时
    if (cfg.rt.watchdog_direct_us == 0 || cfg.rt.watchdog_relay_us == 0 ||
        cfg.rt.watchdog_direct_us >= cfg.rt.watchdog_relay_us) {
        return Status(ErrorCode::EInvalidConfig);
    }

    // 5) 控制周期必须为正，且不应低于 100us（低于此值在 RK3588 上没有意义）
    if (cfg.rt.control_period_us < 100) {
        return Status(ErrorCode::EInvalidConfig);
    }

    // SYNC values are also validated for programmatically constructed configs.
    // 1us is syntactically valid, not a usable classic-CAN bandwidth claim. The
    // 1s upper bound catches unit mistakes and bounds operational cadence; it
    // does not establish watchdog/consumer timing (no such protection is set).
    if (cfg.rt.sync_cob_id == 0 || cfg.rt.sync_cob_id > 0x7FF ||
        cfg.rt.sync_period_us == 0 || cfg.rt.sync_period_us > kMaxSyncPeriodUs) {
        return Status(ErrorCode::EInvalidConfig);
    }

    // 6) 抬降行程上下限必须有序
    if (!std::isfinite(cfg.rt.lift_position_min_mm) || !std::isfinite(cfg.rt.lift_position_max_mm) ||
        !std::isfinite(cfg.rt.climb_speed_max_mps) || cfg.rt.climb_speed_max_mps < 0 ||
        cfg.rt.lift_position_min_mm >= cfg.rt.lift_position_max_mm) {
        return Status(ErrorCode::EInvalidConfig);
    }

    // 7) 总线逻辑名不得重复、不得为空 —— 逻辑名是业务代码的唯一身份
    std::vector<std::string> all;
    for (const auto* v : {&cfg.rs485, &cfg.rs485_usb, &cfg.can, &cfg.usb_can, &cfg.mock_buses}) {
        for (const auto& ep : *v) {
            if (ep.logical.empty()) {
                return Status(ErrorCode::EInvalidConfig);
            }
            if (std::find(all.begin(), all.end(), ep.logical) != all.end()) {
                return Status(ErrorCode::EInvalidConfig);
            }
            all.push_back(ep.logical);
        }
    }

    for (const auto& endpoint : cfg.can) {
        if (endpoint.device.empty() || endpoint.device.size() >= 16 || endpoint.baudrate == 0 ||
            endpoint.baudrate > 1000000 ||
            (endpoint.protocol != "raw" && endpoint.protocol != "canopen")) {
            return Status(ErrorCode::EInvalidConfig);
        }
    }

    // 8) 设备编号必须符合 <前缀>-<env>-<seq>，且 env 取自 environments.code。
    //    为什么把这条也放进校验：编号是服务器、管理端、前端共同的主键，
    //    写错的表现是"设备在列表里但谁也连不上"——查起来要跨三端。
    //    env 的取值域与 server/migrations/0001_init.sql 的种子一致：
    //    test（测试板）/ demo（演示）/ prod（生产）。新增取值必须同时改那两处。
    {
        std::vector<std::string> parts;
        std::string seg;
        for (const char ch : cfg.device_id) {
            if (ch == '-') {
                parts.push_back(seg);
                seg.clear();
            } else {
                seg.push_back(ch);
            }
        }
        parts.push_back(seg);
        if (parts.size() < 3 || parts[0].empty() || parts.back().empty()) {
            return Status(ErrorCode::EInvalidConfig);
        }
        // seq 是序号，只允许阿拉伯数字：允许自由文本会让后台的排序与
        // 「同环境内第几台」失去意义，且没有别的地方能兜底。
        for (const char ch : parts.back()) {
            if (ch < '0' || ch > '9') {
                return Status(ErrorCode::EInvalidConfig);
            }
        }
        const std::string& env = parts[parts.size() - 2];
        if (env != "test" && env != "demo" && env != "prod") {
            return Status(ErrorCode::EInvalidConfig);
        }
    }

    return ValidateDriverConfig(cfg);
}

Status ValidatePhysicalLiftConfig(const DeviceConfig& cfg, const DriverInstance& instance) {
    // This entry is deliberately pure: no canonical-device selection, lease IO,
    // session/controller construction or HAL access occurs here.
    return ValidateLiftBinding(cfg, instance);
}

bool UsesAuxiliaryCan2(const DeviceConfig& cfg) noexcept {
    return std::any_of(cfg.instances.begin(), cfg.instances.end(), [](const auto& x) {
        // 待接驱动不开总线，也不占 can-2。
        return !x.pending && (x.model == "ts5009_36b" || x.model == "im57ec20");
    });
}
bool IsReadOnlyAuxiliary(const DriverInstance& x) noexcept {
    return x.model == "wtgahrs02a" ||
           (x.model == "ts5009_36b" && x.lift_options.runtime.enable_policy == LiftEnablePolicy::Disabled) ||
           (x.model == "im57ec20" && !x.suspension_options.motion_enabled);
}

// 辅助硬件的串口端点：只认按 by-id 命名的 FTDI 转换器，并核波特率与半双工换向方式。
// 刮条编码器走 raw 2.5M，吊点陀螺仪走 modbus 9600；两者对读超时的预算不同。
static bool ValidAuxSerial(const BusEndpoint& ep, bool encoder) {
    constexpr std::string_view prefix = "/dev/serial/by-id/usb-FTDI_USB__-__Serial_Converter_";
    const std::string_view path = ep.device;
    constexpr std::size_t suffix_size = 11;  // -if0X-port0
    if (path.substr(0, prefix.size()) != prefix || path.size() <= prefix.size() + suffix_size ||
        path.size() > prefix.size() + suffix_size + 64) return false;
    const auto end = path.substr(path.size() - suffix_size);
    const auto serial = path.substr(prefix.size(), path.size() - prefix.size() - suffix_size);
    const auto& line = ep.serial;
    return end.substr(0, 4) == "-if0" && end[4] >= '0' && end[4] <= '3' &&
        end.substr(5) == "-port0" &&
        std::all_of(serial.begin(), serial.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        }) &&
        ep.direction_mode == SerialDirectionMode::TransceiverAuto &&
        ep.protocol == (encoder ? "raw" : "modbus") &&
        ep.baudrate == (encoder ? 2500000U : 9600U) && line.baudrate == ep.baudrate &&
        line.data_bits == 8 && line.stop_bits == 1 && line.parity == 'N' &&
        line.read_timeout_ms > 0 && line.read_timeout_ms <= (encoder ? 100 : 200) &&
        line.direction_delay_us >= 0 &&
        std::int64_t{line.read_timeout_ms} * 1000 >
            std::int64_t{line.direction_delay_us} + (encoder ? 6004 : 16334);
}

// 辅助硬件的总线归属：刮条与吊点共用 can-2（主板 can1，1M classic），
// 陀螺仪独占一路 usb 串口；同一逻辑总线不许被两类设备交叉占用。
static Status ValidateAuxiliaryBindings(const DeviceConfig& cfg) {
    if (UsesAuxiliaryCan2(cfg)) {
        if (cfg.rt.sync_enabled) return Status(ErrorCode::EConfigConflict);
        const auto ep = std::find_if(cfg.can.begin(), cfg.can.end(),
            [](const auto& e) { return e.logical == "can-2"; });
        if (ep == cfg.can.end() || ep->device != "can1" || ep->baudrate != 1000000 ||
            (ep->protocol != "raw" && ep->protocol != "canopen"))
            return Status(ErrorCode::EInvalidConfig);
        for (const auto& x : cfg.instances)
            if (x.bus == "can-2" && x.model != "ts5009_36b" && x.model != "im57ec20")
                return Status(ErrorCode::EConfigConflict);
    }
    std::set<std::string> encoders, imus;
    const auto serial = [&](const std::string& bus) {
        return std::find_if(cfg.rs485_usb.begin(), cfg.rs485_usb.end(),
                            [&](const auto& ep) { return ep.logical == bus; });
    };
    for (const auto& x : cfg.instances) {
        // 待接驱动只核身份，不占总线也不设总线归属；接上实物再按真配置校验。
        if (x.pending) continue;
        if (x.model == "im57ec20" || x.model == "ts5009_36b") {
            if (x.bus != "can-2") return Status(ErrorCode::EInvalidConfig);
            if (x.model != "ts5009_36b") continue;
            const auto& bus = x.lift_options.runtime.ts5009.encoder_bus;
            const auto ep = serial(bus);
            if (ep == cfg.rs485_usb.end() || !ValidAuxSerial(*ep, true))
                return Status(ErrorCode::EInvalidConfig);
            if (!encoders.insert(bus).second) return Status(ErrorCode::EConfigConflict);
        } else if (x.model == "wtgahrs02a") {
            const auto ep = serial(x.bus);
            if (ep == cfg.rs485_usb.end() || !ValidAuxSerial(*ep, false) ||
                x.address != 0x65 || x.max_age_ms > 1000 || x.stop_policy_approved ||
                x.completion_basis != driver::CompletionBasis::Unconfirmed ||
                x.lift_options.present || x.pressure_options.present || x.relay_options.present)
                return Status(ErrorCode::EInvalidConfig);
            if (!imus.insert(x.bus).second) return Status(ErrorCode::EConfigConflict);
        }
    }
    for (const auto& x : cfg.instances)
        if (encoders.count(x.bus) || (imus.count(x.bus) && x.model != "wtgahrs02a"))
            return Status(ErrorCode::EConfigConflict);
    return Status::Ok();
}

static Status ValidateDriverConfigImpl(const DeviceConfig& cfg, bool canonical_aware) {
    if (cfg.instances.size() > kMaxDriverInstances || cfg.driver_queue_capacity == 0 ||
        cfg.driver_queue_capacity > kMaxDriverQueue || cfg.driver_max_pending < cfg.driver_queue_capacity ||
        cfg.driver_max_pending > kMaxDriverPending) return Status(ErrorCode::EInvalidConfig);
    std::set<std::string> logicals, physical;
    std::vector<const BusEndpoint*> buses;
    std::set<std::string> lys_channels;
    for (const auto* group : {&cfg.rs485, &cfg.rs485_usb, &cfg.can, &cfg.usb_can, &cfg.mock_buses}) {
        for (const auto& ep : *group) {
            if (ep.logical.empty() || ep.device.empty() || !logicals.insert(ep.logical).second) return Status(ErrorCode::EInvalidConfig);
            if (!ValidLysOptions(ep) || (ep.lys.present && group != &cfg.usb_can))
                return Status(ErrorCode::EInvalidConfig);
            std::string key = ep.device;
            const auto module_key = ModuleKey(ep.lys);
            if (group == &cfg.usb_can && ep.lys.present && !module_key.empty() && ep.lys.channel_present) {
                if (!lys_channels.insert(module_key + ":" + std::to_string(ep.lys.channel)).second)
                    return Status(ErrorCode::EConfigConflict);
                // LYS physical identity is module + channel, not its logical
                // description. Empty-serial inventory has no module identity.
                key = "lys:" + module_key + ":" + std::to_string(ep.lys.channel);
            }
            if (key.front() == '/') {
                if (canonical_aware) {
                    std::error_code error;
                    const auto resolved = std::filesystem::weakly_canonical(key, error);
                    key = error ? std::filesystem::path(key).lexically_normal().string() : resolved.string();
                } else {
                    key = std::filesystem::path(key).lexically_normal().string();
                }
            }
            if (!physical.insert(key).second) return Status(ErrorCode::EConfigConflict);
            if (group == &cfg.rs485 || group == &cfg.rs485_usb) {
                if (ep.baudrate == 0 || ep.serial.baudrate != ep.baudrate || ep.serial.data_bits < 5 || ep.serial.data_bits > 8 ||
                    (ep.serial.stop_bits != 1 && ep.serial.stop_bits != 2) ||
                    (ep.serial.parity != 'N' && ep.serial.parity != 'E' && ep.serial.parity != 'O') ||
                    ep.serial.read_timeout_ms <= 0 || ep.serial.direction_delay_us < 0) return Status(ErrorCode::EInvalidConfig);
            } else if (ep.direction_mode != SerialDirectionMode::KernelRs485) {
                // 方向模式只对串口端点有意义。CAN/软件端点写了就说明配错了位置，
                // 必须报错——静默忽略会让人以为换向已经切过去了。
                return Status(ErrorCode::EInvalidConfig);
            }
            if (group == &cfg.mock_buses && (ep.protocol != "software" || ep.device.rfind("software:", 0) != 0)) return Status(ErrorCode::EInvalidConfig);
            buses.push_back(&ep);
        }
    }
    std::set<driver::InstanceId> ids; std::set<std::string> names, addresses;
    for (const auto& x : cfg.instances) {
        // pending 实例只核身份：没有总线、没有 model_options，也不许有
        if (x.pending) {
            if (x.instance_id == 0 || !ids.insert(x.instance_id).second ||
                !driver::IsValidRuntimeId(x.runtime_id.data(), x.runtime_id.size()) ||
                !names.insert(x.runtime_id).second || x.inventory_id.empty() || x.model.empty() ||
                !x.limits_present || x.max_age_ms == 0) return Status(ErrorCode::EInvalidConfig);
            continue;
        }
        if (!ValidModelOptions(x)) return Status(ErrorCode::EInvalidConfig);
        if (x.instance_id == 0 || !ids.insert(x.instance_id).second ||
            !driver::IsValidRuntimeId(x.runtime_id.data(), x.runtime_id.size()) || !names.insert(x.runtime_id).second ||
            x.inventory_id.empty() || x.model.empty() || !x.limits_present ||
            !std::isfinite(x.limits.max_percent) || x.limits.max_percent < 0 || x.limits.max_percent > 100 ||
            x.limits.max_raw_throttle > 8191 ||
            !std::isfinite(x.limits.max_climb_speed_mps) || x.limits.max_climb_speed_mps < 0 || x.max_age_ms == 0 ||
            static_cast<unsigned>(x.completion_basis) > static_cast<unsigned>(driver::CompletionBasis::FeedbackReached)) return Status(ErrorCode::EInvalidConfig);
        for (char c : x.model) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return Status(ErrorCode::EInvalidConfig);
        const BusEndpoint* bus = nullptr;
        for (auto* candidate : buses) if (candidate->logical == x.bus) bus = candidate;
        // TS5009 与 IM57 的收发 COB-ID 区间互不重叠，同号不算同一端点。
        const auto domain = x.model == "ts5009_36b" ? ":ts5009:" : ":";
        if (!bus || !addresses.insert(x.bus + domain + std::to_string(x.address)).second) return Status(ErrorCode::EConfigConflict);
        if ((bus->protocol == "modbus" && (x.address == 0 || x.address > 247)) ||
            (bus->protocol == "canopen" && (x.address == 0 || x.address > 127))) return Status(ErrorCode::EInvalidConfig);
    }
    for (const auto& x : cfg.instances)
        if (!x.pending && x.lift_options.runtime.present && x.model != "ts5009_36b") {
            const auto status = ValidateLiftBinding(cfg, x);
            if (!status.ok()) return status;
        }
    return ValidateAuxiliaryBindings(cfg);
}
Status ValidateDriverConfig(const DeviceConfig& cfg) {
    return ValidateDriverConfigImpl(cfg, true);
}
Status ValidateDriverConfigLexical(const DeviceConfig& cfg) {
    return ValidateDriverConfigImpl(cfg, false);
}
Status ValidateRuntimeConfig(const DeviceConfig& cfg) {
    auto legacy = ValidateConfig(cfg); if (!legacy.ok()) return legacy;
    if (!cfg.timeout_max_ms || cfg.direct_allowed_peers.size() > 64 ||
        cfg.direct_takeover_idle_ms < cfg.heartbeat_interval_ms ||
        cfg.direct_takeover_idle_ms > cfg.heartbeat_timeout_ms) return Status(ErrorCode::EInvalidConfig);
    std::set<std::string> peers;
    for (const auto& peer : cfg.direct_allowed_peers) {
        in_addr ip{};
        char canonical[INET_ADDRSTRLEN]{};
        if (inet_pton(AF_INET, peer.c_str(), &ip) != 1 ||
            !inet_ntop(AF_INET, &ip, canonical, sizeof(canonical)) || peer != canonical ||
            ip.s_addr == INADDR_ANY || ip.s_addr == INADDR_BROADCAST || IN_MULTICAST(ntohl(ip.s_addr)) ||
            !peers.insert(peer).second) return Status(ErrorCode::EInvalidConfig);
    }
    if (cfg.schema_version != 2 || !cfg.require_time_sync_before_signed_ops || cfg.rt.sync_enabled ||
        (!cfg.server_url.empty() && cfg.server_url.rfind("wss://", 0) != 0) ||
        cfg.listen_port == 0 || cfg.iface_g30.empty() || cfg.iface_uplink.empty() || cfg.iface_g30 == cfg.iface_uplink ||
        cfg.heartbeat_interval_ms == 0 || cfg.heartbeat_timeout_ms <= cfg.heartbeat_interval_ms || cfg.status_interval_ms != 1000) return Status(ErrorCode::EInvalidConfig);
    if (cfg.runtime.rt_priority == 0 || cfg.runtime.rt_priority > 99 || cfg.runtime.rt_cpus.empty() || cfg.runtime.boundary_cpus.empty()) return Status(ErrorCode::EInvalidConfig);
    std::set<int> cpus;
    for (const auto* group : {&cfg.runtime.rt_cpus, &cfg.runtime.boundary_cpus}) for (int cpu : *group) {
        if (cpu < 0 || cpu > 1023 || !cpus.insert(cpu).second) return Status(ErrorCode::EInvalidConfig);
    }
    in_addr address{};
    if (inet_pton(AF_INET, cfg.listen_address.c_str(), &address) != 1 || address.s_addr == INADDR_ANY || address.s_addr == INADDR_BROADCAST) return Status(ErrorCode::EInvalidConfig);
    auto absolute = [](const std::string& path) {
        return !path.empty() && path.front() == '/' && std::filesystem::path(path).lexically_normal().string() == path && path.find('\0') == std::string::npos;
    };
    if ((!cfg.estop_latch_file.empty() && (!absolute(cfg.estop_latch_file) ||
        cfg.estop_latch_file.rfind(cfg.storage.data_root + "/", 0) != 0)) ||
        cfg.replay_max_records < 6 || cfg.replay_max_bytes < 4096 ||
        cfg.storage.log_retention_days == 0 || cfg.storage.log_retention_days > 3650 ||
        cfg.storage.log_max_bytes < 4096 || cfg.storage.log_max_bytes > 16777216 ||
        cfg.storage.log_archive_max_bytes < cfg.storage.log_max_bytes ||
        cfg.storage.log_archive_max_bytes > 1073741824) return Status(ErrorCode::EInvalidConfig);
    if (!absolute(cfg.authorized_users_file) || !absolute(cfg.device_key_file) || !absolute(cfg.replay_state_file) ||
        cfg.replay_state_file.rfind(cfg.storage.data_root + "/", 0) != 0) return Status(ErrorCode::EInvalidConfig);
    std::set<std::string> endpoints;
    for (const auto* ep : {&cfg.ipc.command_endpoint, &cfg.ipc.state_endpoint, &cfg.ipc.video_endpoint}) {
        if (ep->rfind("ipc://", 0) != 0 || !absolute(ep->substr(6)) || ep->size() > 110 || !endpoints.insert(*ep).second) return Status(ErrorCode::EInvalidConfig);
    }
    return Status::Ok();
}

}  // namespace km3
