#include "km3/clock.hpp"
#include "km3/core/command_processor.hpp"
#include <array>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <limits>
#include <nlohmann/json.hpp>
#include <regex>
#include <sodium.h>
#include <sys/stat.h>
#include <sys/timex.h>
#include <unistd.h>

namespace km3::core {
namespace {
using Json = nlohmann::json;
constexpr size_t kMaxLocalFile = 64U * 1024U * 1024U;
bool TrustedFile(const struct stat& st, bool writable_state) {
    const auto uid = ::geteuid();
    return S_ISREG(st.st_mode) && (st.st_uid == uid || (!writable_state && st.st_uid == 0)) &&
           (st.st_mode & (S_IWGRP | S_IWOTH | S_IROTH | S_IXOTH | S_IXUSR | S_IXGRP)) == 0 &&
           (!writable_state || (st.st_mode & (S_IRGRP | S_IWGRP)) == 0) && st.st_nlink == 1;
}
Result<std::string> ReadLocal(const std::string& path, bool state, size_t max_bytes = kMaxLocalFile) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return Result<std::string>::Err(ErrorCode::EInvalidConfig);
    struct stat st {};
    bool valid = ::fstat(fd, &st) == 0 && TrustedFile(st, state) && st.st_size >= 0 &&
                 static_cast<uint64_t>(st.st_size) <= max_bytes;
    std::string out;
    std::array<char, 8192> bytes{};
    while (valid) {
        const auto size = ::read(fd, bytes.data(), bytes.size());
        if (size == 0)
            break;
        if (size < 0) {
            if (errno == EINTR)
                continue;
            valid = false;
            break;
        }
        out.append(bytes.data(), static_cast<size_t>(size));
        if (out.size() > max_bytes)
            valid = false;
    }
    ::close(fd);
    return valid ? Result<std::string>::Ok(std::move(out))
                 : Result<std::string>::Err(ErrorCode::EInvalidConfig);
}
bool WriteAll(int fd, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
        const auto count = ::write(fd, data.data() + offset, data.size() - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        offset += static_cast<size_t>(count);
    }
    return true;
}
int StateDirectory(const std::string& path) {
    const std::filesystem::path file(path);
    if (!file.is_absolute() || file.filename().empty() || file.lexically_normal() != file)
        return -1;
    const auto parent = file.parent_path();
    std::error_code error;
    if (std::filesystem::canonical(parent, error) != parent || error)
        return -1;
    const int fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    struct stat st {};
    if (fd < 0)
        return -1;
    if (::fstat(fd, &st) != 0 || st.st_uid != ::geteuid() || (st.st_mode & 077) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}
const std::string kEmptyState = R"({"version":1,"keys":{},"commands":{}})";
}  // namespace

uint64_t SystemClock::WallUs() const {
    return WallClockUs();
}
uint64_t SystemClock::MonoUs() const {
    return MonotonicUs();
}
bool SystemClock::Synchronized() const {
    struct timex state {};
    const int result = ::adjtimex(&state);
    return result >= 0 && result != TIME_ERROR && (state.status & STA_UNSYNC) == 0;
}
AtomicFileStore::AtomicFileStore(std::string path, size_t max_bytes)
    : path_(std::move(path)), max_bytes_(max_bytes) {}
Status AtomicFileStore::Initialize(const std::string& path) {
    const int dir = StateDirectory(path);
    if (dir < 0)
        return Status(ErrorCode::EInvalidConfig);
    const auto filename = std::filesystem::path(path).filename().string();
    const int fd =
        ::openat(dir, filename.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        ::close(dir);
        return Status(ErrorCode::EInvalidConfig);
    }
    bool ok = WriteAll(fd, kEmptyState) && ::fsync(fd) == 0;
    if (::close(fd) != 0)
        ok = false;
    if (::fsync(dir) != 0)
        ok = false;
    ::close(dir);
    return ok ? Status::Ok() : Status(ErrorCode::EInternal);
}
Result<std::string> AtomicFileStore::Load() {
    const int dir = StateDirectory(path_);
    if (dir < 0)
        return Result<std::string>::Err(ErrorCode::EInvalidConfig);
    ::close(dir);
    return ReadLocal(path_, true, max_bytes_);
}
Status AtomicFileStore::Save(const std::string& state) {
    // Never write a state that the loader would necessarily refuse on the next startup.
    if (state.size() > max_bytes_)
        return Status(ErrorCode::EInternal);
    const int dir = StateDirectory(path_);
    if (dir < 0)
        return Status(ErrorCode::EInternal);
    const std::string filename = std::filesystem::path(path_).filename().string();
    struct stat old {};
    if (::fstatat(dir, filename.c_str(), &old, AT_SYMLINK_NOFOLLOW) != 0 ||
        !TrustedFile(old, true)) {
        ::close(dir);
        return Status(ErrorCode::EInternal);
    }
    const std::string temporary = filename + ".tmp." + NewUuidV4();
    const int fd = ::openat(dir, temporary.c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        ::close(dir);
        return Status(ErrorCode::EInternal);
    }
    bool ok = WriteAll(fd, state) && ::fsync(fd) == 0;
    if (::close(fd) != 0)
        ok = false;
    if (ok)
        ok = ::renameat(dir, temporary.c_str(), dir, filename.c_str()) == 0;
    if (ok)
        ok = ::fsync(dir) == 0;
    ::unlinkat(dir, temporary.c_str(), 0);
    ::close(dir);
    return ok ? Status::Ok() : Status(ErrorCode::EInternal);
}
bool IsRootOwnedTrustEntry(uint32_t owner, uint32_t mode, uint64_t links, bool directory) {
    if (owner != 0 || (mode & (S_IWGRP | S_IWOTH)) != 0)
        return false;
    if (directory)
        return S_ISDIR(mode);
    return S_ISREG(mode) && links == 1 && (mode & (S_IROTH | S_IXOTH | S_IXUSR | S_IXGRP)) == 0;
}
namespace {
int OpenRootControlledTrustFile(const std::string& path) {
    const std::filesystem::path file(path);
    if (!file.is_absolute() || file.lexically_normal() != file || file.filename().empty() ||
        path.find('\0') != std::string::npos)
        return -1;
    int parent = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (parent < 0) return -1;
    int result = -1;
    auto component = file.begin();
    ++component;
    for (; component != file.end(); ++component) {
        struct stat directory {};
        if (::fstat(parent, &directory) != 0 ||
            !IsRootOwnedTrustEntry(directory.st_uid, directory.st_mode, directory.st_nlink, true))
            break;
        auto next = component;
        ++next;
        if (next == file.end()) {
            // Validate the opened inode, rather than a path which could be exchanged before read.
            const int fd = ::openat(parent, component->c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
            struct stat entry {};
            if (fd >= 0 && ::fstat(fd, &entry) == 0 &&
                IsRootOwnedTrustEntry(entry.st_uid, entry.st_mode, entry.st_nlink, false))
                result = fd;
            else if (fd >= 0) ::close(fd);
            break;
        }
        const int child =
            ::openat(parent, component->c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (child < 0) break;
        ::close(parent);
        parent = child;
    }
    ::close(parent);
    return result;
}
bool RootControlledTrustPath(const std::string& path) {
    const int fd = OpenRootControlledTrustFile(path);
    if (fd < 0) return false;
    ::close(fd);
    return true;
}
}  // namespace
bool TrustedKeys::HasCapability(const std::string& key, const std::string& capability) const {
    const auto found = capabilities.find(key);
    if (found == capabilities.end()) return false;
    for (const auto& value : found->second) if (value == capability) return true;
    return false;
}
Result<TrustedKeys> LoadAuthorizedUsers(const std::string& path) {
    if (!RootControlledTrustPath(path))
        return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    auto file = ReadLocal(path, false);
    if (!file) return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    return ParseAuthorizedUsers(file.value());
}
Result<TrustedKeys> ParseAuthorizedUsers(const std::string& text) {
    if (!protocol::IsStrictJson(text)) return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    try {
        const auto json = Json::parse(text);
        if (!json.is_object() || json.size() != 2 || json.at("version") != 1 ||
            !json.at("keys").is_array())
            return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
        TrustedKeys keys;
        for (const auto& entry : json.at("keys")) {
            if (!entry.is_object() || (entry.size() != 2 && !(entry.size() == 3 && entry.contains("capabilities"))) || !entry.at("key_id").is_string() ||
                !entry.at("spki_der_base64").is_string())
                return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
            const auto id = entry.at("key_id").get<std::string>();
            if (entry.contains("capabilities")) {
                const auto& values = entry.at("capabilities");
                if (!values.is_array() || values.size() > 64)
                    return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
                std::vector<std::string> capabilities;
                for (const auto& value : values) {
                    if (!value.is_string() || value.get<std::string>().empty() ||
                        value.get<std::string>().size() > 128)
                        return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
                    const auto capability = value.get<std::string>();
                    if (std::find(capabilities.begin(), capabilities.end(), capability) != capabilities.end())
                        return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
                    capabilities.push_back(capability);
                }
                keys.capabilities.emplace(id, std::move(capabilities));
            }
            auto der = security::DecodeBase64(entry.at("spki_der_base64").get<std::string>());
            if (!der)
                return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
            auto fingerprint = security::P256KeyId(der.value());
            if (!fingerprint || fingerprint.value() != id || !keys.emplace(id, der.value()).second)
                return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
        }
        return Result<TrustedKeys>::Ok(std::move(keys));
    } catch (const Json::exception&) {
        return Result<TrustedKeys>::Err(ErrorCode::EInvalidConfig);
    }
}
DeviceKey::DeviceKey(std::vector<uint8_t>&& bytes) : bytes_(std::move(bytes)) {}
DeviceKey::~DeviceKey() { Clear(); }
DeviceKey::DeviceKey(DeviceKey&& other) noexcept { bytes_.swap(other.bytes_); }
DeviceKey& DeviceKey::operator=(DeviceKey&& other) noexcept {
    if (this != &other) {
        Clear();
        bytes_.swap(other.bytes_);
    }
    return *this;
}
void DeviceKey::Clear() noexcept {
    if (!bytes_.empty()) sodium_memzero(bytes_.data(), bytes_.size());
    bytes_.clear();
}
Result<DeviceKey> LoadDeviceKey(const std::string& path) {
    const int fd = OpenRootControlledTrustFile(path);
    if (fd < 0) return Result<DeviceKey>::Err(ErrorCode::EInvalidConfig);
    struct SecretBuffer {
        std::array<uint8_t, crypto_sign_SECRETKEYBYTES + 1> bytes{};
        ~SecretBuffer() { sodium_memzero(bytes.data(), bytes.size()); }
    } raw, expanded;
    struct stat st {};
    bool valid = ::fstat(fd, &st) == 0 && st.st_size == crypto_sign_SECRETKEYBYTES;
    size_t count = 0;
    while (valid && count < raw.bytes.size()) {
        const auto size = ::read(fd, raw.bytes.data() + count, raw.bytes.size() - count);
        if (size < 0 && errno == EINTR) continue;
        if (size < 0) { valid = false; break; }
        if (size == 0) break;
        count += static_cast<size_t>(size);
    }
    ::close(fd);
    // No string/read scratch copies. Both fixed buffers erase even on allocation exceptions.
    std::array<uint8_t, crypto_sign_PUBLICKEYBYTES> pub{};
    if (!valid || count != crypto_sign_SECRETKEYBYTES || sodium_init() < 0 ||
        crypto_sign_seed_keypair(pub.data(), expanded.bytes.data(), raw.bytes.data()) != 0 ||
        sodium_memcmp(expanded.bytes.data(), raw.bytes.data(), crypto_sign_SECRETKEYBYTES) != 0)
        return Result<DeviceKey>::Err(ErrorCode::EInvalidConfig);
    return Result<DeviceKey>::Ok(DeviceKey(std::vector<uint8_t>(raw.bytes.begin(),
                                             raw.bytes.begin() + crypto_sign_SECRETKEYBYTES)));
}
std::string NewUuidV4() {
    std::array<uint8_t, 16> bytes{};
    if (sodium_init() < 0)
        return {};
    randombytes_buf(bytes.data(), bytes.size());
    bytes[6] = (bytes[6] & 15U) | 0x40U;
    bytes[8] = (bytes[8] & 63U) | 0x80U;
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out += '-';
        out += hex[bytes[i] >> 4U];
        out += hex[bytes[i] & 15U];
    }
    return out;
}
bool IsUuidV7(const std::string& id) {
    static const std::regex pattern(
        "[0-9a-f]{8}-[0-9a-f]{4}-7[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}");
    return std::regex_match(id, pattern);
}
Result<uint64_t> ParseTimestampUs(const std::string& ts) {
    if (!security::IsValidTimestamp(ts))
        return Result<uint64_t>::Err(ErrorCode::EInvalidRequest);
    std::tm date{};
    date.tm_year = std::stoi(ts.substr(0, 4)) - 1900;
    date.tm_mon = std::stoi(ts.substr(5, 2)) - 1;
    date.tm_mday = std::stoi(ts.substr(8, 2));
    date.tm_hour = std::stoi(ts.substr(11, 2));
    date.tm_min = std::stoi(ts.substr(14, 2));
    date.tm_sec = std::stoi(ts.substr(17, 2));
    // No unverified leap second normalization: a :60 command cannot establish an exact deadline.
    if (date.tm_sec == 60)
        return Result<uint64_t>::Err(ErrorCode::EInvalidRequest);
    const auto seconds = ::timegm(&date);
    size_t pos = 19;
    uint64_t micros = 0;
    if (ts[pos] == '.') {
        ++pos;
        size_t digits = 0;
        while (pos < ts.size() && ts[pos] >= '0' && ts[pos] <= '9') {
            if (digits < 6)
                micros = micros * 10U + static_cast<uint64_t>(ts[pos] - '0');
            ++digits;
            ++pos;
        }
        while (digits++ < 6) micros *= 10U;
    }
    int offset = 0;
    if (ts[pos] == '+' || ts[pos] == '-') {
        offset = (std::stoi(ts.substr(pos + 1, 2)) * 60 + std::stoi(ts.substr(pos + 4, 2))) * 60;
        if (ts[pos] == '-')
            offset = -offset;
    }
    const auto utc = static_cast<int64_t>(seconds) - offset;
    if (utc < 0 || static_cast<uint64_t>(utc) > (UINT64_MAX - micros) / 1000000U)
        return Result<uint64_t>::Err(ErrorCode::EInvalidRequest);
    return Result<uint64_t>::Ok(static_cast<uint64_t>(utc) * 1000000U + micros);
}
}  // namespace km3::core
