// Offline injected fake only. No socket, SDK, USB or NMT is opened here.
#include "../driver/pmp4010_linear.hpp"
#include "../driver/pmp4010_registration.hpp"
#include "../driver/od_access_generated.hpp"
#include "test_harness.hpp"
#include <km3/clock.hpp>
#include <chrono>
#include <cmath>
#include <map>
#include <deque>
#include <limits>
#include <thread>
#include <functional>
using namespace km3;
using namespace km3::pmp4010;
namespace {
class LinearFake final : public ICanDevice {
public:
    std::string name="usb-can-2";
    std::map<std::pair<std::uint16_t,std::uint8_t>,std::uint32_t> objects;
    std::deque<CanFrame> receive;
    std::vector<CanFrame> sent;
    std::uint16_t silent_index=0;
    bool fail_send=false, drift=false;
    bool home_nonzero=false, home_incomplete=false, stale_home_complete=false;
    std::uint16_t home_baseline_bits=0;
    bool home_started=false;
    std::deque<std::uint16_t> home_status_reads;
    std::deque<std::int32_t> position_reads, velocity_reads;
    std::deque<std::uint32_t> encoder_reads;
    bool flood_receive = false;
    bool cancel_on_home_status=false;
    bool silent_after_home=false, abort_pp_restore=false;
    bool keep_error_history=false, reset_keeps_active_error=false, reset_keeps_warning=false;
    bool abort_stop=false, fail_stop_send=false;
    std::uint16_t abort_index=0;
    std::atomic<bool>* cancel_home=nullptr;
    unsigned cancel_control=0xFFFFFFFFu;
    bool delay_unit_read=false;
    std::function<void(const CanFrame&, LinearFake&)> on_send;
    std::function<void(const CanFrame&, LinearFake&)> after_receive;
    bool delay_flood_receive = false;
    std::uint64_t velocity_sample_us=0;
    std::uint16_t sw=canopen::wire::CIA402_DISABLED;
    std::uint16_t reset_status_extra=0;
    bool fault_after_anchor_readback=false;
    std::uint16_t fault_after_returned_state=0;
    std::uint16_t injected_fault_state=canopen::wire::CIA402_FAULT;
    std::size_t fault_from=0;
    void InjectLateFault() {
        sw=injected_fault_state;Set("error_code_object",1);
        fault_from=sent.size();
    }
    LinearFake() {
        Set("device_type_missing",1); Set("actual_position",0); Set("actual_velocity",0);
        Set("velocity_feedback_unit",1); Set("error_code_object",0); Set("home_offset",0);
        Set("encoder_increments",131072); Set("encoder_motor_revolutions",1);
        Set("gear_motor_revolutions",1); Set("gear_output_revolutions",1);
        Set("software_position_limit",static_cast<std::uint32_t>(-2000000000)); Set("software_position_limit_max",2000000000);
        Set("control_mode_select",0); Set("modes_of_operation_display",1);
        Set("max_velocity",1000000); Set("max_motor_speed",3000);
        Set("max_profile_acceleration",500000); Set("max_deceleration",500000);
    }
    const od::Access& A(const char* key) const { for (auto& a:od::kAccess) if(std::string(a.key)==key)return a; std::abort(); }
    void Set(const char* key,std::uint32_t v) {auto& a=A(key); objects[{a.index,a.sub}]=v;}
    std::uint32_t Get(const char* key) { auto& a=A(key); return objects[{a.index,a.sub}]; }
    CanBackend Backend() const noexcept override{return CanBackend::UsbCan;}
    CanCapabilities Capabilities() const override{return {};}
    const std::string& LogicalName() const noexcept override{return name;}
    Status Open() noexcept override{return Status::Ok();} Status Close() noexcept override{return Status::Ok();}
    bool IsOpen() const noexcept override{return true;} DeviceStatus StatusOf()const override{return {};}
    Status SetFilters(const std::vector<CanFilter>&)override{return Status::Ok();}
    CanBusStats Stats()const override{return {};}
    Status RecoverFromBusOff()override{return Status(ErrorCode::ECommandRejected);}
    Result<CanFrame> Receive(int)override {if(flood_receive){if(delay_flood_receive)std::this_thread::sleep_for(std::chrono::milliseconds(10));CanFrame f;f.id=0x701;f.dlc=1;return Result<CanFrame>::Ok(f);}if(receive.empty())return Result<CanFrame>::Err(ErrorCode::ECommandTimeout); auto f=receive.front();receive.pop_front();if(after_receive)after_receive(f,*this);return Result<CanFrame>::Ok(f);}
    Status Send(const CanFrame& f)noexcept override {
        sent.push_back(f); if(on_send)on_send(f,*this); if(fail_send)return Status(ErrorCode::EDeviceOffline);
        const auto i=static_cast<std::uint16_t>(f.data[1] | (static_cast<std::uint16_t>(f.data[2])<<8u));
        const auto sub=f.data[3]; if(i==silent_index)return Status::Ok();
        const bool stop=f.data[0]!=0x40 && i==0x6040 && canopen::Decode32(f.data.data()+4)==2;
        if(stop&&fail_stop_send)return Status(ErrorCode::EDeviceOffline);
        if(i==abort_index || (abort_pp_restore && f.data[0]!=0x40 && i==0x6060 &&
                            canopen::Decode32(f.data.data()+4)==1) || (stop&&abort_stop)) {
            CanFrame abort;abort.id=0x581;abort.dlc=8;
            std::copy_n(f.data.begin(),4,abort.data.begin());abort.data[0]=0x80;
            canopen::Encode32(abort.data.data()+4,0x06010000);receive.push_back(abort);
            return Status::Ok();
        }
        CanFrame r; r.id=0x581; r.dlc=8; std::copy_n(f.data.begin(),4,r.data.begin());
        if(f.data[0]==0x40) {
            unsigned width=4;for(auto& a:od::kAccess)if(a.index==i&&a.sub==sub)width=a.width;
            std::uint32_t v=objects[{i,sub}];
            if(i==A("actual_velocity").index)velocity_sample_us=MonotonicUs();
            if(i==A("velocity_feedback_unit").index&&delay_unit_read)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if(i==A("statusword").index) {
                if(home_started && !home_status_reads.empty()) {
                    sw=canopen::wire::CIA402_ENABLED|home_status_reads.front();
                    home_status_reads.pop_front();
                }
                v=sw;
                if(home_started && cancel_home && cancel_on_home_status)cancel_home->store(true);
            }
            if(i==A("actual_position").index&&drift) v=++objects[{i,sub}];
            auto scripted = [&](auto& values) {
                if(!values.empty()) {v=static_cast<std::uint32_t>(values.front());values.pop_front();objects[{i,sub}]=v;}
            };
            if(i==A("actual_position").index)scripted(position_reads);
            if(i==A("actual_velocity").index)scripted(velocity_reads);
            if(i==A("encoder_increments").index)scripted(encoder_reads);
            if(i==A("target_position").index&&fault_after_anchor_readback) {
                fault_after_anchor_readback=false;InjectLateFault();
            }
            if(i==A("statusword").index&&fault_after_returned_state!=0&&v==fault_after_returned_state) {
                fault_after_returned_state=0;InjectLateFault(); // queued reply still reports the prior healthy state
            }
            r.data[0]=static_cast<std::uint8_t>(0x43u|((4u-width)<<2u));canopen::Encode32(r.data.data()+4,v);
        } else {
            const auto v=canopen::Decode32(f.data.data()+4);objects[{i,sub}]=v;r.data[0]=0x60;
            if(i==A("modes_of_operation").index)Set("modes_of_operation_display",v);
            if(i==A("controlword").index) {
                if(v==0||v==128) {home_started=false;sw=canopen::wire::CIA402_DISABLED|reset_status_extra|(reset_keeps_warning?0x80:0);if(v==128) {
                    if(!keep_error_history)Set("error_code_object",0);
                    if(!reset_keeps_active_error)Set("error_register",0);
                }}
                if(v==6)sw=canopen::wire::CIA402_READY;
                if(v==7)sw=canopen::wire::CIA402_SWITCHED_ON;
                if(v==15) {
                    home_started=false;
                    sw=canopen::wire::CIA402_ENABLED | (stale_home_complete?0x1400:home_baseline_bits);
                }
                if(cancel_home && v==cancel_control)cancel_home->store(true);
                if(v==31) {
                    sw=canopen::wire::CIA402_ENABLED|canopen::wire::CIA402_PP_SETPOINT_ACK;
                    if(Get("modes_of_operation_display")==6 && Get("homing_method")==35) {
                        home_started=true;
                        if(silent_after_home)silent_index=0x6041;
                        sw=canopen::wire::CIA402_ENABLED | (home_incomplete?0:0x1400);
                        if(!home_nonzero)Set("actual_position",0);
                    }
                }
                // Quick-stop changes the CiA402 state, not an active warning.
                if(v==2) {home_started=false;sw=canopen::wire::CIA402_QUICK_STOP|(sw&0x80u);}
            }
        }
        receive.push_back(r);return Status::Ok();
    }
    std::size_t Writes()const {std::size_t n=0;for(auto& f:sent)if((f.data[0]&0xE0u)==0x20u)++n;return n;}
};
LinearConfig Config(){LinearConfig c;c.sdo_timeout_ms=5;c.stationary_sample_ms=1;return c;}
}
KM3_TEST(linear_live_calibration_golden_and_inverse) {
    VelocityCalibration c{131072,1,1,1};
    auto scale=LinearCountsPerMm(c,4);KM3_REQUIRE(scale);KM3_CHECK_EQ(scale.value(),32768.0);
    for(double mm:{-4.0,-1.0,0.0,0.5,1.0,4.0}){
        auto n=LinearMmToCounts(mm,c,4);KM3_REQUIRE(n);KM3_CHECK_EQ(n.value(),static_cast<std::int32_t>(mm*32768));
        KM3_CHECK_EQ(n.value()/scale.value(),mm);
    }
    c={12000,2,3,5};KM3_CHECK_EQ(LinearCountsPerMm(c,4).value(),2500.0);
    KM3_CHECK(!LinearMmToCounts(std::numeric_limits<double>::infinity(),c,4));
    KM3_CHECK(!LinearMmToCounts(1e100,c,4));KM3_CHECK(!LinearCountsPerMm({0,1,1,1},4));
    KM3_CHECK(!LinearCountsPerMm(c,0));KM3_CHECK(!LinearCountsPerMm(c,std::nan("")));
    KM3_CHECK_EQ(LinearMmToCounts(65535.999969482421875,{131072,1,1,1},4).value(),std::numeric_limits<std::int32_t>::max());
    KM3_CHECK(!LinearMmToCounts(65536,{131072,1,1,1},4));
}
KM3_TEST(linear_open_scan_poll_are_read_only_and_no_fake_calibration) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_CHECK_EQ(can.Writes(),0u);
    KM3_CHECK(s.Snapshot().online);KM3_CHECK_EQ(s.Snapshot().position_mm,0.0);KM3_CHECK(!s.Snapshot().enabled);
    for(auto& f:can.sent){KM3_CHECK(f.id==0x601);KM3_CHECK(f.data[0]==0x40);KM3_CHECK(!f.fd);}
    can.Set("encoder_increments",0);KM3_CHECK(!s.Poll());KM3_CHECK(!s.Snapshot().online);
}
KM3_TEST(linear_feedback_timestamp_covers_delayed_sample_window) {
    LinearFake can;auto config=Config();config.sdo_timeout_ms=500;
    LinearSession s(can,config);KM3_REQUIRE(s.Open());
    can.delay_unit_read=true;KM3_REQUIRE(s.Poll());
    const auto complete_us=MonotonicUs();
    const auto feedback_us=s.Snapshot().feedback_us;
    KM3_CHECK(can.velocity_sample_us>0);
    KM3_CHECK(feedback_us<=can.velocity_sample_us);
    KM3_CHECK(complete_us>=feedback_us && complete_us-feedback_us>=40000);
}
KM3_TEST(linear_enable_anchors_before_enable_and_review_executes_once) {
    LinearFake can;can.Set("actual_position",32768);LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    KM3_CHECK_EQ(can.Get("target_position"),32768u);KM3_CHECK(s.Snapshot().enabled);
    std::size_t target=can.sent.size(),enable=can.sent.size();
    for(std::size_t j=0;j<can.sent.size();++j){auto& f=can.sent[j];if((f.data[0]&0xE0u)!=0x20u)continue;
        if(f.data[1]==0x7A&&f.data[2]==0x60)target=std::min(target,j);
        if(f.data[1]==0x40&&f.data[2]==0x60&&f.data[4]==15)enable=std::min(enable,j);}
    KM3_CHECK(target<enable);
    auto review=s.Review(2,false,1);KM3_REQUIRE(review);KM3_CHECK_EQ(review.value().target_counts,65536);
    KM3_CHECK_EQ(review.value().profile_velocity,32768u);
    KM3_CHECK(std::abs(review.value().estimated_seconds-2*std::sqrt(32768.0/10000))<1e-12);
    const auto before=can.Writes();KM3_REQUIRE(s.Execute(review.value()));KM3_CHECK(can.Writes()>before);KM3_CHECK(s.Snapshot().moving);
    const auto after=can.Writes();KM3_CHECK(!s.Execute(review.value()));KM3_CHECK_EQ(can.Writes(),after);
    KM3_REQUIRE(s.Stop());KM3_CHECK(!s.Snapshot().moving);KM3_REQUIRE(s.Disable());KM3_CHECK(!s.Snapshot().enabled);
}
KM3_TEST(linear_software_zero_direction_relative_and_configured_range) {
    LinearFake can;can.Set("actual_position",32768);auto c=Config();c.direction_sign=-1;c.min_mm=-2;c.max_mm=2;
    LinearSession s(can,c);KM3_REQUIRE(s.Open());KM3_REQUIRE(s.SetSoftwareZero());KM3_CHECK_EQ(can.Writes(),0u);
    auto r=s.Review(1,true,1);KM3_REQUIRE(r);KM3_CHECK_EQ(r.value().target_counts,0);
    KM3_CHECK(!s.Review(2.1,false,1));KM3_CHECK(!s.Review(0,false,0));
    KM3_REQUIRE(s.Configure(8));KM3_CHECK(!s.Snapshot().software_zero_set);KM3_CHECK_EQ(s.Snapshot().position_mm,-2.0);
}
KM3_TEST(linear_quickstop_reenable_keeps_live_pp_and_can_move_again) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto first=s.Review(1,false,1);KM3_REQUIRE(first);KM3_REQUIRE(s.Execute(first.value()));
    KM3_REQUIRE(s.Stop());KM3_CHECK_EQ(can.sw,canopen::wire::CIA402_QUICK_STOP);
    const auto before=can.sent.size();KM3_REQUIRE(s.Enable());KM3_CHECK(s.Snapshot().enabled);
    for(std::size_t j=before;j<can.sent.size();++j){const auto& f=can.sent[j];
        KM3_CHECK(!(f.data[0]!=0x40&&f.data[1]==0x60&&f.data[2]==0x60));
        KM3_CHECK(!(f.data[0]!=0x40&&f.data[1]==0x40&&f.data[2]==0x60&&f.data[4]==0));
    }
    auto second=s.Review(2,false,1);KM3_REQUIRE(second);KM3_REQUIRE(s.Execute(second.value()));
    KM3_CHECK(s.Snapshot().moving);
    KM3_REQUIRE(s.Stop());can.Set("modes_of_operation",4);const auto writes=can.Writes();
    KM3_CHECK(!s.Enable());KM3_CHECK_EQ(can.Writes(),writes); // live PP disagreement cannot change mode in quick-stop
}
KM3_TEST(linear_live_static_offset_limits_and_review_drift_reject_before_motion) {
    for(int fault=0;fault<6;++fault){LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
        auto r=s.Review(1,false,1);KM3_REQUIRE(r);const auto before=can.Writes();
        if(fault==0)can.Set("home_offset",1);
        if(fault==1)can.drift=true;
        if(fault==2)can.Set("software_position_limit_max",10);
        if(fault==3)can.Set("encoder_increments",65536);
        if(fault==4)can.Set("actual_velocity",1);
        if(fault==5)can.Set("max_motor_speed",1);
        KM3_CHECK(!s.Execute(r.value()));KM3_CHECK_EQ(can.Writes(),before);
    }
}
KM3_TEST(linear_quarantine_does_not_retry_after_timeout_or_send_failure) {
    for(bool fail:{false,true}){LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());
        if(fail)can.fail_send=true;else can.silent_index=can.A("statusword").index;
        KM3_CHECK(!s.Poll());KM3_CHECK(s.Snapshot().quarantined);
        const auto count=can.sent.size();KM3_CHECK(!s.Poll());KM3_CHECK(!s.Stop());KM3_CHECK_EQ(can.sent.size(),count);
    }
}
KM3_TEST(linear_fault_reset_is_explicit_and_never_reenables) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());can.sw=canopen::wire::CIA402_FAULT;can.Set("error_code_object",1);
    KM3_CHECK(!s.Poll());KM3_CHECK(s.Snapshot().fault);const auto before=can.Writes();KM3_CHECK(!s.Enable());KM3_CHECK_EQ(can.Writes(),before);
    KM3_REQUIRE(s.ResetFault());KM3_CHECK(!s.Snapshot().enabled);KM3_CHECK(!s.Snapshot().fault);
}
KM3_TEST(linear_last_error_history_does_not_fabricate_current_fault_or_stop) {
    LinearFake can;
    can.Set("error_code_object",0x3220); // E06 9.1: last error, not current FSA.
    LinearSession s(can,Config());
    KM3_REQUIRE(s.Open());
    KM3_CHECK(!s.Snapshot().fault);
    KM3_CHECK_EQ(s.Snapshot().fault_code,0x3220u);
    KM3_CHECK_EQ(can.Writes(),0u);
    KM3_REQUIRE(s.Enable());
    KM3_CHECK(s.Snapshot().enabled);
    const auto writes=can.Writes();
    KM3_REQUIRE(s.Poll());
    KM3_CHECK_EQ(can.Writes(),writes); // No one-shot Stop just for historical 603F.
    KM3_CHECK(!s.Snapshot().fault);
    KM3_CHECK_EQ(s.Snapshot().fault_code,0x3220u);
    KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::Ok);
}
KM3_TEST(linear_statusword_fault_remains_authoritative_even_when_603f_is_zero) {
    for (const auto sw : {canopen::wire::CIA402_FAULT,canopen::wire::CIA402_FAULT_REACTION}) {
        LinearFake can;
        LinearSession s(can,Config());
        KM3_REQUIRE(s.Open());
        can.sw=sw;
        KM3_CHECK(!s.Poll());
        KM3_CHECK(s.Snapshot().fault);
        KM3_CHECK_EQ(s.Snapshot().fault_code,0u);
        can.sw=sw; // Keep the fake's reported fault active after best-effort Stop.
        const auto writes=can.Writes();
        KM3_CHECK(!s.Enable());
        KM3_CHECK_EQ(can.Writes(),writes);
    }
}
KM3_TEST(linear_review_forgery_and_stale_zero_are_rejected) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto r=s.Review(1,false,1);KM3_REQUIRE(r);auto forged=r.value();forged.target_counts++;
    const auto n=can.Writes();KM3_CHECK(!s.Execute(forged));KM3_CHECK_EQ(can.Writes(),n);
    r=s.Review(1,false,1);KM3_REQUIRE(r);KM3_REQUIRE(s.SetSoftwareZero());KM3_CHECK(!s.Execute(r.value()));
}
KM3_TEST(m11_options_preserve_ratio_metadata_and_apply_range_direction_tolerance) {
    LiftOptions o;o.present=true;o.reduction_ratio=12;o.direction=-1;o.mm={true,-4,8,0.02};
    auto c=LinearConfigFromLiftOptions(o);KM3_REQUIRE(c);KM3_CHECK_EQ(c.value().reduction_ratio_metadata,12.0);
    KM3_CHECK_EQ(c.value().linear.direction_sign,-1);KM3_CHECK_EQ(c.value().linear.min_mm,-4.0);
    KM3_CHECK_EQ(c.value().linear.max_mm,8.0);KM3_CHECK_EQ(c.value().linear.position_tolerance_mm,0.02);
    KM3_CHECK_EQ(c.value().linear.mm_per_motor_rev,4.0);
    for(int bad=0;bad<4;++bad){auto v=o;if(bad==0)v.reduction_ratio=0;if(bad==1)v.direction=0;if(bad==2)v.mm.range_min=8;if(bad==3)v.mm.tolerance=0;KM3_CHECK(!LinearConfigFromLiftOptions(v));}
    auto registration=Registration();KM3_CHECK_EQ(std::string(registration.kind),std::string("lift"));KM3_CHECK_EQ(registration.operation_count,2u);
    KM3_CHECK(registration.operations[0]==driver::Operation::SetLiftPositionMm);KM3_CHECK(registration.operations[1]==driver::Operation::StopLift);
}
KM3_TEST(m11_tolerance_changes_measured_completion) {
    for(double tolerance:{0.01,0.001}) {
        LinearFake can;auto c=Config();c.position_tolerance_mm=tolerance;
        LinearSession s(can,c);KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
        auto r=s.Review(1,false,1);KM3_REQUIRE(r);KM3_REQUIRE(s.Execute(r.value()));
        can.Set("actual_position",32768+100);can.sw=canopen::wire::CIA402_ENABLED|canopen::wire::CIA402_HOMING_TARGET_REACHED;
        KM3_REQUIRE(s.Poll());KM3_CHECK_EQ(s.Snapshot().moving,tolerance<0.003);
    }
}
KM3_TEST(linear_feedback_selector_uses_live_rpm_or_user_units) {
    LinearFake can;auto c=Config();c.direction_sign=-1;LinearSession s(can,c);KM3_REQUIRE(s.Open());
    can.Set("velocity_feedback_unit",0);can.Set("actual_velocity",60);KM3_REQUIRE(s.Poll());
    KM3_CHECK_EQ(s.Snapshot().velocity_mm_s,-4.0);KM3_CHECK(s.Snapshot().moving);
    can.Set("velocity_feedback_unit",1);can.Set("actual_velocity",32768);KM3_REQUIRE(s.Poll());
    KM3_CHECK_EQ(s.Snapshot().velocity_mm_s,-1.0);
}
KM3_TEST(linear_enable_late_fault_never_resets_or_continues_energizing) {
    for (const auto fault_state : {canopen::wire::CIA402_FAULT,canopen::wire::CIA402_FAULT_REACTION}) {
        for (const auto trigger : {0u,1u,2u}) {
            LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());
            can.injected_fault_state=static_cast<std::uint16_t>(fault_state);
            if(trigger==0)can.fault_after_anchor_readback=true;
            if(trigger==1)can.fault_after_returned_state=canopen::wire::CIA402_READY;
            if(trigger==2)can.fault_after_returned_state=canopen::wire::CIA402_SWITCHED_ON;
            KM3_CHECK_EQ(s.Enable().code(),ErrorCode::ECommandRejected);
            KM3_REQUIRE(can.fault_from>0);
            KM3_CHECK(!s.Snapshot().enabled);
            KM3_CHECK(!s.Enable()); // Poll may issue its existing one-shot quick-stop, never an enable/reset.
            for(std::size_t j=can.fault_from;j<can.sent.size();++j) {
                const auto& f=can.sent[j];
                if(f.data[0]==0x40||f.data[1]!=0x40||f.data[2]!=0x60)continue;
                const auto value=canopen::Decode32(f.data.data()+4);
                KM3_CHECK((value&canopen::wire::CIA402_FAULT_RESET)==0);
                KM3_CHECK(value!=canopen::wire::CIA402_SHUTDOWN);
                KM3_CHECK(value!=canopen::wire::CIA402_SWITCH_ON);
                KM3_CHECK((value&15u)!=canopen::wire::CIA402_ENABLE);
            }
            // Only the distinct, explicit reset API may recover; it remains
            // stationary/607C guarded and never re-enables after clearing fault.
            KM3_REQUIRE(s.ResetFault());KM3_CHECK(!s.Snapshot().enabled);KM3_CHECK(!s.Snapshot().fault);
        }
    }
}
KM3_TEST(linear_explicit_reset_keeps_static_and_home_offset_guards) {
    for(int reason=0;reason<3;++reason) {
        LinearFake can;auto config=Config();config.stationary_tolerance_counts=0;
        LinearSession s(can,config);KM3_REQUIRE(s.Open());
        can.sw=canopen::wire::CIA402_FAULT;can.Set("error_code_object",1);
        if(reason==0)can.Set("home_offset",1);
        if(reason==1)can.Set("actual_velocity",1);
        if(reason==2)can.drift=true;
        const auto before=can.Writes();KM3_CHECK(!s.ResetFault());KM3_CHECK_EQ(can.Writes(),before);
        KM3_CHECK_EQ(can.sw,canopen::wire::CIA402_FAULT);
    }
}
KM3_TEST(linear_method35_current_origin_restores_disabled_pp_and_consumes_review) {
    LinearFake can; LinearSession s(can,Config()); KM3_REQUIRE(s.Open());
    can.Set("actual_position",32768); KM3_REQUIRE(s.SetSoftwareZero());
    KM3_REQUIRE(s.Enable()); auto review=s.Review(1,false,1); KM3_REQUIRE(review);
    const auto start=can.sent.size(); KM3_REQUIRE(s.SetMechanicalZero());
    KM3_CHECK_EQ(can.Get("homing_method"),35u);
    KM3_CHECK_EQ(can.Get("modes_of_operation_display"),1u);
    KM3_CHECK_EQ(can.Get("actual_position"),0u);
    KM3_CHECK(!s.Snapshot().enabled); KM3_CHECK(!s.Snapshot().software_zero_set);
    KM3_CHECK_EQ(s.Snapshot().position_mm,0.0); KM3_CHECK(!s.Execute(review.value()));
    bool edge=false,disabled_after_edge=false;
    for(std::size_t n=start;n<can.sent.size();++n) {
        const auto& f=can.sent[n]; KM3_CHECK_EQ(f.id,0x601u);
        const auto index=std::uint16_t(f.data[1]|(std::uint16_t(f.data[2])<<8));
        if(f.data[0]==0x40)continue;
        KM3_CHECK(index!=0x1010 && index!=0x1011 && index!=0x2005);
        if(index==0x6040) {
            const auto value=canopen::Decode32(f.data.data()+4);
            KM3_CHECK(value!=128);
            if(disabled_after_edge)KM3_CHECK(value!=6 && value!=7 && (value&15)!=15);
            if(value==31)edge=true;
            if(edge&&value==0)disabled_after_edge=true;
        }
    }
    KM3_CHECK(edge && disabled_after_edge);
}
KM3_TEST(linear_method35_failures_never_claim_zero_or_auto_reenable) {
    for(unsigned reason=0;reason<4;++reason) {
        LinearFake can;auto config=Config();config.mechanical_zero_timeout_ms=10;
        LinearSession s(can,config);KM3_REQUIRE(s.Open());can.Set("actual_position",32768);
        if(reason==0)can.home_nonzero=true;
        if(reason==1)can.abort_index=0x6098;
        if(reason==2)can.home_incomplete=true;
        if(reason==3)can.stale_home_complete=true;
        KM3_CHECK(!s.SetMechanicalZero());
        if(reason==2 || reason==3) {
            KM3_CHECK(s.Snapshot().quarantined);
            const auto before=can.sent.size();KM3_CHECK(!s.Enable());KM3_CHECK_EQ(before,can.sent.size());
        } else {
            KM3_CHECK_EQ(can.Get("modes_of_operation_display"),1u);
            KM3_CHECK(!s.Snapshot().enabled);
        }
    }
}
KM3_TEST(linear_method35_sdo_timeout_quarantines_without_cleanup_retry) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());
    can.silent_after_home=true;
    KM3_CHECK_EQ(s.SetMechanicalZero().code(),ErrorCode::ECommandTimeout);
    KM3_CHECK(s.Snapshot().quarantined);
    KM3_REQUIRE(!can.sent.empty());
    // Existing SDO transfer emits one abort on timeout, then quarantines.
    KM3_CHECK_EQ(can.sent.back().data[0],0x80);
    KM3_CHECK_EQ(can.sent.back().data[1],0x41);KM3_CHECK_EQ(can.sent.back().data[2],0x60);
    unsigned aborts=0, uploads_after_edge=0;bool triggered=false;
    for(const auto& frame:can.sent) {
        const auto index=std::uint16_t(frame.data[1]|(std::uint16_t(frame.data[2])<<8));
        if(index==0x6040 && frame.data[0]!=0x40 && canopen::Decode32(frame.data.data()+4)==31)
            triggered=true;
        if(index==0x6041 && frame.data[0]==0x80)++aborts;
        if(triggered && index==0x6041 && frame.data[0]==0x40)++uploads_after_edge;
    }
    KM3_CHECK_EQ(aborts,1u);KM3_CHECK_EQ(uploads_after_edge,1u);
    const auto before=can.sent.size();KM3_CHECK(!s.Enable());KM3_CHECK(!s.Stop());KM3_CHECK(!s.Disable());
    KM3_CHECK_EQ(can.sent.size(),before);
}
KM3_TEST(linear_method35_pp_restore_failure_cannot_report_success) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());can.abort_pp_restore=true;
    KM3_CHECK(!s.SetMechanicalZero());
    KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(can.Get("modes_of_operation_display"),6u);
    KM3_CHECK_EQ(can.sw,canopen::wire::CIA402_DISABLED);
    // A peer abort is a definite refusal, not transport uncertainty.
    KM3_CHECK(!s.Snapshot().online);KM3_CHECK(!s.Snapshot().quarantined);
}
KM3_TEST(linear_method35_stop_cancellation_before_and_after_trigger) {
    for(unsigned command : {6u,15u,31u}) {
        LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());
        can.Set("actual_position",32768);std::atomic<bool> cancel{false};
        can.cancel_home=&cancel;can.cancel_control=command;
        KM3_CHECK_EQ(s.SetMechanicalZero(&cancel).code(),ErrorCode::ECommandRejected);
        KM3_CHECK_EQ(can.Get("modes_of_operation_display"),1u);KM3_CHECK(!s.Snapshot().enabled);
        unsigned edges=0;for(const auto& f:can.sent)
            if(f.data[0]!=0x40&&f.data[1]==0x40&&f.data[2]==0x60&&canopen::Decode32(f.data.data()+4)==31)++edges;
        KM3_CHECK_EQ(edges,command==31?1u:0u);
    }
}
KM3_TEST(linear_method35_rejects_moving_offset_selector_and_bad_calibration_without_writes) {
    for(unsigned reason=0;reason<4;++reason) {
        LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());
        if(reason==0)can.Set("actual_velocity",1);
        if(reason==1)can.Set("home_offset",1);
        if(reason==2)can.Set("control_mode_select",1);
        if(reason==3)can.Set("encoder_increments",0);
        const auto before=can.Writes();KM3_CHECK(!s.SetMechanicalZero());KM3_CHECK_EQ(can.Writes(),before);
    }
}

KM3_TEST(linear_timeout_budget_rounding_zero_invalid_and_boundaries) {
    auto c=Config();c.motion_timeout_scale=1;c.motion_settle_timeout_ms=7;c.max_motion_timeout_ms=1007;
    KM3_CHECK_EQ(LinearMotionTimeoutMs(0,c).value(),7u);
    KM3_CHECK_EQ(LinearMotionTimeoutMs(1,c).value(),1007u);
    KM3_CHECK_EQ(LinearMotionTimeoutMs(0.00001,c).value(),8u);
    KM3_CHECK(!LinearMotionTimeoutMs(std::nextafter(1.0,2.0),c));
    for(double value:{-1.0,std::numeric_limits<double>::infinity(),std::nan(""),std::numeric_limits<double>::max()})
        KM3_CHECK(!LinearMotionTimeoutMs(value,c));
    for(double scale:{0.0,0.5,std::numeric_limits<double>::infinity(),std::nan("")}) {
        auto bad=c;bad.motion_timeout_scale=scale;KM3_CHECK(!LinearMotionTimeoutMs(0,bad));
        LinearFake can;LinearSession session(can,bad);KM3_CHECK(!session.Open());KM3_CHECK(can.sent.empty());
    }
    c.motion_settle_timeout_ms=0;KM3_CHECK(!LinearMotionTimeoutMs(0,c));
    c.motion_settle_timeout_ms=10;c.max_motion_timeout_ms=9;KM3_CHECK(!LinearMotionTimeoutMs(0,c));
    c.motion_settle_timeout_ms=1;c.max_motion_timeout_ms=std::numeric_limits<std::uint32_t>::max();
    KM3_CHECK_EQ(LinearMotionTimeoutMs(4294967.294,c).value(),std::numeric_limits<std::uint32_t>::max());
    KM3_CHECK(!LinearMotionTimeoutMs(4294967.295,c));
}
KM3_TEST(linear_trajectory_uses_quantized_triangular_trapezoidal_and_slow_motion_budget) {
    LinearFake can;auto c=Config();c.acceleration_units_s2=32768;c.deceleration_units_s2=32768;
    c.max_motion_timeout_ms=300000; // Explicit lower host ceiling retains strict boundary coverage.
    LinearSession s(can,c);KM3_REQUIRE(s.Open());
    auto triangle=s.Review(0.25,false,1);KM3_REQUIRE(triangle);
    KM3_CHECK(std::abs(triangle.value().estimated_seconds-1.0)<1e-12);
    auto trapezoid=s.Review(4,false,1);KM3_REQUIRE(trapezoid);
    KM3_CHECK(std::abs(trapezoid.value().estimated_seconds-5.0)<1e-12);
    auto zero=s.Review(0,false,1);KM3_REQUIRE(zero);KM3_CHECK_EQ(zero.value().estimated_seconds,0.0);
    auto slow=s.Review(4,false,0.04);KM3_REQUIRE(slow);KM3_CHECK(slow.value().motion_timeout_ms>200000);
    KM3_CHECK(!s.Review(8,false,0.04)); // Exceeds configured max, no unsafe clamping.
    KM3_CHECK_EQ(can.Writes(),0u);
}
KM3_TEST(linear_default_budget_preserves_existing_two_mm_at_point_two_rpm_review) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());
    KM3_CHECK_EQ(s.Config().max_motion_timeout_ms,600000u);
    // Existing bench request: 0.2 motor rpm, 4 mm/motor rev => 1/75 mm/s.
    // The wire rounds to 437 U/s. Include both ramps, scale=2 and 2000 ms settle.
    const double speed=0.2*s.Config().mm_per_motor_rev/60.0;
    auto review=s.Review(2,true,speed);KM3_REQUIRE(review);
    KM3_CHECK_EQ(review.value().profile_velocity,437u);
    KM3_CHECK(review.value().estimated_seconds>150 && review.value().estimated_seconds<150.1);
    KM3_CHECK(review.value().motion_timeout_ms>=302000u && review.value().motion_timeout_ms<302100u);
    KM3_CHECK(!s.Review(5,false,speed)); // Computed budget exceeds 10 minutes; never clamp.
    KM3_CHECK_EQ(can.Writes(),0u);
}
namespace {
LinearConfig ShortMotionConfig() {
    auto c=Config();c.motion_timeout_scale=1;c.motion_settle_timeout_ms=3;
    c.acceleration_units_s2=500000;c.deceleration_units_s2=500000;c.position_tolerance_mm=0.000001;
    return c;
}
void Expire(const LinearReview& r) {
    SleepUntilMonotonic(MonotonicUs()+std::uint64_t{r.motion_timeout_ms+2}*1000u);
}
std::size_t StopWrites(const LinearFake& can) {
    std::size_t total=0;for(const auto& f:can.sent)
        if(f.data[0]!=0x40&&f.data[1]==0x40&&f.data[2]==0x60&&canopen::Decode32(f.data.data()+4)==2)++total;
    return total;
}
}
KM3_TEST(linear_arrival_deadline_unreached_missing_bit_or_nonzero_velocity_latches_once) {
    for(int reason=0;reason<3;++reason) {
        LinearFake can;LinearSession s(can,ShortMotionConfig());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
        auto r=s.Review(1.0/32768,false,1);KM3_REQUIRE(r);KM3_REQUIRE(s.Execute(r.value()));
        if(reason!=0)can.Set("actual_position",1);
        can.sw=canopen::wire::CIA402_ENABLED|(reason==1?0:canopen::wire::CIA402_HOMING_TARGET_REACHED);
        if(reason==2)can.Set("actual_velocity",1);
        Expire(r.value());KM3_CHECK_EQ(s.Poll().code(),ErrorCode::ECommandTimeout);
        KM3_CHECK(s.Snapshot().motion_timed_out);KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::ECommandTimeout);
        KM3_CHECK_EQ(s.Snapshot().motion_stop_error,ErrorCode::Ok);KM3_CHECK(!s.Snapshot().quarantined);
        KM3_CHECK_EQ(StopWrites(can),1u);const auto writes=can.Writes();
        can.Set("actual_velocity",0);KM3_CHECK_EQ(s.Poll().code(),ErrorCode::ECommandTimeout);
        KM3_CHECK_EQ(can.Writes(),writes);KM3_CHECK(!s.Review(0,false,1));
        KM3_CHECK(!s.Configure(8));KM3_CHECK(!s.SetRange(-1,1));KM3_CHECK(!s.Open());
        KM3_CHECK(!s.Execute(r.value()));KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::ECommandTimeout);
        KM3_REQUIRE(s.Stop());KM3_CHECK(!s.Snapshot().motion_timed_out);
        KM3_REQUIRE(s.Enable());KM3_REQUIRE(s.Review(0,false,1));
    }
}
KM3_TEST(linear_normal_arrival_wins_even_when_polled_after_deadline) {
    LinearFake can;LinearSession s(can,ShortMotionConfig());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto r=s.Review(1.0/32768,false,1);KM3_REQUIRE(r);KM3_REQUIRE(s.Execute(r.value()));
    can.Set("actual_position",1);can.sw=canopen::wire::CIA402_ENABLED|canopen::wire::CIA402_HOMING_TARGET_REACHED;
    Expire(r.value());KM3_REQUIRE(s.Poll());KM3_CHECK(!s.Snapshot().moving);KM3_CHECK(!s.Snapshot().motion_timed_out);
    KM3_CHECK_EQ(StopWrites(can),0u);
}
KM3_TEST(linear_timeout_explicit_enable_recovers_and_failed_stop_cannot_clear_cause) {
    for(int reason=0;reason<3;++reason) {
        LinearFake can;LinearSession s(can,ShortMotionConfig());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
        auto r=s.Review(0,false,1);KM3_REQUIRE(r);KM3_REQUIRE(s.Execute(r.value()));
        if(reason==1)can.abort_stop=true;
        if(reason==2)can.fail_stop_send=true;
        Expire(r.value());KM3_CHECK_EQ(s.Poll().code(),ErrorCode::ECommandTimeout);
        KM3_CHECK_EQ(s.Snapshot().motion_stop_error,reason==0?ErrorCode::Ok:reason==1?ErrorCode::ECommandRejected:ErrorCode::EDeviceOffline);
        KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::ECommandTimeout);KM3_CHECK_EQ(StopWrites(can),1u);
        const auto sent=can.sent.size();
        if(reason==2) {
            KM3_CHECK(s.Snapshot().quarantined);KM3_CHECK(!s.Stop());KM3_CHECK(!s.Enable());KM3_CHECK(!s.Poll());
            KM3_CHECK_EQ(can.sent.size(),sent);
        } else {
            if(reason==1) { KM3_CHECK(!s.Stop());KM3_CHECK(s.Snapshot().motion_timed_out);can.abort_stop=false; }
            KM3_REQUIRE(s.Enable());KM3_CHECK(!s.Snapshot().motion_timed_out);
            KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::Ok);KM3_REQUIRE(s.Review(0,false,1));
        }
    }
}
KM3_TEST(linear_transport_failure_after_deadline_never_sends_timeout_cleanup) {
    LinearFake can;LinearSession s(can,ShortMotionConfig());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto r=s.Review(0,false,1);KM3_REQUIRE(r);KM3_REQUIRE(s.Execute(r.value()));
    can.fail_send=true;Expire(r.value());KM3_CHECK(!s.Poll());KM3_CHECK(s.Snapshot().motion_timed_out);
    KM3_CHECK(s.Snapshot().quarantined);KM3_CHECK_EQ(StopWrites(can),0u);
    KM3_CHECK_EQ(s.Snapshot().motion_stop_error,ErrorCode::EDeviceBusy);
    const auto sent=can.sent.size();KM3_CHECK(!s.Poll());KM3_CHECK(!s.Stop());KM3_CHECK(!s.Enable());KM3_CHECK_EQ(can.sent.size(),sent);
    KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::ECommandTimeout);
}
KM3_TEST(linear_setrange_is_session_readonly_consumes_review_and_rejects_outside_current) {
    LinearFake can;can.Set("actual_position",32768);LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto r=s.Review(2,false,1);KM3_REQUIRE(r);const auto writes=can.Writes();
    KM3_REQUIRE(s.SetRange(1,3));KM3_CHECK_EQ(s.Config().min_mm,1.0);KM3_CHECK_EQ(s.Config().max_mm,3.0);
    KM3_CHECK_EQ(s.Snapshot().position_counts,32768);KM3_CHECK_EQ(can.Writes(),writes);KM3_CHECK(!s.Execute(r.value()));
    for(int reason=0;reason<6;++reason) {
        double lo=0,hi=2;if(reason==0)lo=2;if(reason==1)hi=0;if(reason==2)lo=std::nan("");
        if(reason==3)hi=std::numeric_limits<double>::infinity();
        if(reason==4)can.Set("actual_velocity",1);
        if(reason==5) {can.Set("actual_velocity",0);can.Set("software_position_limit_max",1);}
        KM3_CHECK(!s.SetRange(lo,hi));KM3_CHECK_EQ(s.Config().min_mm,1.0);KM3_CHECK_EQ(s.Config().max_mm,3.0);
        KM3_CHECK_EQ(can.Writes(),writes);
    }
}
KM3_TEST(linear_setrange_endpoint_inclusion_reuses_configured_arrival_tolerance) {
    for (const auto counts : {128, -128, 328, -328}) {
        LinearFake can;
        can.Set("actual_position", static_cast<std::uint32_t>(counts));
        auto config = Config();
        LinearSession session(can, config);
        KM3_REQUIRE(session.Open());
        const auto writes = can.Writes();
        const double position = counts / 32768.;
        const bool near = std::abs(position) <= config.position_tolerance_mm;
        const double minimum = counts > 0 ? -200. : 0.;
        const double maximum = counts > 0 ? 0. : 200.;
        const auto result = session.SetRange(minimum, maximum);
        KM3_CHECK_EQ(bool(result), near);
        KM3_CHECK_EQ(can.Writes(), writes);
        KM3_CHECK_EQ(session.Snapshot().position_counts, counts);
        KM3_CHECK_EQ(session.Snapshot().position_mm, position);
        KM3_CHECK_EQ(session.Config().min_mm, near ? minimum : config.min_mm);
        KM3_CHECK_EQ(session.Config().max_mm, near ? maximum : config.max_mm);
        if (near) {
            // Inclusion tolerance never permits a commanded target outside it.
            KM3_CHECK(!session.Review(position, false, 1));
            KM3_CHECK(session.Review(0, false, 1));
        }
    }
    LinearFake can;
    can.Set("actual_position", 128);
    auto config = Config();
    config.position_tolerance_mm = .001;
    LinearSession session(can, config);
    KM3_REQUIRE(session.Open());
    KM3_CHECK(!session.SetRange(-200, 0));
}
KM3_TEST(linear_range_relative_absolute_and_ratio_zero_targets_remain_exact) {
    LinearFake can;can.Set("actual_position",32768);LinearSession s(can,Config());KM3_REQUIRE(s.Open());
    KM3_REQUIRE(s.SetRange(-2,4));KM3_REQUIRE(s.SetSoftwareZero());
    auto a=s.Review(1,false,1),b=s.Review(1,true,1);KM3_REQUIRE(a);KM3_REQUIRE(b);
    KM3_CHECK_EQ(a.value().target_counts,65536);KM3_CHECK_EQ(b.value().target_counts,65536);
    KM3_REQUIRE(s.Configure(8));KM3_CHECK_EQ(s.Config().mm_per_motor_rev,8.0);KM3_CHECK(!s.Snapshot().software_zero_set);
    KM3_CHECK(!s.Execute(b.value()));a=s.Review(1,false,1);b=s.Review(1,true,1);KM3_REQUIRE(a);KM3_REQUIRE(b);
    KM3_CHECK_EQ(a.value().target_counts,16384);KM3_CHECK_EQ(b.value().target_counts,49152);
    KM3_CHECK_EQ(can.Writes(),0u);
}
KM3_TEST(linear_live_velocity_ceilings_reject_review_and_changes_before_execute) {
    for(int reason=0;reason<3;++reason) {
        LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
        auto r=s.Review(1,false,1);KM3_REQUIRE(r);const auto writes=can.Writes();
        if(reason==0)can.Set("max_velocity",100);
        if(reason==1)can.Set("max_motor_speed",1);
        if(reason==2)can.Set("encoder_increments",65536);
        KM3_CHECK(!s.Execute(r.value()));KM3_CHECK_EQ(can.Writes(),writes);
        if(reason!=2)KM3_CHECK(!s.Review(1,false,1));
    }
}
KM3_TEST(linear_method35_cancel_before_start_keeps_software_reference_and_zero_writes) {
    LinearFake can;can.Set("actual_position",32768);LinearSession s(can,Config());KM3_REQUIRE(s.Open());
    KM3_REQUIRE(s.SetSoftwareZero());std::atomic<bool> cancel{true};const auto writes=can.Writes();
    KM3_CHECK_EQ(s.SetMechanicalZero(&cancel).code(),ErrorCode::ECommandRejected);
    KM3_CHECK(s.Snapshot().software_zero_set);KM3_CHECK_EQ(s.Snapshot().position_mm,0.0);KM3_CHECK_EQ(can.Writes(),writes);
}

KM3_TEST(linear_completion_before_deadline_and_forged_budget_are_guarded) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto review=s.Review(1,false,1);KM3_REQUIRE(review);auto forged=review.value();++forged.motion_timeout_ms;
    const auto writes=can.Writes();KM3_CHECK(!s.Execute(forged));KM3_CHECK_EQ(can.Writes(),writes);
    review=s.Review(1,false,1);KM3_REQUIRE(review);KM3_REQUIRE(s.Execute(review.value()));
    KM3_REQUIRE(s.Poll());KM3_CHECK(s.Snapshot().moving);KM3_CHECK(!s.Snapshot().motion_timed_out);
    can.Set("actual_position",32768);can.sw=canopen::wire::CIA402_ENABLED|canopen::wire::CIA402_HOMING_TARGET_REACHED;
    KM3_REQUIRE(s.Poll());KM3_CHECK(!s.Snapshot().moving);KM3_CHECK_EQ(StopWrites(can),0u);
}
KM3_TEST(linear_range_rejects_inflight_and_invalid_attempt_consumes_old_review) {
    LinearFake can;LinearSession s(can,Config());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto review=s.Review(1,false,1);KM3_REQUIRE(review);const auto writes=can.Writes();
    KM3_CHECK(!s.SetRange(1,1));KM3_CHECK(!s.Execute(review.value()));KM3_CHECK_EQ(can.Writes(),writes);
    review=s.Review(1,false,1);KM3_REQUIRE(review);KM3_REQUIRE(s.Execute(review.value()));
    const auto inflight_writes=can.Writes();KM3_CHECK(!s.SetRange(-1,1));KM3_CHECK_EQ(can.Writes(),inflight_writes);
    KM3_CHECK_EQ(s.Config().min_mm,-1000.0);
}
KM3_TEST(linear_timeout_disable_does_not_clear_latch_or_implicitly_enable) {
    LinearFake can;LinearSession s(can,ShortMotionConfig());KM3_REQUIRE(s.Open());KM3_REQUIRE(s.Enable());
    auto review=s.Review(0,false,1);KM3_REQUIRE(review);KM3_REQUIRE(s.Execute(review.value()));Expire(review.value());
    KM3_CHECK(!s.Poll());KM3_CHECK(!s.Disable());KM3_CHECK(s.Snapshot().motion_timed_out);
    KM3_CHECK(!s.Snapshot().enabled);KM3_CHECK_EQ(s.Snapshot().last_error,ErrorCode::ECommandTimeout);
    KM3_REQUIRE(s.Enable());KM3_CHECK(!s.Snapshot().motion_timed_out);
}
namespace {
bool CheckHomeQuarantine(Pmp4010Driver& driver, const LinearFake& can, ErrorCode outcome) {
    if (!driver.IsQuarantined(1))
        return false;
    // Home bounds each SDO by its overall deadline. An in-flight final sample
    // can time out under instrumentation; cleanup must then send no new frame.
    KM3_CHECK_EQ(outcome, ErrorCode::ECommandTimeout);
    KM3_CHECK(!can.sent.empty());
    if (!can.sent.empty())
        KM3_CHECK_EQ(can.sent.back().data[0], 0x80);
    KM3_CHECK(driver.Stats().cleanup_failures > 0);
    const auto count = can.sent.size();
    KM3_CHECK(!driver.Stop(1));
    KM3_CHECK(!driver.Home(1));
    KM3_CHECK_EQ(can.sent.size(), count);
    std::printf("  Home sample quarantined: Stop/Home follow-up frames=%zu\n",
                can.sent.size() - count);
    return true;
}
}  // namespace
KM3_TEST(linear_method35_stale_attained_with_only_target_reached_transition_is_unknown) {
    LinearFake can;
    auto config = Config();
    config.mechanical_zero_timeout_ms = 10;
    LinearSession session(can, config);
    KM3_REQUIRE(session.Open());
    // 6064 is already zero; bit12 remains high throughout and only bit10 rises.
    can.home_baseline_bits = canopen::wire::CIA402_HOMING_ATTAINED;
    const auto outcome = session.SetMechanicalZero();
    std::printf("  partial-stale method35 outcome=%u (0 means success)\n",
                static_cast<unsigned>(outcome.code()));
    KM3_CHECK_EQ(outcome.code(), ErrorCode::ECommandTimeout);
    KM3_CHECK_EQ(session.Snapshot().last_error, ErrorCode::ECommandTimeout);
    KM3_CHECK(!session.Snapshot().enabled);
    KM3_CHECK_EQ(can.Get("modes_of_operation_display"), 1u);
    unsigned edges = 0;
    for (const auto& frame : can.sent)
        if (frame.data[0] != 0x40 && frame.data[1] == 0x40 && frame.data[2] == 0x60 &&
            canopen::Decode32(frame.data.data() + 4) == 31)
            ++edges;
    KM3_CHECK_EQ(edges, 1u);
}
KM3_TEST(driver_home_stale_attained_with_only_target_reached_transition_is_unknown) {
    LinearFake can;
    DriverConfig config;
    config.logical_bus = can.name;
    config.node_count = 1;
    config.nodes[0].node_id = 1;
    config.sdo_timeout_ms = 5;
    config.homing_method = 35;
    config.homing_timeout_ms = 10;
    Pmp4010Driver driver(can, config);
    KM3_REQUIRE(driver.Open());
    can.home_baseline_bits = canopen::wire::CIA402_HOMING_ATTAINED;
    const auto outcome = driver.Home(1);
    std::printf("  partial-stale Home outcome=%u (0 means success)\n",
                static_cast<unsigned>(outcome.code()));
    KM3_CHECK_EQ(outcome.code(), ErrorCode::ECommandTimeout);
    if (!CheckHomeQuarantine(driver, can, outcome.code()))
        KM3_CHECK_EQ(can.sw, canopen::wire::CIA402_QUICK_STOP);
}
namespace {
void CheckOneHomeEdgeAndNoPersistence(const LinearFake& can, bool expected_stop,
                                      bool quarantined = false) {
    unsigned edges = 0, stops = 0;
    bool only_node_sdo = true, no_persistence = true, no_reset = true;
    for (const auto& frame : can.sent) {
        only_node_sdo = only_node_sdo && frame.id == 0x601u;
        if (frame.data[0] == 0x40)
            continue;
        const auto index = std::uint16_t(frame.data[1] | (std::uint16_t(frame.data[2]) << 8));
        no_persistence = no_persistence && index != 0x1010 && index != 0x1011 && index != 0x2005;
        if (index == 0x6040) {
            const auto value = canopen::Decode32(frame.data.data() + 4);
            no_reset = no_reset && value != 128;
            if (value == 31)
                ++edges;
            if (value == 2)
                ++stops;
        }
    }
    KM3_CHECK(only_node_sdo);
    KM3_CHECK(no_persistence);
    KM3_CHECK(no_reset);
    KM3_CHECK_EQ(edges, 1u);
    if (quarantined)
        KM3_CHECK(stops <= 1u);
    else
        KM3_CHECK_EQ(stops, expected_stop ? 1u : 0u);
}
DriverConfig HomeConfig(const LinearFake& can) {
    DriverConfig config;
    config.logical_bus = can.name;
    config.node_count = 1;
    config.nodes[0].node_id = 1;
    config.sdo_timeout_ms = 5;
    config.homing_method = 35;
    config.homing_timeout_ms = 10;
    return config;
}
}  // namespace
KM3_TEST(linear_and_driver_home_independent_bit10_bit12_baseline_and_final_matrix) {
    // All four independent bit combinations before and after the edge. Static
    // high bit12 never proves a fresh cycle, even when 6064 was already zero.
    for (const auto baseline : {0x0000u, 0x0400u, 0x1000u, 0x1400u}) {
        for (const auto final : {0x0000u, 0x0400u, 0x1000u, 0x1400u}) {
            const auto expected = (baseline & 0x1000u) == 0 && final == 0x1400u
                                      ? ErrorCode::Ok
                                      : ErrorCode::ECommandTimeout;
            for (const bool linear : {true, false}) {
                LinearFake can;
                bool quarantined = false;
                can.home_baseline_bits = static_cast<std::uint16_t>(baseline);
                can.home_status_reads = {static_cast<std::uint16_t>(final)};
                if (linear) {
                    auto config = Config();
                    config.mechanical_zero_timeout_ms = 10;
                    LinearSession session(can, config);
                    KM3_REQUIRE(session.Open());
                    KM3_CHECK_EQ(session.SetMechanicalZero().code(), expected);
                    KM3_CHECK(!session.Snapshot().enabled);
                    KM3_CHECK_EQ(can.Get("modes_of_operation_display"), 1u);
                    KM3_CHECK_EQ(can.Get("actual_position"), 0u);
                } else {
                    Pmp4010Driver driver(can, HomeConfig(can));
                    KM3_REQUIRE(driver.Open());
                    const auto outcome = driver.Home(1);
                    KM3_CHECK_EQ(outcome.code(), expected);
                    quarantined = CheckHomeQuarantine(driver, can, outcome.code());
                    if (!quarantined)
                        KM3_CHECK_EQ(can.sw, expected == ErrorCode::Ok
                                                 ? canopen::wire::CIA402_ENABLED | baseline
                                                 : canopen::wire::CIA402_QUICK_STOP);
                }
                KM3_CHECK(can.home_status_reads.empty());
                CheckOneHomeEdgeAndNoPersistence(can, expected != ErrorCode::Ok, quarantined);
            }
        }
    }
}
KM3_TEST(linear_and_driver_home_high_baseline_requires_observed_new_bit12_cycle) {
    struct Cycle {
        std::deque<std::uint16_t> reads;
        ErrorCode expected;
    };
    const Cycle cycles[] = {
        {{0x0000, 0x1400}, ErrorCode::Ok},
        {{0x0400, 0x1400}, ErrorCode::Ok},
        {{0x1400, 0x0400, 0x1400}, ErrorCode::Ok},
        {{0x0000, 0x1000, 0x1400}, ErrorCode::Ok},
        {{0x1000, 0x1400}, ErrorCode::ECommandTimeout},
        {{0x0000, 0x1000}, ErrorCode::ECommandTimeout},
    };
    for (const auto baseline : {0x1000u, 0x1400u}) {
        for (const auto& cycle : cycles) {
            for (const bool linear : {true, false}) {
                LinearFake can;
                bool quarantined = false;
                can.home_baseline_bits = static_cast<std::uint16_t>(baseline);
                can.home_status_reads = cycle.reads;
                if (linear) {
                    auto config = Config();
                    config.mechanical_zero_timeout_ms = 10;
                    LinearSession session(can, config);
                    KM3_REQUIRE(session.Open());
                    KM3_CHECK_EQ(session.SetMechanicalZero().code(), cycle.expected);
                    KM3_CHECK(!session.Snapshot().enabled);
                    KM3_CHECK_EQ(can.Get("modes_of_operation_display"), 1u);
                } else {
                    Pmp4010Driver driver(can, HomeConfig(can));
                    KM3_REQUIRE(driver.Open());
                    const auto outcome = driver.Home(1);
                    KM3_CHECK_EQ(outcome.code(), cycle.expected);
                    quarantined = CheckHomeQuarantine(driver, can, outcome.code());
                }
                KM3_CHECK(can.home_status_reads.empty());
                CheckOneHomeEdgeAndNoPersistence(can, cycle.expected != ErrorCode::Ok, quarantined);
            }
        }
    }
}
KM3_TEST(linear_method35_new_bit12_cycle_still_requires_zero_position_and_cancellation) {
    for (const bool cancel_requested : {true, false}) {
        LinearFake can;
        auto config = Config();
        config.mechanical_zero_timeout_ms = 10;
        LinearSession session(can, config);
        KM3_REQUIRE(session.Open());
        can.home_baseline_bits = 0x1000;
        can.home_status_reads = {0x0400, 0x1400};
        std::atomic<bool> cancel{false};
        if (cancel_requested) {
            can.cancel_home = &cancel;
            can.cancel_on_home_status = true;
        } else {
            can.Set("actual_position", 32768);
            can.home_nonzero = true;
        }
        KM3_CHECK_EQ(session.SetMechanicalZero(&cancel).code(),
                     cancel_requested ? ErrorCode::ECommandRejected : ErrorCode::EDeviceError);
        KM3_CHECK(!session.Snapshot().enabled);
        KM3_CHECK_EQ(can.Get("modes_of_operation_display"), 1u);
        CheckOneHomeEdgeAndNoPersistence(can, true);
    }
}
KM3_TEST(linear_live_warning_and_error_register_cannot_claim_healthy_motion) {
    LinearFake can;
    LinearSession session(can, Config());
    KM3_REQUIRE(session.Open());
    can.sw = canopen::wire::CIA402_ENABLED | 0x80;
    can.Set("error_code_object", 0x2312);
    can.Set("error_register", 1);
    KM3_CHECK(!session.Poll());
    auto review = session.Review(-3, true, 1);
    KM3_CHECK(!review);
    const auto writes = can.Writes();
    KM3_CHECK(!session.Enable());
    KM3_CHECK_EQ(can.Writes(), writes);
}
KM3_TEST(linear_manual_reset_clears_live_error_keeps_history_and_stays_disabled) {
    for (const bool stuck : {false, true}) {
        LinearFake can;
        LinearSession session(can, Config());
        KM3_REQUIRE(session.Open());
        can.sw = canopen::wire::CIA402_ENABLED | 0x80;
        can.Set("error_register", 1);
        can.Set("error_code_object", 0x2312);
        can.keep_error_history = true;
        can.reset_keeps_active_error = stuck;
        can.reset_keeps_warning = stuck;  // A still-active alarm retains both live warning and 1001.
        (void)session.Poll();
        const auto first = can.sent.size();
        const auto result = session.ResetFault();
        KM3_CHECK_EQ(result.ok(), !stuck);
        KM3_CHECK_EQ(can.Get("error_code_object"), 0x2312u);
        KM3_CHECK(!session.Snapshot().enabled);
        KM3_CHECK(!session.Snapshot().quarantined);
        unsigned resets = 0, enables = 0;
        for (std::size_t i = first; i < can.sent.size(); ++i) {
            const auto& f = can.sent[i];
            if (f.data[0] == 0x40)
                continue;
            const auto index = std::uint16_t(f.data[1] | (std::uint16_t(f.data[2]) << 8));
            KM3_CHECK(index != 0x1001 && index != 0x1003 && index != 0x603F);
            if (index == 0x6040) {
                const auto v = canopen::Decode32(f.data.data() + 4);
                resets += v == 128;
                enables += v == 15;
            }
        }
        KM3_CHECK_EQ(resets, 1u);
        KM3_CHECK_EQ(enables, 0u);
    }
}
KM3_TEST(linear_warning_without_live_error_and_history_only_do_not_fabricate_fault) {
    LinearFake can;
    LinearSession session(can, Config());
    KM3_REQUIRE(session.Open());
    can.sw = canopen::wire::CIA402_ENABLED | 0x80;
    can.Set("error_code_object", 0x2312);
    can.Set("error_register", 0);
    KM3_REQUIRE(session.Poll());
    KM3_CHECK(session.Snapshot().warning);
    KM3_CHECK(!session.Snapshot().fault && !session.Snapshot().active_alarm);
    KM3_CHECK(session.Review(-1, true, 1));
}
KM3_TEST(linear_reset_nonblocking_warning_survives_without_active_error_or_false_failure) {
    LinearFake can;
    LinearSession session(can, Config());
    KM3_REQUIRE(session.Open());
    can.sw = canopen::wire::CIA402_ENABLED | 0x80;
    can.reset_keeps_warning = true;
    can.Set("error_register", 1);
    can.Set("error_code_object", 0x2312);
    can.keep_error_history = true;
    KM3_REQUIRE(session.ResetFault());
    KM3_CHECK(session.Snapshot().warning && !session.Snapshot().active_alarm);
    KM3_CHECK(!session.Snapshot().enabled && !session.Snapshot().quarantined);
    KM3_CHECK_EQ(session.Snapshot().fault_code, 0x2312);
}
KM3_TEST(linear_field_status_matrix_retained_register_requires_live_warning) {
    // E06 table 4-4 / 9.1 and M26 run-20261113T032604Z raw readbacks:
    // 0x02e0,1001=17,603F=2312 -> 0x0260,1001=17,603F=0 after reset.
    for (const auto sw : {0x0260u, 0x02e0u, 0x0008u, 0x0088u}) {
        for (const auto reg : {0u, 17u}) {
            for (const auto history : {0u, 0x2312u}) {
                LinearFake can;
                LinearSession session(can, Config());
                KM3_REQUIRE(session.Open());
                can.sw = static_cast<std::uint16_t>(sw);
                can.Set("error_register", reg);
                can.Set("error_code_object", history);
                const auto result = session.Poll();
                const bool fault = (sw & 8u) != 0;
                const bool warning = (sw & 0x80u) != 0;
                const bool alarm = warning && reg != 0;
                KM3_CHECK_EQ(result.ok(), !fault && !alarm);
                KM3_CHECK_EQ(session.Snapshot().fault, fault);
                KM3_CHECK_EQ(session.Snapshot().warning, warning);
                KM3_CHECK_EQ(session.Snapshot().active_alarm, alarm);
                KM3_CHECK_EQ(session.Snapshot().error_register, reg);
                KM3_CHECK_EQ(session.Snapshot().fault_code, history);
                KM3_CHECK(!session.Snapshot().quarantined);
                // For an enabled healthy axis, history/retained register alone
                // must not reject review; live alarm/Fault must still reject it.
                can.sw = static_cast<std::uint16_t>(
                    fault ? sw : canopen::wire::CIA402_ENABLED | (warning ? 0x80u : 0u));
                (void)session.Poll();
                KM3_CHECK_EQ(session.Review(-1, true, 1).ok(), !fault && !alarm);
            }
        }
    }
}
KM3_TEST(linear_field_reset_retains_ro_register_and_confirms_disabled_without_auto_enable) {
    for (const auto history : {0u, 0x2312u}) {
        LinearFake can;
        LinearSession session(can, Config());
        KM3_REQUIRE(session.Open());
        can.sw = 0x02e0;
        can.Set("error_register", 17);
        can.Set("error_code_object", 0x2312);
        can.reset_keeps_active_error = true;
        can.keep_error_history = history != 0;
        can.reset_status_extra = 0x0220;
        KM3_CHECK(!session.Poll());
        const auto first = can.sent.size();
        KM3_CHECK(session.ResetFault());
        const auto snapshot = session.Snapshot();
        KM3_CHECK(snapshot.online && snapshot.fault_status_valid);
        KM3_CHECK(!snapshot.fault && !snapshot.warning && !snapshot.active_alarm);
        KM3_CHECK(!snapshot.enabled && !snapshot.moving && !snapshot.quarantined);
        KM3_CHECK_EQ(snapshot.statusword, 0x0260u);
        KM3_CHECK_EQ(snapshot.error_register, 17u);
        KM3_CHECK_EQ(snapshot.fault_code, history);
        std::vector<std::uint32_t> controls;
        for (std::size_t i = first; i < can.sent.size(); ++i) {
            const auto& frame = can.sent[i];
            if (frame.data[0] == 0x40)
                continue;
            const auto index = frame.data[1] | (unsigned(frame.data[2]) << 8);
            KM3_CHECK_EQ(index, 0x6040u);  // no RO writes, enables, or other action
            controls.push_back(canopen::Decode32(frame.data.data() + 4));
        }
        KM3_CHECK(controls == std::vector<std::uint32_t>({0, 128, 0}));
    }
}
KM3_TEST(linear_motion_deadband_replays_field_counts_and_live_scale_boundaries) {
    for (const bool alternate : {false, true}) {
        for (const int sign : {-1, 1}) {
            for (const int distance : {2, 3, 22, 32, 33}) {
                LinearFake can;
                auto config = Config();
                config.motion_stationary_tolerance_mm = 0.001;
                if (alternate) {
                    can.Set("encoder_increments", 12000);
                    can.Set("encoder_motor_revolutions", 2);
                    can.Set("gear_motor_revolutions", 3);
                    can.Set("gear_output_revolutions", 5);
                }
                LinearSession session(can, config);
                KM3_REQUIRE(session.Open());
                can.sw = 0x0637;
                can.Set("error_register", 17);
                can.position_reads = {1188967, 1188967 + sign * distance};
                can.velocity_reads = {0, 0};
                const auto writes = can.Writes();
                const auto review = session.Review(1, true, 1);
                const bool admitted = distance <= (alternate ? 2 : 32);
                KM3_CHECK_EQ(review.ok(), admitted);
                KM3_CHECK(session.Snapshot().online);
                KM3_CHECK(!session.Snapshot().quarantined);
                KM3_CHECK_EQ(can.Writes(), writes);
                if (!admitted)
                    KM3_CHECK_EQ(review.code(), ErrorCode::EDeviceBusy);
            }
        }
    }
}
KM3_TEST(linear_motion_deadband_keeps_velocity_calibration_and_strict_action_guards) {
    for (unsigned reason = 0; reason < 11; ++reason) {
        LinearFake can;
        auto config = Config();
        config.motion_stationary_tolerance_mm = 0.001;
        LinearSession session(can, config);
        KM3_REQUIRE(session.Open());
        can.sw = 0x0637;
        can.position_reads = {100, 102};
        if (reason < 4)
            can.velocity_reads = reason < 2 ? std::deque<std::int32_t>{reason ? -1 : 1, 0}
                                          : std::deque<std::int32_t>{0, reason == 2 ? 1 : -1};
        if (reason == 4)
            can.encoder_reads = {131072, 131073};
        const auto writes = can.Writes();
        Status result;
        if (reason <= 4)
            result = Status(session.Review(1, true, 1).code());
        else if (reason == 5)
            result = session.Enable();
        else if (reason == 6)
            result = session.ResetFault();
        else if (reason == 7)
            result = session.SetMechanicalZero();
        else if (reason == 8)
            result = session.SetSoftwareZero();
        else if (reason == 9)
            result = session.Configure(4);
        else
            result = session.SetRange(-50, 50);
        KM3_CHECK(!result);
        KM3_CHECK(session.Snapshot().online);
        KM3_CHECK(!session.Snapshot().quarantined);
        KM3_CHECK_EQ(can.Writes(), writes);
    }
}
KM3_TEST(linear_motion_deadband_execute_anchor_is_physical_and_review_is_consumed) {
    for (const int sign : {-1, 1}) {
        for (const int delta : {2, 32, 33}) {
            LinearFake can;
            auto config = Config();
            config.motion_stationary_tolerance_mm = 0.001;
            LinearSession session(can, config);
            KM3_REQUIRE(session.Open());
            KM3_REQUIRE(session.Enable());
            auto review = session.Review(1, true, 1);
            KM3_REQUIRE(review);
            can.position_reads = {sign * delta, sign * delta};
            const auto writes = can.Writes();
            const auto result = session.Execute(review.value());
            KM3_CHECK_EQ(result.ok(), delta <= 32);
            if (delta == 33) {
                KM3_CHECK_EQ(result.code(), ErrorCode::ECommandRejected);
                KM3_CHECK(session.Snapshot().online);
                KM3_CHECK_EQ(can.Writes(), writes);
            }
            const auto after = can.Writes();
            KM3_CHECK(!session.Execute(review.value()));
            KM3_CHECK_EQ(can.Writes(), after);
        }
    }
}
KM3_TEST(linear_local_rejection_preserves_observation_but_io_busy_and_failures_invalidate) {
    for (unsigned reason = 0; reason < 6; ++reason) {
        LinearFake can;
        LinearSession session(can, Config());
        KM3_REQUIRE(session.Open());
        can.sw = 0x0637;
        if (reason == 0)
            can.position_reads = {0, 2};
        if (reason == 3)
            can.flood_receive = true;
        if (reason == 4)
            can.silent_index = 0x6041;
        if (reason == 5)
            can.fail_send = true;
        const auto writes = can.Writes();
        const auto review = session.Review(reason == 1 ? 1e9 : 1, true, 1);
        if (reason == 2) {
            KM3_REQUIRE(review);
            auto forged = review.value();
            ++forged.token;
            KM3_CHECK_EQ(session.Execute(forged).code(), ErrorCode::ECommandRejected);
        } else
            KM3_CHECK(!review);
        KM3_CHECK_EQ(session.Snapshot().online, reason < 3);
        KM3_CHECK_EQ(can.Writes(), writes);
        if (reason >= 4) {
            KM3_CHECK(session.Snapshot().quarantined);
            const auto sent = can.sent.size();
            KM3_CHECK(!session.ResetFault());
            KM3_CHECK(!session.Poll());
            KM3_CHECK_EQ(can.sent.size(), sent);
        }
    }
}
KM3_TEST(linear_motion_deadband_is_opt_in_capped_and_invalid_policy_is_rejected) {
    struct Case {
        double policy, arrival_tolerance;
        int delta;
        bool accepted;
    };
    const Case cases[] = {{0, .01, 2, false},
                          {.1, .01, 32, true},
                          {.1, .01, 33, false},
                          {.001, .001, 3, true},
                          {.001, .001, 4, false}};
    for (const auto& value : cases) {
        LinearFake can;
        auto config = Config();
        config.motion_stationary_tolerance_mm = value.policy;
        config.position_tolerance_mm = value.arrival_tolerance;
        LinearSession session(can, config);
        KM3_REQUIRE(session.Open());
        can.sw = 0x0637;
        can.position_reads = {0, value.delta};
        KM3_CHECK_EQ(session.Review(1, true, 1).ok(), value.accepted);
    }
    for (const auto invalid : {-1.0, std::nan(""), std::numeric_limits<double>::infinity()}) {
        LinearFake can;
        auto config = Config();
        config.motion_stationary_tolerance_mm = invalid;
        LinearSession session(can, config);
        KM3_CHECK_EQ(session.Open().code(), ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(can.sent.size(), 0u);
    }
}
KM3_TEST(linear_motion_deadband_execute_rejects_calibration_change_without_download) {
    LinearFake can;
    auto config = Config();
    config.motion_stationary_tolerance_mm = .001;
    LinearSession session(can, config);
    KM3_REQUIRE(session.Open());
    KM3_REQUIRE(session.Enable());
    auto review = session.Review(1, true, 1);
    KM3_REQUIRE(review);
    can.Set("encoder_increments", 12000);
    const auto writes = can.Writes();
    KM3_CHECK_EQ(session.Execute(review.value()).code(), ErrorCode::ECommandRejected);
    KM3_CHECK(session.Snapshot().online);
    KM3_CHECK_EQ(can.Writes(), writes);
}

KM3_TEST(linear_zero_physical_policy_replays_both_gates_and_live_scale) {
    for(bool alternate:{false,true}) for(bool second:{false,true})
        for(int sign:{-1,1}) for(int magnitude:{1,2,3,12,13,32,33}) {
        LinearFake can;auto c=Config();c.zero_stationary_tolerance_mm=.001;
        if(alternate){can.Set("encoder_increments",12000);can.Set("encoder_motor_revolutions",2);
            can.Set("gear_motor_revolutions",3);can.Set("gear_output_revolutions",5);}
        LinearSession session(can,c);KM3_REQUIRE(session.Open());
        const int delta=sign*magnitude;
        can.position_reads=second?std::deque<std::int32_t>{1084146,1084146,1084146,1084146+delta}
                                 :std::deque<std::int32_t>{1084146,1084146+delta};
        const bool accepted=magnitude<=(alternate?2:32);
        const auto r=session.SetMechanicalZero();KM3_CHECK_EQ(r.ok(),accepted);
        KM3_CHECK_EQ(session.Snapshot().stationary_deadband_mm,.001);
        bool edge=false;for(const auto& f:can.sent)if(f.data[0]!=0x40 && f.data[1]==0x40 && f.data[2]==0x60)
            edge|=canopen::Decode32(f.data.data()+4)==31;
        KM3_CHECK_EQ(edge,accepted);KM3_CHECK(!session.Snapshot().enabled);
        KM3_CHECK_EQ(can.Get("modes_of_operation_display"),1u);
    }
}
KM3_TEST(linear_zero_policy_keeps_signed_velocity_calibration_and_other_strict_guards) {
    for(bool second:{false,true})for(unsigned reason=0;reason<4;++reason){
        LinearFake can;auto c=Config();c.zero_stationary_tolerance_mm=.001;
        LinearSession session(can,c);KM3_REQUIRE(session.Open());
        can.position_reads=second?std::deque<std::int32_t>{0,0,0,12}:std::deque<std::int32_t>{0,12};
        can.velocity_reads=second?std::deque<std::int32_t>{0,0,0,0}:std::deque<std::int32_t>{0,0};
        if(reason<2)can.velocity_reads.back()=reason?-1:1;
        if(reason==2)can.encoder_reads=second?std::deque<std::uint32_t>{131072,131072,131072,131073}:std::deque<std::uint32_t>{131072,131073};
        if(reason==3)can.Set("home_offset",1);
        KM3_CHECK(!session.SetMechanicalZero());
        for(const auto& f:can.sent)if(f.data[0]!=0x40 && f.data[1]==0x40 && f.data[2]==0x60)
            KM3_CHECK(canopen::Decode32(f.data.data()+4)!=31);
    }
    for(unsigned action=0;action<5;++action){LinearFake can;auto c=Config();c.zero_stationary_tolerance_mm=.001;
        LinearSession session(can,c);KM3_REQUIRE(session.Open());can.position_reads={0,12};const auto n=can.Writes();
        const auto r=action==0?session.Enable():action==1?session.ResetFault():action==2?session.Configure(4):action==3?session.SetRange(-50,50):session.SetSoftwareZero();
        KM3_CHECK(!r);KM3_CHECK_EQ(can.Writes(),n);}
}
KM3_TEST(linear_physical_profile_unsigned_rounding_zero_negative_overflow_and_live_gear) {
    VelocityCalibration c{131072,1,1,1};
    KM3_CHECK_EQ(LinearPhysicalToUnits(50,c,4).value(),1638400u);
    KM3_CHECK_EQ(LinearPhysicalToUnits(.5/32768,c,4).value(),1u);
    KM3_CHECK(!LinearPhysicalToUnits(.49/32768,c,4));
    KM3_CHECK_EQ(LinearPhysicalToUnits(4294967295.0/32768,c,4).value(),UINT32_MAX);
    for(double value:{0.,-1.,std::nan(""),std::numeric_limits<double>::infinity(),4294967296.0/32768})
        KM3_CHECK(!LinearPhysicalToUnits(value,c,4));
    KM3_CHECK_EQ(LinearPhysicalToUnits(50,{12000,2,3,5},4).value(),125000u);
}
KM3_TEST(linear_physical_profile_is_host_only_frozen_trapezoid_and_respects_limits) {
    LinearFake can;auto c=Config();c.acceleration_mm_s2=c.deceleration_mm_s2=50;
    can.Set("max_profile_acceleration",2147483647);can.Set("max_deceleration",2147483647);
    LinearSession session(can,c);KM3_REQUIRE(session.Open());KM3_REQUIRE(session.Enable());
    auto r=session.Review(100,false,25);KM3_REQUIRE(r);KM3_CHECK_EQ(r.value().profile_velocity,819200u);
    KM3_CHECK_EQ(r.value().acceleration_units_s2,1638400u);KM3_CHECK_EQ(r.value().deceleration_units_s2,1638400u);
    KM3_CHECK(std::abs(r.value().estimated_seconds-4.5)<1e-12);KM3_CHECK(r.value().trapezoid);
    const auto n=can.Writes();KM3_REQUIRE(session.SetProfile(25,50));KM3_CHECK_EQ(can.Writes(),n);
    KM3_CHECK_EQ(session.Execute(r.value()).code(),ErrorCode::ECommandRejected);KM3_CHECK_EQ(can.Writes(),n);
    r=session.Review(100,false,25);KM3_REQUIRE(r);KM3_CHECK(std::abs(r.value().estimated_seconds-4.75)<1e-12);
    can.Set("profile_ramp_type",3);KM3_REQUIRE(session.Execute(r.value()));
    KM3_CHECK_EQ(can.Get("profile_ramp_type"),0u);KM3_CHECK_EQ(can.Get("profile_acceleration"),819200u);
    KM3_CHECK_EQ(can.Get("profile_deceleration"),1638400u);
    KM3_REQUIRE(session.Stop());
    can.Set("max_profile_acceleration",819199);auto low=session.Review(100,false,25);KM3_CHECK(!low);
    can.Set("max_profile_acceleration",819200);r=session.Review(100,false,25);KM3_REQUIRE(r);
    const auto before=can.Writes();can.Set("max_deceleration",1638399);KM3_CHECK(!session.Execute(r.value()));KM3_CHECK_EQ(can.Writes(),before);
}
KM3_TEST(linear_profile_shape_failure_and_calibration_change_never_start_motion) {
    for(unsigned reason=0;reason<3;++reason){LinearFake can;auto c=Config();c.acceleration_mm_s2=c.deceleration_mm_s2=50;
        can.Set("max_profile_acceleration",2147483647);can.Set("max_deceleration",2147483647);
        LinearSession session(can,c);KM3_REQUIRE(session.Open());KM3_REQUIRE(session.Enable());auto r=session.Review(1,false,25);KM3_REQUIRE(r);
        const auto before=can.sent.size();
        if(reason==0)can.abort_index=0x6086;
        if(reason==1)can.Set("encoder_increments",131073);
        if(reason==2)r.value().acceleration_units_s2++;
        KM3_CHECK(!session.Execute(r.value()));
        for(std::size_t i=before;i<can.sent.size();++i)if(can.sent[i].data[0]!=0x40)
            KM3_CHECK(!(can.sent[i].data[1]==0x7a && can.sent[i].data[2]==0x60));
    }
}
namespace {
void NodeIdFixture(LinearFake& can){can.Set("device_type_missing",0x20192);can.Set("node_id_object",1);can.Set("store_parameters",1);}
unsigned DownloadsAt(const LinearFake& can,unsigned idx) {
    unsigned n=0;
    for(const auto& f:can.sent) {
        if(f.data[0]!=0x40 && f.data[0]!=0x80 && static_cast<unsigned>(f.data[1]|(f.data[2]<<8))==idx) ++n;
    }
    return n;
}
}
KM3_TEST(linear_node_id_single_transaction_truth_fence_and_safe_release_actions) {
    LinearFake can;NodeIdFixture(can);LinearSession session(can,Config());KM3_REQUIRE(session.Open());const auto before=can.Writes();
    KM3_REQUIRE(session.ConfigureNodeId(7));const auto op=session.NodeIdOperation();
    KM3_CHECK(op.id_write_attempted&&op.id_write_ack&&op.id_readback_confirmed&&op.save_attempted&&op.save_ack);
    KM3_CHECK(op.save_readback_valid);KM3_CHECK(op.controls_frozen);KM3_CHECK_EQ(op.phase,2u);KM3_CHECK_EQ(op.stage,6u);KM3_CHECK(!op.active);
    KM3_CHECK_EQ(DownloadsAt(can,0x200c),1u);KM3_CHECK_EQ(DownloadsAt(can,0x1010),1u);KM3_CHECK_EQ(can.Writes()-before,2u);
    const auto sent=can.sent.size();KM3_CHECK(!session.Enable());KM3_CHECK(!session.ResetFault());KM3_CHECK(!session.SetSoftwareZero());
    KM3_CHECK(!session.SetMechanicalZero());KM3_CHECK(!session.Configure(5));KM3_CHECK(!session.SetRange(-20,20));
    KM3_CHECK(!session.SetProfile(50,50));KM3_CHECK(!session.Review(1,false,1));KM3_CHECK(!session.ConfigureNodeId(8));KM3_CHECK(!session.Open());
    KM3_CHECK_EQ(can.sent.size(),sent);KM3_REQUIRE(session.Poll());KM3_REQUIRE(session.Stop());KM3_REQUIRE(session.Disable());
    KM3_CHECK(session.ControlsFrozen());for(const auto& f:can.sent)KM3_CHECK_EQ(f.id,0x601u);
}
KM3_TEST(linear_node_id_admission_rejects_invalid_identity_enabled_velocity_and_offsets) {
    for(unsigned reason=0;reason<8;++reason){LinearFake can;NodeIdFixture(can);LinearSession session(can,Config());KM3_REQUIRE(session.Open());
        unsigned target=7;if(reason==0)target=0;if(reason==1)target=128;if(reason==2)target=1;
        if(reason==3)can.Set("device_type_missing",1);
        if(reason==4)can.sw=canopen::wire::CIA402_ENABLED;
        if(reason==5)can.Set("actual_velocity",1);
        if(reason==6)can.Set("node_id_object",2);
        if(reason==7)can.Set("home_offset",1);
        const auto writes=can.Writes();KM3_CHECK(!session.ConfigureNodeId(target));KM3_CHECK_EQ(can.Writes(),writes);KM3_CHECK(!session.ControlsFrozen());
    }
}
KM3_TEST(linear_node_id_partial_write_abort_timeout_readback_cancel_are_never_retried) {
    for(unsigned reason=0;reason<6;++reason){LinearFake can;NodeIdFixture(can);LinearSession session(can,Config());KM3_REQUIRE(session.Open());
        std::atomic<bool> cancel{false};
        can.on_send=[&](const CanFrame& f,LinearFake& bus){const auto idx=static_cast<unsigned>(f.data[1]|(f.data[2]<<8));
            if(idx==0x200c && f.data[0]!=0x40){if(reason==0)bus.abort_index=0x200c;if(reason==1)bus.silent_index=0x200c;if(reason==5)cancel=true;}
            if(idx==0x200c && f.data[0]==0x40 && bus.Get("node_id_object")==7 && reason==2)bus.Set("node_id_object",8);
            if(idx==0x1010 && f.data[0]!=0x40){if(reason==3)bus.abort_index=0x1010;if(reason==4)bus.silent_index=0x1010;}
        };
        KM3_CHECK(!session.ConfigureNodeId(7,&cancel));const auto op=session.NodeIdOperation();KM3_CHECK(op.controls_frozen);
        KM3_CHECK_EQ(op.phase,4u);KM3_CHECK_EQ(op.stage,6u);KM3_CHECK_EQ(DownloadsAt(can,0x200c),1u);
        KM3_CHECK_EQ(DownloadsAt(can,0x1010),(reason==3||reason==4)?1u:0u);
        const auto n=can.sent.size();KM3_CHECK(!session.ConfigureNodeId(8));KM3_CHECK(!session.Enable());KM3_CHECK_EQ(can.sent.size(),n);
    }
    LinearFake can;NodeIdFixture(can);LinearSession session(can,Config());KM3_REQUIRE(session.Open());std::atomic<bool> cancel{true};
    const auto writes=can.Writes();KM3_CHECK(!session.ConfigureNodeId(7,&cancel));KM3_CHECK(!session.ControlsFrozen());KM3_CHECK_EQ(can.Writes(),writes);
}

KM3_TEST(linear_quickstop_diagnostics_are_read_only_and_not_polled_or_profile_writes) {
    for(unsigned option:{0u,1u,2u,65535u}) {
        LinearFake can;can.Set("quick_stop_option",option);can.Set("quick_stop_deceleration",123456);
        LinearSession session(can,Config());KM3_REQUIRE(session.Open());
        auto r=session.Review(1,false,1);KM3_REQUIRE(r);
        KM3_CHECK(session.Snapshot().quick_stop_diagnostics_valid);KM3_CHECK_EQ(session.Snapshot().quick_stop_option_raw,option);
        KM3_CHECK_EQ(session.Snapshot().quick_stop_deceleration_units_s2,123456u);
        KM3_CHECK(!session.Snapshot().enabled);KM3_CHECK_EQ(can.Writes(),0u);
        const auto before=can.sent.size();KM3_REQUIRE(session.Poll());
        for(std::size_t i=before;i<can.sent.size();++i){const auto idx=can.sent[i].data[1]|(unsigned(can.sent[i].data[2])<<8);
            KM3_CHECK(idx!=0x605a&&idx!=0x6085);}
        KM3_CHECK(!session.NodeIdOperation().controls_frozen);
        const auto writes=can.Writes();Pmp4010Driver driver(can,DriverConfig{});
        // Metadata is read-only despite hardware RW; generic API cannot expose a new stop-policy writer.
        const auto* entry=static_cast<const od::Access*>(nullptr);for(const auto& item:od::kAccess)if(item.index==0x605a)entry=&item;
        KM3_REQUIRE(entry);KM3_CHECK(!entry->writable);KM3_CHECK_EQ(can.Writes(),writes);
    }
}

KM3_TEST(linear_node_id_attempt_truth_distinguishes_begin_drain_deadline_and_hal_send_failure) {
    for(unsigned reason=0;reason<4;++reason) {
        LinearFake can;NodeIdFixture(can);LinearSession session(can,Config());KM3_REQUIRE(session.Open());
        can.after_receive=[&](const CanFrame& f,LinearFake& bus){const auto idx=unsigned(f.data[1])|(unsigned(f.data[2])<<8);
            if((reason==0||reason==1)&&idx==0x1010&&f.data[0]!=0x60){bus.flood_receive=true;bus.delay_flood_receive=reason==1;}
            if(reason==3&&idx==0x200c&&f.data[0]!=0x60&&bus.Get("node_id_object")==7)bus.flood_receive=true;
        };
        can.on_send=[&](const CanFrame& f,LinearFake& bus){
            if(reason==2&&f.id==0x601&&f.dlc==8&&f.data[0]==0x2b&&f.data[1]==0x0c&&f.data[2]==0x20&&f.data[3]==2)bus.fail_send=true;
        };
        KM3_CHECK(!session.ConfigureNodeId(7));const auto op=session.NodeIdOperation();
        KM3_CHECK_EQ(op.id_write_attempted,reason>=2);KM3_CHECK_EQ(op.controls_frozen,reason>=2);
        KM3_CHECK_EQ(op.save_attempted,false);KM3_CHECK_EQ(DownloadsAt(can,0x200c),reason>=2?1u:0u);
        KM3_CHECK_EQ(DownloadsAt(can,0x1010),0u);KM3_CHECK_EQ(op.phase,reason>=2?4u:3u);
        if(reason==1||reason==2)KM3_CHECK(session.Snapshot().quarantined);
    }
}

KM3_TEST(linear_zero_final_disabled_offset_requires_exact_origin_and_explicit_bounded_policy) {
    for(bool bench:{false,true})for(int final_counts:{-33,-32,-6,0,6,32,33}) {
        LinearFake can;auto c=Config();c.zero_stationary_tolerance_mm=bench?.001:0;
        LinearSession session(can,c);KM3_REQUIRE(session.Open());bool edge_seen=false;
        can.on_send=[&](const CanFrame& f,LinearFake& bus){
            const auto idx=unsigned(f.data[1])|(unsigned(f.data[2])<<8);
            if(f.data[0]!=0x40&&idx==0x6040&&f.data[4]==31)edge_seen=true;
            if(edge_seen&&f.data[0]!=0x40&&idx==0x6060&&f.data[4]==1)
                bus.Set("actual_position",static_cast<std::uint32_t>(final_counts));
        };
        const auto r=session.SetMechanicalZero();const auto& d=session.Snapshot();
        const bool accept=bench?std::abs(final_counts)<=32:final_counts==0;
        KM3_CHECK_EQ(r.ok(),accept);KM3_CHECK(d.zero_origin_confirmed);KM3_CHECK_EQ(d.zero_post_origin_counts,0);
        KM3_CHECK(d.zero_final_readback_valid&&d.zero_disabled_pp_restored);
        KM3_CHECK_EQ(d.position_counts,final_counts);KM3_CHECK_EQ(d.zero_final_counts,final_counts);
        KM3_CHECK_EQ(d.zero_final_error_mm,final_counts/32768.);
        KM3_CHECK_EQ(d.position_mm,final_counts/32768.);KM3_CHECK_EQ(d.zero_final_tolerance_mm,bench?.001:0.);
        KM3_CHECK_EQ(d.zero_final_within_tolerance,accept);KM3_CHECK_EQ(DownloadsAt(can,0x6040),7u);
        unsigned edges=0;for(const auto& f:can.sent)if(f.data[0]!=0x40&&f.data[1]==0x40&&f.data[2]==0x60&&f.data[4]==31)++edges;
        KM3_CHECK_EQ(edges,1u);if(accept)KM3_CHECK(!d.quarantined);
    }
}
KM3_TEST(linear_zero_final_offset_does_not_relax_velocity_calibration_mode_state_or_io_failures) {
    for(unsigned reason=0;reason<6;++reason) {
        LinearFake can;auto c=Config();c.zero_stationary_tolerance_mm=.001;
        LinearSession session(can,c);KM3_REQUIRE(session.Open());bool edge_seen=false,restoring=false;
        can.on_send=[&](const CanFrame& f,LinearFake& bus){
            const auto idx=unsigned(f.data[1])|(unsigned(f.data[2])<<8);
            if(f.data[0]!=0x40&&idx==0x6040&&f.data[4]==31)edge_seen=true;
            if(edge_seen&&f.data[0]!=0x40&&idx==0x6060&&f.data[4]==1){
                restoring=true;bus.Set("actual_position",6);
                if(reason==0)bus.Set("actual_velocity",1);
                if(reason==1)bus.Set("actual_velocity",static_cast<std::uint32_t>(-1));
                if(reason==2)bus.Set("encoder_increments",131073);
                if(reason==3)bus.abort_pp_restore=true;
                if(reason==5)bus.abort_index=0x6064;
            }
            if(restoring&&reason==4&&idx==0x6041&&f.data[0]==0x40)bus.sw=canopen::wire::CIA402_ENABLED;
        };
        KM3_CHECK(!session.SetMechanicalZero());KM3_CHECK(session.Snapshot().zero_origin_confirmed);
        unsigned edges=0;for(const auto& f:can.sent)if(f.data[0]!=0x40&&f.data[1]==0x40&&f.data[2]==0x60&&f.data[4]==31)++edges;
        KM3_CHECK_EQ(edges,1u);
    }
    LinearFake can;auto c=Config();c.zero_stationary_tolerance_mm=.001;can.home_nonzero=true;
    can.Set("actual_position",1);LinearSession session(can,c);KM3_REQUIRE(session.Open());KM3_CHECK(!session.SetMechanicalZero());
    KM3_CHECK(!session.Snapshot().zero_origin_confirmed);KM3_CHECK_EQ(session.Snapshot().zero_post_origin_counts,1);
}

namespace {
constexpr auto kOwnerScheduled = LinearPollActionPolicy::OwnerScheduled;
std::size_t ControlWrites(const LinearFake& can, unsigned value) {
    std::size_t total = 0;
    for (const auto& frame : can.sent)
        if (frame.id == 0x601 && (frame.data[0] & 0xe0u) == 0x20u && frame.data[1] == 0x40 &&
            frame.data[2] == 0x60 && canopen::Decode32(frame.data.data() + 4) == value)
            ++total;
    return total;
}
void CheckObservationOnly(const LinearFake& can, std::size_t from, bool allow_read_abort = false) {
    unsigned read_aborts = 0;
    for (std::size_t i = from; i < can.sent.size(); ++i) {
        const auto& frame = can.sent[i];
        KM3_CHECK_EQ(frame.id, 0x601u);      // no NMT or other node action
        // Retain native SDO upload-timeout client abort6064, separately
        // counted. It is protocol cleanup, not an actuator control download.
        const bool read_abort = allow_read_abort && frame.data[0] == 0x80u &&
                                frame.data[1] == 0x64u && frame.data[2] == 0x60u;
        KM3_CHECK(frame.data[0] == 0x40u || read_abort);
        if (read_abort) ++read_aborts;
    }
    KM3_CHECK_EQ(read_aborts, allow_read_abort ? 1u : 0u);
}
void CheckAdvice(const LinearSession& session, LinearStopReason reason, LinearStopActionState state,
                 ErrorCode error = ErrorCode::Ok) {
    const auto& advice = session.Snapshot().stop_advice;
    KM3_CHECK_EQ(advice.reason, reason);
    KM3_CHECK_EQ(advice.state, state);
    KM3_CHECK_EQ(advice.action_error, error);
}
LinearConfig PolicyConfig(LinearPollActionPolicy policy, bool short_motion = false) {
    auto config = short_motion ? ShortMotionConfig() : Config();
    config.poll_action_policy = policy;
    return config;
}
void AlarmOrFault(LinearFake& can, bool fault) {
    can.sw = fault ? canopen::wire::CIA402_FAULT : canopen::wire::CIA402_ENABLED | 0x80u;
    can.Set("error_register", fault ? 0x11 : 1);
    can.Set("error_code_object", 0x2312);
}
}  // namespace
KM3_TEST(linear_poll_policy_default_and_invalid_enum_keep_bounded_zero_action_open) {
    KM3_CHECK_EQ(LinearConfig{}.poll_action_policy, LinearPollActionPolicy::LegacyBench);
    LinearFake can;
    auto config = Config();
    config.poll_action_policy = static_cast<LinearPollActionPolicy>(255);
    LinearSession rejected(can, config);
    KM3_CHECK_EQ(rejected.Open().code(), ErrorCode::EInvalidConfig);
    KM3_CHECK(can.sent.empty());
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled}) {
        LinearFake bus;
        LinearSession session(bus, PolicyConfig(policy));
        KM3_REQUIRE(session.Open());
        KM3_REQUIRE(session.Poll());
        CheckObservationOnly(bus, 0);
        CheckAdvice(session, LinearStopReason::None, LinearStopActionState::None);
    }
}
KM3_TEST(linear_owner_open_and_poll_alarm_fault_are_read_only_legacy_stops_once) {
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled})
        for (bool during_open : {false, true})
            for (bool fault : {false, true}) {
                LinearFake can;
                LinearSession session(can, PolicyConfig(policy));
                if (!during_open)
                    KM3_REQUIRE(session.Open());
                AlarmOrFault(can, fault);
                const auto before = can.sent.size();
                const auto status = during_open ? session.Open() : session.Poll();
                KM3_CHECK_EQ(status.code(),
                             fault ? ErrorCode::EDeviceError : ErrorCode::ECommandRejected);
                const auto& snapshot = session.Snapshot();
                KM3_CHECK_EQ(snapshot.fault, fault);
                KM3_CHECK_EQ(snapshot.warning, !fault);
                KM3_CHECK_EQ(snapshot.active_alarm, !fault);
                KM3_CHECK_EQ(snapshot.statusword, fault ? canopen::wire::CIA402_FAULT
                                                        : canopen::wire::CIA402_ENABLED | 0x80u);
                KM3_CHECK_EQ(snapshot.fault_code, 0x2312u);
                KM3_CHECK(snapshot.fault_status_valid && snapshot.online);
                KM3_CHECK_EQ(snapshot.last_error, status.code());
                const auto reason = fault ? LinearStopReason::Fault : LinearStopReason::ActiveAlarm;
                if (policy == kOwnerScheduled) {
                    CheckObservationOnly(can, before);
                    CheckAdvice(session, reason, LinearStopActionState::Requested);
                    KM3_CHECK_EQ(snapshot.enabled, !fault);
                } else {
                    KM3_CHECK_EQ(StopWrites(can), 1u);
                    CheckAdvice(session, reason, LinearStopActionState::Attempted);
                }
                // Keep the device's original alarm/fault present after legacy Stop.
                AlarmOrFault(can, fault);
                const auto repeat = can.sent.size();
                KM3_CHECK(!session.Poll());
                CheckObservationOnly(can, repeat);
                KM3_CHECK_EQ(ControlWrites(can, 15), 0u);
                KM3_CHECK_EQ(ControlWrites(can, 128), 0u);
                if (policy == kOwnerScheduled) {
                    // A transient clears no advice before the owner can handle it.
                    can.sw = canopen::wire::CIA402_DISABLED;
                    can.Set("error_register", 0);
                    KM3_REQUIRE(session.Poll());
                    CheckAdvice(session, reason, LinearStopActionState::Requested);
                    KM3_REQUIRE(session.Stop());
                    KM3_CHECK_EQ(StopWrites(can), 1u);
                    CheckAdvice(session, reason, LinearStopActionState::Attempted);
                    KM3_REQUIRE(session.Poll());
                    CheckAdvice(session, reason, LinearStopActionState::Attempted);
                }
            }
}
KM3_TEST(linear_policy_read_failure_without_motion_preserves_error_and_never_requests_stop) {
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled})
        for (bool uncertain : {false, true}) {
            LinearFake can;
            LinearSession session(can, PolicyConfig(policy));
            KM3_REQUIRE(session.Open());
            if (uncertain)
                can.fail_send = true;
            else
                can.abort_index = 0x6064;
            const auto before = can.sent.size();
            KM3_CHECK_EQ(session.Poll().code(),
                         uncertain ? ErrorCode::EDeviceOffline : ErrorCode::ECommandRejected);
            CheckObservationOnly(can, before);
            KM3_CHECK(!session.Snapshot().online);
            KM3_CHECK_EQ(session.Snapshot().quarantined, uncertain);
            CheckAdvice(session, LinearStopReason::None, LinearStopActionState::None);
            KM3_CHECK_EQ(StopWrites(can), 0u);
            KM3_CHECK_EQ(ControlWrites(can, 15), 0u);
            KM3_CHECK_EQ(ControlWrites(can, 128), 0u);
        }
}
KM3_TEST(linear_owner_motion_deadline_requests_action_without_hiding_timeout_or_enabled) {
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled}) {
        LinearFake can;
        LinearSession session(can, PolicyConfig(policy, true));
        KM3_REQUIRE(session.Open());
        KM3_REQUIRE(session.Enable());
        const auto review = session.Review(1.0 / 32768, false, 1);
        KM3_REQUIRE(review);
        KM3_REQUIRE(session.Execute(review.value()));
        const auto before = can.sent.size();
        Expire(review.value());
        KM3_CHECK_EQ(session.Poll().code(), ErrorCode::ECommandTimeout);
        KM3_CHECK(session.Snapshot().motion_timed_out);
        KM3_CHECK(session.Snapshot().online && session.Snapshot().enabled);
        KM3_CHECK(!session.Snapshot().quarantined);
        KM3_CHECK_EQ(session.Snapshot().last_error, ErrorCode::ECommandTimeout);
        KM3_CHECK_EQ(session.Snapshot().motion_stop_error, ErrorCode::Ok);
        if (policy == kOwnerScheduled)
            CheckObservationOnly(can, before);
        CheckAdvice(session, LinearStopReason::MotionTimeout,
                    policy == kOwnerScheduled ? LinearStopActionState::Requested
                                              : LinearStopActionState::Attempted);
        KM3_CHECK_EQ(StopWrites(can), policy == kOwnerScheduled ? 0u : 1u);
        const auto repeated = can.sent.size();
        KM3_CHECK_EQ(session.Poll().code(), ErrorCode::ECommandTimeout);
        CheckObservationOnly(can, repeated);
        KM3_CHECK(!session.Execute(review.value()));
        if (policy == kOwnerScheduled) {
            KM3_REQUIRE(session.Stop());
            CheckAdvice(session, LinearStopReason::MotionTimeout, LinearStopActionState::Attempted);
            KM3_CHECK(!session.Snapshot().motion_timed_out);
            KM3_CHECK_EQ(StopWrites(can), 1u);
        }
        KM3_CHECK_EQ(ControlWrites(can, 128), 0u);
        KM3_CHECK_EQ(ControlWrites(can, 15), 3u);  // enable plus both original PP low edges
    }
}
KM3_TEST(linear_owner_read_failure_past_deadline_advises_without_bypassing_quarantine) {
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled})
        for (unsigned failure = 0; failure < 3; ++failure) {
            LinearFake can;
            LinearSession session(can, PolicyConfig(policy, true));
            KM3_REQUIRE(session.Open());
            KM3_REQUIRE(session.Enable());
            const auto review = session.Review(1.0 / 32768, false, 1);
            KM3_REQUIRE(review);
            KM3_REQUIRE(session.Execute(review.value()));
            if (failure == 0)
                can.abort_index = 0x6064;
            if (failure == 1)
                can.silent_index = 0x6064;
            if (failure == 2)
                can.fail_send = true;
            const auto before = can.sent.size();
            Expire(review.value());
            KM3_CHECK_EQ(session.Poll().code(), ErrorCode::ECommandTimeout);
            KM3_CHECK(session.Snapshot().motion_timed_out);
            KM3_CHECK(!session.Snapshot().online);
            KM3_CHECK_EQ(session.Snapshot().quarantined, failure != 0);
            KM3_CHECK_EQ(session.Snapshot().last_error, ErrorCode::ECommandTimeout);
            if (policy == kOwnerScheduled) {
                CheckObservationOnly(can, before, failure == 1);
                CheckAdvice(session, LinearStopReason::MotionTimeout,
                            LinearStopActionState::Requested);
                KM3_CHECK_EQ(session.Snapshot().motion_stop_error, ErrorCode::Ok);
                KM3_CHECK_EQ(StopWrites(can), 0u);
            } else {
                CheckAdvice(session, LinearStopReason::MotionTimeout,
                            failure == 0 ? LinearStopActionState::Attempted
                                         : LinearStopActionState::NotAttempted,
                            failure == 0 ? ErrorCode::Ok : ErrorCode::EDeviceBusy);
                KM3_CHECK_EQ(StopWrites(can), failure == 0 ? 1u : 0u);
            }
            if (failure != 0) {
                const auto fenced = can.sent.size();
                KM3_CHECK(!session.Stop());
                KM3_CHECK_EQ(can.sent.size(), fenced);
                CheckAdvice(session,
                            policy == kOwnerScheduled ? LinearStopReason::MotionTimeout
                                                      : LinearStopReason::Explicit,
                            LinearStopActionState::NotAttempted, ErrorCode::EDeviceBusy);
                KM3_CHECK(!session.Poll());
                KM3_CHECK_EQ(can.sent.size(), fenced);
            }
            KM3_CHECK_EQ(ControlWrites(can, 128), 0u);
        }
}
KM3_TEST(linear_owner_arrival_wins_before_native_timeout_with_unchanged_deadline_budget) {
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled}) {
        LinearFake can;
        LinearSession session(can, PolicyConfig(policy, true));
        KM3_REQUIRE(session.Open());
        KM3_REQUIRE(session.Enable());
        const auto review = session.Review(1.0 / 32768, false, 1);
        KM3_REQUIRE(review);
        KM3_REQUIRE(session.Execute(review.value()));
        can.Set("actual_position", 1);
        can.sw = canopen::wire::CIA402_ENABLED | canopen::wire::CIA402_HOMING_TARGET_REACHED;
        const auto before = can.sent.size();
        Expire(review.value());
        KM3_REQUIRE(session.Poll());
        CheckObservationOnly(can, before);
        KM3_CHECK(!session.Snapshot().motion_timed_out);
        KM3_CHECK(!session.Snapshot().moving);
        KM3_CHECK_EQ(StopWrites(can), 0u);
        CheckAdvice(session, LinearStopReason::None, LinearStopActionState::None);
    }
}
KM3_TEST(linear_owner_explicit_stop_poll_never_recurses_and_keeps_actual_action_outcome) {
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled})
        for (bool fault : {false, true}) {
            LinearFake can;
            LinearSession session(can, PolicyConfig(policy));
            KM3_REQUIRE(session.Open());
            bool injected = false;
            can.after_receive = [&](const CanFrame& frame, LinearFake& bus) {
                if (!injected && frame.data[1] == 0x41 && frame.data[2] == 0x60 &&
                    (frame.data[0] & 0xe0u) == 0x40u &&
                    canopen::Decode32(frame.data.data() + 4) == canopen::wire::CIA402_QUICK_STOP) {
                    injected = true;
                    AlarmOrFault(bus, fault);
                }
            };
            KM3_CHECK_EQ(session.Stop().code(),
                         fault ? ErrorCode::EDeviceError : ErrorCode::ECommandRejected);
            KM3_CHECK(injected);
            KM3_CHECK_EQ(StopWrites(can), policy == kOwnerScheduled ? 1u : 2u);
            CheckAdvice(session,
                        policy == kOwnerScheduled ? LinearStopReason::Explicit
                        : fault                   ? LinearStopReason::Fault
                                                  : LinearStopReason::ActiveAlarm,
                        LinearStopActionState::Attempted);
            KM3_CHECK_EQ(session.Snapshot().fault, fault);
            KM3_CHECK_EQ(session.Snapshot().fault_code, 0x2312u);
            KM3_CHECK_EQ(ControlWrites(can, 15), 0u);
            KM3_CHECK_EQ(ControlWrites(can, 128), 0u);
        }
}
KM3_TEST(linear_owner_stop_attempt_truth_distinguishes_guard_drain_abort_send_and_success) {
    for (unsigned failure = 0; failure < 5; ++failure) {
        LinearFake can;
        LinearSession session(can, PolicyConfig(kOwnerScheduled));
        KM3_REQUIRE(session.Open());
        if (failure == 0) {
            can.fail_send = true;
            KM3_CHECK(!session.Poll());
        }
        if (failure == 1)
            can.flood_receive = true;
        if (failure == 2)
            can.abort_stop = true;
        if (failure == 3)
            can.fail_stop_send = true;
        const auto result = session.Stop();
        const auto error = failure == 0   ? ErrorCode::EDeviceBusy
                           : failure == 1 ? ErrorCode::EDeviceBusy
                           : failure == 2 ? ErrorCode::ECommandRejected
                           : failure == 3 ? ErrorCode::EDeviceOffline
                                          : ErrorCode::Ok;
        KM3_CHECK_EQ(result.code(), error);
        CheckAdvice(session, LinearStopReason::Explicit,
                    failure < 2 ? LinearStopActionState::NotAttempted
                                : LinearStopActionState::Attempted,
                    error);
        KM3_CHECK_EQ(StopWrites(can), failure < 2 ? 0u : 1u);
        KM3_CHECK_EQ(session.Snapshot().quarantined, failure == 0 || failure == 3);
        KM3_CHECK_EQ(ControlWrites(can, 15), 0u);
        KM3_CHECK_EQ(ControlWrites(can, 128), 0u);
    }
}
KM3_TEST(linear_owner_policy_does_not_remove_explicit_enable_failure_cleanup_or_reset_guard) {
    for (const auto policy : {LinearPollActionPolicy::LegacyBench, kOwnerScheduled}) {
        LinearFake can;
        LinearSession session(can, PolicyConfig(policy));
        KM3_REQUIRE(session.Open());
        bool failed_enable = false;
        can.after_receive = [&](const CanFrame& frame, LinearFake& bus) {
            if (!failed_enable && frame.data[0] == 0x60 && frame.data[1] == 0x40 &&
                frame.data[2] == 0x60 && bus.Get("controlword") == 15) {
                failed_enable = true;
                AlarmOrFault(bus, true);
            }
        };
        // Native Enable is an explicit authorized action. Production B must
        // approve stop policy BEFORE this call because failure may CleanupStop.
        KM3_CHECK(!session.Enable());
        KM3_CHECK(failed_enable);
        KM3_CHECK_EQ(ControlWrites(can, 6), 1u);
        KM3_CHECK_EQ(ControlWrites(can, 7), 1u);
        KM3_CHECK_EQ(ControlWrites(can, 15), 1u);
        KM3_CHECK_EQ(StopWrites(can), 1u);
        KM3_CHECK_EQ(ControlWrites(can, 128), 0u);
        CheckAdvice(session, LinearStopReason::None, LinearStopActionState::None);
        for (const auto& frame : can.sent) KM3_CHECK_EQ(frame.id, 0x601u);
    }
}
KM3_TEST_MAIN()
