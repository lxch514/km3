#include "km3/hal/lys_can_device.hpp"
#include "test_harness.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace {
struct SharedFake {
    unsigned count = 1, selected = 0, can_num = 2;
    std::string serial = "REAL-41";
    UINT close_result = 1, init_result = 1, start_result = 1;
    std::vector<std::string> sequence;
    std::array<std::deque<LCAN_CAN_OBJ>, 2> classic;
    std::array<std::deque<LCAN_CANFD_OBJ>, 2> fd;
    std::array<unsigned, 2> tx{};
    std::atomic<bool> entered{false};
    unsigned delay_ms = 0;
    bool metadata_busy = false;
};
SharedFake* current = nullptr;
UINT Select(UINT type, const char* serial, UINT* count) {
    *count = current->count;
    if (current->metadata_busy)
        return 0xffff0001u;
    if (type != 41 || (serial && serial[0] && current->serial != serial))
        return 0;
    return 1;
}
UINT Open(UINT type, UINT index) {
    current->sequence.push_back("open:" + std::to_string(index));
    return type == 41 && index == current->selected;
}
UINT Close(UINT, UINT index) {
    current->sequence.push_back("close:" + std::to_string(index));
    return current->close_result;
}
UINT Info(UINT, UINT, LCAN_BOARD_INFO* out) {
    out->can_Num = static_cast<BYTE>(current->can_num);
    std::memcpy(out->serialNumber, current->serial.data(),
                std::min(current->serial.size(), sizeof(out->serialNumber)));
    return 1;
}
UINT Init(UINT, UINT index, UINT channel, LCAN_INITFD_CONFIG* init) {
    current->sequence.push_back("init:" + std::to_string(index) + ":" + std::to_string(channel) +
                                ":" + std::to_string(init->fdEn));
    return current->init_result;
}
UINT Start(UINT, UINT, UINT channel) {
    current->sequence.push_back("start:" + std::to_string(channel));
    return current->start_result;
}
UINT Stop(UINT, UINT, UINT channel) {
    current->sequence.push_back("stop:" + std::to_string(channel));
    return 1;
}
UINT Tx(UINT, UINT, UINT channel, LCAN_CAN_OBJ*, UINT count) {
    ++current->tx[channel];
    return count;
}
UINT TxFd(UINT, UINT, UINT channel, LCAN_CANFD_OBJ*, UINT count) {
    ++current->tx[channel];
    current->entered = true;
    if (current->delay_ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(current->delay_ms));
    return count;
}
UINT Rx(UINT, UINT, UINT channel, LCAN_CAN_OBJ* out, UINT, INT wait) {
    if (wait != 0 || current->classic[channel].empty())
        return 0;
    *out = current->classic[channel].front();
    current->classic[channel].pop_front();
    return 1;
}
UINT RxFd(UINT, UINT, UINT channel, LCAN_CANFD_OBJ* out, UINT, INT wait) {
    if (wait != 0 || current->fd[channel].empty())
        return 0;
    *out = current->fd[channel].front();
    current->fd[channel].pop_front();
    return 1;
}
km3::LysSdk Sdk() {
    km3::LysSdk sdk{Open, Close, Info, Init, Start, Stop, Tx, TxFd, Rx, RxFd};
    sdk.prepare_selection = Select;
    return sdk;
}
std::array<km3::LysConfig, 2> Configs() {
    std::array<km3::LysConfig, 2> configs;
    for (auto& c : configs) {
        c.device_type = 41;
        c.scan_limit = 4;
        c.call_budget_us = 100000;
    }
    configs[0].channel = 1;
    configs[0].logical = "axis-a";
    configs[1].channel = 0;
    configs[1].logical = "axis-b";
    configs[1].mode = km3::LysMode::Fd;
    return configs;
}
km3::CanFrame Frame(bool fd) {
    km3::CanFrame f;
    f.id = 0x123;
    f.dlc = fd ? 12 : 8;
    f.fd = fd;
    f.bitrate_switch = fd;
    return f;
}
}  // namespace
KM3_TEST(shared_one_successful_open_two_initializations_one_final_close) {
    SharedFake fake;
    current = &fake;
    auto devices = km3::MakeSharedLysChannels(Configs(), Sdk());
    KM3_REQUIRE(devices[0]->Open());
    KM3_REQUIRE(devices[1]->Open());
    KM3_REQUIRE(devices[0]->Send(Frame(false)));
    KM3_REQUIRE(devices[1]->Send(Frame(true)));
    KM3_CHECK_EQ(fake.tx[1], 1u);
    KM3_CHECK_EQ(fake.tx[0], 1u);
    KM3_CHECK(!devices[0]->Send(Frame(true)));
    KM3_CHECK(!devices[1]->Send(Frame(false)));
    KM3_REQUIRE(devices[0]->Close());
    KM3_CHECK(devices[1]->IsOpen());
    KM3_REQUIRE(devices[1]->Close());
    const std::vector<std::string> expected = {"open:0",  "init:0:1:0", "start:1", "init:0:0:1",
                                               "start:0", "stop:1",     "stop:0",  "close:0"};
    KM3_CHECK(fake.sequence == expected);
}
KM3_TEST(shared_empty_serial_unique_only_and_registered_serial_match) {
    for (unsigned count : {0u, 1u, 2u}) {
        SharedFake fake;
        current = &fake;
        fake.count = count;
        auto devices = km3::MakeSharedLysChannels(Configs(), Sdk());
        const auto opened = devices[0]->Open();
        KM3_CHECK_EQ(static_cast<bool>(opened), count == 1);
        if (count != 1)
            KM3_CHECK(fake.sequence.empty());
    }
    for (const char* serial : {"REAL-41", "WRONG"}) {
        SharedFake fake;
        current = &fake;
        fake.count = 2;
        auto configs = Configs();
        for (auto& c : configs) c.serial = serial;
        auto devices = km3::MakeSharedLysChannels(configs, Sdk());
        KM3_CHECK_EQ(static_cast<bool>(devices[0]->Open()), std::strcmp(serial, "REAL-41") == 0);
    }
    SharedFake fake;
    current = &fake;
    fake.serial.clear();
    auto devices = km3::MakeSharedLysChannels(Configs(), Sdk());
    KM3_CHECK(devices[0]->Open());
}
KM3_TEST(shared_invalid_types_channels_and_identity_disagreement_reject_before_open) {
    for (unsigned type : {0u, 40u, 41u, 42u, 43u, 44u})
        for (unsigned channel : {0u, 1u, 2u}) {
            SharedFake fake;
            current = &fake;
            auto configs = Configs();
            configs[0].device_type = configs[1].device_type = type;
            configs[0].channel = channel;
            auto devices = km3::MakeSharedLysChannels(configs, Sdk());
            KM3_CHECK_EQ(static_cast<bool>(devices[0]->Open()), type == 41 && channel == 1);
            if (type != 41 || channel != 1)
                KM3_CHECK(fake.sequence.empty());
        }
    SharedFake fake;
    current = &fake;
    auto configs = Configs();
    configs[1].serial = "OTHER";
    auto devices = km3::MakeSharedLysChannels(configs, Sdk());
    KM3_CHECK(!devices[0]->Open());
    KM3_CHECK(fake.sequence.empty());
}
KM3_TEST(shared_real_channel_count_required_and_initialization_failure_rolls_back_once) {
    for (int failure : {0, 1, 2}) {
        SharedFake fake;
        current = &fake;
        if (failure == 0)
            fake.can_num = 1;
        if (failure == 1)
            fake.init_result = 0;
        if (failure == 2)
            fake.start_result = 0;
        {
            auto devices = km3::MakeSharedLysChannels(Configs(), Sdk());
            KM3_CHECK(!devices[0]->Open());
            KM3_CHECK(!devices[1]->Open());
        }
        KM3_CHECK_EQ(std::count(fake.sequence.begin(), fake.sequence.end(), "close:0"), 1);
        if (failure == 0)
            KM3_CHECK_EQ(fake.sequence.size(), 2u);
    }
}
KM3_TEST(single_type41_api_rechecks_actual_channel_count_before_initialization) {
    SharedFake fake;
    current = &fake;
    fake.can_num = 1;
    auto config = Configs()[0];
    config.serial = fake.serial;
    km3::LysCanDevice device(config, Sdk());
    KM3_CHECK_EQ(device.Open().code(), km3::ErrorCode::EConfigConflict);
    KM3_CHECK(!device.IsOpen());
    KM3_CHECK(std::none_of(fake.sequence.begin(), fake.sequence.end(),
                           [](const std::string& entry) { return entry.find("init:") == 0; }));
}
KM3_TEST(shared_receive_channel_isolation_preserves_esi_and_filter_semantics) {
    SharedFake fake;
    current = &fake;
    auto devices = km3::MakeSharedLysChannels(Configs(), Sdk());
    KM3_REQUIRE(devices[0]->Open());
    KM3_REQUIRE(devices[1]->Open());
    LCAN_CANFD_OBJ fd{};
    fd.id = 0x321;
    fd.dataLen = 12;
    fd.flag = LCAN_CANFD_BRS;
    fake.fd[0].push_back(fd);
    KM3_CHECK(!devices[0]->Receive(0));
    auto received = devices[1]->Receive(0);
    KM3_REQUIRE(received);
    KM3_CHECK_EQ(received.value().id, 0x321u);
    LCAN_CAN_OBJ classic{};
    classic.id = 0x581;
    classic.dataLen = 8;
    fake.classic[1].push_back(classic);
    KM3_CHECK(!devices[1]->Receive(0));
    received = devices[0]->Receive(0);
    KM3_REQUIRE(received);
    KM3_CHECK_EQ(received.value().id, 0x581u);
    fd.flag = LCAN_CANFD_ESI;
    fake.fd[0].push_back(fd);
    KM3_CHECK(!devices[1]->Receive(0));
    KM3_CHECK_EQ(devices[1]->Stats().rx_errors, 1u);
}
KM3_TEST(shared_busy_preflight_and_crossprocess_device_lease_prevent_sdk_open) {
    SharedFake fake;
    current = &fake;
    fake.metadata_busy = true;
    auto devices = km3::MakeSharedLysChannels(Configs(), Sdk());
    KM3_CHECK_EQ(devices[0]->Open().code(), km3::ErrorCode::EDeviceBusy);
    KM3_CHECK(fake.sequence.empty());
    fake.metadata_busy = false;
    char directory[] = "/tmp/km3-m14-shared-XXXXXX";
    KM3_REQUIRE(::mkdtemp(directory));
    KM3_REQUIRE(::chmod(directory, 0700) == 0);
    auto configs = Configs();
    for (auto& c : configs) c.ownership_directory = directory;
    auto owned = km3::MakeSharedLysChannels(configs, Sdk());
    KM3_REQUIRE(owned[0]->Open());
    const pid_t pid = ::fork();
    KM3_REQUIRE(pid >= 0);
    if (pid == 0) {
        fake.sequence.clear();
        auto second = km3::MakeSharedLysChannels(configs, Sdk());
        const bool rejected =
            second[0]->Open().code() == km3::ErrorCode::EDeviceBusy && fake.sequence.empty();
        const auto listed = km3::EnumerateLysModules(configs[0], Sdk());
        _exit(rejected && listed.code() == km3::ErrorCode::EDeviceBusy && fake.sequence.empty()
                  ? 0
                  : 1);
    }
    int status = 0;
    KM3_REQUIRE(::waitpid(pid, &status, 0) == pid);
    KM3_CHECK_EQ(status, 0);
    KM3_CHECK(owned[0]->Close());
    std::filesystem::remove_all(directory);
}
KM3_TEST(shared_sdk_lock_contention_is_measured_without_claiming_independence) {
    SharedFake fake;
    current = &fake;
    fake.delay_ms = 20;
    auto configs = Configs();
    configs[0].lock_timeout_us = 500;
    auto devices = km3::MakeSharedLysChannels(configs, Sdk());
    KM3_REQUIRE(devices[0]->Open());
    KM3_REQUIRE(devices[1]->Open());
    bool held_ok = false;
    std::thread held([&] { held_ok = static_cast<bool>(devices[1]->Send(Frame(true))); });
    while (!fake.entered.load()) std::this_thread::yield();
    KM3_CHECK_EQ(devices[0]->Send(Frame(false)).code(), km3::ErrorCode::EDeviceBusy);
    held.join();
    KM3_CHECK(held_ok);
    const auto timing = km3::GetLysSdkTiming();
    KM3_CHECK(timing.max_hold_us >= 20000);
    KM3_CHECK(timing.admission_timeouts > 0);
    std::printf("M14_SDK_TIMING calls=%llu admission_timeouts=%llu overruns=%llu max_hold_us=%llu "
                "hold_histogram=",
                static_cast<unsigned long long>(timing.calls),
                static_cast<unsigned long long>(timing.admission_timeouts),
                static_cast<unsigned long long>(timing.overruns),
                static_cast<unsigned long long>(timing.max_hold_us));
    for (auto count : timing.hold_histogram)
        std::printf("%llu,", static_cast<unsigned long long>(count));
    std::puts("");
}
KM3_TEST(shared_failed_close_quarantines_until_process_death_without_implicit_retry) {
    const pid_t pid = ::fork();
    KM3_REQUIRE(pid >= 0);
    if (pid == 0) {
        SharedFake fake;
        current = &fake;
        {
            auto devices = km3::MakeSharedLysChannels(Configs(), Sdk());
            if (!devices[0]->Open() || !devices[1]->Open())
                _exit(1);
            fake.close_result = 0;
            if (!devices[0]->Close() || devices[1]->Close().code() != km3::ErrorCode::EDeviceError)
                _exit(2);
        }
        const bool once = std::count(fake.sequence.begin(), fake.sequence.end(), "close:0") == 1;
        fake.sequence.clear();
        auto next = km3::MakeSharedLysChannels(Configs(), Sdk());
        _exit(once && next[0]->Open().code() == km3::ErrorCode::EDeviceBusy && fake.sequence.empty()
                  ? 0
                  : 3);
    }
    int status = 0;
    KM3_REQUIRE(::waitpid(pid, &status, 0) == pid);
    KM3_CHECK_EQ(status, 0);
}
int main() {
    return km3test::RunAll();
}
