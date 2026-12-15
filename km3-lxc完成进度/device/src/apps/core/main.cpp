#include "km3/core/command_processor.hpp"
#include "km3/core/runtime.hpp"
#include <atomic>
#include <csignal>
#include <cstdio>
#include <string>
namespace {
std::atomic<bool> g_running{true};
void HandleSignal(int) {
    g_running.store(false);
}
}  // namespace
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string path;
    bool initialize = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc && path.empty())
            path = argv[++i];
        else if (arg == "--initialize-security-state")
            initialize = true;
        else {
            std::fprintf(stderr, "用法: km3-core --config FILE [--initialize-security-state]\n");
            return 2;
        }
    }
    if (path.empty()) {
        std::fprintf(stderr, "必须提供 --config\n");
        return 2;
    }
    const auto loaded = km3::LoadConfigFile(path);
    if (!loaded || !km3::ValidateRuntimeConfig(loaded.value())) {
        std::fprintf(stderr, "core 配置校验失败\n");
        return 2;
    }
    if (initialize) {
        auto status = km3::core::AtomicFileStore::Initialize(loaded.value().replay_state_file);
        std::printf("security state initialize: %s\n", km3::ToString(status.code()));
        return status.ok() ? 0 : 1;
    }
    std::signal(SIGINT, HandleSignal);
    std::signal(SIGTERM, HandleSignal);
    return km3::core::RunCore(loaded.value(), g_running);
}
