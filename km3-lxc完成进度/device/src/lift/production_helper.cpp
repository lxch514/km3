#include "helper_backend.hpp"
#include "ipc_protocol.hpp"
#include "ipc_trust.hpp"
#include "km3/clock.hpp"
#include <cstring>
#include <filesystem>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
namespace km3::lift {
Result<std::array<LysConfig, 2>> ReadRuntimeBootstrap(std::array<int, 2> fds,
                                                      IpcGeneration& generation) {
    pollfd p{fds[0], POLLIN, 0};
    if (::poll(&p, 1, 2000) <= 0)
        return Result<std::array<LysConfig, 2>>::Err(ErrorCode::ECommandTimeout);
    Bootstrap init;
    const auto n = ::recv(fds[0], &init, sizeof init, MSG_TRUNC | MSG_DONTWAIT);
    if (n != ssize_t(sizeof init) || init.magic != 0x4D333644 || init.version != 1 ||
        !init.generation.HasBoot() || !init.generation.module || !init.generation.helper ||
        !std::memchr(init.build_identity, 0, sizeof init.build_identity) ||
        std::strcmp(init.build_identity, kBuildIdentity) ||
        std::strlen(init.build_identity) != 64 || !init.deadline_us ||
        MonotonicUs() >= init.deadline_us)
        return Result<std::array<LysConfig, 2>>::Err(ErrorCode::EInvalidConfig);
    std::array<LysConfig, 2> configs;
    for (unsigned i = 0; i < 2; ++i) {
        auto c = FromWireConfig(init.configs[i]);
        if (!c)
            return Result<std::array<LysConfig, 2>>::Err(c.code());
        configs[i] = std::move(c.value());
    }
    if (configs[0].channel != 1 || configs[1].channel != 0 || configs[0].mode != LysMode::Classic ||
        configs[1].mode != LysMode::Fd || configs[0].device_type != 41 ||
        configs[1].device_type != 41 || configs[0].serial != configs[1].serial ||
        configs[0].ownership_directory != configs[1].ownership_directory ||
        configs[0].capability_source != configs[1].capability_source ||
        configs[0].fixed_fd2_physical_port != configs[1].fixed_fd2_physical_port)
        return Result<std::array<LysConfig, 2>>::Err(ErrorCode::EInvalidConfig);
    generation = init.generation;
    return Result<std::array<LysConfig, 2>>::Ok(std::move(configs));
}
}  // namespace km3::lift
#ifndef KM3_LIFT_NO_PRODUCTION_MAIN
int main(int argc, char** argv) {
    // Separate production entry: no bench CLI/fake/list/env modes.
    if (argc != 2 || std::strcmp(argv[1], "--runtime"))
        return 2;
    const char* eager = ::getenv("LD_BIND_NOW");
    if (!eager || std::strcmp(eager, "1"))
        return 3;
    char executable[4096]{};
    const auto n = ::readlink("/proc/self/exe", executable, sizeof executable - 1);
    if (n <= 0)
        return 3;
    const std::string release = std::filesystem::path(executable).parent_path();
    if (!km3::lift::detail::ValidateLoadedObjects(release))
        return 3;
    struct sigaction ignored {};
    ignored.sa_handler = SIG_IGN;
    sigemptyset(&ignored.sa_mask);
    sigset_t terminal;
    sigemptyset(&terminal);
    sigaddset(&terminal, SIGINT);
    sigaddset(&terminal, SIGTSTP);
    if (::sigaction(SIGINT, &ignored, nullptr) || ::sigaction(SIGTSTP, &ignored, nullptr) ||
        ::sigprocmask(SIG_UNBLOCK, &terminal, nullptr))
        return 3;
    km3::lift::IpcGeneration generation;
    auto configs = km3::lift::ReadRuntimeBootstrap({198, 199}, generation);
    if (!configs)
        return 4;
    // Bootstrap generation/build/config all validated before real SDK construction.
    return km3::lift::RunHelper({198, 199}, std::move(configs.value()), km3::RealLysSdk(), {},
                                generation);
}
#endif
