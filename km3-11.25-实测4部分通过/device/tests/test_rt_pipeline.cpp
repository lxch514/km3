#include "km3/clock.hpp"
#include "km3/core/command_processor.hpp"
#include "km3/core/protocol_adapter.hpp"
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#include "km3/middleware/ipc.hpp"
#include "km3/middleware/runtime_pipeline.hpp"
#include "mock_climber_registration.hpp"
#include "mock_thruster_registration.hpp"
#include "test_harness.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <thread>
#include <unistd.h>
#include <sys/stat.h>
#include <vector>
using namespace km3;
using namespace km3::middleware;
namespace {
class DelayedSecondStop final : public driver::IDriver {
    driver::SoftwareDriver delegate_;
    unsigned stops_ = 0;
    driver::CommandTicket withheld_ = 0;

public:
    explicit DelayedSecondStop(const driver::DriverFactoryContext& context)
        : delegate_(context, Operations(), 2) {}
    static const driver::Operation* Operations() {
        static const driver::Operation ops[]{driver::Operation::Climb,
                                             driver::Operation::StopClimb};
        return ops;
    }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& c) override {
        return delegate_.Submit(c);
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& r) override {
        auto result = delegate_.RequestStop(r);
        if (result.ok() && ++stops_ == 2)
            withheld_ = result.value();
        return result;
    }
    Status ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const override {
        return delegate_.ReadSnapshot(id, out);
    }
    Result<driver::ResultEvent> PollResult() override {
        auto event = delegate_.PollResult();
        if (event.ok() && event.value().ticket == withheld_ &&
            event.value().phase == driver::Phase::Confirmed)
            return Result<driver::ResultEvent>::Err(ErrorCode::ENotFound);
        return event;
    }
};
driver::DriverModelRegistry DelayedRegistry() {
    static driver::DriverModelRegistration registrations[]{drivers::mock_thruster::Registration(),
                                                           drivers::mock_climber::Registration()};
    registrations[1].factory.create =
        [](const driver::DriverInstanceConfig&,
           driver::DriverFactoryContext& context) -> Result<driver::IDriver*> {
        return Result<driver::IDriver*>::Ok(new DelayedSecondStop(context));
    };
    registrations[1].factory.destroy = [](driver::IDriver* p) noexcept { delete p; };
    return {registrations, 2};
}
// Keep an actually applied software command pending until the test releases its
// driver terminal. Host still owns admission, dispatch, cancellation and tickets.
struct TargetedStopProbe {
    unsigned submits[3]{};
    unsigned stops[3]{};
    bool release = false;
    driver::CommandTicket applied_ticket = 0;
    unsigned unknown_events = 0;
    unsigned late_confirmations = 0;
} targeted_stop_probe;
class TargetedStopDriver final : public driver::IDriver, public lift::ICommandDetailSource {
    driver::SoftwareDriver delegate_;
    driver::InstanceId id_;
    driver::ResultEvent withheld_{}, current_{};
    bool cancelled_ = false;
    bool released_ = false;

public:
    explicit TargetedStopDriver(const driver::DriverFactoryContext& context)
        : delegate_(context, context.config->instance_id == 1 ? ThrusterOps()
                                                              : DelayedSecondStop::Operations(),
                    context.config->instance_id == 1 ? 1 : 2),
          id_(context.config->instance_id) {}
    static const driver::Operation* ThrusterOps() {
        static const driver::Operation ops[]{driver::Operation::SetThrusterPercent};
        return ops;
    }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& command) override {
        ++targeted_stop_probe.submits[id_];
        auto ticket = delegate_.Submit(command); // Applies the real simulator setpoint.
        if (ticket.ok() && id_ == 1)
            targeted_stop_probe.applied_ticket = ticket.value();
        return ticket;
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& request) override {
        ++targeted_stop_probe.stops[id_];
        cancelled_ = true;
        return delegate_.RequestStop(request);
    }
    Status ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const override {
        return delegate_.ReadSnapshot(id, out);
    }
    Result<driver::ResultEvent> PollResult() override {
        if (withheld_.ticket && targeted_stop_probe.release) {
            current_ = withheld_;
            if (!released_) {
                released_ = true;
                if (cancelled_) {
                    current_.phase = driver::Phase::Unknown;
                    current_.error = ErrorCode::ECommandRejected;
                    current_.completion_basis = driver::CompletionBasis::Unconfirmed;
                    ++targeted_stop_probe.unknown_events;
                }
            } else {
                // A late contradictory driver confirmation must not replace a terminal.
                withheld_ = {};
                ++targeted_stop_probe.late_confirmations;
            }
            return Result<driver::ResultEvent>::Ok(current_);
        }
        auto event = delegate_.PollResult();
        if (event.ok() && id_ == 1 && event.value().ticket == targeted_stop_probe.applied_ticket &&
            event.value().phase == driver::Phase::Confirmed) {
            withheld_ = event.value();
            return Result<driver::ResultEvent>::Err(ErrorCode::ENotFound);
        }
        if (event.ok()) current_ = event.value();
        return event;
    }
    bool ReadCommandDetail(driver::CommandTicket ticket,
                           lift::CommandDetail& out) const noexcept override {
        if (!ticket || current_.ticket != ticket) return false;
        out = {};
        out.ticket = ticket;
        out.instance_id = id_;
        std::snprintf(out.message, sizeof(out.message), "axis%u/ticket%llu/%s", unsigned(id_),
                      static_cast<unsigned long long>(ticket),
                      current_.phase == driver::Phase::Unknown ? "revoked by explicit stop"
                                                               : "driver confirmation");
        return true;
    }
};
driver::DriverModelRegistry TargetedStopRegistry() {
    static driver::DriverModelRegistration registrations[]{drivers::mock_thruster::Registration(),
                                                           drivers::mock_climber::Registration()};
    for (auto& registration : registrations) {
        registration.factory.create =
            [](const driver::DriverInstanceConfig&, driver::DriverFactoryContext& context)
                -> Result<driver::IDriver*> {
            return Result<driver::IDriver*>::Ok(new TargetedStopDriver(context));
        };
        registration.factory.destroy = [](driver::IDriver* p) noexcept { delete p; };
    }
    return {registrations, 2};
}
// Test-only registrations exercise frozen v2 operations through the real IPC and RT owner.
std::vector<driver::DriverCommand> v2_commands;
unsigned v2_stop_requests = 0;
class V2Driver final : public driver::IDriver {
    driver::SoftwareDriver delegate_;
public:
    static const driver::Operation* LiftOps() {
        static const driver::Operation ops[]{driver::Operation::SetLiftPositionMm, driver::Operation::StopLift}; return ops;
    }
    static const driver::Operation* DualLiftOps() {
        static const driver::Operation ops[]{driver::Operation::SetLiftPositionMm,driver::Operation::SetLiftPositionDeg,driver::Operation::StopLift};return ops;
    }
    static const driver::Operation* RelayOps() {
        static const driver::Operation ops[]{driver::Operation::SetRelayChannel}; return ops;
    }
    explicit V2Driver(const driver::DriverFactoryContext& c)
        : delegate_(c,c.config->instance_id == 1 ? (c.config->lift_options.deg.present ? DualLiftOps() : LiftOps()) : RelayOps(),
                    c.config->instance_id == 1 ? (c.config->lift_options.deg.present ? 3 : 2) : 1) {}
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& c) override {
        v2_commands.push_back(c); return delegate_.Submit(c);
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& r) override {
        ++v2_stop_requests; return delegate_.RequestStop(r);
    }
    Status ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const override { return delegate_.ReadSnapshot(id,out); }
    Result<driver::ResultEvent> PollResult() override { return delegate_.PollResult(); }
};
driver::DriverModelRegistry V2Registry(bool dual = false) {
    static driver::DriverModelRegistration registrations[]{
        {{driver::kDriverApiVersion,"fixture_lift",nullptr,nullptr},true,"lift",V2Driver::LiftOps(),2},
        {{driver::kDriverApiVersion,"fixture_relay",nullptr,nullptr},true,"relay",V2Driver::RelayOps(),1}};
    registrations[0].operations=dual?V2Driver::DualLiftOps():V2Driver::LiftOps();registrations[0].operation_count=dual?3U:2U;
    for(auto& r:registrations) {
        r.factory.create=[](const driver::DriverInstanceConfig&,driver::DriverFactoryContext& c)->Result<driver::IDriver*> { return Result<driver::IDriver*>::Ok(new V2Driver(c)); };
        r.factory.destroy=[](driver::IDriver* p) noexcept { delete p; };
    }
    return {registrations,2};
}
driver::DriverModelRegistry ClearBlockerRegistry() {
    static driver::DriverModelRegistration registrations[]{drivers::mock_thruster::Registration(),
        drivers::mock_climber::Registration(),V2Registry().entries[0],V2Registry().entries[1]};
    for(unsigned i=2;i<4;++i) {
        registrations[i].factory.create=[](const driver::DriverInstanceConfig&,driver::DriverFactoryContext& context)->Result<driver::IDriver*> {
            const bool lift=context.config->model=="fixture_lift";
            return Result<driver::IDriver*>::Ok(new driver::SoftwareDriver(context,lift?V2Driver::LiftOps():V2Driver::RelayOps(),lift?2:1));
        };
    }
    return {registrations,4};
}
class V2SampleDriver final : public driver::IDriver {
    driver::SoftwareDriver delegate_;
public:
    explicit V2SampleDriver(const driver::DriverFactoryContext& c)
        :delegate_(c,V2Driver::RelayOps(),1) {}
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& c) override { return delegate_.Submit(c); }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& r) override { return delegate_.RequestStop(r); }
    Result<driver::ResultEvent> PollResult() override { return delegate_.PollResult(); }
    Status ReadSnapshot(driver::InstanceId id,driver::DriverSnapshot& out) const override {
        const auto result=delegate_.ReadSnapshot(id,out);
        if(!result.ok())return result;
        out.timestamp_source=driver::TimestampSource::Device;out.capture_uncertainty_us=123;
        out.pressure_reference=driver::PressureReference::Differential;
        out.measured_fields=driver::FieldMask(driver::ValueField::Pressure)|driver::FieldMask(driver::ValueField::Humidity)|
            driver::FieldMask(driver::ValueField::Voltage)|driver::FieldMask(driver::ValueField::Attitude)|
            driver::FieldMask(driver::ValueField::PositionCounts)|driver::FieldMask(driver::ValueField::PositionDeg);
        out.measured.pressure_pa=-2;out.measured.humidity_rh=100;out.measured.voltage_v=48;
        out.measured.attitude_rad[0]=0.25F;out.measured.attitude_rad[1]=-0.5F;out.measured.attitude_rad[2]=1;
        out.measured.position_counts=id==1?INT64_MIN:INT64_MAX;out.measured.position_deg=-180;
        return result;
    }
};
driver::DriverModelRegistry V2SampleRegistry() {
    static driver::DriverModelRegistration registrations[]{drivers::mock_thruster::Registration(),drivers::mock_climber::Registration()};
    for(auto& r:registrations) {
        r.factory.create=[](const driver::DriverInstanceConfig&,driver::DriverFactoryContext& c)->Result<driver::IDriver*> { return Result<driver::IDriver*>::Ok(new V2SampleDriver(c)); };
        r.factory.destroy=[](driver::IDriver* p) noexcept { delete p; };
    }
    return {registrations,2};
}
enum class ReportSampleMode { Advancing, Fixed, Future, Stale, Missing, Invalid, Moving };
// Model an independently sampled driver clock, rather than the host's cached
// Tick time. Every live read crosses a clock tick before taking its sample, so
// the report-start-before-target regression is deterministic without sleeps.
class ReportSampleDriver final : public driver::IDriver {
    driver::SoftwareDriver delegate_;
    ReportSampleMode mode_;
    driver::DriverSnapshot fixed_{};

    static driver::DriverFactoryContext IndependentClock(driver::DriverFactoryContext context) {
        context.now_mono_us = nullptr;
        return context;
    }
    static const driver::Operation* Operations(bool climber) {
        static const driver::Operation thruster[]{driver::Operation::SetThrusterPercent};
        static const driver::Operation climb[]{driver::Operation::Climb,
                                               driver::Operation::StopClimb};
        return climber ? climb : thruster;
    }
    Status LiveRead(driver::InstanceId id, driver::DriverSnapshot& out) const {
        const auto entered = MonotonicUs();
        while (MonotonicUs() <= entered) {}
        return delegate_.ReadSnapshot(id, out);
    }

public:
    ReportSampleDriver(const driver::DriverFactoryContext& context, ReportSampleMode mode)
        : delegate_(IndependentClock(context), Operations(context.config->model == "mock_climber"),
                    context.config->model == "mock_climber" ? 2 : 1), mode_(mode) {
        if (mode_ == ReportSampleMode::Fixed)
            (void)LiveRead(context.config->instance_id, fixed_);
    }
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& command) override {
        return delegate_.Submit(command);
    }
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& request) override {
        return delegate_.RequestStop(request);
    }
    Result<driver::ResultEvent> PollResult() override { return delegate_.PollResult(); }
    Status ReadSnapshot(driver::InstanceId id, driver::DriverSnapshot& out) const override {
        if (mode_ == ReportSampleMode::Fixed) {
            out = fixed_;
            return Status::Ok();
        }
        auto result = LiveRead(id, out);
        if (!result.ok())
            return result;
        if (mode_ == ReportSampleMode::Moving) {
            out.measured.percent = 1;
        } else if (mode_ == ReportSampleMode::Future) {
            out.sample_mono_us += 60000000;
            out.received_mono_us = out.sample_mono_us;
        } else if (mode_ == ReportSampleMode::Stale) {
            out.sample_mono_us = out.received_mono_us = 1;
            out.validity = driver::Validity::Stale;
        } else if (mode_ == ReportSampleMode::Missing || mode_ == ReportSampleMode::Invalid) {
            out.sample_seq = out.sample_mono_us = out.received_mono_us = 0;
            if (mode_ == ReportSampleMode::Missing) {
                out.validity = driver::Validity::Missing;
                out.target_fields = out.measured_fields = 0;
            }
            // Invalid deliberately retains Valid/measured fields with no sample.
        }
        return result;
    }
};
template <ReportSampleMode ThirdMode, bool FixedSecond = true>
driver::DriverModelRegistry ReportSampleRegistry() {
    static driver::DriverModelRegistration registrations[]{drivers::mock_thruster::Registration(),
                                                           drivers::mock_climber::Registration()};
    for (auto& registration : registrations) {
        registration.factory.create =
            [](const driver::DriverInstanceConfig&,
               driver::DriverFactoryContext& context) -> Result<driver::IDriver*> {
            const auto mode = context.config->instance_id == 2 && FixedSecond ? ReportSampleMode::Fixed
                              : context.config->instance_id == 3 ? ThirdMode
                                                                 : ReportSampleMode::Advancing;
            return Result<driver::IDriver*>::Ok(new ReportSampleDriver(context, mode));
        };
        registration.factory.destroy = [](driver::IDriver* p) noexcept { delete p; };
    }
    return {registrations, 2};
}
driver::DriverSnapshot ReportTargetSnapshot(const protocol::TargetState& target) {
    driver::DriverSnapshot snapshot{};
    snapshot.instance_id = 3;
    snapshot.boot_id.bytes[0] = 1;
    // This old-proto helper reconstructs software mock samples, whose clock is host receive.
    snapshot.timestamp_source = driver::TimestampSource::HostReceive;
    snapshot.sample_seq = target.sample_seq();
    snapshot.sample_mono_us = target.sample_mono_us();
    snapshot.received_mono_us = target.received_mono_us();
    snapshot.validity = static_cast<driver::Validity>(target.validity());
    snapshot.max_age_ms = target.max_age_ms();
    snapshot.timestamp_source = static_cast<driver::TimestampSource>(target.timestamp_source());
    snapshot.capture_uncertainty_us = target.capture_uncertainty_us();
    snapshot.pressure_reference = static_cast<driver::PressureReference>(target.pressure_reference());
    if (target.measured().count("output_percent"))
        snapshot.measured_fields = driver::FieldMask(driver::ValueField::Percent);
    return snapshot;
}
struct Fixture {
    std::string directory;
    DeviceConfig cfg;
    RtBridge bridge{control::SafetyThresholds{}};
    std::unique_ptr<RuntimePipeline> pipeline;
    std::unique_ptr<IpcClient> client;
    std::vector<ipc::Reply> replies;
    std::uint64_t now = 0;
    unsigned next = 0;
    Fixture(driver::CompletionBasis basis = driver::CompletionBasis::WriteAck, int hwm = 1024,
            bool host_small = false, bool second_unapproved = false, bool mixed_basis = false,
            driver::DriverModelRegistry registry = {}, RuntimePipelineHooks hooks = {},
            unsigned instance_count = 2, bool v2 = false, std::uint32_t status_period_ms = 1, bool dual_lift = false,
            unsigned clear_blockers = 0) {
        char path[] = "/tmp/km3-rt-pipeline-XXXXXX";
        directory = ::mkdtemp(path);
        cfg.storage.data_root = directory;
        cfg.estop_latch_file = directory + "/estop-latch.json";
        std::ofstream(cfg.estop_latch_file) << R"({"version":1,"state":"cleared","updated_us":1,"reasons":[]})";
        ::chmod(cfg.estop_latch_file.c_str(), 0600);
        cfg.device_id = "fixture-device";
        cfg.driver_queue_capacity = 64;
        cfg.driver_max_pending = 128;
        if (host_small) {
            cfg.driver_queue_capacity = 1;
            cfg.driver_max_pending = 1;
        }
        cfg.status_interval_ms = status_period_ms;
        cfg.ipc.command_endpoint = "ipc://" + directory + "/command";
        cfg.ipc.state_endpoint = "ipc://" + directory + "/state";
        BusEndpoint bus;
        bus.logical = "fixture.bus";
        bus.device = "software:fixture";
        bus.protocol = "software";
        cfg.mock_buses.push_back(bus);
        for (unsigned i = 1; i <= instance_count; ++i) {
            DriverInstance x;
            x.instance_id = static_cast<driver::InstanceId>(i);
            x.runtime_id = i == 2 ? "climb.main" : i == 1 ? "thruster.left" : "thruster.extra";
            x.inventory_id = x.runtime_id;
            x.model = i == 2 ? "mock_climber" : "mock_thruster";
            x.bus = bus.logical;
            x.address = i;
            x.limits = {80, 1};
            x.limits_present = true;
            x.stop_policy_approved = !(i == 2 && second_unapproved);
            x.max_age_ms = 1000;
            x.completion_basis =
                (i == 2 && mixed_basis) ? driver::CompletionBasis::FeedbackReached : basis;
            if(v2) {
                x.model=i==1?"fixture_lift":"fixture_relay";
                if(i==1) {x.lift_options.present=true;x.lift_options.reduction_ratio=10;x.lift_options.direction=1;x.lift_options.mm={true,-20,100,0.1};if(dual_lift)x.lift_options.deg={true,-90,90,0.5};}
                else {x.relay_options.present=true;x.relay_options.channels={17,23};x.relay_options.brush_channel=23;}
            }
            cfg.instances.push_back(x);
        }
        // Preserve both legacy instances and append each new-operation fixture.
        for(unsigned bit:{1U,2U}) if(clear_blockers&bit) {
            auto extra=cfg.instances.back();extra.instance_id=static_cast<driver::InstanceId>(cfg.instances.size()+1);
            extra.address=extra.instance_id;extra.runtime_id=bit==1?"lift.extra":"relay.extra";
            extra.inventory_id=extra.runtime_id;extra.model=bit==1?"fixture_lift":"fixture_relay";
            extra.lift_options={};extra.relay_options={};
            if(bit==1) {
                extra.lift_options.present=true;extra.lift_options.reduction_ratio=10;
                extra.lift_options.direction=1;extra.lift_options.mm={true,-20,100,0.1};
            } else {extra.relay_options.present=true;extra.relay_options.channels={17,23};}
            cfg.instances.push_back(extra);
        }
        driver::BootId boot{};
        boot.bytes[0] = 1;
        pipeline = std::make_unique<RuntimePipeline>(cfg, bridge, boot, hwm, registry, hooks);
        client = std::make_unique<IpcClient>(cfg.ipc.command_endpoint, cfg.ipc.state_endpoint, hwm);
        now = MonotonicUs();
        Drive(10);
    }
    ~Fixture() {
        // No peer runs a durable core journal in this unit fixture: an explicit
        // EDeviceBusy on shutdown means retained safety events, never success.
        if (pipeline)
            (void)pipeline->Shutdown(now);
        client.reset();
        pipeline.reset();
        std::filesystem::remove_all(directory);
    }
    ipc::Request Command(bool stop = false) {
        ipc::Request r;
        r.set_request_id("request-" + std::to_string(++next));
        r.set_channel(ipc::DIRECT);
        r.set_deadline_mono_us(now + 1000000);
        auto* m = r.mutable_message();
        m->set_type(stop ? protocol::ESTOP : protocol::COMMAND);
        auto* c = stop ? m->mutable_estop()->mutable_command() : m->mutable_command();
        c->set_device_id(cfg.device_id);
        c->set_command_id("command-" + std::to_string(next));
        c->set_type(stop ? protocol::CMD_ESTOP : protocol::CMD_SET_THRUSTER);
        c->set_priority(stop ? 1 : 2);
        c->set_timeout_ms(1000);
        (*c->mutable_params())["target_id"] = "thruster.left";
        (*c->mutable_params())["output_percent"] = "20";
        return r;
    }
    void Drive(unsigned count = 1, bool step = false, bool poll = true) {
        for (unsigned i = 0; i < count; ++i) {
            now = std::max(now, MonotonicUs());
            if (step)
                bridge.Step(now);
            pipeline->Tick(now);
            if (poll) {
                ipc::Reply r;
                while (client->Poll(r)) replies.push_back(r);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    bool Send(const ipc::Request& request, bool step = false, bool poll = true) {
        for (unsigned i = 0; i < 1000; ++i) {
            if (client->Send(request).ok())
                return true;
            Drive(1, step, poll);
        }
        return false;
    }
    ipc::State Query(bool step = false, const std::string& ackboot = "", std::uint64_t ack = 0) {
        ipc::Request r;
        r.set_request_id("query-" + std::to_string(++next));
        r.set_query_state(true);
        r.set_acknowledged_safety_boot_id(ackboot);
        r.set_acknowledged_safety_event_seq(ack);
        if (!Send(r, step))
            return {};
        for (unsigned n = 0; n < 1000; ++n) {
            Drive(1, step);
            for (const auto& reply : replies)
                if (reply.request_id() == r.request_id())
                    return reply.state();
        }
        return {};
    }
    std::vector<ipc::Reply> For(const ipc::Request& r) {
        std::vector<ipc::Reply> found;
        for (const auto& reply : replies)
            if (reply.request_id() == r.request_id())
                found.push_back(reply);
        return found;
    }
};
}  // namespace
KM3_TEST(report_boundary_follows_all_three_driver_reads_with_valid_zero_feedback) {
    Fixture f(driver::CompletionBasis::FeedbackReached, 1024, false, false, false,
              ReportSampleRegistry<ReportSampleMode::Advancing>(), {}, 3);
    const auto query_started = MonotonicUs();
    const auto first = f.Query();
    const auto& report = first.message().status();
    KM3_REQUIRE(report.targets_size() == 3);
    KM3_CHECK_EQ(first.driver_submit_count(), std::uint64_t{0});
    KM3_CHECK_EQ(report.clock_domain(), std::string("device_monotonic"));
    KM3_CHECK_EQ(report.validity(), protocol::VALIDITY_VALID);
    KM3_CHECK_EQ(report.sample_mono_us(), report.received_mono_us());
    KM3_CHECK(report.sample_mono_us() <= MonotonicUs());
    for (const auto& target : report.targets()) {
        KM3_CHECK_EQ(target.boot_id(), report.boot_id());
        KM3_CHECK_EQ(target.clock_domain(), report.clock_domain());
        KM3_CHECK_EQ(target.validity(), protocol::VALIDITY_VALID);
        KM3_CHECK(target.sample_seq() > 0);
        KM3_CHECK_EQ(target.max_age_ms(), std::uint32_t{1000});
        KM3_CHECK(target.sample_mono_us() <= target.received_mono_us());
        KM3_CHECK(target.received_mono_us() <= report.sample_mono_us());
        const auto field = target.target_id() == "climb.main" ? "speed_mps" : "output_percent";
        KM3_REQUIRE(target.measured().count(field) == 1);
        KM3_CHECK_EQ(target.measured().at(field), std::string("0.000000"));
        if (target.target_id() != "climb.main")
            KM3_CHECK(target.sample_mono_us() > query_started);
        else
            KM3_CHECK(target.sample_mono_us() < query_started);
    }
    const auto second = f.Query();
    KM3_CHECK(second.sequence() > first.sequence());
    KM3_CHECK_EQ(second.message().status().boot_id(), report.boot_id());
    // The already-valid fixed sample keeps its source timestamp/sequence.
    KM3_CHECK_EQ(second.message().status().targets(1).sample_mono_us(),
                 report.targets(1).sample_mono_us());
    KM3_CHECK_EQ(second.message().status().targets(1).sample_seq(), report.targets(1).sample_seq());
    ipc::State published, next;
    while (f.client->PollState(next)) published = next;
    KM3_REQUIRE(published.has_message());
    KM3_REQUIRE(published.message().status().targets_size() == 3);
    const auto& broadcast = published.message().status();
    KM3_CHECK_EQ(broadcast.sample_mono_us(), broadcast.received_mono_us());
    for (const auto& target : broadcast.targets())
        KM3_CHECK(target.received_mono_us() <= broadcast.sample_mono_us());
}
namespace {
template <ReportSampleMode Mode>
void CheckUnusableReportSample() {
    Fixture f(driver::CompletionBasis::FeedbackReached, 1024, false, false, false,
              ReportSampleRegistry<Mode>(), {}, 3);
    const auto state = f.Query();
    const auto& report = state.message().status();
    KM3_REQUIRE(report.targets_size() == 3);
    const auto& target = report.targets(2);
    KM3_CHECK_EQ(target.target_id(), std::string("thruster.extra"));
    KM3_CHECK_EQ(target.max_age_ms(), std::uint32_t{1000});
    KM3_CHECK_EQ(target.boot_id(), report.boot_id());
    KM3_CHECK_EQ(report.validity(), protocol::VALIDITY_VALID);
    KM3_CHECK_EQ(report.sample_mono_us(), report.received_mono_us());
    // A real observation boundary must never be extended to a bad driver time.
    KM3_CHECK(report.sample_mono_us() <= MonotonicUs());
    const auto snapshot = ReportTargetSnapshot(target);
    KM3_CHECK(!driver::IsSnapshotFresh(snapshot, report.sample_mono_us()));
    if constexpr (Mode == ReportSampleMode::Future) {
        KM3_CHECK(driver::ValidateSnapshot(snapshot).ok());
        KM3_CHECK_EQ(target.validity(), protocol::VALIDITY_VALID);
        KM3_CHECK(target.sample_mono_us() > report.sample_mono_us());
        KM3_CHECK_EQ(target.received_mono_us(), target.sample_mono_us());
    } else if constexpr (Mode == ReportSampleMode::Stale) {
        KM3_CHECK(driver::ValidateSnapshot(snapshot).ok());
        KM3_CHECK_EQ(target.validity(), protocol::VALIDITY_STALE);
        KM3_CHECK_EQ(target.sample_mono_us(), std::uint64_t{1});
        KM3_CHECK_EQ(target.received_mono_us(), std::uint64_t{1});
    } else {
        KM3_CHECK_EQ(target.sample_seq(), std::uint64_t{0});
        KM3_CHECK_EQ(target.sample_mono_us(), std::uint64_t{0});
        KM3_CHECK_EQ(target.received_mono_us(), std::uint64_t{0});
        if constexpr (Mode == ReportSampleMode::Missing) {
            KM3_CHECK(driver::ValidateSnapshot(snapshot).ok());
            KM3_CHECK_EQ(target.validity(), protocol::VALIDITY_MISSING);
            KM3_CHECK(target.measured().empty());
        } else {
            KM3_CHECK(!driver::ValidateSnapshot(snapshot).ok());
            KM3_CHECK_EQ(target.validity(), protocol::VALIDITY_VALID);
            KM3_CHECK_EQ(target.measured().at("output_percent"), std::string("0.000000"));
        }
    }
}
}  // namespace
KM3_TEST(report_boundary_preserves_future_stale_missing_and_invalid_samples) {
    CheckUnusableReportSample<ReportSampleMode::Future>();
    CheckUnusableReportSample<ReportSampleMode::Stale>();
    CheckUnusableReportSample<ReportSampleMode::Missing>();
    CheckUnusableReportSample<ReportSampleMode::Invalid>();
}
KM3_TEST(real_ipc_ack_then_result_and_operation_specific_capabilities) {
    Fixture f;
    auto command = f.Command();
    KM3_REQUIRE(f.Send(command));
    f.Drive(20, true);
    const auto replies = f.For(command);
    KM3_REQUIRE(replies.size() == 2);
    KM3_CHECK(replies[0].message().command_ack().accepted());
    KM3_CHECK(replies[1].message().command_result().success());
    KM3_CHECK_EQ(replies[1].message().command_result().data().at("execution_state"),
                 std::string("confirmed"));
    const auto state = f.Query(true);
    KM3_CHECK_EQ(state.driver_submit_count(), std::uint64_t{1});
    KM3_REQUIRE(state.message().status().capabilities().targets_size() == 2);
    for (const auto& target : state.message().status().capabilities().targets()) {
        KM3_REQUIRE(target.ranges_size() == 1);
        KM3_CHECK_EQ(target.ranges(0).parameter(), target.target_id() == "thruster.left"
                                                       ? std::string("output_percent")
                                                       : std::string("speed_mps"));
    }
}
KM3_TEST(normal64_ring_really_full_still_performs_p1_before_rt_step) {
    Fixture f;
    std::vector<ipc::Request> queued;
    for (unsigned i = 0; i < 64; ++i) {
        queued.push_back(f.Command());
        KM3_REQUIRE(f.Send(queued.back()));
        f.Drive();
    }
    f.Drive(10);
    KM3_CHECK_EQ(f.bridge.QueuedCommands(), std::size_t{64});
    auto excess = f.Command();
    KM3_REQUIRE(f.Send(excess));
    f.Drive(10);
    auto busy = f.For(excess);
    KM3_REQUIRE(busy.size() == 1);
    KM3_CHECK(!busy[0].message().command_ack().accepted());
    KM3_CHECK_EQ(busy[0].message().command_ack().error_code(), std::string("EDEVICE_BUSY"));
    auto stop = f.Command(true);
    KM3_REQUIRE(f.Send(stop));
    f.Drive(10);
    auto state = f.Query();
    KM3_CHECK_EQ(state.driver_submit_count(), std::uint64_t{0});
    KM3_CHECK_EQ(state.driver_dispatch_count(), std::uint64_t{0});
    KM3_CHECK_EQ(state.stop_request_count(), std::uint64_t{2});
    KM3_CHECK_EQ(state.stop_outcomes_size(), 2);
    KM3_CHECK(f.bridge.EmergencyLatched());
    // The ring remains full at the moment physical software stopping completed.
    KM3_CHECK_EQ(f.bridge.QueuedCommands(), std::size_t{64});
    for (const auto& target : state.message().status().targets()) {
        if (target.target_id() == "thruster.left")
            KM3_CHECK_EQ(target.target().at("output_percent"), std::string("0.000000"));
        if (target.target_id() == "climb.main")
            KM3_CHECK_EQ(target.target().at("speed_mps"), std::string("0.000000"));
    }
    f.Drive(10, true);
    for (const auto& r : queued) {
        const auto response = f.For(r);
        KM3_REQUIRE(response.size() == 1);
        KM3_CHECK(!response[0].message().command_ack().accepted());
    }
    const auto response = f.For(stop);
    KM3_REQUIRE(response.size() == 2);
    KM3_CHECK(response[0].message().command_ack().accepted());
    KM3_CHECK(response[1].message().command_result().success());
}
KM3_TEST(feedback_mock_first_command_uses_an_independent_fresh_simulator_sample) {
    Fixture f(driver::CompletionBasis::FeedbackReached);
    ++f.now;
    f.Drive(3, true);
    auto command = f.Command();
    KM3_REQUIRE(f.Send(command));
    f.Drive(10, true);
    const auto result = f.For(command);
    KM3_REQUIRE(result.size() == 2);
    KM3_CHECK(result[0].message().command_ack().accepted());
    KM3_CHECK(result[1].message().command_result().success());
}
KM3_TEST(host_ticket_full_rejection_does_not_renew_command_lease) {
    Fixture f(driver::CompletionBasis::Unconfirmed, 1024, true);
    auto first = f.Command();
    KM3_REQUIRE(f.Send(first));
    f.Drive(10, true);
    f.now += 400000;
    auto busy = f.Command();
    KM3_REQUIRE(f.Send(busy));
    f.Drive(10, true);
    const auto response = f.For(busy);
    KM3_REQUIRE(response.size() == 1);
    KM3_CHECK(!response[0].message().command_ack().accepted());
    KM3_CHECK_EQ(response[0].message().command_ack().error_code(), std::string("EDEVICE_BUSY"));
    f.now += 100001;
    f.Drive(10, true);
    KM3_CHECK_EQ(f.Query().stop_request_count(), std::uint64_t{2});
}
KM3_TEST(confirmed_watchdog_stop_accepts_only_new_work_and_estop_never_recovers) {
    Fixture f;
    auto first = f.Command();
    KM3_REQUIRE(f.Send(first));
    f.Drive(10, true);
    auto old = f.Command();
    KM3_REQUIRE(f.Send(old));
    f.Drive(10, false);
    f.now += 500001;
    f.Drive(10, true);
    auto state = f.Query();
    KM3_CHECK_EQ(state.stop_outcomes_size(), 2);
    for (const auto& outcome : state.stop_outcomes())
        KM3_CHECK_EQ(outcome.execution_state(), std::string("confirmed"));
    const auto stale = f.For(old);
    KM3_REQUIRE(stale.size() == 1);
    KM3_CHECK(!stale[0].message().command_ack().accepted());
    auto fresh = f.Command();
    KM3_REQUIRE(f.Send(fresh));
    f.Drive(10, true);
    const auto response = f.For(fresh);
    KM3_REQUIRE(response.size() == 2);
    KM3_CHECK(response[0].message().command_ack().accepted());
    KM3_CHECK(response[1].message().command_result().success());
    KM3_CHECK_EQ(f.Query().driver_submit_count(), std::uint64_t{2});
    auto estop = f.Command(true);
    KM3_REQUIRE(f.Send(estop));
    f.Drive(10, true);
    auto after = f.Command();
    KM3_REQUIRE(f.Send(after));
    f.Drive(10, true);
    const auto blocked = f.For(after);
    KM3_REQUIRE(blocked.size() == 1);
    KM3_CHECK(!blocked[0].message().command_ack().accepted());
}
KM3_TEST(second_watchdog_round_cannot_reuse_prior_confirmations_or_skip_a_delayed_instance) {
    Fixture f(driver::CompletionBasis::WriteAck, 1024, false, false, false, DelayedRegistry());
    auto first = f.Command();
    KM3_REQUIRE(f.Send(first));
    f.Drive(10, true);
    f.now += 500001;
    f.Drive(10, true);
    KM3_CHECK_EQ(f.Query().stop_outcomes_size(), 2);
    auto recover = f.Command();
    KM3_REQUIRE(f.Send(recover));
    f.Drive(10, true);
    KM3_REQUIRE(f.For(recover).size() == 2);
    KM3_CHECK(f.For(recover)[0].message().command_ack().accepted());
    f.now += 500001;
    f.bridge.Step(f.now);  // New watchdog epoch, boundary has not observed it yet.
    auto racing = f.Command();
    KM3_REQUIRE(f.Send(racing));
    f.Drive(10, true);
    const auto result = f.For(racing);
    KM3_REQUIRE(result.size() == 1);
    KM3_CHECK(!result[0].message().command_ack().accepted());
    auto during = f.Command();
    KM3_REQUIRE(f.Send(during));
    f.Drive(10, true);
    const auto pending = f.For(during);
    KM3_REQUIRE(pending.size() == 1);
    KM3_CHECK(!pending[0].message().command_ack().accepted());
    KM3_CHECK_EQ(f.Query().driver_submit_count(), std::uint64_t{2});
    f.now += 500001;
    f.Drive(10, true);
    KM3_CHECK_EQ(f.Query().message().status().mode(), std::string("stop_unknown"));
}
KM3_TEST(old_ready_decision_expires_even_if_rt_trips_after_boundary_health_read) {
    struct Race {
        RtBridge* bridge = nullptr;
        bool armed = false;
        unsigned fired = 0;
    };
    Race race;
    RuntimePipelineHooks hooks;
    hooks.context = &race;
    hooks.before_decisions = [](void* context) {
        auto& r = *static_cast<Race*>(context);
        if (!r.armed)
            return;
        r.armed = false;
        ++r.fired;
        // Tick has already cached old health and the successful decision is
        // ready. Advance the real same-host clock past that authorization.
        SleepUntilMonotonic(MonotonicUs() + 510000);
        r.bridge->Step(MonotonicUs());
    };
    Fixture f(driver::CompletionBasis::WriteAck, 1024, false, false, false, {}, hooks);
    race.bridge = &f.bridge;
    auto first = f.Command();
    KM3_REQUIRE(f.Send(first));
    f.Drive(10, true);
    auto stale = f.Command();
    KM3_REQUIRE(f.Send(stale));
    f.Drive(10, false);
    f.bridge.Step(f.now);  // Ready old-epoch successful approval.
    race.armed = true;
    f.Drive(1, false);
    f.Drive(10, false);
    const auto result = f.For(stale);
    KM3_REQUIRE(!result.empty());
    KM3_CHECK_EQ(result.size(), std::size_t{1});
    KM3_CHECK(!result[0].message().command_ack().accepted());
    KM3_CHECK_EQ(race.fired, 1U);
    // Only the first legitimate command ever reached Host. The expired
    // approval caused zero additional Submit/dispatch calls.
    const auto state = f.Query();
    std::printf("expired authorization: additional Submit=%llu dispatch=%llu\n",
                static_cast<unsigned long long>(state.driver_submit_count() - 1),
                static_cast<unsigned long long>(state.driver_dispatch_count() - 1));
    KM3_CHECK_EQ(state.driver_submit_count(), std::uint64_t{1});
    KM3_CHECK_EQ(state.driver_dispatch_count(), std::uint64_t{1});
}
KM3_TEST(unconfirmed_watchdog_stop_rejects_new_work) {
    Fixture f(driver::CompletionBasis::Unconfirmed);
    auto first = f.Command();
    KM3_REQUIRE(f.Send(first));
    f.Drive(10, true);
    f.now += 500001;
    f.Drive(10, true);
    f.now += 500001;
    f.Drive(10, true);
    auto after = f.Command();
    KM3_REQUIRE(f.Send(after));
    f.Drive(10, true);
    const auto response = f.For(after);
    KM3_REQUIRE(response.size() == 1);
    KM3_CHECK(!response[0].message().command_ack().accepted());
    KM3_CHECK_EQ(f.Query().message().status().mode(), std::string("stop_unknown"));
}
KM3_TEST(unapproved_instance_is_unknown_in_global_estop_and_watchdog) {
    for (bool estop : {false, true}) {
        Fixture f(driver::CompletionBasis::WriteAck, 1024, false, true);
        auto request = f.Command(estop);
        KM3_REQUIRE(f.Send(request));
        f.Drive(10, true);
        if (!estop) {
            f.now += 500001;
            f.Drive(10, true);
        }
        auto state = f.Query();
        KM3_CHECK_EQ(state.stop_request_count(), std::uint64_t{1});
        KM3_CHECK_EQ(state.stop_outcomes_size(), 2);
        KM3_CHECK_EQ(state.stop_unknown_count(), std::uint64_t{1});
        KM3_CHECK_EQ(state.message().status().mode(), std::string("stop_unknown"));
        for (const auto& cap : state.message().status().capabilities().targets())
            KM3_CHECK(!cap.available());
        if (estop) {
            const auto result = f.For(request);
            KM3_REQUIRE(result.size() == 2);
            KM3_CHECK_EQ(result[1].message().command_result().data().at("execution_state"),
                         std::string("unknown"));
        }
    }
}
KM3_TEST(global_stop_completion_basis_is_weakest_independent_of_instance_order) {
    // The thruster is WriteAck and climber FeedbackReached. Swapping their
    // configuration order swaps event delivery order without changing meaning.
    for (bool reverse : {false, true}) {
        Fixture f(driver::CompletionBasis::WriteAck, 1024, false, false, true);
        if (reverse) {
            // Recreate Host from the reordered config before any command.
            (void)f.pipeline->Shutdown(f.now);
            f.pipeline.reset();
            f.client.reset();
            std::reverse(f.cfg.instances.begin(), f.cfg.instances.end());
            driver::BootId boot{};
            boot.bytes[0] = 2;
            f.pipeline = std::make_unique<RuntimePipeline>(f.cfg, f.bridge, boot);
            f.client =
                std::make_unique<IpcClient>(f.cfg.ipc.command_endpoint, f.cfg.ipc.state_endpoint);
            f.Drive(10);
        }
        auto stop = f.Command(true);
        KM3_REQUIRE(f.Send(stop));
        f.Drive(10, true);
        const auto result = f.For(stop);
        KM3_REQUIRE(result.size() == 2);
        KM3_CHECK_EQ(result[1].message().command_result().data().at("execution_state"),
                     std::string("confirmed"));
        KM3_CHECK_EQ(result[1].message().command_result().data().at("completion_basis"),
                     std::string("write_ack"));
    }
}
KM3_TEST(fail_closed_stops_every_mock_before_shutdown) {
    Fixture f;
    auto command = f.Command();
    KM3_REQUIRE(f.Send(command));
    f.Drive(10, true);
    f.pipeline->FailClosed(f.now);
    f.Drive(5, true);
    const auto state = f.Query();
    KM3_CHECK_EQ(state.stop_request_count(), std::uint64_t{2});
    KM3_CHECK(f.bridge.EmergencyLatched());
    for (const auto& target : state.message().status().targets()) {
        if (target.target_id() == "thruster.left")
            KM3_CHECK_EQ(target.target().at("output_percent"), std::string("0.000000"));
        if (target.target_id() == "climb.main")
            KM3_CHECK_EQ(target.target().at("speed_mps"), std::string("0.000000"));
    }
}
KM3_TEST(control_spsc_overflow_stops_all_instances_and_rejects_old_decisions) {
    Fixture f;
    auto command = f.Command();
    KM3_REQUIRE(f.Send(command));
    f.Drive(10);
    for (unsigned i = 0; i < 65; ++i) {
        ipc::Request r;
        r.set_request_id("intent-" + std::to_string(i));
        r.mutable_intent()->set_now_mono_us(f.now);
        r.mutable_intent()->set_active(false);
        KM3_REQUIRE(f.Send(r));
        f.Drive();
    }
    auto state = f.Query();
    KM3_CHECK(state.control_overflow_count() > 0);
    KM3_CHECK_EQ(state.stop_request_count(), std::uint64_t{2});
    KM3_CHECK(f.bridge.EmergencyLatched());
    f.Drive(10, true);
    KM3_CHECK_EQ(f.Query().driver_submit_count(), std::uint64_t{0});
}
KM3_TEST(unknown_stop_is_persistent_and_journal_requires_matching_boot_ack) {
    Fixture f(driver::CompletionBasis::Unconfirmed);
    auto stop = f.Command(true);
    KM3_REQUIRE(f.Send(stop));
    f.Drive(10, true);
    f.now += 500001;
    f.Drive(10, true);
    auto state = f.Query();
    KM3_CHECK_EQ(state.stop_outcomes_size(), 2);
    KM3_CHECK_EQ(state.stop_unknown_count(), std::uint64_t{2});
    KM3_CHECK_EQ(state.message().status().mode(), std::string("stop_unknown"));
    KM3_REQUIRE(state.safety_events_size() == 2);
    const auto seq = state.safety_event_seq();
    const auto boot = state.message().status().boot_id();
    KM3_CHECK_EQ(f.Query(false, "wrong-boot", seq).safety_events_size(), 2);
    KM3_CHECK_EQ(f.Query(false, boot, seq + 1).safety_events_size(), 2);
    state = f.Query(false, boot, seq);
    KM3_CHECK_EQ(state.safety_events_size(), 0);
    KM3_CHECK_EQ(state.message().status().mode(), std::string("stop_unknown"));
    for (const auto& cap : state.message().status().capabilities().targets())
        KM3_CHECK(!cap.available());
}
KM3_TEST(rejected_messages_do_not_renew_watchdog_and_timeout_stops_every_instance) {
    Fixture f;
    auto accepted = f.Command();
    KM3_REQUIRE(f.Send(accepted));
    f.Drive(10, true);
    f.now += 400000;
    for (unsigned i = 0; i < 8; ++i) {
        auto bad = f.Command();
        (*bad.mutable_message()->mutable_command()->mutable_params())["output_percent"] = "999";
        KM3_REQUIRE(f.Send(bad));
        f.Drive(1, true);
    }
    f.now += 100001;
    f.Drive(10, true);
    const auto state = f.Query();
    KM3_CHECK_EQ(state.driver_submit_count(), std::uint64_t{1});
    KM3_CHECK_EQ(state.stop_request_count(), std::uint64_t{2});
    KM3_CHECK_EQ(state.message().status().mode(), std::string("stopped"));
}
KM3_TEST(reliable_backpressure_retains_accepted_and_rejected_responses) {
    Fixture f(driver::CompletionBasis::WriteAck, 2);
    std::vector<ipc::Request> commands;
    // Replies fill both real ZMQ queues. The client deliberately does not poll.
    for (unsigned i = 0; i < 100; ++i) {
        auto r = f.Command();
        if (i >= 20) {
            (*r.mutable_message()->mutable_command()->mutable_params())["output_percent"] = "999";
            // Large echoed IDs exceed the actual IPC socket buffers; merely
            // setting HWM small is insufficient to prove real backpressure.
            r.mutable_message()->mutable_command()->set_command_id(std::string(65536, 'x') +
                                                                   std::to_string(i));
        }
        commands.push_back(r);
        KM3_REQUIRE(f.Send(r, true, false));
        f.Drive(3, true, false);
    }
    f.Drive(100, true, false);
    f.Drive(300, true, true);
    KM3_CHECK(f.Query(true).reply_backpressure_count() > 0);
    for (unsigned i = 0; i < commands.size(); ++i) {
        const auto result = f.For(commands[i]);
        KM3_REQUIRE(result.size() == (i < 20 ? 2U : 1U));
        KM3_CHECK(result[0].message().type() == protocol::COMMAND_ACK);
        KM3_CHECK(result[0].message().command_ack().accepted() == (i < 20));
        if (i < 20)
            KM3_CHECK(result[1].message().type() == protocol::COMMAND_RESULT);
    }
}
KM3_TEST(stop_response_capacity_overflow_keeps_accepted_ack_and_honest_unknown) {
    Fixture f(driver::CompletionBasis::Unconfirmed);
    std::vector<ipc::Request> stops;
    for (unsigned i = 0; i < 257; ++i) {
        stops.push_back(f.Command(true));
        KM3_REQUIRE(f.Send(stops.back()));
    }
    // Queue all requests before processing: ASan speed must not change
    // whether the real 256 response slots remain occupied for this assertion.
    f.Drive(50);
    const auto overflow = f.For(stops.back());
    KM3_REQUIRE(overflow.size() == 2);
    KM3_CHECK(overflow[0].message().command_ack().accepted());
    KM3_CHECK_EQ(overflow[1].message().command_result().data().at("execution_state"),
                 std::string("unknown"));
    KM3_CHECK_EQ(f.Query().stop_request_count(), std::uint64_t{514});
}
KM3_TEST(safety_journal_capacity_is_explicit_and_overflow_stays_fail_closed) {
    Fixture f;
    for (unsigned i = 0; i < 130; ++i) {
        auto stop = f.Command(true);
        KM3_REQUIRE(f.Send(stop));
        f.Drive(2, true);
    }
    const auto state = f.Query();
    KM3_CHECK_EQ(state.safety_events_size(), 256);
    KM3_CHECK(state.safety_event_overflow_count() > 0);
    KM3_CHECK(state.safety_event_seq() > static_cast<std::uint64_t>(state.safety_events_size()));
    KM3_CHECK_EQ(state.message().status().mode(), std::string("stop_unknown"));
    for (const auto& cap : state.message().status().capabilities().targets())
        KM3_CHECK(!cap.available());
}
KM3_TEST(shutdown_drains_host_terminals_and_reports_undelivered_safety) {
    Fixture f(driver::CompletionBasis::Unconfirmed);
    auto command = f.Command();
    KM3_REQUIRE(f.Send(command));
    f.Drive(10, true);
    const auto status = f.pipeline->Shutdown(f.now);
    KM3_CHECK(status.code() == ErrorCode::EDeviceBusy);
    ipc::Reply reply;
    for (unsigned n = 0; n < 100; ++n) {
        while (f.client->Poll(reply)) f.replies.push_back(reply);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto result = f.For(command);
    KM3_REQUIRE(result.size() == 2);
    KM3_CHECK_EQ(result[1].message().command_result().data().at("execution_state"),
                 std::string("unknown"));
    f.pipeline.reset();
}
KM3_TEST(expired_estop_dispatches_before_deadline_gate_and_replay_stops_again) {
    Fixture f;
    auto stop=f.Command(true);stop.set_deadline_mono_us(1);
    KM3_REQUIRE(f.Send(stop));f.Drive(12,true);
    auto first=f.For(stop);KM3_REQUIRE(first.size()==2);
    KM3_CHECK(first[0].message().command_ack().accepted());
    const auto count=f.Query().stop_request_count();KM3_CHECK_EQ(count,std::uint64_t{2});
    stop.set_request_id("replayed-old-stop");
    KM3_REQUIRE(f.Send(stop));f.Drive(12,true);
    auto again=f.For(stop);KM3_REQUIRE(again.size()==2);
    KM3_CHECK(again[0].message().command_ack().accepted());
    KM3_CHECK_EQ(f.Query().stop_request_count(),count+2);
}
KM3_TEST(targeted_stop_bypasses_expiry_normal_capacity_and_estop_without_stopping_other_instances) {
    Fixture f;
    for(unsigned n=0;n<64;++n){auto ordinary=f.Command();KM3_REQUIRE(f.Send(ordinary));f.Drive();}
    auto stop=f.Command();auto* command=stop.mutable_message()->mutable_command();
    command->set_type(protocol::CMD_STOP);command->mutable_params()->clear();
    (*command->mutable_params())["target_id"]="climb.main";
    stop.set_deadline_mono_us(1);
    KM3_REQUIRE(f.Send(stop));f.Drive(12);
    const auto replies=f.For(stop);KM3_REQUIRE(replies.size()==2);
    KM3_CHECK(replies[0].message().command_ack().accepted());
    KM3_CHECK_EQ(f.Query().stop_request_count(),std::uint64_t{1});
    KM3_CHECK(!f.bridge.EmergencyLatched());
    auto estop=f.Command(true);KM3_REQUIRE(f.Send(estop));f.Drive(12);
    stop.set_request_id("targeted-after-estop");
    KM3_REQUIRE(f.Send(stop));f.Drive(12);
    KM3_REQUIRE(f.For(stop).size()==2);
    KM3_CHECK(f.For(stop)[0].message().command_ack().accepted());
    KM3_CHECK_EQ(f.Query().stop_request_count(),std::uint64_t{4});
}
namespace {
struct TargetedStopNotReceived {};
struct TargetedStopReceiptBarrier {
    bool armed = false;
    static void BeforeDecisions(void* context) {
        const auto& barrier = *static_cast<TargetedStopReceiptBarrier*>(context);
        if (barrier.armed && targeted_stop_probe.stops[1] == 0)
            throw TargetedStopNotReceived{};
    }
    bool Receive(Fixture& fixture) {
        // Send only enqueues in ZeroMQ. Permit real Receive/Handle on each
        // attempt, but hold Host dispatch until the actual STOP reaches it.
        struct Disarm {
            bool& armed;
            ~Disarm() { armed = false; }
        } disarm{armed};
        armed = true;
        const auto deadline = MonotonicUs() + 20000;
        do {
            try {
                fixture.now = std::max(fixture.now, MonotonicUs());
                fixture.pipeline->Tick(fixture.now);
                return targeted_stop_probe.stops[1] == 1;
            } catch (const TargetedStopNotReceived&) {
                std::this_thread::yield();
            }
        } while (MonotonicUs() < deadline);
        return false;
    }
};
ipc::Request TargetedStop(Fixture& fixture) {
    auto request = fixture.Command();
    auto* command = request.mutable_message()->mutable_command();
    command->set_type(protocol::CMD_STOP);
    command->mutable_params()->clear();
    (*command->mutable_params())["target_id"] = "thruster.left";
    return request;
}
void CollectRepliesWithoutDispatch(Fixture& fixture) {
    // Give IPC delivery time without a second Host.Tick issuing queued work.
    const auto deadline = MonotonicUs() + 20000;
    do {
        ipc::Reply reply;
        while (fixture.client->Poll(reply)) fixture.replies.push_back(reply);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (MonotonicUs() < deadline);
}
}
KM3_TEST(targeted_stop_preserves_issued_unknown_unissued_failed_and_other_target) {
    targeted_stop_probe = {};
    TargetedStopReceiptBarrier barrier;
    Fixture f(driver::CompletionBasis::WriteAck, 1024, false, false, false,
              TargetedStopRegistry(), {TargetedStopReceiptBarrier::BeforeDecisions, &barrier});
    auto issued = f.Command();
    auto unissued = f.Command();
    (*unissued.mutable_message()->mutable_command()->mutable_params())["output_percent"] = "30";
    auto other = f.Command();
    auto* climb = other.mutable_message()->mutable_command();
    climb->set_type(protocol::CMD_CLIMB);
    climb->mutable_params()->clear();
    (*climb->mutable_params())["target_id"] = "climb.main";
    (*climb->mutable_params())["speed_mps"] = "0.25";
    (*climb->mutable_params())["direction"] = "up";
    KM3_REQUIRE(f.Send(issued));
    KM3_REQUIRE(f.Send(unissued));
    KM3_REQUIRE(f.Send(other));
    f.Drive(3); // Receive all work without granting RT permission.
    f.Drive(1, true); // Admit all three; the real Host dispatches only the first.
    CollectRepliesWithoutDispatch(f);
    for (const auto* request : {&issued, &unissued, &other}) {
        const auto replies = f.For(*request);
        KM3_REQUIRE(replies.size() == 1);
        KM3_CHECK(replies.front().message().command_ack().accepted());
    }
    KM3_CHECK_EQ(targeted_stop_probe.submits[1], 1U);
    KM3_CHECK_EQ(targeted_stop_probe.submits[2], 0U);
    KM3_REQUIRE(targeted_stop_probe.applied_ticket != 0);

    auto stop = TargetedStop(f);
    KM3_REQUIRE(f.Send(stop));
    KM3_REQUIRE(barrier.Receive(f)); // Genuine Handle/RequestStop precedes Host.Tick.
    KM3_CHECK(!barrier.armed);
    KM3_CHECK_EQ(targeted_stop_probe.stops[1], 1U);
    KM3_CHECK_EQ(targeted_stop_probe.stops[2], 0U);
    f.Drive(6);
    const auto queued_replies = f.For(unissued);
    KM3_REQUIRE(queued_replies.size() == 2);
    const auto& failed = queued_replies.back().message().command_result();
    KM3_CHECK_EQ(failed.command_id(), unissued.message().command().command_id());
    KM3_CHECK_EQ(failed.data().at("execution_state"), "failed");
    KM3_CHECK_EQ(failed.data().at("completion_basis"), "unconfirmed");
    KM3_CHECK_EQ(failed.error_code(), ToString(ErrorCode::ECommandRejected));
    KM3_CHECK_EQ(failed.message(), ToString(ErrorCode::ECommandRejected));
    KM3_CHECK_EQ(targeted_stop_probe.submits[1], 1U); // Queued command had zero actions.
    KM3_CHECK_EQ(targeted_stop_probe.submits[2], 1U);
    const auto other_replies = f.For(other);
    KM3_REQUIRE(other_replies.size() == 2);
    KM3_CHECK(other_replies.back().message().command_result().success());
    KM3_CHECK_EQ(other_replies.back().message().command_result().data().at("execution_state"),
                 "confirmed");
    const auto stop_replies = f.For(stop);
    KM3_REQUIRE(stop_replies.size() == 2);
    KM3_CHECK(stop_replies.front().message().command_ack().accepted());
    KM3_CHECK(stop_replies.back().message().command_result().success());
    KM3_CHECK_EQ(stop_replies.back().message().command_result().command_id(),
                 stop.message().command().command_id());
    KM3_CHECK_EQ(f.Query().stop_request_count(), std::uint64_t{1});
    // An accepted Host ticket is not proof of either failure or possible action.
    // The issued ticket must await its own terminal, independently of STOP's.
    KM3_CHECK_EQ(f.For(issued).size(), std::size_t{1});
    KM3_CHECK_EQ(targeted_stop_probe.unknown_events, 0U);
    targeted_stop_probe.release = true;
    f.Drive(6);
    const auto issued_replies = f.For(issued);
    KM3_REQUIRE(issued_replies.size() == 2);
    const auto& unknown = issued_replies.back().message().command_result();
    KM3_CHECK_EQ(unknown.command_id(), issued.message().command().command_id());
    KM3_CHECK(!unknown.success());
    KM3_CHECK_EQ(unknown.data().at("execution_state"), "unknown");
    KM3_CHECK_EQ(unknown.data().at("completion_basis"), "unconfirmed");
    KM3_CHECK_EQ(unknown.error_code(), ToString(ErrorCode::ECommandRejected));
    KM3_CHECK_EQ(unknown.message(), "axis1/ticket" +
        std::to_string(targeted_stop_probe.applied_ticket) + "/revoked by explicit stop");
    KM3_CHECK_EQ(targeted_stop_probe.unknown_events, 1U);
    KM3_CHECK_EQ(targeted_stop_probe.late_confirmations, 1U);
    f.Drive(6);
    for (const auto* request : {&issued, &unissued, &other, &stop})
        KM3_CHECK_EQ(f.For(*request).size(), std::size_t{2}); // One ACK, one terminal.
    KM3_CHECK_EQ(targeted_stop_probe.submits[1], 1U);
    KM3_CHECK_EQ(targeted_stop_probe.stops[1], 1U);
}
KM3_TEST(targeted_stop_rejects_unacknowledged_permission_without_host_dispatch) {
    targeted_stop_probe = {};
    Fixture f(driver::CompletionBasis::WriteAck, 1024, false, false, false,
              TargetedStopRegistry());
    auto queued = f.Command();
    KM3_REQUIRE(f.Send(queued));
    f.Drive(3); // RT has not stepped, so this is not a Host-backed ticket.
    KM3_CHECK(f.For(queued).empty());
    auto stop = TargetedStop(f);
    KM3_REQUIRE(f.Send(stop));
    f.Drive(6);
    const auto replies = f.For(queued);
    KM3_REQUIRE(replies.size() == 1);
    KM3_CHECK_EQ(replies.front().message().type(), protocol::COMMAND_ACK);
    KM3_CHECK(!replies.front().message().command_ack().accepted());
    KM3_CHECK_EQ(replies.front().message().command_ack().error_code(),
                 ToString(ErrorCode::ECommandRejected));
    KM3_CHECK_EQ(targeted_stop_probe.stops[1], 1U);
    KM3_CHECK_EQ(targeted_stop_probe.submits[1], 0U);
    f.Drive(6, true); // Late RT permission must never revive the cancelled command.
    KM3_CHECK_EQ(targeted_stop_probe.submits[1], 0U);
    KM3_CHECK_EQ(f.For(queued).size(), std::size_t{1});
    const auto stop_replies = f.For(stop);
    KM3_REQUIRE(stop_replies.size() == 2);
    KM3_CHECK(stop_replies.front().message().command_ack().accepted());
    KM3_CHECK(stop_replies.back().message().command_result().success());
    KM3_CHECK_EQ(f.Query().driver_submit_count(), std::uint64_t{0});
}
KM3_TEST(reliable_8192_backlog_drops_bounded_replies_without_throw_and_preserves_stop_receive) {
    Fixture f(driver::CompletionBasis::WriteAck,16);
    for(unsigned n=0;n<12000;++n) {
        ipc::Request query;query.set_request_id("blocked-query-"+std::to_string(n));query.set_query_state(true);
        KM3_REQUIRE(f.Send(query,false,false));
        if(n%16==0)f.Drive(1,false,false);
    }
    f.Drive(100,false,false);
    // Drain transport after forcing real IPC backpressure beyond all 8192 slots.
    f.Drive(300,true,true);
    const auto state=f.Query(true);
    KM3_CHECK(state.reply_backpressure_count()>8192);
    KM3_CHECK(f.bridge.EmergencyLatched());
    auto stop=f.Command(true);stop.set_deadline_mono_us(1);
    KM3_REQUIRE(f.Send(stop,true,true));f.Drive(40,true,true);
    KM3_CHECK(f.Query(true).stop_request_count()>=4);
    KM3_CHECK(f.bridge.EmergencyLatched());
}
namespace {
ipc::Request ClearRequest(Fixture& f) {
    auto request=f.Command(); auto* c=request.mutable_message()->mutable_command();
    c->set_type(protocol::CMD_ESTOP_CLEAR); c->clear_params(); c->set_key_id(std::string(64,'a'));
    return request;
}
bool PersistedRunning(Fixture& f) {
    std::ifstream file(f.cfg.estop_latch_file);
    return nlohmann::json::parse(file).at("state")=="running";
}
void EstopFixture(Fixture& f) {
    auto stop=f.Command(true); KM3_REQUIRE(f.Send(stop)); f.Drive(20,true);
    KM3_REQUIRE(f.Query(true).message().status().mode()=="estop");
}
}
KM3_TEST(clear_requires_latched_all_stopped_and_independent_feedback) {
    Fixture f(driver::CompletionBasis::FeedbackReached);
    auto clear=ClearRequest(f); KM3_REQUIRE(f.Send(clear)); f.Drive(10,true);
    auto replies=f.For(clear); KM3_REQUIRE(!replies.empty());
    KM3_CHECK(!replies.front().message().command_ack().accepted());
    Fixture unknown(driver::CompletionBasis::Unconfirmed);
    EstopFixture(unknown);
    clear=ClearRequest(unknown); KM3_REQUIRE(unknown.Send(clear)); unknown.Drive(10,true);
    replies=unknown.For(clear); KM3_REQUIRE(!replies.empty());
    KM3_CHECK(!replies.front().message().command_ack().accepted());
    Fixture writeack(driver::CompletionBasis::WriteAck);
    EstopFixture(writeack); clear=ClearRequest(writeack); KM3_REQUIRE(writeack.Send(clear));
    writeack.Drive(10,true); replies=writeack.For(clear); KM3_REQUIRE(!replies.empty());
    KM3_CHECK(!replies.front().message().command_ack().accepted());
}
KM3_TEST(clear_never_uses_one_missing_stale_future_or_moving_instance_as_stopped) {
    for(const auto registry : {ReportSampleRegistry<ReportSampleMode::Missing, false>(),
                               ReportSampleRegistry<ReportSampleMode::Stale, false>(),
                               ReportSampleRegistry<ReportSampleMode::Future, false>(),
                               ReportSampleRegistry<ReportSampleMode::Invalid, false>(),
                               ReportSampleRegistry<ReportSampleMode::Moving, false>()}) {
        Fixture f(driver::CompletionBasis::FeedbackReached,1024,false,false,false,registry,{},3);
        EstopFixture(f);auto clear=ClearRequest(f);KM3_REQUIRE(f.Send(clear));f.Drive(10,true);
        auto replies=f.For(clear);KM3_REQUIRE(!replies.empty());
        KM3_CHECK(!replies.front().message().command_ack().accepted());
        KM3_CHECK(!PersistedRunning(f));
    }
}
KM3_TEST(clear_is_durable_rt_confirmed_stays_stopped_and_normal_restart_relatches) {
    Fixture f(driver::CompletionBasis::FeedbackReached); EstopFixture(f);
    const auto submits=f.Query(true).driver_submit_count();
    auto clear=ClearRequest(f); KM3_REQUIRE(f.Send(clear)); f.Drive(30,true);
    auto replies=f.For(clear); KM3_REQUIRE(replies.size()==2);
    KM3_CHECK(replies[0].message().command_ack().accepted());
    const auto& result=replies[1].message().command_result();
    KM3_CHECK(result.success() && result.data().at("execution_state")=="confirmed");
    KM3_CHECK(result.data().at("completion_basis")=="feedback_reached");
    auto state=f.Query(true); KM3_CHECK(state.message().status().mode()=="mock");
    KM3_CHECK(state.message().status().estop_state_known() && !state.message().status().estop_latched());
    KM3_CHECK_EQ(state.driver_submit_count(),submits); KM3_CHECK(PersistedRunning(f));
    for(const auto& target:state.message().status().targets()) {
        for(const auto& field:target.measured())
            if(field.first=="output_percent" || field.first=="speed_mps")
                KM3_CHECK(std::stof(field.second)==0);
    }
    std::ifstream audit(f.cfg.estop_latch_file+".signed-audit.jsonl");std::string line;
    KM3_REQUIRE(static_cast<bool>(std::getline(audit,line)));
    KM3_CHECK(nlohmann::json::parse(line)["command_id"]==clear.message().command().command_id());
    (void)f.pipeline->Shutdown(f.now); f.pipeline.reset();
    driver::BootId boot{};boot.bytes[0]=2;
    f.pipeline=std::make_unique<RuntimePipeline>(f.cfg,f.bridge,boot);
    f.Drive(10,true);state=f.Query(true);
    KM3_CHECK(state.message().status().mode()=="estop" && state.message().status().estop_latched());
    KM3_CHECK(state.message().status().estop_reasons_size()>0);
}
KM3_TEST(clear_path_c_tunnel_and_priority_one_rejected_at_boundary) {
    Fixture f(driver::CompletionBasis::FeedbackReached); EstopFixture(f);
    for(unsigned kind=0;kind<3;++kind) {
        auto clear=ClearRequest(f);
        if(kind==0)clear.set_channel(ipc::RELAY);
        if(kind==1)clear.set_tunneled(true);
        if(kind==2)clear.mutable_message()->mutable_command()->set_priority(1);
        KM3_REQUIRE(f.Send(clear));f.Drive(10,true);auto replies=f.For(clear);
        KM3_REQUIRE(!replies.empty());KM3_CHECK(!replies.front().message().command_ack().accepted());
        KM3_CHECK(f.Query(true).message().status().mode()=="estop");
    }
}
KM3_TEST(new_stop_after_durable_prepare_and_expired_commit_cannot_unlock) {
    for(unsigned race=0;race<2;++race) {
        Fixture f(driver::CompletionBasis::FeedbackReached); EstopFixture(f);
        auto clear=ClearRequest(f);
        if(race==1)clear.set_deadline_mono_us(MonotonicUs()+100000);
        KM3_REQUIRE(f.Send(clear));
        for(unsigned i=0;i<30 && !PersistedRunning(f);++i)f.Drive(1,true);
        KM3_REQUIRE(PersistedRunning(f)); // Pause before RT commit, with durable audit+running.
        if(race==0) {auto stop=f.Command(true); KM3_REQUIRE(f.Send(stop)); f.Drive(4,false);}
        else std::this_thread::sleep_for(std::chrono::milliseconds(120));
        f.Drive(15,true);auto replies=f.For(clear);
        KM3_REQUIRE(replies.size()==2);KM3_CHECK(!replies.back().message().command_result().success());
        KM3_CHECK(f.Query(true).message().status().mode()=="estop");
        KM3_CHECK(!PersistedRunning(f));
    }
}
KM3_TEST(v2_lift_relay_and_deprecated_alias_cross_actual_ipc_rt_and_driver_boundary) {
    v2_commands.clear();v2_stop_requests=0;
    Fixture f(driver::CompletionBasis::WriteAck,1024,false,false,false,V2Registry(),{},2,true);
    auto submit=[&](protocol::CommandType type,std::map<std::string,std::string> parameters,bool accepted) {
        auto request=f.Command();auto* command=request.mutable_message()->mutable_command();command->set_type(type);
        command->clear_params();for(const auto& kv:parameters)(*command->mutable_params())[kv.first]=kv.second;
        const auto before=v2_commands.size();KM3_REQUIRE(f.Send(request));f.Drive(12,true);
        const auto replies=f.For(request);bool ack=false,confirmed=false;
        for(const auto& r:replies) {
            if(r.message().has_command_ack()){ack=true;KM3_CHECK_EQ(r.message().command_ack().accepted(),accepted);}
            if(r.message().has_command_result())confirmed=r.message().command_result().success();
        }
        KM3_CHECK(ack);KM3_CHECK_EQ(v2_commands.size(),before+(accepted&&type!=protocol::CMD_STOP?1U:0U));
        if(accepted)KM3_CHECK(confirmed);
    };
    const auto state=f.Query();KM3_REQUIRE(state.message().status().capabilities().targets_size()==2);
    const auto& lift=state.message().status().capabilities().targets(0);
    KM3_CHECK_EQ(lift.position_units_size(),1);KM3_CHECK_EQ(lift.position_units(0),std::string("mm"));
    KM3_REQUIRE(lift.ranges_size()==1);KM3_CHECK_EQ(lift.ranges(0).parameter(),std::string("position"));KM3_CHECK_EQ(lift.ranges(0).unit(),std::string("mm"));
    const auto& relay=state.message().status().capabilities().targets(1);
    KM3_CHECK_EQ(relay.channels_size(),2);KM3_CHECK_EQ(relay.deprecated_brush_channel(),23U);
    submit(protocol::CMD_SET_LIFT,{{"target_id","thruster.left"},{"position","-2.5"},{"unit","mm"}},true);
    KM3_CHECK(v2_commands.back().operation==driver::Operation::SetLiftPositionMm);KM3_CHECK_EQ(v2_commands.back().payload.value,-2.5F);
    submit(protocol::CMD_SET_LIFT,{{"target_id","thruster.left"},{"position","2"},{"unit","deg"}},false);
    submit(protocol::CMD_SET_LIFT,{{"target_id","thruster.left"},{"position_steps","2"}},false);
    submit(protocol::CMD_SET_RELAY,{{"target_id","climb.main"},{"channel","17"},{"enabled","true"}},true);
    KM3_CHECK(v2_commands.back().operation==driver::Operation::SetRelayChannel);KM3_CHECK_EQ(v2_commands.back().payload.channel,17);KM3_CHECK(v2_commands.back().payload.enabled);
    submit(protocol::CMD_SET_RELAY,{{"target_id","climb.main"},{"channel","18"},{"enabled","true"}},false);
    submit(protocol::CMD_SET_RELAY,{{"target_id","climb.main"},{"channel","256"},{"enabled","true"}},false);
    submit(protocol::CMD_SET_BRUSH,{{"target_id","climb.main"},{"enabled","false"}},true);
    KM3_CHECK_EQ(v2_commands.back().payload.channel,23);KM3_CHECK(!v2_commands.back().payload.enabled);
    submit(protocol::CMD_SET_BRUSH,{{"target_id","thruster.left"},{"enabled","false"}},false);
    const auto before_stops=v2_stop_requests;
    submit(protocol::CMD_STOP,{{"target_id","thruster.left"}},true);
    KM3_CHECK_EQ(v2_stop_requests,before_stops+1); // StopLift is a dedicated RequestStop, no ordinary Submit.
}
KM3_TEST(v2_sample_fields_metadata_and_exact_int64_survive_actual_ipc) {
    Fixture f(driver::CompletionBasis::FeedbackReached,1024,false,false,false,V2SampleRegistry());
    const auto state=f.Query();KM3_REQUIRE(state.message().status().targets_size()==2);
    for(int i=0;i<2;++i) {
        const auto& t=state.message().status().targets(i);
        KM3_CHECK(t.timestamp_source()==protocol::TS_DEVICE);KM3_CHECK_EQ(t.capture_uncertainty_us(),123U);
        KM3_CHECK(t.pressure_reference()==protocol::PRESSURE_DIFFERENTIAL);
        KM3_CHECK_EQ(t.measured().at("position_counts"),i==0?std::to_string(INT64_MIN):std::to_string(INT64_MAX));
        KM3_CHECK_EQ(t.measured().at("pressure_pa"),std::string("-2.000000"));
        KM3_CHECK_EQ(t.measured().at("humidity_rh"),std::string("100.000000"));
        KM3_CHECK_EQ(t.measured().at("voltage_v"),std::string("48.000000"));
        KM3_CHECK_EQ(t.measured().at("attitude_roll_rad"),std::string("0.250000"));
        KM3_CHECK_EQ(t.measured().at("attitude_pitch_rad"),std::string("-0.500000"));
        KM3_CHECK_EQ(t.measured().at("attitude_yaw_rad"),std::string("1.000000"));
        KM3_CHECK_EQ(t.measured().at("position_deg"),std::string("-180.000000"));
    }
}

KM3_TEST(v2_signed_core_admission_crosses_ipc_rt_and_driver) {
    struct LiveClock final : core::Clock {
        std::uint64_t WallUs() const override {return WallClockUs();}
        std::uint64_t MonoUs() const override {return MonotonicUs();}
        bool Synchronized() const override {return true;}
    } clock;
    struct Store final : core::StateStore {
        std::string text=R"({"version":1,"keys":{},"commands":{}})";
        Result<std::string> Load() override {return Result<std::string>::Ok(text);}
        Status Save(const std::string& data) override {text=data;return Status::Ok();}
    } store;
    std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> key_context(EVP_PKEY_CTX_new_id(EVP_PKEY_EC,nullptr),EVP_PKEY_CTX_free);
    KM3_REQUIRE(key_context!=nullptr);KM3_REQUIRE(EVP_PKEY_keygen_init(key_context.get())==1);
    KM3_REQUIRE(EVP_PKEY_CTX_set_ec_paramgen_curve_nid(key_context.get(),NID_X9_62_prime256v1)==1);
    EVP_PKEY* generated=nullptr;KM3_REQUIRE(EVP_PKEY_keygen(key_context.get(),&generated)==1);
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(generated,EVP_PKEY_free);
    std::vector<std::uint8_t> spki(static_cast<std::size_t>(i2d_PUBKEY(key.get(),nullptr)));
    auto* cursor=spki.data();KM3_REQUIRE(i2d_PUBKEY(key.get(),&cursor)>0);
    const auto key_id=security::P256KeyId(spki);KM3_REQUIRE(key_id.ok());
    v2_commands.clear();Fixture f(driver::CompletionBasis::WriteAck,1024,false,false,false,V2Registry(),{},2,true,1000);
    core::CommandProcessor processor(f.cfg.device_id,{{key_id.value(),spki}},clock,store);
    KM3_REQUIRE(processor.Open().ok());std::uint64_t serial=0;
    auto signed_command=[&](const std::string& type,std::map<std::string,std::string> params,protocol::SignedCommand& wire) {
        auto& c=wire.command;
        c.device_id=f.cfg.device_id;c.command_id="019c0000-0000-7000-8000-00000000000"+std::to_string(++serial);
        c.command_type=type;c.params=std::move(params);c.priority=2;c.timeout_ms=1000;
        c.ts=FormatRfc3339(clock.WallUs());c.command_seq=std::to_string(serial);c.key_id=key_id.value();
        wire.message_id=core::NewUuidV4();wire.message_ts=c.ts;
        const auto canonical=security::CanonicalizeCommand(c);KM3_REQUIRE(canonical.ok());
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        KM3_REQUIRE(EVP_DigestSignInit(context.get(),nullptr,EVP_sha256(),nullptr,key.get())==1);
        std::size_t size=0;KM3_REQUIRE(EVP_DigestSign(context.get(),nullptr,&size,reinterpret_cast<const unsigned char*>(canonical.value().data()),canonical.value().size())==1);
        std::vector<std::uint8_t> signature(size);
        KM3_REQUIRE(EVP_DigestSign(context.get(),signature.data(),&size,reinterpret_cast<const unsigned char*>(canonical.value().data()),canonical.value().size())==1);
        signature.resize(size);wire.sig=security::EncodeBase64(signature);
    };
    for(const auto* type:{"lift.set_position","relay.set_channel","brush.set_enabled"}) {
        KM3_REQUIRE(processor.SetStatus(f.Query(true).message().status()));
        const std::string name=type;
        protocol::SignedCommand wire;signed_command(name,name=="lift.set_position"?std::map<std::string,std::string>{{"target_id","thruster.left"},{"position","12.5"},{"unit","mm"}}:
            name=="relay.set_channel"?std::map<std::string,std::string>{{"target_id","climb.main"},{"channel","17"},{"enabled","true"}}:
            std::map<std::string,std::string>{{"target_id","climb.main"},{"enabled","false"}},wire);
        KM3_REQUIRE(!wire.sig.empty());
        const auto admission=processor.Admit(wire,core::Channel::Direct);
        if(!admission.dispatch)std::fprintf(stderr,"signed v2 %s rejection=%s\n",name.c_str(),admission.ack.command_ack().error_code().c_str());
        KM3_REQUIRE(admission.dispatch);
        const auto encoded=core::EncodeCommandMessage(wire,clock);KM3_REQUIRE(encoded.ok());
        auto request=f.Command();*request.mutable_message()=encoded.value();request.set_deadline_mono_us(admission.deadline_mono_us);
        KM3_REQUIRE(f.Send(request));f.Drive(12,true);
        const auto replies=f.For(request);bool ack=false,confirmed=false;
        for(const auto& reply:replies) {
            if(reply.message().has_command_ack())ack=reply.message().command_ack().accepted();
            if(reply.message().has_command_result()) {
                const auto completed=processor.Complete(reply.message().command_result());
                KM3_CHECK(completed.ok());confirmed=reply.message().command_result().success();
            }
        }
        KM3_CHECK(ack && confirmed);
    }
    KM3_REQUIRE(v2_commands.size()==3);KM3_CHECK(v2_commands[0].operation==driver::Operation::SetLiftPositionMm);
    KM3_CHECK(v2_commands[1].operation==driver::Operation::SetRelayChannel && v2_commands[1].payload.channel==17);
    KM3_CHECK(v2_commands[2].operation==driver::Operation::SetRelayChannel && v2_commands[2].payload.channel==23);
    KM3_REQUIRE(processor.SetStatus(f.Query(true).message().status()));
    protocol::SignedCommand unsupported;signed_command("lift.set_position",{{"target_id","thruster.left"},{"position","1"},{"unit","deg"}},unsupported);
    KM3_REQUIRE(!unsupported.sig.empty());
    const auto refused=processor.Admit(unsupported,core::Channel::Direct);
    KM3_CHECK(!refused.dispatch && refused.ack.command_ack().error_code()=="ECOMMAND_REJECTED");
    f.Drive(5,true);KM3_CHECK_EQ(v2_commands.size(),std::size_t{3});
}

KM3_TEST(v2_dual_lift_units_keep_distinct_operations_and_independent_ranges) {
    v2_commands.clear();Fixture f(driver::CompletionBasis::WriteAck,1024,false,false,false,V2Registry(true),{},2,true,1,true);
    const auto initial=f.Query();const auto& cap=initial.message().status().capabilities().targets(0);
    KM3_CHECK_EQ(cap.position_units_size(),2);KM3_CHECK_EQ(cap.ranges_size(),2);
    auto send=[&](const char* unit,const char* position,bool accepted) {
        auto request=f.Command();auto* c=request.mutable_message()->mutable_command();c->set_type(protocol::CMD_SET_LIFT);c->clear_params();
        (*c->mutable_params())["target_id"]="thruster.left";(*c->mutable_params())["position"]=position;(*c->mutable_params())["unit"]=unit;
        const auto count=v2_commands.size();KM3_REQUIRE(f.Send(request));f.Drive(12,true);
        bool found=false;for(const auto& reply:f.For(request))if(reply.message().has_command_ack()) {
            found=true;KM3_CHECK_EQ(reply.message().command_ack().accepted(),accepted);
        }
        KM3_CHECK(found);KM3_CHECK_EQ(v2_commands.size(),count+(accepted?1U:0U));
    };
    send("deg","30",true);KM3_REQUIRE(!v2_commands.empty());KM3_CHECK(v2_commands.back().operation==driver::Operation::SetLiftPositionDeg);
    send("deg","95",false); // Valid mm range does not authorize the same number of degrees.
    send("mm","95",true);KM3_CHECK(v2_commands.back().operation==driver::Operation::SetLiftPositionMm);
    const auto state=f.Query();KM3_CHECK_EQ(state.message().status().targets(0).target().at("position_mm"),std::string("95.000000"));
}
KM3_TEST(signed_clear_reports_static_blockers_through_core_real_ipc_and_rt_and_removal_clears) {
    struct LiveClock final : core::Clock {
        std::uint64_t WallUs() const override {return WallClockUs();}
        std::uint64_t MonoUs() const override {return MonotonicUs();}
        bool Synchronized() const override {return true;}
    } clock;
    struct Store final : core::StateStore {
        std::string text=R"({"version":1,"keys":{},"commands":{}})";
        Result<std::string> Load() override {return Result<std::string>::Ok(text);}
        Status Save(const std::string& data) override {text=data;return Status::Ok();}
    } store;
    std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> key_context(EVP_PKEY_CTX_new_id(EVP_PKEY_EC,nullptr),EVP_PKEY_CTX_free);
    KM3_REQUIRE(key_context!=nullptr);KM3_REQUIRE(EVP_PKEY_keygen_init(key_context.get())==1);
    KM3_REQUIRE(EVP_PKEY_CTX_set_ec_paramgen_curve_nid(key_context.get(),NID_X9_62_prime256v1)==1);
    EVP_PKEY* generated=nullptr;KM3_REQUIRE(EVP_PKEY_keygen(key_context.get(),&generated)==1);
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(generated,EVP_PKEY_free);
    std::vector<std::uint8_t> spki(static_cast<std::size_t>(i2d_PUBKEY(key.get(),nullptr)));
    auto* cursor=spki.data();KM3_REQUIRE(i2d_PUBKEY(key.get(),&cursor)>0);
    const auto key_id=security::P256KeyId(spki);KM3_REQUIRE(key_id.ok());
    for(unsigned mask:{1U,2U,3U,0U}) {
        store.text=R"({"version":1,"keys":{},"commands":{}})";
        Fixture f(driver::CompletionBasis::FeedbackReached,1024,false,false,false,
                  ClearBlockerRegistry(),{},2,false,1000,false,mask);
        EstopFixture(f);
        const auto before=f.Query(true);
        const auto& status=before.message().status();
        KM3_REQUIRE(status.estop_latched() && status.estop_state_known());
        KM3_CHECK(status.estop_clear_supported()); // Health remains the supported contract.
        KM3_CHECK_EQ(status.capabilities().targets_size(),mask==3?4:mask?3:2);
        KM3_CHECK_EQ(status.estop_clear_blockers_size(),(mask&1U?1:0)+(mask&2U?1:0));
        if(mask&1U)KM3_CHECK_EQ(status.estop_clear_blockers(0),std::string("lift.extra:no_stop_predicate"));
        if(mask&2U)KM3_CHECK_EQ(status.estop_clear_blockers(status.estop_clear_blockers_size()-1),std::string("relay.extra:no_stop_predicate"));
        KM3_CHECK_EQ(before.stop_unknown_count(),std::uint64_t{0});
        KM3_CHECK_EQ(before.stop_outcomes_size(),status.capabilities().targets_size());
        for(const auto& outcome:before.stop_outcomes())
            KM3_CHECK_EQ(outcome.execution_state(),std::string("confirmed"));
        for(const auto& target:status.targets()) {
            KM3_CHECK(target.validity()==protocol::VALIDITY_VALID && target.sample_seq()!=0);
            KM3_CHECK(MonotonicUs()>=target.sample_mono_us());
            KM3_CHECK(MonotonicUs()-target.sample_mono_us()<=static_cast<std::uint64_t>(target.max_age_ms())*1000U);
        }
        core::TrustedKeys keys{{key_id.value(),spki}};keys.capabilities[key_id.value()]={"estop.clear"};
        core::CommandProcessor processor(f.cfg.device_id,keys,clock,store);
        KM3_REQUIRE(processor.Open().ok());KM3_REQUIRE(processor.SetStatus(status));
        std::uint64_t serial=0;
        auto signed_command=[&](const std::string& type,std::map<std::string,std::string> params,protocol::SignedCommand& wire) {
            auto& c=wire.command;
            c.device_id=f.cfg.device_id;c.command_id="019c0000-0000-7000-8000-00000000000"+std::to_string(++serial);
            c.command_type=type;c.params=std::move(params);c.priority=2;c.timeout_ms=1000;
            c.ts=FormatRfc3339(clock.WallUs());c.command_seq=std::to_string(serial);c.key_id=key_id.value();
            wire.message_id=core::NewUuidV4();wire.message_ts=c.ts;
            const auto canonical=security::CanonicalizeCommand(c);KM3_REQUIRE(canonical.ok());
            std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
            KM3_REQUIRE(EVP_DigestSignInit(context.get(),nullptr,EVP_sha256(),nullptr,key.get())==1);
            std::size_t size=0;KM3_REQUIRE(EVP_DigestSign(context.get(),nullptr,&size,reinterpret_cast<const unsigned char*>(canonical.value().data()),canonical.value().size())==1);
            std::vector<std::uint8_t> signature(size);
            KM3_REQUIRE(EVP_DigestSign(context.get(),signature.data(),&size,reinterpret_cast<const unsigned char*>(canonical.value().data()),canonical.value().size())==1);
            signature.resize(size);wire.sig=security::EncodeBase64(signature);
        };
        protocol::SignedCommand wire;signed_command("estop.clear",{},wire);
        KM3_REQUIRE(!wire.sig.empty());
        auto tampered=wire;tampered.command.timeout_ms=999;
        const auto bad_signature=processor.Admit(tampered,core::Channel::Direct);
        KM3_CHECK(!bad_signature.dispatch && bad_signature.ack.command_ack().error_code()=="EUNAUTHORIZED");
        const auto admission=processor.Admit(wire,core::Channel::Direct);
        KM3_REQUIRE(admission.dispatch); // Actual P-256 verification and durable core admission.
        const auto encoded=core::EncodeCommandMessage(wire,clock);KM3_REQUIRE(encoded.ok());
        auto request=f.Command();*request.mutable_message()=encoded.value();
        request.set_deadline_mono_us(admission.deadline_mono_us);
        KM3_REQUIRE(f.Send(request));f.Drive(30,true);
        const auto replies=f.For(request);KM3_REQUIRE(!replies.empty());
        const auto& ack=replies.front().message().command_ack();
        KM3_CHECK_EQ(ack.accepted(),mask==0);
        KM3_CHECK_EQ(ack.error_code(),std::string(mask==0?"EOK":"ECOMMAND_REJECTED"));
        if(mask) {
            KM3_CHECK_EQ(ack.message(),std::string(mask&1U?"lift.extra:no_stop_predicate":"relay.extra:no_stop_predicate"));
            KM3_CHECK_EQ(replies.size(),std::size_t{1});KM3_CHECK(!PersistedRunning(f));
            KM3_CHECK(f.bridge.EmergencyLatched());
        } else {
            KM3_REQUIRE(replies.size()==2);KM3_REQUIRE(replies.back().message().has_command_result());
            const auto& result=replies.back().message().command_result();
            KM3_CHECK(result.success());KM3_CHECK_EQ(result.data().at("execution_state"),std::string("confirmed"));
            KM3_CHECK_EQ(result.data().at("completion_basis"),std::string("feedback_reached"));
            KM3_CHECK(processor.Complete(result).ok());KM3_CHECK(PersistedRunning(f));
            KM3_CHECK(!f.bridge.EmergencyLatched());
        }
        const auto after=f.Query(true).message().status();
        KM3_CHECK(after.estop_state_known() && after.estop_clear_supported());
        KM3_CHECK_EQ(after.estop_latched(),mask!=0);
        KM3_CHECK_EQ(after.estop_clear_blockers_size(),status.estop_clear_blockers_size());
    }
}

namespace {
unsigned p3f_pipeline_mode=0;
class P3fPipelineDriver final : public driver::IDriver, public lift::ICommandDetailSource {
    driver::SoftwareDriver delegate_; driver::InstanceId id_; driver::ResultEvent current_{};
public:
    explicit P3fPipelineDriver(const driver::DriverFactoryContext& c)
        :delegate_(c,c.config->model=="fixture_lift"?V2Driver::LiftOps():c.config->model=="fixture_relay"?V2Driver::RelayOps():DelayedSecondStop::Operations(),c.config->model=="fixture_relay"?1:2),id_(c.config->instance_id){}
    Result<driver::CommandTicket> Submit(const driver::DriverCommand& c)override{return delegate_.Submit(c);}
    Result<driver::CommandTicket> RequestStop(const driver::StopRequest& r)override{return delegate_.RequestStop(r);}
    Status ReadSnapshot(driver::InstanceId id,driver::DriverSnapshot& s)const override{return delegate_.ReadSnapshot(id,s);}
    Result<driver::ResultEvent> PollResult()override{
        auto e=delegate_.PollResult();if(!e.ok())return e;
        auto value=e.value();if(p3f_pipeline_mode && value.phase==driver::Phase::Confirmed){
            if(id_==1){value.phase=driver::Phase::Unknown;value.error=ErrorCode::ECommandTimeout;value.completion_basis=driver::CompletionBasis::Unconfirmed;}
            else if(p3f_pipeline_mode==1){value.phase=driver::Phase::Failed;value.error=ErrorCode::ECommandRejected;value.completion_basis=driver::CompletionBasis::Unconfirmed;}
        }current_=value;return Result<driver::ResultEvent>::Ok(value);
    }
    bool ReadCommandDetail(driver::CommandTicket ticket,lift::CommandDetail& out)const noexcept override{
        if(!ticket||ticket!=current_.ticket || (p3f_pipeline_mode==2 && id_==1))return false;
        out={};out.ticket=ticket;out.instance_id=id_;
        std::snprintf(out.message,sizeof(out.message),"axis%u/%s",unsigned(id_),current_.phase==driver::Phase::Unknown?"unknown":current_.phase==driver::Phase::Failed?"failed":current_.phase==driver::Phase::Confirmed?"confirmed":current_.phase==driver::Phase::Sent?"sent":"accepted");return true;
    }
};
driver::DriverModelRegistry P3fPipelineRegistry(){
    static driver::DriverModelRegistration regs[]{V2Registry().entries[0],V2Registry().entries[1]};
    for(auto& r:regs){r.factory.create=[](const driver::DriverInstanceConfig&,driver::DriverFactoryContext& c)->Result<driver::IDriver*>{return Result<driver::IDriver*>::Ok(new P3fPipelineDriver(c));};r.factory.destroy=[](driver::IDriver* d)noexcept{delete d;};}return {regs,2};
}
}
KM3_TEST(p3f_stop_aggregate_message_follows_unknown_error_and_absence_clears_prior_text){
    for(unsigned mode:{1U,2U})for(bool reverse:{false,true}){
        p3f_pipeline_mode=mode;
        Fixture f(driver::CompletionBasis::WriteAck,1024,false,false,false,P3fPipelineRegistry(),{},2,true,1000);
        if(reverse){(void)f.pipeline->Shutdown(f.now);f.pipeline.reset();f.client.reset();std::reverse(f.cfg.instances.begin(),f.cfg.instances.end());driver::BootId boot{};boot.bytes[0]=2;f.pipeline=std::make_unique<RuntimePipeline>(f.cfg,f.bridge,boot,1024,P3fPipelineRegistry());f.client=std::make_unique<IpcClient>(f.cfg.ipc.command_endpoint,f.cfg.ipc.state_endpoint);f.Drive(10);}
        auto stop=f.Command(true);KM3_REQUIRE(f.Send(stop));f.Drive(12,true);auto replies=f.For(stop);KM3_REQUIRE(replies.size()==2);
        const auto& result=replies.back().message().command_result();KM3_CHECK(!result.success());KM3_CHECK_EQ(result.error_code(),ToString(ErrorCode::ECommandTimeout));
        KM3_CHECK_EQ(result.data().at("execution_state"),"unknown");KM3_CHECK_EQ(result.message(),mode==2?ToString(ErrorCode::ECommandTimeout):"axis1/unknown");
    }
    p3f_pipeline_mode=0;
}

KM3_TEST(p3f_signed_detail_crosses_core_ipc_rt_with_exact_terminal_message) {
    struct LiveClock final : core::Clock {
        std::uint64_t WallUs() const override {return WallClockUs();}
        std::uint64_t MonoUs() const override {return MonotonicUs();}
        bool Synchronized() const override {return true;}
    } clock;
    struct Store final : core::StateStore {
        std::string text=R"({"version":1,"keys":{},"commands":{}})";
        Result<std::string> Load() override {return Result<std::string>::Ok(text);}
        Status Save(const std::string& data) override {text=data;return Status::Ok();}
    } store;
    std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> key_context(EVP_PKEY_CTX_new_id(EVP_PKEY_EC,nullptr),EVP_PKEY_CTX_free);
    KM3_REQUIRE(key_context!=nullptr);KM3_REQUIRE(EVP_PKEY_keygen_init(key_context.get())==1);
    KM3_REQUIRE(EVP_PKEY_CTX_set_ec_paramgen_curve_nid(key_context.get(),NID_X9_62_prime256v1)==1);
    EVP_PKEY* generated=nullptr;KM3_REQUIRE(EVP_PKEY_keygen(key_context.get(),&generated)==1);
    std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(generated,EVP_PKEY_free);
    std::vector<std::uint8_t> spki(static_cast<std::size_t>(i2d_PUBKEY(key.get(),nullptr)));
    auto* cursor=spki.data();KM3_REQUIRE(i2d_PUBKEY(key.get(),&cursor)>0);
    const auto key_id=security::P256KeyId(spki);KM3_REQUIRE(key_id.ok());
    p3f_pipeline_mode=0;Fixture f(driver::CompletionBasis::WriteAck,1024,false,false,false,P3fPipelineRegistry(),{},2,true,1000);
    core::CommandProcessor processor(f.cfg.device_id,{{key_id.value(),spki}},clock,store);
    KM3_REQUIRE(processor.Open().ok());std::uint64_t serial=0;
    auto signed_command=[&](const std::string& type,std::map<std::string,std::string> params,protocol::SignedCommand& wire) {
        auto& c=wire.command;
        c.device_id=f.cfg.device_id;c.command_id="019c0000-0000-7000-8000-00000000000"+std::to_string(++serial);
        c.command_type=type;c.params=std::move(params);c.priority=2;c.timeout_ms=1000;
        c.ts=FormatRfc3339(clock.WallUs());c.command_seq=std::to_string(serial);c.key_id=key_id.value();
        wire.message_id=core::NewUuidV4();wire.message_ts=c.ts;
        const auto canonical=security::CanonicalizeCommand(c);KM3_REQUIRE(canonical.ok());
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        KM3_REQUIRE(EVP_DigestSignInit(context.get(),nullptr,EVP_sha256(),nullptr,key.get())==1);
        std::size_t size=0;KM3_REQUIRE(EVP_DigestSign(context.get(),nullptr,&size,reinterpret_cast<const unsigned char*>(canonical.value().data()),canonical.value().size())==1);
        std::vector<std::uint8_t> signature(size);
        KM3_REQUIRE(EVP_DigestSign(context.get(),signature.data(),&size,reinterpret_cast<const unsigned char*>(canonical.value().data()),canonical.value().size())==1);
        signature.resize(size);wire.sig=security::EncodeBase64(signature);
    };
    for(const auto* type:{"lift.set_position","relay.set_channel","brush.set_enabled"}) {
        KM3_REQUIRE(processor.SetStatus(f.Query(true).message().status()));
        const std::string name=type;
        protocol::SignedCommand wire;signed_command(name,name=="lift.set_position"?std::map<std::string,std::string>{{"target_id","thruster.left"},{"position","12.5"},{"unit","mm"}}:
            name=="relay.set_channel"?std::map<std::string,std::string>{{"target_id","climb.main"},{"channel","17"},{"enabled","true"}}:
            std::map<std::string,std::string>{{"target_id","climb.main"},{"enabled","false"}},wire);
        KM3_REQUIRE(!wire.sig.empty());
        const auto admission=processor.Admit(wire,core::Channel::Direct);
        if(!admission.dispatch)std::fprintf(stderr,"signed v2 %s rejection=%s\n",name.c_str(),admission.ack.command_ack().error_code().c_str());
        KM3_REQUIRE(admission.dispatch);
        const auto encoded=core::EncodeCommandMessage(wire,clock);KM3_REQUIRE(encoded.ok());
        auto request=f.Command();*request.mutable_message()=encoded.value();request.set_deadline_mono_us(admission.deadline_mono_us);
        KM3_REQUIRE(f.Send(request));f.Drive(12,true);
        const auto replies=f.For(request);bool ack=false,confirmed=false;
        for(const auto& reply:replies) {
            if(reply.message().has_command_ack())ack=reply.message().command_ack().accepted();
            if(reply.message().has_command_result()) {
                const auto completed=processor.Complete(reply.message().command_result());
                KM3_CHECK(completed.ok());confirmed=reply.message().command_result().success();
                KM3_CHECK_EQ(reply.message().command_result().message(),name=="lift.set_position"?"axis1/confirmed":"axis2/confirmed");
                KM3_CHECK_EQ(reply.message().command_result().data().at("completion_basis"),"write_ack");
            }
        }
        KM3_CHECK(ack && confirmed);
    }
}

namespace {
struct ReceiveTimeExchange {
    bool sent = false;
    std::uint64_t first_tick_begin_us = 0;
    std::uint64_t queued_observed_us = 0;
    std::uint64_t reply_observed_us = 0;
    std::vector<ipc::Reply> replies;
};
// Use the actual IPC transport and keep caller_now frozen until the real queue
// is observed; subsequent Tick calls may advance on the actual monotonic clock.
ReceiveTimeExchange ExchangeAtCallerTime(Fixture& fixture, const ipc::Request& request,
                                        std::uint64_t caller_now) {
    ReceiveTimeExchange exchange;
    const auto send_until = MonotonicUs() + 100000;
    do {
        exchange.sent = fixture.client->Send(request).ok();
        if (!exchange.sent)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (!exchange.sent && MonotonicUs() < send_until);
    if (!exchange.sent)
        return exchange;
    fixture.now = caller_now;
    const auto receive_until = MonotonicUs() + 100000;
    do {
        if (!exchange.first_tick_begin_us)
            exchange.first_tick_begin_us = MonotonicUs();
        fixture.pipeline->Tick(exchange.queued_observed_us ? std::max(caller_now, MonotonicUs()) : caller_now);
        // This is an observation after Tick, not a fabricated Receive timestamp.
        if (!exchange.queued_observed_us && fixture.bridge.QueuedCommands())
            exchange.queued_observed_us = MonotonicUs();
        ipc::Reply reply;
        bool done = false;
        while (fixture.client->Poll(reply)) {
            fixture.replies.push_back(reply);
            if (reply.request_id() != request.request_id())
                continue;
            if (!exchange.reply_observed_us)
                exchange.reply_observed_us = MonotonicUs();
            exchange.replies.push_back(reply);
            done = done || reply.message().has_command_result() ||
                   (reply.message().has_command_ack() &&
                    !reply.message().command_ack().accepted());
        }
        if (done)
            break;
        // Only a genuinely admitted ordinary request releases the RT Step.
        // Waiting for IPC delivery alone never manufactures an authorization.
        if (exchange.queued_observed_us)
            fixture.bridge.Step(std::max(caller_now, MonotonicUs()));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (MonotonicUs() < receive_until);
    return exchange;
}
void PrintReceiveTimeExchange(const char* label, std::uint64_t caller_now,
                             std::uint64_t created_us, const ipc::Request& request,
                             const ReceiveTimeExchange& exchange, const ipc::State& state) {
    std::printf("receive-time %s caller=%llu created=%llu deadline=%llu "
                "first_tick_begin=%llu queued_observed=%llu reply_observed=%llu "
                "replies=%zu Submit=%llu dispatch=%llu ack_accepted=%d "
                "ack_error=%s terminal_success=%d\n", label,
                static_cast<unsigned long long>(caller_now),
                static_cast<unsigned long long>(created_us),
                static_cast<unsigned long long>(request.deadline_mono_us()),
                static_cast<unsigned long long>(exchange.first_tick_begin_us),
                static_cast<unsigned long long>(exchange.queued_observed_us),
                static_cast<unsigned long long>(exchange.reply_observed_us),
                exchange.replies.size(),
                static_cast<unsigned long long>(state.driver_submit_count()),
                static_cast<unsigned long long>(state.driver_dispatch_count()),
                !exchange.replies.empty() &&
                    exchange.replies.front().message().command_ack().accepted(),
                exchange.replies.empty() ? "none" :
                    exchange.replies.front().message().command_ack().error_code().c_str(),
                exchange.replies.size() == 2 &&
                    exchange.replies.back().message().command_result().success());
}
}  // namespace

KM3_TEST(receive_time_admission_accepts_full_horizon_created_after_tick_sample) {
    Fixture f;
    const auto caller_now = MonotonicUs();
    std::uint64_t created_us;
    do { created_us = MonotonicUs(); } while (created_us <= caller_now);
    auto request = f.Command();
    request.set_deadline_mono_us(created_us + 1000000);
    KM3_REQUIRE(request.message().command().timeout_ms() == 1000);
    KM3_REQUIRE(created_us > caller_now);
    KM3_REQUIRE(request.deadline_mono_us() > caller_now + 1000000);
    const auto exchange = ExchangeAtCallerTime(f, request, caller_now);
    const auto state = f.Query(true);
    PrintReceiveTimeExchange("full-horizon", caller_now, created_us, request, exchange, state);
    KM3_REQUIRE(exchange.sent);
    KM3_REQUIRE(!exchange.replies.empty()); // A real response proves Receive reached this request.
    const bool admission_accepted = exchange.replies.front().message().has_command_ack() &&
                                   exchange.replies.front().message().command_ack().accepted();
    const bool admission_submitted_once = state.driver_submit_count() == 1 &&
                                         state.driver_dispatch_count() == 1;
    const bool admission_honest_terminal = exchange.replies.size() == 2 &&
        exchange.replies.back().message().has_command_result() &&
        exchange.replies.back().message().command_result().success() &&
        exchange.replies.back().message().command_result().data().count("execution_state") &&
        exchange.replies.back().message().command_result().data().count("completion_basis") &&
        exchange.replies.back().message().command_result().data().at("execution_state") ==
            "confirmed" &&
        exchange.replies.back().message().command_result().data().at("completion_basis") ==
            "write_ack";
    KM3_CHECK(admission_accepted);
    KM3_CHECK(admission_submitted_once);
    KM3_CHECK(admission_honest_terminal);
    // On the repaired path the real RT queue proves admission before any RT Step.
    KM3_CHECK(!admission_accepted || exchange.queued_observed_us >= created_us);
}

KM3_TEST(receive_time_admission_preserves_expiry_future_horizon_and_later_caller_boundary) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        Fixture f;
        const auto created_us = MonotonicUs();
        const auto caller_now = created_us + (mode == 2 ? 500000 : 0);
        auto request = f.Command();
        // Mode 2 is still live on the real clock, but expired at the explicitly
        // supplied later caller boundary. The maximum must retain that boundary.
        request.set_deadline_mono_us(mode == 0 ? 1 : mode == 1 ? created_us + 61000000
                                                                            : caller_now - 1);
        const auto exchange = ExchangeAtCallerTime(f, request, caller_now);
        const auto state = f.Query(true);
        PrintReceiveTimeExchange(mode == 0 ? "expired" : mode == 1 ? "future" : "later-caller",
                                 caller_now, created_us, request, exchange, state);
        KM3_REQUIRE(exchange.sent);
        KM3_REQUIRE(exchange.replies.size() == 1);
        KM3_CHECK(exchange.replies.front().message().has_command_ack());
        KM3_CHECK(!exchange.replies.front().message().command_ack().accepted());
        KM3_CHECK_EQ(exchange.replies.front().message().command_ack().error_code(),
                     std::string("ECOMMAND_TIMEOUT"));
        KM3_CHECK_EQ(state.driver_submit_count(), std::uint64_t{0});
        KM3_CHECK_EQ(state.driver_dispatch_count(), std::uint64_t{0});
        KM3_CHECK_EQ(exchange.queued_observed_us, std::uint64_t{0});
    }
}

KM3_TEST(receive_time_admission_preserves_expired_signed_stop_exceptions) {
    for (const bool estop : {false, true}) {
        Fixture f;
        const auto caller_now = MonotonicUs();
        auto request = f.Command(estop);
        if (!estop) {
            auto* command = request.mutable_message()->mutable_command();
            command->set_type(protocol::CMD_STOP);
            command->mutable_params()->clear();
            (*command->mutable_params())["target_id"] = "climb.main";
        }
        request.set_deadline_mono_us(1);
        const auto exchange = ExchangeAtCallerTime(f, request, caller_now);
        const auto state = f.Query(true);
        PrintReceiveTimeExchange(estop ? "expired-estop" : "expired-stop", caller_now,
                                 caller_now, request, exchange, state);
        KM3_REQUIRE(exchange.sent);
        KM3_REQUIRE(exchange.replies.size() == 2);
        KM3_REQUIRE(exchange.replies.back().message().has_command_result());
        KM3_REQUIRE(exchange.replies.back().message().command_result().data().count("execution_state"));
        KM3_CHECK(exchange.replies.front().message().command_ack().accepted());
        KM3_CHECK(exchange.replies.back().message().command_result().success());
        KM3_CHECK_EQ(exchange.replies.back().message().command_result().data().at("execution_state"),
                     std::string("confirmed"));
        KM3_CHECK_EQ(state.stop_request_count(), estop ? std::uint64_t{2} : std::uint64_t{1});
        KM3_CHECK_EQ(state.driver_submit_count(), std::uint64_t{0});
        KM3_CHECK_EQ(state.driver_dispatch_count(), std::uint64_t{0});
        KM3_CHECK_EQ(f.bridge.EmergencyLatched(), estop);
    }
}

KM3_TEST_MAIN()
