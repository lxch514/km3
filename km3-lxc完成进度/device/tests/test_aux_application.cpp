#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <linux/can.h>
#include <linux/can/netlink.h>
#include <pthread.h>
#include <sys/stat.h>
#include <thread>

#include <nlohmann/json.hpp>

#include "../src/aux_hardware/classic_bus.hpp"
#include "../src/lift/binding.hpp"
#include "km3/aux_hardware/runtime.hpp"
#include "km3/clock.hpp"
#include "km3/middleware/ipc.hpp"
#include "km3/middleware/runtime_pipeline.hpp"
#include "test_harness.hpp"

namespace {
using namespace km3;
using namespace km3::driver;
using namespace std::chrono_literals;
using Json = nlohmann::json;
constexpr BootId kBoot{{1}};

Json SampleConfig() {
    std::ifstream file(KM3_REPO_ROOT "/device/config/examples/aux-hardware.json");
    return Json::parse(file);
}

struct Counters {
    std::atomic<unsigned> can_open{0}, can_close{0}, encoder_open{0}, imu_open{0};
    std::atomic<unsigned> can_send{0}, encoder_read{0}, imu_read{0}, serial_write{0}, link_read{0};
    std::atomic<unsigned> wrong_owner{0};
    std::thread::id caller = std::this_thread::get_id();
    void CheckOwner(std::thread::id owner) {
        int policy = 0;
        sched_param parameters{};
        if (std::this_thread::get_id() != owner || owner == caller ||
            pthread_getschedparam(pthread_self(), &policy, &parameters) != 0 || policy != SCHED_OTHER)
            ++wrong_owner;
    }
};

class CanFixture : public ICanDevice {
public:
    explicit CanFixture(Counters* counts = nullptr) : counters(counts) {}
    std::deque<CanFrame> rx;
    std::vector<CanFilter> filters;
    CanFrame reply_after_send{};
    bool auto_reply = false, opened = false;
    Counters* counters;
    std::thread::id owner = std::this_thread::get_id();
    const std::string name = "can-2";

    CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
    CanCapabilities Capabilities() const override { return {}; }
    const std::string& LogicalName() const noexcept override { return name; }
    Status Open() noexcept override {
        if (counters) { counters->CheckOwner(owner); ++counters->can_open; }
        opened = true;
        return Status::Ok();
    }
    Status Close() noexcept override {
        if (counters) { counters->CheckOwner(owner); ++counters->can_close; }
        opened = false;
        return Status::Ok();
    }
    bool IsOpen() const noexcept override { return opened; }
    DeviceStatus StatusOf() const override { return {}; }
    Status Send(const CanFrame&) noexcept override {
        if (counters) { counters->CheckOwner(owner); ++counters->can_send; }
        if (auto_reply) rx.push_back(reply_after_send);
        return Status::Ok();
    }
    Result<CanFrame> Receive(int timeout_ms) override {
        if (counters) counters->CheckOwner(owner);
        if (rx.empty()) {
            if (timeout_ms) std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
            return Result<CanFrame>::Err(ErrorCode::ECommandTimeout);
        }
        auto value = rx.front();
        rx.pop_front();
        return Result<CanFrame>::Ok(value);
    }
    Status SetFilters(const std::vector<CanFilter>& value) override {
        if (counters) counters->CheckOwner(owner);
        filters = value;
        return Status::Ok();
    }
    CanBusStats Stats() const override { return {}; }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }
};

class SerialFixture final : public IRs485Device {
public:
    SerialFixture(Counters& counts, BusEndpoint endpoint)
        : counts_(counts), endpoint_(std::move(endpoint)), encoder_(endpoint_.baudrate == 2500000) {}
    const std::string& LogicalName() const noexcept override { return endpoint_.logical; }
    Rs485Backend Backend() const noexcept override { return Rs485Backend::UsbSerial; }
    const SerialConfig& Config() const noexcept override { return endpoint_.serial; }
    bool IsOpen() const noexcept override { return opened_; }
    DeviceStatus StatusOf() const override { return {}; }
    Status Open() noexcept override {
        counts_.CheckOwner(owner_);
        ++(encoder_ ? counts_.encoder_open : counts_.imu_open);
        opened_ = true;
        return Status::Ok();
    }
    Status Close() noexcept override {
        counts_.CheckOwner(owner_);
        opened_ = false;
        return Status::Ok();
    }
    Result<ModbusResponse> ModbusRead(std::uint8_t address, ModbusFunction op,
                                      std::uint16_t reg, std::uint16_t count) override {
        counts_.CheckOwner(owner_);
        if (encoder_ || address != 0x65 || op != ModbusFunction::ReadHoldingRegisters ||
            reg != 0x003d || count != 3)
            return Result<ModbusResponse>::Err(ErrorCode::EInvalidRequest);
        ++counts_.imu_read;
        return Result<ModbusResponse>::Ok({{0x4000, 0xc000, 0x0000}, 25000});
    }
    Status ModbusWrite(std::uint8_t, ModbusFunction, std::uint16_t,
                       const std::vector<std::uint16_t>&) override {
        ++counts_.serial_write;
        return Status(ErrorCode::ECommandRejected);
    }
    Result<std::vector<std::uint8_t>> Transact(const std::vector<std::uint8_t>& request,
                                                std::size_t length) override {
        counts_.CheckOwner(owner_);
        if (!encoder_ || request != std::vector<std::uint8_t>{0x1a} || length != 11)
            return Result<std::vector<std::uint8_t>>::Err(ErrorCode::EInvalidRequest);
        ++counts_.encoder_read;
        return Result<std::vector<std::uint8_t>>::Ok(
            {0x1a, 0, 1, 0, 0, 0x11, 0, 0, 0, 0, 0x0a});
    }
    Status WriteOnly(const std::vector<std::uint8_t>&) override {
        ++counts_.serial_write;
        return Status(ErrorCode::ECommandRejected);
    }
    Rs485BusStats Stats() const override { return {}; }
private:
    Counters& counts_;
    BusEndpoint endpoint_;
    const bool encoder_;
    bool opened_ = false;
    const std::thread::id owner_ = std::this_thread::get_id();
};

aux::RuntimeTestTransports Inject(Counters& counts) {
    return {
        &counts,
        [](void* context, const BusEndpoint&) -> std::unique_ptr<ICanDevice> {
            return std::make_unique<CanFixture>(static_cast<Counters*>(context));
        },
        [](void* context, const BusEndpoint& endpoint) -> std::unique_ptr<IRs485Device> {
            return std::make_unique<SerialFixture>(*static_cast<Counters*>(context), endpoint);
        },
        [](void* context, std::uint64_t deadline) -> Result<SocketCanLinkInfo> {
            ++static_cast<Counters*>(context)->link_read;
            if (deadline <= MonotonicUs())
                return Result<SocketCanLinkInfo>::Err(ErrorCode::ECommandTimeout);
            SocketCanLinkInfo link{};
            link.is_can = link.up = link.has_bitrate = link.has_state = link.has_stats = true;
            link.has_berr_counter = link.has_interface_stats = true;
            link.bitrate = 1000000;
            link.state = CAN_STATE_ERROR_ACTIVE;
            return Result<SocketCanLinkInfo>::Ok(link);
        }
    };
}

CanFrame Frame(std::uint32_t id, std::uint8_t mark) {
    CanFrame f;
    f.id = id;
    f.dlc = 8;
    f.rx_origin = CanRxOrigin::Bus;
    f.data[0] = mark;
    return f;
}
CanBusStats Cached(const ICanDevice&) { return {}; }

KM3_TEST(typed_auxiliary_configuration_rejects_conflict_and_unsafe_options) {
    const auto sample = SampleConfig();
    auto config = LoadConfigText(sample.dump());
    KM3_REQUIRE(config && ValidateDriverConfig(config.value()));
    KM3_CHECK(UsesAuxiliaryCan2(config.value()));
    for (const auto& x : config.value().instances) KM3_CHECK(IsReadOnlyAuxiliary(x));
    auto cfg = config.value();
    cfg.rt.sync_enabled = true;
    KM3_CHECK_EQ(ValidateDriverConfig(cfg).code(), ErrorCode::EConfigConflict);
    cfg = config.value();
    cfg.rs485_usb.front().serial.direction_delay_us = INT32_MAX;
    KM3_CHECK(!ValidateDriverConfig(cfg));
    cfg = config.value();
    cfg.rs485_usb.front().device = "/dev/ttyUSB0";
    KM3_CHECK(!ValidateDriverConfig(cfg));
    cfg = config.value();
    cfg.rs485_usb.front().usb_auto_direction = false;
    KM3_CHECK(!ValidateDriverConfig(cfg));
    cfg = config.value();
    auto duplicate = cfg.instances.front();
    duplicate.instance_id = 42;
    duplicate.runtime_id = "lift.second";
    duplicate.address = 2;
    cfg.instances.push_back(duplicate);
    KM3_CHECK_EQ(ValidateDriverConfig(cfg).code(), ErrorCode::EConfigConflict);
    cfg = config.value();
    cfg.instances.front().address = 0x16;  // distinct wire IDs from IM57 at the same numeric node
    KM3_CHECK(ValidateDriverConfig(cfg));
    const auto path = Json::json_pointer("/instances/0/model_options/lift/runtime/ts5009");
    const auto reject_option = [&](const char* key, const Json& bad) {
        auto json = sample;
        json[path][key] = bad;
        KM3_CHECK(!LoadConfigText(json.dump()));
    };
    reject_option("encoder_zero_count", 1ULL << 33);
    reject_option("reply_timeout_ms", 26);
    reject_option("encoder_direction", "1");
    reject_option("response_policy", "auto");
    reject_option("motor_state_profile", "auto");
    reject_option("surprise", true);
}

KM3_TEST(can_demux_keeps_peer_fault_order_and_requires_fresh_solicited_response) {
    CanFixture physical;
    aux::ClassicBus bus(physical, {{0x241}, {0x141}}, {{0x596, 0x716, 0x096}, {0x616}}, &Cached);
    KM3_REQUIRE(bus.Configure());
    KM3_REQUIRE(physical.filters.size() == 4);
    for (const auto& filter : physical.filters)
        KM3_CHECK_EQ(filter.mask, CAN_SFF_MASK | CAN_EFF_FLAG | CAN_RTR_FLAG | CAN_ERR_FLAG);
    auto local = Frame(0x241, 0x50);
    local.rx_origin = CanRxOrigin::LocalHost;
    auto remote = Frame(0x241, 0x51);
    remote.remote = true;
    physical.rx = {Frame(0x241, 0x52), Frame(0x716, 5), Frame(0x096, 0x20), local, remote};
    bus.Pump();
    physical.rx.push_back(Frame(0x241, 0x53));  // not yet pumped, still before TX
    physical.rx.push_back(Frame(0x596, 0x40));
    physical.reply_after_send = Frame(0x241, 0x54);
    physical.auto_reply = true;
    KM3_REQUIRE(bus.Ts().Send(Frame(0x141, 0x52)));
    auto first = bus.Ts().Receive(0);
    KM3_REQUIRE(first);
    KM3_CHECK_EQ(first.value().data[0], 0x54);
    KM3_CHECK_EQ(bus.Ts().Receive(0).code(), ErrorCode::ECommandTimeout);
    for (auto id : {0x716U, 0x096U, 0x596U}) {
        auto peer = bus.Im57().Receive(0);
        KM3_REQUIRE(peer);
        KM3_CHECK_EQ(peer.value().id, id);
    }
    KM3_CHECK(!bus.Im57().Send(Frame(0x141, 1)));
    KM3_CHECK(!bus.Ts().Send(Frame(0x616, 1)));
}

KM3_TEST(can_demux_preserves_already_consumed_frame_at_queue_capacity) {
    CanFixture physical;
    aux::ClassicBus bus(physical, {{0x141}, {0x141}}, {{0x096}, {0x616}}, &Cached);
    KM3_REQUIRE(bus.Configure());
    for (unsigned i = 0; i < 129; ++i)
        physical.rx.push_back(Frame(0x096, static_cast<std::uint8_t>(i)));
    physical.rx.push_back(Frame(0x141, 0xca));
    bus.Pump();
    bus.Pump();
    bus.Pump();
    KM3_CHECK_EQ(bus.Ts().Receive(0).code(), ErrorCode::EDeviceBusy);
    for (unsigned i = 0; i < 129; ++i) {
        const auto result = bus.Im57().Receive(0);
        KM3_REQUIRE(result);
        KM3_CHECK_EQ(result.value().data[0], i);
    }
    const auto result = bus.Ts().Receive(0);
    KM3_REQUIRE(result);
    KM3_CHECK_EQ(result.value().data[0], 0xca);
}

KM3_TEST(read_only_owners_do_not_transmit_actuator_writes_or_block_existing_estop_clear) {
    auto parsed = LoadConfigText(SampleConfig().dump());
    KM3_REQUIRE(parsed);
    auto cfg = std::move(parsed.value());
    BusEndpoint mocked;
    mocked.logical = "simulation";
    mocked.device = "software:simulation";
    mocked.protocol = "software";
    cfg.mock_buses.push_back(mocked);
    DriverInstance actuator{};
    actuator.instance_id = 5;
    actuator.runtime_id = "climb.test";
    actuator.inventory_id = "OFFLINE-TEST";
    actuator.model = "mock_climber";
    actuator.bus = "simulation";
    actuator.address = 1;
    actuator.limits_present = true;
    actuator.limits = {100, 1, 0};
    actuator.max_age_ms = 250;
    actuator.completion_basis = CompletionBasis::FeedbackReached;
    actuator.stop_policy_approved = true;
    cfg.instances.push_back(actuator);
    Counters counts;
    auto factory = aux::CreateRuntimeForTesting(cfg, kBoot, Inject(counts));
    KM3_REQUIRE(factory);
    KM3_CHECK_EQ(counts.can_open.load(), 0U);
    DriverHost host;
    KM3_REQUIRE(host.Start(cfg, BuiltinDriverRegistry(), kBoot, factory.value().get()));
    DriverSnapshot lift{}, imu{};
    const auto deadline = MonotonicUs() + 1500000;
    while (MonotonicUs() < deadline) {
        host.Tick(MonotonicUs());
        KM3_REQUIRE(host.ReadSnapshot(21, lift));
        KM3_REQUIRE(host.ReadSnapshot(23, imu));
        if (IsSnapshotFresh(lift, MonotonicUs()) && IsSnapshotFresh(imu, MonotonicUs()))
            break;
        std::this_thread::sleep_for(5ms);
    }
    KM3_CHECK(IsSnapshotFresh(lift, MonotonicUs()));
    KM3_CHECK(IsSnapshotFresh(imu, MonotonicUs()));
    KM3_CHECK(lift.measured_fields & FieldMask(ValueField::PositionMm));
    KM3_CHECK(imu.measured_fields & FieldMask(ValueField::Attitude));
    KM3_CHECK(imu.measured.attitude_rad[0] > 1.5F && imu.measured.attitude_rad[1] < -1.5F);
    KM3_CHECK_EQ(counts.can_open.load(), 1U);
    KM3_CHECK_EQ(counts.encoder_open.load(), 1U);
    KM3_CHECK_EQ(counts.imu_open.load(), 1U);
    KM3_CHECK_EQ(host.Stats().endpoint_open_count, std::uint64_t{2});  // CAN once plus IMU
    KM3_CHECK(counts.link_read.load() != 0);
    KM3_CHECK(counts.encoder_read.load() != 0);
    KM3_CHECK(counts.imu_read.load() != 0);
    for (const auto& cap : host.Capabilities()) if (cap.instance_id != 5) {
        KM3_CHECK(cap.read_only && cap.operations.empty() && !cap.stop_policy_approved);
        KM3_CHECK_EQ(host.RequestStop({cap.instance_id, StopReason::Emergency, MonotonicUs() + 500000}).code(),
                     ErrorCode::ECommandRejected);
    }
    KM3_CHECK(host.EmergencyClearBlockers().empty());
    KM3_REQUIRE(host.RequestStop({5, StopReason::Emergency, MonotonicUs() + 500000}));
    unsigned confirmed = 0;
    for (auto event = host.PollResult(); event; event = host.PollResult())
        confirmed += event.value().phase == Phase::Confirmed;
    KM3_CHECK_EQ(confirmed, 1U);
    host.Tick(MonotonicUs());
    KM3_CHECK(host.EmergencyClearReady(MonotonicUs()));
    KM3_REQUIRE(host.Close());
    factory.value().reset();
    KM3_CHECK_EQ(counts.can_close.load(), 1U);
    KM3_CHECK_EQ(counts.can_send.load(), 0U);  // no heartbeat: no IM57 transmit; TS is encoder-only
    KM3_CHECK_EQ(counts.serial_write.load(), 0U);
    KM3_CHECK_EQ(counts.wrong_owner.load(), 0U);
}

// The fixture uses the actual registration, Host, RT approval and binding.
// Only the device-side feedback/command consumer is supplied by the test.
class MailboxFactory final : public HostTransportFactory {
public:
    explicit MailboxFactory(const DriverInstance& instance) {
        lift::BindingConfiguration c;
        c.generation.boot[0] = 1;
        c.generation.module = 1;
        c.generation.helper = 1;
        c.instance = instance.instance_id;
        c.position_operation = Operation::SetSuspensionPosition;
        c.stop_operation = Operation::StopSuspension;
        c.max_age_ms = instance.max_age_ms;
        c.on_position = c.stop_policy_approved = true;
        c.minimum = instance.suspension_options.lower_position_raw +
                    static_cast<double>(instance.suspension_options.stop_max_travel_raw);
        c.maximum = instance.suspension_options.upper_position_raw -
                    static_cast<double>(instance.suspension_options.stop_max_travel_raw);
        mailbox = std::make_shared<lift::MailboxBinding>(c, std::make_shared<lift::ModuleSignals>());
    }
    std::shared_ptr<lift::MailboxBinding> mailbox;
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override {
        return Result<std::unique_ptr<ICanDevice>>::Ok(std::make_unique<Endpoint>(mailbox));
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override {
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::ENotFound);
    }
private:
    class Endpoint final : public CanFixture, public lift::IDelegatedLiftEndpoint {
    public:
        explicit Endpoint(std::shared_ptr<lift::MailboxBinding> p) : mailbox_(std::move(p)) {}
        lift::ReceiveOwnership Ownership() const noexcept override { return lift::ReceiveOwnership::Delegated; }
        Result<std::shared_ptr<lift::Binding>> BorrowBinding(InstanceId id) const noexcept override {
            return id == mailbox_->Instance() ? Result<std::shared_ptr<lift::Binding>>::Ok(mailbox_)
                                               : Result<std::shared_ptr<lift::Binding>>::Err(ErrorCode::ENotFound);
        }
        lift::EndpointReadiness Readiness() const noexcept override { return {true, true, false, ErrorCode::Ok, 1}; }
    private:
        std::shared_ptr<lift::MailboxBinding> mailbox_;
    };
};

struct TemporaryPath {
    char path[sizeof("/tmp/km3-aux-ipc-XXXXXX")] = "/tmp/km3-aux-ipc-XXXXXX";
    bool ready = ::mkdtemp(path) != nullptr;
    ~TemporaryPath() {
        if (ready) {
            std::error_code error;
            (void)std::filesystem::remove_all(path, error);
        }
    }
};

KM3_TEST(suspension_ipc_reports_exact_range_and_dispatches_exact_signed_target) {
    auto sample = SampleConfig();
    auto instance = sample["instances"][1];
    instance["stop_policy_approved"] = true;
    instance["completion_basis"] = "feedback_reached";
    instance["model_options"]["suspension"] = {
        {"motion_enabled", true}, {"reply_timeout_ms", 50},
        {"lower_position_raw", -2130707000}, {"upper_position_raw", -2130706000},
        {"max_single_travel_raw", 300}, {"max_total_travel_raw", 900},
        {"profile_velocity_raw", 20}, {"profile_accel_raw", 20}, {"profile_decel_raw", 20},
        {"max_feedback_speed_raw", 25}, {"zero_speed_tolerance_raw", 1}, {"target_tolerance_raw", 1},
        {"stop_max_travel_raw", 30}, {"stop_position_tolerance_raw", 2},
        {"motion_timeout_ms", 1000}, {"stop_timeout_ms", 450},
        {"positive_limit_mask", 1}, {"negative_limit_mask", 2}, {"protection_mask", 4},
        {"unsafe_high_mask", 5}
    };
    sample["instances"] = Json::array({instance});
    auto config = LoadConfigText(sample.dump());
    KM3_REQUIRE(config && ValidateDriverConfig(config.value()));
    auto bad = sample;
    bad["instances"][0]["model_options"]["suspension"]["upper_position_raw"] = (1ULL << 32) - 1;
    KM3_CHECK(!LoadConfigText(bad.dump()));
    bad = sample;
    bad["instances"][0]["model_options"]["suspension"]["protection_mask"] = 2;
    KM3_CHECK(!LoadConfigText(bad.dump()));

    TemporaryPath dir;
    KM3_REQUIRE(dir.ready);
    auto cfg = std::move(config.value());
    cfg.device_id = "km3-test-aux-fixture";
    cfg.estop_latch_file = std::string(dir.path) + "/latch";
    std::ofstream(cfg.estop_latch_file) << R"({"version":1,"state":"cleared","updated_us":1,"reasons":[]})";
    KM3_REQUIRE(::chmod(cfg.estop_latch_file.c_str(), 0600) == 0);
    cfg.ipc.command_endpoint = "ipc://" + std::string(dir.path) + "/command";
    cfg.ipc.state_endpoint = "ipc://" + std::string(dir.path) + "/state";
    auto factory = std::make_unique<MailboxFactory>(cfg.instances.front());
    auto mailbox = factory->mailbox;
    middleware::RtBridge bridge{control::SafetyThresholds{}};
    middleware::RuntimePipeline pipeline(cfg, bridge, kBoot, 1024, {}, {}, std::move(factory));
    middleware::IpcClient client(cfg.ipc.command_endpoint, cfg.ipc.state_endpoint);

    std::uint64_t sequence = 0;
    const auto advance = [&] {
        const auto now = MonotonicUs();
        DriverSnapshot feedback{};
        feedback.boot_id = kBoot;
        feedback.instance_id = 22;
        feedback.sample_seq = ++sequence;
        feedback.sample_mono_us = feedback.received_mono_us = now;
        feedback.timestamp_source = TimestampSource::HostReceive;
        feedback.validity = Validity::Valid;
        feedback.max_age_ms = cfg.instances.front().max_age_ms;
        feedback.measured_fields = FieldMask(ValueField::PositionCounts);
        feedback.measured.position_counts = -2130706416;
        mailbox->OwnerHealth({Validity::Valid, ErrorCode::Ok, true, false, 0, 0, 0, sequence, now});
        (void)mailbox->OwnerSnapshot(feedback);
        bridge.Step(now);
        pipeline.Tick(now);
        std::this_thread::sleep_for(1ms);
    };
    const auto exchange = [&](ipc::Request request, ipc::Reply& reply) {
        const auto deadline = MonotonicUs() + 1000000;
        while (MonotonicUs() < deadline && !client.Send(request)) advance();
        while (MonotonicUs() < deadline) {
            advance();
            while (client.Poll(reply))
                if (reply.request_id() == request.request_id()) return true;
        }
        return false;
    };
    ipc::Request query;
    query.set_request_id("aux.query");
    query.set_query_state(true);
    ipc::Reply reply;
    KM3_REQUIRE(exchange(query, reply));
    const auto& capabilities = reply.state().message().status().capabilities();
    KM3_REQUIRE(capabilities.targets_size() == 1);
    const auto& target = capabilities.targets(0);
    KM3_REQUIRE(target.available() && target.ranges_size() == 1);
    KM3_CHECK_EQ(target.ranges(0).parameter(), "position_steps");
    KM3_CHECK_EQ(target.ranges(0).min_value(), "-2130706970");
    KM3_CHECK_EQ(target.ranges(0).max_value(), "-2130706030");
    KM3_CHECK_EQ(target.ranges(0).unit(), "steps");
    KM3_CHECK_EQ(target.supported_commands_size(), 2);

    const auto wire = [&](const char* id, const char* position) {
        ipc::Request request;
        request.set_request_id(id);
        request.set_channel(ipc::DIRECT);
        request.set_deadline_mono_us(MonotonicUs() + 950000);
        auto* message = request.mutable_message();
        message->set_type(protocol::COMMAND);
        auto* command = message->mutable_command();
        command->set_device_id(cfg.device_id);
        command->set_type(protocol::CMD_SET_POSITION);
        command->set_command_id(id);
        command->set_priority(2);
        command->set_timeout_ms(1000);
        (*command->mutable_params())["target_id"] = "suspension.main";
        (*command->mutable_params())["position_steps"] = position;
        return request;
    };
    KM3_REQUIRE(exchange(wire("aux.fraction", "-2130706399.0"), reply));
    KM3_CHECK(!reply.message().command_ack().accepted());
    KM3_REQUIRE(exchange(wire("aux.beyond", "-2130706971"), reply));
    KM3_CHECK(!reply.message().command_ack().accepted());
    lift::MailCommand command{};
    KM3_CHECK(!mailbox->OwnerTakeCommand(command));
    KM3_REQUIRE(exchange(wire("aux.position", "-2130706399"), reply));
    KM3_REQUIRE(reply.message().has_command_ack() && reply.message().command_ack().accepted());
    KM3_REQUIRE(mailbox->OwnerTakeCommand(command));
    KM3_CHECK_EQ(command.command.operation, Operation::SetSuspensionPosition);
    KM3_CHECK_EQ(SuspensionPositionSteps(command.command.payload), -2130706399);

    // Targeted motion.stop bypasses ordinary work and revokes the active lease.
    auto stop = wire("aux.stop", "");
    stop.mutable_message()->mutable_command()->set_type(protocol::CMD_STOP);
    stop.mutable_message()->mutable_command()->mutable_params()->erase("position_steps");
    KM3_REQUIRE(exchange(stop, reply));
    lift::MailStop stop_request{};
    KM3_REQUIRE(mailbox->OwnerTakeStop(stop_request));
    KM3_CHECK_EQ(stop_request.request.instance_id, 22);
    KM3_CHECK(!mailbox->Authorized(command, MonotonicUs()));
}

KM3_TEST(suspension_payload_preserves_32_bit_sign_and_rejects_cross_operation_use) {
    for (const std::int32_t value : {INT32_MIN, -2130706399, -1, 0, 17, 2130706399, INT32_MAX}) {
        DriverCommand request{22, Operation::SetSuspensionPosition, 9999,
                              MakeSuspensionPositionPayload(value)};
        KM3_CHECK(ValidateCommand(request, {}, 50));
        KM3_CHECK_EQ(SuspensionPositionSteps(request.payload), value);
        request.operation = Operation::SetLiftPositionMm;
        KM3_CHECK(!ValidateCommand(request, {}, 50));
    }
}
}  // namespace
KM3_TEST_MAIN()
