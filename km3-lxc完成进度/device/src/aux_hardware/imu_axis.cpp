#include "imu_axis.hpp"

#include <algorithm>

#include "../lift/binding.hpp"
#include "wtgahrs02a_driver.hpp"

namespace km3::aux {
namespace {

drivers::wtgahrs02a::Config SensorConfiguration(const DriverInstance& instance,
                                                const lift::MailboxBinding& binding) {
    drivers::wtgahrs02a::Config config{{instance.instance_id, {}, instance.max_age_ms},
                                       drivers::wtgahrs02a::kSlaveAddress};
    const auto generation = binding.Generation();
    std::copy(generation.boot.begin(), generation.boot.end(), config.identity.boot_id.bytes);
    return config;
}

}  // namespace

class ImuAxis::Impl {
public:
    Impl(IRs485Device& device, const DriverInstance& instance, lift::MailboxBinding& binding)
        : binding_(binding),
          identity_matches_(
              device.Backend() == Rs485Backend::UsbSerial && instance.model == "wtgahrs02a" &&
              instance.address == drivers::wtgahrs02a::kSlaveAddress &&
              instance.instance_id == binding.Instance() && !instance.stop_policy_approved &&
              binding.Configuration().position_operation == driver::Operation::Invalid &&
              !binding.Configuration().stop_policy_approved),
          driver_(device, SensorConfiguration(instance, binding)) {}

    Status Validate() const noexcept {
        return identity_matches_ && driver_.IsConfigured() ? Status::Ok()
                                                           : Status(ErrorCode::EInvalidConfig);
    }

    void Step() {
        if (!Validate())
            return;
        (void)driver_.SampleAttitude();
        driver::DriverSnapshot sample{};
        if (!driver_.ReadSnapshot(binding_.Instance(), sample))
            return;
        binding_.OwnerHealth({sample.validity, sample.error,
                              sample.validity == driver::Validity::Valid,
                              sample.has_manufacturer_error, sample.manufacturer_error, 0, 0,
                              sample.sample_seq, sample.sample_mono_us});
        if (sample.sample_seq != published_seq_ && binding_.OwnerSnapshot(sample))
            published_seq_ = sample.sample_seq;
    }

private:
    lift::MailboxBinding& binding_;
    const bool identity_matches_;
    drivers::wtgahrs02a::Driver driver_;
    std::uint64_t published_seq_ = 0;
};

ImuAxis::ImuAxis(IRs485Device& device, const DriverInstance& instance,
                 lift::MailboxBinding& binding)
    : impl_(std::make_unique<Impl>(device, instance, binding)) {}
ImuAxis::~ImuAxis() = default;
Status ImuAxis::Validate() const noexcept {
    return impl_->Validate();
}
void ImuAxis::Step() {
    impl_->Step();
}

}  // namespace km3::aux
