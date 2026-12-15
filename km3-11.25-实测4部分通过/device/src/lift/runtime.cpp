#include "km3/lift/runtime.hpp"
#include "ipc_protocol.hpp"
#include "owner.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <set>
#include <thread>

#include "km3/hal/serial_rs485_device.hpp"
#include "km3/hal/socketcan_device.hpp"
namespace km3::lift {
namespace {
static_assert(std::atomic<bool>::is_always_lock_free &&
              std::atomic<std::uint64_t>::is_always_lock_free &&
              std::atomic<int>::is_always_lock_free);
struct Module {
    Module(ModuleRuntimeConfig config, IpcGeneration generation, const IpcTestLaunch* test)
        : configuration(std::move(config)),
          ipc(SharedLysOpenConfigs(configuration), generation, test), transport(ipc) {}
    ModuleRuntimeConfig configuration;
    ModuleIpc ipc;
    IpcOwnerTransport transport;
    std::shared_ptr<ModuleSignals> signals = std::make_shared<ModuleSignals>();
    std::array<std::unique_ptr<ChannelOwner>, 2> owners;
    std::atomic<bool> requested{false}, closing{false}, opened{false}, cleaned{false};
    std::atomic<std::uint64_t> physical_open_count{0};
    // Manager-only state; no other thread reads or modifies these fields.
    bool attempted = false, finalized = false;
    EndpointReadiness Readiness() const noexcept {
        EndpointReadiness r;
        const auto error = ipc.Failure();
        r.transport_open = error == ErrorCode::Ok && !closing.load(std::memory_order_acquire) &&
                           opened.load(std::memory_order_acquire);
        r.owner_ready = r.transport_open;
        for (const auto& owner : owners) if (owner && !owner->Ready()) r.owner_ready = false;
        r.cleanup_complete = cleaned.load(std::memory_order_acquire);
        r.error = error != ErrorCode::Ok ? error : r.owner_ready ? ErrorCode::Ok : ErrorCode::EDeviceOffline;
        r.physical_open_count = physical_open_count.load(std::memory_order_acquire);
        return r;
    }
};
class ControlEndpoint final : public ICanDevice, public IDelegatedLiftEndpoint {
public:
    ControlEndpoint(std::shared_ptr<Module> module, unsigned channel,
                    std::vector<std::shared_ptr<Binding>> bindings)
        : module_(std::move(module)), channel_(channel), bindings_(std::move(bindings)) {}
    ~ControlEndpoint() override { (void)Close(); }
    const std::string& LogicalName() const noexcept override {
        return module_->configuration.channels[channel_].native.logical;
    }
    CanBackend Backend() const noexcept override { return CanBackend::UsbCan; }
    CanCapabilities Capabilities() const override { return {channel_ == 0, 1000000, true, false}; }
    Status Open() noexcept override {
        if (module_->closing.load(std::memory_order_acquire) ||
            module_->ipc.Failure() != ErrorCode::Ok)
            return Status(ErrorCode::EDeviceOffline);
        module_->requested.store(true, std::memory_order_release);
        return Status::Ok();  // local intent only; Readiness reports transport/owner separately
    }
    Status Close() noexcept override {
        module_->signals->Seal();
        module_->closing.store(true, std::memory_order_release);
        module_->ipc.Withdraw();
        // A close of this physical module permanently revokes both channels.
        // Manager owns graceful SDK Close and reap. No implicit reopen.
        return module_->cleaned.load(std::memory_order_acquire) ? Status::Ok()
                                                                : Status(ErrorCode::EDeviceBusy);
    }
    bool IsOpen() const noexcept override { return module_->Readiness().transport_open; }
    DeviceStatus StatusOf() const override {
        DeviceStatus status;
        status.state = IsOpen() ? DeviceStatusEnum::Open : DeviceStatusEnum::Closed;
        return status;
    }
    ReceiveOwnership Ownership() const noexcept override { return ReceiveOwnership::Delegated; }
    EndpointReadiness Readiness() const noexcept override { return module_->Readiness(); }
    Result<std::shared_ptr<Binding>> BorrowBinding(driver::InstanceId id) const noexcept override {
        for (const auto& binding : bindings_)
            if (binding->Instance() == id)
                return Result<std::shared_ptr<Binding>>::Ok(binding);
        return Result<std::shared_ptr<Binding>>::Err(ErrorCode::ENotFound);
    }
    Status Send(const CanFrame&) noexcept override { return Status(ErrorCode::ECommandRejected); }
    Result<CanFrame> Receive(int) override {
        return Result<CanFrame>::Err(ErrorCode::ECommandRejected);
    }
    Status SetFilters(const std::vector<CanFilter>&) override {
        return Status(ErrorCode::ECommandRejected);
    }
    CanBusStats Stats() const override {
        CanBusStats stats;
        if (module_->owners[channel_]) {
            const auto trace = module_->owners[channel_]->TraceHealth();
            stats.tx_frames = trace.written;
            stats.tx_errors = trace.io_failures;
        }
        return stats;
    }
    Status RecoverFromBusOff() override { return Status(ErrorCode::ECommandRejected); }

private:
    std::shared_ptr<Module> module_;
    unsigned channel_;
    std::vector<std::shared_ptr<Binding>> bindings_;  // immutable, max four per channel
};
}  // namespace
struct ProductionLiftRuntime::Impl {
    RuntimeConfig config;
    DeviceConfig full_config;
    std::vector<std::shared_ptr<Module>> modules;
    std::vector<std::shared_ptr<MailboxBinding>> bindings;
    std::vector<std::array<bool, 2>> issued;  // factory's configuration thread only
    // 非抬降端点（经典 CAN / RS485）同样只发一次，一个逻辑端点一个 owner。
    std::set<std::string> issued_endpoints;
    std::atomic<bool> stopping{false};
    std::thread manager;
    void Run() {
        // std::thread inherits the caller's policy; explicitly enter SCHED_OTHER
        // before any helper/SDK management. Fail closed if this is not permitted.
        sched_param parameter{};
        if (::pthread_setschedparam(::pthread_self(), SCHED_OTHER, &parameter) != 0) {
            for (auto& module : modules) module->ipc.Fence(ErrorCode::EPermission);
        }
        // Canonical aliases require filesystem IO. Keep original full validator
        // semantics here, before any helper is spawned, including unused buses.
        const auto aliases = ValidateDriverConfig(full_config);
        if (!aliases)
            for (auto& module : modules) module->ipc.Fence(aliases.code());
        for (;;) {
            const bool stop = stopping.load(std::memory_order_acquire);
            for (auto& module : modules) {
                const bool close = stop || module->closing.load(std::memory_order_acquire);
                if (!module->attempted && !close &&
                    module->requested.load(std::memory_order_acquire)) {
                    module->attempted = true;
                    auto s = module->ipc.OpenOnManager();
                    if (s) {
                        // Both physical channel Open calls completed, once each.
                        module->physical_open_count.store(2, std::memory_order_release);
                        module->opened.store(true, std::memory_order_release);
                        for (auto& owner : module->owners) if (owner) owner->StartOnManagement();
                    } else
                        module->ipc.Fence(s.code());
                }
                module->ipc.CheckOnManager();
                if (module->ipc.Failure() != ErrorCode::Ok)
                    module->signals->failure.store(static_cast<int>(module->ipc.Failure()));
                if (!module->finalized && (close || module->ipc.Failure() != ErrorCode::Ok)) {
                    module->signals->Seal();
                    // Only management waits. Seal excludes new publications;
                    // an already admitted producer must finish before final drain.
                    while (module->signals->ActiveProducers()) std::this_thread::yield();
                    module->signals->final_drain_requested.store(true);
                    for (auto& owner : module->owners) if (owner) owner->JoinOnManagement();
                    module->opened.store(false, std::memory_order_release);
                    (void)module->ipc.CloseOnManager();
                    module->finalized = true;
                    module->cleaned.store(true, std::memory_order_release);
                }
            }
            if (stop)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
};
ProductionLiftRuntime::ProductionLiftRuntime(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Result<std::unique_ptr<ProductionLiftRuntime>>
ProductionLiftRuntime::Build(const DeviceConfig& config, driver::BootId boot,
                             const IpcTestLaunch* test, const RuntimeTestHooks* hooks) {
    auto bridge = BuildRuntimeConfig(config);
    if (!bridge)
        return Result<std::unique_ptr<ProductionLiftRuntime>>::Err(bridge.code());
    // Validate before module allocation, manager creation, or helper spawn.
    // Null hooks preserve the original three-argument testing call contract.
    if (hooks && (!hooks->modules || hooks->module_count != bridge.value().modules.size()))
        return Result<std::unique_ptr<ProductionLiftRuntime>>::Err(ErrorCode::EInvalidConfig);
    if (!driver::IsValidBootId(boot))
        return Result<std::unique_ptr<ProductionLiftRuntime>>::Err(ErrorCode::EInvalidConfig);
    for (const auto& module : bridge.value().modules)
        for (const auto& channel : module.channels)
            if (!FitsWireConfig(channel.native))
                return Result<std::unique_ptr<ProductionLiftRuntime>>::Err(
                    ErrorCode::EInvalidConfig);
    auto impl = std::make_unique<Impl>();
    impl->config = std::move(bridge.value());
    impl->full_config = config;
    static std::atomic<std::uint64_t> next_generation{1};
    for (const auto& module : impl->config.modules) {
        const auto sequence = next_generation.fetch_add(1);
        IpcGeneration generation;
        std::copy(std::begin(boot.bytes), std::end(boot.bytes), generation.boot.begin());
        generation.module = sequence;
        generation.helper = sequence;
        impl->modules.push_back(std::make_shared<Module>(module, generation, test));
        impl->issued.push_back({false, false});
    }
    for (const auto& instance : impl->config.instances)
        impl->bindings.push_back(
            std::make_shared<MailboxBinding>(MakeBindingConfiguration(instance,
                impl->modules[instance.module_index]->ipc.Generation()),
                impl->modules[instance.module_index]->signals));
    for (std::size_t i = 0; i < impl->modules.size(); ++i) {
        auto& module = *impl->modules[i];
        for (unsigned ch = 0; ch < 2; ++ch) {
            if (!module.configuration.channels[ch].used) continue;
            std::vector<OwnerAxis> axes;
            for (std::size_t n = 0; n < impl->config.instances.size(); ++n) {
                const auto& c = impl->config.instances[n];
                if (c.module_index == i && c.channel == ch) axes.push_back({c, impl->bindings[n].get()});
            }
            module.owners[ch] = std::make_unique<ChannelOwner>(ch, module.configuration.channels[ch],
                std::move(axes), *module.signals, module.transport);
            if (hooks) {
                const auto copied = hooks->modules[i].physical_channels[ch];
                module.owners[ch]->SetTestHooks({copied.before_common_admission,
                    copied.before_physical_admission, copied.context});
            }
        }
    }
    auto runtime =
        std::unique_ptr<ProductionLiftRuntime>(new ProductionLiftRuntime(std::move(impl)));
    auto* state = runtime->impl_.get();
    if (!state->modules.empty())
        state->manager = std::thread([state] { state->Run(); });
    return Result<std::unique_ptr<ProductionLiftRuntime>>::Ok(std::move(runtime));
}
Result<std::unique_ptr<ProductionLiftRuntime>>
ProductionLiftRuntime::Create(const DeviceConfig& config, driver::BootId boot) {
    return Build(config, boot, nullptr, nullptr);
}
Result<std::unique_ptr<ProductionLiftRuntime>>
ProductionLiftRuntime::CreateForTesting(const DeviceConfig& config, driver::BootId boot,
                                        const IpcTestLaunch& test, const RuntimeTestHooks* hooks) {
    return Build(config, boot, &test, hooks);
}
ProductionLiftRuntime::~ProductionLiftRuntime() {
    ShutdownOnManagement();
}
void ProductionLiftRuntime::ShutdownOnManagement() {
    impl_->stopping.store(true, std::memory_order_release);
    for (const auto& module : impl_->modules) {
        module->signals->Seal();
        module->closing.store(true, std::memory_order_release);
        module->ipc.Withdraw();
    }
    if (impl_->manager.joinable())
        impl_->manager.join();
}
const RuntimeConfig& ProductionLiftRuntime::Configuration() const noexcept {
    return impl_->config;
}
Result<std::unique_ptr<ICanDevice>> ProductionLiftRuntime::CreateCan(const BusEndpoint& endpoint) {
    // 1) 抬降 USB-CAN（LYS）：沿用原有的逐字段身份校验与委托端点。
    if (endpoint.lys.transport == "lys" || endpoint.protocol == "canfd") {
        for (std::size_t i = 0; i < impl_->modules.size(); ++i)
            for (unsigned ch = 0; ch < 2; ++ch) {
                const auto& c = impl_->config.modules[i].channels[ch];
                if (c.native.logical != endpoint.logical || !c.used)
                    continue;
                // Exact frozen config identity; no second argument or alternate path system.
                if (endpoint.lys.transport != "lys" || endpoint.lys.channel != ch ||
                    endpoint.lys.device_type != c.native.device_type ||
                    endpoint.baudrate != c.native.nominal_bitrate ||
                    endpoint.lys.serial != c.native.serial ||
                    endpoint.lys.physical_port != c.native.fixed_fd2_physical_port ||
                    endpoint.lys.ownership_directory != c.native.ownership_directory ||
                    endpoint.lys.brs != c.bitrate_switch ||
                    endpoint.lys.data_bitrate != c.requested_data_bitrate)
                    return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EInvalidConfig);
                if (impl_->issued[i][ch])
                    return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EDeviceBusy);
                std::vector<std::shared_ptr<Binding>> bindings;
                for (std::size_t n = 0; n < impl_->bindings.size(); ++n)
                    if (impl_->config.instances[n].module_index == i && impl_->config.instances[n].channel == ch)
                        bindings.push_back(impl_->bindings[n]);
                impl_->issued[i][ch] = true;
                return Result<std::unique_ptr<ICanDevice>>::Ok(
                    std::make_unique<ControlEndpoint>(impl_->modules[i], ch, std::move(bindings)));
            }
        return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EInvalidConfig);
    }
    // 2) 经典 SocketCAN：只放行 device/config 的 can 段声明过、且字段一致的端点。
    const auto& declared = impl_->full_config.can;
    const auto found = std::find_if(declared.begin(), declared.end(),
        [&](const BusEndpoint& ep) { return ep.logical == endpoint.logical; });
    if (found == declared.end() || found->device != endpoint.device ||
        found->protocol != endpoint.protocol || found->baudrate != endpoint.baudrate)
        return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EInvalidConfig);
    if (!impl_->issued_endpoints.insert("can:" + endpoint.logical).second)
        return Result<std::unique_ptr<ICanDevice>>::Err(ErrorCode::EDeviceBusy);
    return Result<std::unique_ptr<ICanDevice>>::Ok(
        std::make_unique<SocketCanDevice>(endpoint, false));
}
Result<std::unique_ptr<IRs485Device>> ProductionLiftRuntime::CreateSerial(const BusEndpoint& endpoint) {
    // RS485 端点同样只放行 device/config 声明过、且逻辑名与物理口一致的条目。
    const auto matches = [&](const std::vector<BusEndpoint>& group) {
        return std::find_if(group.begin(), group.end(),
            [&](const BusEndpoint& ep) { return ep.logical == endpoint.logical; });
    };
    const auto native = matches(impl_->full_config.rs485);
    const auto usb = matches(impl_->full_config.rs485_usb);
    const bool on_native = native != impl_->full_config.rs485.end();
    const bool on_usb = usb != impl_->full_config.rs485_usb.end();
    if (on_native == on_usb)
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EInvalidConfig);
    const BusEndpoint& declared = on_native ? *native : *usb;
    if (declared.device != endpoint.device || declared.baudrate != endpoint.baudrate ||
        declared.protocol != endpoint.protocol || declared.serial.baudrate != endpoint.serial.baudrate ||
        declared.serial.data_bits != endpoint.serial.data_bits ||
        declared.serial.stop_bits != endpoint.serial.stop_bits ||
        declared.serial.parity != endpoint.serial.parity ||
        declared.serial.direction_delay_us != endpoint.serial.direction_delay_us ||
        declared.direction_mode != endpoint.direction_mode)
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EInvalidConfig);
    if (!impl_->issued_endpoints.insert("serial:" + endpoint.logical).second)
        return Result<std::unique_ptr<IRs485Device>>::Err(ErrorCode::EDeviceBusy);
    // 方向档位按端点声明走，不在这里猜：内核 485 与收发器自动换向是两种硬件事实。
    return Result<std::unique_ptr<IRs485Device>>::Ok(std::make_unique<SerialRs485Device>(
        endpoint.logical, endpoint.device,
        on_native ? Rs485Backend::NativeSerial : Rs485Backend::UsbSerial, endpoint.serial,
        endpoint.direction_mode));
}
}  // namespace km3::lift
