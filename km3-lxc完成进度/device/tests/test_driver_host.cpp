#include "km3/candidate_stop_evidence.hpp"
#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>
#include <nlohmann/json.hpp>
#include "km3/clock.hpp"
#include "km3/driver_host.hpp"
#include "km3/drivers/offline_catalog.hpp"
#include "km3/hal/mock_devices.hpp"
#include "mock_thruster_registration.hpp"
#include "mock_climber_registration.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::driver;
namespace {
BootId Boot(){BootId id{};id.bytes[0]=1;return id;}
DeviceConfig Fixture() {
    DeviceConfig c;c.driver_queue_capacity=2;c.driver_max_pending=2;
    BusEndpoint bus;bus.logical="fixture.bus";bus.device="software:fixture";bus.protocol="software";c.mock_buses.push_back(bus);
    for(unsigned i=1;i<=2;++i){DriverInstance x;x.instance_id=i;x.runtime_id=i==1?"thruster.left":"climb.main";x.inventory_id="fixture."+x.runtime_id;
        x.model=i==1?"mock_thruster":"mock_climber";x.bus=bus.logical;x.address=i;x.limits={80,1};x.limits_present=true;
        x.stop_policy_approved=true;x.max_age_ms=1000;x.completion_basis=CompletionBasis::FeedbackReached;c.instances.push_back(x);}
    return c;
}
DriverModelRegistration models[]{drivers::mock_thruster::Registration(),drivers::mock_climber::Registration()};
DriverModelRegistry Registry(){return {models,2};}
DriverCommand Command(InstanceId instance=1){DriverCommand c{};c.instance_id=instance;c.deadline_mono_us=MonotonicUs()+1000000;
    c.operation=instance==1?Operation::SetThrusterPercent:Operation::Climb;c.payload.kind=instance==1?PayloadKind::Percent:PayloadKind::Climb;
    c.payload.value=instance==1?20:0.5F;return c;}
std::vector<ResultEvent> Drain(DriverHost& host){std::vector<ResultEvent> events;for(unsigned n=0;n<2048;++n){auto event=host.PollResult();if(!event.ok())break;events.push_back(event.value());}return events;}
unsigned TerminalCount(const std::vector<ResultEvent>& events,CommandTicket ticket){unsigned n=0;for(const auto& e:events)if(e.ticket==ticket&&(e.phase==Phase::Confirmed||e.phase==Phase::Failed||e.phase==Phase::Unknown))++n;return n;}
}
namespace {
unsigned received_callbacks = 0;
Result<IDriver*> BorrowedFixtureCreate(const driver::DriverInstanceConfig&,DriverFactoryContext& context) {
    static const Operation operations[]{Operation::SetThrusterPercent};
    if (!context.can) return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    return Result<IDriver*>::Ok(new SoftwareDriver(context,operations,1)); // 纯内存fixture，借用mock HAL，不发送。
}
void FixtureDestroy(IDriver* value) noexcept { delete value; }
std::vector<CanFilter> FixtureFilters(const IDriver& driver) {
    DriverSnapshot sample{};
    for (InstanceId id : {InstanceId{1},InstanceId{2}}) if (driver.ReadSnapshot(id,sample).ok()) return {{static_cast<std::uint32_t>(0x120+id),0x7ff}};
    return {};
}
void ReceiveFixture(IDriver&,const CanFrame&) { ++received_callbacks; }
class CountingFactory final : public HostTransportFactory {
public:
    unsigned can_creates=0,serial_creates=0;MockCanDevice* observer=nullptr;
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint& endpoint) override {
        ++can_creates;auto result=std::make_unique<MockCanDevice>(endpoint.logical,CanBackend::SocketCan);observer=result.get();observer->ApplyFiltersOnInject(true);
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::move(result));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override {
        ++serial_creates;return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EDeviceOffline);
    }
};
}
KM3_TEST(one_mock_hal_owner_per_bound_endpoint_unions_filters_and_dispatches_rx) {
    auto config=Fixture();config.mock_buses.clear();BusEndpoint endpoint;endpoint.logical="fixture.can";endpoint.device="fixture-can";endpoint.baudrate=500000;endpoint.protocol="raw";config.can.push_back(endpoint);
    for(auto& instance:config.instances){instance.bus=endpoint.logical;instance.model="fixture_can";}
    static const Operation operations[]{Operation::SetThrusterPercent};
    DriverModelRegistration registration{{kDriverApiVersion,"fixture_can",BorrowedFixtureCreate,FixtureDestroy},false,"fixture",operations,1,FixtureFilters,ReceiveFixture};
    CountingFactory factory;DriverHost host;KM3_REQUIRE(host.Start(config,{&registration,1},Boot(),&factory).ok());
    KM3_CHECK_EQ(factory.can_creates,1U);KM3_CHECK_EQ(factory.serial_creates,0U);KM3_CHECK_EQ(host.Stats().endpoint_open_count,std::uint64_t{1});
    received_callbacks=0;CanFrame frame;frame.id=0x121;factory.observer->InjectRx(frame);frame.id=0x122;factory.observer->InjectRx(frame);frame.id=0x123;factory.observer->InjectRx(frame);
    host.Tick(MonotonicUs());KM3_CHECK_EQ(host.Stats().can_received,std::uint64_t{2});KM3_CHECK_EQ(received_callbacks,2U);
    KM3_CHECK(factory.observer->SentFrames().empty());KM3_CHECK(host.Close().ok());
}
KM3_TEST(wildcard_and_finite_receivers_share_a_universal_hal_filter) {
    for (bool absent_callback : {false, true}) {
        auto config=Fixture(); config.mock_buses.clear();
        BusEndpoint endpoint; endpoint.logical="fixture.can"; endpoint.device="fixture-can";
        endpoint.baudrate=500000; endpoint.protocol="raw"; config.can.push_back(endpoint);
        config.instances[0].model="fixture_all"; config.instances[1].model="fixture_finite";
        for(auto& instance:config.instances) instance.bus=endpoint.logical;
        static const Operation operations[]{Operation::SetThrusterPercent};
        static unsigned all_received=0, finite_received=0;
        auto wildcard=[](const IDriver&)->std::vector<CanFilter>{return {};};
        auto receive_all=[](IDriver&, const CanFrame&){++all_received;};
        auto receive_finite=[](IDriver&, const CanFrame&){++finite_received;};
        DriverModelRegistration registrations[]{
            {{kDriverApiVersion,"fixture_all",BorrowedFixtureCreate,FixtureDestroy},false,"fixture",operations,1,absent_callback?nullptr:+wildcard,receive_all},
            {{kDriverApiVersion,"fixture_finite",BorrowedFixtureCreate,FixtureDestroy},false,"fixture",operations,1,FixtureFilters,receive_finite}};
        all_received=finite_received=0;
        CountingFactory factory; DriverHost host;
        KM3_REQUIRE(host.Start(config,{registrations,2},Boot(),&factory).ok());
        CanFrame frame{}; frame.id=0x122; factory.observer->InjectRx(frame);
        frame.id=0x456; factory.observer->InjectRx(frame);
        host.Tick(MonotonicUs());
        KM3_CHECK_EQ(all_received,2U); KM3_CHECK_EQ(finite_received,1U);
        KM3_CHECK_EQ(host.Stats().can_received,std::uint64_t{2});
        KM3_CHECK(factory.observer->SentFrames().empty()); KM3_CHECK(host.Close().ok());
    }
}
KM3_TEST(unbound_physical_endpoints_are_never_created_or_opened) {
    auto c=Fixture();BusEndpoint unused;unused.logical="unused.serial";unused.device="/nonexistent/forbidden-serial";c.rs485.push_back(unused);
    DriverHost host;KM3_REQUIRE(host.Start(c,Registry(),Boot()).ok());
    KM3_CHECK_EQ(host.Stats().endpoint_open_count,std::uint64_t{0});KM3_CHECK_EQ(host.Stats().endpoint_owner_count,std::uint64_t{1});
    KM3_CHECK_EQ(host.Capabilities().size(),std::size_t{2});for(const auto& cap:host.Capabilities())KM3_CHECK_EQ(cap.source,std::string("mock"));
    KM3_CHECK(host.FindInstance("thruster.left").value()==1);KM3_CHECK(host.FindInstance("absent").code()==ErrorCode::ENotFound);
    DriverSnapshot sample{};KM3_REQUIRE(host.ReadSnapshot(1,sample).ok());KM3_CHECK(sample.validity==Validity::Missing);
    KM3_CHECK(host.ReadSnapshot(9,sample).code()==ErrorCode::ENotFound);KM3_CHECK(host.Close().ok());
}
KM3_TEST(software_feedback_sampling_unblocks_first_command_without_faking_write_ack_measurement) {
    DriverHost host;auto config=Fixture();KM3_REQUIRE(host.Start(config,Registry(),Boot()).ok());
    DriverSnapshot sample{};KM3_REQUIRE(host.ReadSnapshot(1,sample).ok());KM3_CHECK(sample.validity==Validity::Missing);
    const auto requested_tick=MonotonicUs()+1;host.Tick(requested_tick);
    KM3_REQUIRE(host.ReadSnapshot(1,sample).ok());
    // Tick clamps its time to the current clock, so the pre-call time is not an observation.
    const auto now=std::max(requested_tick,MonotonicUs());
    KM3_CHECK(sample.sample_mono_us>=requested_tick && sample.received_mono_us<=now);
    KM3_CHECK(sample.sample_mono_us>=requested_tick);KM3_CHECK(sample.sample_mono_us<=now);
    KM3_CHECK(IsSnapshotFresh(sample,now));
    KM3_CHECK((sample.measured_fields&FieldMask(ValueField::Percent))!=0);KM3_CHECK_EQ(sample.measured.percent,0.0F);
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(queue_full_does_not_block_stop_or_lose_cancelled_ticket_results) {
    DriverHost host;KM3_REQUIRE(host.Start(Fixture(),Registry(),Boot()).ok());
    auto first=host.Submit(Command());auto second=host.Submit(Command());KM3_REQUIRE(first.ok());KM3_REQUIRE(second.ok());
    KM3_CHECK(host.Submit(Command()).code()==ErrorCode::EDeviceBusy);
    auto stop=host.RequestStop({1,StopReason::Emergency,MonotonicUs()+1000000});KM3_REQUIRE(stop.ok());
    auto duplicate=host.RequestStop({1,StopReason::Emergency,MonotonicUs()+1000000});KM3_REQUIRE(duplicate.ok());KM3_CHECK_EQ(stop.value(),duplicate.value());
    KM3_CHECK(host.Submit(Command()).code()==ErrorCode::ECommandRejected);
    auto events=Drain(host);KM3_CHECK_EQ(TerminalCount(events,first.value()),1U);KM3_CHECK_EQ(TerminalCount(events,second.value()),1U);
    KM3_CHECK_EQ(TerminalCount(events,stop.value()),1U);KM3_CHECK_EQ(host.Stats().dispatched,std::uint64_t{0});
    KM3_CHECK_EQ(host.Stats().cancelled,std::uint64_t{2});
    for(const auto& event:events){KM3_CHECK(ValidateResultEvent(event).ok());if(event.ticket!=stop.value()&&event.phase==Phase::Failed)KM3_CHECK(event.error==ErrorCode::ECommandRejected);}
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(results_are_reserved_until_polled_and_unknown_is_not_success) {
    auto c=Fixture();c.instances[0].completion_basis=CompletionBasis::Unconfirmed;
    DriverHost host;KM3_REQUIRE(host.Start(c,Registry(),Boot()).ok());
    auto command=Command();command.deadline_mono_us=MonotonicUs()+10000;auto accepted=host.Submit(command);KM3_REQUIRE(accepted.ok());
    host.Tick(MonotonicUs());KM3_CHECK_EQ(host.Stats().dispatched,std::uint64_t{1});
    host.Tick(command.deadline_mono_us);auto events=Drain(host);bool unknown=false;
    for(const auto& event:events){if(event.phase==Phase::Unknown){unknown=true;KM3_CHECK(event.error==ErrorCode::ECommandTimeout);KM3_CHECK(event.completion_basis==CompletionBasis::Unconfirmed);}KM3_CHECK(event.phase!=Phase::Confirmed);}
    KM3_CHECK(unknown);KM3_CHECK_EQ(TerminalCount(events,accepted.value()),1U);
    // 用同一人为时钟创建后续命令，不将真实时钟倒退给host。
    command.deadline_mono_us+=100000;auto a=host.Submit(command);auto b=host.Submit(command);KM3_REQUIRE(a.ok());KM3_REQUIRE(b.ok());
    host.Tick(command.deadline_mono_us);KM3_CHECK(host.Submit(command).code()==ErrorCode::ECommandTimeout);
    KM3_CHECK(host.Close().code()==ErrorCode::EDeviceBusy);auto remaining=Drain(host);KM3_CHECK_EQ(TerminalCount(remaining,a.value()),1U);KM3_CHECK_EQ(TerminalCount(remaining,b.value()),1U);
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(write_ack_does_not_invent_measured_feedback_and_stop_policy_is_explicit) {
    auto c=Fixture();c.instances[0].completion_basis=CompletionBasis::WriteAck;c.instances[0].stop_policy_approved=false;
    DriverHost host;KM3_REQUIRE(host.Start(c,Registry(),Boot()).ok());auto ticket=host.Submit(Command());KM3_REQUIRE(ticket.ok());host.Tick(MonotonicUs());
    DriverSnapshot sample{};KM3_REQUIRE(host.ReadSnapshot(1,sample).ok());KM3_CHECK(sample.target_fields!=0);KM3_CHECK_EQ(sample.measured_fields,0U);
    auto result=Drain(host);bool write_ack=false;for(const auto& e:result)if(e.phase==Phase::Confirmed){write_ack=true;KM3_CHECK(e.completion_basis==CompletionBasis::WriteAck);}KM3_CHECK(write_ack);
    KM3_CHECK(host.RequestStop({1,StopReason::Emergency,MonotonicUs()+1000}).code()==ErrorCode::ECommandRejected);
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(all_accepted_commands_have_one_terminal_and_unique_process_ticket) {
    DriverHost host;KM3_REQUIRE(host.Start(Fixture(),Registry(),Boot()).ok());std::vector<CommandTicket> tickets;
    for(unsigned i=0;i<100;++i){auto ticket=host.Submit(Command(i%2+1));KM3_REQUIRE(ticket.ok());tickets.push_back(ticket.value());host.Tick(MonotonicUs());auto events=Drain(host);KM3_CHECK_EQ(TerminalCount(events,ticket.value()),1U);}
    std::sort(tickets.begin(),tickets.end());KM3_CHECK(std::adjacent_find(tickets.begin(),tickets.end())==tickets.end());KM3_CHECK_EQ(host.Stats().dispatched,std::uint64_t{100});KM3_CHECK(host.Close().ok());
}
KM3_TEST(bad_registry_or_physical_binding_is_rejected_before_any_factory_action) {
    auto c=Fixture();c.instances[0].model="not_registered";DriverHost host;KM3_CHECK(!host.Start(c,Registry(),Boot()).ok());
    c=Fixture();c.instances[0].limits.max_percent=std::numeric_limits<float>::quiet_NaN();KM3_CHECK(!host.Start(c,Registry(),Boot()).ok());
    c=Fixture();c.instances[1].address=c.instances[0].address;KM3_CHECK(!host.Start(c,Registry(),Boot()).ok());
    c=Fixture();c.mock_buses[0].device="/nonexistent/forbidden";KM3_CHECK(!host.Start(c,Registry(),Boot()).ok());
    c=Fixture();KM3_CHECK(!host.Start(c,{models,2},{}).ok());
}
KM3_TEST(builtin_registry_retains_mocks_and_ported_models_fail_closed) {
    const auto runtime = BuiltinDriverRegistry();
    const auto offline = BuiltinOfflineDriverRegistry();
    const char* mocks[]{"mock_thruster", "mock_climber", "mock_c6_probe"};
    const char* references[]{"ts5009_36b", "zs_di0_r_10a_10_r_485", "jc102_rs485",
        "sht30_rs485", "nvvv_rs485", "ks114_v100", "hydraulic_reference", "wtgahrs02a_reference"};
    auto find = [](DriverModelRegistry registry, const char* name) -> const DriverModelRegistration* {
        const DriverModelRegistration* found = nullptr;
        for (std::size_t i = 0; i < registry.count; ++i) {
            if (std::string(registry.entries[i].factory.model) == name) {
                KM3_CHECK(found == nullptr); found = &registry.entries[i];
            }
        }
        return found;
    };
    // Every model is unique across both generated catalogs. Offline references
    // cannot invalidate the runtime's existing nonempty Operation contract.
    std::vector<std::string> names;
    for (auto registry : {runtime, offline}) {
        for (std::size_t i = 0; i < registry.count; ++i) {
            const auto& entry = registry.entries[i];
            KM3_REQUIRE(entry.factory.model != nullptr);
            names.emplace_back(entry.factory.model);
        }
    }
    std::sort(names.begin(), names.end());
    KM3_CHECK(std::adjacent_find(names.begin(), names.end()) == names.end());
    for (const auto* name : mocks) KM3_CHECK(find(runtime, name) != nullptr);
    KM3_REQUIRE(find(runtime, "l7p") != nullptr);
    // The eight software references remain offline; approved lift metadata is active.
    KM3_CHECK_EQ(offline.count, std::size_t{8});
    for (const auto* name : {"pmp4010", "p65max_s", "l7p"}) {
        const auto* entry = find(runtime, name); KM3_REQUIRE(entry != nullptr);
        KM3_CHECK(!entry->software_only);
        KM3_CHECK(find(offline, name) == nullptr);
    }
    for (const auto* name : references) {
        KM3_CHECK(find(runtime, name) == nullptr);
        const auto* entry = find(offline, name); KM3_REQUIRE(entry != nullptr);
        KM3_CHECK_EQ(entry->operation_count, std::size_t{0});
    }
    DriverHost baseline_host;
    KM3_REQUIRE(baseline_host.Start(Fixture(), runtime, Boot()).ok());
    KM3_CHECK_EQ(baseline_host.Capabilities().size(), std::size_t{2});
    const auto sampled_at = MonotonicUs() + 1;
    baseline_host.Tick(sampled_at);
    for (InstanceId id : {InstanceId{1}, InstanceId{2}}) {
        DriverSnapshot sample{};
        KM3_REQUIRE(baseline_host.ReadSnapshot(id, sample).ok());
        // Tick may clamp the requested time forward; observe each sample after reading it.
        const auto observed_at = std::max(sampled_at, MonotonicUs());
        KM3_CHECK(sample.sample_mono_us >= sampled_at);
        KM3_CHECK(sample.sample_mono_us <= observed_at);
        KM3_CHECK(sample.validity == Validity::Valid);
        KM3_CHECK(IsSnapshotFresh(sample, observed_at));
        KM3_CHECK(sample.measured_fields != 0);
    }
    KM3_CHECK(baseline_host.Close().ok());
    auto config = Fixture(); std::uint64_t now = MonotonicUs();
    DriverFactoryContext context{&config.instances[0], Boot(), nullptr, nullptr, &now};
    MockCanDevice can("fixture", CanBackend::SocketCan);
    MockRs485Device serial("fixture", Rs485Backend::UsbSerial, SerialConfig{});
    auto rejects_factory = [&](const DriverModelRegistration& entry) {
        KM3_CHECK(entry.software_only);
        DriverInstanceConfig request{1, "fixture", entry.factory.model, "fixture.bus", 1};
        KM3_CHECK(entry.factory.create(request, context).code() == ErrorCode::EInvalidConfig);
        context.can = &can; context.rs485 = &serial;
        KM3_CHECK(entry.factory.create(request, context).code() == ErrorCode::EInvalidConfig);
        context.can = nullptr; context.rs485 = nullptr;
        auto host_config = Fixture(); host_config.instances.resize(1);
        host_config.instances[0].model = entry.factory.model;
        DriverHost host;
        KM3_CHECK(host.Start(host_config, runtime, Boot()).code() == ErrorCode::EInvalidConfig);
    };
    // l7p 是真实物理驱动（software_only=false），与 pmp4010/p65max_s 同组，不进软件工厂拒绝清单。
    for (const auto* name : references) rejects_factory(*find(offline, name));
    KM3_CHECK(can.SentFrames().empty());
}

KM3_TEST(software_stop_has_a_separate_slot_even_with_unpolled_normal_events) {
    auto c=Fixture();std::uint64_t now=MonotonicUs();DriverFactoryContext context{&c.instances[0],Boot(),nullptr,nullptr,&now};
    const Operation ops[]{Operation::SetThrusterPercent};SoftwareDriver driver(context,ops,1);
    auto normal=driver.Submit(Command());KM3_REQUIRE(normal.ok());
    auto stop=driver.RequestStop({1,StopReason::Emergency,now+100000});KM3_REQUIRE(stop.ok());
    unsigned normal_end=0,stop_end=0;
    for(unsigned n=0;n<10;++n){auto result=driver.PollResult();if(!result.ok())break;if(result.value().phase==Phase::Confirmed){if(result.value().ticket==normal.value())++normal_end;if(result.value().ticket==stop.value())++stop_end;}}
    KM3_CHECK_EQ(normal_end,1U);KM3_CHECK_EQ(stop_end,1U);
}
KM3_TEST(expired_stop_confirmation_is_unknown_and_restart_never_reuses_process_tickets) {
    DriverHost host;auto config=Fixture();KM3_REQUIRE(host.Start(config,Registry(),Boot()).ok());
    auto stop=host.RequestStop({1,StopReason::Emergency,1});KM3_REQUIRE(stop.ok());
    auto events=Drain(host);bool unknown=false;for(const auto& event:events){KM3_CHECK(event.phase!=Phase::Confirmed);if(event.phase==Phase::Unknown)unknown=true;}KM3_CHECK(unknown);
    KM3_CHECK(host.Close().ok());KM3_REQUIRE(host.Start(config,Registry(),Boot()).ok());
    auto next=host.Submit(Command());KM3_REQUIRE(next.ok());KM3_CHECK(next.value()>stop.value());
    host.Tick(MonotonicUs());Drain(host);KM3_CHECK(host.Close().ok());
}
KM3_TEST(private_command_stop_resumes_only_after_confirmation_and_never_clears_frozen_estop) {
    KM3_CHECK(!ValidateStopRequest({1,static_cast<StopReason>(3),MonotonicUs()+500000}).ok());
    auto config=Fixture();for(auto& instance:config.instances)instance.completion_basis=CompletionBasis::WriteAck;
    DriverHost host;KM3_REQUIRE(host.Start(config,Registry(),Boot()).ok());
    const auto requested=host.RequestCommandStop(2,MonotonicUs()+500000);KM3_REQUIRE(requested.ok());
    host.Tick(MonotonicUs());const auto events=Drain(host);
    KM3_CHECK_EQ(TerminalCount(events,requested.value()),1U);
    KM3_CHECK(host.Submit(Command(2)).ok());host.Tick(MonotonicUs());(void)Drain(host);
    const auto emergency=host.RequestStop({2,StopReason::Emergency,MonotonicUs()+500000});KM3_REQUIRE(emergency.ok());
    host.Tick(MonotonicUs());(void)Drain(host);
    KM3_REQUIRE(host.RequestCommandStop(2,MonotonicUs()+500000).ok());
    host.Tick(MonotonicUs());(void)Drain(host);
    KM3_CHECK(!host.Submit(Command(2)).ok());
    KM3_CHECK(host.Submit(Command(1)).ok());host.Tick(MonotonicUs());(void)Drain(host);
    (void)host.Close();
}

namespace {
const Operation lift_ops[]{Operation::SetLiftPositionMm,Operation::StopLift};
const Operation relay_ops[]{Operation::SetRelayChannel};
Result<IDriver*> TypedFixtureCreate(const DriverInstanceConfig&,DriverFactoryContext& context) {
    const bool lift=context.config->model=="fixture_lift";
    return Result<IDriver*>::Ok(new SoftwareDriver(context,lift?lift_ops:relay_ops,lift?2U:1U));
}
DriverModelRegistry TypedRegistry() {
    static DriverModelRegistration registrations[]{
        {{kDriverApiVersion,"fixture_lift",TypedFixtureCreate,FixtureDestroy},true,"lift",lift_ops,2},
        {{kDriverApiVersion,"fixture_relay",TypedFixtureCreate,FixtureDestroy},true,"relay",relay_ops,1}};
    return {registrations,2};
}
DeviceConfig TypedConfig() {
    auto config=Fixture();config.instances[0].model="fixture_lift";
    config.instances[0].lift_options.present=true;config.instances[0].lift_options.reduction_ratio=10;
    config.instances[0].lift_options.direction=1;config.instances[0].lift_options.mm={true,-20,100,0.1};
    config.instances[1].model="fixture_relay";config.instances[1].relay_options.present=true;
    config.instances[1].relay_options.channels={17,23};config.instances[1].relay_options.brush_channel=23;
    return config;
}
}
KM3_TEST(v2_registry_metadata_matches_typed_options_before_creating_hal) {
    for(unsigned failure=0;failure<6;++failure) {
        auto config=TypedConfig();DriverHost host;
        if(failure==0)config.instances[0].lift_options.present=false;
        if(failure==1)config.instances[0].lift_options.deg={true,0,360,1};
        if(failure==2)config.instances[0].lift_options.mm.present=false;
        if(failure==3)config.instances[1].relay_options.present=false;
        if(failure==4)config.instances[1].relay_options.brush_channel=18;
        if(failure==5)config.instances[0].model="fixture_relay";
        KM3_CHECK(host.Start(config,TypedRegistry(),Boot()).code()==ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(host.Stats().endpoint_owner_count,std::uint64_t{0});
        KM3_CHECK_EQ(host.Stats().endpoint_open_count,std::uint64_t{0});
    }
    auto config=TypedConfig();DriverHost host;KM3_REQUIRE(host.Start(config,TypedRegistry(),Boot()).ok());
    const auto& caps=host.Capabilities();KM3_CHECK_EQ(caps[0].position_units.size(),std::size_t{1});
    KM3_CHECK_EQ(caps[0].position_units[0],std::string("mm"));KM3_CHECK_EQ(caps[1].deprecated_brush_channel,23);
    DriverCommand lift{};lift.instance_id=1;lift.deadline_mono_us=MonotonicUs()+1000000;
    lift.operation=Operation::SetLiftPositionDeg;lift.payload.kind=PayloadKind::Position;lift.payload.value=20;
    KM3_CHECK(host.Submit(lift).code()==ErrorCode::ECommandRejected);
    lift.operation=Operation::SetLiftPositionMm;lift.payload.value=101;
    KM3_CHECK(host.Submit(lift).code()==ErrorCode::ECommandRejected);
    DriverCommand relay{};relay.instance_id=2;relay.deadline_mono_us=lift.deadline_mono_us;
    relay.operation=Operation::SetRelayChannel;relay.payload.kind=PayloadKind::Channel;relay.payload.channel=18;relay.payload.enabled=true;
    KM3_CHECK(host.Submit(relay).code()==ErrorCode::ECommandRejected);
    relay.payload.channel=17;KM3_REQUIRE(host.Submit(relay).ok());host.Tick(MonotonicUs());Drain(host);
    KM3_CHECK(!host.EmergencyClearReady(MonotonicUs())); // New stop-feedback semantics remain fail-closed.
    KM3_CHECK(host.Close().ok());
}

KM3_TEST(v2_stop_lift_uses_dedicated_mailbox_with_full_queue_and_unique_terminal_results) {
    auto config=TypedConfig();DriverHost host;KM3_REQUIRE(host.Start(config,TypedRegistry(),Boot()).ok());
    DriverCommand move{};move.instance_id=1;move.deadline_mono_us=MonotonicUs()+1000000;
    move.operation=Operation::SetLiftPositionMm;move.payload.kind=PayloadKind::Position;move.payload.value=5;
    const auto first=host.Submit(move),second=host.Submit(move);KM3_REQUIRE(first.ok() && second.ok());
    KM3_CHECK(host.Submit(move).code()==ErrorCode::EDeviceBusy);
    DriverCommand stop{};stop.instance_id=1;stop.deadline_mono_us=move.deadline_mono_us;stop.operation=Operation::StopLift;
    const auto stopped=host.Submit(stop);KM3_REQUIRE(stopped.ok());
    const auto duplicate=host.Submit(stop);KM3_REQUIRE(duplicate.ok());KM3_CHECK_EQ(stopped.value(),duplicate.value());
    const auto events=Drain(host);KM3_CHECK_EQ(TerminalCount(events,first.value()),1U);
    KM3_CHECK_EQ(TerminalCount(events,second.value()),1U);KM3_CHECK_EQ(TerminalCount(events,stopped.value()),1U);
    KM3_CHECK_EQ(host.Stats().dispatched,std::uint64_t{0}); // Dedicated stop bypassed both ordinary slots.
    auto invalid=stop;invalid.payload.kind=PayloadKind::Position;
    KM3_CHECK(host.Submit(invalid).code()==ErrorCode::EInvalidRequest);
    const auto before=host.Stats().stop_requests;stop.deadline_mono_us=1;
    KM3_CHECK(host.Submit(stop).code()==ErrorCode::ECommandTimeout);KM3_CHECK_EQ(host.Stats().stop_requests,before);
    const auto expired=host.RequestStop({1,StopReason::Emergency,1});KM3_REQUIRE(expired.ok());
    const auto expired_events=Drain(host);KM3_CHECK_EQ(TerminalCount(expired_events,expired.value()),1U);
    for(const auto& e:expired_events)if(e.ticket==expired.value() && e.phase==Phase::Unknown)
        KM3_CHECK(e.error==ErrorCode::ECommandTimeout && e.completion_basis==CompletionBasis::Unconfirmed);
    KM3_CHECK(host.Close().ok());
    config.instances[0].stop_policy_approved=false;DriverHost unapproved;
    KM3_REQUIRE(unapproved.Start(config,TypedRegistry(),Boot()).ok());stop.deadline_mono_us=MonotonicUs()+1000000;
    KM3_CHECK(unapproved.Submit(stop).code()==ErrorCode::ECommandRejected);KM3_CHECK_EQ(unapproved.Stats().accepted,std::uint64_t{0});
    KM3_CHECK(unapproved.Close().ok());
}
KM3_TEST(v2_host_rejects_old_registration_before_any_owner_or_hal_is_created) {
    auto config=TypedConfig();const auto registry=TypedRegistry();
    DriverModelRegistration stale[]{registry.entries[0],registry.entries[1]};stale[1].factory.api_version=1;
    DriverHost host;KM3_CHECK(host.Start(config,{stale,2},Boot()).code()==ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(host.Stats().endpoint_owner_count,std::uint64_t{0});KM3_CHECK_EQ(host.Stats().endpoint_open_count,std::uint64_t{0});
}

KM3_TEST(v2_dual_unit_model_exposes_only_configured_unit_before_driver_dispatch) {
    auto config=TypedConfig();const auto original=TypedRegistry();
    static const Operation dual_ops[]{Operation::SetLiftPositionMm,Operation::SetLiftPositionDeg,Operation::StopLift};
    DriverModelRegistration registrations[]{original.entries[0],original.entries[1]};
    registrations[0].operations=dual_ops;registrations[0].operation_count=3;
    DriverHost host;KM3_REQUIRE(host.Start(config,{registrations,2},Boot()).ok());
    const auto& cap=host.Capabilities()[0];
    KM3_CHECK(std::find(cap.operations.begin(),cap.operations.end(),Operation::SetLiftPositionMm)!=cap.operations.end());
    KM3_CHECK(std::find(cap.operations.begin(),cap.operations.end(),Operation::SetLiftPositionDeg)==cap.operations.end());
    KM3_CHECK_EQ(cap.position_units.size(),std::size_t{1});KM3_CHECK_EQ(cap.position_units[0],std::string("mm"));
    DriverCommand command{};command.instance_id=1;command.deadline_mono_us=MonotonicUs()+1000000;
    command.operation=Operation::SetLiftPositionDeg;command.payload.kind=PayloadKind::Position;command.payload.value=1;
    KM3_CHECK(host.Submit(command).code()==ErrorCode::ECommandRejected);host.Tick(MonotonicUs());
    KM3_CHECK_EQ(host.Stats().accepted,std::uint64_t{0});KM3_CHECK_EQ(host.Stats().dispatched,std::uint64_t{0});
    KM3_CHECK(host.Close().ok());
}

KM3_TEST(v2_software_stop_lift_does_not_wait_for_unconsumed_ordinary_results) {
    auto config=TypedConfig();std::uint64_t now=MonotonicUs();
    DriverFactoryContext context{&config.instances[0],Boot(),nullptr,nullptr,&now};
    SoftwareDriver driver(context,lift_ops,2);
    DriverCommand move{};move.instance_id=1;move.deadline_mono_us=now+1000000;
    move.operation=Operation::SetLiftPositionMm;move.payload.kind=PayloadKind::Position;move.payload.value=12;
    const auto ordinary=driver.Submit(move);KM3_REQUIRE(ordinary.ok());
    DriverCommand stop{};stop.instance_id=1;stop.deadline_mono_us=move.deadline_mono_us;stop.operation=Operation::StopLift;
    const auto stopped=driver.Submit(stop);KM3_REQUIRE(stopped.ok());
    const auto duplicate=driver.Submit(stop);KM3_REQUIRE(duplicate.ok());KM3_CHECK_EQ(stopped.value(),duplicate.value());
    unsigned stop_terminals=0,ordinary_terminals=0;
    for(unsigned n=0;n<10;++n) {
        const auto event=driver.PollResult();if(!event.ok())break;
        if(event.value().phase==Phase::Confirmed) {
            if(event.value().ticket==stopped.value())++stop_terminals;
            if(event.value().ticket==ordinary.value())++ordinary_terminals;
        }
    }
    KM3_CHECK_EQ(stop_terminals,1U);KM3_CHECK_EQ(ordinary_terminals,1U);
    DriverSnapshot snapshot{};KM3_REQUIRE(driver.ReadSnapshot(1,snapshot).ok());
    KM3_CHECK(ValidateSnapshot(snapshot).ok());KM3_CHECK_EQ(snapshot.target.position_mm,12.0F);
}
namespace {
DriverModelRegistry ClearBlockerRegistry() {
    static DriverModelRegistration registrations[]{models[0], models[1], TypedRegistry().entries[0], TypedRegistry().entries[1]};
    return {registrations,4};
}
DeviceConfig WithClearBlockers(unsigned mask) {
    auto config=Fixture();
    for (unsigned bit : {1U,2U}) if (mask & bit) {
        auto extra=TypedConfig().instances[bit==1?0:1];
        extra.instance_id=static_cast<InstanceId>(config.instances.size()+1);
        extra.address=extra.instance_id;
        extra.runtime_id=bit==1?"lift.extra":"relay.extra";
        extra.inventory_id=extra.runtime_id;
        config.instances.push_back(extra);
    }
    return config;
}
void StopAndProveFreshFeedback(DriverHost& host,const DeviceConfig& config) {
    for (const auto& instance : config.instances) {
        const auto stop=host.RequestStop({instance.instance_id,StopReason::Emergency,MonotonicUs()+1000000});
        KM3_REQUIRE(stop.ok());
        host.Tick(MonotonicUs());
        const auto events=Drain(host);
        KM3_CHECK_EQ(TerminalCount(events,stop.value()),1U);
        bool confirmed=false;
        for(const auto& event:events) if(event.ticket==stop.value() && event.phase==Phase::Confirmed) {
            confirmed=true;KM3_CHECK(event.completion_basis==CompletionBasis::FeedbackReached);
        }
        KM3_CHECK(confirmed);
    }
    host.Tick(MonotonicUs()+1);
    for(const auto& instance:config.instances) {
        DriverSnapshot sample{};KM3_REQUIRE(host.ReadSnapshot(instance.instance_id,sample).ok());
        KM3_CHECK(ValidateSnapshot(sample).ok());KM3_CHECK(IsSnapshotFresh(sample,MonotonicUs()+1));
        KM3_CHECK(sample.measured_fields!=0);
        if(instance.model=="mock_thruster")KM3_CHECK(IsStoppedSnapshot(sample,MonotonicUs()+1,FieldMask(ValueField::Percent)));
        if(instance.model=="mock_climber")KM3_CHECK(IsStoppedSnapshot(sample,MonotonicUs()+1,FieldMask(ValueField::SpeedMps)));
    }
}
}
KM3_TEST(clear_blockers_append_lift_or_relay_to_stopped_legacy_instances_and_remove_cleanly) {
    DriverHost host;KM3_CHECK(host.EmergencyClearBlockers().empty());
    for(unsigned mask:{0U,1U,2U,3U,0U}) {
        const auto config=WithClearBlockers(mask);
        KM3_REQUIRE(host.Start(config,ClearBlockerRegistry(),Boot()).ok());
        const auto& blockers=host.EmergencyClearBlockers();
        KM3_CHECK_EQ(blockers.size(),static_cast<std::size_t>((mask&1U?1:0)+(mask&2U?1:0)));
        if(mask&1U)KM3_CHECK_EQ(blockers.front(),std::string("lift.extra:no_stop_predicate"));
        if(mask&2U)KM3_CHECK_EQ(blockers.back(),std::string("relay.extra:no_stop_predicate"));
        StopAndProveFreshFeedback(host,config);
        KM3_CHECK_EQ(host.EmergencyClearReady(MonotonicUs()+1),mask==0);
        KM3_CHECK_EQ(host.ClearEmergencyLatch(MonotonicUs()+1,MonotonicUs()+1000000).ok(),mask==0);
        KM3_REQUIRE(host.Close().ok());KM3_CHECK(host.EmergencyClearBlockers().empty());
    }
}
KM3_TEST(clear_blockers_use_full_registration_before_capability_filter_and_clear_failed_start) {
    // The mm operation is filtered from the capability, but remains in the full
    // registration and therefore must permanently block signed emergency clear.
    static const Operation mixed[]{Operation::SetLiftPositionMm,Operation::SetSuctionEnabled};
    auto config=Fixture();config.instances.resize(1);config.instances[0].model="fixture_filtered";
    DriverModelRegistration registration{{kDriverApiVersion,"fixture_filtered",TypedFixtureCreate,FixtureDestroy},true,"fixture",mixed,2};
    DriverHost host;KM3_REQUIRE(host.Start(config,{&registration,1},Boot()).ok());
    KM3_REQUIRE(host.Capabilities()[0].operations.size()==1);
    KM3_CHECK(host.Capabilities()[0].operations[0]==Operation::SetSuctionEnabled);
    KM3_REQUIRE(host.EmergencyClearBlockers().size()==1);
    KM3_CHECK_EQ(host.EmergencyClearBlockers()[0],std::string("thruster.left:no_stop_predicate"));
    KM3_CHECK(host.Start(config,{&registration,1},Boot()).code()==ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(host.EmergencyClearBlockers().size(),std::size_t{1});
    KM3_REQUIRE(host.Close().ok());KM3_CHECK(host.EmergencyClearBlockers().empty());
    auto failed=WithClearBlockers(1);std::rotate(failed.instances.begin(),failed.instances.end()-1,failed.instances.end());
    DriverModelRegistration registrations[]{ClearBlockerRegistry().entries[0],ClearBlockerRegistry().entries[1],ClearBlockerRegistry().entries[2]};
    registrations[1].factory.create=[](const DriverInstanceConfig&,DriverFactoryContext&)->Result<IDriver*>{return Result<IDriver*>::Err(ErrorCode::EDeviceOffline);};
    KM3_CHECK(host.Start(failed,{registrations,3},Boot()).code()==ErrorCode::EDeviceOffline);
    KM3_CHECK(host.EmergencyClearBlockers().empty());KM3_CHECK(host.Capabilities().empty());
    KM3_REQUIRE(host.Start(Fixture(),Registry(),Boot()).ok());
    StopAndProveFreshFeedback(host,Fixture());KM3_CHECK(host.EmergencyClearReady(MonotonicUs()+1));
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(initial_software_snapshot_is_missing_without_an_acquired_sample_timestamp) {
    for (const auto basis : {CompletionBasis::FeedbackReached, CompletionBasis::WriteAck,
                             CompletionBasis::Unconfirmed}) {
        auto config = Fixture().instances[0];
        config.completion_basis = basis;
        std::uint64_t now = 1000000;
        DriverFactoryContext context{&config, Boot(), nullptr, nullptr, &now};
        const Operation operations[]{Operation::SetThrusterPercent};
        SoftwareDriver simulator(context, operations, 1);
        DriverSnapshot sample{};
        KM3_REQUIRE(simulator.ReadSnapshot(config.instance_id, sample).ok());
        KM3_CHECK(ValidateSnapshot(sample).ok());
        KM3_CHECK_EQ(sample.validity, Validity::Missing);
        KM3_CHECK_EQ(sample.sample_seq, std::uint64_t{0});
        KM3_CHECK_EQ(sample.sample_mono_us, std::uint64_t{0});
        KM3_CHECK_EQ(sample.received_mono_us, std::uint64_t{0});
        KM3_CHECK_EQ(sample.timestamp_source, TimestampSource::Unknown);
        KM3_CHECK_EQ(sample.capture_uncertainty_us, 0U);
        KM3_CHECK_EQ(sample.target_fields, 0U);
        KM3_CHECK_EQ(sample.measured_fields, 0U);
        ++now;
        KM3_REQUIRE(simulator.ReadSnapshot(config.instance_id, sample).ok());
        KM3_CHECK(ValidateSnapshot(sample).ok());
        if (basis == CompletionBasis::FeedbackReached) {
            KM3_CHECK_EQ(sample.sample_seq, std::uint64_t{1});
            KM3_CHECK_EQ(sample.sample_mono_us, now);
            KM3_CHECK_EQ(sample.received_mono_us, now);
            KM3_CHECK_EQ(sample.timestamp_source, TimestampSource::HostReceive);
        } else {
            KM3_CHECK_EQ(sample.validity, Validity::Missing);
            KM3_CHECK_EQ(sample.sample_seq, std::uint64_t{0});
            KM3_CHECK_EQ(sample.sample_mono_us, std::uint64_t{0});
            KM3_CHECK_EQ(sample.received_mono_us, std::uint64_t{0});
            KM3_CHECK_EQ(sample.timestamp_source, TimestampSource::Unknown);
        }
        DriverCommand command{};
        command.instance_id = config.instance_id;
        command.operation = Operation::SetThrusterPercent;
        command.deadline_mono_us = now + 1000;
        command.payload.kind = PayloadKind::Percent;
        command.payload.value = 10;
        KM3_REQUIRE(simulator.Submit(command).ok());
        KM3_REQUIRE(simulator.ReadSnapshot(config.instance_id, sample).ok());
        KM3_CHECK(ValidateSnapshot(sample).ok());
        KM3_CHECK_EQ(sample.timestamp_source, TimestampSource::HostReceive);
        KM3_CHECK_EQ(sample.sample_mono_us, now);
        KM3_CHECK_EQ(sample.sample_seq, basis == CompletionBasis::FeedbackReached ?
                                         std::uint64_t{2} : std::uint64_t{1});
    }
}

namespace {
struct M36HalCounts { unsigned factories=0, opens=0, sends=0; };
class M36CountingCan final : public ICanDevice {
public:
    explicit M36CountingCan(M36HalCounts& c) : counts_(c), mock_("lift.fixture",CanBackend::UsbCan) {}
    const std::string& LogicalName() const noexcept override { return mock_.LogicalName(); }
    CanBackend Backend() const noexcept override { return mock_.Backend(); }
    CanCapabilities Capabilities() const override { return mock_.Capabilities(); }
    Status Open() noexcept override { ++counts_.opens; return mock_.Open(); }
    Status Close() noexcept override { return mock_.Close(); }
    bool IsOpen() const noexcept override { return mock_.IsOpen(); }
    DeviceStatus StatusOf() const override { return mock_.StatusOf(); }
    Status Send(const CanFrame& f) noexcept override { ++counts_.sends; return mock_.Send(f); }
    Result<CanFrame> Receive(int timeout) override { return mock_.Receive(timeout); }
    Status SetFilters(const std::vector<CanFilter>& f) override { return mock_.SetFilters(f); }
    CanBusStats Stats() const override { return mock_.Stats(); }
    Status RecoverFromBusOff() override { return mock_.RecoverFromBusOff(); }
private:
    M36HalCounts& counts_; MockCanDevice mock_;
};
class M36CountingFactory final : public HostTransportFactory {
public:
    M36HalCounts counts;
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override {
        ++counts.factories;
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::make_unique<M36CountingCan>(counts));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override {
        ++counts.factories;
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EDeviceOffline);
    }
};
DeviceConfig M36PhysicalLegacy(bool p65) {
    auto c=TypedConfig(); c.instances.resize(1); c.mock_buses.clear();
    auto& x=c.instances[0]; x.model=p65?"p65max_s":"pmp4010"; x.bus="lift.fixture";
    x.lift_options.reduction_ratio=1; x.max_age_ms=p65?100:300;
    if(p65) {x.lift_options.mm.present=false;x.lift_options.deg={true,-10,10,0.1};}
    BusEndpoint ep;ep.logical=x.bus;ep.device="test:memory-only";ep.protocol=p65?"canfd":"canopen";
    ep.baudrate=1000000;c.usb_can.push_back(ep);return c;
}
DriverModelRegistration M36PhysicalRegistration(bool p65) {
    static const Operation b_ops[]{Operation::SetLiftPositionDeg,Operation::StopLift};
    return {{kDriverApiVersion,p65?"p65max_s":"pmp4010",TypedFixtureCreate,FixtureDestroy},false,
            "lift",p65?b_ops:lift_ops,2};
}
}
KM3_TEST(m36_registered_physical_models_require_runtime_before_first_hal_factory) {
    for(bool p65:{false,true}) {
        auto config=M36PhysicalLegacy(p65);const auto registration=M36PhysicalRegistration(p65);
        // Loading/validating an old offline description remains legal. Starting
        // an actual physical registration must require the production runtime.
        KM3_CHECK(ValidateDriverConfig(config).ok());
        M36CountingFactory factory;DriverHost host;
        KM3_CHECK(host.Start(config,{&registration,1},Boot(),&factory).code()==ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(factory.counts.factories,0U);KM3_CHECK_EQ(factory.counts.opens,0U);
        KM3_CHECK_EQ(factory.counts.sends,0U);
        KM3_CHECK(host.Close().ok());
    }
}

namespace {
DeviceConfig M36CompletePhysical(bool b) {
    auto c=M36PhysicalLegacy(b);c.usb_can.clear();
    for(unsigned ch:{0U,1U}) {
        BusEndpoint ep;ep.logical=ch==0?"lift.b":"lift.a";ep.device=ch==0?"lys:b":"lys:a";
        ep.protocol=ch==0?"canfd":"canopen";ep.baudrate=1000000;
        auto& l=ep.lys;l.present=true;l.transport="lys";l.device_type=41;l.channel_present=true;l.channel=ch;
        l.serial="MEMORY-HAL-TEST";l.ownership_directory="/data/km3/lys-ownership";
        l.data_bitrate=ch==0?5000000:0;l.brs=ch==0;
        if(ch==0&&b){l.powered_joint_ids_present=true;l.powered_joint_ids={1};}
        c.usb_can.push_back(ep);
    }
    auto& x=c.instances[0];x.bus=b?"lift.b":"lift.a";auto& r=x.lift_options.runtime;r.present=true;
    if(b)r.p65={true,3,0.3,2,0,30000};else r.pmmp={true,8,2,3,4,50};
    return c;
}
}
KM3_TEST(m36_all_runtime_and_pair_failures_precede_hal_factory_open_and_send) {
    for(bool b:{false,true}) for(unsigned failure=0;failure<23;++failure) {
        auto c=M36CompletePhysical(b);auto& x=c.instances[0];auto& r=x.lift_options.runtime;
        const unsigned channel=b?0U:1U;
        if(failure==0)r.allow_initial_disable_probe=true;
        if(failure==1)x.lift_options.reduction_ratio=2;
        if(failure==2)x.max_age_ms=b?101:301;
        if(failure==3)x.address=b?7:128;
        if(failure==4)c.usb_can[channel].lys.device_type=43;
        if(failure==5)c.usb_can[channel].lys.channel_present=false;
        if(failure==6)c.usb_can[0].lys.brs=false;
        if(failure==7)c.usb_can[1].lys.brs=true;
        if(failure==8)c.usb_can[channel].baudrate=500000;
        if(failure==9)c.usb_can[channel].lys.serial.clear();
        if(failure==10)c.usb_can[channel].lys.ownership_directory.clear();
        if(failure==11)c.usb_can[1].lys.ownership_directory="/data/different-private";
        if(failure==12)c.usb_can[1].lys.serial="DIFFERENT";
        if(failure==13)c.usb_can.erase(c.usb_can.begin()+static_cast<int>(1-channel));
        if(failure==14){auto dup=c.usb_can[0];dup.logical="extra.port";dup.device="lys:extra";c.usb_can.push_back(dup);}
        if(failure==15){if(b)r.p65.kp=1e-20;else r.pmmp.speed_mm_s=0;}
        if(failure==16){if(b)r.p65.kd=std::numeric_limits<double>::quiet_NaN();else r.pmmp.acceleration_mm_s2=std::numeric_limits<double>::infinity();}
        if(failure==17){if(b)r.p65.feedforward_nm=3;else r.pmmp.deceleration_mm_s2=-1;}
        if(failure==18){if(b)r.p65.arrival_timeout_ms=999;else r.pmmp.sdo_timeout_ms=51;}
        if(failure==19){if(b)r.pmmp.present=true;else r.p65.present=true;}
        if(failure==20){if(b)c.usb_can[0].lys.powered_joint_ids={2};else c.usb_can[1].lys.powered_joint_ids_present=true;}
        if(failure==21){if(b)c.usb_can[0].lys.powered_joint_ids_present=false;else r.pmmp.mm_per_motor_rev=0;}
        if(failure==22)x.lift_options.deg.present=x.lift_options.mm.present=true;
        const auto reg=M36PhysicalRegistration(b);M36CountingFactory factory;DriverHost host;
        KM3_CHECK(!host.Start(c,{&reg,1},Boot(),&factory).ok());
        KM3_CHECK_EQ(factory.counts.factories,0U);KM3_CHECK_EQ(factory.counts.opens,0U);KM3_CHECK_EQ(factory.counts.sends,0U);
        KM3_CHECK(host.Close().ok());
    }
    // Complete valid config passes preflight with a memory-only endpoint and
    // fixture driver. It does not enable actual physical registrations.
    for(bool b:{false,true}) {
        auto c=M36CompletePhysical(b);const auto reg=M36PhysicalRegistration(b);M36CountingFactory factory;DriverHost host;
        KM3_REQUIRE(host.Start(c,{&reg,1},Boot(),&factory).ok());
        KM3_CHECK_EQ(factory.counts.factories,1U);KM3_CHECK_EQ(factory.counts.opens,1U);KM3_CHECK_EQ(factory.counts.sends,0U);
        KM3_CHECK_EQ(host.Stats().endpoint_owner_count,std::uint64_t{1});KM3_CHECK(host.Close().ok());
    }
}
KM3_TEST(m36_later_physical_failure_does_not_open_earlier_valid_endpoint) {
    auto c=M36CompletePhysical(false);auto first=c.instances[0];first.model="fixture_can";
    first.instance_id=2;first.runtime_id="other.first";first.inventory_id="memory-only";first.bus="other.bus";
    first.lift_options={};BusEndpoint other;other.logical=first.bus;other.device="test:memory";other.protocol="raw";
    c.can.push_back(other);c.instances.insert(c.instances.begin(),first);
    c.instances[1].lift_options.runtime.allow_initial_disable_probe=true;
    const Operation ops[]{Operation::SetThrusterPercent};
    DriverModelRegistration regs[]{ {{kDriverApiVersion,"fixture_can",BorrowedFixtureCreate,FixtureDestroy},false,"fixture",ops,1},M36PhysicalRegistration(false)};
    DriverHost host;M36CountingFactory factory;KM3_CHECK(!host.Start(c,{regs,2},Boot(),&factory).ok());
    KM3_CHECK_EQ(factory.counts.factories,0U);KM3_CHECK_EQ(factory.counts.opens,0U);KM3_CHECK_EQ(factory.counts.sends,0U);
}

KM3_TEST(review_fix001_invalid_ownership_paths_never_reach_hal_for_either_model) {
    auto absolute_path=[](std::size_t bytes){
        std::string path="/data";
        while(path.size()+256<=bytes)path+="/"+std::string(255,'a');
        if(path.size()<bytes)path+="/"+std::string(bytes-path.size()-1,'a');
        return path;
    };
    for(bool b:{false,true}) {
        const auto registration=M36PhysicalRegistration(b);
        for(const auto& path:{std::string("/data/km3/lys-ownership/"),absolute_path(4096)}) {
            auto config=M36CompletePhysical(b);for(auto& ep:config.usb_can)ep.lys.ownership_directory=path;
            DriverHost host;M36CountingFactory factory;
            KM3_CHECK(host.Start(config,{&registration,1},Boot(),&factory).code()==ErrorCode::EInvalidConfig);
            KM3_CHECK_EQ(factory.counts.factories,0U);KM3_CHECK_EQ(factory.counts.opens,0U);KM3_CHECK_EQ(factory.counts.sends,0U);
            KM3_CHECK(host.Close().ok());
        }
        // Boundary acceptance is syntactic only. Memory HAL does no filesystem
        // open; actual secure ownership-directory traversal remains P3d.
        auto config=M36CompletePhysical(b);const auto path=absolute_path(4095);
        KM3_CHECK_EQ(path.size(),std::size_t{4095});
        for(auto& ep:config.usb_can)ep.lys.ownership_directory=path;
        DriverHost host;M36CountingFactory factory;
        KM3_REQUIRE(host.Start(config,{&registration,1},Boot(),&factory).ok());
        KM3_CHECK_EQ(factory.counts.factories,1U);KM3_CHECK_EQ(factory.counts.opens,1U);KM3_CHECK_EQ(factory.counts.sends,0U);
        KM3_CHECK(host.Close().ok());
    }
}
namespace {
// Pure C++ mailbox; no SDK, device files or motion. Detail is overwritten at
// every Poll, so a delayed/latest lookup necessarily loses phase information.
struct P3fControl {
    bool ready[2]{false,false};
    unsigned filters=0, receives=0, zero_queries=0, queries=0;
    std::uint64_t opens=0;
    unsigned mode=0; // 1 absent,2 wrong ticket,3 wrong instance,4 malformed UTF8,5 truncation,6 reject,7 no terminal,8 late
    std::vector<std::string> life;
};
class P3fBinding final : public lift::Binding {
    DriverInstance cfg_; BootId boot_; lift::IpcGeneration generation_;
    P3fControl& control_; std::array<ResultEvent,3> events_{};
    unsigned read_=0,count_=0; CommandTicket next_=1;
    lift::CommandDetail detail_{};
public:
    P3fBinding(const DriverInstance& cfg,BootId boot,lift::IpcGeneration gen,P3fControl& c)
        :cfg_(cfg),boot_(boot),generation_(gen),control_(c){}
    ~P3fBinding() override { control_.life.push_back("binding"); }
    InstanceId Instance() const noexcept override{return cfg_.instance_id;}
    lift::IpcGeneration Generation() const noexcept override{return generation_;}
    bool Ready() const noexcept override{return control_.ready[cfg_.instance_id-1];}
    Result<CommandTicket> Submit(const DriverCommand& c) override {
        if(control_.mode==6)return Result<CommandTicket>::Err(ErrorCode::ECommandRejected);
        return Queue(c.deadline_mono_us);
    }
    Result<CommandTicket> RequestStop(const StopRequest& c) override{return Queue(c.deadline_mono_us);}
    Result<CommandTicket> Queue(std::uint64_t deadline) {
        auto t=next_++;read_=0;count_=control_.mode==7?2:3;
        const auto now=MonotonicUs();
        events_[0]={t,Instance(),boot_,Phase::Accepted,CompletionBasis::Unconfirmed,ErrorCode::Ok,false,0,now};
        events_[1]={t,Instance(),boot_,Phase::Sent,CompletionBasis::Unconfirmed,ErrorCode::Ok,false,0,now};
        events_[2]={t,Instance(),boot_,Phase::Confirmed,cfg_.completion_basis,ErrorCode::Ok,false,0,control_.mode==8?deadline+1:now};
        return Result<CommandTicket>::Ok(t);
    }
    Status ReadSnapshot(InstanceId,DriverSnapshot&)const override{return Status(ErrorCode::EDeviceOffline);}
    Result<ResultEvent> PollResult() override {
        if(read_==count_)return Result<ResultEvent>::Err(ErrorCode::ENotFound);
        const auto event=events_[read_++];detail_={};detail_.ticket=event.ticket;detail_.instance_id=Instance();
        const auto msg=std::string("axis")+std::to_string(Instance())+"/local"+std::to_string(event.ticket)+"/"+(read_==1?"accepted":read_==2?"sent":"confirmed");
        std::snprintf(detail_.message,sizeof(detail_.message),"%s",msg.c_str());
        if(control_.mode==2)++detail_.ticket;
        if(control_.mode==3)++detail_.instance_id;
        if(control_.mode==4){detail_.message[0]=char(0xc0);detail_.message[1]=char(0x80);detail_.message[2]=0;}
        if(control_.mode==5){std::fill_n(detail_.message,190,'x');detail_.message[190]=char(0xe4);detail_.message[191]=char(0xb8);}
        return Result<ResultEvent>::Ok(event);
    }
    bool ReadCommandDetail(CommandTicket t,lift::CommandDetail& out)const noexcept override {
        ++control_.queries;if(!t)++control_.zero_queries;
        if(control_.mode==1)return false;
        if(t!=detail_.ticket && control_.mode!=2)return false;
        out=detail_;return true;
    }
};
class P3fEndpoint final : public ICanDevice,public lift::IDelegatedLiftEndpoint {
    std::string name_; P3fControl& c_; std::vector<std::shared_ptr<P3fBinding>> bindings_;bool open_=false;
public:
    P3fEndpoint(std::string name,P3fControl& c,std::vector<std::shared_ptr<P3fBinding>> b):name_(std::move(name)),c_(c),bindings_(std::move(b)){}
    ~P3fEndpoint()override{c_.life.push_back("endpoint");}
    const std::string& LogicalName()const noexcept override{return name_;}
    Status Open()noexcept override{open_=true;return Status::Ok();}
    Status Close()noexcept override{open_=false;c_.life.push_back("close");return Status::Ok();}
    bool IsOpen()const noexcept override{return open_;}
    DeviceStatus StatusOf()const override{return {};}
    CanBackend Backend()const noexcept override{return CanBackend::SocketCan;}
    CanCapabilities Capabilities()const override{return {};}
    Status Send(const CanFrame&)noexcept override{return Status(ErrorCode::ECommandRejected);}
    Result<CanFrame> Receive(int)override{++c_.receives;return Result<CanFrame>::Err(ErrorCode::ECommandRejected);}
    Status SetFilters(const std::vector<CanFilter>&)override{++c_.filters;return Status(ErrorCode::ECommandRejected);}
    CanBusStats Stats()const override{return {};}
    Status RecoverFromBusOff()override{return Status(ErrorCode::ECommandRejected);}
    lift::ReceiveOwnership Ownership()const noexcept override{return lift::ReceiveOwnership::Delegated;}
    Result<std::shared_ptr<lift::Binding>> BorrowBinding(InstanceId id)const noexcept override{
        for(auto& b:bindings_)if(b->Instance()==id)return Result<std::shared_ptr<lift::Binding>>::Ok(b);
        return Result<std::shared_ptr<lift::Binding>>::Err(ErrorCode::ENotFound);
    }
    lift::EndpointReadiness Readiness()const noexcept override{return {true,c_.ready[0]&&c_.ready[1],false,ErrorCode::Ok,c_.opens};}
};
class P3fFactory final : public HostTransportFactory {
public:
    DeviceConfig cfg;BootId boot;P3fControl& control;bool independent=false;bool bad_generation=false;
    P3fFactory(DeviceConfig c,BootId b,P3fControl& x):cfg(std::move(c)),boot(b),control(x){}
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint& ep)override{
        std::vector<std::shared_ptr<P3fBinding>> bindings;
        for(const auto& x:cfg.instances)if(x.bus==ep.logical){lift::IpcGeneration g;std::copy(std::begin(boot.bytes),std::end(boot.bytes),g.boot.begin());g.module=1;g.helper=independent?x.instance_id:1;
            if(bad_generation)g.boot[15]^=1;
            bindings.push_back(std::make_shared<P3fBinding>(x,boot,g,control));}
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::make_unique<P3fEndpoint>(ep.logical,control,std::move(bindings)));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&)override{return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EInvalidConfig);}
};
// Test adapter owns a borrowed Binding exactly like a model adapter; no native seam.
class P3fAdapter final : public IDriver,public lift::ICommandDetailSource {
    std::shared_ptr<lift::Binding> binding_;
public:
    explicit P3fAdapter(std::shared_ptr<lift::Binding> b):binding_(std::move(b)){}
    Result<CommandTicket> Submit(const DriverCommand& c)override{return binding_->Submit(c);}
    Result<CommandTicket> RequestStop(const StopRequest& r)override{return binding_->RequestStop(r);}
    Status ReadSnapshot(InstanceId i,DriverSnapshot& s)const override{return binding_->ReadSnapshot(i,s);}
    Result<ResultEvent> PollResult()override{return binding_->PollResult();}
    bool ReadCommandDetail(CommandTicket t,lift::CommandDetail& d)const noexcept override{return binding_->ReadCommandDetail(t,d);}
};
unsigned p3f_filter_calculations=0;
DriverModelRegistration P3fModel(){static const Operation ops[]{Operation::SetThrusterPercent};return {{kDriverApiVersion,"p3f",[](const DriverInstanceConfig& r,DriverFactoryContext& c)->Result<IDriver*>{
    auto* ep=dynamic_cast<lift::IDelegatedLiftEndpoint*>(c.can);if(!ep)return Result<IDriver*>::Err(ErrorCode::EInvalidConfig);
    auto b=ep->BorrowBinding(r.instance_id);if(!b.ok())return Result<IDriver*>::Err(b.code());return Result<IDriver*>::Ok(new P3fAdapter(std::move(b.value())));},FixtureDestroy},false,"fixture",ops,1,[](const IDriver&)->std::vector<CanFilter>{++p3f_filter_calculations;return {};}};}
DeviceConfig P3fConfig(bool split=false){auto c=Fixture();auto ep=c.mock_buses[0];c.mock_buses.clear();ep.logical="p3f.can";ep.device="test:memory";ep.protocol="raw";ep.baudrate=1000000;c.can.push_back(ep);
    if(split){ep.logical="p3f.other";ep.device="test:memory2";c.can.push_back(ep);}
    for(auto& x:c.instances){x.model="p3f";x.bus=split&&x.instance_id==2?"p3f.other":"p3f.can";}return c;}
std::vector<HostResult> P3fDrain(DriverHost& h){std::vector<HostResult> out;for(unsigned i=0;i<2048;++i){auto e=h.PollResultWithDetail();if(!e.ok())break;out.push_back(e.value());}return out;}
}
KM3_TEST(p3f_delegated_skips_host_rx_filters_and_binding_availability_is_independent){
    p3f_filter_calculations=0;auto cfg=P3fConfig(true);P3fControl c;P3fFactory f(cfg,Boot(),c);auto reg=P3fModel();DriverHost h;
    KM3_REQUIRE(h.Start(cfg,{&reg,1},Boot(),&f).ok());KM3_CHECK_EQ(c.filters,0U);KM3_CHECK_EQ(p3f_filter_calculations,0U);KM3_CHECK_EQ(h.Stats().endpoint_open_count,0U);
    KM3_CHECK(!h.Capabilities()[0].available);KM3_CHECK(!h.Capabilities()[1].available);
    c.ready[0]=true;KM3_CHECK(h.Capabilities()[0].available);KM3_CHECK(!h.Capabilities()[1].available);
    c.ready[1]=true;h.Tick(MonotonicUs());KM3_CHECK(h.Capabilities()[1].available);KM3_CHECK_EQ(c.receives,0U);
    c.ready[1]=false;h.Tick(MonotonicUs());KM3_CHECK(h.Capabilities()[0].available);KM3_CHECK(!h.Capabilities()[1].available);
    c.ready[0]=false;KM3_CHECK(!h.Capabilities()[0].available);KM3_CHECK(h.Close().ok());
}
KM3_TEST(p3f_published_open_high_water_deduplicates_full_generation_and_resets){
    for(bool independent:{false,true}){auto cfg=P3fConfig(true);P3fControl c;P3fFactory f(cfg,Boot(),c);f.independent=independent;auto reg=P3fModel();DriverHost h;
        KM3_REQUIRE(h.Start(cfg,{&reg,1},Boot(),&f).ok());KM3_CHECK_EQ(h.Stats().endpoint_open_count,0U);c.opens=2;
        for(unsigned i=0;i<16;++i){h.Tick(MonotonicUs());KM3_CHECK_EQ(h.Stats().endpoint_open_count,independent?4U:2U);}
        c.opens=0;KM3_CHECK(h.Close().ok());KM3_CHECK_EQ(h.Stats().endpoint_open_count,independent?4U:2U);
        auto b=Boot();b.bytes[15]=7;P3fFactory fresh(cfg,b,c);KM3_REQUIRE(h.Start(cfg,{&reg,1},b,&fresh).ok());KM3_CHECK_EQ(h.Stats().endpoint_open_count,0U);KM3_CHECK(h.Close().ok());
    }
    auto cfg=P3fConfig();P3fControl c;P3fFactory f(cfg,Boot(),c);f.bad_generation=true;auto reg=P3fModel();DriverHost h;
    KM3_CHECK(h.Start(cfg,{&reg,1},Boot(),&f).code()==ErrorCode::EInvalidConfig);KM3_CHECK(h.Close().ok());
}
KM3_TEST(p3f_exact_local_each_phase_survives_terminal_reclamation_and_slot_reuse){
    auto cfg=P3fConfig();P3fControl c;P3fFactory f(cfg,Boot(),c);auto reg=P3fModel();DriverHost h;KM3_REQUIRE(h.Start(cfg,{&reg,1},Boot(),&f).ok());
    HostResult saved{};
    for(unsigned round=0;round<2;++round){auto a=h.Submit(Command(1));auto cmd=Command(1);cmd.instance_id=2;auto b=h.Submit(cmd);KM3_REQUIRE(a.ok()&&b.ok());
        if(round)KM3_CHECK_EQ(std::string(saved.detail.message),"axis1/local1/confirmed");
        h.Tick(MonotonicUs());h.Tick(MonotonicUs());auto out=P3fDrain(h);KM3_REQUIRE(out.size()==6);
        for(const auto& r:out){const auto local=round+1;KM3_CHECK_EQ(r.local_ticket,local);KM3_CHECK(r.origin==HostDetailOrigin::Driver);KM3_CHECK_EQ(r.detail.ticket,r.event.ticket);KM3_CHECK_EQ(r.detail.instance_id,r.event.instance_id);
            const auto expected=std::string("axis")+std::to_string(r.event.instance_id)+"/local"+std::to_string(local)+"/"+(r.event.phase==Phase::Accepted?"accepted":r.event.phase==Phase::Sent?"sent":"confirmed");KM3_CHECK_EQ(std::string(r.detail.message),expected);}
        if(!round)saved=out[2];
        // Old returned copies remain intact after reusing both records.
        KM3_CHECK_EQ(std::string(out[2].detail.message),std::string("axis1/local")+std::to_string(round+1)+"/confirmed");
    }
    KM3_CHECK_EQ(c.zero_queries,0U);KM3_CHECK_EQ(c.queries,12U);KM3_CHECK(h.Close().ok());
}
KM3_TEST(p3f_detail_absence_bad_identity_utf8_and_sync_refusal_never_lose_credit){
    for(unsigned mode=1;mode<=6;++mode){auto cfg=P3fConfig();P3fControl c;c.mode=mode;P3fFactory f(cfg,Boot(),c);auto reg=P3fModel();DriverHost h;KM3_REQUIRE(h.Start(cfg,{&reg,1},Boot(),&f).ok());
        for(unsigned repeat=0;repeat<3;++repeat){KM3_REQUIRE(h.Submit(Command()).ok());h.Tick(MonotonicUs());auto out=P3fDrain(h);KM3_REQUIRE(out.size()==(mode==6?2U:3U));
            for(const auto& r:out){if(mode==5){KM3_CHECK(r.origin==HostDetailOrigin::Driver);KM3_CHECK_EQ(std::string(r.detail.message),std::string(190,'x'));}
                else if(mode==6 && r.event.phase==Phase::Failed){KM3_CHECK(r.origin==HostDetailOrigin::Host);KM3_CHECK_EQ(r.local_ticket,0U);KM3_CHECK_EQ(std::string(r.detail.message),ToString(ErrorCode::ECommandRejected));}
                else KM3_CHECK(r.origin==HostDetailOrigin::None);}}
        KM3_CHECK_EQ(c.zero_queries,0U);KM3_CHECK(h.Close().ok());
    }
}
KM3_TEST(p3f_host_timeout_close_and_late_confirmed_have_own_terminal_origin){
    for(unsigned mode:{7U,8U,9U}){auto cfg=P3fConfig();P3fControl c;c.mode=mode==9?7:mode;P3fFactory f(cfg,Boot(),c);auto reg=P3fModel();DriverHost h;KM3_REQUIRE(h.Start(cfg,{&reg,1},Boot(),&f).ok());
        auto cmd=Command();auto t=h.Submit(cmd);KM3_REQUIRE(t.ok());h.Tick(MonotonicUs());
        if(mode==7)h.Tick(cmd.deadline_mono_us);
        if(mode==9)KM3_CHECK(h.Close().code()==ErrorCode::EDeviceBusy);
        auto out=P3fDrain(h);KM3_REQUIRE(out.size()==3);const auto& last=out.back();KM3_CHECK(last.event.phase==Phase::Unknown);KM3_CHECK(last.origin==HostDetailOrigin::Host);
        KM3_CHECK_EQ(std::string(last.detail.message),ToString(mode==9?ErrorCode::EDeviceOffline:ErrorCode::ECommandTimeout));KM3_CHECK(h.Close().ok());
    }
    // Before dispatch no local ticket exists, and no source lookup is legal.
    auto cfg=P3fConfig();P3fControl c;P3fFactory f(cfg,Boot(),c);auto reg=P3fModel();DriverHost h;KM3_REQUIRE(h.Start(cfg,{&reg,1},Boot(),&f).ok());auto cmd=Command();KM3_REQUIRE(h.Submit(cmd).ok());h.Tick(cmd.deadline_mono_us);
    auto out=P3fDrain(h);KM3_REQUIRE(out.size()==2);KM3_CHECK(out.back().origin==HostDetailOrigin::Host);KM3_CHECK_EQ(c.queries,0U);KM3_CHECK(h.Close().ok());
}

KM3_TEST(p3f_stop_sidecar_and_local_accepted_before_dispatch_keep_independent_origins){
    auto cfg=P3fConfig();P3fControl c;P3fFactory f(cfg,Boot(),c);auto reg=P3fModel();DriverHost h;KM3_REQUIRE(h.Start(cfg,{&reg,1},Boot(),&f).ok());
    KM3_REQUIRE(h.Submit(Command()).ok());auto accepted=h.PollResultWithDetail();KM3_REQUIRE(accepted.ok());KM3_CHECK(accepted.value().event.phase==Phase::Accepted);KM3_CHECK(accepted.value().origin==HostDetailOrigin::None);KM3_CHECK_EQ(accepted.value().local_ticket,0U);
    auto stop=h.RequestStop({1,StopReason::Emergency,MonotonicUs()+1000000});KM3_REQUIRE(stop.ok());auto out=P3fDrain(h);KM3_REQUIRE(out.size()==4);
    for(unsigned i=0;i<3;++i){KM3_CHECK_EQ(out[i].event.ticket,stop.value());KM3_CHECK(out[i].origin==HostDetailOrigin::Driver);KM3_CHECK_EQ(out[i].local_ticket,1U);}
    KM3_CHECK(out.back().event.phase==Phase::Failed);KM3_CHECK(out.back().origin==HostDetailOrigin::Host);KM3_CHECK_EQ(std::string(out.back().detail.message),ToString(ErrorCode::ECommandRejected));KM3_CHECK_EQ(c.zero_queries,0U);KM3_CHECK(h.Close().ok());
}

namespace {
// The recorder's explicit operations are wider than one registration below, so
// a broken Host capability guard cannot be masked by the injected driver.
constexpr Operation kItem1Enable = static_cast<Operation>(12);
constexpr Operation kItem1Ops[]{Operation::SetThrusterPercent, kItem1Enable};
struct Item1Counters {
    unsigned driver_creates = 0, driver_submits = 0, enable_submits = 0, stops = 0;
    unsigned hal_creates = 0, opens = 0, sends = 0, destroys = 0;
} item1_counts;
class Item1Driver final : public IDriver {
public:
    explicit Item1Driver(const DriverFactoryContext& context)
        : software_(context, kItem1Ops, 2) {}
    ~Item1Driver() override { ++item1_counts.destroys; }
    Result<CommandTicket> Submit(const DriverCommand& command) override {
        ++item1_counts.driver_submits;
        if (command.operation == kItem1Enable) ++item1_counts.enable_submits;
        return software_.Submit(command);
    }
    Result<CommandTicket> RequestStop(const StopRequest& request) override {
        ++item1_counts.stops; return software_.RequestStop(request);
    }
    Status ReadSnapshot(InstanceId id, DriverSnapshot& out) const override {
        return software_.ReadSnapshot(id, out);
    }
    Result<ResultEvent> PollResult() override { return software_.PollResult(); }
private:
    SoftwareDriver software_;
};
Result<IDriver*> CreateItem1(const DriverInstanceConfig&, DriverFactoryContext& context) {
    ++item1_counts.driver_creates;
    return Result<IDriver*>::Ok(new Item1Driver(context));
}
class Item1Can final : public ICanDevice {
public:
    Item1Can() : mock_("item1.can", CanBackend::SocketCan) {}
    DeviceKind Kind() const noexcept override { return mock_.Kind(); }
    const std::string& LogicalName() const noexcept override { return mock_.LogicalName(); }
    Status Open() noexcept override { ++item1_counts.opens; return mock_.Open(); }
    Status Close() noexcept override { return mock_.Close(); }
    bool IsOpen() const noexcept override { return mock_.IsOpen(); }
    DeviceStatus StatusOf() const override { return mock_.StatusOf(); }
    CanBackend Backend() const noexcept override { return mock_.Backend(); }
    CanCapabilities Capabilities() const override { return mock_.Capabilities(); }
    Status Send(const CanFrame& frame) noexcept override {
        ++item1_counts.sends; return mock_.Send(frame);
    }
    Result<CanFrame> Receive(int timeout_ms) override { return mock_.Receive(timeout_ms); }
    Status SetFilters(const std::vector<CanFilter>& filters) override { return mock_.SetFilters(filters); }
    CanBusStats Stats() const override { return mock_.Stats(); }
    Status RecoverFromBusOff() override { return mock_.RecoverFromBusOff(); }
private:
    MockCanDevice mock_;
};
class Item1Transport final : public HostTransportFactory {
public:
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override {
        ++item1_counts.hal_creates;
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::make_unique<Item1Can>());
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override {
        ++item1_counts.hal_creates;
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EInvalidConfig);
    }
};
DriverModelRegistration Item1Registration(bool declared = true, bool software = true,
                                         const char* model = "item1_thruster") {
    return {{kDriverApiVersion, model, CreateItem1, FixtureDestroy}, software, "thruster",
            kItem1Ops, declared ? 2U : 1U};
}
DeviceConfig Item1Config(bool physical = false) {
    auto config = Fixture(); config.instances.resize(1);
    config.instances[0].model = "item1_thruster";
    if (physical) {
        config.mock_buses.clear();
        BusEndpoint endpoint; endpoint.logical = "item1.can"; endpoint.device = "fake-item1-can";
        endpoint.protocol = "raw"; endpoint.baudrate = 500000;
        config.can.push_back(endpoint); config.instances[0].bus = endpoint.logical;
    }
    return config;
}
DriverCommand Item1Command(bool enabled = true) {
    auto command = Command(); command.operation = kItem1Enable;
    command.payload = {}; command.payload.kind = PayloadKind::Enabled;
    command.payload.enabled = enabled; return command;
}
}
KM3_TEST(v3_enable_dispatch_requires_explicit_submit_and_never_runs_on_idle_or_restart) {
    item1_counts = {};
    auto config = Item1Config(true); auto registration = Item1Registration(true, false);
    Item1Transport transport; DriverHost host;
    for (unsigned lifecycle = 0; lifecycle < 2; ++lifecycle) {
        KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot(), &transport).ok());
        const auto before = item1_counts.enable_submits;
        for (unsigned tick = 0; tick < 3; ++tick) host.Tick(MonotonicUs() + 1);
        KM3_CHECK_EQ(item1_counts.enable_submits, before);
        KM3_CHECK_EQ(item1_counts.sends, 0U);
        DriverSnapshot idle{}; KM3_REQUIRE(host.ReadSnapshot(1, idle).ok());
        KM3_CHECK((idle.measured_fields & FieldMask(ValueField::Enabled)) != 0);
        KM3_CHECK(!idle.measured.enabled);
        if (lifecycle == 0) {
            for (bool enabled : {true, false}) {
                auto ticket = host.Submit(Item1Command(enabled)); KM3_REQUIRE(ticket.ok());
                KM3_CHECK_EQ(item1_counts.enable_submits, enabled ? 0U : 1U);
                host.Tick(MonotonicUs() + 1);
                KM3_CHECK_EQ(item1_counts.enable_submits, enabled ? 1U : 2U);
                DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
                KM3_CHECK((sample.target_fields & FieldMask(ValueField::Enabled)) != 0);
                KM3_CHECK_EQ(sample.target.enabled, enabled);
                KM3_CHECK_EQ(TerminalCount(Drain(host), ticket.value()), 1U);
            }
        }
        KM3_CHECK(host.Close().ok());
        host.Tick(MonotonicUs() + 1);
        KM3_CHECK_EQ(item1_counts.enable_submits, lifecycle == 0 ? 2U : before);
    }
    KM3_CHECK_EQ(item1_counts.driver_creates, 2U); KM3_CHECK_EQ(item1_counts.destroys, 2U);
    KM3_CHECK_EQ(item1_counts.hal_creates, 2U); KM3_CHECK_EQ(item1_counts.opens, 2U);
    KM3_CHECK_EQ(item1_counts.sends, 0U); KM3_CHECK_EQ(item1_counts.stops, 0U);
}
KM3_TEST(v3_host_rejects_undeclared_enable_before_dispatch_and_default_mocks_stay_opted_out) {
    item1_counts = {}; DriverHost host; auto registration = Item1Registration(false);
    KM3_REQUIRE(host.Start(Item1Config(), {&registration, 1}, Boot()).ok());
    KM3_CHECK_EQ(host.Capabilities()[0].operations.size(), std::size_t{1});
    KM3_CHECK(host.Submit(Item1Command()).code() == ErrorCode::ECommandRejected);
    host.Tick(MonotonicUs() + 1);
    KM3_CHECK_EQ(item1_counts.driver_submits, 0U);
    KM3_CHECK_EQ(host.Stats().accepted, std::uint64_t{0});
    KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{0});
    // Close must not discard an accepted ticket, even when this guard is mutated.
    host.Close(); Drain(host); KM3_CHECK(host.Close().ok());
    DriverHost defaults; KM3_REQUIRE(defaults.Start(Fixture(), Registry(), Boot()).ok());
    for (const auto& capability : defaults.Capabilities()) {
        KM3_CHECK(std::find(capability.operations.begin(), capability.operations.end(), kItem1Enable) ==
                  capability.operations.end());
    }
    KM3_CHECK(defaults.Submit(Item1Command(false)).code() == ErrorCode::ECommandRejected);
    KM3_CHECK(defaults.Close().ok());
}
KM3_TEST(v3_software_enable_keeps_target_separate_from_measurement_and_requires_own_capability) {
    auto config = Item1Config(); config.instances[0].completion_basis = CompletionBasis::WriteAck;
    std::uint64_t clock = MonotonicUs();
    DriverFactoryContext context{&config.instances[0], Boot(), nullptr, nullptr, &clock};
    SoftwareDriver opted_in(context, kItem1Ops, 2), opted_out(context, kItem1Ops, 1);
    auto command = Item1Command(); command.deadline_mono_us = clock + 1000000;
    KM3_CHECK(opted_out.Submit(command).code() == ErrorCode::ECommandRejected);
    auto ticket = opted_in.Submit(command); KM3_REQUIRE(ticket.ok());
    DriverSnapshot sample{}; KM3_REQUIRE(opted_in.ReadSnapshot(1, sample).ok());
    KM3_CHECK_EQ(sample.target_fields, FieldMask(ValueField::Enabled));
    KM3_CHECK(sample.target.enabled); KM3_CHECK_EQ(sample.measured_fields, 0U);
    for (unsigned i = 0; i < 3; ++i) KM3_CHECK(opted_in.PollResult().ok());
    command.payload.enabled = false; KM3_REQUIRE(opted_in.Submit(command).ok());
    KM3_REQUIRE(opted_in.ReadSnapshot(1, sample).ok());
    KM3_CHECK_EQ(sample.target_fields, FieldMask(ValueField::Enabled));
    KM3_CHECK(!sample.target.enabled); KM3_CHECK_EQ(sample.measured_fields, 0U);
}
KM3_TEST(v3_enable_stop_predicate_requires_fresh_independent_disabled_measurement) {
    const auto enabled_field = FieldMask(ValueField::Enabled);
    const Operation enable_only[]{kItem1Enable};
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(enable_only, 1), enabled_field);
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(kItem1Ops, 2),
                 enabled_field | FieldMask(ValueField::Percent));
    for (auto blocked : {Operation::SetLiftPositionMm, Operation::SetRelayChannel,
                         static_cast<Operation>(255)}) {
        const Operation forward[]{kItem1Enable, blocked}, reverse[]{blocked, kItem1Enable};
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(forward, 2), 0U);
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(reverse, 2), 0U);
    }
    DriverSnapshot sample{}; sample.instance_id = 1; sample.boot_id = Boot(); sample.sample_seq = 1;
    sample.timestamp_source = TimestampSource::HostReceive; sample.sample_mono_us = 1000;
    sample.received_mono_us = 1100; sample.max_age_ms = 1; sample.validity = Validity::Valid;
    sample.target_fields = enabled_field; sample.target.enabled = false;
    KM3_CHECK(!IsStoppedSnapshot(sample, 1100, enabled_field));
    sample.measured_fields = enabled_field; sample.measured.enabled = true;
    KM3_CHECK(!IsStoppedSnapshot(sample, 1100, enabled_field));
    sample.measured.enabled = false; KM3_CHECK(IsStoppedSnapshot(sample, 1100, enabled_field));
    KM3_CHECK(!IsStoppedSnapshot(sample, 2001, enabled_field));
    KM3_CHECK(!IsStoppedSnapshot(sample, 1099, enabled_field));
    const auto good = sample;
    sample.validity = Validity::Fault; sample.error = ErrorCode::EDeviceError;
    KM3_CHECK(!IsStoppedSnapshot(sample, 1100, enabled_field));
    sample = good; sample.max_age_ms = 0; KM3_CHECK(!IsStoppedSnapshot(sample, 1100, enabled_field));
    sample = good; sample.measured_fields |= FieldMask(ValueField::Percent); sample.measured.percent = 1;
    KM3_CHECK(!IsStoppedSnapshot(sample, 1100, enabled_field | FieldMask(ValueField::Percent)));
}
KM3_TEST(v3_enable_queue_saturation_cannot_block_stop_and_false_does_not_approve_policy) {
    item1_counts = {}; auto registration = Item1Registration(); DriverHost host;
    KM3_REQUIRE(host.Start(Item1Config(), {&registration, 1}, Boot()).ok());
    auto first = host.Submit(Item1Command()), second = host.Submit(Item1Command(false));
    KM3_REQUIRE(first.ok()); KM3_REQUIRE(second.ok());
    KM3_CHECK(host.Submit(Item1Command()).code() == ErrorCode::EDeviceBusy);
    auto stop = host.RequestStop({1, StopReason::Emergency, MonotonicUs() + 1000000});
    KM3_REQUIRE(stop.ok()); KM3_CHECK_EQ(item1_counts.stops, 1U);
    KM3_CHECK_EQ(item1_counts.enable_submits, 0U);
    KM3_CHECK(host.Submit(Item1Command(false)).code() == ErrorCode::ECommandRejected);
    auto events = Drain(host);
    for (auto ticket : {first.value(), second.value(), stop.value()})
        KM3_CHECK_EQ(TerminalCount(events, ticket), 1U);
    KM3_CHECK(host.Close().ok());
    auto config = Item1Config(); config.instances[0].stop_policy_approved = false;
    DriverHost unapproved; KM3_REQUIRE(unapproved.Start(config, {&registration, 1}, Boot()).ok());
    auto ordinary_false = unapproved.Submit(Item1Command(false)); KM3_REQUIRE(ordinary_false.ok());
    unapproved.Tick(MonotonicUs() + 1); Drain(unapproved);
    KM3_CHECK(unapproved.RequestStop({1, StopReason::Emergency, MonotonicUs() + 1000000}).code() ==
              ErrorCode::ECommandRejected);
    KM3_CHECK_EQ(item1_counts.stops, 1U); KM3_CHECK(unapproved.Close().ok());
}
KM3_TEST(v3_registry_versions_fail_before_driver_factory_or_fake_hal_even_in_mixed_tables) {
    // 逐个试当前版本之外的编号：0/1/2/3 是历史版本，5 与 0xffffffff 是将来与非法值。
    for (auto version : {0U, 1U, 2U, 3U, 5U, 0xffffffffU}) {
        for (unsigned layout : {0U, 1U, 2U}) {
            item1_counts = {}; auto config = Item1Config(true);
            DriverModelRegistration registrations[]{Item1Registration(true, false),
                Item1Registration(true, false, "item1_unused")};
            const std::size_t count = layout == 0 ? 1U : 2U;
            registrations[layout == 1 ? 1 : 0].factory.api_version = version;
            DriverHost host; Item1Transport transport;
            KM3_CHECK(host.Start(config, {registrations, count}, Boot(), &transport).code() ==
                      ErrorCode::EInvalidConfig);
            KM3_CHECK_EQ(item1_counts.driver_creates, 0U);
            KM3_CHECK_EQ(item1_counts.hal_creates, 0U); KM3_CHECK_EQ(item1_counts.opens, 0U);
            KM3_CHECK_EQ(item1_counts.sends, 0U);
            KM3_CHECK_EQ(host.Stats().endpoint_owner_count, std::uint64_t{0});
            KM3_CHECK_EQ(host.Stats().endpoint_open_count, std::uint64_t{0});
            host.Close(); Drain(host); KM3_CHECK(host.Close().ok());
        }
    }
}

KM3_TEST(v3_simulator_preserves_combined_measurement_in_both_orders_and_heartbeats) {
    const auto percent_field = FieldMask(ValueField::Percent);
    const auto enabled_field = FieldMask(ValueField::Enabled);
    const auto combined = percent_field | enabled_field;
    for (bool enable_first : {true, false}) {
        auto config = Item1Config(); std::uint64_t clock = 1000;
        DriverFactoryContext context{&config.instances[0], Boot(), nullptr, nullptr, &clock};
        SoftwareDriver driver(context, kItem1Ops, 2);
        for (unsigned step = 0; step < 4; ++step) {
            const bool enable_command = (step % 2 == 0) == enable_first;
            auto command = enable_command ? Item1Command(step < 2) : Command();
            command.deadline_mono_us = clock + 1000000;
            if (!enable_command) command.payload.value = step < 2 ? 20.0F : 0.0F;
            KM3_REQUIRE(driver.Submit(command).ok());
            for (unsigned event = 0; event < 3; ++event) KM3_CHECK(driver.PollResult().ok());
            const auto expected_percent = step == 0 ? (enable_first ? 0.0F : 20.0F) :
                step == 1 ? 20.0F : step == 2 ? (enable_first ? 20.0F : 0.0F) : 0.0F;
            const bool expected_enabled = step == 0 ? enable_first :
                step == 1 ? true : step == 2 ? !enable_first : false;
            DriverSnapshot before{}; KM3_REQUIRE(driver.ReadSnapshot(1, before).ok());
            KM3_CHECK_EQ(before.target_fields, enable_command ? enabled_field : percent_field);
            KM3_CHECK_EQ(before.target.enabled, enable_command && step < 2);
            KM3_CHECK_EQ(before.target.percent, !enable_command && step < 2 ? 20.0F : 0.0F);
            KM3_CHECK_EQ(before.measured_fields, combined);
            KM3_CHECK_EQ(before.measured.percent, expected_percent);
            KM3_CHECK_EQ(before.measured.enabled, expected_enabled);
            KM3_CHECK_EQ(IsStoppedSnapshot(before, clock, combined), step == 3);
            clock += 10;
            DriverSnapshot heartbeat{}; KM3_REQUIRE(driver.ReadSnapshot(1, heartbeat).ok());
            KM3_CHECK(heartbeat.sample_seq > before.sample_seq);
            KM3_CHECK_EQ(heartbeat.target_fields, before.target_fields);
            KM3_CHECK_EQ(heartbeat.measured_fields, combined);
            KM3_CHECK_EQ(heartbeat.measured.percent, expected_percent);
            KM3_CHECK_EQ(heartbeat.measured.enabled, expected_enabled);
            KM3_CHECK(IsSnapshotFresh(heartbeat, clock));
            KM3_CHECK_EQ(IsStoppedSnapshot(heartbeat, clock, combined), step == 3);
        }
    }
}
KM3_TEST(v3_host_combined_simulator_fields_survive_commands_heartbeats_and_approved_stop) {
    const auto combined = FieldMask(ValueField::Percent) | FieldMask(ValueField::Enabled);
    for (bool enable_first : {true, false}) {
        item1_counts = {}; DriverHost host; auto registration = Item1Registration();
        KM3_REQUIRE(host.Start(Item1Config(), {&registration, 1}, Boot()).ok());
        std::uint64_t clock = MonotonicUs();
        for (unsigned step = 0; step < 6; ++step) {
            const bool enable_command = (step % 2 == 0) == enable_first;
            const bool active = step < 2 || step >= 4;
            auto command = enable_command ? Item1Command(active) : Command();
            command.deadline_mono_us = clock + 1000000;
            if (!enable_command) command.payload.value = active ? 20.0F : 0.0F;
            auto ticket = host.Submit(command); KM3_REQUIRE(ticket.ok());
            host.Tick(clock += 1000); KM3_CHECK_EQ(TerminalCount(Drain(host), ticket.value()), 1U);
            const auto expected_percent = step == 0 ? (enable_first ? 0.0F : 20.0F) :
                step == 1 ? 20.0F : step == 2 ? (enable_first ? 20.0F : 0.0F) :
                step == 3 ? 0.0F : step == 4 ? (enable_first ? 0.0F : 20.0F) : 20.0F;
            const bool expected_enabled = step == 0 ? enable_first :
                step == 1 ? true : step == 2 ? !enable_first :
                step == 3 ? false : step == 4 ? enable_first : true;
            DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
            KM3_CHECK_EQ(sample.measured_fields, combined);
            KM3_CHECK_EQ(sample.measured.percent, expected_percent);
            KM3_CHECK_EQ(sample.measured.enabled, expected_enabled);
            KM3_CHECK_EQ(IsStoppedSnapshot(sample, std::max(clock, MonotonicUs()), combined), step == 3);
            const auto sequence = sample.sample_seq;
            host.Tick(clock += 1000); KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
            KM3_CHECK(sample.sample_seq > sequence);
            KM3_CHECK_EQ(sample.measured_fields, combined);
            KM3_CHECK_EQ(sample.measured.percent, expected_percent);
            KM3_CHECK_EQ(sample.measured.enabled, expected_enabled);
            KM3_CHECK_EQ(IsStoppedSnapshot(sample, std::max(clock, MonotonicUs()), combined), step == 3);
        }
        auto stop = host.RequestStop({1, StopReason::Emergency, clock + 1000000});
        KM3_REQUIRE(stop.ok()); KM3_CHECK_EQ(TerminalCount(Drain(host), stop.value()), 1U);
        for (unsigned observation = 0; observation < 2; ++observation) {
            host.Tick(clock += 1000); DriverSnapshot stopped{};
            KM3_REQUIRE(host.ReadSnapshot(1, stopped).ok());
            KM3_CHECK_EQ(stopped.target_fields, combined);
            KM3_CHECK_EQ(stopped.measured_fields, combined);
            KM3_CHECK_EQ(stopped.measured.percent, 0.0F); KM3_CHECK(!stopped.measured.enabled);
            const auto now = std::max(clock, MonotonicUs());
            KM3_CHECK(IsStoppedSnapshot(stopped, now, combined));
            KM3_CHECK(host.EmergencyClearReady(now));
        }
        KM3_CHECK_EQ(item1_counts.stops, 1U); KM3_CHECK(host.Close().ok());
    }
}
KM3_TEST(v3_host_write_ack_and_unconfirmed_never_publish_simulator_measured_fields) {
    const auto combined = FieldMask(ValueField::Percent) | FieldMask(ValueField::Enabled);
    for (auto basis : {CompletionBasis::WriteAck, CompletionBasis::Unconfirmed}) {
        for (bool enable_first : {true, false}) {
            auto config = Item1Config(); config.instances[0].completion_basis = basis;
            config.driver_max_pending = 8; config.driver_queue_capacity = 8;
            DriverHost host; auto registration = Item1Registration();
            KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
            std::uint64_t clock = MonotonicUs();
            for (unsigned step = 0; step < 4; ++step) {
                const bool enable_command = (step % 2 == 0) == enable_first;
                auto command = enable_command ? Item1Command(step < 2) : Command();
                command.deadline_mono_us = clock + 1000000;
                if (!enable_command) command.payload.value = step < 2 ? 20.0F : 0.0F;
                KM3_REQUIRE(host.Submit(command).ok()); host.Tick(clock += 1000); Drain(host);
                for (unsigned observation = 0; observation < 2; ++observation) {
                    host.Tick(clock += 1000); DriverSnapshot sample{};
                    KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
                    KM3_CHECK_EQ(sample.measured_fields, 0U);
                    KM3_CHECK(!IsStoppedSnapshot(sample, std::max(clock, MonotonicUs()), combined));
                }
            }
            auto stop = host.RequestStop({1, StopReason::Emergency, clock + 1000000});
            KM3_REQUIRE(stop.ok()); Drain(host); host.Tick(clock += 1000);
            DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
            KM3_CHECK_EQ(sample.measured_fields, 0U);
            KM3_CHECK(!host.EmergencyClearReady(std::max(clock, MonotonicUs())));
            host.Close(); Drain(host); KM3_CHECK(host.Close().ok());
        }
    }
}


namespace {
// All storage used by the optional hook is fixed before Host::Tick. This is a
// progression/order fixture, not a model's physical resend or ramp scheduler.
enum class Item2EventKind { Receive, EnterTick, ExitTick, Submit };
struct Item2Event { Item2EventKind kind; InstanceId instance; };
struct Item2State {
    std::array<Item2Event, 128> events{};
    std::size_t event_count = 0;
    std::array<unsigned, 3> ticks{};
    std::array<std::uint64_t, 3> hook_now{};
    unsigned submits = 0, enables = 0, stops = 0, receives = 0, hal_creates = 0;
    unsigned hook_depth = 0, max_hook_depth = 0;
    bool same_thread = true, overflow = false;
    std::thread::id owner_thread = std::this_thread::get_id();
    void Record(Item2EventKind kind, InstanceId instance) noexcept {
        if (event_count < events.size()) events[event_count++] = {kind, instance};
        else overflow = true;
    }
} item2;
class Item2Driver final : public IDriver {
public:
    explicit Item2Driver(const DriverFactoryContext& context)
        : id_(context.config->instance_id), boot_(context.boot_id), software_(context, kItem1Ops, 2) {}
    Result<CommandTicket> Submit(const DriverCommand& command) override {
        ++item2.submits;
        if (command.operation == kItem1Enable) ++item2.enables;
        item2.Record(Item2EventKind::Submit, id_);
        return software_.Submit(command);
    }
    Result<CommandTicket> RequestStop(const StopRequest&) override {
        ++item2.stops; stop_pending_ = true;
        return Result<CommandTicket>::Ok(kStopTicket);
    }
    Status ReadSnapshot(InstanceId id, DriverSnapshot& out) const override {
        return software_.ReadSnapshot(id, out);
    }
    Result<ResultEvent> PollResult() override {
        if (stop_event_ready_) {
            stop_event_ready_ = false;
            return Result<ResultEvent>::Ok(stop_event_);
        }
        return software_.PollResult();
    }
    // Intentionally omits `override`: this exact fixture compiles against the
    // pre-hook API, where only real Host invocation can make its assertions pass.
    void Tick(std::uint64_t now_mono_us) noexcept {
        ++item2.hook_depth;
        item2.max_hook_depth = std::max(item2.max_hook_depth, item2.hook_depth);
        item2.same_thread = item2.same_thread && item2.owner_thread == std::this_thread::get_id();
        item2.Record(Item2EventKind::EnterTick, id_);
        ++item2.ticks[id_]; item2.hook_now[id_] = now_mono_us;
        if (stop_pending_) {
            stop_pending_ = false;
            stop_event_ = {kStopTicket, id_, boot_, Phase::Confirmed,
                           CompletionBasis::FeedbackReached, ErrorCode::Ok, false, 0, now_mono_us};
            stop_event_ready_ = true;
        }
        item2.Record(Item2EventKind::ExitTick, id_);
        --item2.hook_depth;
    }
    InstanceId Id() const noexcept { return id_; }
private:
    static constexpr CommandTicket kStopTicket = 100000;
    InstanceId id_;
    BootId boot_;
    SoftwareDriver software_;
    bool stop_pending_ = false, stop_event_ready_ = false;
    ResultEvent stop_event_{};
};
Result<IDriver*> CreateItem2(const DriverInstanceConfig&, DriverFactoryContext& context) {
    return Result<IDriver*>::Ok(new Item2Driver(context));
}
void ReceiveItem2(IDriver& driver, const CanFrame&) {
    item2.Record(Item2EventKind::Receive, static_cast<Item2Driver&>(driver).Id());
}
class Item2Can final : public ICanDevice {
public:
    Item2Can() : mock_("item2.can", CanBackend::SocketCan) {}
    DeviceKind Kind() const noexcept override { return mock_.Kind(); }
    const std::string& LogicalName() const noexcept override { return mock_.LogicalName(); }
    Status Open() noexcept override { return mock_.Open(); }
    Status Close() noexcept override { return mock_.Close(); }
    bool IsOpen() const noexcept override { return mock_.IsOpen(); }
    DeviceStatus StatusOf() const override { return mock_.StatusOf(); }
    CanBackend Backend() const noexcept override { return mock_.Backend(); }
    CanCapabilities Capabilities() const override { return mock_.Capabilities(); }
    Status Send(const CanFrame& frame) noexcept override { return mock_.Send(frame); }
    Result<CanFrame> Receive(int timeout_ms) override {
        ++item2.receives; return mock_.Receive(timeout_ms);
    }
    Status SetFilters(const std::vector<CanFilter>& filters) override { return mock_.SetFilters(filters); }
    CanBusStats Stats() const override { return mock_.Stats(); }
    Status RecoverFromBusOff() override { return mock_.RecoverFromBusOff(); }
    MockCanDevice mock_;
};
class Item2Transport final : public HostTransportFactory {
public:
    Item2Can* observer = nullptr;
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override {
        ++item2.hal_creates;
        auto can = std::make_unique<Item2Can>(); observer = can.get();
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::move(can));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override {
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EInvalidConfig);
    }
};
DriverModelRegistration Item2Registration() {
    return {{kDriverApiVersion, "item2_thruster", CreateItem2, FixtureDestroy}, false, "thruster",
            kItem1Ops, 2, nullptr, ReceiveItem2};
}
DeviceConfig Item2Config() {
    auto config = Fixture(); config.mock_buses.clear();
    BusEndpoint endpoint; endpoint.logical = "item2.can"; endpoint.device = "fake-item2-can";
    endpoint.protocol = "raw"; endpoint.baudrate = 500000; config.can.push_back(endpoint);
    for (auto& instance : config.instances) {
        instance.model = "item2_thruster"; instance.bus = endpoint.logical;
    }
    return config;
}
DriverCommand Item2Command(InstanceId id, std::uint64_t clock, bool enable = false) {
    auto command = enable ? Item1Command() : Command(); command.instance_id = id;
    command.deadline_mono_us = clock + 1000000; return command;
}
void CheckItem2Event(std::size_t index, Item2EventKind kind, InstanceId id) {
    KM3_CHECK(index < item2.event_count);
    if (index >= item2.event_count) return;
    KM3_CHECK(item2.events[index].kind == kind);
    KM3_CHECK_EQ(item2.events[index].instance, id);
}
}
KM3_TEST(v3_optional_tick_runs_once_per_instance_serially_without_ordinary_commands) {
    item2 = {}; DriverHost host; Item2Transport transport; auto registration = Item2Registration();
    KM3_REQUIRE(host.Start(Item2Config(), {&registration, 1}, Boot(), &transport).ok());
    KM3_CHECK_EQ(item2.ticks[1] + item2.ticks[2], 0U);
    auto clock = MonotonicUs(); host.Tick(clock += 1000);
    KM3_CHECK_EQ(item2.hal_creates, 1U);
    KM3_CHECK_EQ(host.Stats().endpoint_owner_count, std::uint64_t{1});
    KM3_CHECK_EQ(item2.ticks[1], 1U); KM3_CHECK_EQ(item2.ticks[2], 1U);
    KM3_CHECK_EQ(item2.event_count, std::size_t{4});
    CheckItem2Event(0, Item2EventKind::EnterTick, 1); CheckItem2Event(1, Item2EventKind::ExitTick, 1);
    CheckItem2Event(2, Item2EventKind::EnterTick, 2); CheckItem2Event(3, Item2EventKind::ExitTick, 2);
    KM3_CHECK_EQ(item2.max_hook_depth, 1U); KM3_CHECK_EQ(item2.hook_depth, 0U);
    KM3_CHECK(item2.same_thread); KM3_CHECK(!item2.overflow);
    KM3_CHECK_EQ(item2.hook_now[1], item2.hook_now[2]);
    KM3_CHECK(item2.hook_now[1] >= clock);
    KM3_CHECK(item2.hook_now[1] <= std::max(clock, MonotonicUs()));
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(item2.ticks[1], 2U); KM3_CHECK_EQ(item2.ticks[2], 2U);
    KM3_CHECK_EQ(item2.receives, 2U); KM3_CHECK_EQ(item2.submits, 0U);
    KM3_CHECK_EQ(item2.enables, 0U); KM3_CHECK(transport.observer->mock_.SentFrames().empty());
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(v3_optional_tick_follows_owner_receive_and_precedes_one_ordinary_dispatch) {
    item2 = {}; DriverHost host; Item2Transport transport; auto registration = Item2Registration();
    KM3_REQUIRE(host.Start(Item2Config(), {&registration, 1}, Boot(), &transport).ok());
    auto clock = MonotonicUs();
    auto first = host.Submit(Item2Command(1, clock)), second = host.Submit(Item2Command(2, clock));
    KM3_REQUIRE(first.ok()); KM3_REQUIRE(second.ok());
    CanFrame frame{}; frame.id = 0x321; transport.observer->mock_.InjectRx(frame);
    host.Tick(clock += 1000);
    KM3_CHECK_EQ(item2.receives, 2U); KM3_CHECK_EQ(host.Stats().can_received, std::uint64_t{1});
    KM3_CHECK_EQ(item2.event_count, std::size_t{7});
    CheckItem2Event(0, Item2EventKind::Receive, 1); CheckItem2Event(1, Item2EventKind::Receive, 2);
    CheckItem2Event(2, Item2EventKind::EnterTick, 1); CheckItem2Event(3, Item2EventKind::ExitTick, 1);
    CheckItem2Event(4, Item2EventKind::EnterTick, 2); CheckItem2Event(5, Item2EventKind::ExitTick, 2);
    CheckItem2Event(6, Item2EventKind::Submit, 1);
    KM3_CHECK_EQ(item2.ticks[1], 1U); KM3_CHECK_EQ(item2.ticks[2], 1U);
    KM3_CHECK_EQ(item2.submits, 1U); KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{1});
    KM3_CHECK_EQ(TerminalCount(Drain(host), first.value()), 1U);
    item2.event_count = 0; host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(item2.event_count, std::size_t{5});
    CheckItem2Event(4, Item2EventKind::Submit, 2);
    KM3_CHECK_EQ(item2.submits, 2U); KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{2});
    KM3_CHECK_EQ(TerminalCount(Drain(host), second.value()), 1U);
    KM3_CHECK_EQ(item2.enables, 0U); KM3_CHECK(transport.observer->mock_.SentFrames().empty());
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(v3_optional_tick_rejects_backward_time_without_receiving_or_dispatching) {
    item2 = {}; DriverHost host; Item2Transport transport; auto registration = Item2Registration();
    KM3_REQUIRE(host.Start(Item2Config(), {&registration, 1}, Boot(), &transport).ok());
    auto clock = MonotonicUs() + 1000; host.Tick(clock);
    const auto events = item2.event_count; const auto receives = item2.receives;
    host.Tick(clock - 1);
    KM3_CHECK_EQ(item2.event_count, events); KM3_CHECK_EQ(item2.receives, receives);
    KM3_CHECK_EQ(item2.ticks[1], 1U); KM3_CHECK_EQ(item2.ticks[2], 1U);
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(item2.ticks[1], 2U); KM3_CHECK_EQ(item2.ticks[2], 2U);
    KM3_CHECK_EQ(item2.submits, 0U); KM3_CHECK(host.Close().ok());
}
KM3_TEST(v3_optional_tick_stops_when_close_starts_even_while_results_keep_it_busy) {
    item2 = {}; DriverHost host; Item2Transport transport; auto registration = Item2Registration();
    KM3_REQUIRE(host.Start(Item2Config(), {&registration, 1}, Boot(), &transport).ok());
    auto clock = MonotonicUs(); host.Tick(clock += 1000);
    KM3_REQUIRE(host.Submit(Item2Command(1, clock, true)).ok());
    KM3_CHECK(host.Close().code() == ErrorCode::EDeviceBusy);
    const auto events = item2.event_count;
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(item2.event_count, events);
    KM3_CHECK_EQ(item2.ticks[1], 1U); KM3_CHECK_EQ(item2.ticks[2], 1U);
    KM3_CHECK_EQ(item2.submits, 0U); KM3_CHECK_EQ(item2.enables, 0U);
    KM3_CHECK(host.Submit(Item2Command(1, clock)).code() == ErrorCode::EDeviceOffline);
    Drain(host); KM3_CHECK(host.Close().ok());
    const auto receives = item2.receives;
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(item2.event_count, events); KM3_CHECK_EQ(item2.receives, receives);
    KM3_CHECK_EQ(item2.submits, 0U); KM3_CHECK_EQ(item2.enables, 0U);
}
KM3_TEST(v3_optional_tick_progresses_latched_stop_without_replaying_cancelled_motion_or_enable) {
    item2 = {}; DriverHost host; Item2Transport transport; auto registration = Item2Registration();
    KM3_REQUIRE(host.Start(Item2Config(), {&registration, 1}, Boot(), &transport).ok());
    auto clock = MonotonicUs();
    auto motion = host.Submit(Item2Command(1, clock));
    auto enable = host.Submit(Item2Command(1, clock, true));
    KM3_REQUIRE(motion.ok()); KM3_REQUIRE(enable.ok());
    auto stop = host.RequestStop({1, StopReason::Emergency, clock + 1000000}); KM3_REQUIRE(stop.ok());
    auto before = Drain(host);
    KM3_CHECK_EQ(TerminalCount(before, motion.value()), 1U);
    KM3_CHECK_EQ(TerminalCount(before, enable.value()), 1U);
    KM3_CHECK_EQ(TerminalCount(before, stop.value()), 0U);
    KM3_CHECK_EQ(item2.stops, 1U); KM3_CHECK_EQ(item2.submits, 0U);
    host.Tick(clock += 1000);
    // Host's existing pre-hook result drain observes this bounded progression on
    // the next Tick; no new post-hook drain or dispatch is added for the fixture.
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    const auto after = Drain(host); KM3_CHECK_EQ(TerminalCount(after, stop.value()), 1U);
    bool confirmed = false;
    for (const auto& event : after) if (event.ticket == stop.value() && event.phase == Phase::Confirmed)
        confirmed = true;
    KM3_CHECK(confirmed); KM3_CHECK_EQ(item2.ticks[1], 2U); KM3_CHECK_EQ(item2.ticks[2], 2U);
    KM3_CHECK(host.Submit(Item2Command(1, clock)).code() == ErrorCode::ECommandRejected);
    KM3_CHECK(host.Submit(Item2Command(1, clock, true)).code() == ErrorCode::ECommandRejected);
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(item2.submits, 0U); KM3_CHECK_EQ(item2.enables, 0U);
    KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{0});
    KM3_CHECK_EQ(host.Stats().cancelled, std::uint64_t{2});
    KM3_CHECK(transport.observer->mock_.SentFrames().empty()); KM3_CHECK(host.Close().ok());
}
KM3_TEST(v3_optional_tick_default_keeps_legacy_four_entry_driver_behavior) {
    item1_counts = {}; DriverHost host; auto registration = Item1Registration();
    KM3_REQUIRE(host.Start(Item1Config(), {&registration, 1}, Boot()).ok());
    auto clock = MonotonicUs(); host.Tick(clock += 1000);
    KM3_CHECK_EQ(item1_counts.driver_submits, 0U); KM3_CHECK_EQ(item1_counts.enable_submits, 0U);
    auto command = Item1Command(); command.deadline_mono_us = clock + 1000000;
    auto ticket = host.Submit(command); KM3_REQUIRE(ticket.ok());
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(TerminalCount(Drain(host), ticket.value()), 1U);
    host.Tick(clock = std::max(clock, MonotonicUs()) + 1000);
    KM3_CHECK_EQ(item1_counts.driver_submits, 1U); KM3_CHECK_EQ(item1_counts.enable_submits, 1U);
    KM3_CHECK(host.Close().ok());
}


namespace {
constexpr Operation kItem3RawOperation = static_cast<Operation>(13);
constexpr PayloadKind kItem3RawKind = static_cast<PayloadKind>(6);
const Operation kItem3RawOnly[]{kItem3RawOperation};
unsigned item3_driver_submits = 0;
unsigned item3_driver_creates = 0;
DriverCommand item3_last_command{};
class Item3RecordingDriver final : public IDriver {
public:
    explicit Item3RecordingDriver(DriverFactoryContext& context,
                                  const Operation* operations = kItem3RawOnly, std::size_t count = 1)
        : delegate_(context, operations, count) {}
    Result<CommandTicket> Submit(const DriverCommand& command) override {
        ++item3_driver_submits; item3_last_command = command; return delegate_.Submit(command);
    }
    Result<CommandTicket> RequestStop(const StopRequest& r) override { return delegate_.RequestStop(r); }
    Status ReadSnapshot(InstanceId id, DriverSnapshot& out) const override { return delegate_.ReadSnapshot(id, out); }
    Result<ResultEvent> PollResult() override { return delegate_.PollResult(); }
private:
    SoftwareDriver delegate_;
};
Result<IDriver*> Item3Create(const DriverInstanceConfig&, DriverFactoryContext& context) {
    ++item3_driver_creates; return Result<IDriver*>::Ok(new Item3RecordingDriver(context));
}
DriverModelRegistration Item3Registration() {
    return {{kDriverApiVersion, "fixture_raw", Item3Create, FixtureDestroy}, true,
            "fixture", kItem3RawOnly, 1};
}
DriverCommand Item3RawCommand() {
    DriverCommand c{}; c.instance_id = 1; c.operation = kItem3RawOperation;
    c.deadline_mono_us = MonotonicUs() + 1000000; c.payload.kind = kItem3RawKind;
    return c;
}
}
KM3_TEST(item3_raw_zero_real_host_admission_probe) {
    auto config = Fixture(); config.instances.resize(1); config.instances[0].model = "fixture_raw";
    auto registration = Item3Registration(); DriverHost host; item3_driver_submits = 0;
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
    auto accepted = host.Submit(Item3RawCommand());
    KM3_CHECK(accepted.ok()); host.Tick(MonotonicUs());
    KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{1});
    KM3_CHECK_EQ(item3_driver_submits, 1U);
    Drain(host); KM3_CHECK(host.Close().ok());
}

namespace {
const Operation kItem3MixedOps[]{Operation::SetThrusterPercent, Operation::SetThrusterEnabled,
                                 Operation::SetThrusterRawThrottle};
Result<IDriver*> Item3MixedCreate(const DriverInstanceConfig&, DriverFactoryContext& context) {
    return Result<IDriver*>::Ok(new Item3RecordingDriver(context, kItem3MixedOps, 3));
}
DeviceConfig Item3Config(std::uint16_t limit = 8191) {
    auto c = Fixture(); c.instances.resize(1); c.instances[0].model = "fixture_raw";
    c.instances[0].limits.max_raw_throttle = limit; return c;
}
nlohmann::json Item3Json() {
    // Full parse -> typed DriverInstance -> real Host, without touching a file or physical HAL.
    return {{"schema_version", 2},
        {"bus", {{"mock", nlohmann::json::array({{{"logical", "fixture.bus"},
            {"device", "software:fixture"}, {"protocol", "software"}}})}}},
        {"instances", nlohmann::json::array({{{"instance_id", 1}, {"runtime_id", "thruster.left"},
            {"inventory_id", "fixture.thruster"}, {"model", "fixture_raw"}, {"bus", "fixture.bus"},
            {"address", 1}, {"limits", {{"max_percent", 80}, {"max_climb_speed_mps", 1}}},
            {"max_age_ms", 1000}, {"stop_policy_approved", true},
            {"completion_basis", "feedback_reached"}}})}};
}
void Item3ExpectNoDispatch(DriverHost& host, const DriverCommand& command) {
    const auto calls = item3_driver_submits;
    const auto dispatched = host.Stats().dispatched;
    KM3_CHECK(!host.Submit(command).ok()); host.Tick(MonotonicUs());
    KM3_CHECK_EQ(host.Stats().dispatched, dispatched);
    KM3_CHECK_EQ(item3_driver_submits, calls);
    // Reclaim any wrongly accepted ticket in a mutant; do not mask a guard failure with queue saturation.
    Drain(host);
}
}
KM3_TEST(item3_json_limit_changes_real_host_dispatch_and_preserves_integer_payload) {
    // Same command, same JSON except one limit, checked at the actual injected driver.
    for (std::uint16_t requested : {std::uint16_t{0}, std::uint16_t{1}, std::uint16_t{8191}}) {
        for (int limit : {-1, 0, 1, 8190, 8191}) {
            auto j = Item3Json();
            if (limit >= 0) j["instances"][0]["limits"]["max_raw_throttle"] = limit;
            auto loaded = LoadConfigText(j.dump()); KM3_REQUIRE(loaded.ok());
            const auto expected_limit = limit < 0 ? 0 : limit;
            KM3_CHECK_EQ(loaded.value().instances[0].limits.max_raw_throttle, expected_limit);
            KM3_REQUIRE(ValidateDriverConfig(loaded.value()).ok());
            auto registration = Item3Registration(); DriverHost host; item3_driver_submits = 0;
            KM3_REQUIRE(host.Start(loaded.value(), {&registration, 1}, Boot()).ok());
            KM3_CHECK_EQ(host.Capabilities()[0].limits.max_raw_throttle, expected_limit);
            auto command = Item3RawCommand(); command.payload.raw_throttle = requested;
            auto accepted = host.Submit(command);
            const bool allowed = requested <= expected_limit;
            KM3_CHECK_EQ(accepted.ok(), allowed); host.Tick(MonotonicUs());
            KM3_CHECK_EQ(item3_driver_submits, allowed ? 1U : 0U);
            KM3_CHECK_EQ(host.Stats().dispatched, allowed ? std::uint64_t{1} : std::uint64_t{0});
            if (allowed) {
                KM3_CHECK_EQ(item3_last_command.operation, Operation::SetThrusterRawThrottle);
                KM3_CHECK_EQ(item3_last_command.payload.kind, PayloadKind::RawThrottle);
                KM3_CHECK_EQ(item3_last_command.payload.raw_throttle, requested);
                KM3_CHECK_EQ(item3_last_command.payload.value, 0.0F);
                DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
                KM3_CHECK_EQ(sample.target_fields, FieldMask(ValueField::RawThrottle));
                KM3_CHECK_EQ(sample.target.raw_throttle, requested);
                KM3_CHECK_EQ(sample.measured_fields, FieldMask(ValueField::RawThrottle));
                KM3_CHECK_EQ(sample.measured.raw_throttle, requested);
                KM3_CHECK(ValidateSnapshot(sample).ok());
            }
            Drain(host); KM3_CHECK(host.Close().ok());
        }
    }
}
KM3_TEST(item3_host_rejects_invalid_raw_before_injected_driver_and_requires_capability) {
    auto registration = Item3Registration(); DriverHost host; item3_driver_submits = 0;
    KM3_REQUIRE(host.Start(Item3Config(), {&registration, 1}, Boot()).ok());
    auto good = Item3RawCommand(); good.payload.raw_throttle = 1;
    for (std::uint16_t raw : {std::uint16_t{8192}, std::uint16_t{65535}}) {
        auto c = good; c.payload.raw_throttle = raw; Item3ExpectNoDispatch(host, c);
    }
    for (auto kind : {PayloadKind::None, PayloadKind::Percent, PayloadKind::Enabled, PayloadKind::Channel}) {
        auto c = good; c.payload.kind = kind; Item3ExpectNoDispatch(host, c);
    }
    for (unsigned fault = 0; fault < 8; ++fault) {
        auto c = good;
        if (fault == 0) c.payload.direction = Direction::Down;
        if (fault == 1) c.payload.value = 1;
        if (fault == 2) c.payload.enabled = true;
        if (fault == 3) c.payload.channel = 1;
        if (fault == 4) c.instance_id = 0;
        if (fault == 5) c.instance_id = 99;
        if (fault == 6) c.deadline_mono_us = 0;
        if (fault == 7) c.deadline_mono_us = MonotonicUs() - 1;
        Item3ExpectNoDispatch(host, c);
    }
    KM3_CHECK_EQ(item3_driver_submits, 0U); KM3_CHECK(host.Close().ok());
    auto reduced = Item3Config(1); DriverHost lower; item3_driver_submits = 0;
    KM3_REQUIRE(lower.Start(reduced, {&registration, 1}, Boot()).ok());
    auto c = good; c.payload.raw_throttle = 2; Item3ExpectNoDispatch(lower, c);
    KM3_CHECK(lower.Close().ok());
    for (std::uint16_t limit : {std::uint16_t{8192}, std::uint16_t{65535}}) {
        auto config = Item3Config(limit); const auto creates = item3_driver_creates;
        DriverHost invalid; KM3_CHECK(!invalid.Start(config, {&registration, 1}, Boot()).ok());
        KM3_CHECK_EQ(item3_driver_creates, creates); KM3_CHECK(invalid.Close().ok());
    }
    // Default registrations stay opted out, even raw=0 and an otherwise valid explicit limit.
    auto config = Fixture(); config.instances[0].limits.max_raw_throttle = 8191;
    DriverHost defaults; KM3_REQUIRE(defaults.Start(config, Registry(), Boot()).ok());
    for (const auto& cap : defaults.Capabilities())
        KM3_CHECK(std::find(cap.operations.begin(), cap.operations.end(), Operation::SetThrusterRawThrottle) == cap.operations.end());
    c = Item3RawCommand(); KM3_CHECK_EQ(defaults.Submit(c).code(), ErrorCode::ECommandRejected);
    defaults.Tick(MonotonicUs()); KM3_CHECK_EQ(defaults.Stats().dispatched, std::uint64_t{0});
    KM3_CHECK(defaults.Close().ok());
    // A SoftwareDriver also requires its own opt-in, independently of Host validation.
    auto direct = Item3Config(); std::uint64_t clock = MonotonicUs();
    DriverFactoryContext context{&direct.instances[0], Boot(), nullptr, nullptr, &clock};
    const Operation percent_only[]{Operation::SetThrusterPercent};
    SoftwareDriver opted_out(context, percent_only, 1);
    KM3_CHECK_EQ(opted_out.Submit(c).code(), ErrorCode::ECommandRejected);
}
KM3_TEST(item3_combined_raw_percent_enable_feedback_persists_and_stop_clears_union) {
    for (bool raw_first : {false, true}) {
        auto config = Item3Config(); auto registration = Item3Registration();
        registration.factory.create = Item3MixedCreate; registration.operations = kItem3MixedOps;
        registration.operation_count = 3;
        DriverHost host; KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
        // Normal-progress fixture clock must never follow a future Tick with a
        // raw clock reading that can still be behind it. Backward Tick is rejected.
        std::uint64_t previous_tick = 0;
        const auto advance_tick = [&]() {
            previous_tick = std::max(previous_tick, MonotonicUs()) + 1;
            host.Tick(previous_tick);
        };
        const auto fields = FieldMask(ValueField::Percent) | FieldMask(ValueField::Enabled) |
                            FieldMask(ValueField::RawThrottle);
        advance_tick();
        DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
        KM3_CHECK_EQ(sample.measured_fields, fields); // Initial known zero includes all registered fields.
        for (unsigned step = 0; step < 3; ++step) {
            const unsigned axis = raw_first ? 2 - step : step;
            auto command = axis == 0 ? Command() : axis == 1 ? Item1Command(true) : Item3RawCommand();
            if (axis == 2) command.payload.raw_throttle = 8191;
            KM3_REQUIRE(host.Submit(command).ok()); advance_tick(); Drain(host);
            KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
            const auto target_field = axis == 0 ? FieldMask(ValueField::Percent) :
                axis == 1 ? FieldMask(ValueField::Enabled) : FieldMask(ValueField::RawThrottle);
            KM3_CHECK_EQ(sample.target_fields, target_field);
            KM3_CHECK_EQ(sample.measured_fields, fields);
        }
        for (unsigned step = 0; step < 2; ++step) {
            advance_tick(); KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
            KM3_CHECK_EQ(sample.measured_fields, fields); KM3_CHECK_EQ(sample.measured.percent, 20.0F);
            KM3_CHECK(sample.measured.enabled); KM3_CHECK_EQ(sample.measured.raw_throttle, 8191U);
            KM3_CHECK(!IsStoppedSnapshot(sample, MonotonicUs(), fields));
        }
        // Zero raw only changes raw; the other two measured fields remain active.
        KM3_REQUIRE(host.Submit(Item3RawCommand()).ok()); advance_tick(); Drain(host);
        KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
        KM3_CHECK_EQ(sample.measured.raw_throttle, 0U); KM3_CHECK(sample.measured.enabled);
        KM3_CHECK_EQ(sample.measured.percent, 20.0F); KM3_CHECK(!IsStoppedSnapshot(sample, MonotonicUs(), fields));
        auto raw = Item3RawCommand(); raw.payload.raw_throttle = 1;
        KM3_REQUIRE(host.Submit(raw).ok()); advance_tick(); Drain(host);
        KM3_REQUIRE(host.RequestStop({1, StopReason::Emergency, MonotonicUs() + 1000000}).ok()); Drain(host);
        KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
        KM3_CHECK_EQ(sample.target_fields, fields); KM3_CHECK_EQ(sample.measured_fields, fields);
        KM3_CHECK_EQ(sample.measured.raw_throttle, 0U); KM3_CHECK_EQ(sample.measured.percent, 0.0F);
        KM3_CHECK(!sample.measured.enabled); KM3_CHECK(IsStoppedSnapshot(sample, MonotonicUs(), fields));
        KM3_CHECK(host.EmergencyClearReady(MonotonicUs())); KM3_CHECK(host.Close().ok());
    }
}
KM3_TEST(item3_write_ack_and_unconfirmed_raw_target_never_becomes_measured) {
    for (auto basis : {CompletionBasis::WriteAck, CompletionBasis::Unconfirmed}) {
        auto config = Item3Config(); config.instances[0].completion_basis = basis;
        auto registration = Item3Registration(); DriverHost host;
        KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
        auto command = Item3RawCommand(); command.payload.raw_throttle = 8191;
        KM3_REQUIRE(host.Submit(command).ok()); host.Tick(MonotonicUs());
        DriverSnapshot sample{};
        for (unsigned i = 0; i < 2; ++i) {
            KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
            KM3_CHECK_EQ(sample.target_fields, FieldMask(ValueField::RawThrottle));
            KM3_CHECK_EQ(sample.target.raw_throttle, 8191U); KM3_CHECK_EQ(sample.measured_fields, 0U);
            KM3_CHECK(!IsStoppedSnapshot(sample, MonotonicUs(), FieldMask(ValueField::RawThrottle)));
            host.Tick(MonotonicUs() + 1);
        }
        host.Tick(command.deadline_mono_us); Drain(host); KM3_CHECK(host.Close().ok());
    }
}
KM3_TEST(item3_stop_predicate_requires_raw_zero_and_all_original_measured_guards) {
    const auto raw_field = FieldMask(ValueField::RawThrottle);
    const auto fields = raw_field | FieldMask(ValueField::Percent) | FieldMask(ValueField::Enabled);
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(kItem3RawOnly, 1), raw_field);
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(kItem3MixedOps, 3), fields);
    for (auto unsupported : {Operation::SetLiftPositionMm, Operation::StopLift, Operation::SetRelayChannel,
                             static_cast<Operation>(255)}) {
        const Operation first[]{unsupported, Operation::SetThrusterRawThrottle};
        const Operation last[]{Operation::SetThrusterRawThrottle, unsupported};
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(first, 2), 0U);
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(last, 2), 0U);
    }
    DriverSnapshot good{}; good.instance_id = 1; good.boot_id = Boot(); good.sample_seq = 1;
    good.sample_mono_us = good.received_mono_us = 1000; good.max_age_ms = 10;
    good.timestamp_source = TimestampSource::HostReceive; good.validity = Validity::Valid;
    good.measured_fields = fields;
    KM3_CHECK(IsStoppedSnapshot(good, 2000, fields));
    for (std::uint16_t raw : {std::uint16_t{1}, std::uint16_t{8191}}) {
        auto s = good; s.measured.raw_throttle = raw;
        KM3_CHECK(ValidateSnapshot(s).ok()); KM3_CHECK(!IsStoppedSnapshot(s, 2000, fields));
    }
    for (unsigned fault = 0; fault < 15; ++fault) {
        auto s = good;
        if (fault == 0) s.measured_fields &= ~raw_field;
        if (fault == 1) { s.measured_fields &= ~raw_field; s.target_fields = raw_field; }
        if (fault == 2) s.validity = Validity::Stale;
        if (fault == 3) s.validity = Validity::Missing;
        if (fault == 4) s.validity = Validity::Fault;
        if (fault == 5) s.error = ErrorCode::EDeviceError;
        if (fault == 6) s.max_age_ms = 0;
        if (fault == 7) s.sample_seq = 0;
        if (fault == 8) s.boot_id = {};
        if (fault == 9) s.measured.percent = 1;
        if (fault == 10) s.measured.enabled = true;
        if (fault == 11) s.measured_fields &= ~FieldMask(ValueField::Percent);
        if (fault == 12) s.measured_fields &= ~FieldMask(ValueField::Enabled);
        if (fault == 13) s.measured.raw_throttle = 8192;
        if (fault == 14) s.measured_fields |= 1U << 14U;
        KM3_CHECK(!IsStoppedSnapshot(s, 2000, fields));
    }
    KM3_CHECK(!IsStoppedSnapshot(good, 11001, fields));
    KM3_CHECK(!IsStoppedSnapshot(good, 999, fields));
    KM3_CHECK(!IsStoppedSnapshot(good, 2000, 0));
    // Missing raw bit never turns ignored bytes (even zero) into independent measurement.
    auto s = good; s.measured_fields &= ~raw_field; s.measured.raw_throttle = 0;
    KM3_CHECK(ValidateSnapshot(s).ok()); KM3_CHECK(!IsStoppedSnapshot(s, 2000, fields));
}

// Integration: add #include "km3/candidate_stop_evidence.hpp" to existing includes;
// append BEFORE existing KM3_TEST_MAIN(), preserving every original Host case.
KM3_TEST(candidate_stop_evidence_cannot_remove_live_lift_relay_clear_blockers) {
    for (unsigned mask : {1U, 2U, 3U}) {
        const auto config = WithClearBlockers(mask);
        for (const auto& instance : config.instances) {
            if (instance.model != "fixture_lift" && instance.model != "fixture_relay") { continue; }
            CandidateStopPolicy policy{};
            policy.kind = instance.model == "fixture_lift" ? CandidateStopKind::LiftHold :
                CandidateStopKind::RelaySafeOutputs;
            policy.approved = true; policy.policy_revision = 42; policy.dwell_us = 1000;
            CandidateStopBinding binding{};
            binding.expected_boot_id = Boot(); binding.expected_instance_id = instance.instance_id;
            CandidateStopEvidence evidence{};
            evidence.source = CandidateStopSource::IndependentFeedback;
            evidence.boot_id = binding.expected_boot_id; evidence.instance_id = instance.instance_id;
            evidence.sample_seq = 1; evidence.sample_mono_us = 1000; evidence.received_mono_us = 1000;
            evidence.max_age_ms = 10; evidence.policy_revision = 42; evidence.validity = Validity::Valid;
            if (policy.kind == CandidateStopKind::LiftHold) {
                evidence.evidence_fields = CandidateStopFieldMask(CandidateStopField::Velocity) |
                    CandidateStopFieldMask(CandidateStopField::Position) |
                    CandidateStopFieldMask(CandidateStopField::MotionInactive);
                evidence.motion_inactive = true;
            } else {
                policy.relay_declared_mask[0] = 2; policy.relay_required_mask[0] = 2;
                evidence.evidence_fields = CandidateStopFieldMask(CandidateStopField::RelayOutputs);
                evidence.relay_required_mask[0] = 2; evidence.relay_measured_safe_mask[0] = 2;
            }
            CandidateStopEvaluator evaluator{};
            KM3_CHECK(!evaluator.Evaluate(policy, binding, evidence, 1000));
            evidence.sample_seq = 2; evidence.sample_mono_us = 2000; evidence.received_mono_us = 2000;
            KM3_REQUIRE(evaluator.Evaluate(policy, binding, evidence, 2000));
        }
        DriverHost host;
        KM3_REQUIRE(host.Start(config, ClearBlockerRegistry(), Boot()).ok());
        StopAndProveFreshFeedback(host, config);
        const auto& blockers = host.EmergencyClearBlockers();
        KM3_CHECK_EQ(blockers.size(), static_cast<std::size_t>((mask & 1U ? 1 : 0) +
                                                            (mask & 2U ? 1 : 0)));
        if (mask & 1U) { KM3_CHECK_EQ(blockers.front(), std::string("lift.extra:no_stop_predicate")); }
        if (mask & 2U) { KM3_CHECK_EQ(blockers.back(), std::string("relay.extra:no_stop_predicate")); }
        KM3_CHECK(!host.EmergencyClearReady(MonotonicUs() + 1));
        KM3_CHECK(!host.ClearEmergencyLatch(MonotonicUs() + 1, MonotonicUs() + 1000000).ok());
        KM3_REQUIRE(host.Close().ok());
    }
}

KM3_TEST_MAIN()

KM3_TEST(v3_dual_unit_simulator_stop_holds_known_mm_through_heartbeat) {
    auto config = TypedConfig(); std::uint64_t clock = 1000;
    static const Operation operations[]{Operation::SetLiftPositionMm, Operation::SetLiftPositionDeg, Operation::StopLift};
    DriverFactoryContext context{&config.instances[0], Boot(), nullptr, nullptr, &clock};
    SoftwareDriver driver(context, operations, 3);
    DriverCommand move{}; move.instance_id = 1; move.deadline_mono_us = clock + 1000000;
    move.operation = Operation::SetLiftPositionMm; move.payload.kind = PayloadKind::Position; move.payload.value = 12;
    KM3_REQUIRE(driver.Submit(move).ok());
    for (unsigned event = 0; event < 3; ++event) KM3_REQUIRE(driver.PollResult().ok());
    DriverSnapshot before{}; KM3_REQUIRE(driver.ReadSnapshot(1, before).ok());
    KM3_CHECK_EQ(before.measured.position_mm, 12.0F);
    KM3_REQUIRE(driver.RequestStop({1, StopReason::Emergency, clock + 1000000}).ok());
    for (unsigned observation = 0; observation < 2; ++observation) {
        if (observation) ++clock;
        DriverSnapshot stopped{}; KM3_REQUIRE(driver.ReadSnapshot(1, stopped).ok());
        KM3_CHECK_EQ(stopped.target_fields, FieldMask(ValueField::PositionMm));
        KM3_CHECK_EQ(stopped.measured_fields, FieldMask(ValueField::PositionMm));
        KM3_CHECK_EQ(stopped.target.position_mm, 12.0F);
        KM3_CHECK_EQ(stopped.measured.position_mm, 12.0F);
        if (observation) KM3_CHECK(stopped.sample_seq > before.sample_seq);
    }
}

KM3_TEST(v3_simulator_legacy_family_priority_selects_climb_before_percent_and_lift) {
    auto config = Fixture(); std::uint64_t clock = 1000;
    static const Operation operations[]{Operation::SetLiftPositionMm, Operation::SetThrusterPercent, Operation::Climb};
    DriverFactoryContext context{&config.instances[0], Boot(), nullptr, nullptr, &clock};
    SoftwareDriver driver(context, operations, 3);
    KM3_REQUIRE(driver.RequestStop({1, StopReason::Emergency, clock + 1000000}).ok());
    DriverSnapshot stopped{}; KM3_REQUIRE(driver.ReadSnapshot(1, stopped).ok());
    KM3_CHECK_EQ(stopped.target_fields, FieldMask(ValueField::SpeedMps));
    KM3_CHECK_EQ(stopped.measured_fields, FieldMask(ValueField::SpeedMps));
}

KM3_TEST(v3_simulator_position_and_raw_stop_preserves_each_unit_in_either_order) {
    for (auto basis : {CompletionBasis::FeedbackReached, CompletionBasis::WriteAck, CompletionBasis::Unconfirmed}) {
        for (bool mm : {true, false}) for (bool position_first : {true, false}) {
            auto config = Fixture(); config.instances[0].completion_basis = basis;
            config.instances[0].limits.max_raw_throttle = 8191;
            std::uint64_t clock = 1000;
            const Operation position_op = mm ? Operation::SetLiftPositionMm : Operation::SetLiftPositionDeg;
            const Operation operations[]{position_op, Operation::SetThrusterRawThrottle};
            DriverFactoryContext context{&config.instances[0], Boot(), nullptr, nullptr, &clock};
            SoftwareDriver driver(context, operations, 2);
            DriverCommand position{}; position.instance_id = 1; position.deadline_mono_us = clock + 1000000;
            position.operation = position_op; position.payload.kind = PayloadKind::Position; position.payload.value = 12;
            DriverCommand raw{}; raw.instance_id = 1; raw.deadline_mono_us = position.deadline_mono_us;
            raw.operation = Operation::SetThrusterRawThrottle; raw.payload.kind = PayloadKind::RawThrottle;
            raw.payload.raw_throttle = 37;
            for (unsigned step = 0; step < 2; ++step) {
                KM3_REQUIRE(driver.Submit((step == 0) == position_first ? position : raw).ok());
                while (driver.PollResult().ok()) {}
            }
            KM3_REQUIRE(driver.RequestStop({1, StopReason::Emergency, clock + 1000000}).ok());
            const auto position_field = FieldMask(mm ? ValueField::PositionMm : ValueField::PositionDeg);
            const auto fields = position_field | FieldMask(ValueField::RawThrottle);
            std::uint64_t previous_seq = 0;
            for (unsigned observation = 0; observation < 2; ++observation) {
                if (observation) ++clock;
                DriverSnapshot sample{}; KM3_REQUIRE(driver.ReadSnapshot(1, sample).ok());
                if (observation && basis == CompletionBasis::FeedbackReached) KM3_CHECK(sample.sample_seq > previous_seq);
                previous_seq = sample.sample_seq;
                KM3_CHECK_EQ(sample.target_fields, fields);
                KM3_CHECK_EQ(mm ? sample.target.position_mm : sample.target.position_deg, 12.0F);
                KM3_CHECK_EQ(sample.target.raw_throttle, 0U);
                if (basis == CompletionBasis::FeedbackReached) {
                    KM3_CHECK_EQ(sample.measured_fields, fields);
                    KM3_CHECK_EQ(mm ? sample.measured.position_mm : sample.measured.position_deg, 12.0F);
                    KM3_CHECK_EQ(sample.measured.raw_throttle, 0U);
                } else {
                    KM3_CHECK_EQ(sample.measured_fields, 0U);
                }
            }
        }
    }
}

namespace {
constexpr Operation kItem4Clear = static_cast<Operation>(14);
constexpr Operation kItem4Ops[]{Operation::Climb, kItem4Clear};
unsigned item4_submits = 0, item4_clears = 0, item4_stops = 0;
Validity item4_snapshot_override = Validity::Unknown;
class Item4Driver final : public IDriver {
public:
    explicit Item4Driver(const DriverFactoryContext& context) : delegate_(context, kItem4Ops, 2) {}
    Result<CommandTicket> Submit(const DriverCommand& command) override {
        ++item4_submits; if (command.operation == kItem4Clear) ++item4_clears;
        return delegate_.Submit(command);
    }
    Result<CommandTicket> RequestStop(const StopRequest& request) override {
        ++item4_stops; return delegate_.RequestStop(request);
    }
    Status ReadSnapshot(InstanceId id, DriverSnapshot& out) const override {
        auto status = delegate_.ReadSnapshot(id, out);
        if (status.ok() && item4_snapshot_override != Validity::Unknown) {
            out.validity = item4_snapshot_override;
            if (out.validity == Validity::Fault) out.error = ErrorCode::EVerifyFailed;
        }
        return status;
    }
    Result<ResultEvent> PollResult() override { return delegate_.PollResult(); }
private:
    SoftwareDriver delegate_;
};
Result<IDriver*> Item4Create(const DriverInstanceConfig&, DriverFactoryContext& context) {
    return Result<IDriver*>::Ok(new Item4Driver(context));
}
DriverModelRegistration Item4Registration(bool declared = true) {
    return {{kDriverApiVersion, "fixture_clear", Item4Create, FixtureDestroy}, true,
            "fixture", kItem4Ops, declared ? 2U : 1U};
}
DeviceConfig Item4Config() {
    auto config = Fixture(); config.instances.resize(1); config.instances[0].model = "fixture_clear";
    return config;
}
DriverCommand Item4Command() {
    DriverCommand c{}; c.instance_id = 1; c.operation = kItem4Clear;
    c.deadline_mono_us = MonotonicUs() + 1000000; c.payload.kind = PayloadKind::None; return c;
}
DriverCommand Item4Move() { auto c = Command(2); c.instance_id = 1; return c; }
void Item4Reset() {
    item4_submits = item4_clears = item4_stops = 0;
    item4_snapshot_override = Validity::Unknown;
}
}
KM3_TEST(item4_clear_real_host_baseline_compatible_dispatch_probe) {
    Item4Reset(); auto config = Item4Config(); auto registration = Item4Registration(); DriverHost host;
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
    auto accepted = host.Submit(Item4Command()); KM3_CHECK(accepted.ok());
    host.Tick(MonotonicUs());
    KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{1});
    KM3_CHECK_EQ(item4_clears, 1U); KM3_CHECK_EQ(item4_stops, 0U);
    Drain(host); KM3_CHECK(host.Close().ok());
}
KM3_TEST(item4_clear_baseline_compatible_stop_field_probe) {
    const Operation clear_only[]{kItem4Clear};
    const Operation reverse[]{kItem4Clear, Operation::Climb};
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(clear_only, 1), 0U);
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(kItem4Ops, 2), FieldMask(ValueField::SpeedMps));
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(reverse, 2), FieldMask(ValueField::SpeedMps));
}

namespace {
void Item4ExpectRejected(DriverHost& host, const DriverCommand& command) {
    const auto calls = item4_submits, clears = item4_clears, stops = item4_stops;
    const auto dispatched = host.Stats().dispatched, stop_requests = host.Stats().stop_requests;
    KM3_CHECK(!host.Submit(command).ok()); host.Tick(MonotonicUs());
    KM3_CHECK_EQ(host.Stats().dispatched, dispatched);
    KM3_CHECK_EQ(host.Stats().stop_requests, stop_requests);
    KM3_CHECK_EQ(item4_submits, calls); KM3_CHECK_EQ(item4_clears, clears);
    KM3_CHECK_EQ(item4_stops, stops); Drain(host);
}
}
KM3_TEST(item4_clear_host_rejects_dirty_expired_and_undeclared_without_dispatch) {
    Item4Reset(); auto config = Item4Config(); auto registration = Item4Registration(); DriverHost host;
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
    for (auto kind : {PayloadKind::Percent, PayloadKind::Climb, PayloadKind::Enabled,
                      PayloadKind::Position, PayloadKind::Channel, PayloadKind::RawThrottle,
                      static_cast<PayloadKind>(255)}) {
        auto c = Item4Command(); c.payload.kind = kind; Item4ExpectRejected(host, c);
    }
    for (float value : {1.0F, -1.0F, std::numeric_limits<float>::quiet_NaN(),
                        std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        auto c = Item4Command(); c.payload.value = value; Item4ExpectRejected(host, c);
    }
    for (auto direction : {Direction::Down, static_cast<Direction>(255)}) {
        auto c = Item4Command(); c.payload.direction = direction; Item4ExpectRejected(host, c);
    }
    auto c = Item4Command(); c.payload.enabled = true; Item4ExpectRejected(host, c);
    c = Item4Command(); c.payload.channel = 1; Item4ExpectRejected(host, c);
    c = Item4Command(); c.payload.raw_throttle = 1; Item4ExpectRejected(host, c);
    c = Item4Command(); c.instance_id = 0; Item4ExpectRejected(host, c);
    for (auto deadline : {std::uint64_t{0}, std::uint64_t{1}, MonotonicUs()}) {
        c = Item4Command(); c.deadline_mono_us = deadline; Item4ExpectRejected(host, c);
    }
    KM3_CHECK(host.Close().ok());
    registration = Item4Registration(false);
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
    KM3_CHECK(std::find(host.Capabilities()[0].operations.begin(), host.Capabilities()[0].operations.end(),
                        kItem4Clear) == host.Capabilities()[0].operations.end());
    Item4ExpectRejected(host, Item4Command()); KM3_CHECK(host.Close().ok());
    registration = Item4Registration();
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
    c = Item4Command(); auto pending = host.Submit(c); KM3_REQUIRE(pending.ok());
    host.Tick(c.deadline_mono_us + 1);
    KM3_CHECK_EQ(item4_clears, 0U); KM3_CHECK_EQ(item4_stops, 0U);
    const auto events = Drain(host); KM3_CHECK_EQ(TerminalCount(events, pending.value()), 1U);
    bool expired = false;
    for (const auto& e : events) if (e.ticket == pending.value() && e.phase == Phase::Failed) {
        expired = e.error == ErrorCode::ECommandTimeout;
    }
    KM3_CHECK(expired); KM3_CHECK(host.Close().ok());
}
KM3_TEST(item4_clear_has_own_ordinary_ticket_once_and_never_replays_on_lifecycle) {
    Item4Reset(); auto config = Item4Config(); config.instances[0].stop_policy_approved = false;
    auto registration = Item4Registration(); DriverHost host;
    CommandTicket previous = 0;
    for (unsigned lifecycle = 0; lifecycle < 2; ++lifecycle) {
        KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
        const auto before = item4_clears;
        for (unsigned n = 0; n < 3; ++n) host.Tick(MonotonicUs());
        KM3_CHECK_EQ(item4_clears, before); KM3_CHECK_EQ(item4_stops, 0U);
        if (!lifecycle) {
            auto move = host.Submit(Item4Move()); KM3_REQUIRE(move.ok());
            host.Tick(MonotonicUs()); KM3_CHECK_EQ(TerminalCount(Drain(host), move.value()), 1U);
            const auto first = host.Submit(Item4Command()), second = host.Submit(Item4Command());
            KM3_REQUIRE(first.ok()); KM3_REQUIRE(second.ok());
            KM3_CHECK(first.value() != second.value()); KM3_CHECK(first.value() != move.value());
            KM3_CHECK_EQ(item4_clears, 0U); previous = second.value();
            host.Tick(MonotonicUs()); KM3_CHECK_EQ(item4_clears, 1U);
            auto events = Drain(host); KM3_CHECK_EQ(TerminalCount(events, first.value()), 1U);
            KM3_CHECK_EQ(TerminalCount(events, second.value()), 0U);
            host.Tick(MonotonicUs()); KM3_CHECK_EQ(item4_clears, 2U);
            events = Drain(host); KM3_CHECK_EQ(TerminalCount(events, second.value()), 1U);
            for (unsigned n = 0; n < 3; ++n) host.Tick(MonotonicUs());
            KM3_CHECK_EQ(item4_submits, 3U); KM3_CHECK_EQ(item4_clears, 2U);
            DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
            KM3_CHECK_EQ(sample.target_fields, 0U);
            KM3_CHECK_EQ(sample.measured_fields, FieldMask(ValueField::SpeedMps));
            KM3_CHECK_EQ(sample.measured.speed_mps, 0.5F);
        } else {
            auto pending = host.Submit(Item4Command()); KM3_REQUIRE(pending.ok());
            KM3_CHECK(pending.value() > previous);
            KM3_CHECK_EQ(host.Close().code(), ErrorCode::EDeviceBusy);
            host.Tick(MonotonicUs()); KM3_CHECK_EQ(item4_clears, before);
            KM3_CHECK_EQ(TerminalCount(Drain(host), pending.value()), 1U);
        }
        KM3_CHECK(host.Close().ok()); host.Tick(MonotonicUs());
        KM3_CHECK_EQ(item4_clears, 2U); KM3_CHECK_EQ(item4_stops, 0U);
        KM3_CHECK_EQ(host.Stats().stop_requests, std::uint64_t{0});
    }
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
    host.Tick(MonotonicUs()); KM3_CHECK_EQ(item4_clears, 2U); KM3_CHECK(host.Close().ok());
}
KM3_TEST(item4_clear_preserves_simulated_outputs_and_ack_is_not_alarm_feedback) {
    const Operation operations[]{Operation::SetThrusterPercent, Operation::SetThrusterEnabled,
                                 Operation::SetThrusterRawThrottle, kItem4Clear};
    const auto fields = FieldMask(ValueField::Percent) | FieldMask(ValueField::Enabled) |
                        FieldMask(ValueField::RawThrottle);
    for (auto basis : {CompletionBasis::FeedbackReached, CompletionBasis::WriteAck, CompletionBasis::Unconfirmed}) {
        auto config = Item4Config().instances[0]; config.completion_basis = basis;
        config.limits.max_raw_throttle = 8191;
        std::uint64_t clock = MonotonicUs(); DriverFactoryContext context{&config, Boot(), nullptr, nullptr, &clock};
        SoftwareDriver driver(context, operations, 4); CommandTicket last = 0;
        for (auto operation : {Operation::SetThrusterPercent, Operation::SetThrusterEnabled,
                               Operation::SetThrusterRawThrottle}) {
            auto c = Item4Command(); c.operation = operation; c.deadline_mono_us = clock + 1000000;
            if (operation == Operation::SetThrusterPercent) { c.payload.kind = PayloadKind::Percent; c.payload.value = 37; }
            if (operation == Operation::SetThrusterEnabled) { c.payload.kind = PayloadKind::Enabled; c.payload.enabled = true; }
            if (operation == Operation::SetThrusterRawThrottle) { c.payload.kind = PayloadKind::RawThrottle; c.payload.raw_throttle = 1234; }
            const auto ticket = driver.Submit(c); KM3_REQUIRE(ticket.ok()); last = ticket.value();
            while (driver.PollResult().ok()) {}
        }
        const auto clear = driver.Submit(Item4Command()); KM3_REQUIRE(clear.ok());
        KM3_CHECK(clear.value() != last);
        bool ack = false;
        while (true) {
            auto event = driver.PollResult(); if (!event.ok()) break;
            KM3_CHECK_EQ(event.value().ticket, clear.value());
            if (event.value().phase == Phase::Confirmed) {
                ack = true; KM3_CHECK_EQ(event.value().completion_basis, basis);
            }
        }
        KM3_CHECK_EQ(ack, basis != CompletionBasis::Unconfirmed);
        for (unsigned n = 0; n < 2; ++n) {
            if (n) ++clock;
            DriverSnapshot sample{}; KM3_REQUIRE(driver.ReadSnapshot(1, sample).ok());
            KM3_CHECK_EQ(sample.target_fields, 0U);
            if (basis == CompletionBasis::FeedbackReached) {
                KM3_CHECK_EQ(sample.measured_fields, fields);
                KM3_CHECK_EQ(sample.measured.percent, 37.0F);
                KM3_CHECK(sample.measured.enabled); KM3_CHECK_EQ(sample.measured.raw_throttle, 1234U);
                KM3_CHECK(!IsStoppedSnapshot(sample, clock, fields));
            } else {
                KM3_CHECK_EQ(sample.measured_fields, 0U);
                KM3_CHECK(!IsStoppedSnapshot(sample, clock, fields));
            }
            // A write receipt has no alarm-status value or independent alarm-clear proof.
            KM3_CHECK(!sample.has_manufacturer_error);
        }
    }
}
KM3_TEST(item4_clear_rejected_in_hard_and_confirmed_recoverable_latches) {
    for (unsigned mode = 0; mode < 4; ++mode) {
        Item4Reset(); auto config = Item4Config(); auto registration = Item4Registration(); DriverHost host;
        KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok()); host.Tick(MonotonicUs());
        const auto deadline = MonotonicUs() + 1000000;
        const auto stopped = mode == 3 ? host.RequestCommandStop(1, deadline) :
            host.RequestStop({1, mode == 0 ? StopReason::Emergency : mode == 1 ? StopReason::Shutdown : StopReason::Watchdog, deadline});
        KM3_REQUIRE(stopped.ok());
        // A confirmed but unconsumed stop record still disallows both operations.
        KM3_CHECK(!host.Submit(Item4Command()).ok()); KM3_CHECK(!host.Submit(Item4Move()).ok());
        KM3_CHECK_EQ(item4_clears, 0U);
        host.Tick(MonotonicUs()); KM3_CHECK_EQ(TerminalCount(Drain(host), stopped.value()), 1U);
        host.Tick(MonotonicUs()); KM3_CHECK(host.EmergencyClearReady(MonotonicUs()));
        Item4ExpectRejected(host, Item4Command());
        // Readiness proves neither latch nor confirmation bookkeeping was cleared.
        KM3_CHECK(host.EmergencyClearReady(MonotonicUs()));
        KM3_CHECK_EQ(item4_stops, 1U); KM3_CHECK_EQ(host.Stats().stop_requests, std::uint64_t{1});
        const auto movement = host.Submit(Item4Move());
        if (mode >= 2) {
            KM3_REQUIRE(movement.ok()); host.Tick(MonotonicUs());
            KM3_CHECK_EQ(item4_submits, 1U); KM3_CHECK_EQ(item4_clears, 0U);
            KM3_CHECK_EQ(TerminalCount(Drain(host), movement.value()), 1U);
            const auto clear = host.Submit(Item4Command()); KM3_REQUIRE(clear.ok());
            host.Tick(MonotonicUs()); KM3_CHECK_EQ(item4_clears, 1U);
            KM3_CHECK_EQ(TerminalCount(Drain(host), clear.value()), 1U);
        } else {
            KM3_CHECK(!movement.ok()); host.Tick(MonotonicUs()); KM3_CHECK_EQ(item4_submits, 0U);
        }
        Drain(host); KM3_CHECK(host.Close().ok());
    }
}
KM3_TEST(item4_clear_uses_normal_queue_and_stop_cancellation_never_replays) {
    Item4Reset(); auto config = Item4Config(); auto registration = Item4Registration(); DriverHost host;
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok()); host.Tick(MonotonicUs());
    const auto first = host.Submit(Item4Command()), second = host.Submit(Item4Command());
    KM3_REQUIRE(first.ok()); KM3_REQUIRE(second.ok());
    KM3_CHECK_EQ(host.Submit(Item4Command()).code(), ErrorCode::EDeviceBusy);
    const auto stop = host.RequestStop({1, StopReason::Emergency, MonotonicUs() + 1000000}); KM3_REQUIRE(stop.ok());
    host.Tick(MonotonicUs()); const auto events = Drain(host);
    KM3_CHECK_EQ(TerminalCount(events, first.value()), 1U);
    KM3_CHECK_EQ(TerminalCount(events, second.value()), 1U);
    KM3_CHECK_EQ(TerminalCount(events, stop.value()), 1U);
    KM3_CHECK_EQ(host.Stats().cancelled, std::uint64_t{2});
    KM3_CHECK_EQ(item4_clears, 0U); KM3_CHECK_EQ(item4_submits, 0U); KM3_CHECK_EQ(item4_stops, 1U);
    KM3_REQUIRE(host.ClearEmergencyLatch(MonotonicUs(), MonotonicUs() + 1000000).ok());
    for (unsigned n = 0; n < 3; ++n) host.Tick(MonotonicUs());
    KM3_CHECK_EQ(item4_submits, 0U); KM3_CHECK_EQ(item4_clears, 0U);
    KM3_REQUIRE(host.Submit(Item4Move()).ok()); host.Tick(MonotonicUs());
    KM3_CHECK_EQ(item4_submits, 1U); KM3_CHECK_EQ(item4_clears, 0U);
    Drain(host); KM3_CHECK(host.Close().ok());
}
KM3_TEST(item4_clear_never_provides_stop_evidence_and_unknown_order_stays_unprovable) {
    const Operation clear_only[]{kItem4Clear};
    for (auto unknown : {Operation::Invalid, static_cast<Operation>(15), static_cast<Operation>(255)}) {
        const Operation first[]{kItem4Clear, unknown}, last[]{unknown, kItem4Clear};
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(first, 2), 0U);
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(last, 2), 0U);
    }
    for (auto operation : {Operation::Climb, Operation::SetThrusterPercent,
                           Operation::SetThrusterEnabled, Operation::SetThrusterRawThrottle}) {
        const Operation single[]{operation}, first[]{kItem4Clear, operation}, last[]{operation, kItem4Clear};
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(first, 2), StopPredicateFieldsForOperations(single, 1));
        KM3_CHECK_EQ(StopPredicateFieldsForOperations(last, 2), StopPredicateFieldsForOperations(single, 1));
        for (auto unknown : {Operation::Invalid, static_cast<Operation>(15), static_cast<Operation>(255)}) {
            const Operation a[]{unknown, operation, kItem4Clear}, b[]{kItem4Clear, unknown, operation},
                            c[]{operation, kItem4Clear, unknown};
            KM3_CHECK_EQ(StopPredicateFieldsForOperations(a, 3), 0U);
            KM3_CHECK_EQ(StopPredicateFieldsForOperations(b, 3), 0U);
            KM3_CHECK_EQ(StopPredicateFieldsForOperations(c, 3), 0U);
        }
    }
    KM3_CHECK_EQ(StopPredicateFieldsForOperations(clear_only, 1), 0U);
    auto config = Item4Config().instances[0]; std::uint64_t clock = MonotonicUs();
    DriverFactoryContext context{&config, Boot(), nullptr, nullptr, &clock};
    SoftwareDriver driver(context, clear_only, 1);
    KM3_REQUIRE(driver.Submit(Item4Command()).ok()); ++clock;
    DriverSnapshot sample{}; KM3_REQUIRE(driver.ReadSnapshot(1, sample).ok());
    KM3_CHECK_EQ(sample.measured_fields, 0U); KM3_CHECK_EQ(sample.target_fields, 0U);
    KM3_CHECK(!IsStoppedSnapshot(sample, clock, StopPredicateFieldsForOperations(clear_only, 1)));
}

KM3_TEST(item4_clear_does_not_grant_fault_snapshot_or_latch_repair_privilege) {
    for (auto validity : {Validity::Fault, Validity::Missing, Validity::Stale}) {
        Item4Reset(); auto config = Item4Config(); auto registration = Item4Registration(); DriverHost host;
        KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok()); host.Tick(MonotonicUs());
        item4_snapshot_override = validity;
        DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
        KM3_CHECK_EQ(sample.validity, validity);
        // The thin Host has no generic fresh-snapshot Submit admission gate.
        // An unlocked command still uses the model's existing admission policy.
        auto clear = host.Submit(Item4Command()); KM3_REQUIRE(clear.ok()); host.Tick(MonotonicUs());
        KM3_CHECK_EQ(item4_clears, 1U); KM3_CHECK_EQ(TerminalCount(Drain(host), clear.value()), 1U);
        KM3_REQUIRE(host.ReadSnapshot(1, sample).ok()); KM3_CHECK_EQ(sample.validity, validity);
        const auto stop = host.RequestStop({1, StopReason::Emergency, MonotonicUs() + 1000000});
        KM3_REQUIRE(stop.ok()); host.Tick(MonotonicUs());
        KM3_CHECK_EQ(TerminalCount(Drain(host), stop.value()), 1U);
        KM3_CHECK(!host.EmergencyClearReady(MonotonicUs()));
        Item4ExpectRejected(host, Item4Command());
        KM3_CHECK(!host.ClearEmergencyLatch(MonotonicUs(), MonotonicUs() + 1000000).ok());
        KM3_REQUIRE(host.ReadSnapshot(1, sample).ok()); KM3_CHECK_EQ(sample.validity, validity);
        KM3_CHECK_EQ(item4_clears, 1U); KM3_CHECK_EQ(item4_stops, 1U);
        item4_snapshot_override = Validity::Unknown; host.Tick(MonotonicUs());
        KM3_CHECK(host.EmergencyClearReady(MonotonicUs()));
        Item4ExpectRejected(host, Item4Move()); KM3_CHECK(host.Close().ok());
    }
    Item4Reset();
}

KM3_TEST(item4_fixture_clock_backward_tick_keeps_queued_motion_until_forward_tick) {
    Item4Reset(); auto config = Item4Config(); auto registration = Item4Registration(); DriverHost host;
    KM3_REQUIRE(host.Start(config, {&registration, 1}, Boot()).ok());
    auto clock = MonotonicUs() + 1000; host.Tick(clock);
    const auto move = host.Submit(Item4Move()); KM3_REQUIRE(move.ok());
    host.Tick(clock - 1);
    KM3_CHECK_EQ(item4_submits, 0U); KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{0});
    KM3_CHECK_EQ(TerminalCount(Drain(host), move.value()), 0U);
    clock = std::max(clock, MonotonicUs()) + 1; host.Tick(clock);
    KM3_CHECK_EQ(item4_submits, 1U); KM3_CHECK_EQ(host.Stats().dispatched, std::uint64_t{1});
    KM3_CHECK_EQ(TerminalCount(Drain(host), move.value()), 1U);
    DriverSnapshot sample{}; KM3_REQUIRE(host.ReadSnapshot(1, sample).ok());
    KM3_CHECK_EQ(sample.measured.speed_mps, 0.5F); KM3_CHECK(host.Close().ok());
}
