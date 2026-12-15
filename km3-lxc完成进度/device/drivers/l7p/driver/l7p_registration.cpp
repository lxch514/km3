/**
 * @file    l7p_registration.cpp
 * @brief   雷赛 L7P 爬绳器驱动的静态注册：型号描述与实例构造
 *
 * @note
 *   - 只登记 Climb 与 StopClimb；预检、抱闸与停止状态机全部在驱动内部。
 *   - 串口端点由 host 注入，驱动不打开、不关闭、不重建该端点。
 */
#include "l7p_registration.hpp"

#include <cstddef>
#include <iterator>
#include <new>

#include "l7p_config.hpp"
#include "l7p_driver.hpp"

namespace km3::drivers::l7p {

namespace {

constexpr driver::Operation kOperations[]{driver::Operation::Climb, driver::Operation::StopClimb};

Result<driver::IDriver*> Create(const driver::DriverInstanceConfig& config,
                                driver::DriverFactoryContext& context) {
    // 只接受串口端点；型号文件与实例配置缺一项都不构造实例。
    if (context.config == nullptr || context.rs485 == nullptr || context.can != nullptr) {
        return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    }
    const auto loaded = LoadL7pConfigFile(L7pConfigPath());
    if (!loaded) {
        return Result<driver::IDriver*>::Err(loaded.code());
    }
    L7pConfig settings = loaded.value();
    const auto applied = ApplyInstanceConfig(*context.config, settings);
    if (!applied) {
        return Result<driver::IDriver*>::Err(applied.code());
    }
    const auto validated = ValidateL7pConfig(settings);
    if (!validated) {
        return Result<driver::IDriver*>::Err(validated.code());
    }
    if (config.instance_id != settings.instance_id) {
        return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    }
    auto* created = new (std::nothrow) ClimbDriver(settings, context.boot_id, *context.rs485);
    if (created == nullptr) {
        return Result<driver::IDriver*>::Err(ErrorCode::EInternal);
    }
    return Result<driver::IDriver*>::Ok(created);
}

void Destroy(driver::IDriver* value) noexcept { delete value; }

}  // namespace

driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "l7p", Create, Destroy},
            false,
            "climber",
            kOperations,
            std::size(kOperations),
            nullptr,
            nullptr};
}

}  // namespace km3::drivers::l7p
