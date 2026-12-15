#include "km3/lift/runtime_config.hpp"
#include <algorithm>

namespace km3::lift {
namespace {
std::string IdentityKey(const LysEndpointOptions& lys) {
    return lys.identity_policy == LysIdentityPolicy::Serial ? "serial:" + lys.serial : "port:" + lys.physical_port;
}
ChannelRuntimeConfig Channel(const BusEndpoint& endpoint) {
    ChannelRuntimeConfig out;
    const auto& lys = endpoint.lys;
    auto& native = out.native;
    native.logical = endpoint.logical;
    native.serial = lys.serial;
    native.ownership_directory = lys.ownership_directory;
    native.capability_source = lys.identity_policy == LysIdentityPolicy::Serial
        ? LysCapabilitySource::SdkBoardInfo : LysCapabilitySource::UserConfiguredFd2;
    native.fixed_fd2_physical_port = lys.physical_port;
    native.trace_callback = nullptr;
    native.trace_context = nullptr;
    native.device_type = lys.device_type;
    native.channel = lys.channel;
    native.mode = lys.channel == 0 ? LysMode::Fd : LysMode::Classic;
    native.nominal_bitrate = endpoint.baudrate;
    // Existing type41 HAL validates and supplies both timing words to
    // InitCANFD for BOTH channels; mode Classic selects fdEn=0. This is vendor
    // initialization metadata, not an FD bitrate or BRS request on classic CAN.
    native.data_bitrate = 5000000;
    native.nominal_timing = 0x01400106;
    native.data_timing = 0x00800001;
    native.scan_limit = 16;
    native.lock_timeout_us = 2000;
    native.call_budget_us = 2000;
    out.bitrate_switch = lys.brs;
    out.requested_data_bitrate = lys.data_bitrate;
    out.powered_joint_ids = lys.powered_joint_ids;
    return out;
}
}
Result<RuntimeConfig> BuildRuntimeConfig(const DeviceConfig& config) {
    const auto valid = ValidateDriverConfigLexical(config);
    if (!valid.ok()) return Result<RuntimeConfig>::Err(valid.code());
    RuntimeConfig output;
    for (const auto& instance : config.instances) {
        // 待接驱动没有物理总线，不该参与抬降运行期建模块，否则整机启动会被一路未接的轴拖住。
        if (instance.pending) continue;
        if (instance.model != "pmp4010" && instance.model != "p65max_s") continue;
        const auto binding = ValidatePhysicalLiftConfig(config, instance);
        if (!binding.ok()) return Result<RuntimeConfig>::Err(binding.code());
        const auto endpoint = std::find_if(config.usb_can.begin(), config.usb_can.end(),
            [&](const BusEndpoint& ep) { return ep.logical == instance.bus; });
        const auto key = IdentityKey(endpoint->lys);
        auto module = std::find_if(output.modules.begin(), output.modules.end(),
            [&](const ModuleRuntimeConfig& m) { return m.identity_key == key; });
        if (module == output.modules.end()) {
            ModuleRuntimeConfig pair;
            pair.identity_key = key;
            for (const auto& ep : config.usb_can) if (IdentityKey(ep.lys) == key)
                pair.channels[ep.lys.channel] = Channel(ep);
            output.modules.push_back(std::move(pair));
            module = output.modules.end() - 1;
        }
        InstanceRuntimeConfig mapped;
        mapped.instance_id = instance.instance_id;
        mapped.module_index = static_cast<std::size_t>(module - output.modules.begin());
        mapped.channel = endpoint->lys.channel;
        mapped.enable_policy = instance.lift_options.runtime.enable_policy;
        mapped.stop_policy_approved = instance.stop_policy_approved;
        mapped.instance_max_age_us = std::uint64_t{instance.max_age_ms} * 1000;
        module->channels[mapped.channel].used = true;
        const auto& lift = instance.lift_options;
        if (instance.model == "pmp4010") {
            mapped.model = RuntimeModel::Pmmp;
            const auto& source = lift.runtime.pmmp;
            auto& native = mapped.pmmp;
            native.node_id = static_cast<std::uint8_t>(instance.address);
            native.mm_per_motor_rev = source.mm_per_motor_rev;
            native.min_mm = lift.mm.range_min;
            native.max_mm = lift.mm.range_max;
            native.direction_sign = static_cast<std::int8_t>(lift.direction);
            native.position_tolerance_mm = lift.mm.tolerance;
            native.sdo_timeout_ms = source.sdo_timeout_ms;
            native.acceleration_mm_s2 = source.acceleration_mm_s2;
            native.deceleration_mm_s2 = source.deceleration_mm_s2;
            mapped.speed_mm_s = source.speed_mm_s;
            // A production owner must authorize/schedule actions separately;
            // observation can never inherit the standalone bench's auto Stop.
            native.poll_action_policy = pmp4010::LinearPollActionPolicy::OwnerScheduled;
        } else {
            mapped.model = RuntimeModel::P65;
            const auto& source = lift.runtime.p65;
            auto& native = mapped.p65;
            native.joint_id = static_cast<std::uint8_t>(instance.address);
            native.lift = lift;
            native.kp = source.kp;
            native.kd = source.kd;
            native.torque_limit_nm = source.torque_limit_nm;
            native.feedforward_nm = source.feedforward_nm;
            native.native_arrival_timeout_us = std::uint64_t{source.arrival_timeout_ms} * 1000;
            native.period_us = 10000;
            native.reply_timeout_us = 30000;
            native.feedback_max_age_us = 100000;
        }
        output.instances.push_back(std::move(mapped));
    }
    return Result<RuntimeConfig>::Ok(std::move(output));
}
std::array<LysConfig, 2> SharedLysOpenConfigs(const ModuleRuntimeConfig& module) {
    return {module.channels[1].native, module.channels[0].native};
}
Status ValidatePmmpLiveConfig(const InstanceRuntimeConfig& instance,
                            const pmp4010::VelocityCalibration& calibration) {
    if (instance.model != RuntimeModel::Pmmp) return Status(ErrorCode::EInvalidConfig);
    const auto& native = instance.pmmp;
    // Position direction is applied once by LinearSession; multiplication by
    // +/-1 is exact. No duplicated 608F/6091 formula or historical 4mm default.
    for (double position : {native.min_mm, native.max_mm})
        if (!pmp4010::LinearMmToCounts(position * native.direction_sign, calibration, native.mm_per_motor_rev))
            return Status(ErrorCode::EInvalidConfig);
    // Review quantizes velocity through the signed int32 position helper,
    // then requires a positive count; ramps use their distinct uint32 domain.
    const auto velocity = pmp4010::LinearMmToCounts(instance.speed_mm_s, calibration,
                                                   native.mm_per_motor_rev);
    if (!velocity || velocity.value() <= 0) return Status(ErrorCode::EInvalidConfig);
    for (double value : {native.acceleration_mm_s2, native.deceleration_mm_s2})
        if (!pmp4010::LinearPhysicalToUnits(value, calibration, native.mm_per_motor_rev))
            return Status(ErrorCode::EInvalidConfig);
    return Status::Ok();
}
}  // namespace km3::lift
