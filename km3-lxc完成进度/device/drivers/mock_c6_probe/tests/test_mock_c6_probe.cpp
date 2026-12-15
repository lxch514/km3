#include <algorithm>
#include <chrono>
#include <filesystem>
#include <thread>
#include <unistd.h>
#include "km3/middleware/ipc.hpp"
#include "km3/middleware/runtime_pipeline.hpp"
#include <string>
#include "km3/clock.hpp"
#include "km3/driver_host.hpp"
#include "test_harness.hpp"
using namespace km3;
using namespace km3::driver;
namespace {
BootId Boot() { BootId id{}; id.bytes[0] = 6; return id; }
DeviceConfig Fixture(bool include_probe = true) {
    DeviceConfig config;
    BusEndpoint bus; bus.logical = "fixture.software"; bus.device = "software:c6.fixture"; bus.protocol = "software";
    config.mock_buses.push_back(bus);
    if (include_probe) {
        DriverInstance instance;
        instance.instance_id = 3; instance.runtime_id = "fixture.probe"; instance.inventory_id = "fixture.c6";
        instance.model = "mock_c6_probe"; instance.bus = bus.logical; instance.address = 3;
        instance.limits = {60, 0}; instance.limits_present = true; instance.max_age_ms = 1000;
        instance.stop_policy_approved = true; instance.completion_basis = CompletionBasis::FeedbackReached;
        config.instances.push_back(instance);
    }
    return config;
}
class RejectPhysicalFactory final : public HostTransportFactory {
public:
    unsigned calls = 0;
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override {
        ++calls; return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EInternal);
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override {
        ++calls; return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EInternal);
    }
};
}
KM3_TEST(directory_registry_add_remove_and_fresh_feedback_use_no_physical_bus) {
    const auto registry = BuiltinDriverRegistry();
    bool found = false;
    for (std::size_t i = 0; i < registry.count; ++i)
        if (std::string(registry.entries[i].factory.model) == "mock_c6_probe") found = true;
    KM3_REQUIRE(found); // Actual generated registry/linkage, not a direct registration call.
    RejectPhysicalFactory transport;
    DriverHost host;
    KM3_REQUIRE(host.Start(Fixture(false), registry, Boot(), &transport).ok());
    KM3_CHECK(host.Capabilities().empty());
    KM3_CHECK(host.Close().ok());
    KM3_REQUIRE(host.Start(Fixture(), registry, Boot(), &transport).ok());
    KM3_REQUIRE(host.Capabilities().size() == 1);
    const auto& capability = host.Capabilities().front();
    KM3_CHECK_EQ(capability.runtime_id, std::string("fixture.probe"));
    KM3_CHECK_EQ(capability.kind, std::string("c6_probe"));
    KM3_CHECK_EQ(capability.source, std::string("mock"));
    KM3_CHECK(capability.available);
    host.Tick(MonotonicUs() + 100);
    DriverSnapshot snapshot{};
    KM3_REQUIRE(host.ReadSnapshot(3, snapshot).ok());
    KM3_CHECK(IsSnapshotFresh(snapshot, snapshot.received_mono_us));
    const auto first_sequence = snapshot.sample_seq;
    DriverCommand command{};
    command.instance_id = 3; command.operation = Operation::SetThrusterPercent;
    command.deadline_mono_us = MonotonicUs() + 1000000;
    command.payload.kind = PayloadKind::Percent; command.payload.value = 37.25F;
    const auto ticket = host.Submit(command); KM3_REQUIRE(ticket.ok());
    host.Tick(MonotonicUs() + 200);
    unsigned accepted = 0, sent = 0, confirmed = 0;
    for (unsigned i = 0; i < 8; ++i) {
        auto event = host.PollResult(); if (!event.ok()) break;
        KM3_CHECK(ValidateResultEvent(event.value()).ok());
        KM3_CHECK_EQ(event.value().ticket, ticket.value());
        if (event.value().phase == Phase::Accepted) ++accepted;
        if (event.value().phase == Phase::Sent) ++sent;
        if (event.value().phase == Phase::Confirmed) {
            ++confirmed; KM3_CHECK(event.value().completion_basis == CompletionBasis::FeedbackReached);
        }
    }
    KM3_CHECK_EQ(accepted, 1U); KM3_CHECK_EQ(sent, 1U); KM3_CHECK_EQ(confirmed, 1U);
    KM3_REQUIRE(host.ReadSnapshot(3, snapshot).ok());
    KM3_CHECK(snapshot.sample_seq > first_sequence);
    KM3_CHECK_EQ(snapshot.target.percent, 37.25F);
    KM3_CHECK_EQ(snapshot.measured.percent, 37.25F);
    KM3_CHECK(IsSnapshotFresh(snapshot, snapshot.received_mono_us));
    KM3_CHECK_EQ(transport.calls, 0U);
    KM3_CHECK_EQ(host.Stats().endpoint_owner_count, std::uint64_t{1});
    KM3_CHECK_EQ(host.Stats().endpoint_open_count, std::uint64_t{0});
    KM3_CHECK_EQ(host.Stats().can_received, std::uint64_t{0});
    KM3_CHECK(host.Close().ok());
    KM3_REQUIRE(host.Start(Fixture(false), registry, Boot(), &transport).ok());
    KM3_CHECK(host.Capabilities().empty());
    KM3_CHECK(!host.FindInstance("fixture.probe").ok());
    KM3_CHECK(host.Close().ok());
}
KM3_TEST(software_model_rejects_physical_binding_before_transport_creation) {
    auto config = Fixture();
    auto endpoint = config.mock_buses.front(); config.mock_buses.clear();
    endpoint.device = "fixture-can"; endpoint.protocol = "raw"; config.can.push_back(endpoint);
    RejectPhysicalFactory transport; DriverHost host;
    KM3_CHECK(!host.Start(config, BuiltinDriverRegistry(), Boot(), &transport).ok());
    KM3_CHECK_EQ(transport.calls, 0U);
    KM3_CHECK_EQ(host.Stats().endpoint_open_count, std::uint64_t{0});
}

KM3_TEST(unique_probe_kind_and_fresh_sample_are_published_through_unchanged_ipc_pipeline) {
    using namespace km3::middleware;
    char pattern[] = "/tmp/km3-c6-ipc-XXXXXX";
    const auto path = ::mkdtemp(pattern); KM3_REQUIRE(path != nullptr);
    struct Cleanup { std::string path; ~Cleanup() { std::filesystem::remove_all(path); } } cleanup{path};
    auto config = Fixture();
    config.device_id = "fixture-c6"; config.status_interval_ms = 1;
    config.ipc.command_endpoint = "ipc://" + cleanup.path + "/command";
    config.ipc.state_endpoint = "ipc://" + cleanup.path + "/state";
    RtBridge bridge{control::SafetyThresholds{}};
    RuntimePipeline pipeline(config, bridge, Boot()); // Default actual generated registry.
    IpcClient client(config.ipc.command_endpoint, config.ipc.state_endpoint);
    bool observed = false;
    for (unsigned attempt = 0; attempt < 200 && !observed; ++attempt) {
        pipeline.Tick(MonotonicUs());
        ipc::State state;
        while (client.PollState(state)) {
            const auto& report = state.message().status();
            if (report.capabilities().targets_size() != 1 || report.targets_size() != 1) continue;
            const auto& capability = report.capabilities().targets(0);
            const auto& sample = report.targets(0);
            if (sample.validity() != protocol::VALIDITY_VALID) continue;
            observed = true;
            KM3_CHECK_EQ(capability.target_id(), config.instances.front().runtime_id);
            KM3_CHECK_EQ(capability.kind(), std::string("c6_probe"));
            KM3_CHECK_EQ(capability.reason(), std::string("mock"));
            KM3_CHECK(capability.available());
            KM3_REQUIRE(capability.supported_commands_size() == 1);
            KM3_CHECK(capability.supported_commands(0) == protocol::CMD_SET_THRUSTER);
            KM3_CHECK(sample.sample_seq() > 0);
            KM3_CHECK_EQ(sample.clock_domain(), std::string("device_monotonic"));
            KM3_CHECK_EQ(sample.max_age_ms(), config.instances.front().max_age_ms);
            KM3_CHECK(!sample.measured().empty());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    KM3_CHECK(observed);
    (void)pipeline.Shutdown(MonotonicUs()); // Pending durable safety receipts are not called successful shutdown.
}
KM3_TEST_MAIN()
