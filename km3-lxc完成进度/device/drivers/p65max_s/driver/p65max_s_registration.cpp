#include "p65max_s_registration.hpp"
#include "km3/lift/binding_adapter.hpp"
namespace km3::drivers::p65max_s {
namespace {
Result<driver::IDriver*> Create(const driver::DriverInstanceConfig& c,
                                driver::DriverFactoryContext& context) {
    return lift::CreateBindingAdapter(c, context, "p65max_s", ErrorCode::ECommandRejected);
}
void Destroy(driver::IDriver* value) noexcept {
    std::unique_ptr<driver::IDriver> owner(value);
}
constexpr driver::Operation kOperations[]{driver::Operation::SetLiftPositionDeg,
                                          driver::Operation::StopLift,
                                          driver::Operation::SetLiftEnabled};
}  // namespace
driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "p65max_s", Create, Destroy},
            false,
            "lift",
            kOperations,
            std::size(kOperations)};
}
}  // namespace km3::drivers::p65max_s
