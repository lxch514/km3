#pragma once
// Pure non-RT production configuration bridge. No SDK/session/controller,
// thread, filesystem lease or transport is created by this API.
#include <array>
#include "km3/config.hpp"
#include "km3/hal/lys_can_device.hpp"
#include "pmp4010_linear.hpp"
#include "p65max_s_driver.hpp"

namespace km3::lift {
enum class RuntimeModel : std::uint8_t { Pmmp, P65 };
struct ChannelRuntimeConfig {
    LysConfig native;
    // LysConfig has no BRS member. The future owner must enforce this flag on
    // every frame. requested_data_bitrate describes the schema, not the SDK's
    // required InitCANFD timing metadata (5M even with fdEn=0 on type41).
    bool bitrate_switch = false;
    std::uint32_t requested_data_bitrate = 0;
    std::vector<std::uint8_t> powered_joint_ids;
    bool used = false;
};
struct ModuleRuntimeConfig {
    std::string identity_key;
    std::array<ChannelRuntimeConfig, 2> channels;  // indexed by physical channel
};
struct InstanceRuntimeConfig {
    driver::InstanceId instance_id = 0;
    RuntimeModel model = RuntimeModel::Pmmp;
    std::size_t module_index = 0;
    std::uint32_t channel = 0;
    LiftEnablePolicy enable_policy = LiftEnablePolicy::Disabled;
    bool stop_policy_approved = false;
    // Keep the user's strict threshold separate. P65 native requires >=30ms
    // and retains its 100ms bound; owner/adapter must independently apply min.
    std::uint64_t instance_max_age_us = 0;
    pmp4010::LinearConfig pmmp;
    double speed_mm_s = 0;  // argument to native Review, not a LinearConfig field
    drivers::p65max_s::Config p65;
};
struct RuntimeConfig {
    std::vector<ModuleRuntimeConfig> modules;
    std::vector<InstanceRuntimeConfig> instances;
};
// Single production entry: checks typed config (also programmatic callers),
// requires complete physical bindings, then constructs only native config data.
// Empty/mock-only inputs return an empty bridge. P3d/e must actually call this.
Result<RuntimeConfig> BuildRuntimeConfig(const DeviceConfig& config);
// Native MakeSharedLysChannels requires classic-first in fixed_fd2 mode. Keep
// the bridge indexed by physical channel, then use this named pure adaptation.
std::array<LysConfig, 2> SharedLysOpenConfigs(const ModuleRuntimeConfig& module);
// Pure, explicit live-calibration gate. Called after read-only identity/calibration
// by the future owner and again whenever calibration changes. Uses native math.
Status ValidatePmmpLiveConfig(const InstanceRuntimeConfig& instance,
                            const pmp4010::VelocityCalibration& calibration);
}  // namespace km3::lift
