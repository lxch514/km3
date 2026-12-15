#pragma once
#include "km3/lift/ipc.hpp"
namespace km3::lift {
int RunHelper(std::array<int, 2>, std::array<LysConfig, 2>, const LysSdk&, const std::array<std::string, 2>&, IpcGeneration = {});
Result<std::array<LysConfig, 2>> ReadRuntimeBootstrap(std::array<int, 2>, IpcGeneration&);
}
