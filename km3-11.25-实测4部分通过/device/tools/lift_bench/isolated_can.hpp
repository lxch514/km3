#pragma once
// Legacy bench API; production uses km3/lift/ipc.hpp.
#include "km3/lift/ipc.hpp"
namespace km3::lift_bench {
using IsolatedTraceHealth = lift::IsolatedTraceHealth;
using SharedIsolatedChannels = lift::SharedIsolatedChannels;
SharedIsolatedChannels MakeSharedIsolatedCan(std::array<LysConfig, 2> configs,
                                             std::string executable, std::string fake_mode = {},
                                             std::array<std::string, 2> raw_log_paths = {});
Result<LysSdkTiming> ReadIsolatedSdkTiming(ICanDevice& channel);
Result<IsolatedTraceHealth> ReadIsolatedTraceHealth(const ICanDevice& channel) noexcept;
int RunCanHelper(std::array<int, 2> fds, std::array<LysConfig, 2> configs,
                 const std::string& fake_mode, const std::array<std::string, 2>& raw_log_paths);
}
