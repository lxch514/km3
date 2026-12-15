/**
 * @file    x6_plus_registration.cpp
 * @brief   推进风扇 ESC 驱动的静态注册：模型描述、实例构造与接收分发
 *
 * @note
 *   - 只登记 SetThrusterPercent：使能、ThrottleSelect 与改节点号都不在驱动边界内。
 *   - 实例地址按 (油门通道号 << 8) | ESC node id 解包，两段都必须显式给出。
 */
#include "x6_plus_registration.hpp"

#include <cstdint>
#include <iterator>
#include <new>
#include <vector>

#include "x6_plus_bus.hpp"
#include "x6_plus_driver.hpp"

namespace km3::drivers::x6_plus {

namespace {

constexpr driver::Operation kOperations[]{driver::Operation::SetThrusterPercent};

Result<driver::IDriver*> Create(const driver::DriverInstanceConfig& config,
                                driver::DriverFactoryContext& context) {
    if (context.config == nullptr || context.can == nullptr || context.rs485 != nullptr) {
        return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    }
    // 通道号是 ESC 侧配置（决定它取 RawCommand 的哪一路），node id 是它在总线上的身份。
    const std::uint32_t channel = (config.address >> 8U) & 0x0FU;
    const std::uint32_t node = config.address & 0x7FU;
    if (channel < kChannelNumberMin || channel > kChannelNumberMax || node < kNodeIdMin ||
        node > kNodeIdMax) {
        return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    }
    BusFrameState* bus = AcquireBus(config.bus);
    if (bus == nullptr) {
        return Result<driver::IDriver*>::Err(ErrorCode::EInternal);
    }
    auto* created = new (std::nothrow) PropulsionFanDriver(config, context, *bus);
    if (created == nullptr) {
        ReleaseBus(bus);
        return Result<driver::IDriver*>::Err(ErrorCode::EInternal);
    }
    return Result<driver::IDriver*>::Ok(created);
}

void Destroy(driver::IDriver* value) noexcept {
    delete value;
}

std::vector<CanFilter> CanFilters(const driver::IDriver& instance) {
    return static_cast<const PropulsionFanDriver&>(instance).Filters();
}

void ReceiveCan(driver::IDriver& instance, const CanFrame& frame) {
    static_cast<PropulsionFanDriver&>(instance).OnFrame(frame);
}

}  // namespace

driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "x6_plus", Create, Destroy},
            false,
            "thruster",
            kOperations,
            std::size(kOperations),
            CanFilters,
            ReceiveCan};
}

}  // namespace km3::drivers::x6_plus
