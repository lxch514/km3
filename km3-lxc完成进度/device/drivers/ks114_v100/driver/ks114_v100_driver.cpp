#include "ks114_v100_driver.hpp"
#include "ks114_v100_registration.hpp"
namespace km3::drivers::ks114_v100 {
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
    return {{driver::kDriverApiVersion, "ks114_v100", Create, Destroy}, true, "sensor", nullptr, 0};
}
}  // namespace km3::drivers::ks114_v100
