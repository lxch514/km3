#pragma once
// Non-RT single owner, borrowed HAL, no open/close/retry. Register codec stays in HAL.
#include "km3/hal/modbus_codec.hpp"
#include <algorithm>

namespace km3::drivers::modbus {
class Client {
public:
    Client(IRs485Device& device, std::uint8_t slave) : device_(device), slave_(slave) {}
    bool IsPoisoned() const noexcept { return poisoned_; }
    // 端点已经重建（旧句柄与迟到应答一并丢弃）之后调用：新会话才允许重新发事务。
    void Reset() noexcept { poisoned_ = false; }
    Result<ModbusResponse> ReadHolding(std::uint16_t reg, std::uint16_t count) {
        return ReadRegisters(ModbusFunction::ReadHoldingRegisters, reg, count);
    }
    Result<ModbusResponse> ReadInput(std::uint16_t reg, std::uint16_t count) {
        return ReadRegisters(ModbusFunction::ReadInputRegisters, reg, count);
    }
    Status WriteSingle(std::uint16_t reg, std::uint16_t value) {
        return WriteRegisters(ModbusFunction::WriteSingleRegister, reg, {value});
    }
    Status WriteMultiple(std::uint16_t reg, const std::vector<std::uint16_t>& values) {
        return WriteRegisters(ModbusFunction::WriteMultipleRegisters, reg, values);
    }
    Result<std::vector<bool>> ReadCoils(std::uint16_t start, std::uint16_t count) {
        return ReadBits(1, start, count);
    }
    Result<std::vector<bool>> ReadDiscreteInputs(std::uint16_t start, std::uint16_t count) {
        return ReadBits(2, start, count);
    }
    Status WriteCoil(std::uint16_t index, bool enabled) {
        if (!ValidSlave())
            return Status(ErrorCode::EInvalidRequest);
        if (poisoned_)
            return Status(ErrorCode::ECommandRejected);
        auto request = Request(5, index, enabled ? 65280U : 0U);
        auto response = device_.Transact(request, 8);
        if (!response.ok())
            return Failure(response.code());
        if (!km3::modbus::VerifyCrc(response.value()) || response.value() != request)
            return Failure(ErrorCode::EVerifyFailed);
        return Status::Ok();
    }

private:
    bool ValidSlave() const noexcept { return slave_ >= 1 && slave_ <= 247; }
    bool ValidRange(std::uint16_t start, std::size_t count, std::size_t maximum) const noexcept {
        return ValidSlave() && count > 0 && count <= maximum &&
               static_cast<std::uint32_t>(start) + count <= 65536U;
    }
    Status Failure(ErrorCode error) {
        // No transaction identifier: an untrusted/late response must never satisfy the next
        // request. A valid Modbus exception is a rejection, not a desynchronization. HAL owns its
        // framing checks.
        if (error != ErrorCode::ECommandRejected && error != ErrorCode::EInvalidRequest)
            poisoned_ = true;
        return Status(error);
    }
    Result<ModbusResponse> ReadRegisters(ModbusFunction function, std::uint16_t reg,
                                         std::uint16_t count) {
        if (!ValidRange(reg, count, 125))
            return Result<ModbusResponse>::Err(ErrorCode::EInvalidRequest);
        if (poisoned_)
            return Result<ModbusResponse>::Err(ErrorCode::ECommandRejected);
        auto response = device_.ModbusRead(slave_, function, reg, count);
        if (!response.ok())
            return Result<ModbusResponse>::Err(Failure(response.code()).code());
        if (response.value().registers.size() != count)
            return Result<ModbusResponse>::Err(Failure(ErrorCode::EVerifyFailed).code());
        return response;
    }
    Status WriteRegisters(ModbusFunction function, std::uint16_t reg,
                          const std::vector<std::uint16_t>& values) {
        if (!ValidRange(reg, values.size(),
                        function == ModbusFunction::WriteSingleRegister ? 1 : 123))
            return Status(ErrorCode::EInvalidRequest);
        if (poisoned_)
            return Status(ErrorCode::ECommandRejected);
        auto status = device_.ModbusWrite(slave_, function, reg, values);
        return status.ok() ? status : Failure(status.code());
    }
    std::vector<std::uint8_t> Request(std::uint8_t function, std::uint16_t start,
                                      std::uint16_t value) const {
        std::vector<std::uint8_t> frame{slave_,
                                        function,
                                        static_cast<std::uint8_t>(start >> 8U),
                                        static_cast<std::uint8_t>(start),
                                        static_cast<std::uint8_t>(value >> 8U),
                                        static_cast<std::uint8_t>(value)};
        km3::modbus::AppendCrc(frame);
        return frame;
    }
    Result<std::vector<bool>> ReadBits(std::uint8_t function, std::uint16_t start,
                                       std::uint16_t count) {
        if (!ValidRange(start, count, 2000))
            return Result<std::vector<bool>>::Err(ErrorCode::EInvalidRequest);
        if (poisoned_)
            return Result<std::vector<bool>>::Err(ErrorCode::ECommandRejected);
        const std::size_t bytes = (count + 7U) / 8U;
        auto response = device_.Transact(Request(function, start, count), 5U + bytes);
        if (!response.ok())
            return Result<std::vector<bool>>::Err(Failure(response.code()).code());
        const auto& frame = response.value();
        if (frame.size() < 5 || !km3::modbus::VerifyCrc(frame) || frame[0] != slave_)
            return Result<std::vector<bool>>::Err(Failure(ErrorCode::EVerifyFailed).code());
        if (frame.size() == 5 && frame[1] == static_cast<std::uint8_t>(function | 128U) &&
            frame[2] != 0)
            return Result<std::vector<bool>>::Err(ErrorCode::ECommandRejected);
        if (frame.size() != 5U + bytes || frame[1] != function || frame[2] != bytes)
            return Result<std::vector<bool>>::Err(Failure(ErrorCode::EVerifyFailed).code());
        // Unused high bits must be zero (Modbus bit packing); never invent missing bits as false.
        if (count % 8U && (frame[2U + bytes] >> (count % 8U)) != 0)
            return Result<std::vector<bool>>::Err(Failure(ErrorCode::EVerifyFailed).code());
        std::vector<bool> bits;
        bits.reserve(count);
        for (std::uint16_t i = 0; i < count; ++i)
            bits.push_back((frame[3U + i / 8U] & (1U << (i % 8U))) != 0);
        return Result<std::vector<bool>>::Ok(std::move(bits));
    }
    IRs485Device& device_;
    std::uint8_t slave_;
    bool poisoned_ = false;
};
}  // namespace km3::drivers::modbus
