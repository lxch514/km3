#include "km3/hal/lys_can_device.hpp"
#include "fake_usb.hpp"
#include "isolated_can.hpp"
#include "test_harness.hpp"
#include <atomic>
#include <link.h>
#include <vector>
extern "C" bool TestCollectDynamicTags(const ElfW(Dyn)*, std::size_t) noexcept;
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
namespace {
std::string executable;
std::string native_helper;
struct Scope {
    std::string directory;
    Scope() {
        char path[] = "/tmp/km3-lys-public-identity-XXXXXX";
        const char* created = ::mkdtemp(path);
        if (created) directory = created;
        FakeLysReset();
    }
    ~Scope() { if (!directory.empty()) std::filesystem::remove_all(directory); }
    km3::LysConfig Config(const std::string& serial = {}) const {
        km3::LysConfig c; c.ownership_directory = directory; c.serial = serial;
        c.scan_limit = 4; c.lock_timeout_us = 100000; c.call_budget_us = 1000000;
        return c;
    }
};
km3::CanFrame Frame(bool fd = false) {
    km3::CanFrame frame{}; frame.id = 0x123; frame.fd = fd; frame.dlc = 8;
    return frame;
}
struct Child {
    pid_t pid = -1;
    int ready = -1, control = -1;
    explicit Child(const std::string& directory) {
        int output[2], input[2];
        if (::pipe(output) != 0) return;
        if (::pipe(input) != 0) { ::close(output[0]); ::close(output[1]); return; }
        pid = ::fork();
        if (pid == 0) {
            ::close(output[0]); ::close(input[1]);
            const auto out = std::to_string(output[1]), in = std::to_string(input[0]);
            ::execl(executable.c_str(), executable.c_str(), "--port-owner", directory.c_str(),
                    out.c_str(), in.c_str(), static_cast<char*>(nullptr));
            ::_exit(127);
        }
        ::close(output[1]); ::close(input[0]); ready = output[0]; control = input[1];
    }
    char Receive() {
        struct pollfd pfd { ready, POLLIN, 0 };
        char result = 0;
        if (::poll(&pfd, 1, 5000) != 1 || ::read(ready, &result, 1) != 1) return 0;
        return result;
    }
    bool Send(char command) { return ::write(control, &command, 1) == 1; }
    void Kill() {
        if (pid > 0) { ::kill(pid, SIGKILL); int status = 0; ::waitpid(pid, &status, 0); pid = -1; }
    }
    ~Child() { Kill(); if (ready >= 0) ::close(ready); if (control >= 0) ::close(control); }
};
int OwnerMain(const char* directory, int output, int input) {
    FakeLysReset();
    // Deliberately retain a stale ordinal lease as well as the real physical
    // lease. It must not hide B when B later becomes devIndex0 in another helper.
    const std::string index_name = std::string(directory) + "/index-43-0.lock";
    const int ordinal = ::open(index_name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    constexpr char marker[] = "km3-lys-ownership-v1\n";
    if (ordinal < 0 || ::flock(ordinal, LOCK_EX | LOCK_NB) != 0 ||
        ::write(ordinal, marker, sizeof(marker) - 1) != sizeof(marker) - 1) return 2;
    km3::LysConfig c; c.serial = "USB-PHYSICAL-A"; c.ownership_directory = directory;
    c.scan_limit = 4; c.call_budget_us = 1000000;
    km3::LysCanDevice a(c);
    char status = a.Open() ? 'A' : 'E';
    if (::write(output, &status, 1) != 1 || status != 'A') return 2;
    char command = 0;
    while (::read(input, &command, 1) == 1) {
        if (command == 'F') {
            FakeLysCloseResult(0);
            status = a.Close().code() == km3::ErrorCode::EDeviceError ? 'F' : 'E';
            if (::write(output, &status, 1) != 1) return 2;
        } else break;
    }
    ::close(ordinal);
    return 0;
}
}
KM3_TEST(public_usb_dynamic_tags_reject_zero_and_duplicates) {
    const ElfW(Sxword) names[] = {DT_SYMTAB, DT_STRTAB, DT_STRSZ, DT_JMPREL,
                                  DT_PLTRELSZ, DT_PLTREL, DT_SYMENT};
    const ElfW(Xword) values[] = {0x1000, 0x2000, 128, 0x3000,
                                  sizeof(ElfW(Rela)), DT_RELA, sizeof(ElfW(Sym))};
    std::vector<ElfW(Dyn)> valid;
    for (std::size_t i = 0; i < 7; ++i) {
        ElfW(Dyn) entry{}; entry.d_tag = names[i]; entry.d_un.d_val = values[i];
        valid.push_back(entry);
    }
    valid.push_back({});
    KM3_CHECK(TestCollectDynamicTags(valid.data(), valid.size()));
    for (std::size_t i = 0; i < 7; ++i) {
        auto entries = valid;
        entries[i].d_un.d_val = 0;
        KM3_CHECK(!TestCollectDynamicTags(entries.data(), entries.size()));
        entries.insert(entries.begin() + static_cast<std::vector<ElfW(Dyn)>::difference_type>(i),
                       entries[i]);
        KM3_CHECK(!TestCollectDynamicTags(entries.data(), entries.size()));
        entries[i + 1].d_un.d_val = values[i];
        KM3_CHECK(!TestCollectDynamicTags(entries.data(), entries.size()));
        entries[i].d_un.d_val = values[i];
        KM3_CHECK(!TestCollectDynamicTags(entries.data(), entries.size()));
        entries[i + 1].d_un.d_val = values[i] + 1;
        KM3_CHECK(!TestCollectDynamicTags(entries.data(), entries.size()));
    }
}
KM3_TEST(public_usb_full_scan_source_and_no_can) {
    Scope s; KM3_REQUIRE(!s.directory.empty());
    auto modules = km3::EnumerateLysModules(s.Config());
    KM3_REQUIRE(modules); KM3_REQUIRE(modules.value().size() == 2);
    KM3_CHECK_EQ(modules.value()[0].serial, "USB-PHYSICAL-A");
    KM3_CHECK_EQ(modules.value()[1].serial, "USB-PHYSICAL-B");
    KM3_CHECK_EQ(modules.value()[0].source, km3::LysIdentitySource::UsbSerialDescriptor);
    KM3_CHECK_EQ(FakeLysInits(), 0); KM3_CHECK_EQ(FakeLysTx(), 0); KM3_CHECK_EQ(FakeLysCloses(), 2);
    KM3_CHECK_EQ(FakeLysBoardInfos(), 0);
}
KM3_TEST(public_usb_invalid_metadata_is_error_not_absence) {
    for (int fault = 1; fault <= 14; ++fault) {
        Scope s; FakeUsbFault(fault);
        auto modules = km3::EnumerateLysModules(s.Config());
        KM3_CHECK(!modules); KM3_CHECK_EQ(FakeLysCloses(), 0);
        KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 0);
        KM3_CHECK_EQ(FakeUsbPhysicalResets(1), 0);
        KM3_CHECK_EQ(FakeLysInits(), 0); KM3_CHECK_EQ(FakeLysTx(), 0);
    }
}
KM3_TEST(public_usb_unscoped_sdk_open_rejects_before_real_usb) {
    Scope s;
    KM3_REQUIRE(TestIdentityPreflight() == 1);
    KM3_CHECK_EQ(LCAN_OpenDevice(43, 0), 0u);
    KM3_CHECK_EQ(FakeUsbOpenCalls(), 0);
    KM3_CHECK(km3::EnumerateLysModules(s.Config()));
}
KM3_TEST(public_usb_invalid_capture_and_boardinfo_is_error) {
    for (int mode : {1, 2, 3, 4, 5}) {
        Scope s; FakeLysMode(mode);
        auto modules = km3::EnumerateLysModules(s.Config());
        KM3_CHECK(!modules);
        KM3_CHECK_EQ(FakeLysCloses(), (mode == 3 || mode == 5) ? 0 : 1);
        KM3_CHECK_EQ(FakeLysInits(), 0); KM3_CHECK_EQ(FakeLysTx(), 0);
    }
}
KM3_TEST(public_usb_valid_identity_does_not_invoke_unsupported_boardinfo) {
    for (int mode : {7, 8}) {
        Scope s; FakeLysMode(mode); // getter would be conflicting or return ERR
        auto modules = km3::EnumerateLysModules(s.Config()); KM3_REQUIRE(modules);
        KM3_CHECK_EQ(modules.value().size(), 2u); KM3_CHECK_EQ(FakeLysBoardInfos(), 0);
        km3::LysCanDevice a(s.Config("USB-PHYSICAL-A"));
        KM3_REQUIRE(a.Open()); KM3_CHECK_EQ(FakeLysBoardInfos(), 0);
        KM3_CHECK_EQ(a.IdentitySource(), km3::LysIdentitySource::UsbSerialDescriptor);
        KM3_CHECK(a.Close());
    }
}
KM3_TEST(public_usb_config_and_descriptor_token_guards) {
    for (const char* serial : {"A B", "A?B", "A\"B", "A\\B"}) {
        Scope s; FakeUsbSerial(0, serial);
        KM3_CHECK(!km3::EnumerateLysModules(s.Config()));
        const int before = FakeLysCalls();
        km3::LysCanDevice a(s.Config(serial));
        KM3_CHECK_EQ(a.Open().code(), km3::ErrorCode::EInvalidConfig);
        KM3_CHECK_EQ(FakeLysCalls(), before); KM3_CHECK_EQ(FakeLysInits(), 0);
    }
}
KM3_TEST(public_usb_long_serial_no_truncation_and_trace) {
    Scope s;
    const std::string serial(63, 'A'); FakeUsbSerial(0, serial.c_str());
    auto modules = km3::EnumerateLysModules(s.Config()); KM3_REQUIRE(modules);
    KM3_CHECK_EQ(modules.value()[0].serial, serial);
    auto config = s.Config(serial);
    std::string traced;
    config.trace_context = &traced;
    config.trace_callback = [](void* context, const km3::LysTraceRecord& record) {
        *static_cast<std::string*>(context) = record.serial.data();
    };
    km3::LysCanDevice a(config); KM3_REQUIRE(a.Open());
    KM3_CHECK(a.Send(Frame())); KM3_CHECK_EQ(traced, serial); KM3_CHECK(a.Close());
    for (unsigned length : {64u, 126u}) {
        FakeUsbSerial(0, std::string(length, 'A').c_str());
        KM3_CHECK(!km3::EnumerateLysModules(s.Config()));
    }
}
KM3_TEST(public_usb_duplicate_and_reopen_change_reject_before_init) {
    {
        Scope s; FakeUsbSerial(1, "USB-PHYSICAL-A");
        km3::LysCanDevice a(s.Config("USB-PHYSICAL-A"));
        KM3_CHECK_EQ(a.Open().code(), km3::ErrorCode::EConfigConflict);
        KM3_CHECK_EQ(FakeLysInits(), 0); KM3_CHECK_EQ(FakeLysCloses(), 2);
    }
    {
        Scope s; FakeLysMode(6);
        km3::LysCanDevice a(s.Config("USB-PHYSICAL-A"));
        KM3_CHECK_EQ(a.Open().code(), km3::ErrorCode::EConfigConflict);
        KM3_CHECK_EQ(FakeLysInits(), 0); KM3_CHECK_EQ(FakeLysCloses(), 3);
    }
}
KM3_TEST(public_usb_two_cards_concurrent_send_receive_foreign_opens) {
    Scope s;
    auto config_b = s.Config("USB-PHYSICAL-B"); config_b.mode = km3::LysMode::Fd;
    km3::LysCanDevice a(s.Config("USB-PHYSICAL-A")), b(config_b);
    KM3_REQUIRE(a.Open()); KM3_REQUIRE(b.Open());
    KM3_CHECK_EQ(a.DeviceIndex(), 0u); KM3_CHECK_EQ(b.DeviceIndex(), 1u);
    KM3_CHECK_EQ(a.IdentitySource(), km3::LysIdentitySource::UsbSerialDescriptor);
    std::atomic<int> failures{0};
    auto task = [&](km3::LysCanDevice& card) {
        for (int i = 0; i < 1000; ++i) {
            if (!card.Send(Frame(card.Config().mode == km3::LysMode::Fd))) ++failures;
            (void)card.Receive(0);
        }
    };
    std::thread first(task, std::ref(a)), second(task, std::ref(b));
    std::thread foreign([] { for (int i = 0; i < 1000; ++i) FakeForeignOpen(1); });
    first.join(); second.join(); foreign.join();
    KM3_CHECK_EQ(failures.load(), 0); KM3_CHECK_EQ(FakeLysTx(), 2000);
    KM3_CHECK(a.Close()); KM3_CHECK(b.Close());
    std::printf("PUBLIC USB MOCK concurrent: 2000 TX, 2000 RX polls, 1000 foreign opens\n");
}
KM3_TEST(public_usb_crossprocess_swapped_ordinals_never_touch_active_physical_card) {
    Scope s; Child owner(s.directory); KM3_REQUIRE(owner.Receive() == 'A');
    FakeLysSwap(1);
    km3::LysCanDevice b(s.Config("USB-PHYSICAL-B"));
    KM3_REQUIRE(b.Open()); KM3_CHECK_EQ(b.DeviceIndex(), 0u);
    KM3_CHECK_EQ(FakeUsbPhysicalOpens(0), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalCloses(0), 0);
    KM3_CHECK(b.Close());
    KM3_CHECK_EQ(km3::EnumerateLysModules(s.Config()).code(), km3::ErrorCode::EDeviceBusy);
    KM3_CHECK_EQ(FakeUsbPhysicalOpens(0), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalCloses(0), 0);
    std::puts("PUBLIC USB SWAP: stale index0 lease ignored, B opens at index0; active A at index1 gets 0 opens/0 resets/0 closes");
}
KM3_TEST(public_usb_failed_close_keeps_physical_lease_until_process_death) {
    Scope s; Child owner(s.directory); KM3_REQUIRE(owner.Receive() == 'A');
    KM3_REQUIRE(owner.Send('F')); KM3_REQUIRE(owner.Receive() == 'F');
    FakeLysSwap(1);
    km3::LysCanDevice b(s.Config("USB-PHYSICAL-B"));
    KM3_REQUIRE(b.Open()); KM3_CHECK_EQ(FakeUsbPhysicalOpens(0), 0);
    KM3_CHECK_EQ(FakeUsbPhysicalResets(0), 0); KM3_CHECK_EQ(FakeUsbPhysicalCloses(0), 0);
    KM3_CHECK(b.Close());
    owner.Kill();
    km3::LysCanDevice a(s.Config("USB-PHYSICAL-A"));
    KM3_REQUIRE(a.Open()); KM3_CHECK_EQ(a.DeviceIndex(), 1u); KM3_CHECK(a.Close());
    std::puts("PUBLIC USB CLOSE FAILURE: physical lease retained alive; SIGKILL releases; replacement opens A at index1");
}
KM3_TEST(public_usb_actual_helper_list_entry_and_source_label) {
    Scope s; KM3_REQUIRE(!native_helper.empty());
    int output[2]; KM3_REQUIRE(::pipe(output) == 0);
    const pid_t child = ::fork(); KM3_REQUIRE(child >= 0);
    if (child == 0) {
        ::unsetenv("LD_BIND_NOW"); // production helper must enable it itself
        ::close(output[0]);
        if (::dup2(output[1], STDOUT_FILENO) < 0) ::_exit(127);
        ::close(output[1]);
        ::execl(native_helper.c_str(), native_helper.c_str(), "--list-modules", s.directory.c_str(),
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(output[1]);
    std::string text; char buffer[1024]; ssize_t count = 0;
    while ((count = ::read(output[0], buffer, sizeof(buffer))) > 0) text.append(buffer, static_cast<std::size_t>(count));
    ::close(output[0]);
    int status = 0; KM3_REQUIRE(::waitpid(child, &status, 0) == child);
    KM3_CHECK(WIFEXITED(status)); KM3_CHECK_EQ(WEXITSTATUS(status), 0);
    KM3_CHECK(text.find("USB-PHYSICAL-A 身份来源=USB iSerialNumber") != std::string::npos);
    KM3_CHECK(text.find("USB-PHYSICAL-B 身份来源=USB iSerialNumber") != std::string::npos);
    std::printf("PUBLIC USB ACTUAL HELPER OUTPUT:\n%s", text.c_str());
}
KM3_TEST(public_usb_actual_helper_reexec_preserves_parent_ipc) {
    Scope s; KM3_REQUIRE(!native_helper.empty());
    const char* previous = std::getenv("LD_BIND_NOW");
    const std::string saved = previous ? previous : "";
    ::unsetenv("LD_BIND_NOW");
    auto a = s.Config("USB-PHYSICAL-A");
    a.device_type = 41;
    a.channel = 1;
    auto b = a;
    b.channel = 0;
    b.mode = km3::LysMode::Fd;
    auto transport = km3::lift_bench::MakeSharedIsolatedCan({a, b}, native_helper);
    const auto opened = transport.channels[0]->Open();
    const auto opened_b = transport.channels[1]->Open();
    const auto closed = transport.channels[0]->Close();
    const auto closed_b = transport.channels[1]->Close();
    if (previous) ::setenv("LD_BIND_NOW", saved.c_str(), 1);
    KM3_CHECK(opened); KM3_CHECK(closed);
    KM3_CHECK(opened_b); KM3_CHECK(closed_b);
    std::puts("PUBLIC USB HELPER default-env self-exec: fd198/fd199 shared parent IPC Open/Close succeeded");
}
KM3_TEST(public_usb_fixed_fd2_helper_listing_and_explicit_parent_ipc_configuration) {
    Scope s;
    KM3_REQUIRE(!native_helper.empty());
    for (bool use_env : {false, true}) {
        int output[2];
        KM3_REQUIRE(::pipe(output) == 0);
        const auto pid = ::fork();
        KM3_REQUIRE(pid >= 0);
        if (pid == 0) {
            ::setenv("KM3_TEST_FIXED_FD2_FIXTURE", "1", 1);
            ::unsetenv("LD_BIND_NOW");
            ::close(output[0]);
            if (::dup2(output[1], STDOUT_FILENO) < 0)
                ::_exit(127);
            ::close(output[1]);
            if (use_env) {
                ::setenv("KM3_LIFT_FIXED_FD2_PORT", "1-1", 1);
                ::execl(native_helper.c_str(), native_helper.c_str(), "--list-modules",
                        s.directory.c_str(), static_cast<char*>(nullptr));
            } else {
                ::unsetenv("KM3_LIFT_FIXED_FD2_PORT");
                ::execl(native_helper.c_str(), native_helper.c_str(), "--list-modules",
                        s.directory.c_str(), "--fixed-fd2-port", "1-1",
                        static_cast<char*>(nullptr));
            }
            ::_exit(127);
        }
        ::close(output[1]);
        std::string text;
        char buffer[1024];
        ssize_t count = 0;
        while ((count = ::read(output[0], buffer, sizeof(buffer))) > 0)
            text.append(buffer, static_cast<std::size_t>(count));
        ::close(output[0]);
        int status = 0;
        KM3_REQUIRE(::waitpid(pid, &status, 0) == pid);
        KM3_CHECK_EQ(status, 0);
        KM3_CHECK(text.find("SDK通道数=未知") != std::string::npos);
        KM3_CHECK(text.find("序列号=未知") != std::string::npos);
        KM3_CHECK(text.find("能力来源=UserConfiguredFD2") != std::string::npos);
        KM3_CHECK(text.find("BoardInfo调用=否 原始状态=0") != std::string::npos);
    }
    auto a = s.Config("");
    a.device_type = 41;
    a.channel = 1;
    a.capability_source = km3::LysCapabilitySource::UserConfiguredFd2;
    a.fixed_fd2_physical_port = "1-1";
    auto b = a;
    b.channel = 0;
    b.mode = km3::LysMode::Fd;
    ::setenv("KM3_TEST_FIXED_FD2_FIXTURE", "1", 1);
    auto transport = km3::lift_bench::MakeSharedIsolatedCan({a, b}, native_helper);
    const auto opened = transport.channels[0]->Open();
    const auto second = transport.channels[1]->Open();
    const auto closed = transport.channels[0]->Close();
    const auto final = transport.channels[1]->Close();
    ::unsetenv("KM3_TEST_FIXED_FD2_FIXTURE");
    KM3_CHECK(opened);
    KM3_CHECK(second);
    KM3_CHECK(closed);
    KM3_CHECK(final);
}
int main(int argc, char** argv) {
    const char* now = std::getenv("LD_BIND_NOW");
    if (!now || std::strcmp(now, "1") != 0) {
        if (::setenv("LD_BIND_NOW", "1", 1) == 0) ::execv("/proc/self/exe", argv);
        return 2;
    }
    executable = argv[0];
    ::signal(SIGPIPE, SIG_IGN);
    if (argc == 5 && std::strcmp(argv[1], "--port-owner") == 0)
        return OwnerMain(argv[2], std::stoi(argv[3]), std::stoi(argv[4]));
    if (argc == 2) native_helper = argv[1];
    if (argc == 2 && std::strcmp(argv[1], "--preflight-reject") == 0) {
        FakeLysReset();
        if (TestIdentityPreflight() != 0 || FakeLysCalls() != 0 || FakeUsbOpenCalls() != 0)
            return 1;
        std::puts("PUBLIC USB preflight rejected before SDK/USB open; 0/0 calls"); return 0;
    }
    return km3test::RunAll();
}
