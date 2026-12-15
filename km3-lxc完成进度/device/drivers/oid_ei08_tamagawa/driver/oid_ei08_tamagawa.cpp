#include "km3/drivers/oid_ei08_tamagawa.hpp"

namespace km3::drivers::oid_ei08_tamagawa {
namespace {
constexpr std::uint8_t kReadPosition = 0x1A;
constexpr std::size_t kPositionResponseSize = 11;
constexpr std::uint8_t kEncoderId = 0x11;
constexpr std::uint8_t kReservedStatus = 0xCF;
constexpr std::uint8_t kReservedAlarm = 0x1A;
}  // namespace

// EI08 V1.0 pp. 15–17, 20: ID3 control, status, data, alarm and whole-frame XOR.
Result<Sample> DecodePosition(const std::vector<std::uint8_t>& response) {
    if (response.size() != kPositionResponseSize || response[0] != kReadPosition ||
        response[5] != kEncoderId || response[8] != 0 || (response[1] & kReservedStatus) != 0 ||
        (response[9] & kReservedAlarm) != 0) {
        return Result<Sample>::Err(ErrorCode::EVerifyFailed);
    }
    std::uint8_t checksum = 0;
    for (const auto byte : response) {
        checksum ^= byte;
    }

    const auto single = static_cast<std::uint32_t>(response[2]) |
                        (static_cast<std::uint32_t>(response[3]) << 8) |
                        (static_cast<std::uint32_t>(response[4]) << 16);
    if (checksum != 0 || single >= kCountsPerTurn) {
        return Result<Sample>::Err(ErrorCode::EVerifyFailed);
    }
    const auto turns = static_cast<std::uint16_t>(static_cast<std::uint16_t>(response[6]) |
                                                  (static_cast<std::uint16_t>(response[7]) << 8));
    const auto total = static_cast<std::uint64_t>(turns) * kCountsPerTurn + single;
    const auto status = response[1];
    const auto alarm = response[9];
    return Result<Sample>::Ok(
        Sample{single, turns, total, status, alarm, status == 0 && alarm == 0});
}

Result<Sample> ReadPosition(IRs485Device& port) {
    const auto& config = port.Config();
    if (port.Backend() != Rs485Backend::UsbSerial || config.baudrate != kBaudrate ||
        config.data_bits != 8 || config.stop_bits != 1 || config.parity != 'N') {
        return Result<Sample>::Err(ErrorCode::EInvalidConfig);
    }
    const auto response = port.Transact({kReadPosition}, kPositionResponseSize);
    if (!response.ok()) {
        return Result<Sample>::Err(response.code());
    }
    return DecodePosition(response.value());
}

}  // namespace km3::drivers::oid_ei08_tamagawa
