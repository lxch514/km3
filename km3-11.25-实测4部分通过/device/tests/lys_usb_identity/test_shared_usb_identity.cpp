#include "fake_usb.hpp"
#include "km3/hal/lys_can_device.hpp"
#include "test_harness.hpp"
#include <cstring>
#include <filesystem>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
namespace {
std::string executable;
struct Scope {
    std::string directory;
    Scope() {
        char path[] = "/tmp/km3-m14-usb-XXXXXX";
        const auto* p = ::mkdtemp(path);
        if (p)
            directory = p;
        FakeLysReset();
    }
    ~Scope() { std::filesystem::remove_all(directory); }
    std::array<km3::LysConfig, 2> Configs(std::string serial = {}) const {
        std::array<km3::LysConfig, 2> configs;
        for (auto& c : configs) {
            c.device_type = 41;
            c.serial = serial;
            c.ownership_directory = directory;
            c.scan_limit = 4;
            c.call_budget_us = 1000000;
            c.lock_timeout_us = 100000;
        }
        configs[0].channel = 1;
        configs[1].channel = 0;
        configs[1].mode = km3::LysMode::Fd;
        return configs;
    }
    std::array<km3::LysConfig, 2> FixedConfigs(const std::string& port = "1-1") const {
        auto configs = Configs();
        for (auto& c : configs) {
            c.capability_source = km3::LysCapabilitySource::UserConfiguredFd2;
            c.fixed_fd2_physical_port = port;
        }
        return configs;
    }
};
}  // namespace
KM3_TEST(fixed_fd2_explicit_capacity_never_queries_boardinfo_or_usb_serial) {
    Scope scope;
    FakeUsbDeviceCount(1);
    FakeUsbFault(5);  // All serial descriptor reads would fail.
    FakeLysMode(8);   // Public BoardInfo would return 0.
    const auto config = scope.FixedConfigs();
    const auto modules = km3::EnumerateLysModules(config[0]);
    KM3_REQUIRE(modules);
    KM3_REQUIRE(modules.value().size() == 1);
    const auto& module = modules.value()[0];
    KM3_CHECK(module.serial.empty());
    KM3_CHECK_EQ(module.source, km3::LysIdentitySource::Unavailable);
    KM3_CHECK_EQ(module.capability_source, km3::LysCapabilitySource::UserConfiguredFd2);
    KM3_CHECK_EQ(module.channel_count, 0);
    KM3_CHECK(!module.board_info_invoked);
    KM3_CHECK_EQ(module.board_info_status, 0u);  // Not invoked, not a successful query.
    KM3_CHECK_EQ(FakeLysBoardInfos(), 0);
    KM3_CHECK_EQ(FakeUsbControlCalls(), 0);
    auto channels = km3::MakeSharedLysChannels(config);
    KM3_REQUIRE(channels[0]->Open());
    KM3_REQUIRE(channels[1]->Open());
    KM3_CHECK_EQ(FakeLysInits(), 2);
    KM3_CHECK_EQ(FakeLysBoardInfos(), 0);
    KM3_CHECK_EQ(FakeUsbControlCalls(), 0);
    KM3_CHECK(channels[0]->Close());
    KM3_CHECK(channels[1]->Close());
}
KM3_TEST(fixed_fd2_wrong_port_multiple_candidates_and_invalid_config_never_open_usb) {
    for (const std::string port :
         {"1-2", "01-1", "1-01", "0-1", "1-0", "1-1.", "1-1/../2", "256-1", "1-256", ""}) {
        Scope scope;
        FakeUsbDeviceCount(1);
        auto channels = km3::MakeSharedLysChannels(scope.FixedConfigs(port));
        KM3_CHECK(!channels[0]->Open());
        KM3_CHECK(!km3::EnumerateLysModules(scope.FixedConfigs(port)[0]));
        KM3_CHECK_EQ(FakeLysCalls(), 0);
        KM3_CHECK_EQ(FakeUsbOpenCalls(), 0);
    }
    Scope scope;
    auto configs = scope.FixedConfigs();
    auto channels = km3::MakeSharedLysChannels(configs);
    KM3_CHECK(!channels[0]->Open());
    KM3_CHECK(!km3::EnumerateLysModules(configs[0]));
    KM3_CHECK_EQ(FakeLysCalls(), 0);
    KM3_CHECK_EQ(FakeUsbOpenCalls(), 0);
    FakeUsbDeviceCount(1);
    configs[1].capability_source = km3::LysCapabilitySource::SdkBoardInfo;
    configs[1].fixed_fd2_physical_port.clear();
    auto mixed = km3::MakeSharedLysChannels(configs);
    KM3_CHECK_EQ(mixed[0]->Open().code(), km3::ErrorCode::EInvalidConfig);
    configs = scope.FixedConfigs();
    configs[0].device_type = configs[1].device_type = 43;
    auto wrong_type = km3::MakeSharedLysChannels(configs);
    KM3_CHECK_EQ(wrong_type[0]->Open().code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK_EQ(FakeLysCalls(), 0);
}
KM3_TEST(fixed_fd2_actual_sdk_handle_and_topology_changes_remain_guarded) {
    for (int mode : {1, 2, 4, 5, 10}) {
        Scope scope;
        FakeUsbDeviceCount(1);
        FakeLysMode(mode);
        auto channels = km3::MakeSharedLysChannels(scope.FixedConfigs());
        KM3_CHECK(!channels[0]->Open());
        KM3_CHECK_EQ(FakeLysInits(), 0);
        KM3_CHECK_EQ(FakeLysTx(), 0);
        if (mode == 10)
            KM3_CHECK_EQ(FakeUsbOpenCalls(), 0);  // Hook checks path again before real open.
    }
    Scope scope;
    FakeUsbDeviceCount(1);
    FakeUsbFault(11);  // libusb returns a handle for the other physical device.
    auto channels = km3::MakeSharedLysChannels(scope.FixedConfigs());
    KM3_CHECK(!channels[0]->Open());
    KM3_CHECK_EQ(FakeLysInits(), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(1), 0);
}
KM3_TEST(fixed_fd2_both_channel_init_and_start_failures_rollback_without_transmit) {
    for (int mode : {11, 12, 13, 14}) {
        Scope scope;
        FakeUsbDeviceCount(1);
        FakeLysMode(mode);
        auto channels = km3::MakeSharedLysChannels(scope.FixedConfigs());
        KM3_CHECK(!channels[0]->Open());
        KM3_CHECK(!channels[0]->IsOpen());
        KM3_CHECK(!channels[1]->Open());
        KM3_CHECK_EQ(FakeLysCloses(), 1);
        KM3_CHECK_EQ(FakeUsbPhysicalCloses(0), 1);
        KM3_CHECK_EQ(FakeLysBoardInfos(), 0);
        KM3_CHECK_EQ(FakeLysTx(), 0);
    }
}
KM3_TEST(fixed_fd2_unsafe_ownership_and_nonshared_entry_reject_before_sdk_open) {
    Scope scope;
    FakeUsbDeviceCount(1);
    auto configs = scope.FixedConfigs();
    km3::LysCanDevice single(configs[0]);
    KM3_CHECK_EQ(single.Open().code(), km3::ErrorCode::EInvalidConfig);
    KM3_REQUIRE(::chmod(scope.directory.c_str(), 0777) == 0);
    auto channels = km3::MakeSharedLysChannels(configs);
    KM3_CHECK_EQ(channels[0]->Open().code(), km3::ErrorCode::EInvalidConfig);
    KM3_CHECK(!km3::EnumerateLysModules(configs[0]));
    KM3_CHECK_EQ(FakeLysCalls(), 0);
    KM3_CHECK_EQ(FakeUsbOpenCalls(), 0);
}
KM3_TEST(fixed_fd2_failed_close_quarantines_device_without_query_or_retry) {
    const auto pid = ::fork();
    KM3_REQUIRE(pid >= 0);
    if (pid == 0) {
        bool valid = false;
        {
            Scope scope;
            FakeUsbDeviceCount(1);
            auto configs = scope.FixedConfigs();
            auto channels = km3::MakeSharedLysChannels(configs);
            valid = channels[0]->Open() && channels[1]->Open();
            FakeLysCloseResult(0);
            valid = valid && channels[0]->Close() && !channels[1]->Close();
            auto next = km3::MakeSharedLysChannels(configs);
            valid = valid && !next[0]->Open() && !km3::EnumerateLysModules(configs[0]) &&
                    FakeLysCalls() == 1 && FakeLysCloses() == 1 && FakeLysBoardInfos() == 0 &&
                    FakeUsbControlCalls() == 0 && FakeLysTx() == 0;
        }
        ::_exit(valid ? 0 : 1);
    }
    int status = 0;
    KM3_REQUIRE(::waitpid(pid, &status, 0) == pid);
    KM3_CHECK_EQ(status, 0);
}
KM3_TEST(fixed_fd2_crossprocess_physical_lease_blocks_listing_and_open_before_sdk) {
    Scope scope;
    FakeUsbDeviceCount(1);
    auto channels = km3::MakeSharedLysChannels(scope.FixedConfigs());
    KM3_REQUIRE(channels[0]->Open());
    const auto pid = ::fork();
    KM3_REQUIRE(pid >= 0);
    if (pid == 0) {
        ::execl(executable.c_str(), executable.c_str(), "--busy-fixed", scope.directory.c_str(),
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    int status = 0;
    KM3_REQUIRE(::waitpid(pid, &status, 0) == pid);
    KM3_CHECK_EQ(status, 0);
    KM3_CHECK(channels[0]->Close());
}
KM3_TEST(shared_public_usb_unique_missing_serial_one_sdk_open_no_discovery_reopen) {
    Scope scope;
    FakeUsbDeviceCount(1);
    FakeUsbFault(1);
    auto channels = km3::MakeSharedLysChannels(scope.Configs());
    KM3_REQUIRE(channels[0]->Open());
    KM3_REQUIRE(channels[1]->Open());
    KM3_CHECK_EQ(FakeLysCalls(), 1);
    KM3_CHECK_EQ(FakeLysInits(), 2);
    KM3_CHECK_EQ(FakeUsbPhysicalOpens(0), 1);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 1);
    KM3_CHECK_EQ(FakeUsbControlCalls(), 0);
    KM3_CHECK_EQ(FakeLysBoardInfos(), 1);
    KM3_CHECK(channels[0]->Close());
    KM3_CHECK_EQ(FakeLysCloses(), 0);
    KM3_CHECK(channels[1]->Close());
    KM3_CHECK_EQ(FakeLysCloses(), 1);
}
KM3_TEST(shared_public_usb_listing_missing_serial_reports_actual_channel_count) {
    Scope scope;
    FakeUsbDeviceCount(1);
    FakeUsbFault(1);
    const auto modules = km3::EnumerateLysModules(scope.Configs()[0]);
    KM3_REQUIRE(modules);
    KM3_REQUIRE(modules.value().size() == 1);
    KM3_CHECK(modules.value()[0].serial.empty());
    KM3_CHECK_EQ(modules.value()[0].channel_count, 2);
    KM3_CHECK_EQ(modules.value()[0].device_type, 41u);
    KM3_CHECK_EQ(modules.value()[0].source, km3::LysIdentitySource::Unavailable);
    KM3_CHECK_EQ(FakeLysInits(), 0);
    KM3_CHECK_EQ(FakeLysTx(), 0);
}
KM3_TEST(shared_public_usb_listing_failure_stage_and_capture_are_preserved_before_close) {
    struct Expected {
        int mode;
        km3::LysEnumerationStage stage;
        km3::LysUsbIdentityFailure failure;
        unsigned attempts;
        unsigned successes;
    };
    const Expected cases[] = {
        {1, km3::LysEnumerationStage::UsbIdentity, km3::LysUsbIdentityFailure::NoCapture, 0, 0},
        {2, km3::LysEnumerationStage::UsbIdentity, km3::LysUsbIdentityFailure::RepeatedOpen, 2, 1},
        {8, km3::LysEnumerationStage::BoardInfo, km3::LysUsbIdentityFailure::None, 1, 1},
    };
    for (const auto& expected : cases) {
        Scope scope;
        FakeUsbDeviceCount(1);
        FakeUsbNoSerial(0, 1);  // actual type41 policy: absent serial is allowed for listing
        FakeLysMode(expected.mode);
        km3::LysEnumerationDiagnostic diagnostic;
        const auto modules =
            km3::EnumerateLysModules(scope.Configs()[0], km3::RealLysSdk(), &diagnostic);
        KM3_CHECK_EQ(modules.code(), km3::ErrorCode::EDeviceError);
        KM3_CHECK_EQ(diagnostic.stage, expected.stage);
        KM3_CHECK_EQ(diagnostic.raw_status, 0u);
        KM3_CHECK(diagnostic.invoked);
        KM3_CHECK_EQ(diagnostic.device_type, 41u);
        KM3_CHECK_EQ(diagnostic.device_index, 0u);
        KM3_CHECK(diagnostic.open_invoked);
        KM3_CHECK_EQ(diagnostic.open_status, 1u);
        KM3_CHECK(diagnostic.close_invoked);
        KM3_CHECK_EQ(diagnostic.close_status, 1u);
        KM3_CHECK(diagnostic.usb.sdk_open_invoked);
        KM3_CHECK_EQ(diagnostic.usb.sdk_open_status, 1u);
        KM3_CHECK_EQ(diagnostic.usb.failure, expected.failure);
        KM3_CHECK_EQ(diagnostic.usb.open_attempts, expected.attempts);
        KM3_CHECK_EQ(diagnostic.usb.open_successes, expected.successes);
        KM3_CHECK_EQ(diagnostic.usb.other_thread_opens, 0u);
        KM3_CHECK_EQ(diagnostic.usb.valid, expected.mode == 8);
        KM3_CHECK_EQ(FakeLysBoardInfos(), expected.mode == 8 ? 1 : 0);
        KM3_CHECK_EQ(FakeLysCloses(), 1);
        KM3_CHECK_EQ(FakeLysInits(), 0);
        KM3_CHECK_EQ(FakeLysTx(), 0);
    }
}
KM3_TEST(shared_public_usb_listing_open_retains_bridge_vendor_and_libusb_raw_status) {
    Scope scope;
    FakeUsbDeviceCount(1);
    FakeUsbFault(15);  // genuine libusb_open returns LIBUSB_ERROR_TIMEOUT (-7)
    km3::LysEnumerationDiagnostic diagnostic;
    const auto modules =
        km3::EnumerateLysModules(scope.Configs()[0], km3::RealLysSdk(), &diagnostic);
    KM3_CHECK_EQ(modules.code(), km3::ErrorCode::EDeviceError);
    KM3_CHECK_EQ(diagnostic.stage, km3::LysEnumerationStage::Open);
    KM3_CHECK_EQ(diagnostic.raw_status, 0xffff0002u);
    KM3_CHECK_EQ(diagnostic.usb.sdk_open_status, 0u);
    KM3_CHECK_EQ(diagnostic.usb.usb_open_status, -7);
    KM3_CHECK(diagnostic.usb.sdk_open_invoked);
    KM3_CHECK(diagnostic.usb.usb_open_invoked);
    KM3_CHECK_EQ(diagnostic.usb.failure, km3::LysUsbIdentityFailure::UsbOpen);
    KM3_CHECK_EQ(diagnostic.usb.open_attempts, 1u);
    KM3_CHECK_EQ(diagnostic.usb.open_successes, 0u);
    KM3_CHECK(!diagnostic.close_invoked);
    KM3_CHECK_EQ(FakeLysCloses(), 0);
    KM3_CHECK_EQ(FakeLysInits(), 0);
    KM3_CHECK_EQ(FakeLysTx(), 0);
}
KM3_TEST(shared_public_usb_listing_close_failure_and_primary_read_failure_are_distinct) {
    // A failed Close intentionally quarantines process state; each child exits
    // instead of weakening ownership or resetting HAL globals just for a test.
    for (int mode : {0, 8}) {
        const auto pid = ::fork();
        KM3_REQUIRE(pid >= 0);
        if (pid == 0) {
            bool valid = false;
            {
                Scope scope;
                FakeUsbDeviceCount(1);
                FakeLysMode(mode);
                FakeLysCloseResult(0x40000002u);
                km3::LysEnumerationDiagnostic diagnostic;
                const auto modules =
                    km3::EnumerateLysModules(scope.Configs()[0], km3::RealLysSdk(), &diagnostic);
                valid = modules.code() == km3::ErrorCode::EDeviceError &&
                        diagnostic.stage == (mode == 0 ? km3::LysEnumerationStage::Close
                                                       : km3::LysEnumerationStage::BoardInfo) &&
                        diagnostic.raw_status == (mode == 0 ? 0x40000002u : 0u) &&
                        diagnostic.invoked && diagnostic.open_invoked &&
                        diagnostic.open_status == 1 && diagnostic.close_invoked &&
                        diagnostic.close_status == 0x40000002u && diagnostic.usb.valid &&
                        FakeLysCloses() == 1 && FakeLysInits() == 0 && FakeLysTx() == 0;
            }
            ::_exit(valid ? 0 : 1);
        }
        int status = 0;
        KM3_REQUIRE(::waitpid(pid, &status, 0) == pid);
        KM3_CHECK(WIFEXITED(status));
        KM3_CHECK_EQ(WEXITSTATUS(status), 0);
    }
}
KM3_TEST(shared_public_usb_multiple_empty_and_duplicate_serial_reject_before_sdk_open) {
    Scope scope;
    {
        auto channels = km3::MakeSharedLysChannels(scope.Configs());
        KM3_CHECK(!channels[0]->Open());
        KM3_CHECK_EQ(FakeLysCalls(), 0);
        KM3_CHECK_EQ(FakeUsbOpenCalls(), 0);
    }
    FakeUsbSerial(1, "USB-PHYSICAL-A");
    {
        auto channels = km3::MakeSharedLysChannels(scope.Configs("USB-PHYSICAL-A"));
        KM3_CHECK(!channels[0]->Open());
        KM3_CHECK_EQ(FakeLysCalls(), 0);
        KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 0);
        KM3_CHECK_EQ(FakeUsbPhysicalResets(1), 0);
    }
}
KM3_TEST(shared_public_usb_registered_select_uses_actual_handle_not_metadata_ordinal) {
    Scope scope;
    FakeLysSwap(1);
    auto channels = km3::MakeSharedLysChannels(scope.Configs("USB-PHYSICAL-A"));
    KM3_REQUIRE(channels[0]->Open());
    KM3_REQUIRE(channels[1]->Open());
    KM3_CHECK_EQ(FakeLysCalls(), 2);  // index0 was rejected BEFORE genuine USB open
    KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 1);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(1), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalOpens(0), 2);  // metadata handle + actual SDK handle
    KM3_CHECK_EQ(FakeUsbPhysicalOpens(1), 1);  // metadata only, no SDK handoff/reset
    KM3_CHECK(channels[0]->Close());
    KM3_CHECK(channels[1]->Close());
    KM3_CHECK_EQ(FakeLysCloses(), 1);
}
KM3_TEST(shared_public_usb_registered_unique_match_with_other_serial_explicitly_absent) {
    for (bool absent_descriptor : {false, true}) {
        Scope scope;
        if (absent_descriptor)
            FakeUsbNoSerial(1, 1);
        else
            FakeUsbSerial(1, "");
        auto channels = km3::MakeSharedLysChannels(scope.Configs("USB-PHYSICAL-A"));
        KM3_REQUIRE(channels[0]->Open());
        KM3_REQUIRE(channels[1]->Open());
        KM3_CHECK_EQ(FakeLysCalls(), 1);
        KM3_CHECK_EQ(FakeLysInits(), 2);
        KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 1);
        KM3_CHECK_EQ(FakeUsbPhysicalResets(1), 0);
        KM3_CHECK(channels[0]->Close());
        KM3_CHECK(channels[1]->Close());
    }
}
KM3_TEST(shared_public_usb_actual_can_num_and_wrong_handle_fail_before_any_init) {
    for (int mode : {9, 8}) {
        Scope scope;
        FakeUsbDeviceCount(1);
        FakeLysMode(mode);
        auto channels = km3::MakeSharedLysChannels(scope.Configs());
        KM3_CHECK(!channels[0]->Open());
        KM3_CHECK_EQ(FakeLysCalls(), 1);
        KM3_CHECK_EQ(FakeLysInits(), 0);
        KM3_CHECK_EQ(FakeLysCloses(), 1);
    }
    Scope scope;
    FakeUsbDeviceCount(1);
    FakeUsbFault(11);
    auto channels = km3::MakeSharedLysChannels(scope.Configs());
    KM3_CHECK(!channels[0]->Open());
    KM3_CHECK_EQ(FakeLysInits(), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(1), 0);
}
KM3_TEST(shared_public_usb_busy_other_process_list_and_open_never_invoke_sdk) {
    Scope scope;
    FakeUsbDeviceCount(1);
    auto channels = km3::MakeSharedLysChannels(scope.Configs());
    KM3_REQUIRE(channels[0]->Open());
    const auto pid = ::fork();
    KM3_REQUIRE(pid >= 0);
    if (pid == 0) {
        ::execl(executable.c_str(), executable.c_str(), "--busy", scope.directory.c_str(),
                static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    KM3_REQUIRE(::waitpid(pid, &status, 0) == pid);
    KM3_CHECK_EQ(status, 0);
    KM3_CHECK(channels[0]->Close());
}
int main(int argc, char** argv) {
    const char* now = std::getenv("LD_BIND_NOW");
    if (!now || std::strcmp(now, "1") != 0) {
        if (::setenv("LD_BIND_NOW", "1", 1) == 0)
            ::execv("/proc/self/exe", argv);
        return 2;
    }
    executable = argv[0];
    if (argc == 3 &&
        (std::strcmp(argv[1], "--busy") == 0 || std::strcmp(argv[1], "--busy-fixed") == 0)) {
        Scope scope;
        std::filesystem::remove_all(scope.directory);
        scope.directory = argv[2];
        FakeLysSwap(1);
        const bool fixed = std::strcmp(argv[1], "--busy-fixed") == 0;
        if (fixed)
            FakeUsbDeviceCount(1);
        auto config = fixed ? scope.FixedConfigs() : scope.Configs("USB-PHYSICAL-A");
        auto channels = km3::MakeSharedLysChannels(config);
        const auto opened = channels[0]->Open();
        const auto listed = km3::EnumerateLysModules(config[0]);
        // Avoid removing the parent's ownership directory in this subprocess.
        scope.directory.clear();
        return opened.code() == km3::ErrorCode::EDeviceBusy &&
                       listed.code() == km3::ErrorCode::EDeviceBusy && FakeLysCalls() == 0 &&
                       FakeUsbOpenCalls() == 0
                   ? 0
                   : 1;
    }
    return km3test::RunAll();
}
