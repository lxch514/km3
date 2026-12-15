#include "oid_ei08_tamagawa_registration.hpp"
namespace km3::drivers::oid_ei08_tamagawa {
namespace {
Result<driver::IDriver*> Create(const driver::DriverInstanceConfig&,
                                driver::DriverFactoryContext&) {
    // This reader is a dependency of the TS runtime, not a standalone driver.
    return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
}
void Destroy(driver::IDriver* value) noexcept {
    std::unique_ptr<driver::IDriver> owner(value);
}
}  // namespace
driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "oid_ei08_tamagawa", Create, Destroy},
            true,
            "sensor",
            nullptr,
            0};
}
}  // namespace km3::drivers::oid_ei08_tamagawa
