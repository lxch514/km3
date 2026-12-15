/**
 * @file    l7p_config.cpp
 * @brief   L7P 型号参数文件解析与实例配置覆盖
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)
 *
 * @note
 *   - key = value 明文格式，未知键、重复键、多余字符与越界值一律拒绝。
 *   - 站号、限值、时效与停止批准以实例配置为准，文件不能自授停止批准。
 */

#include "l7p_config.hpp"
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include "l7p_registers.hpp"

namespace km3::drivers::l7p {
namespace {
// 型号参数文件只认这些键；写错一个字母就是缺项，不会静默用默认值。
// 停止策略批准不在其中：它只能由实例配置或台架显式开关给出，型号文件无权自授。
enum Field : std::uint32_t {
    kInstanceId = 1U << 0U,
    kSlave = 1U << 1U,
    kRatio = 1U << 2U,
    kUpSign = 1U << 3U,
    kMaxRpm = 1U << 4U,
    kServoOnDi = 1U << 5U,
    kMaxSpeed = 1U << 6U,
    kMaxAge = 1U << 7U,
    kPoll = 1U << 8U,
    kBrakeMargin = 1U << 9U,
    kFeedbackTolerance = 1U << 10U,
    kStoppedTolerance = 1U << 11U,
};
constexpr std::uint32_t kAllFields = (1U << 12U) - 1U;

std::string Trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

bool ToDouble(const std::string& text, double& out) {
    errno = 0;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (errno != 0 || end != text.c_str() + text.size() || text.empty()) return false;
    out = value;
    return true;
}

bool ToLong(const std::string& text, long& out) {
    errno = 0;
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (errno != 0 || end != text.c_str() + text.size() || text.empty()) return false;
    out = value;
    return true;
}
}  // namespace

Status ValidateL7pConfig(const L7pConfig& config) noexcept {
    // 上限检查先于乘法：把 rpm 换算成速度时不能先溢出再判。
    const bool ratio_ok =
        std::isfinite(config.metres_per_motor_revolution) &&
        config.metres_per_motor_revolution > 0 &&
        config.metres_per_motor_revolution <= std::numeric_limits<float>::max() / 214748364.8 * 60.0;
    const bool limits_ok = std::isfinite(config.limits.max_climb_speed_mps) &&
                           config.limits.max_climb_speed_mps > 0;
    if (!config.instance_id || config.slave < 1 || config.slave > 127 || !ratio_ok ||
        (config.up_sign != 1 && config.up_sign != -1) || config.max_rpm == 0 ||
        config.max_rpm > reg::kDriveRpmLimit || config.servo_on_di_index > 7 ||
        !limits_ok || config.max_age_ms == 0 || config.poll_interval_us == 0 ||
        config.poll_interval_us > 1000000 || config.brake_release_margin_us > 1000000 ||
        !std::isfinite(config.feedback_tolerance_rpm) || config.feedback_tolerance_rpm < 0 ||
        !std::isfinite(config.stopped_tolerance_rpm) || config.stopped_tolerance_rpm < 0 ||
        config.stopped_tolerance_rpm > 1) {
        return Status(ErrorCode::EInvalidConfig);
    }
    return Status::Ok();
}

Result<L7pConfig> ParseL7pConfig(const std::string& text) {
    L7pConfig config;
    std::uint32_t seen = 0;
    std::istringstream stream(text);
    std::string line;
    long line_number = 0;
    while (std::getline(stream, line)) {
        ++line_number;
        const auto comment = line.find('#');
        if (comment != std::string::npos) line.erase(comment);
        const auto entry = Trim(line);
        if (entry.empty()) continue;
        const auto equals = entry.find('=');
        if (equals == std::string::npos) return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
        const auto key = Trim(entry.substr(0, equals));
        const auto value = Trim(entry.substr(equals + 1));
        if (key.empty() || value.empty()) return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
        std::uint32_t field = 0;
        long integer = 0;
        double number = 0;
        if (key == "instance_id") {
            field = kInstanceId;
            if (!ToLong(value, integer) || integer < 1 || integer > 65535)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.instance_id = static_cast<driver::InstanceId>(integer);
        } else if (key == "slave") {
            field = kSlave;
            if (!ToLong(value, integer) || integer < 1 || integer > 127)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.slave = static_cast<std::uint8_t>(integer);
        } else if (key == "metres_per_motor_revolution") {
            field = kRatio;
            if (!ToDouble(value, number) || !std::isfinite(number) || number <= 0)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.metres_per_motor_revolution = number;
        } else if (key == "up_sign") {
            field = kUpSign;
            if (!ToLong(value, integer) || (integer != 1 && integer != -1))
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.up_sign = static_cast<int>(integer);
        } else if (key == "max_rpm") {
            field = kMaxRpm;
            if (!ToLong(value, integer) || integer < 1 || integer > reg::kDriveRpmLimit)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.max_rpm = static_cast<std::uint16_t>(integer);
        } else if (key == "servo_on_di_index") {
            field = kServoOnDi;
            if (!ToLong(value, integer) || integer < 0 || integer > 7)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.servo_on_di_index = static_cast<std::uint8_t>(integer);
        } else if (key == "max_climb_speed_mps") {
            field = kMaxSpeed;
            if (!ToDouble(value, number) || !std::isfinite(number) || number <= 0)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.limits.max_climb_speed_mps = static_cast<float>(number);
        } else if (key == "max_age_ms") {
            field = kMaxAge;
            if (!ToLong(value, integer) || integer < 1 || integer > 60000)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.max_age_ms = static_cast<std::uint32_t>(integer);
        } else if (key == "poll_interval_us") {
            field = kPoll;
            if (!ToLong(value, integer) || integer < 1 || integer > 1000000)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.poll_interval_us = static_cast<std::uint32_t>(integer);
        } else if (key == "brake_release_margin_us") {
            field = kBrakeMargin;
            if (!ToLong(value, integer) || integer < 0 || integer > 1000000)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.brake_release_margin_us = static_cast<std::uint32_t>(integer);
        } else if (key == "feedback_tolerance_rpm") {
            field = kFeedbackTolerance;
            if (!ToDouble(value, number) || !std::isfinite(number) || number < 0)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.feedback_tolerance_rpm = number;
        } else if (key == "stopped_tolerance_rpm") {
            field = kStoppedTolerance;
            if (!ToDouble(value, number) || !std::isfinite(number) || number < 0 || number > 1)
                return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
            config.stopped_tolerance_rpm = number;
        } else {
            // 含 stop_policy_approved 在内的未知键一律拒绝：批准位不能写在型号文件里。
            return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
        }
        if ((seen & field) != 0) return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
        seen |= field;
    }
    if (seen != kAllFields) return Result<L7pConfig>::Err(ErrorCode::EInvalidConfig);
    const auto valid = ValidateL7pConfig(config);
    if (!valid.ok()) return Result<L7pConfig>::Err(valid.code());
    return Result<L7pConfig>::Ok(config);
}

Result<L7pConfig> LoadL7pConfigFile(const std::string& path) {
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.good()) return Result<L7pConfig>::Err(ErrorCode::ENotFound);
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return ParseL7pConfig(buffer.str());
}

const char* L7pConfigPath() noexcept {
    const char* configured = std::getenv("KM3_L7P_CONF");
    return configured != nullptr && configured[0] != '\0' ? configured : "/etc/km3/l7p.conf";
}

Status ApplyInstanceConfig(const DriverInstance& instance, L7pConfig& config) noexcept {
    // 站号、限值、时效与停止批准都以实例配置为唯一来源；型号文件不能授予停止策略。
    if (instance.instance_id == 0 || instance.model != "l7p" || instance.bus.empty() ||
        instance.address < 1 || instance.address > 127 || !instance.limits_present ||
        !std::isfinite(instance.limits.max_climb_speed_mps) ||
        instance.limits.max_climb_speed_mps <= 0 || instance.max_age_ms == 0 ||
        !instance.stop_policy_approved) {
        return Status(ErrorCode::EInvalidConfig);
    }
    config.instance_id = instance.instance_id;
    config.slave = static_cast<std::uint8_t>(instance.address);
    config.limits = instance.limits;
    config.max_age_ms = instance.max_age_ms;
    config.stop_policy_approved = true;
    return Status::Ok();
}

}  // namespace km3::drivers::l7p
