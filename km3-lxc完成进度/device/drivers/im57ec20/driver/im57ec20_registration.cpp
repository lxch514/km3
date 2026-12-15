#include "im57ec20_registration.hpp"

#include "km3/lift/binding_adapter.hpp"

namespace km3::im57ec20 {
namespace {

Result<driver::IDriver*> Create(const driver::DriverInstanceConfig& config,
                                driver::DriverFactoryContext& context) {
    return lift::CreateBindingAdapter(config, context, "im57ec20", ErrorCode::ECommandRejected);
}

void Destroy(driver::IDriver* value) noexcept {
    std::unique_ptr<driver::IDriver> owner(value);
}

constexpr driver::Operation kOperations[]{
    driver::Operation::SetSuspensionPosition,
    driver::Operation::StopSuspension,
};

}  // namespace

driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "im57ec20", Create, Destroy},
            false,
            "suspension",
            kOperations,
            std::size(kOperations)};
}
}  // namespace km3::im57ec20
