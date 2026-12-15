#pragma once
#include "km3/driver_host.hpp"
#include "km3/lift/host_extensions.hpp"
#include "km3/lift/ipc.hpp"
#include "km3/lift/runtime_config.hpp"
#include <array>
#include <cstddef>
namespace km3::lift {
// Construction-only C++ test descriptor. Build copies callback/context values;
// the caller owns each context until management join and observer final drain.
struct RuntimeTestHooks {
    struct Channel {
        void (*before_common_admission)(void*) = nullptr;
        void (*before_physical_admission)(void*) = nullptr;
        void* context = nullptr;
    };
    struct Module { std::array<Channel, 2> physical_channels{}; };
    const Module* modules = nullptr;
    std::size_t module_count = 0;
};
class ProductionLiftRuntime final : public driver::HostTransportFactory {
public:
    static Result<std::unique_ptr<ProductionLiftRuntime>> Create(const DeviceConfig&,
                                                                 driver::BootId);
    // Explicit fixture launch injection only. Production Create never reads a
    // helper path/fake flag/environment from config. Fake code lives in tests.
    static Result<std::unique_ptr<ProductionLiftRuntime>>
    CreateForTesting(const DeviceConfig&, driver::BootId, const IpcTestLaunch&,
                     const RuntimeTestHooks* hooks = nullptr);
    ~ProductionLiftRuntime() override;
    Result<std::unique_ptr<ICanDevice>> CreateCan(const BusEndpoint&) override;
    Result<std::unique_ptr<IRs485Device>> CreateSerial(const BusEndpoint&) override;
    const RuntimeConfig& Configuration() const noexcept;
    // Management finalizer only, after Host/adapters stop. Destructor invokes
    // this explicit join side; never call from IDriver/endpoint Close.
    void ShutdownOnManagement();

private:
    struct Impl;
    explicit ProductionLiftRuntime(std::unique_ptr<Impl>);
    static Result<std::unique_ptr<ProductionLiftRuntime>> Build(const DeviceConfig&, driver::BootId,
                                                                const IpcTestLaunch*, const RuntimeTestHooks*);
    std::unique_ptr<Impl> impl_;
};
}  // namespace km3::lift
