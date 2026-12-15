#include "mock_climber_registration.hpp"
namespace km3::drivers::mock_climber {
namespace {
constexpr driver::Operation kOperations[]{driver::Operation::Climb, driver::Operation::StopClimb};
Result<driver::IDriver*> Create(const driver::DriverInstanceConfig&, driver::DriverFactoryContext& context) {
    if (!context.config || context.can || context.rs485) return Result<driver::IDriver*>::Err(ErrorCode::EInvalidConfig);
    return Result<driver::IDriver*>::Ok(new driver::SoftwareDriver(context,kOperations,sizeof(kOperations)/sizeof(kOperations[0])));
}
void Destroy(driver::IDriver* value) noexcept { delete value; }
}
driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion,"mock_climber",Create,Destroy},true,"climber",kOperations,sizeof(kOperations)/sizeof(kOperations[0])};
}
}
