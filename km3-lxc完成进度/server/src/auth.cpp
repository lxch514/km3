#include "km3/server/auth.hpp"
#include "km3/security.hpp"
#include <array>
#include <algorithm>
#include <map>
#include <mutex>
#include <utility>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <limits>
#include <sodium.h>
#include <stdexcept>

namespace km3::server {
namespace {
void Sodium() {
    if (sodium_init() < 0)
        throw std::runtime_error("crypto initialization failed");
}
}  // namespace
std::int64_t WallTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}
std::int64_t MonotonicTimeMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
std::string Timestamp(std::int64_t ms) {
    const auto seconds = static_cast<std::time_t>(ms / 1000);
    std::tm utc{};
    gmtime_r(&seconds, &utc);
    char out[40];
    std::strftime(out, sizeof(out), "%Y-%m-%dT%H:%M:%S", &utc);
    char fraction[12];
    std::snprintf(fraction, sizeof(fraction), ".%03dZ", int(ms % 1000));
    return std::string(out) + fraction;
}
std::optional<std::int64_t> ParseTimestampMs(const std::string& text) {
    if (!security::IsValidTimestamp(text))
        return std::nullopt;
    std::tm utc{};
    utc.tm_year = std::stoi(text.substr(0, 4)) - 1900;
    utc.tm_mon = std::stoi(text.substr(5, 2)) - 1;
    utc.tm_mday = std::stoi(text.substr(8, 2));
    utc.tm_hour = std::stoi(text.substr(11, 2));
    utc.tm_min = std::stoi(text.substr(14, 2));
    utc.tm_sec = std::stoi(text.substr(17, 2));
    std::size_t pos = 19;
    int fraction = 0;
    if (text[pos] == '.') {
        ++pos;
        int scale = 100;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            fraction += (text[pos++] - '0') * scale;
            scale /= 10;
        }
    }
    int offset = 0;
    if (text[pos] == '+' || text[pos] == '-') {
        const int sign = text[pos] == '+' ? 1 : -1;
        offset = sign *
                 (std::stoi(text.substr(pos + 1, 2)) * 60 + std::stoi(text.substr(pos + 4, 2))) *
                 60;
    }
    return (static_cast<std::int64_t>(timegm(&utc)) - offset) * 1000 + fraction;
}
std::string RandomToken() {
    Sodium();
    std::array<unsigned char, 32> bytes{};
    randombytes_buf(bytes.data(), bytes.size());
    std::array<char, 65> hex{};
    sodium_bin2hex(hex.data(), hex.size(), bytes.data(), bytes.size());
    return hex.data();
}
std::string RandomUuidV4() {
    Sodium();
    std::array<unsigned char, 16> bytes{};
    randombytes_buf(bytes.data(), bytes.size());
    bytes[6] = (bytes[6] & 15) | 0x40;
    bytes[8] = (bytes[8] & 63) | 0x80;
    char hex[33];
    sodium_bin2hex(hex, sizeof(hex), bytes.data(), bytes.size());
    std::string s(hex);
    return s.substr(0, 8) + "-" + s.substr(8, 4) + "-" + s.substr(12, 4) + "-" + s.substr(16, 4) +
           "-" + s.substr(20);
}
std::string TokenHash(const std::string& token) {
    Sodium();
    unsigned char digest[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(digest, reinterpret_cast<const unsigned char*>(token.data()), token.size());
    char hex[65];
    sodium_bin2hex(hex, sizeof(hex), digest, sizeof(digest));
    return hex;
}
std::string HashPassword(const std::string& password) {
    Sodium();
    char encoded[crypto_pwhash_STRBYTES];
    if (password.empty() || password.size() > 1024)
        throw std::invalid_argument("invalid password length");
    if (crypto_pwhash_str_alg(
            encoded, password.data(), password.size(), crypto_pwhash_OPSLIMIT_INTERACTIVE,
            crypto_pwhash_MEMLIMIT_INTERACTIVE, crypto_pwhash_ALG_ARGON2ID13) != 0)
        throw std::runtime_error("password hashing failed");
    return encoded;
}
bool VerifyPassword(const std::string& password, const std::string& encoded) {
    Sodium();
    return password.size() <= 1024 && encoded.rfind("$argon2id$", 0) == 0 &&
           crypto_pwhash_str_verify(encoded.c_str(), password.data(), password.size()) == 0;
}
std::optional<std::string> BearerToken(const std::string& authorization) {
    if (authorization.size() != 71 || authorization.compare(0, 7, "Bearer ") != 0)
        return std::nullopt;
    const auto token = authorization.substr(7);
    if (token.find_first_not_of("0123456789abcdef") != std::string::npos)
        return std::nullopt;
    return token;
}
struct AuthAdmission::State {
    struct User {
        std::int64_t last = 0, retry_at = 0;
        unsigned failures = 0;
        bool active = false;
    };
    std::mutex mutex;
    Clock clock;
    std::map<std::string, User> users;
    std::size_t max_users;
    int rate;
    double tokens;
    std::int64_t last, refill_at;
    bool active = false;
    State(int r, Clock c, std::size_t maximum)
        : clock(std::move(c)), max_users(maximum), rate(r), tokens(r), last(clock()), refill_at(last) {}
    std::int64_t Now() { return last = std::max(last, clock()); }
};
AuthAdmission::AuthAdmission(int rate, Clock clock, std::size_t max_users) {
    if (rate < 1 || max_users == 0 || !clock)
        throw std::invalid_argument("invalid authentication admission budget");
    state_ = std::make_shared<State>(rate, std::move(clock), max_users);
}
AuthAdmission::Lease::Lease(std::shared_ptr<State> state, std::string username)
    : state_(std::move(state)), username_(std::move(username)) {}
AuthAdmission::Lease::Lease(Lease&& other) noexcept
    : state_(std::move(other.state_)), username_(std::move(other.username_)) {}
AuthAdmission::Lease& AuthAdmission::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        Release(std::nullopt);
        state_ = std::move(other.state_);
        username_ = std::move(other.username_);
    }
    return *this;
}
AuthAdmission::Lease::~Lease() { Release(std::nullopt); }
void AuthAdmission::Lease::Finish(bool success) { Release(success); }
void AuthAdmission::Lease::Release(std::optional<bool> success) {
    if (!state_)
        return;
    auto state = std::move(state_);
    std::lock_guard<std::mutex> guard(state->mutex);
    state->active = false;
    if (username_.empty())
        return;
    auto& user = state->users.at(username_);
    user.active = false;
    user.last = state->Now();
    if (success.has_value()) {
        if (*success) {
            user.failures = 0;
            user.retry_at = 0;
        } else {
            user.failures = std::min(user.failures + 1, 7u);
            user.retry_at = user.last + std::min<std::int64_t>(60000, 1000LL << (user.failures - 1));
        }
    }
}
AuthAdmission::Lease AuthAdmission::Acquire(const std::string& username) {
    if (username.size() > 128)
        return {};
    std::lock_guard<std::mutex> guard(state_->mutex);
    const auto previous = state_->refill_at;
    const auto now = state_->Now();
    state_->refill_at = now;
    state_->tokens = std::min(double(state_->rate),
        state_->tokens + double(now - previous) * double(state_->rate) / 60000.0);
    // Bounded table: never evict a live/backoff account to admit an attacker name.
    for (auto it = state_->users.begin(); it != state_->users.end();) {
        if (!it->second.active && now - it->second.last >= 900000)
            it = state_->users.erase(it);
        else
            ++it;
    }
    if (state_->active || state_->tokens < 1.0)
        return {};
    if (!username.empty()) {
        auto it = state_->users.find(username);
        if (it == state_->users.end()) {
            if (state_->users.size() >= state_->max_users)
                return {};
            it = state_->users.emplace(username, State::User{}).first;
        }
        if (it->second.active || now < it->second.retry_at)
            return {};
        it->second.last = now;
    }
    // Allocate the lease key before marking the slot occupied.
    Lease lease(state_, username);
    if (!username.empty())
        state_->users.at(username).active = true;
    state_->tokens -= 1.0;
    state_->active = true;
    return lease;
}
AuthAdmission::Lease AuthAdmission::Login(const std::string& username) {
    return username.empty() ? Lease{} : Acquire(username);
}
AuthAdmission::Lease AuthAdmission::Hello() { return Acquire(""); }
std::size_t AuthAdmission::UsernameCount() const {
    std::lock_guard<std::mutex> guard(state_->mutex);
    return state_->users.size();
}
const std::string& DummyPasswordHash() {
    static const std::string hash =
        "$argon2id$v=19$m=65536,t=2,p=1$TH1tDm0SDNdOSXPTTOtGHw$"
        "tYm45iuuVu5QELXPVpcWI9YqRKBmw2nXb6FQTL2zbkE";
    return hash;
}
std::optional<SessionRecord> AuthService::Authenticate(const std::string& authorization) {
    auto token = BearerToken(authorization);
    if (!token)
        return std::nullopt;
    return store_.FindSession(TokenHash(*token), WallTimeMs());
}
std::optional<std::string> AuthService::Login(const std::string& username,
                                              const std::string& password, std::int64_t ttl_ms,
                                              const std::string& client_ip, bool* rate_limited) {
    auto admission = admission_.Login(username);
    if (rate_limited)
        *rate_limited = !admission;
    if (!admission)
        return std::nullopt;
    auto user = store_.FindUser(username);
    // Perform one real Argon2 verification for every admitted name, including absent/disabled.
    // Even an oversized password performs bounded Argon2 work, then fails validation.
    const std::string invalid_password;
    const bool verified = verifier_(password.size() <= 1024 ? password : invalid_password,
                                    user ? user->password_hash : DummyPasswordHash()) &&
                          password.size() <= 1024;
    if (!user || user->status != "active" || !verified) {
        store_.Audit(std::nullopt, "login_failed", "user", "{}");
        admission.Finish(false);
        return std::nullopt;
    }
    auto token = RandomToken();
    store_.CreateSession(TokenHash(token), user->id, WallTimeMs() + ttl_ms, client_ip);
    store_.Audit(user->id, "login", "session", "{}");
    admission.Finish(true);
    return token;
}
bool AuthService::Logout(const std::string& authorization) {
    auto token = BearerToken(authorization);
    return token && store_.RevokeSession(TokenHash(*token));
}
}  // namespace km3::server
