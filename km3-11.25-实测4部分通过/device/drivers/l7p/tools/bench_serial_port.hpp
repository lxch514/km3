/**
 * @file    bench_serial_port.hpp
 * @brief   L7P 台架私有串口：跳过内核 485 方向控制的最小实现
 *
 * @hardware
 *   型号：雷赛 L7P 系列交流伺服
 *   ID  ：0x02（站号，P05.31）
 *   端口：由 --port 指定，代码里不写死设备节点
 *   波特率：9600
 *   通信协议：Modbus RTU (8N1)，半双工由板载 485 收发器自动换向
 *
 * @note
 *   - 只服务和单模块台架，不参与整机；整机走 HostTransportFactory + SerialRs485Device。
 *   - 与共享 HAL 的差别只有两处：内核 485 状态机的处理方式（这里同样显式关掉并核对）；
 *     排空发送时不查 SER_TEMT。其余事务语义（发前残帧即 poison、截止期限、异常帧按
 *     5 字节收）逐条对齐。
 *   - 共享 HAL 改动后必须同步本文件，否则台架结论不再代表整机路径。
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "km3/hal/rs485_device.hpp"

namespace km3::drivers::l7p::bench {

class BenchSerialPort final : public IRs485Device {
public:
    BenchSerialPort(std::string logical_name, std::string path, SerialConfig config);
    ~BenchSerialPort() override;

    const std::string& LogicalName() const noexcept override { return logical_; }
    Rs485Backend Backend() const noexcept override { return Rs485Backend::NativeSerial; }
    const SerialConfig& Config() const noexcept override { return config_; }
    Status Open() noexcept override;
    Status Close() noexcept override;
    bool IsOpen() const noexcept override { return fd_ >= 0; }
    DeviceStatus StatusOf() const override;
    Result<ModbusResponse> ModbusRead(std::uint8_t, ModbusFunction, std::uint16_t,
                                      std::uint16_t) override;
    Status ModbusWrite(std::uint8_t, ModbusFunction, std::uint16_t,
                       const std::vector<std::uint16_t>&) override;
    Result<std::vector<std::uint8_t>> Transact(const std::vector<std::uint8_t>&,
                                               std::size_t) override;
    Status WriteOnly(const std::vector<std::uint8_t>&) override;
    Rs485BusStats Stats() const override { return stats_; }

    bool IsPoisoned() const noexcept { return poisoned_; }

private:
    Result<std::vector<std::uint8_t>> Exchange(const std::vector<std::uint8_t>&, std::size_t,
                                               bool modbus);
    Status WriteAndDrain(const std::vector<std::uint8_t>&, std::uint64_t deadline);
    Status Poison(ErrorCode);

    std::string logical_, path_;
    SerialConfig config_;
    int fd_ = -1;
    bool poisoned_ = false;
    Rs485BusStats stats_;
};

}  // namespace km3::drivers::l7p::bench
