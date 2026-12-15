#pragma once
#include "km3/hal/rs485_device.hpp"
namespace km3 {
// 半双工方向由谁控制，必须由调用者显式选择，不允许"ioctl 失败就自动退回"：
//   KernelRs485     —— 内核对 TIOCSRS485 的 485 状态机；端口没有 DE/RE 引脚时打不开。
//   PseudoTerminal  —— 台架伪终端，不做方向设置，只接受 /dev/pts/*。
//   TransceiverAuto —— 方向交给板载 485 收发器自动换向：把内核 485 状态机显式关掉
//                      （并回读核对），排空发送只查 TIOCOUTQ，不查依赖内核状态机的
//                      TIOCSERGETLSR。端口本身没有 485 能力时同样成立。
enum class SerialDirectionMode { KernelRs485, PseudoTerminal, TransceiverAuto };
// 单owner非RT；超时/不可信响应后永久poison该对象，关闭重开不能消除迟到响应风险。
// 只有外部确认对端重启/清空后才可构造新对象，不自动重试。
class SerialRs485Device final : public IRs485Device {
public:
    SerialRs485Device(std::string logical_name,std::string path,Rs485Backend,SerialConfig,
                      SerialDirectionMode = SerialDirectionMode::KernelRs485);
    ~SerialRs485Device() override;
    const std::string& LogicalName() const noexcept override { return logical_; }
    Rs485Backend Backend() const noexcept override { return backend_; }
    const SerialConfig& Config() const noexcept override { return config_; }
    Status Open() noexcept override;
    Status Close() noexcept override;
    bool IsOpen() const noexcept override { return fd_>=0; }
    DeviceStatus StatusOf() const override;
    Result<ModbusResponse> ModbusRead(std::uint8_t,ModbusFunction,std::uint16_t,std::uint16_t) override;
    Status ModbusWrite(std::uint8_t,ModbusFunction,std::uint16_t,const std::vector<std::uint16_t>&) override;
    Result<std::vector<std::uint8_t>> Transact(const std::vector<std::uint8_t>&,std::size_t) override;
    Status WriteOnly(const std::vector<std::uint8_t>&) override;
    Status RecoverSession() override;
    Rs485BusStats Stats() const override { return stats_; }
    bool IsPoisoned() const noexcept { return poisoned_; }
private:
    Result<std::vector<std::uint8_t>> Exchange(const std::vector<std::uint8_t>&,std::size_t,bool modbus);
    Status WriteAndDrain(const std::vector<std::uint8_t>&,std::uint64_t deadline);
    Status Poison(ErrorCode);
    std::string logical_,path_;
    Rs485Backend backend_;
    SerialConfig config_;
    SerialDirectionMode direction_;
    int fd_ = -1;
    bool poisoned_ = false;
    Rs485BusStats stats_;
};
}
