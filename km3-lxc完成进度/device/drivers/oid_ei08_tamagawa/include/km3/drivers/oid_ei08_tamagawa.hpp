#pragma once

#include <cstdint>
#include <vector>

#include "km3/hal/rs485_device.hpp"

namespace km3::drivers::oid_ei08_tamagawa {

inline constexpr std::uint32_t kBaudrate = 2500000;
inline constexpr std::uint32_t kCountsPerTurn = 131072;
inline constexpr std::uint64_t kCounterModulus = 1ULL << 33;

struct Sample {
    std::uint32_t single_turn = 0;
    std::uint16_t multi_turn = 0;
    std::uint64_t total_count = 0;
    std::uint8_t status_flags = 0;
    std::uint8_t alarm_flags = 0;
    bool position_healthy = false;
};

// A valid alarm frame keeps its raw fields, but its position is not usable.
Result<Sample> DecodePosition(const std::vector<std::uint8_t>& response);

// Blocking I/O; call only from the sole non-RT owner of a dedicated USB endpoint.
Result<Sample> ReadPosition(IRs485Device& port);

}  // namespace km3::drivers::oid_ei08_tamagawa
