#pragma once
#include "km3/server/storage.hpp"
#include <cstdint>
#include <optional>
#include <functional>
#include <memory>
#include <cstddef>
#include <string>
namespace km3::server {
std::int64_t WallTimeMs();
std::int64_t MonotonicTimeMs();
std::string Timestamp(std::int64_t wall_ms);
std::optional<std::int64_t> ParseTimestampMs(const std::string& text);
std::string RandomUuidV4();
std::string RandomToken();
std::string TokenHash(const std::string& token);
std::string HashPassword(const std::string& password);
bool VerifyPassword(const std::string& password, const std::string& encoded);
std::optional<std::string> BearerToken(const std::string& authorization);
// Nonblocking, monotonic admission shared by login and unauthenticated device HELLO.
// Only authentication consumes these slots: STOP and health never acquire a lease.
class AuthAdmission {
    struct State;
public:
    using Clock = std::function<std::int64_t()>;
    class Lease {
    public:
        Lease() = default;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&&) noexcept;
        Lease& operator=(Lease&&) noexcept;
        ~Lease();
        explicit operator bool() const { return bool(state_); }
        void Finish(bool success);
    private:
        friend class AuthAdmission;
        Lease(std::shared_ptr<State> state, std::string username);
        void Release(std::optional<bool> success);
        std::shared_ptr<State> state_;
        std::string username_;
    };
    explicit AuthAdmission(int rate_limit_per_min, Clock clock = MonotonicTimeMs,
                           std::size_t max_usernames = 4096);
    Lease Login(const std::string& username);
    Lease Hello();
    std::size_t UsernameCount() const;
private:
    Lease Acquire(const std::string& username);
    std::shared_ptr<State> state_;
};
// Public synthetic hash with the same Argon2id parameters as HashPassword; not a credential.
const std::string& DummyPasswordHash();
class AuthService {
public:
    using PasswordVerifier = std::function<bool(const std::string&, const std::string&)>;
    explicit AuthService(Store& store, int rate_limit_per_min = 120,
                         AuthAdmission::Clock clock = MonotonicTimeMs,
                         PasswordVerifier verifier = VerifyPassword)
        : store_(store), admission_(rate_limit_per_min, std::move(clock)),
          verifier_(std::move(verifier)) {}
    std::optional<SessionRecord> Authenticate(const std::string& authorization);
    std::optional<std::string> Login(const std::string& username, const std::string& password,
                                     std::int64_t ttl_ms, const std::string& client_ip,
                                     bool* rate_limited = nullptr);
    AuthAdmission::Lease AdmitHello() { return admission_.Hello(); }
    bool Logout(const std::string& authorization);

private:
    Store& store_;
    AuthAdmission admission_;
    PasswordVerifier verifier_;
};
}  // namespace km3::server
