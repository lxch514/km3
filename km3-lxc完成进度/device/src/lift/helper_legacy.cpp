#include "../../tools/lift_bench/isolated_can.hpp"
#include "../../tools/lift_bench/mock_can.hpp"
#include "../../tools/lift_bench/multi_mock_can.hpp"
#include "helper_backend.hpp"
#include "km3/clock.hpp"
#include <fstream>
#include <cstring>
#include <unistd.h>
namespace km3::lift_bench {
namespace {
struct HelperFakeSdk {
    std::string serial, mode, marker_path;
    std::array<std::unique_ptr<ICanDevice>, 2> peers;
} helper_fake;
void RecordFakeLifecycle(const char* event) {
    if (helper_fake.mode.find("discovery-handoff-") == 0 && !helper_fake.marker_path.empty()) {
        std::ofstream out(helper_fake.marker_path + ".lifecycle", std::ios::app);
        out << event << "\n";
    }
}
void HangFakeSdk(const char* operation = "LCAN_Transmit") {
    if (!helper_fake.marker_path.empty()) {
        std::ofstream marker(helper_fake.marker_path);
        marker << "injected " << operation << " entered under SDK mutex; pid=" << ::getpid()
               << " mono_us=" << MonotonicUs() << "\n";
        marker.flush();
    }
    for (;;) ::pause();
}
LysSdk InjectedHelperSdk(const std::array<LysConfig, 2>& configs, const std::string& mode,
                         const std::array<std::string, 2>& raw_logs) {
    helper_fake.serial = configs[0].serial;
    helper_fake.mode = mode;
    helper_fake.marker_path = raw_logs[0].empty() ? "" : raw_logs[0] + ".sdk-entered";
    for (const auto& c : configs) {
        if (mode == "discovery-handoff-four" && c.mode == LysMode::Fd) {
            auto peer = std::make_unique<MultiMockCan>(true, std::vector<uint8_t>{4, 2, 1, 3});
            peer->Silent();
            helper_fake.peers[c.channel] = std::move(peer);
        } else
            helper_fake.peers[c.channel] =
                std::make_unique<MockCan>(c.mode == LysMode::Fd, c.mode == LysMode::Fd ? 3 : 1);
        (void)helper_fake.peers[c.channel]->Open();
    }
    LysSdk sdk;
    sdk.open = [](UINT, UINT index) -> UINT {
        RecordFakeLifecycle("SDK.Open");
        return index == 0 ? 1u : 0u;
    };
    sdk.close = [](UINT, UINT) -> UINT {
        RecordFakeLifecycle("SDK.Close");
        if (helper_fake.mode == "discovery-close-hang")
            HangFakeSdk("LCAN_CloseDevice");
        if (helper_fake.mode == "discovery-close-delay")
            SleepUntilMonotonic(MonotonicUs() + 120000);
        return helper_fake.mode == "discovery-close-error" ? 0u : 1u;
    };
    sdk.prepare_selection = [](UINT, const char*, UINT* count) -> UINT {
        *count = 1;
        return 1;
    };
    sdk.board_info = [](UINT, UINT, PLCAN_BOARD_INFO out) -> UINT {
        std::memset(out, 0, sizeof(*out));
        std::strncpy(out->serialNumber, helper_fake.serial.c_str(), 19);
        out->can_Num = 2;
        return 1;
    };
    sdk.init = [](UINT, UINT, UINT, PLCAN_INITFD_CONFIG) -> UINT { return 1; };
    sdk.start = [](UINT, UINT, UINT) -> UINT { return 1; };
    sdk.stop = sdk.start;
    sdk.transmit = [](UINT, UINT, UINT channel, PLCAN_CAN_OBJ input, UINT count) -> UINT {
        if (helper_fake.mode == "discovery-send-delay")
            SleepUntilMonotonic(MonotonicUs() + 50000);
        if (helper_fake.mode == "hang" || input[0].id == 0x7FF)
            HangFakeSdk();
        if (count != 1 || channel >= 2 || !helper_fake.peers[channel])
            return 0;
        // Discovery fixtures accept the complete read-only scan, but only node1
        // responds. Other existing helper mocks retain their strict peer rules.
        if (helper_fake.mode.find("discovery-") == 0 && input[0].id != 0x601)
            return count;
        CanFrame f;
        f.id = input[0].id;
        f.dlc = input[0].dataLen;
        std::copy_n(input[0].data, f.dlc, f.data.begin());
        return helper_fake.peers[channel]->Send(f) ? count : 0;
    };
    sdk.transmit_fd = [](UINT, UINT, UINT channel, PLCAN_CANFD_OBJ input, UINT count) -> UINT {
        if (count != 1 || channel >= 2 || !helper_fake.peers[channel])
            return 0;
        CanFrame f;
        f.fd = true;
        f.bitrate_switch = true;
        f.id = input[0].id;
        f.dlc = input[0].dataLen;
        std::copy_n(input[0].data, f.dlc, f.data.begin());
        if (helper_fake.mode.find("discovery-") == 0) {
            // Like this field report: status is observed with MSGID0; it is
            // deliberately not upgraded to a matched disable acknowledgement.
            f.data[0] = f.data[1] = 0;
        }
        return helper_fake.peers[channel]->Send(f) ? count : 0;
    };
    sdk.receive = [](UINT, UINT, UINT channel, PLCAN_CAN_OBJ out, UINT count, INT wait) -> UINT {
        if (helper_fake.mode == "discovery-receive-delay")
            SleepUntilMonotonic(MonotonicUs() + 50000);
        if (wait != 0 || !count || channel >= 2 || !helper_fake.peers[channel])
            return 0;
        auto r = helper_fake.peers[channel]->Receive(0);
        if (!r || r.value().fd)
            return 0;
        std::memset(out, 0, sizeof(*out));
        out->id = r.value().id;
        out->dataLen = r.value().dlc;
        std::copy_n(r.value().data.begin(), out->dataLen, out->data);
        return 1;
    };
    sdk.receive_fd = [](UINT, UINT, UINT channel, PLCAN_CANFD_OBJ out, UINT count,
                        INT wait) -> UINT {
        if (wait != 0 || !count || channel >= 2 || !helper_fake.peers[channel])
            return 0;
        if (helper_fake.mode.find("discovery-") == 0 &&
            helper_fake.peers[channel]->Stats().tx_frames == 0)
            return 0;  // B remains passive/unknown until the explicit probe.
        auto r = helper_fake.peers[channel]->Receive(0);
        if (!r || !r.value().fd)
            return 0;
        std::memset(out, 0, sizeof(*out));
        out->id = r.value().id;
        out->dataLen = r.value().dlc;
        std::copy_n(r.value().data.begin(), out->dataLen, out->data);
        return 1;
    };
    return sdk;
}
}
int RunCanHelper(std::array<int, 2> fds, std::array<LysConfig, 2> configs, const std::string& fake,
 const std::array<std::string, 2>& paths) {
 return lift::RunHelper(fds, configs, fake.empty() ? RealLysSdk() : InjectedHelperSdk(configs, fake, paths), paths);
}
}
