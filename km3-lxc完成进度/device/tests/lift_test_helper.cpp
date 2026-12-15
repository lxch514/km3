// Only linked into the explicit test helper. No production JSON/env fake switch.
#include "helper_backend.hpp"
#include "ipc_protocol.hpp"
#include "km3/clock.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using namespace km3;
using namespace km3::lift;
namespace {
std::string scenario, evidence;
void Record(const char* operation, unsigned channel = 99,
            const LCAN_INITFD_CONFIG* init = nullptr) {
    std::ofstream out(evidence, std::ios::app);
    out << operation << " ch=" << channel;
    if (init)
        out << " fdEn=" << unsigned(init->fdEn) << " nominal=" << init->abit_timing
            << " data=" << init->dbit_timing;
    out << " pid=" << ::getpid() << "\n";
}
void Hang() {
    for (;;) ::pause();
}
LysSdk Fake() {
    LysSdk sdk;
    sdk.open = [](UINT type, UINT index) -> UINT {
        Record("SDK.Open", type);
        if (scenario == "open-hang")
            Hang();
        return index == 0 ? 1 : 0;
    };
    sdk.close = [](UINT, UINT) -> UINT {
        Record("SDK.Close");
        if (scenario == "close-hang")
            Hang();
        return 1;
    };
    sdk.prepare_selection = [](UINT, const char*, UINT* count) -> UINT {
        *count = 1;
        return 1;
    };
    sdk.board_info = [](UINT, UINT, PLCAN_BOARD_INFO info) -> UINT {
        std::memset(info, 0, sizeof(*info));
        std::strcpy(info->serialNumber, "TEST-ONLY-ID");
        info->can_Num = 2;
        return 1;
    };
    sdk.init = [](UINT, UINT, UINT channel, PLCAN_INITFD_CONFIG c) -> UINT {
        Record("SDK.Init", channel, c);
        return 1;
    };
    sdk.start = [](UINT, UINT, UINT channel) -> UINT {
        Record("SDK.Start", channel);
        return 1;
    };
    sdk.stop = [](UINT, UINT, UINT channel) -> UINT {
        Record("SDK.StopResource", channel);
        return 1;
    };
    sdk.transmit = [](UINT, UINT, UINT channel, PLCAN_CAN_OBJ, UINT count) -> UINT {
        Record("SDK.Transmit", channel);
        if (scenario == "send-hang")
            Hang();
        return scenario == "send-error" ? 0u : count;
    };
    sdk.transmit_fd = [](UINT, UINT, UINT channel, PLCAN_CANFD_OBJ, UINT count) -> UINT {
        Record("SDK.TransmitFD", channel);
        if (scenario == "send-hang")
            Hang();
        return scenario == "send-error" ? 0u : count;
    };
    sdk.receive = [](UINT, UINT, UINT channel, PLCAN_CAN_OBJ, UINT, INT) -> UINT {
        Record("SDK.Receive", channel);
        return 0;
    };
    sdk.receive_fd = [](UINT, UINT, UINT channel, PLCAN_CANFD_OBJ, UINT, INT) -> UINT {
        Record("SDK.ReceiveFD", channel);
        return 0;
    };
    return sdk;
}
}  // namespace
int main(int argc, char** argv) {
    if (argc != 4 || std::strcmp(argv[1], "--runtime"))
        return 2;
    scenario = argv[2];
    evidence = argv[3];
    {
        std::ofstream out(evidence, std::ios::app);
        out << "env LD_BIND_NOW=" << (::getenv("LD_BIND_NOW") ? ::getenv("LD_BIND_NOW") : "absent")
            << " LD_PRELOAD=" << (::getenv("LD_PRELOAD") ? "present" : "absent")
            << " LD_LIBRARY_PATH=" << (::getenv("LD_LIBRARY_PATH") ? "present" : "absent")
            << " KM3_LIFT_FAKE=" << (::getenv("KM3_LIFT_FAKE") ? "present" : "absent") << "\n";
    }
    IpcGeneration generation;
    auto configs = ReadRuntimeBootstrap({198, 199}, generation);
    if (!configs) {
        Record("BootstrapRejected");
        return 4;
    }
    for (const auto& config : configs.value()) {
        std::ofstream out(evidence, std::ios::app);
        out << "BootstrapConfig type=" << config.device_type << " ch=" << config.channel
            << " mode=" << unsigned(config.mode) << " nominal=" << config.nominal_bitrate
            << " data=" << config.data_bitrate << " logical=" << config.logical
            << " serial=" << config.serial << " scan=" << config.scan_limit
            << " lock=" << config.lock_timeout_us << " budget=" << config.call_budget_us
            << " ownership=" << config.ownership_directory << "\n";
    }
    if (scenario.find("wrong-") == 0 || scenario == "expired-request") {
        for (;;) {
            pollfd polls[2]{{198, POLLIN, 0}, {199, POLLIN, 0}};
            if (::poll(polls, 2, 2000) <= 0)
                return 5;
            for (unsigned i = 0; i < 2; ++i)
                if (polls[i].revents) {
                    Packet p;
                    if (::recv(198 + int(i), &p, sizeof p, MSG_TRUNC) != ssize_t(sizeof p))
                        return 0;
                    p.completed_us = MonotonicUs();
                    p.error = 0;
                    if (p.op != Op::Open) {
                        if (scenario == "wrong-boot")
                            ++p.generation.boot[0];
                        if (scenario == "wrong-module")
                            ++p.generation.module;
                        if (scenario == "wrong-helper")
                            ++p.generation.helper;
                        if (scenario == "wrong-seq")
                            ++p.request_seq;
                        if (scenario == "wrong-slot")
                            p.slot = 1 - p.slot;
                        if (scenario == "wrong-op")
                            p.op = Op::Timing;
                        if (scenario == "wrong-magic")
                            ++p.magic;
                        if (scenario == "wrong-trace")
                            p.trace_health.io_failures = 1;
                    }
                    if (::send(198 + int(i), &p, sizeof p, MSG_NOSIGNAL) != ssize_t(sizeof p))
                        return 0;
                }
        }
    }
    return RunHelper({198, 199}, std::move(configs.value()), Fake(), {}, generation);
}
