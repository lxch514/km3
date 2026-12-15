/**
 * @file    relay_config.cpp
 * @brief   继电器型号参数文件解析与实例配置覆盖
 *
 * @hardware
 *   型号：ZS-DI0-R-10A-10-R-485
 *   ID  ：0x12（站号 18，用户确认）
 *   端口：host 注入的逻辑总线 rs485-1
 *   波特率：9600，8N1
 *   通信协议：Modbus RTU（FC01 / FC05）
 *
 * @note
 *   - key = value 明文格式，未知键、重复键、多余字符与越界值一律拒绝。
 *   - 站号、时效与停止批准以实例配置为准；文件不能自授停止批准。
 */

#include "relay_config.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace km3::drivers::zs_di0_r_10a_10_r_485 {
namespace {
// 型号参数文件只认这些键；写错一个字母就是缺项，不会静默用默认值。
enum Field : std::uint32_t {
    kFieldInstanceId = 1U << 0U,
    kFieldSlave = 1U << 1U,
    kFieldChannelCount = 1U << 2U,
    kFieldForward = 1U << 3U,
    kFieldReverse = 1U << 4U,
    kFieldForwardPair = 1U << 8U,
    kFieldReversePair = 1U << 9U,
    kFieldMaxAge = 1U << 5U,
    kFieldPoll = 1U << 6U,
    kFieldReversalGap = 1U << 7U,
};
constexpr std::uint32_t kAllFields = (1U << 10U) - 1U;

std::string Trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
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

Status ValidateRelayConfig(const RelayConfig& config) noexcept {
    // 十路是本型号的物理事实；通道号必须落在板载范围内，且正反转不得同一个通道。
    if (!config.instance_id || config.slave < 1 || config.slave > 247 ||
        config.channel_count < 1 || config.channel_count > kChannelCount ||
        config.forward_channel < 1 || config.forward_channel > config.channel_count ||
        config.reverse_channel < 1 || config.reverse_channel > config.channel_count ||
        config.forward_channel == config.reverse_channel || config.max_age_ms == 0 ||
        config.max_age_ms > 60000 || config.poll_interval_us == 0 ||
        config.poll_interval_us > 1000000 || config.reversal_gap_ms == 0 ||
        config.reversal_gap_ms > 60000) {
        return Status(ErrorCode::EInvalidConfig);
    }
    // 四路必须互异且连续，FC0F 只更新这四路线圈，不触及其他输出。
    std::array<std::uint16_t, 4> channels{{config.forward_channel, config.reverse_channel,
        config.forward_pair_channel, config.reverse_pair_channel}};
    std::sort(channels.begin(), channels.end());
    if (channels[0] < 1 || channels[3] > config.channel_count ||
        channels[3] - channels[0] != 3 ||
        std::adjacent_find(channels.begin(), channels.end()) != channels.end())
        return Status(ErrorCode::EInvalidConfig);
    // 新鲜度窗口至少容得下两次巡检：窗口不大于一个巡检间隔时，正常在线也会周期性判陈旧，
    // 毛刷状态会在“有效/陈旧”之间来回跳，遥控与停车判据都拿不到稳定结论。
    if (static_cast<std::uint64_t>(config.poll_interval_us) * 2U >
        static_cast<std::uint64_t>(config.max_age_ms) * 1000U) {
        return Status(ErrorCode::EInvalidConfig);
    }
    return Status::Ok();
}

Result<RelayConfig> ParseRelayConfig(const std::string& text) {
    RelayConfig config;
    std::uint32_t seen = 0;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        const auto comment = line.find('#');
        if (comment != std::string::npos) line.erase(comment);
        const auto entry = Trim(line);
        if (entry.empty()) continue;
        const auto equals = entry.find('=');
        if (equals == std::string::npos) return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
        const auto key = Trim(entry.substr(0, equals));
        const auto value = Trim(entry.substr(equals + 1));
        if (key.empty() || value.empty()) return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
        std::uint32_t field = 0;
        long integer = 0;
        if (key == "instance_id") {
            field = kFieldInstanceId;
            if (!ToLong(value, integer) || integer < 1 || integer > 65535)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.instance_id = static_cast<driver::InstanceId>(integer);
        } else if (key == "slave") {
            field = kFieldSlave;
            if (!ToLong(value, integer) || integer < 1 || integer > 247)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.slave = static_cast<std::uint8_t>(integer);
        } else if (key == "channel_count") {
            field = kFieldChannelCount;
            if (!ToLong(value, integer) || integer < 1 || integer > kChannelCount)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.channel_count = static_cast<std::uint16_t>(integer);
        } else if (key == "forward_channel") {
            field = kFieldForward;
            if (!ToLong(value, integer) || integer < 1 || integer > kChannelCount)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.forward_channel = static_cast<std::uint16_t>(integer);
        } else if (key == "reverse_channel") {
            field = kFieldReverse;
            if (!ToLong(value, integer) || integer < 1 || integer > kChannelCount)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.reverse_channel = static_cast<std::uint16_t>(integer);
        } else if (key == "forward_pair_channel" || key == "reverse_pair_channel") {
            const bool forward = key == "forward_pair_channel";
            field = forward ? kFieldForwardPair : kFieldReversePair;
            if (!ToLong(value, integer) || integer < 1 || integer > kChannelCount)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            if (forward) config.forward_pair_channel = static_cast<std::uint16_t>(integer);
            else config.reverse_pair_channel = static_cast<std::uint16_t>(integer);
        } else if (key == "max_age_ms") {
            field = kFieldMaxAge;
            if (!ToLong(value, integer) || integer < 1 || integer > 60000)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.max_age_ms = static_cast<std::uint32_t>(integer);
        } else if (key == "poll_interval_us") {
            field = kFieldPoll;
            if (!ToLong(value, integer) || integer < 1 || integer > 1000000)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.poll_interval_us = static_cast<std::uint32_t>(integer);
        } else if (key == "reversal_gap_ms") {
            field = kFieldReversalGap;
            if (!ToLong(value, integer) || integer < 1 || integer > 60000)
                return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
            config.reversal_gap_ms = static_cast<std::uint32_t>(integer);
        } else {
            // 含 stop_policy_approved 在内的未知键一律拒绝：批准位不能写在型号文件里。
            return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
        }
        if ((seen & field) != 0) return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
        seen |= field;
    }
    if (seen != kAllFields) return Result<RelayConfig>::Err(ErrorCode::EInvalidConfig);
    const auto valid = ValidateRelayConfig(config);
    if (!valid.ok()) return Result<RelayConfig>::Err(valid.code());
    return Result<RelayConfig>::Ok(config);
}

Result<RelayConfig> LoadRelayConfigFile(const std::string& path) {
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.good()) return Result<RelayConfig>::Err(ErrorCode::ENotFound);
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return ParseRelayConfig(buffer.str());
}

const char* RelayConfigPath() noexcept {
    const char* configured = std::getenv("KM3_RELAY_CONF");
    return configured != nullptr && configured[0] != '\0' ? configured : "/etc/km3/relay.conf";
}

Status ApplyRelayInstanceConfig(const DriverInstance& instance, RelayConfig& config) noexcept {
    // 站号、时效与停止批准以实例配置为唯一来源；型号文件无权授予停止策略。
    if (instance.instance_id == 0 || instance.model != "zs_di0_r_10a_10_r_485" ||
        instance.bus.empty() || instance.address < 1 || instance.address > 247 ||
        instance.max_age_ms == 0 || !instance.stop_policy_approved ||
        !instance.relay_options.present) {
        return Status(ErrorCode::EInvalidConfig);
    }
    // 型号文件声明的两路动作必须已在实例声明的通道表里，否则命令会在 host 准入被静默拒掉。
    const auto& declared = instance.relay_options.channels;
    const auto owns = [&declared](std::uint16_t channel) {
        for (const auto candidate : declared)
            if (candidate == channel) return true;
        return false;
    };
    if (!owns(config.forward_channel) || !owns(config.reverse_channel))
        return Status(ErrorCode::EInvalidConfig);
    config.instance_id = instance.instance_id;
    config.slave = static_cast<std::uint8_t>(instance.address);
    config.max_age_ms = instance.max_age_ms;
    config.stop_policy_approved = true;
    return Status::Ok();
}

}  // namespace km3::drivers::zs_di0_r_10a_10_r_485
