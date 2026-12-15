#include "wtgahrs02a_registration.hpp"

#include "km3/lift/binding_adapter.hpp"

namespace km3::drivers::wtgahrs02a {
namespace {

Result<driver::IDriver*> Create(const driver::DriverInstanceConfig& config,
                                driver::DriverFactoryContext& context) {
    return lift::CreateSerialBindingAdapter(config, context, "wtgahrs02a",
                                            ErrorCode::ECommandRejected);
}

void Destroy(driver::IDriver* value) noexcept {
    std::unique_ptr<driver::IDriver> owner(value);
}

}  // namespace

driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "wtgahrs02a", Create, Destroy}, false, "imu", nullptr, 0};
}
}  // namespace km3::drivers::wtgahrs02a
