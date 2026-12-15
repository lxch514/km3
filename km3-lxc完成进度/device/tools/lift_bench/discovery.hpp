#pragma once
#include "isolated_can.hpp"
#include "lift_bench_c.h"
#include <functional>
#include <memory>

namespace km3::lift_bench {
// Tool-process target quarantine shared with the formal bench Session. Fixed
// mode uses physical port + channel, ignoring serial aliases. Strict legacy
// mode has only a configured serial key: no physical-port coverage is claimed.
std::string LiftTargetKey(const Km3LiftConfig& config);
std::string LiftTargetKey(const Km3LiftConfig& config, const std::string& physical_port,
                          bool fixed_mode);
bool IsLiftTargetQuarantined(const std::string& key, std::uint32_t node);
void QuarantineLiftTarget(const std::string& key, std::uint32_t node);
// Non-RT, independent protocol observer; deliberately owns no motor controller.
class Discovery {
public:
    struct TestHooks {
        // Injected mock transports only; never exposed by production C factories.
        std::function<void()> before_thread_start;
    };
    explicit Discovery(const Km3LiftDiscoveryConfig& config, bool auto_fd = false,
                       bool retain_transport = false);
    // Dependency injection for independent wire-peer tests, never a production
    // bypass of USB identity/lease admission. The supplied transports are owned.
    Discovery(const Km3LiftDiscoveryConfig& config, SharedIsolatedChannels channels,
              std::string quarantine_key, bool auto_fd = false, bool retain_transport = false,
              std::shared_ptr<TestHooks> hooks = {});
    ~Discovery();
    int Poll(Km3LiftDiscoverySnapshot* out);
    int ConfirmP65(std::uint32_t confirmations);
    int Cancel();
    int Close();
    bool HandoffReady();
    int Restart();
    bool TakeTransport(const Km3LiftConfig& config, SharedIsolatedChannels* out);
    static bool Valid(const Km3LiftDiscoveryConfig* config);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace km3::lift_bench
