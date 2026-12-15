#pragma once
#include "km3/config.hpp"
#include "km3/driver_host.hpp"
#include "km3/middleware/rt_bridge.hpp"
#include <memory>
#include <exception>
namespace km3::middleware {
// Explicit deterministic boundary seam; production entry points use the empty
// default. No CLI/config bypass and no callback executes on the RT thread.
struct RuntimePipelineHooks {
    void (*before_decisions)(void*) = nullptr;
    void* context = nullptr;
};
enum class RuntimePipelineStartStage : std::uint8_t { TransportFactory, DriverHost };
// Construction only: preserve a real failing Status, never parse what().
class RuntimePipelineStartError final : public std::exception {
public:
    RuntimePipelineStartError(RuntimePipelineStartStage stage, ErrorCode code) noexcept
        : stage_(stage), code_(code) {}
    RuntimePipelineStartStage Stage() const noexcept { return stage_; }
    ErrorCode Code() const noexcept { return code_; }
    const char* what() const noexcept override {
        return stage_ == RuntimePipelineStartStage::DriverHost ? "DriverHost start" : "TransportFactory start";
    }
private:
    RuntimePipelineStartStage stage_;
    ErrorCode code_;
};
// Entire lifetime belongs to the already demoted/pinned boundary thread.
class RuntimePipeline {
public:
    RuntimePipeline(const DeviceConfig&, RtBridge&, driver::BootId, int ipc_high_water = 1024,
                    driver::DriverModelRegistry registry = {}, RuntimePipelineHooks hooks = {},
                    std::unique_ptr<driver::HostTransportFactory> transport_factory = {});
    ~RuntimePipeline();
    RuntimePipeline(const RuntimePipeline&) = delete;
    RuntimePipeline& operator=(const RuntimePipeline&) = delete;
    void Tick(std::uint64_t now_mono_us);
    void FailClosed(std::uint64_t now_mono_us) noexcept;
    Status Shutdown(std::uint64_t now_mono_us);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace km3::middleware
