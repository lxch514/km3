#include "wtgahrs02a_reference_driver.hpp"
#include "wtgahrs02a_reference_registration.hpp"
namespace km3::drivers::wtgahrs02a_reference {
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
    return {{driver::kDriverApiVersion, "wtgahrs02a_reference", Create, Destroy},
            true,
            "sensor",
            nullptr,
            0};
}
}  // namespace km3::drivers::wtgahrs02a_reference
