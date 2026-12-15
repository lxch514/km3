#include "mock_c6_probe_registration.hpp"
namespace km3::drivers::mock_c6_probe {
namespace {
constexpr driver::Operation kOperations[]{driver::Operation::SetThrusterPercent};
Result<driver::IDriver*> Create(const driver::DriverInstanceConfig&, driver::DriverFactoryContext& context) {
    if (!context.config || context.can || context.rs485) return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    return Result<driver::IDriver*>::Ok(new driver::SoftwareDriver(context,kOperations,sizeof(kOperations)/sizeof(kOperations[0])));
}
void Destroy(driver::IDriver* value) noexcept { delete value; }
}
driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion,"mock_c6_probe",Create,Destroy},true,"c6_probe",kOperations,sizeof(kOperations)/sizeof(kOperations[0])};
}
}
