#include "pmp4010_registration.hpp"
#include "km3/lift/binding_adapter.hpp"
#include <cmath>
namespace km3::pmp4010 {
namespace {
constexpr driver::Operation kOperations[]{driver::Operation::SetLiftPositionMm, driver::Operation::StopLift};
Result<driver::IDriver*> Create(const driver::DriverInstanceConfig& c, driver::DriverFactoryContext& context) {
    return lift::CreateBindingAdapter(c, context, "pmp4010", ErrorCode::EInvalidConfig);
}
void Destroy(driver::IDriver* object) noexcept { delete object; }
}
driver::DriverModelRegistration Registration() {
    return {{driver::kDriverApiVersion, "pmp4010", Create, Destroy}, false, "lift", kOperations, 2};
}
Result<RegisteredLinearConfig> LinearConfigFromLiftOptions(const LiftOptions& o, LinearConfig base) {
    if (!o.present || !o.mm.present || !std::isfinite(o.reduction_ratio) || o.reduction_ratio <= 0 ||
        (o.direction != 1 && o.direction != -1) || !std::isfinite(o.mm.range_min) || !std::isfinite(o.mm.range_max) ||
        o.mm.range_min >= o.mm.range_max || !std::isfinite(o.mm.tolerance) || o.mm.tolerance <= 0 ||
        o.mm.tolerance > o.mm.range_max - o.mm.range_min) return Result<RegisteredLinearConfig>::Err(ErrorCode::EInvalidConfig);
    base.direction_sign = static_cast<std::int8_t>(o.direction); base.min_mm = o.mm.range_min; base.max_mm = o.mm.range_max;
    base.position_tolerance_mm = o.mm.tolerance;
    return Result<RegisteredLinearConfig>::Ok({base,o.reduction_ratio});
}
}
