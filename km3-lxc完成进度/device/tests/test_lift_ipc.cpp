#include "ipc_protocol.hpp"
#include "ipc_trust.hpp"
#include "km3/clock.hpp"
#include "km3/lift/ipc.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cstdint>
#include <vector>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
using namespace km3;
using namespace km3::lift;
namespace {
std::atomic<unsigned> checks{0};
std::string ownership;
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
std::array<LysConfig, 2> Configs() {
    std::array<LysConfig, 2> c;
    for (unsigned i = 0; i < 2; ++i) {
        c[i].serial = "TEST-ONLY-ID";
        c[i].device_type = 41;
        c[i].channel = 1 - i;
        c[i].mode = i ? LysMode::Fd : LysMode::Classic;
        c[i].logical = i ? "lift.b" : "lift.a";
        c[i].ownership_directory = ownership;
    }
    return c;
}
IpcGeneration Gen() {
    IpcGeneration g;
    g.boot[0] = 7;
    g.boot[15] = 19;
    g.module = 41;
    g.helper = 51;
    return g;
}
void IpcCase(const std::string& helper, const std::string& root, const std::string& scenario) {
    const auto log = root + "/" + scenario + ".log";
    std::ofstream(log, std::ios::trunc).close();
    IpcTestLaunch test{helper, scenario, log};
    ModuleIpc ipc(Configs(), Gen(), &test);
    CHECK(ipc.OpenOnManager());
    CanFrame frame;
    frame.id = 0x123;
    frame.dlc = 1;
    frame.data[0] = 0x42;
    auto sent = ipc.SendOnOwner(0, frame);
    if (scenario == "normal") {
        CHECK(sent);
        CHECK(ipc.Failure() == ErrorCode::Ok);
        // Both sockets genuinely dispatch into the fake SDK/HAL, concurrently.
        std::thread first([&] {
            for (unsigned n = 0; n < 10; ++n) CHECK(ipc.SendOnOwner(0, frame));
        });
        std::thread second([&] {
            for (unsigned n = 0; n < 10; ++n)
                CHECK(ipc.SendOnOwner(1, CanFrame{0x124, false, false, true, true, 1, {0x43}}));
        });
        first.join();
        second.join();
        CHECK(ipc.Failure() == ErrorCode::Ok);
    } else {
        CHECK(!sent);
        CHECK(ipc.Failure() != ErrorCode::Ok);
        // The same module failure immediately dominates the other channel;
        // there is no fresh-cache publication required on that owner.
        CHECK(!ipc.SendOnOwner(1, frame));
        CHECK(!ipc.ReceiveOnOwner(1));
        CHECK(!ipc.OpenOnManager());  // permanent generation fence, no reopen
    }
    auto close = ipc.CloseOnManager();
    (void)close;
    const auto text = Contents(log);
    if (scenario == "normal") {
        CHECK(text.find("SDK.Transmit ch=1") != std::string::npos);
        CHECK(text.find("SDK.TransmitFD ch=0") != std::string::npos);
    }
    std::printf("ipc %s failure=%d bytes=%zu\n", scenario.c_str(), int(ipc.Failure()), text.size());
}
void CloseBarrier(const std::string& helper, const std::string& root) {
    std::atomic<unsigned> barrier{0};
    IpcTestLaunch test{helper, "normal", root + "/barrier.log", &barrier};
    std::ofstream(test.evidence_path, std::ios::trunc).close();
    ModuleIpc ipc(Configs(), Gen(), &test);
    CHECK(ipc.OpenOnManager());
    std::thread owner([&] {
        CanFrame frame;
        frame.id = 0x123;
        frame.dlc = 1;
        CHECK(!ipc.SendOnOwner(0, frame));
    });
    const auto deadline = MonotonicUs() + 1000000;
    while (barrier.load() != 1 && MonotonicUs() < deadline) std::this_thread::yield();
    CHECK(barrier.load() == 1);
    std::atomic<bool> started{false}, finished{false};
    std::thread manager([&] {
        started.store(true);
        (void)ipc.CloseOnManager();
        finished.store(true);
    });
    while (!started.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(!finished.load());  // actual Close/reap cannot outrun the held owner guard
    barrier.store(2, std::memory_order_release);
    owner.join();
    manager.join();
    CHECK(finished.load());
    CHECK(Contents(test.evidence_path).find("SDK.Transmit") == std::string::npos);
}
void DispatchCase(const std::string& helper, const std::string& root, const std::string& name,
                  void (*mutate)(Packet&), bool reply_expected = false) {
    int pairs[2][2];
    for (auto& p : pairs) CHECK(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, p));
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    for (unsigned i = 0; i < 2; ++i)
        CHECK(!posix_spawn_file_actions_adddup2(&actions, pairs[i][1], 198 + int(i)));
    std::string path = helper, scenario = "normal", log = root + "/dispatch-" + name + ".log";
    std::ofstream(log, std::ios::trunc).close();
    char* args[]{path.data(), const_cast<char*>("--runtime"), scenario.data(), log.data(), nullptr};
    char* env[]{const_cast<char*>("LD_BIND_NOW=1"), nullptr};
    pid_t pid = -1;
    CHECK(!posix_spawn(&pid, path.c_str(), &actions, nullptr, args, env));
    posix_spawn_file_actions_destroy(&actions);
    for (auto& p : pairs) ::close(p[1]);
    Bootstrap bootstrap;
    bootstrap.generation = Gen();
    bootstrap.deadline_us = MonotonicUs() + 2000000;
    std::strcpy(bootstrap.build_identity, kBuildIdentity);
    auto configs = Configs();
    for (unsigned i = 0; i < 2; ++i) bootstrap.configs[i] = ToWireConfig(configs[i]);
    CHECK(::send(pairs[0][0], &bootstrap, sizeof bootstrap, MSG_NOSIGNAL) ==
          ssize_t(sizeof bootstrap));
    Packet packet;
    packet.generation = Gen();
    packet.request_seq = 1;
    packet.deadline_us = MonotonicUs() + 2000000;
    CHECK(::send(pairs[0][0], &packet, sizeof packet, MSG_NOSIGNAL) == ssize_t(sizeof packet));
    CHECK(::recv(pairs[0][0], &packet, sizeof packet, 0) == ssize_t(sizeof packet));
    CHECK(packet.error == 0);
    packet = Packet{};
    packet.generation = Gen();
    packet.op = Op::Send;
    packet.request_seq = 2;
    packet.deadline_us = MonotonicUs() + 1000000;
    packet.frame.id = 0x123;
    packet.frame.dlc = 1;
    mutate(packet);
    CHECK(::send(pairs[0][0], &packet, sizeof packet, MSG_NOSIGNAL) == ssize_t(sizeof packet));
    const auto received = ::recv(pairs[0][0], &packet, sizeof packet, 0);
    if (reply_expected) {
        CHECK(received == ssize_t(sizeof packet));
        CHECK(packet.error == int(ErrorCode::ECommandTimeout));
        CHECK(packet.trace_health.offered == 0);
    } else
        CHECK(received == 0);
    for (auto& p : pairs) ::close(p[0]);
    int status = 0;
    CHECK(::waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status));
    const auto text = Contents(log);
    CHECK(text.find("SDK.Open") != std::string::npos);
    CHECK(text.find("SDK.Transmit") == std::string::npos);
}
void BootstrapCase(const std::string& helper, const std::string& root, const std::string& name,
                   void (*mutate)(Bootstrap&)) {
    int pairs[2][2];
    for (auto& p : pairs) CHECK(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, p));
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(!posix_spawn_file_actions_adddup2(&actions, pairs[i][1], 198 + int(i)));
    }
    std::string path = helper, scenario = "normal", log = root + "/bootstrap-" + name + ".log";
    char* args[]{path.data(), const_cast<char*>("--runtime"), scenario.data(), log.data(), nullptr};
    char* env[]{const_cast<char*>("LC_ALL=C"), const_cast<char*>("LD_BIND_NOW=1"), nullptr};
    std::ofstream(log, std::ios::trunc).close();
    pid_t pid = -1;
    CHECK(!posix_spawn(&pid, path.c_str(), &actions, nullptr, args, env));
    posix_spawn_file_actions_destroy(&actions);
    for (auto& p : pairs) ::close(p[1]);
    Bootstrap b;
    b.generation = Gen();
    b.deadline_us = MonotonicUs() + 2000000;
    std::strcpy(b.build_identity, kBuildIdentity);
    auto configs = Configs();
    for (unsigned i = 0; i < 2; ++i) b.configs[i] = ToWireConfig(configs[i]);
    mutate(b);
    CHECK(::send(pairs[0][0], &b, sizeof b, MSG_NOSIGNAL) == ssize_t(sizeof b));
    int status = 0;
    pid_t waited = 0;
    const auto limit = MonotonicUs() + 1000000;
    while ((waited = ::waitpid(pid, &status, WNOHANG)) == 0 && MonotonicUs() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (waited == 0) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
    }
    CHECK(waited == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 4);
    const auto text = Contents(log);
    CHECK(text.find("BootstrapRejected") != std::string::npos);
    CHECK(text.find("SDK.") == std::string::npos);  // actual fake SDK counter log remains empty
    for (auto& p : pairs) ::close(p[0]);
}

void ShadowCase(const std::string& root, bool symlink) {
    // Exercise the exact production dependency-selection policy without the
    // deliberately separate root-owned ancestor guard (/tmp would fail it).
    const auto release = root + (symlink ? "/shadow-symlink" : "/shadow-regular");
    std::filesystem::remove_all(release);
    std::filesystem::create_directories(release);
    const std::string name = "libusb-1.0.so.0";
    const auto system = detail::ResolveHelperDependency(name, release);
    CHECK(!system.empty());
    CHECK(detail::ValidateTrustedPath(system, false));  // canonical system symlinks stay legal
    CHECK(detail::ResolveHelperDependency("liblyscan.so", release) == release + "/liblyscan.so");
    const auto shadow = release + "/" + name;
    std::filesystem::remove(shadow);
    if (symlink)
        std::filesystem::create_symlink(system, shadow);
    else
        std::filesystem::copy_file(system, shadow);  // real ELF, no loader execution
    if (!symlink) std::filesystem::permissions(shadow, std::filesystem::perms::owner_all |
                                           std::filesystem::perms::group_write,
                                 std::filesystem::perm_options::replace);
    const auto selected = detail::ResolveHelperDependency(name, release);
    std::fprintf(stderr, "shadow %s selected=%s shadow=%s\n", symlink ? "symlink" : "regular",
                 selected.c_str(), shadow.c_str());
    std::filesystem::remove(shadow);
    CHECK(selected.empty());
    CHECK(detail::ResolveHelperDependency(name, release) == system);
}
void PublicationBarrier(const std::string& helper, const std::string& root) {
    std::atomic<unsigned> barrier{0};
    IpcTestLaunch test{helper, "normal", root + "/publication.log", nullptr, &barrier};
    std::ofstream(test.evidence_path, std::ios::trunc).close();
    ModuleIpc ipc(Configs(), Gen(), &test);
    Status opened(ErrorCode::EInternal);
    std::thread manager([&] { opened = ipc.OpenOnManager(); });
    const auto deadline = MonotonicUs() + 3000000;
    while (barrier.load(std::memory_order_acquire) != 1 && MonotonicUs() < deadline)
        std::this_thread::yield();
    CHECK(barrier.load(std::memory_order_acquire) == 1);
    ipc.Withdraw();  // must permanently fence calls starting after this returns
    barrier.store(2, std::memory_order_release);
    manager.join();
    CanFrame classic{0x123, false, false, false, false, 1, {0x42}};
    CanFrame fd{0x124, false, false, true, true, 1, {0x43}};
    const auto first = ipc.SendOnOwner(0, classic);
    const auto second = ipc.SendOnOwner(1, fd);
    const auto rx_first = ipc.ReceiveOnOwner(0);
    const auto rx_second = ipc.ReceiveOnOwner(1);
    const auto closed = ipc.CloseOnManager();
    const auto text = Contents(test.evidence_path);
    std::fprintf(stderr, "publication open=%d send0=%d send1=%d close=%d\n",
                 int(opened.code()), int(first.code()), int(second.code()), int(closed.code()));
    CHECK(opened);
    CHECK(closed);
    CHECK(!first && !second && !rx_first && !rx_second);
    CHECK(text.find("SDK.Transmit") == std::string::npos);
    CHECK(text.find("SDK.Receive") == std::string::npos);
    CHECK(text.find("SDK.Close") != std::string::npos);
    CHECK(!ipc.SendOnOwner(0, classic));
    CHECK(!ipc.SendOnOwner(1, fd));
}
void FirstPacketCase(const std::string& helper, const std::string& root,
                     const std::string& name) {
    int pairs[2][2];
    for (auto& p : pairs) CHECK(!::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, p));
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    for (unsigned i = 0; i < 2; ++i)
        CHECK(!posix_spawn_file_actions_adddup2(&actions, pairs[i][1], 198 + int(i)));
    std::string path = helper, scenario = "normal", log = root + "/" + name + ".log";
    std::ofstream(log, std::ios::trunc).close();
    char* args[]{path.data(), const_cast<char*>("--runtime"), scenario.data(), log.data(), nullptr};
    char* env[]{const_cast<char*>("LD_BIND_NOW=1"), nullptr};
    pid_t pid = -1;
    CHECK(!posix_spawn(&pid, path.c_str(), &actions, nullptr, args, env));
    posix_spawn_file_actions_destroy(&actions);
    for (auto& p : pairs) ::close(p[1]);
    Bootstrap b;
    b.generation = Gen();
    b.deadline_us = MonotonicUs() + 2000000;
    std::strcpy(b.build_identity, kBuildIdentity);
    auto configs = Configs();
    for (unsigned i = 0; i < 2; ++i) b.configs[i] = ToWireConfig(configs[i]);
    CHECK(::send(pairs[0][0], &b, sizeof b, MSG_NOSIGNAL) == ssize_t(sizeof b));
    Packet p;
    p.generation = Gen();
    p.request_seq = 1;
    p.deadline_us = MonotonicUs() + 1000000;
    if (name == "first-magic") ++p.magic;
    else if (name == "first-slot") p.slot = 1;
    else if (name == "first-boot") ++p.generation.boot[15];
    else if (name == "first-module") ++p.generation.module;
    else if (name == "first-helper") ++p.generation.helper;
    else if (name == "first-op") p.op = static_cast<Op>(99);
    else if (name == "first-send") p.op = Op::Send;
    else if (name == "first-seq") p.request_seq = 0;
    else if (name == "first-deadline") p.deadline_us = 0;
    else if (name == "first-expired") p.deadline_us = MonotonicUs() - 1;
    else CHECK(false);
    CHECK(::send(pairs[0][0], &p, sizeof p, MSG_NOSIGNAL) == ssize_t(sizeof p));
    const auto received = ::recv(pairs[0][0], &p, sizeof p, 0);
    for (auto& pair : pairs) ::close(pair[0]);
    int status = 0;
    CHECK(::waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status));
    const auto text = Contents(log);
    std::fprintf(stderr, "%s reply=%zd fake SDK evidence:\n%s", name.c_str(), received, text.c_str());
    CHECK(text.find("SDK.") == std::string::npos);
    if (name == "first-deadline" || name == "first-expired") {
        CHECK(received == ssize_t(sizeof p));
        CHECK(p.error == int(ErrorCode::ECommandTimeout));
    } else CHECK(received == 0);
}

constexpr std::uint32_t NativeCacheFlags() {
#if defined(__aarch64__)
    return 0xa03;
#else
    return 0x303;
#endif
}
std::string LoaderHelpFixture() {
#if defined(__aarch64__)
    const std::string arch = "aarch64-linux-gnu";
#else
    const std::string arch = "x86_64-linux-gnu";
#endif
    return "Usage: fixture [OPTION]... EXECUTABLE-FILE [ARGS-FOR-PROGRAM...]\n"
           "\nShared library search path:\n  (libraries located via /etc/ld.so.cache)\n"
           "  /lib/" + arch + " (system search path)\n  /usr/lib/" + arch +
           " (system search path)\n  /lib (system search path)\n  /usr/lib (system search path)\n"
           "\nSubdirectories of glibc-hwcaps directories, in priority order:\n"
           "  fixture-v2 (supported, searched)\n"
           "\nLegacy HWCAP subdirectories under library search path directories:\n"
           "  fixture-platform (AT_PLATFORM; supported, searched)\n"
           "  tls (supported, searched)\n  fixture-cap\n";
}
void Put32(std::string& bytes, std::size_t at, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) bytes.at(at + i) = char((value >> (8 * i)) & 255);
}
struct CacheEntry { std::string name, path; std::uint32_t flags = NativeCacheFlags();
                    std::uint64_t hwcap = 0; };
std::string CacheFixture(const std::vector<CacheEntry>& entries) {
    std::string bytes(48 + 24 * entries.size(), '\0');
    bytes.replace(0, 20, "glibc-ld.so.cache1.1");
    Put32(bytes, 20, static_cast<std::uint32_t>(entries.size())); bytes[28] = 2;
    const auto begin = bytes.size();
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i]; const auto at = 48 + 24 * i;
        Put32(bytes, at, e.flags);
        Put32(bytes, at + 4, static_cast<std::uint32_t>(bytes.size())); bytes += e.name; bytes += '\0';
        Put32(bytes, at + 8, static_cast<std::uint32_t>(bytes.size())); bytes += e.path; bytes += '\0';
        for (unsigned j = 0; j < 8; ++j) bytes[at + 16 + j] = char((e.hwcap >> (8 * j)) & 255);
    }
    Put32(bytes, 24, static_cast<std::uint32_t>(bytes.size() - begin)); return bytes;
}
void LoaderPolicyCase(const std::string& root, const std::string& which) {
    if (which.rfind("loader-preload-", 0) == 0) {
        CHECK(detail::TrustedEmptyPreload(0, 0, S_IFREG | 0644));
        if (which == "loader-preload-writable") CHECK(!detail::TrustedEmptyPreload(0, 0, S_IFREG | 0664));
        else if (which == "loader-preload-owner") CHECK(!detail::TrustedEmptyPreload(0, 1000, S_IFREG | 0644));
        else if (which == "loader-preload-symlink") CHECK(!detail::TrustedEmptyPreload(0, 0, S_IFLNK | 0777));
        else CHECK(false);
        return;
    }
    const auto release = ownership + "/source-release";
    std::filesystem::remove_all(release);
    std::filesystem::create_directories(release);
    const std::string name = "libusb-1.0.so.0";
    const auto good = detail::ResolveHelperDependency(name, release);
    CHECK(!good.empty()); CHECK(detail::ValidateTrustedPath(good, false));
    const auto bad = ownership + "/alternate-libusb.so";
    std::filesystem::remove(bad);
    std::filesystem::copy_file(good, bad, std::filesystem::copy_options::overwrite_existing);
    std::filesystem::permissions(bad, std::filesystem::perms::owner_all |
                                      std::filesystem::perms::group_write,
                                std::filesystem::perm_options::replace);
    auto cache = CacheFixture({{name, good}}); auto help = LoaderHelpFixture();
    CHECK(!detail::ResolveHelperDependency(name, release, cache, help).empty());
    bool rejected = true;
    if (which == "loader-cache-alternate") cache = CacheFixture({{name, bad}});
    else if (which == "loader-cache-duplicate") cache = CacheFixture({{name, good}, {name, bad}});
    else if (which == "loader-cache-first") cache = CacheFixture({{name, bad}, {name, good}});
    else if (which == "loader-cache-hwcap") cache = CacheFixture({{name, good}, {name, bad, NativeCacheFlags(), 1ULL << 62}});
    else if (which == "loader-cache-alias") cache = CacheFixture({{"libusb-1.00.so.0", bad}});
    else if (which == "loader-cache-alias-duplicate")
        cache = CacheFixture({{name, good}, {"libusb-1.00.so.0", bad}});
    else if (which == "loader-cache-alias-first")
        cache = CacheFixture({{"libusb-1.00.so.0", bad}, {name, good}});
    // The next two are conservative supersets, not claims of loader equality.
    else if (which == "loader-cache-alias-value")
        cache = CacheFixture({{"libusb-8.7.so.6", bad}});
    else if (which == "loader-cache-alias-long")
        cache = CacheFixture({{"libusb-" + std::string(512, '9') + ".0.so.0", bad}});
    else if (which == "loader-cache-alias-foreign") {
        cache = CacheFixture({{name, good}, {"libusb-1.00.so.0", bad,
                             NativeCacheFlags() == 0x303 ? 0xa03u : 0x303u}});
        rejected = false;
    } else if (which == "loader-cache-alias-prefix" || which == "loader-cache-alias-suffix" ||
               which == "loader-cache-alias-boundary" || which == "loader-cache-alias-trusted") {
        const std::string alias = which == "loader-cache-alias-prefix" ? "xlibusb-1.00.so.0" :
                                  which == "loader-cache-alias-suffix" ? "libusb-1.00.so.0x" :
                                  which == "loader-cache-alias-boundary" ? "libusb-1..00.so.0" :
                                  "libusb-1.00.so.0";
        cache = CacheFixture({{alias, which == "loader-cache-alias-trusted" ? good : bad}});
        CHECK(detail::ResolveHelperDependency(alias, release, cache, help).empty());
        rejected = false;  // cache matching never extends the requested NEEDED allowlist
    }
    else if (which == "loader-cache-foreign") {
        cache = CacheFixture({{name, good}, {name, bad, NativeCacheFlags() == 0x303 ? 0xa03u : 0x303u}});
        rejected = false;  // foreign ABI must never redirect native resolution
    } else if (which == "loader-cache-symlink") {
        std::filesystem::remove(bad); std::filesystem::create_symlink(good, bad);
        cache = CacheFixture({{name, bad}}); // writable alias ancestor is unsafe even when canonical target is good
    } else if (which == "loader-cache-dangling") {
        std::filesystem::remove(bad); std::filesystem::create_symlink(ownership + "/missing", bad);
        cache = CacheFixture({{name, bad}});
    } else if (which == "loader-cache-offset") Put32(cache, 52, 0xffffffffu);
    else if (which == "loader-cache-count") Put32(cache, 20, 0xffffffffu);
    else if (which == "loader-cache-truncated") cache.resize(47);
    else if (which == "loader-cache-nul") cache.back() = 'X';
    else if (which == "loader-cache-endian") cache[28] = 3;
    else if (which == "loader-cache-version") cache[19] = '2';
    else if (which == "loader-cache-legacy") cache.replace(0, 20, "ld.so-1.7.0");
    else if (which == "loader-cache-extension") Put32(cache, 32, 0xfffffffcu);
    else if (which == "loader-help-unknown") help = "unknown loader help\n";
    else if (which == "loader-help-missing") help.erase(help.find("Legacy HWCAP"));
    else if (which == "loader-help-root") help.replace(help.find("/lib (system"), 4, "/tmp");
    else if (which == "loader-help-name") help.replace(help.find("fixture-cap"), 11, "../escaping");
    else if (which == "loader-no-modern") {
        const auto first = help.find("Subdirectories of glibc-hwcaps");
        const auto last = help.find("Legacy HWCAP");
        help.replace(first, last - first, "No subdirectories of glibc-hwcaps directories are searched.\n\n");
        rejected = false;
    } else if (which == "loader-hwcap-modern" || which == "loader-hwcap-tls" ||
               which == "loader-hwcap-platform" || which == "loader-hwcap-combo" ||
               which == "loader-hwcap-dangling") {
        const auto component = which == "loader-hwcap-modern" ? "glibc-hwcaps/fixture-v2" :
                               which == "loader-hwcap-platform" ? "fixture-platform" :
                               which == "loader-hwcap-combo" ? "fixture-cap/tls/fixture-platform" : "tls";
        if (which == "loader-hwcap-dangling")
            std::filesystem::create_symlink(ownership + "/missing-hwcap", release + "/tls");
        else {
            const auto dir = release + "/" + component;
            std::filesystem::create_directories(dir);
            std::filesystem::copy_file(good, dir + "/" + name);
        }
    } else CHECK(false);
    const auto actual = detail::ResolveHelperDependency(name, release, cache, help);
    std::fprintf(stderr, "%s good=%s cache-bytes=%zu alternate=%s selected=%s expected_reject=%d\n",
                 which.c_str(), good.c_str(), cache.size(), bad.c_str(), actual.c_str(), int(rejected));
    std::ofstream(root + "/" + which + ".cache", std::ios::binary).write(cache.data(), static_cast<std::streamsize>(cache.size()));
    CHECK(actual.empty() == rejected);
}

}  // namespace
int main(int argc, char** argv) {
    CHECK(argc == 3 || argc == 4);
    std::filesystem::create_directories(argv[2]);
    char owned[] = "/tmp/km3-p3d-ipc-XXXXXX";
    CHECK(::mkdtemp(owned));
    ownership = owned;
    if (argc == 4) {
        const std::string selected = argv[3];
        if (selected.rfind("loader-", 0) == 0) LoaderPolicyCase(argv[2], selected);
        else if (selected == "shadow-regular" || selected == "shadow-symlink")
            ShadowCase(argv[2], selected == "shadow-symlink");
        else if (selected == "publication") PublicationBarrier(argv[1], argv[2]);
        else FirstPacketCase(argv[1], argv[2], selected);
        std::filesystem::remove_all(ownership);
        std::printf("review fixture %s checks=%u passed\n", selected.c_str(), checks.load());
        return 0;
    }
    for (const auto* loader_case : {
        "loader-cache-alternate",
        "loader-cache-duplicate",
        "loader-cache-first",
        "loader-cache-hwcap",
        "loader-cache-foreign",
        "loader-cache-alias",
        "loader-cache-alias-duplicate",
        "loader-cache-alias-first",
        "loader-cache-alias-value",
        "loader-cache-alias-long",
        "loader-cache-alias-foreign",
        "loader-cache-alias-prefix",
        "loader-cache-alias-suffix",
        "loader-cache-alias-boundary",
        "loader-cache-alias-trusted",
        "loader-cache-symlink",
        "loader-cache-dangling",
        "loader-cache-offset",
        "loader-cache-count",
        "loader-cache-truncated",
        "loader-cache-nul",
        "loader-cache-endian",
        "loader-cache-version",
        "loader-cache-legacy",
        "loader-cache-extension",
        "loader-help-unknown",
        "loader-help-missing",
        "loader-help-root",
        "loader-help-name",
        "loader-no-modern",
        "loader-hwcap-modern",
        "loader-hwcap-tls",
        "loader-hwcap-platform",
        "loader-hwcap-combo",
        "loader-hwcap-dangling",
        "loader-preload-writable",
        "loader-preload-owner",
        "loader-preload-symlink"}) LoaderPolicyCase(argv[2], loader_case);
    ShadowCase(argv[2], false);
    ShadowCase(argv[2], true);
    PublicationBarrier(argv[1], argv[2]);
    for (const auto* first : {"first-magic", "first-slot", "first-boot", "first-module",
                             "first-helper", "first-op", "first-send", "first-seq",
                             "first-deadline", "first-expired"})
        FirstPacketCase(argv[1], argv[2], first);
    for (const auto* scenario :
         {"normal", "send-hang", "send-error", "wrong-boot", "wrong-module", "wrong-helper",
          "wrong-seq", "wrong-slot", "wrong-op", "wrong-magic", "wrong-trace"})
        IpcCase(argv[1], argv[2], scenario);
    CloseBarrier(argv[1], argv[2]);
    DispatchCase(argv[1], argv[2], "magic", [](Packet& p) { ++p.magic; });
    DispatchCase(argv[1], argv[2], "op", [](Packet& p) { p.op = static_cast<Op>(99); });
    DispatchCase(argv[1], argv[2], "slot", [](Packet& p) { p.slot = 1; });
    DispatchCase(argv[1], argv[2], "seq", [](Packet& p) { p.request_seq = 1; });
    DispatchCase(argv[1], argv[2], "boot", [](Packet& p) { ++p.generation.boot[15]; });
    DispatchCase(argv[1], argv[2], "module", [](Packet& p) { ++p.generation.module; });
    DispatchCase(argv[1], argv[2], "helper", [](Packet& p) { ++p.generation.helper; });
    DispatchCase(
        argv[1], argv[2], "expired", [](Packet& p) { p.deadline_us = MonotonicUs() - 1; }, true);
    BootstrapCase(argv[1], argv[2], "build", [](Bootstrap& b) {
        b.build_identity[0] = b.build_identity[0] == 'a' ? 'b' : 'a';
    });
    BootstrapCase(argv[1], argv[2], "boot", [](Bootstrap& b) { b.generation.boot = {}; });
    BootstrapCase(argv[1], argv[2], "expired",
                  [](Bootstrap& b) { b.deadline_us = MonotonicUs() - 1; });
    BootstrapCase(argv[1], argv[2], "config", [](Bootstrap& b) { b.configs[0].channel = 0; });
    CHECK(detail::ValidateTrustedPath("/usr/bin/true", false));
    CHECK(!detail::ValidateTrustedPath("/tmp", true));
    CHECK(detail::ValidateHelperElf("/usr/bin/true", "/usr/bin"));
    CHECK(!detail::ValidateTrustedPath(argv[1], false));
    CHECK(!detail::ResolveProductionHelper());  // test binary is not trusted deployed rt-controller
    const auto production_helper =
        (std::filesystem::path(argv[1]).parent_path() / "km3-lift-runtime-helper").string();
    CHECK(detail::CheckElfPolicy(production_helper));
    auto untrusted_elf = Contents(production_helper);
    const auto origin = untrusted_elf.find("$ORIGIN");
    CHECK(origin != std::string::npos);
    untrusted_elf.replace(origin, 7, "/tmp/xx");
    const std::string changed = std::string(argv[2]) + "/untrusted-runpath.elf";
    {
        std::ofstream out(changed, std::ios::binary);
        out.write(untrusted_elf.data(), static_cast<std::streamsize>(untrusted_elf.size()));
    }
    CHECK(!detail::CheckElfPolicy(changed));
    CHECK(std::strlen(kBuildIdentity) == 64);
    std::filesystem::remove_all(ownership);
    std::printf("lift IPC checks=%u passed build=%s\n", checks.load(), kBuildIdentity);
}
