#include "km3/aux_hardware/runtime.hpp"

#include "classic_bus.hpp"
#include "imu_axis.hpp"
#include "suspension_axis.hpp"
#include "ts5009_axis.hpp"
#include "../lift/binding.hpp"
#include "km3/clock.hpp"
#include "km3/drivers/oid_ei08_tamagawa.hpp"
#include "km3/hal/serial_rs485_device.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <pthread.h>
#include <thread>
#include <utility>

namespace km3::aux {
namespace {
using namespace driver;
using namespace std::chrono_literals;
static_assert(std::atomic<std::uint64_t>::is_always_lock_free &&
              std::atomic<bool>::is_always_lock_free && std::atomic<int>::is_always_lock_free);

// The serial owner writes the inactive slot, then commits one generation.
// A preempted writer leaves the last sample readable. The generation check
// also rejects a read that overlaps reuse of its slot after a newer commit.
struct EncoderState {
    struct Slot {
        std::atomic<std::uint64_t> count{0}, time{0}, diagnostics{0};
    };
    Slot slots[2];
    std::atomic<std::uint64_t> published{0};

    void Publish(const EncoderReading& value) noexcept {
        const auto next = published.load() + 1;
        auto& slot = slots[next & 1U];
        slot.count.store(value.total_count);
        slot.time.store(value.received_us);
        slot.diagnostics.store((std::uint64_t{static_cast<unsigned>(value.error)} << 16) | value.fault);
        published.store(next);
    }
    EncoderReading Read() const noexcept {
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            const auto before = published.load();
            if (!before) return {};
            const auto& slot = slots[before & 1U];
            const auto bits = slot.diagnostics.load();
            const EncoderReading value{slot.count.load(), slot.time.load(), static_cast<std::uint16_t>(bits),
                                       static_cast<ErrorCode>(bits >> 16)};
            if (before == published.load()) return value;
        }
        return {0, 0, 0, ErrorCode::EDeviceBusy};
    }
};

struct Worker {
    Worker(BusEndpoint value, lift::IpcGeneration id) : endpoint(std::move(value)), generation(id) {}
    const BusEndpoint endpoint;
    const lift::IpcGeneration generation;
    std::shared_ptr<lift::ModuleSignals> signals = std::make_shared<lift::ModuleSignals>();
    std::vector<std::pair<DriverInstance, std::shared_ptr<lift::MailboxBinding>>> bindings;
    EncoderState encoder;
    std::atomic<bool> requested{false}, open{false}, done{false};
    std::atomic<std::uint64_t> opens{0};
    std::thread thread;

    bool Active() const noexcept { return !signals->closing.load(); }
    void Close() noexcept { signals->Seal(); }
    void Fail(ErrorCode cause) noexcept {
        signals->failure.store(static_cast<int>(cause));
        encoder.Publish({0, 0, 0, cause});
    }
    void AddBinding(const DriverInstance& x) {
        const auto& lift = x.lift_options;
        const auto& suspension = x.suspension_options;
        lift::BindingConfiguration c;
        c.instance = x.instance_id;
        c.generation = generation;
        c.max_age_ms = x.max_age_ms;
        c.stop_policy_approved = !IsReadOnlyAuxiliary(x) && x.stop_policy_approved;
        c.on_position = !IsReadOnlyAuxiliary(x);
        if (lift.runtime.ts5009.present) {
            c.position_operation = Operation::SetLiftPositionMm;
            c.minimum = lift.mm.range_min;
            c.maximum = lift.mm.range_max;
        } else if (suspension.present) {
            c.stop_operation = Operation::StopSuspension;
            if (suspension.motion_enabled) {
                c.position_operation = Operation::SetSuspensionPosition;
                c.minimum = static_cast<double>(static_cast<std::int64_t>(suspension.lower_position_raw) +
                                                suspension.stop_max_travel_raw);
                c.maximum = static_cast<double>(static_cast<std::int64_t>(suspension.upper_position_raw) -
                                                suspension.stop_max_travel_raw);
            }
        }
        auto local = x;
        local.stop_policy_approved = c.stop_policy_approved;
        bindings.emplace_back(std::move(local), std::make_shared<lift::MailboxBinding>(c, signals));
    }
};

template <class Transport>
class Endpoint : public Transport, public lift::IDelegatedLiftEndpoint {
public:
    explicit Endpoint(Worker& worker) : worker_(worker) {}
    ~Endpoint() override { (void)Close(); }
    const std::string& LogicalName() const noexcept override { return worker_.endpoint.logical; }
    bool IsOpen() const noexcept override { return worker_.open.load(); }
    Status Open() noexcept override {
        bool expected = false;
        return worker_.Active() && worker_.requested.compare_exchange_strong(expected, true)
            ? Status::Ok() : Status(ErrorCode::EDeviceBusy);
    }
    Status Close() noexcept override {
        worker_.Close();
        return Status::Ok();
    }
    DeviceStatus StatusOf() const override {
        const auto state = Readiness();
        return {state.transport_open ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed, 0, 0, {}};
    }
    lift::ReceiveOwnership Ownership() const noexcept override { return lift::ReceiveOwnership::Delegated; }
    Result<std::shared_ptr<lift::Binding>> BorrowBinding(InstanceId id) const noexcept override {
        for (const auto& [instance, mailbox] : worker_.bindings)
            if (instance.instance_id == id) return Result<std::shared_ptr<lift::Binding>>::Ok(mailbox);
        return Result<std::shared_ptr<lift::Binding>>::Err(ErrorCode::ENotFound);
    }
    lift::EndpointReadiness Readiness() const noexcept override {
        const auto error = static_cast<ErrorCode>(worker_.signals->failure.load());
        const bool ready = worker_.Active() && IsOpen() && error == ErrorCode::Ok;
        return {IsOpen(), ready, worker_.done.load(), ready ? ErrorCode::Ok :
            error == ErrorCode::Ok ? ErrorCode::EDeviceOffline : error, worker_.opens.load()};
    }
protected:
    Worker& worker_;
};

class CanEndpoint final : public Endpoint<ICanDevice> {
public:
    using Endpoint::Endpoint;
    CanBackend Backend() const noexcept override { return CanBackend::SocketCan; }
    CanCapabilities Capabilities() const override { return {}; }
    Status Send(const CanFrame&) noexcept override { return Reject(); }
    Result<CanFrame> Receive(int) override { return Result<CanFrame>::Err(Reject().code()); }
    Status SetFilters(const std::vector<CanFilter>&) override { return Reject(); }
    Status RecoverFromBusOff() override { return Reject(); }
    CanBusStats Stats() const override { return {}; }
private:
    static Status Reject() noexcept { return Status(ErrorCode::ECommandRejected); }
};

class SerialEndpoint final : public Endpoint<IRs485Device> {
public:
    using Endpoint::Endpoint;
    Rs485Backend Backend() const noexcept override { return Rs485Backend::UsbSerial; }
    const SerialConfig& Config() const noexcept override { return worker_.endpoint.serial; }
    Result<ModbusResponse> ModbusRead(std::uint8_t, ModbusFunction, std::uint16_t, std::uint16_t) override {
        return Result<ModbusResponse>::Err(Reject().code());
    }
    Status ModbusWrite(std::uint8_t, ModbusFunction, std::uint16_t,
                       const std::vector<std::uint16_t>&) override { return Reject(); }
    Result<std::vector<std::uint8_t>> Transact(const std::vector<std::uint8_t>&, std::size_t) override {
        return Result<std::vector<std::uint8_t>>::Err(Reject().code());
    }
    Status WriteOnly(const std::vector<std::uint8_t>&) override { return Reject(); }
    Rs485BusStats Stats() const override { return {}; }
private:
    static Status Reject() noexcept { return Status(ErrorCode::ECommandRejected); }
};

class Runtime final : public HostTransportFactory {
public:
    Runtime(const DeviceConfig& cfg, BootId boot, std::unique_ptr<HostTransportFactory> fallback,
            RuntimeTestTransports hooks)
        : fallback_(std::move(fallback)), hooks_(hooks) {
        // LYS generations start at 1 and use their own sequence. Reserve the high
        // bit of helper for this owner family; one generation per physical bus.
        static std::atomic<std::uint64_t> next_generation{1};
        const auto worker = [&](const BusEndpoint& ep) {
            lift::IpcGeneration g;
            std::copy(std::begin(boot.bytes), std::end(boot.bytes), g.boot.begin());
            g.module = next_generation.fetch_add(1);
            g.helper = std::uint64_t{1} << 63;
            return std::make_unique<Worker>(ep, g);
        };
        const auto serial_worker = [&](const std::string& bus) {
            const auto ep = std::find_if(cfg.rs485_usb.begin(), cfg.rs485_usb.end(),
                                        [&](const auto& e) { return e.logical == bus; });
            return worker(*ep);
        };
        if (UsesAuxiliaryCan2(cfg)) {
            const auto ep = std::find_if(cfg.can.begin(), cfg.can.end(),
                                         [](const auto& e) { return e.logical == "can-2"; });
            can_ = worker(*ep);
        }
        for (const auto& x : cfg.instances) {
            // 待接实例没有总线端点，不能进这里：按空端点建 worker 会取到 end()。
            if (x.pending) continue;
            if (x.model == "ts5009_36b") {
                can_->AddBinding(x);
                encoders_.push_back(serial_worker(x.lift_options.runtime.ts5009.encoder_bus));
            } else if (x.model == "im57ec20") {
                can_->AddBinding(x);
            } else if (x.model == "wtgahrs02a") {
                auto imu = serial_worker(x.bus);
                imu->AddBinding(x);
                imus_.push_back(std::move(imu));
            }
        }
    }
    ~Runtime() override {
        // Boundary Close seals and returns. This finalizer is called after Host
        // release, when management may wait for the bounded physical calls.
        if (can_) can_->Close();
        for (auto* group : {&encoders_, &imus_})
            for (auto& w : *group) w->Close();
        if (can_ && can_->thread.joinable()) can_->thread.join();
        for (auto* group : {&encoders_, &imus_})
            for (auto& w : *group) if (w->thread.joinable()) w->thread.join();
    }
    void Start() {
        if (can_) Launch(*can_, *can_, &Runtime::RunCan);
        for (auto& w : encoders_) Launch(*w, *can_, &Runtime::RunEncoder);
        for (auto& w : imus_) Launch(*w, *w, &Runtime::RunImu);
    }
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint& ep) override {
        if (can_ && ep.logical == can_->endpoint.logical)
            return Result<std::unique_ptr<ICanDevice>>::Ok(std::make_unique<CanEndpoint>(*can_));
        return fallback_ ? fallback_->CreateCan(ep) : Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::ENotFound);
    }
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint& ep) override {
        for (auto& w : imus_) if (ep.logical == w->endpoint.logical)
            return Result<std::unique_ptr<IRs485Device>>::Ok(std::make_unique<SerialEndpoint>(*w));
        for (auto& w : encoders_) if (ep.logical == w->endpoint.logical)
            return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EConfigConflict);
        return fallback_ ? fallback_->CreateSerial(ep) : Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::ENotFound);
    }

private:
    using Run = void (Runtime::*)(Worker&);
    void Launch(Worker& w, const Worker& gate, Run run) {
        w.thread = std::thread([this, &w, &gate, run] {
            sched_param normal{};
            if (::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &normal) != 0) {
                w.Fail(ErrorCode::EDeviceError);
            } else {
                while (!gate.requested.load() && gate.Active() && w.Active())
                    std::this_thread::sleep_for(2ms);
                try {
                    if (gate.Active() && w.Active() && gate.requested.load())
                        (this->*run)(w);
                } catch (...) {
                    w.Fail(ErrorCode::EDeviceError);
                }
            }
            w.open.store(false);
            w.done.store(true);
        });
    }
    static void Opened(Worker& w) noexcept {
        w.open.store(true);
        w.opens.fetch_add(1);
    }
    std::unique_ptr<IRs485Device> Serial(const BusEndpoint& ep) {
        if (hooks_.serial) return hooks_.serial(hooks_.context, ep);
        return std::make_unique<SerialRs485Device>(ep.logical, ep.device, Rs485Backend::UsbSerial,
                                                  ep.serial, SerialDirectionMode::TransceiverAuto);
    }
    void RunEncoder(Worker& w) {
        auto port = Serial(w.endpoint);
        if (!port) return w.Fail(ErrorCode::EDeviceError);
        const auto opened = port->Open();
        if (!opened) return w.Fail(opened.code());
        Opened(w);
        while (w.Active() && can_->Active()) {
            const auto value = drivers::oid_ei08_tamagawa::ReadPosition(*port);
            if (!value) {
                // The HAL poisons ambiguous transport outcomes. Do not start a
                // fresh transaction or reopen with late bytes still possible.
                w.Fail(value.code());
                break;
            }
            const auto& sample = value.value();
            const auto fault = static_cast<std::uint16_t>((unsigned{sample.status_flags} << 8) | sample.alarm_flags);
            w.encoder.Publish({sample.total_count, MonotonicUs(), fault,
                               sample.position_healthy ? ErrorCode::Ok : ErrorCode::EVerifyFailed});
            if (w.Active() && can_->Active()) std::this_thread::sleep_for(10ms);
        }
        (void)port->Close();
    }
    void RunImu(Worker& w) {
        auto port = Serial(w.endpoint);
        if (!port) return w.Fail(ErrorCode::EDeviceError);
        ImuAxis imu(*port, w.bindings.front().first, *w.bindings.front().second);
        const auto configured = imu.Validate();
        if (!configured) return w.Fail(configured.code());
        const auto opened = port->Open();
        if (!opened) return w.Fail(opened.code());
        Opened(w);
        while (w.Active()) {
            imu.Step();
            if (const auto* serial = dynamic_cast<const SerialRs485Device*>(port.get());
                serial && serial->IsPoisoned())
                break;
            if (w.Active()) std::this_thread::sleep_for(50ms);
        }
        (void)port->Close();
    }
    static EncoderReading ReadEncoder(void* context, std::string_view bus) noexcept {
        const auto& r = *static_cast<const Runtime*>(context);
        for (const auto& w : r.encoders_) if (w->endpoint.logical == bus)
            return w->encoder.Read();
        return {0, 0, 0, ErrorCode::ENotFound};
    }
    struct LinkContext {
        ICanDevice& device;
        RuntimeTestTransports fixture;
    };
    static Result<SocketCanLinkInfo> Probe(void* opaque, std::uint64_t deadline_us) {
        auto& ctx = *static_cast<LinkContext*>(opaque);
        if (ctx.fixture.link) return ctx.fixture.link(ctx.fixture.context, deadline_us);
        auto* socket = dynamic_cast<SocketCanDevice*>(&ctx.device);
        if (!socket) return Result<SocketCanLinkInfo>::Err(ErrorCode::EDeviceError);
        const auto result = socket->RefreshDiagnostics(deadline_us);
        return result.ok() ? Result<SocketCanLinkInfo>::Ok(socket->LinkInfo())
                           : Result<SocketCanLinkInfo>::Err(result.code());
    }
    static CanBusStats CachedStats(const ICanDevice& device) {
        const auto* socket = dynamic_cast<const SocketCanDevice*>(&device);
        return socket ? socket->CachedStats() : device.Stats();  // injected fixtures
    }
    void RunCan(Worker& w) {
        auto transport = hooks_.can ? hooks_.can(hooks_.context, w.endpoint) :
            std::make_unique<SocketCanDevice>(w.endpoint);
        if (!transport) return w.Fail(ErrorCode::EDeviceError);
        LinkContext link{*transport, hooks_};
        ClassicBus::Routes ts, im57;
        std::vector<Ts5009Group::Axis> axes;
        const DriverInstance* suspension = nullptr;
        lift::MailboxBinding* suspension_binding = nullptr;
        for (const auto& [instance, mailbox] : w.bindings) {
            if (instance.model == "ts5009_36b") {
                const auto& policy = instance.lift_options.runtime.ts5009.response_policy;
                ts.receive_ids.push_back((policy == "same_id" ? 0x140U : 0x240U) + instance.address);
                ts.send_ids.push_back(0x140U + instance.address);
                axes.emplace_back(instance, mailbox.get());
            } else {
                suspension = &instance;
                suspension_binding = mailbox.get();
                im57.receive_ids = {0x596, 0x716, 0x096};
                im57.send_ids = {0x616};
            }
        }
        ClassicBus split(*transport, std::move(ts), std::move(im57), &CachedStats);
        auto status = split.Configure();
        if (!status) return w.Fail(status.code());
        std::unique_ptr<Ts5009Group> ts_group;
        if (!axes.empty()) {
            ts_group = std::make_unique<Ts5009Group>(split.Ts(), std::move(axes), &ReadEncoder, this);
            status = ts_group->Validate();
            if (!status) return w.Fail(status.code());
        }
        status = transport->Open();
        if (!status) return w.Fail(status.code());
        Opened(w);

        std::unique_ptr<SuspensionAxis> im57_axis;
        if (suspension) {
            im57_axis = std::make_unique<SuspensionAxis>(split.Im57(), *suspension, *suspension_binding,
                                                        &Probe, &link);
            status = im57_axis->Open();
            if (!status) {
                suspension_binding->OwnerHealth({Validity::Missing, status.code(), false});
                im57_axis.reset();
            }
        }
        if (!ts_group && !im57_axis) {
            (void)transport->Close();
            return w.Fail(status.code());
        }

        // Both dedicated mailboxes are inspected independently. An IM57
        // transaction in progress needs timely feedback, so defer idle TS
        // reads (up to four transactions) unless a TS stop awaits feedback.
        // The serial encoder owners keep sampling throughout.
        bool im57_turn = false;
        const auto inspect_stops = [&] {
            if (ts_group) ts_group->DrainStops();
            if (im57_axis) im57_axis->DrainStops();
        };
        while (w.Active()) {
            inspect_stops();
            if (!w.Active()) break;
            split.Pump();
            const bool ts_busy = ts_group && ts_group->Busy();
            const bool im57_busy = im57_axis && im57_axis->Busy();
            if (im57_busy && !(ts_group && ts_group->StopPending() && !im57_turn)) {
                im57_axis->Step(false);
            } else if (im57_axis && (!ts_group || im57_turn)) {
                im57_axis->Step(!ts_busy);
            } else if (ts_group) {
                ts_group->Step(!im57_busy);
            }
            im57_turn = !im57_turn;
            inspect_stops();
            if (w.Active()) std::this_thread::sleep_for(2ms);
        }
        // Seal raced producers before the native adapters' bounded final drain.
        while (w.signals->ActiveProducers() != 0) std::this_thread::yield();
        if (ts_group) ts_group->Shutdown();
        if (im57_axis) im57_axis->Shutdown();
        (void)transport->Close();
    }

    std::unique_ptr<HostTransportFactory> fallback_;
    const RuntimeTestTransports hooks_;
    std::unique_ptr<Worker> can_;
    std::vector<std::unique_ptr<Worker>> encoders_, imus_;
};
using RuntimeResult = Result<std::unique_ptr<HostTransportFactory>>;
RuntimeResult MakeRuntime(const DeviceConfig& cfg, BootId boot,
                          std::unique_ptr<HostTransportFactory> fallback, RuntimeTestTransports hooks) {
    const auto valid = ValidateDriverConfigLexical(cfg);
    if (!valid || !IsValidBootId(boot))
        return RuntimeResult::Err(!valid ? valid.code() : ErrorCode::EInvalidConfig);
    const bool has_imu = std::any_of(cfg.instances.begin(), cfg.instances.end(),
                                     [](const auto& x) { return !x.pending && x.model == "wtgahrs02a"; });
    if (!UsesAuxiliaryCan2(cfg) && !has_imu)
        return RuntimeResult::Ok(std::move(fallback));
    try {
        auto runtime = std::make_unique<Runtime>(cfg, boot, std::move(fallback), hooks);
        runtime->Start();
        return RuntimeResult::Ok(std::move(runtime));
    } catch (...) {
        return RuntimeResult::Err(ErrorCode::EDeviceError);
    }
}
}  // namespace

Result<std::unique_ptr<driver::HostTransportFactory>> CreateRuntime(
    const DeviceConfig& cfg, driver::BootId boot,
    std::unique_ptr<driver::HostTransportFactory> fallback) {
    return MakeRuntime(cfg, boot, std::move(fallback), {});
}
Result<std::unique_ptr<driver::HostTransportFactory>> CreateRuntimeForTesting(
    const DeviceConfig& cfg, driver::BootId boot, RuntimeTestTransports hooks) {
    // Never fall through to a physical backend from a fixture.
    if ((UsesAuxiliaryCan2(cfg) && (!hooks.can || !hooks.link)) || !hooks.serial)
        return RuntimeResult::Err(ErrorCode::EInvalidConfig);
    return MakeRuntime(cfg, boot, {}, hooks);
}
}  // namespace km3::aux
