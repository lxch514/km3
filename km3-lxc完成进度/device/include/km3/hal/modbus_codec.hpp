#pragma once
#include "km3/hal/rs485_device.hpp"
namespace km3::modbus {
void AppendCrc(std::vector<std::uint8_t>&);
bool VerifyCrc(const std::vector<std::uint8_t>&);
Result<std::vector<std::uint8_t>> EncodeRead(std::uint8_t, ModbusFunction, std::uint16_t, std::uint16_t);
Result<std::vector<std::uint8_t>> EncodeWrite(std::uint8_t, ModbusFunction, std::uint16_t, const std::vector<std::uint16_t>&);
Result<ModbusResponse> DecodeRead(const std::vector<std::uint8_t>&, std::uint8_t, ModbusFunction, std::uint16_t);
Status VerifyWrite(const std::vector<std::uint8_t>& response, const std::vector<std::uint8_t>& request);
}
