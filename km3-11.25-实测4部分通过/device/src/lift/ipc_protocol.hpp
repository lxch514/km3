#pragma once
#include "km3/lift/ipc.hpp"
namespace km3::lift {
constexpr int kChildFd = 198;
constexpr std::uint32_t kMagic = 0x4D313403;
enum class Op : std::uint32_t { Open, Close, Send, Receive, Timing };
using TraceHealth = IsolatedTraceHealth;
struct Packet {
    std::uint32_t magic = kMagic;
    Op op = Op::Open;
    int error = 0;
    unsigned slot = 0;
    std::uint64_t request_seq = 0, deadline_us = 0, completed_us = 0;
    IpcGeneration generation{};
    TraceHealth trace_health{};
    CanFrame frame{};
    LysSdkTiming timing{};
};
}  // namespace km3::lift

namespace km3::lift {
// Private same-build local protocol. No pointers/STL/SDK function tables cross IPC.
struct WireConfig {
    char logical[128]{}, serial[64]{}, port[64]{}, ownership[4096]{};
    std::uint32_t device_type = 0, channel = 0, mode = 0, capability = 0;
    std::uint32_t nominal_bitrate = 0, data_bitrate = 0, nominal_timing = 0, data_timing = 0;
    std::uint32_t scan_limit = 0, lock_timeout_us = 0, call_budget_us = 0;
};
struct Bootstrap {
    std::uint32_t magic = 0x4D333644;
    std::uint32_t version = 1;
    IpcGeneration generation{};
    std::uint64_t deadline_us = 0;
    char build_identity[65]{};
    std::array<WireConfig, 2> configs{};
};
#ifndef KM3_LIFT_BUILD_IDENTITY
#define KM3_LIFT_BUILD_IDENTITY "unconfigured-build-must-fail"
#endif
inline constexpr const char* kBuildIdentity = KM3_LIFT_BUILD_IDENTITY;
bool FitsWireConfig(const LysConfig&);
WireConfig ToWireConfig(const LysConfig&);
Result<LysConfig> FromWireConfig(const WireConfig&);
}  // namespace km3::lift
