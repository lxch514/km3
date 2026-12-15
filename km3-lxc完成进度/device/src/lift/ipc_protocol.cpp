#include "ipc_protocol.hpp"
#include <cstring>
namespace km3::lift {
bool FitsWireConfig(const LysConfig& c) {
    if (c.logical.find('\0') != std::string::npos || c.serial.find('\0') != std::string::npos ||
        c.fixed_fd2_physical_port.find('\0') != std::string::npos ||
        c.ownership_directory.find('\0') != std::string::npos)
        return false;
    return c.logical.size() < sizeof(WireConfig{}.logical) &&
           c.serial.size() < sizeof(WireConfig{}.serial) &&
           c.fixed_fd2_physical_port.size() < sizeof(WireConfig{}.port) &&
           c.ownership_directory.size() < sizeof(WireConfig{}.ownership);
}
WireConfig ToWireConfig(const LysConfig& c) {
    WireConfig w;
    auto copy = [](auto& dest, const std::string& value) {
        std::strncpy(dest, value.c_str(), sizeof(dest) - 1);
    };
    copy(w.logical, c.logical);
    copy(w.serial, c.serial);
    copy(w.port, c.fixed_fd2_physical_port);
    copy(w.ownership, c.ownership_directory);
    w.device_type = c.device_type;
    w.channel = c.channel;
    w.mode = static_cast<std::uint32_t>(c.mode);
    w.capability = static_cast<std::uint32_t>(c.capability_source);
    w.nominal_bitrate = c.nominal_bitrate;
    w.data_bitrate = c.data_bitrate;
    w.nominal_timing = c.nominal_timing;
    w.data_timing = c.data_timing;
    w.scan_limit = c.scan_limit;
    w.lock_timeout_us = c.lock_timeout_us;
    w.call_budget_us = c.call_budget_us;
    return w;
}

Result<LysConfig> FromWireConfig(const WireConfig& w) {
    if (!std::memchr(w.logical, 0, sizeof w.logical) ||
        !std::memchr(w.serial, 0, sizeof w.serial) || !std::memchr(w.port, 0, sizeof w.port) ||
        !std::memchr(w.ownership, 0, sizeof w.ownership) || w.mode > 1 || w.capability > 1 ||
        w.channel > 1 || w.device_type != 41 || w.nominal_bitrate != 1000000 ||
        w.data_bitrate != 5000000 || w.nominal_timing != 0x01400106 ||
        w.data_timing != 0x00800001 || w.scan_limit != 16 || w.lock_timeout_us != 2000 ||
        w.call_budget_us != 2000)
        return Result<LysConfig>::Err(ErrorCode::EInvalidConfig);
    LysConfig c;
    c.logical = w.logical;
    c.serial = w.serial;
    c.fixed_fd2_physical_port = w.port;
    c.ownership_directory = w.ownership;
    c.device_type = w.device_type;
    c.channel = w.channel;
    c.mode = static_cast<LysMode>(w.mode);
    c.capability_source = static_cast<LysCapabilitySource>(w.capability);
    c.nominal_bitrate = w.nominal_bitrate;
    c.data_bitrate = w.data_bitrate;
    c.nominal_timing = w.nominal_timing;
    c.data_timing = w.data_timing;
    c.scan_limit = w.scan_limit;
    c.lock_timeout_us = w.lock_timeout_us;
    c.call_budget_us = w.call_budget_us;
    return Result<LysConfig>::Ok(std::move(c));
}
}  // namespace km3::lift
