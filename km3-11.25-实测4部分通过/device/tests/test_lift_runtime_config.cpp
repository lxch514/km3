#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include "km3/lift/runtime_config.hpp"
#include "km3/hal/mock_devices.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::lift;
namespace p65 = km3::drivers::p65max_s;
namespace {
nlohmann::json M36ConfigJson(bool p65 = false) {
    using J = nlohmann::json;
    J endpoints = J::array();
    for (int ch : {0, 1}) endpoints.push_back({{"logical", ch == 0 ? "lift.b" : "lift.a"},
        {"device", ch == 0 ? "lys:b" : "lys:a"}, {"protocol", ch == 0 ? "canfd" : "canopen"},
        {"transport", "lys"}, {"device_type", 41}, {"channel", ch}, {"serial", "TEST-ONLY-ID"},
        {"bitrate", 1000000}, {"data_bitrate", ch == 0 ? 5000000 : 0}, {"brs", ch == 0},
        {"ownership_directory", "/data/km3/lys-ownership"}});
    if (p65) endpoints[0]["powered_joint_ids"] = {1};
    J runtime = p65 ? J{{"p65", {{"kp", 3.0}, {"kd", 0.3}, {"torque_limit_nm", 2.0}}}}
                       : J{{"pmmp", {{"mm_per_motor_rev", 8.0}, {"speed_mm_s", 2.0},
                           {"acceleration_mm_s2", 3.0}, {"deceleration_mm_s2", 4.0}}}};
    J lift = {{"reduction_ratio", 1.0}, {"direction", 1}, {"runtime", runtime}};
    lift[p65 ? "deg" : "mm"] = {{"range_min", -10.0}, {"range_max", 10.0}, {"tolerance", 0.1}};
    return {{"bus", {{"usb_can", endpoints}}}, {"instances", J::array({{
        {"instance_id", 1}, {"runtime_id", "lift.test"}, {"inventory_id", "test-only"},
        {"model", p65 ? "p65max_s" : "pmp4010"}, {"bus", p65 ? "lift.b" : "lift.a"},
        {"address", 1}, {"max_age_ms", p65 ? 100 : 300},
        {"limits", {{"max_percent", 100}, {"max_climb_speed_mps", 1}}},
        {"model_options", {{"lift", lift}}}}})}};
}

Result<RuntimeConfig> Bridge(const nlohmann::json& json) {
    auto loaded=LoadConfigText(json.dump());
    if(!loaded) return Result<RuntimeConfig>::Err(loaded.code());
    return BuildRuntimeConfig(loaded.value());
}
const pmp4010::VelocityCalibration calibration{131072,1,2,1};
}
KM3_TEST(json_reaches_both_explicit_lys_channel_configs_without_opening_sdk) {
    auto j=M36ConfigJson();auto built=Bridge(j);KM3_REQUIRE(built.ok());
    KM3_CHECK_EQ(built.value().modules.size(),std::size_t{1});
    KM3_CHECK_EQ(built.value().instances.size(),std::size_t{1});
    const auto& m=built.value().modules[0];KM3_CHECK_EQ(m.identity_key,std::string("serial:TEST-ONLY-ID"));
    for(unsigned ch:{0U,1U}) {
        const auto& c=m.channels[ch];const auto& n=c.native;
        KM3_CHECK_EQ(n.logical,ch?std::string("lift.a"):std::string("lift.b"));
        KM3_CHECK_EQ(n.device_type,41U);KM3_CHECK_EQ(n.channel,ch);KM3_CHECK_EQ(n.serial,std::string("TEST-ONLY-ID"));
        KM3_CHECK_EQ(n.ownership_directory,std::string("/data/km3/lys-ownership"));
        KM3_CHECK(n.capability_source==LysCapabilitySource::SdkBoardInfo);KM3_CHECK(n.fixed_fd2_physical_port.empty());
        KM3_CHECK_EQ(n.nominal_bitrate,1000000U);KM3_CHECK_EQ(n.data_bitrate,5000000U);
        KM3_CHECK_EQ(n.nominal_timing,0x01400106U);KM3_CHECK_EQ(n.data_timing,0x00800001U);
        KM3_CHECK_EQ(n.scan_limit,16U);KM3_CHECK_EQ(n.lock_timeout_us,2000U);KM3_CHECK_EQ(n.call_budget_us,2000U);
        KM3_CHECK(n.trace_callback==nullptr&&n.trace_context==nullptr);
        KM3_CHECK_EQ(c.bitrate_switch,ch==0);KM3_CHECK_EQ(c.requested_data_bitrate,ch?0U:5000000U);
        KM3_CHECK_EQ(c.used,ch==1);KM3_CHECK(c.powered_joint_ids.empty());
        // Existing HAL uses exactly this predicate for InitCANFD.fdEn. No
        // real or fake SDK Open is performed in this pure-config test.
        KM3_CHECK_EQ(n.mode==LysMode::Fd,ch==0);
    }
    for(auto& ep:j["bus"]["usb_can"]){ep["serial"]="";ep["identity_policy"]="fixed_fd2";ep["physical_port"]="5-1.2";}
    built=Bridge(j);KM3_REQUIRE(built.ok());
    KM3_CHECK_EQ(built.value().modules[0].identity_key,std::string("port:5-1.2"));
    for(const auto& ch:built.value().modules[0].channels){
        KM3_CHECK(ch.native.capability_source==LysCapabilitySource::UserConfiguredFd2);
        KM3_CHECK(ch.native.serial.empty());KM3_CHECK_EQ(ch.native.fixed_fd2_physical_port,std::string("5-1.2"));
    }
    const auto sdk_order=SharedLysOpenConfigs(built.value().modules[0]);
    KM3_CHECK(sdk_order[0].mode==LysMode::Classic&&sdk_order[1].mode==LysMode::Fd);
    KM3_CHECK_EQ(sdk_order[0].channel,1U);KM3_CHECK_EQ(sdk_order[1].channel,0U);
    j=M36ConfigJson();for(auto& ep:j["bus"]["usb_can"]){ep["serial"]="SECOND-ID";ep["ownership_directory"]="/data/another-private";}
    built=Bridge(j);KM3_REQUIRE(built.ok());
    KM3_CHECK_EQ(built.value().modules[0].identity_key,std::string("serial:SECOND-ID"));
    KM3_CHECK_EQ(built.value().modules[0].channels[1].native.ownership_directory,std::string("/data/another-private"));
}
KM3_TEST(pmmp_json_values_change_real_native_conversions_and_config) {
    KM3_CHECK(pmp4010::LinearConfig{}.poll_action_policy ==
              pmp4010::LinearPollActionPolicy::LegacyBench);
    auto j=M36ConfigJson();auto built=Bridge(j);KM3_REQUIRE(built.ok());
    const auto original=built.value().instances[0];
    KM3_CHECK(original.pmmp.poll_action_policy == pmp4010::LinearPollActionPolicy::OwnerScheduled);
    KM3_CHECK(original.model==RuntimeModel::Pmmp);KM3_CHECK_EQ(original.channel,1U);KM3_CHECK_EQ(original.module_index,std::size_t{0});
    KM3_CHECK(original.enable_policy==LiftEnablePolicy::Disabled);KM3_CHECK(!original.stop_policy_approved);
    KM3_CHECK_EQ(original.instance_max_age_us,std::uint64_t{300000});KM3_CHECK_EQ(original.pmmp.sdo_timeout_ms,50U);
    KM3_CHECK_EQ(original.pmmp.node_id,std::uint8_t{1});KM3_CHECK_EQ(original.pmmp.position_tolerance_mm,0.1);
    KM3_REQUIRE(ValidatePmmpLiveConfig(original,calibration).ok());
    const auto original_position=pmp4010::LinearMmToCounts(1,calibration,original.pmmp.mm_per_motor_rev);
    KM3_REQUIRE(original_position.ok());KM3_CHECK_EQ(original_position.value(),8192);
    for(const auto& change:{std::pair<const char*,double>{"mm_per_motor_rev",16}, {"speed_mm_s",3},
                           {"acceleration_mm_s2",5},{"deceleration_mm_s2",6}}) {
        auto changed=j;changed["instances"][0]["model_options"]["lift"]["runtime"]["pmmp"][change.first]=change.second;
        auto b=Bridge(changed);KM3_REQUIRE(b.ok());const auto& native=b.value().instances[0];
        KM3_REQUIRE(ValidatePmmpLiveConfig(native,calibration).ok());
        auto values=[](const InstanceRuntimeConfig& c){return std::array<std::uint32_t,3>{
            pmp4010::LinearPhysicalToUnits(c.speed_mm_s,calibration,c.pmmp.mm_per_motor_rev).value(),
            pmp4010::LinearPhysicalToUnits(c.pmmp.acceleration_mm_s2,calibration,c.pmmp.mm_per_motor_rev).value(),
            pmp4010::LinearPhysicalToUnits(c.pmmp.deceleration_mm_s2,calibration,c.pmmp.mm_per_motor_rev).value()};};
        const auto before=values(original),after=values(native);
        if(std::string(change.first)=="mm_per_motor_rev") {
            KM3_CHECK_EQ(pmp4010::LinearMmToCounts(1,calibration,native.pmmp.mm_per_motor_rev).value(),4096);
            for(unsigned k=0;k<3;++k)KM3_CHECK_EQ(after[k]*2,before[k]);
        } else {
            const unsigned k=std::string(change.first)=="speed_mm_s"?0U:std::string(change.first)=="acceleration_mm_s2"?1U:2U;
            KM3_CHECK(after[k]!=before[k]);KM3_CHECK_EQ(after[k],static_cast<std::uint32_t>(change.second*8192));
        }
    }
    j["instances"][0]["address"]=127;j["instances"][0]["max_age_ms"]=1;
    j["instances"][0]["stop_policy_approved"]=true;
    auto& l=j["instances"][0]["model_options"]["lift"];l["direction"]=-1;
    l["mm"]={{"range_min",-2},{"range_max",6},{"tolerance",0.2}};
    l["runtime"]["enable_policy"]="on_position";l["runtime"]["pmmp"]["sdo_timeout_ms"]=7;
    built=Bridge(j);KM3_REQUIRE(built.ok());const auto& changed=built.value().instances[0];
    KM3_CHECK(changed.pmmp.poll_action_policy == pmp4010::LinearPollActionPolicy::OwnerScheduled);
    KM3_CHECK_EQ(changed.pmmp.node_id,std::uint8_t{127});KM3_CHECK_EQ(changed.pmmp.sdo_timeout_ms,7U);
    KM3_CHECK_EQ(changed.pmmp.min_mm,-2);KM3_CHECK_EQ(changed.pmmp.max_mm,6);KM3_CHECK_EQ(changed.pmmp.position_tolerance_mm,0.2);
    KM3_CHECK_EQ(changed.instance_max_age_us,std::uint64_t{1000});KM3_CHECK(changed.stop_policy_approved);
    KM3_CHECK(changed.enable_policy==LiftEnablePolicy::OnPosition);
    KM3_CHECK_EQ(pmp4010::LinearMmToCounts(1*changed.pmmp.direction_sign,calibration,changed.pmmp.mm_per_motor_rev).value(),-8192);
    // Node ID/ranges/tolerance/timeouts have reached actual LinearConfig.
    // Their final SDO/arrival consumption requires the P3e production owner;
    // this package does not construct a native LinearSession or fabricate TX.

}
KM3_TEST(pmmp_live_quantization_rejects_sub_lsb_overflow_and_bad_calibration) {
    auto base=Bridge(M36ConfigJson());KM3_REQUIRE(base.ok());const auto original=base.value().instances[0];
    KM3_CHECK(!ValidatePmmpLiveConfig(original,{0,1,1,1}).ok());
    for(unsigned field=0;field<4;++field) for(double value:{1e-300,1e300}) {
        auto j=M36ConfigJson();const char* keys[]{"mm_per_motor_rev","speed_mm_s","acceleration_mm_s2","deceleration_mm_s2"};
        j["instances"][0]["model_options"]["lift"]["runtime"]["pmmp"][keys[field]]=value;
        auto b=Bridge(j);KM3_REQUIRE(b.ok());KM3_CHECK(!ValidatePmmpLiveConfig(b.value().instances[0],calibration).ok());
    }
    auto x=original;x.pmmp.max_mm=1e300;KM3_CHECK(!ValidatePmmpLiveConfig(x,calibration).ok());
    x=original;x.model=RuntimeModel::P65;KM3_CHECK(!ValidatePmmpLiveConfig(x,calibration).ok());
}
KM3_TEST(p65_json_changes_native_gains_feedforward_id_and_actual_fd_brs_encoding) {
    auto j=M36ConfigJson(true);auto built=Bridge(j);KM3_REQUIRE(built.ok());
    auto encode=[](const InstanceRuntimeConfig& c){return p65::Encode(c.p65.joint_id,1,
        {p65::DegToRad(1)*c.p65.lift.direction,0,c.p65.kp,c.p65.kd,c.p65.feedforward_nm});};
    const auto original=built.value().instances[0];auto frame=encode(original);KM3_REQUIRE(frame.ok());
    KM3_CHECK(frame.value().fd&&frame.value().bitrate_switch);KM3_CHECK_EQ(frame.value().dlc,64);
    KM3_CHECK(built.value().modules[0].channels[0].bitrate_switch);
    KM3_CHECK(built.value().modules[0].channels[0].used&&!built.value().modules[0].channels[1].used);
    KM3_CHECK_EQ(built.value().modules[0].channels[0].powered_joint_ids,std::vector<std::uint8_t>({1}));
    KM3_CHECK_EQ(original.p65.period_us,std::uint64_t{10000});KM3_CHECK_EQ(original.p65.reply_timeout_us,std::uint64_t{30000});
    KM3_CHECK_EQ(original.p65.feedback_max_age_us,std::uint64_t{100000});KM3_CHECK_EQ(original.p65.native_arrival_timeout_us,std::uint64_t{30000000});
    KM3_CHECK_EQ(original.p65.feedforward_nm,0);KM3_CHECK_EQ(original.p65.torque_limit_nm,2);
    for(const auto& item:{std::pair<const char*,double>{"kp",8},{"kd",0.8},{"feedforward_nm",1}}) {
        auto changed=j;changed["instances"][0]["model_options"]["lift"]["runtime"]["p65"][item.first]=item.second;
        auto b=Bridge(changed);KM3_REQUIRE(b.ok());auto f=encode(b.value().instances[0]);KM3_REQUIRE(f.ok());
        const unsigned offset=std::string(item.first)=="kp"?6U:std::string(item.first)=="kd"?8U:10U;
        KM3_CHECK(f.value().data[offset]!=frame.value().data[offset]||f.value().data[offset+1]!=frame.value().data[offset+1]);
        KM3_CHECK(f.value().fd&&f.value().bitrate_switch);
    }
    j["instances"][0]["address"]=6;j["bus"]["usb_can"][0]["powered_joint_ids"]={6};
    j["instances"][0]["max_age_ms"]=1;j["instances"][0]["model_options"]["lift"]["direction"]=-1;
    j["instances"][0]["model_options"]["lift"]["deg"]={{"range_min",-5},{"range_max",5},{"tolerance",0.2}};
    j["instances"][0]["model_options"]["lift"]["runtime"]["p65"]["arrival_timeout_ms"]=600000;
    j["instances"][0]["model_options"]["lift"]["runtime"]["p65"]["torque_limit_nm"]=5;
    built=Bridge(j);KM3_REQUIRE(built.ok());const auto& mapped=built.value().instances[0];
    KM3_CHECK_EQ(mapped.p65.joint_id,std::uint8_t{6});KM3_CHECK_EQ(mapped.p65.torque_limit_nm,5);
    KM3_CHECK_EQ(mapped.p65.lift.deg.range_min,-5);KM3_CHECK_EQ(mapped.p65.lift.deg.range_max,5);
    KM3_CHECK_EQ(mapped.p65.lift.deg.tolerance,0.2);
    KM3_CHECK_EQ(mapped.p65.native_arrival_timeout_us,std::uint64_t{600000000});
    frame=encode(mapped);KM3_REQUIRE(frame.ok());KM3_CHECK(frame.value().data[52]!=0||frame.value().data[53]!=0x80);
    KM3_CHECK_EQ(frame.value().data[6],0);KM3_CHECK_EQ(frame.value().data[7],0); // former joint1 now neutral
    KM3_CHECK_EQ(mapped.instance_max_age_us,std::uint64_t{1000});KM3_CHECK_EQ(mapped.p65.feedback_max_age_us,std::uint64_t{100000});
    MockCanDevice memory("test:never-opened",CanBackend::UsbCan);
    p65::Controller controller(memory,mapped.p65);KM3_CHECK(controller.IsConfigured());
    KM3_CHECK(!memory.IsOpen());KM3_CHECK(memory.SentFrames().empty());
    // This proves native construction accepts the bridge. Applying the stricter
    // 1ms at owner admission/snapshot consumption remains a P3e requirement.
}
KM3_TEST(bridge_revalidates_programmatic_inputs_and_shipped_inventory_stays_unbound) {
    auto loaded=LoadConfigText(M36ConfigJson(true).dump());KM3_REQUIRE(loaded.ok());
    for(unsigned bad=0;bad<5;++bad){auto c=loaded.value();
        if(bad==0)c.instances[0].lift_options.runtime.p65.kp=1e-20;
        if(bad==1)c.instances[0].lift_options.reduction_ratio=2;
        if(bad==2)c.instances[0].lift_options.runtime.allow_initial_disable_probe=true;
        if(bad==3)c.usb_can[0].lys.brs=false;
        if(bad==4)c.instances[0].lift_options.runtime.p65.feedforward_nm=std::numeric_limits<double>::infinity();
        KM3_CHECK(!BuildRuntimeConfig(c).ok());}
    loaded=LoadConfigFile(std::string(KM3_REPO_ROOT)+"/device/config/device.json");KM3_REQUIRE(loaded.ok());
    auto built=BuildRuntimeConfig(loaded.value());KM3_REQUIRE(built.ok());
    KM3_CHECK(built.value().instances.empty()&&built.value().modules.empty());
    for(const auto& ep:loaded.value().usb_can)KM3_CHECK(ep.lys.serial.empty());
    loaded=LoadConfigFile(std::string(KM3_REPO_ROOT)+"/device/config/examples/lift-runtime.json");KM3_REQUIRE(loaded.ok());
    built=BuildRuntimeConfig(loaded.value());KM3_REQUIRE(built.ok());
    KM3_CHECK_EQ(built.value().modules.size(),std::size_t{1});KM3_CHECK_EQ(built.value().instances.size(),std::size_t{2});
    KM3_CHECK(built.value().modules[0].channels[0].used&&built.value().modules[0].channels[1].used);
    KM3_CHECK_EQ(built.value().modules[0].channels[0].powered_joint_ids,std::vector<std::uint8_t>({1}));
    KM3_CHECK(built.value().instances[0].model==RuntimeModel::Pmmp&&built.value().instances[1].model==RuntimeModel::P65);
    KM3_CHECK_EQ(built.value().instances[0].module_index,built.value().instances[1].module_index);
}

KM3_TEST(review_fix001_speed_matches_native_signed_quantization_and_ramps_keep_uint32) {
    const pmp4010::VelocityCalibration live{1,1,1,1};
    auto json=M36ConfigJson();auto& lift=json["instances"][0]["model_options"]["lift"];
    lift["mm"]={{"range_min",-1},{"range_max",1},{"tolerance",0.1}};
    auto& options=lift["runtime"]["pmmp"];options["mm_per_motor_rev"]=1;
    options["acceleration_mm_s2"]=1;options["deceleration_mm_s2"]=1;
    // Independent native helpers show the exact discrepancy found in Review:
    // its signed position conversion rejects 2^31, while the ramp conversion
    // legitimately admits the same unsigned word. No session/OD/SDK calls.
    options["speed_mm_s"]=2147483648.0;
    auto built=Bridge(json);KM3_REQUIRE(built.ok());
    auto signed_speed=pmp4010::LinearMmToCounts(built.value().instances[0].speed_mm_s,live,1);
    auto unsigned_speed=pmp4010::LinearPhysicalToUnits(built.value().instances[0].speed_mm_s,live,1);
    KM3_CHECK(!signed_speed.ok());KM3_REQUIRE(unsigned_speed.ok());
    KM3_CHECK_EQ(unsigned_speed.value(),std::uint32_t{2147483648U});
    KM3_CHECK(ValidatePmmpLiveConfig(built.value().instances[0],live).code()==ErrorCode::EInvalidConfig);
    for(double speed:{0.49,0.5,2147483647.0,2147483647.49,2147483647.5,2147483648.0}) {
        options["speed_mm_s"]=speed;built=Bridge(json);KM3_REQUIRE(built.ok());
        const auto native=pmp4010::LinearMmToCounts(speed,live,1);
        const bool native_review_domain=native.ok()&&native.value()>0;
        KM3_CHECK_EQ(ValidatePmmpLiveConfig(built.value().instances[0],live).ok(),native_review_domain);
        if(speed==2147483647.0){KM3_REQUIRE(native.ok());KM3_CHECK_EQ(native.value(),INT32_MAX);}
        if(speed==0.5){KM3_REQUIRE(native.ok());KM3_CHECK_EQ(native.value(),1);}
    }
    options["speed_mm_s"]=1;
    for(const char* field:{"acceleration_mm_s2","deceleration_mm_s2"}) {
        options[field]=4294967295.0;built=Bridge(json);KM3_REQUIRE(built.ok());
        const auto native=pmp4010::LinearPhysicalToUnits(4294967295.0,live,1);
        KM3_REQUIRE(native.ok());KM3_CHECK_EQ(native.value(),UINT32_MAX);
        KM3_CHECK(ValidatePmmpLiveConfig(built.value().instances[0],live).ok());
        options[field]=4294967296.0;built=Bridge(json);KM3_REQUIRE(built.ok());
        KM3_CHECK(!ValidatePmmpLiveConfig(built.value().instances[0],live).ok());
        options[field]=1;
    }
}
KM3_TEST_MAIN()
