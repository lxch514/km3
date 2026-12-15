// Test-only executable. Must never be packaged or deployed as km3-core.
#ifndef KM3_CORE_FIXTURE_TARGET
#error "core_fixture_main.cpp requires the explicit test-only target definition"
#endif
#include "km3/core/runtime.hpp"
#include <atomic>
#include <array>
#include <cerrno>
#include <sodium.h>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <nlohmann/json.hpp>
#include <sys/stat.h>
#include <unistd.h>
namespace {
std::atomic<bool> g_running{true};
void Signal(int) {
    g_running.store(false);
}
km3::Result<km3::core::TrustedKeys> FixtureKeys(const std::string& path) {
    using namespace km3;
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() ||
        st.st_size < 0 || st.st_size > 1024 * 1024 || (st.st_mode & 077) != 0) {
        ::close(fd);
        return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    }
    std::string text;
    char buffer[4096];
    while (true) {
        const auto size = ::read(fd, buffer, sizeof(buffer));
        if (size < 0) {
            ::close(fd);
            return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
        }
        if (!size)
            break;
        text.append(buffer, static_cast<size_t>(size));
    }
    ::close(fd);
    if (!protocol::IsStrictJson(text))
        return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    try {
        const auto root = nlohmann::json::parse(text);
        if (!root.is_object() || root.size() != 2 || root.at("version") != 1 ||
            !root.at("keys").is_array())
            return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
        core::TrustedKeys keys;
        for (const auto& entry : root.at("keys")) {
            if (!entry.is_object() || entry.size() != 2 || !entry.at("key_id").is_string() ||
                !entry.at("spki_der_base64").is_string())
                return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
            const auto id = entry.at("key_id").get<std::string>();
            const auto der = security::DecodeBase64(entry.at("spki_der_base64").get<std::string>());
            if (!der)
                return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
            const auto fingerprint = security::P256KeyId(der.value());
            if (!fingerprint || fingerprint.value() != id || !keys.emplace(id, der.value()).second)
                return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
        }
        return Result<core::TrustedKeys>::Ok(std::move(keys));
    } catch (const nlohmann::json::exception&) {
        return Result<core::TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    }
}
// This explicit test-only target uses user-owned synthetic keys. Production RunCore has no
// CLI/config/network route to this injection and always calls the strict root-path loader.
km3::Result<km3::core::DeviceKey> FixtureDeviceKey(const std::string& path) {
    using namespace km3;
    using core::DeviceKey;
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return Result<DeviceKey>::Err(ErrorCode::EInvalidConfig);
    struct Buffers {
        std::array<uint8_t, crypto_sign_SECRETKEYBYTES + 1> raw{}, expanded{};
        ~Buffers() {
            sodium_memzero(raw.data(), raw.size());
            sodium_memzero(expanded.data(), expanded.size());
        }
    } bytes;
    struct stat st {};
    bool valid = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::geteuid() &&
                 st.st_nlink == 1 && st.st_size == crypto_sign_SECRETKEYBYTES && (st.st_mode & 077) == 0;
    size_t count = 0;
    while (valid && count < bytes.raw.size()) {
        const auto n = ::read(fd, bytes.raw.data() + count, bytes.raw.size() - count);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { valid = false; break; }
        if (!n) break;
        count += static_cast<size_t>(n);
    }
    ::close(fd);
    std::array<uint8_t, crypto_sign_PUBLICKEYBYTES> pub{};
    if (!valid || count != crypto_sign_SECRETKEYBYTES || sodium_init() < 0 ||
        crypto_sign_seed_keypair(pub.data(), bytes.expanded.data(), bytes.raw.data()) != 0 ||
        sodium_memcmp(bytes.raw.data(), bytes.expanded.data(), crypto_sign_SECRETKEYBYTES) != 0)
        return Result<DeviceKey>::Err(ErrorCode::EInvalidConfig);
    return Result<DeviceKey>::Ok(DeviceKey(std::vector<uint8_t>(bytes.raw.begin(),
                                         bytes.raw.begin() + crypto_sign_SECRETKEYBYTES)));
}
}  // namespace
int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string config;
    bool initialize = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc && config.empty())
            config = argv[++i];
        else if (arg == "--initialize-security-state")
            initialize = true;
        else
            return 2;
    }
    if (config.empty())
        return 2;
    const auto loaded = km3::LoadConfigFile(config);
    if (!loaded || !km3::ValidateRuntimeConfig(loaded.value()))
        return 2;
    if (initialize)
        return km3::core::AtomicFileStore::Initialize(loaded.value().replay_state_file).ok() ? 0
                                                                                             : 1;
    auto keys = FixtureKeys(loaded.value().authorized_users_file);
    if (!keys)
        return 2;
    std::signal(SIGINT, Signal);
    std::signal(SIGTERM, Signal);
    std::printf("km3-core-fixture: HOST MOCK TEST ONLY; injected offline TrustedKeys\n");
    km3::core::RuntimeHooks hooks;
    hooks.load_fixture_device_key = FixtureDeviceKey;
    return km3::core::RunCoreWithTrustedKeys(loaded.value(), g_running, std::move(keys.value()), hooks);
}
