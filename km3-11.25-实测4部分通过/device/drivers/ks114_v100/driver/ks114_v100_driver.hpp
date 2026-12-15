#pragma once
#include "sensor_state.hpp"
namespace km3::drivers::ks114_v100 {
// This is a generic semantic test model, NOT a KS114 wire decoder.
enum class EchoState { Missing, Distance, NoEcho, OverRange, Fault };
inline driver::Validity Classify(EchoState state, float distance_mm, Range configured_range) {
    switch (state) {
    case EchoState::Missing:
        return driver::Validity::Missing;
    case EchoState::Distance:
        return configured_range.Contains(distance_mm) ? driver::Validity::Valid
                                                      : driver::Validity::Fault;
    case EchoState::NoEcho:
    case EchoState::OverRange:
    case EchoState::Fault:
        return driver::Validity::Fault;
    }
    return driver::Validity::Fault;
}
class Driver final : public SensorState {
public:
    explicit Driver(Identity identity, Clock clock = MonotonicUs) : SensorState(identity, clock) {
        if (configured_) {
            snapshot_.validity = driver::Validity::Unsupported;
            snapshot_.error = ErrorCode::EInvalidConfig;
        }
    }
    // No HAL / register / serial / range default until matching manual arrives.
};
}  // namespace km3::drivers::ks114_v100
