#include "km3/clock.hpp"
#include "km3/lift/runtime.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
thread_local bool endpoint_guard = false;
std::atomic<unsigned> forbidden_endpoint_calls{0};
namespace {
void ObserveEndpointCall() {
    if (endpoint_guard)
        forbidden_endpoint_calls.fetch_add(1);
}
}  // namespace
extern "C" {
int __real_poll(pollfd*, nfds_t, int);
int __wrap_poll(pollfd* p, nfds_t n, int t) {
    ObserveEndpointCall();
    return __real_poll(p, n, t);
}
ssize_t __real_send(int, const void*, size_t, int);
ssize_t __wrap_send(int f, const void* p, size_t n, int flags) {
    ObserveEndpointCall();
    return __real_send(f, p, n, flags);
}
ssize_t __real_recv(int, void*, size_t, int);
ssize_t __wrap_recv(int f, void* p, size_t n, int flags) {
    ObserveEndpointCall();
    return __real_recv(f, p, n, flags);
}
int __real_pthread_mutex_lock(pthread_mutex_t*);
int __wrap_pthread_mutex_lock(pthread_mutex_t* m) {
    ObserveEndpointCall();
    return __real_pthread_mutex_lock(m);
}
int __real_nanosleep(const timespec*, timespec*);
int __wrap_nanosleep(const timespec* a, timespec* b) {
    ObserveEndpointCall();
    return __real_nanosleep(a, b);
}
pid_t __real_waitpid(pid_t, int*, int);
pid_t __wrap_waitpid(pid_t p, int* s, int o) {
    ObserveEndpointCall();
    return __real_waitpid(p, s, o);
}
ssize_t __real_readlink(const char*, char*, size_t);
ssize_t __wrap_readlink(const char* a, char* b, size_t n) {
    ObserveEndpointCall();
    return __real_readlink(a, b, n);
}
int __real_open(const char*, int, ...);
int __wrap_open(const char* p, int flags, ...) {
    ObserveEndpointCall();
    mode_t m = 0;
    if (flags & O_CREAT) {
        va_list a;
        va_start(a, flags);
        m = va_arg(a, mode_t);
        va_end(a);
    }
    return __real_open(p, flags, m);
}
}
std::filesystem::path RealWeaklyCanonical(const std::filesystem::path&, std::error_code&) asm(
    "__real__ZNSt10filesystem16weakly_canonicalERKNS_7__cxx114pathERSt10error_code");
std::filesystem::path WrapWeaklyCanonical(const std::filesystem::path&, std::error_code&) asm(
    "__wrap__ZNSt10filesystem16weakly_canonicalERKNS_7__cxx114pathERSt10error_code");
std::filesystem::path WrapWeaklyCanonical(const std::filesystem::path& p, std::error_code& error) {
    ObserveEndpointCall();
    return RealWeaklyCanonical(p, error);
}
using namespace km3;
using namespace km3::lift;
namespace {
unsigned checks = 0;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(x)) {                                                                                \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                   \
            std::abort();                                                                          \
        }                                                                                          \
    } while (false)
std::string Contents(const std::string& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
}
template <class F>
bool Until(F predicate, std::uint64_t budget = 3000000) {
    const auto end = MonotonicUs() + budget;
    while (!predicate() && MonotonicUs() < end) std::this_thread::yield();
    return predicate();
}
void MixedInventoryConstruction(const std::string& helper, const std::string& root) {
    auto loaded =
        LoadConfigFile(std::string(KM3_REPO_ROOT) + "/device/config/examples/lift-runtime.json");
    CHECK(loaded);
    auto config = loaded.value();
    char directory[] = "/tmp/km3-p3d-mixed-XXXXXX";
    CHECK(::mkdtemp(directory));
    const std::string target = std::string(directory) + "/real",
                      alias = std::string(directory) + "/alias";
    std::ofstream(target).put('x');
    std::filesystem::create_symlink(target, alias);
    BusEndpoint serial;
    serial.logical = "unused.serial.1";
    serial.device = target;
    serial.protocol = "modbus";
    serial.baudrate = serial.serial.baudrate;
    config.rs485.push_back(serial);
    serial.logical = "unused.serial.2";
    serial.device = alias;
    config.rs485.push_back(serial);
    CHECK(ValidateDriverConfig(config).code() ==
          ErrorCode::EConfigConflict);  // original canonical guard
    IpcTestLaunch test{helper, "normal", root + "/mixed.log"};
    std::filesystem::remove(test.evidence_path);
    const auto before = forbidden_endpoint_calls.load();
    endpoint_guard = true;
    auto runtime = ProductionLiftRuntime::CreateForTesting(config, driver::BootId{{1}}, test);
    endpoint_guard = false;
    CHECK(forbidden_endpoint_calls.load() ==
          before);  // old bridge synchronously canonicalizes both absolute paths
    CHECK(runtime);
    auto endpoint = runtime.value()->CreateCan(config.usb_can[1]);
    CHECK(endpoint);
    auto* delegated = dynamic_cast<IDelegatedLiftEndpoint*>(endpoint.value().get());
    CHECK(delegated);
    (void)endpoint.value()->Open();
    CHECK(Until([&] { return delegated->Readiness().cleanup_complete; }));
    CHECK(delegated->Readiness().error == ErrorCode::EConfigConflict);
    CHECK(!endpoint.value()->IsOpen());
    CHECK(!std::filesystem::exists(test.evidence_path));
    runtime.value()->ShutdownOnManagement();
    std::filesystem::remove_all(directory);
}
void NoIntentAndUnused(const std::string& helper, const std::string& root) {
    auto loaded =
        LoadConfigFile(std::string(KM3_REPO_ROOT) + "/device/config/examples/lift-runtime.json");
    CHECK(loaded);
    auto config = loaded.value();
    config.instances.resize(1);
    config.usb_can[0].lys.powered_joint_ids.clear();
    config.usb_can[0].lys.powered_joint_ids_present = false;
    char ownership[] = "/tmp/km3-p3d-unused-XXXXXX";
    CHECK(::mkdtemp(ownership));
    for (auto& endpoint : config.usb_can) {
        endpoint.lys.serial = "TEST-ONLY-ID";
        endpoint.lys.ownership_directory = ownership;
    }
    const auto log = root + "/unused.log";
    std::filesystem::remove(log);
    IpcTestLaunch test{helper, "normal", log};
    auto runtime = ProductionLiftRuntime::CreateForTesting(config, driver::BootId{{1}}, test);
    CHECK(runtime);
    CHECK(runtime.value()->Configuration().modules.size() == 1);
    CHECK(!runtime.value()->Configuration().modules[0].channels[0].used);
    auto a = runtime.value()->CreateCan(config.usb_can[1]);
    CHECK(a);
    CHECK(!runtime.value()->CreateCan(config.usb_can[0]));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!std::filesystem::exists(log));
    CHECK(a.value()->Open());
    CHECK(Until([&] { return a.value()->IsOpen(); }));
    (void)a.value()->Close();
    runtime.value()->ShutdownOnManagement();
    const auto text = Contents(log);
    CHECK(text.find("SDK.Init ch=0 fdEn=1") != std::string::npos);
    CHECK(text.find("SDK.Init ch=1 fdEn=0") != std::string::npos);
    CHECK(text.find("SDK.TransmitFD") == std::string::npos);
    std::filesystem::remove_all(ownership);
}
void Case(const std::string& helper, const std::string& root, const std::string& scenario) {
    auto loaded =
        LoadConfigFile(std::string(KM3_REPO_ROOT) + "/device/config/examples/lift-runtime.json");
    CHECK(loaded);
    auto config = loaded.value();
    char ownership[] = "/tmp/km3-p3d-factory-XXXXXX";
    CHECK(::mkdtemp(ownership) != nullptr);
    for (auto& endpoint : config.usb_can) {
        endpoint.lys.serial = "TEST-ONLY-ID";
        endpoint.lys.ownership_directory = ownership;
    }
    driver::BootId boot{};
    boot.bytes[0] = 11;
    boot.bytes[15] = 23;
    const auto log = root + "/" + scenario + ".log";
    std::ofstream(log, std::ios::trunc).close();
    IpcTestLaunch test{helper, scenario, log};
    const auto before = MonotonicUs();
    auto built = ProductionLiftRuntime::CreateForTesting(config, boot, test);
    const auto elapsed_build = MonotonicUs() - before;
    CHECK(built);
    CHECK(elapsed_build < 50000);
    auto& runtime = *built.value();
    CHECK(runtime.Configuration().modules.size() == 1);
    auto a = runtime.CreateCan(config.usb_can[1]);
    auto b = runtime.CreateCan(config.usb_can[0]);
    CHECK(a && b);
    CHECK(!runtime.CreateCan(config.usb_can[0]));
    auto* ad = dynamic_cast<IDelegatedLiftEndpoint*>(a.value().get());
    auto* bd = dynamic_cast<IDelegatedLiftEndpoint*>(b.value().get());
    CHECK(ad && bd);
    CHECK(ad->Ownership() == ReceiveOwnership::Delegated);
    auto binding = ad->BorrowBinding(1);
    CHECK(binding);
    CHECK(!ad->BorrowBinding(2));
    CHECK(binding.value()->Generation().boot[0] == 11 &&
          binding.value()->Generation().boot[15] == 23);
    CHECK(binding.value()->Instance() == 1);
    CHECK(runtime.Configuration().instances[0].pmmp.mm_per_motor_rev == 8);
    CHECK(runtime.Configuration().instances[0].speed_mm_s == 2);
    CHECK(!binding.value()->Ready());
    driver::DriverSnapshot initial_sample;
    CHECK(binding.value()->ReadSnapshot(1, initial_sample));
    CHECK(initial_sample.validity == driver::Validity::Missing && initial_sample.sample_seq == 0);
    CHECK(binding.value()->PollResult().code() == ErrorCode::ENotFound);
    CHECK(!ad->Readiness().owner_ready && !bd->Readiness().owner_ready);
    const auto open_start = MonotonicUs();
    endpoint_guard = true;
    CHECK(a.value()->Open());
    CHECK(b.value()->Open());
    endpoint_guard = false;
    const auto elapsed_open = MonotonicUs() - open_start;
    CHECK(elapsed_open < 10000);
    CHECK(Until([&] { return Contents(log).find("SDK.Open") != std::string::npos; }));
    if (scenario == "open-hang") {
        // The helper's injected SDK Open never returns; its potential duration
        // exceeds the 5 s boundary budget. Parent retains original 2 s IPC limit.
        CHECK(Until([&] { return ad->Readiness().cleanup_complete; }));
        CHECK(!a.value()->IsOpen() && !b.value()->IsOpen());
        CHECK(ad->Readiness().error != ErrorCode::Ok && bd->Readiness().error != ErrorCode::Ok);
    } else {
        CHECK(Until([&] { return a.value()->IsOpen() && b.value()->IsOpen(); }));
        CHECK(ad->Readiness().physical_open_count == 2);
        if (scenario == "helper-death") {
            const auto live_log = Contents(log);
            const auto position = live_log.find(" pid=");
            CHECK(position != std::string::npos);
            const auto child = static_cast<pid_t>(std::stol(live_log.substr(position + 5)));
            CHECK(child > 0);
            CHECK(::kill(child, SIGKILL) == 0);
            CHECK(Until([&] { return ad->Readiness().cleanup_complete; }));
            CHECK(!a.value()->IsOpen() && !b.value()->IsOpen());
            CHECK(ad->Readiness().error != ErrorCode::Ok && bd->Readiness().error != ErrorCode::Ok);
        }
    }
    std::uint64_t max_cache_us = 0;
    for (unsigned n = 0; n < 10000; ++n) {
        const auto start = MonotonicUs();
        endpoint_guard = true;
        (void)a.value()->IsOpen();
        (void)ad->Readiness();
        (void)a.value()->Stats();
        (void)a.value()->StatusOf();
        endpoint_guard = false;
        max_cache_us = std::max(max_cache_us, MonotonicUs() - start);
    }
    CHECK(max_cache_us < 10000);
    const auto close_start = MonotonicUs();
    endpoint_guard = true;
    auto close = a.value()->Close();
    endpoint_guard = false;
    const auto elapsed_close = MonotonicUs() - close_start;
    CHECK(elapsed_close < 10000);
    CHECK(close || close.code() == ErrorCode::EDeviceBusy);
    CHECK(!a.value()->IsOpen() && !b.value()->IsOpen());
    CHECK(Until([&] { return ad->Readiness().cleanup_complete; }));
    CHECK(a.value()->Close());
    CHECK(!a.value()->Open());
    CHECK(!b.value()->Open());
    runtime.ShutdownOnManagement();
    std::filesystem::remove_all(ownership);
    const auto text = Contents(log);
    CHECK(text.find("SDK.TransmitFD") == std::string::npos);
    CHECK(
        text.find("LD_BIND_NOW=1 LD_PRELOAD=absent LD_LIBRARY_PATH=absent KM3_LIFT_FAKE=absent") !=
        std::string::npos);
    if (scenario != "open-hang") {
        CHECK(text.find("SDK.Init ch=1 fdEn=0 nominal=20971782 data=8388609") != std::string::npos);
        CHECK(text.find("SDK.Init ch=0 fdEn=1 nominal=20971782 data=8388609") != std::string::npos);
    }
    std::printf("factory %s construct_us=%llu open_us=%llu close_us=%llu max_cache_us=%llu\n",
                scenario.c_str(), (unsigned long long)elapsed_build,
                (unsigned long long)elapsed_open, (unsigned long long)elapsed_close,
                (unsigned long long)max_cache_us);
}
}  // namespace
int main(int argc, char** argv) {
    CHECK(argc == 3);
    std::filesystem::create_directories(argv[2]);
    ::setenv("LD_PRELOAD", "/untrusted/fake-sdk.so", 1);
    ::setenv("LD_LIBRARY_PATH", "/untrusted", 1);
    ::setenv("KM3_LIFT_FAKE", "yes", 1);
    MixedInventoryConstruction(argv[1], argv[2]);
    NoIntentAndUnused(argv[1], argv[2]);
    for (const auto* scenario : {"normal", "open-hang", "close-hang", "helper-death"})
        Case(argv[1], argv[2], scenario);
    // Physical production entry ignores arbitrary helper/fake environment.
    auto physical =
        LoadConfigFile(std::string(KM3_REPO_ROOT) + "/device/config/examples/lift-runtime.json");
    CHECK(physical);
    ::setenv("KM3_LIFT_HELPER", argv[1], 1);
    auto production = ProductionLiftRuntime::Create(physical.value(), driver::BootId{{1}});
    CHECK(production);
    auto endpoint = production.value()->CreateCan(physical.value().usb_can[1]);
    CHECK(endpoint);
    auto* delegated = dynamic_cast<IDelegatedLiftEndpoint*>(endpoint.value().get());
    CHECK(delegated);
    CHECK(endpoint.value()->Open());
    CHECK(Until([&] { return delegated->Readiness().cleanup_complete; }));
    CHECK(delegated->Readiness().error == ErrorCode::EPermission);
    CHECK(!endpoint.value()->IsOpen());
    production.value()->ShutdownOnManagement();
    auto empty = ProductionLiftRuntime::Create(DeviceConfig{}, driver::BootId{{1}});
    CHECK(empty);
    CHECK(empty.value()->Configuration().modules.empty());
    std::puts(
        "factory native owners attached; no feedback remains Missing; SDK TX only observations (no FD)");
    CHECK(forbidden_endpoint_calls.load() == 0);
    std::printf("lift factory checks=%u passed forbidden_endpoint_calls=%u\n", checks,
                forbidden_endpoint_calls.load());
}
