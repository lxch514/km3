#include "sht30_rs485_driver.hpp"
#include "sht30_rs485_registration.hpp"
namespace km3::drivers::sht30_rs485 {
namespace {
Result<driver::IDriver*> Create(const driver::DriverInstanceConfig&,
                                driver::DriverFactoryContext&) {
    // Protocol provenance / model identity / frozen API gaps remain blocking.
    // Never reinterpret this reference implementation as a physical transport factory.
    return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
}
void Destroy(driver::IDriver* driver) noexcept {
    std::unique_ptr<driver::IDriver> owned(driver);
}
}  // namespace
driver::DriverModelRegistration Registration() {
    return {
        {driver::kDriverApiVersion, "sht30_rs485", Create, Destroy}, true, "sensor", nullptr, 0};
}
}  // namespace km3::drivers::sht30_rs485
