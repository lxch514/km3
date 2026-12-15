#include "isolated_can.hpp"
namespace km3::lift_bench {
SharedIsolatedChannels MakeSharedIsolatedCan(std::array<LysConfig, 2> configs,
 std::string executable, std::string fake, std::array<std::string, 2> logs) {
 return lift::MakeSharedIsolatedCan(std::move(configs), std::move(executable), std::move(fake), std::move(logs));
}
Result<LysSdkTiming> ReadIsolatedSdkTiming(ICanDevice& channel) { return lift::ReadIsolatedSdkTiming(channel); }
Result<IsolatedTraceHealth> ReadIsolatedTraceHealth(const ICanDevice& channel) noexcept {
 return lift::ReadIsolatedTraceHealth(channel);
}
}
